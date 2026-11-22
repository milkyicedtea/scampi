//! Shared tokio runtime and the callback-based async request machinery.
//!
//! Contract (pinned by the tests in `lib.rs`):
//! 1. the callback fires exactly once per request: success, error, panic
//!    (caught inside the task) or cancel;
//! 2. it never runs inside the FFI call that started the request: it always
//!    runs on a `scampi-rt` runtime thread;
//! 3. cancel is best-effort: the callback still fires once, with
//!    [`SCAMPI_REQUEST_CANCELLED`] unless the work had already finished.

use std::ffi::{c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::pin::Pin;
use std::sync::{Arc, LazyLock};
use std::task::{Context, Poll};

use serde::Serialize;
use tokio::runtime::{Handle, Runtime};
use tokio::sync::Notify;

use crate::respond;

/// The request finished; `response` is the envelope JSON, owned by the
/// callee of the callback and released with `scampi_string_free`.
pub const SCAMPI_REQUEST_DONE: i32 = 0;
/// The request was cancelled before it finished; `response` is NULL.
pub const SCAMPI_REQUEST_CANCELLED: i32 = 1;

/// Completion callback of an async request.
///
/// Invoked exactly once per request on a `scampi-rt` runtime thread, never
/// inside the FFI call that started the request. `ctx` is the pointer the
/// caller passed in, untouched. With [`SCAMPI_REQUEST_DONE`], `response` is a
/// heap-allocated envelope JSON (`{"ok", "data", "error"}`) the callback owns
/// and must release with `scampi_string_free`; with
/// [`SCAMPI_REQUEST_CANCELLED`] it is NULL. The callback must not block for
/// long or touch GUI objects: complete a promise or post an event instead.
pub type ScampiCallback =
    Option<unsafe extern "C" fn(ctx: *mut c_void, status: i32, response: *mut c_char)>;

/// Coalesced wake-up callback for streams (terminal output, reachability).
///
/// Invoked on a `scampi-rt` thread at most once per pending batch: the Rust
/// side sets a "pending" flag before calling it, and the FFI drain call that
/// reads the stream clears the flag. It takes no payload by design; the
/// callee drains with the matching read/poll function.
pub type ScampiNotify = Option<unsafe extern "C" fn(ctx: *mut c_void)>;

/// Opaque handle of one in-flight async request.
///
/// Returned by every async FFI function (never NULL). Release it exactly
/// once with `scampi_request_free`, before or after the callback fired;
/// freeing does not cancel. Use `scampi_request_cancel` to cancel.
pub struct ScampiRequest {
    cancel: Arc<Notify>,
}

const RUNTIME_THREAD_NAME: &str = "scampi-rt";

/// Process-wide multi-thread runtime, built on first use and never dropped.
static RUNTIME: LazyLock<Runtime> = LazyLock::new(|| {
    let workers = std::thread::available_parallelism()
        .map_or(2, |count| count.get())
        .clamp(2, 4);
    tokio::runtime::Builder::new_multi_thread()
        .worker_threads(workers)
        .thread_name(RUNTIME_THREAD_NAME)
        .enable_all()
        .build()
        .expect("the Scampi tokio runtime could not start")
});

pub(crate) fn runtime() -> &'static Runtime {
    &RUNTIME
}

/// Handle of the shared runtime, for crates that spawn per-session tasks.
pub(crate) fn runtime_handle() -> Handle {
    runtime().handle().clone()
}

/// Run `future` to completion on the calling (Qt) thread.
///
/// Only for the sync FFI entry points that must finish before returning
/// (`scampi_init` at startup, `scampi_shutdown` at exit). Refuses to run on
/// a runtime thread, where blocking would stall (or deadlock) the shared
/// runtime.
pub(crate) fn block_on<F: Future>(future: F) -> Result<F::Output, String> {
    if Handle::try_current().is_ok() {
        log::error!("blocking Scampi bridge call made from a runtime thread");
        return Err("blocking bridge call made from a runtime thread".to_owned());
    }
    Ok(runtime().block_on(future))
}

/// Raw callback context; only handed back to the callback.
struct CallbackTarget {
    callback: ScampiCallback,
    ctx: *mut c_void,
}

// SAFETY: the pointer is opaque to Rust and only passed back to the C
// callback; the caller guarantees `ctx` may be used from a runtime thread.
unsafe impl Send for CallbackTarget {}

impl CallbackTarget {
    fn fire(self, status: i32, response: *mut c_char) {
        match self.callback {
            // SAFETY: the C caller provided a valid callback for this request.
            Some(callback) => unsafe { callback(self.ctx, status, response) },
            None => {
                if !response.is_null() {
                    // SAFETY: `response` was produced by `respond` and is
                    // owned here because there is no callback to take it.
                    unsafe { crate::scampi_string_free(response) };
                }
            }
        }
    }
}

/// Polls the inner future, turning a panic into `Err`.
struct CatchUnwind<F>(Pin<Box<F>>);

impl<F: Future> Future for CatchUnwind<F> {
    type Output = std::thread::Result<F::Output>;

    fn poll(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
        let inner = self.0.as_mut();
        match catch_unwind(AssertUnwindSafe(|| inner.poll(cx))) {
            Ok(Poll::Pending) => Poll::Pending,
            Ok(Poll::Ready(value)) => Poll::Ready(Ok(value)),
            Err(panic) => Poll::Ready(Err(panic)),
        }
    }
}

/// Spawn `work` on the shared runtime and report its result through
/// `callback` (see the module docs for the guarantees).
pub(crate) fn spawn_request<T, F>(
    callback: ScampiCallback,
    ctx: *mut c_void,
    work: F,
) -> *mut ScampiRequest
where
    T: Serialize,
    F: Future<Output = Result<T, String>> + Send + 'static,
{
    let cancel = Arc::new(Notify::new());
    let cancelled = Arc::clone(&cancel);
    let target = CallbackTarget { callback, ctx };
    runtime().spawn(async move {
        let outcome = tokio::select! {
            biased;
            () = cancelled.notified() => None,
            result = CatchUnwind(Box::pin(work)) => Some(result),
        };
        let (status, response) = match outcome {
            None => (SCAMPI_REQUEST_CANCELLED, std::ptr::null_mut()),
            Some(result) => {
                let response = match result {
                    Ok(result) => catch_unwind(AssertUnwindSafe(|| respond(result)))
                        .unwrap_or_else(|_| respond::<()>(Err(PANIC_MESSAGE.to_owned()))),
                    Err(_) => respond::<()>(Err(PANIC_MESSAGE.to_owned())),
                };
                (SCAMPI_REQUEST_DONE, response)
            }
        };
        target.fire(status, response);
    });
    Box::into_raw(Box::new(ScampiRequest { cancel }))
}

pub(crate) const PANIC_MESSAGE: &str = "panic inside Scampi bridge";

/// Ask an in-flight request to stop (best effort).
///
/// The callback still fires exactly once: with `SCAMPI_REQUEST_CANCELLED`,
/// or with `SCAMPI_REQUEST_DONE` if the request had already finished. Safe
/// to call from any thread, any number of times, before
/// `scampi_request_free`. NULL is ignored.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_request_cancel(request: *mut ScampiRequest) {
    if request.is_null() {
        return;
    }
    // SAFETY: non-null handles come from `spawn_request` and are valid until
    // `scampi_request_free`.
    unsafe { (*request).cancel.notify_one() };
}

/// Release a request handle. Does not cancel the request; call exactly once
/// per handle, before or after its callback fired. NULL is ignored.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_request_free(request: *mut ScampiRequest) {
    if request.is_null() {
        return;
    }
    // SAFETY: the handle was created by `Box::into_raw` in `spawn_request`
    // and is freed exactly once by contract.
    drop(unsafe { Box::from_raw(request) });
}
