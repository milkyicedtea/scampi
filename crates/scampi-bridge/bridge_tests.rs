//! Contract tests for the async request machinery and the app state.

use std::sync::mpsc::{Receiver, RecvTimeoutError, Sender, channel};
use std::thread::ThreadId;
use std::time::Duration;

use serde_json::Value;

use super::*;
use crate::request::runtime;

/// Serialises the tests that read or replace the process-wide app state.
static STATE_LOCK: Mutex<()> = Mutex::new(());

fn lock_state() -> std::sync::MutexGuard<'static, ()> {
    STATE_LOCK.lock().unwrap_or_else(PoisonError::into_inner)
}

#[derive(Debug)]
struct Outcome {
    status: i32,
    response: Option<Value>,
    thread_name: Option<String>,
    thread_id: ThreadId,
}

unsafe extern "C" fn record(ctx: *mut c_void, status: i32, response: *mut c_char) {
    // SAFETY: `ctx` is the `Sender` owned by the `Probe` that is still alive.
    let sender = unsafe { &*(ctx as *const Sender<Outcome>) };
    let response = (!response.is_null()).then(|| {
        // SAFETY: the bridge hands over a valid NUL-terminated string.
        let text = unsafe { CStr::from_ptr(response) }
            .to_str()
            .unwrap()
            .to_owned();
        // SAFETY: the callback owns `response`.
        unsafe { scampi_string_free(response) };
        serde_json::from_str(&text).unwrap()
    });
    let current = std::thread::current();
    let _ = sender.send(Outcome {
        status,
        response,
        thread_name: current.name().map(str::to_owned),
        thread_id: current.id(),
    });
}

/// Receives callback outcomes; keeps the callback context alive.
struct Probe {
    receiver: Receiver<Outcome>,
    sender: *mut Sender<Outcome>,
}

impl Probe {
    fn new() -> Self {
        let (sender, receiver) = channel();
        Self {
            receiver,
            sender: Box::into_raw(Box::new(sender)),
        }
    }

    fn ctx(&self) -> *mut c_void {
        self.sender.cast()
    }

    /// The single outcome of the request; fails on a second callback.
    fn single(&self) -> Outcome {
        let outcome = self
            .receiver
            .recv_timeout(Duration::from_secs(10))
            .expect("callback did not fire");
        assert!(
            matches!(
                self.receiver.recv_timeout(Duration::from_millis(200)),
                Err(RecvTimeoutError::Timeout)
            ),
            "callback fired more than once"
        );
        assert_eq!(outcome.thread_name.as_deref(), Some("scampi-rt"));
        assert_ne!(outcome.thread_id, std::thread::current().id());
        outcome
    }

    fn done(&self) -> Value {
        let outcome = self.single();
        assert_eq!(outcome.status, SCAMPI_REQUEST_DONE);
        outcome.response.expect("DONE carries a response")
    }
}

impl Drop for Probe {
    fn drop(&mut self) {
        // SAFETY: created by `Box::into_raw` in `new`; every test waits for
        // its callbacks before the probe goes away.
        drop(unsafe { Box::from_raw(self.sender) });
    }
}

fn request<T, F>(probe: &Probe, work: F) -> *mut ScampiRequest
where
    T: Serialize,
    F: Future<Output = Result<T, String>> + Send + 'static,
{
    spawn_request(Some(record), probe.ctx(), work)
}

async fn explode() -> Result<(), String> {
    panic!("test panic inside a request")
}

#[test]
fn success_fires_once_on_a_runtime_thread_never_inline() {
    let probe = Probe::new();
    let (release, gate) = tokio::sync::oneshot::channel::<()>();
    let handle = request(&probe, async move {
        gate.await.map_err(|error| error.to_string())?;
        Ok(42)
    });
    assert!(!handle.is_null());
    // Nothing may run inside the starting call.
    assert!(probe.receiver.try_recv().is_err());
    release.send(()).unwrap();
    let response = probe.done();
    assert_eq!(response["ok"], true);
    assert_eq!(response["data"], 42);
    scampi_request_free(handle);
}

#[test]
fn error_fires_once_with_the_envelope() {
    let probe = Probe::new();
    let handle = request(&probe, async { Err::<(), _>("boom".to_owned()) });
    let response = probe.done();
    assert_eq!(response["ok"], false);
    assert_eq!(response["error"], "boom");
    scampi_request_free(handle);
}

#[test]
fn panic_fires_once_as_error() {
    let probe = Probe::new();
    let handle = request(&probe, explode());
    let response = probe.done();
    assert_eq!(response["ok"], false);
    assert_eq!(response["error"], PANIC_MESSAGE);
    scampi_request_free(handle);
}

#[test]
fn cancel_fires_once_with_cancelled_and_no_response() {
    let probe = Probe::new();
    let handle = request(&probe, std::future::pending::<Result<(), String>>());
    scampi_request_cancel(handle);
    scampi_request_cancel(handle);
    // Freeing before the callback is allowed and does not affect it.
    scampi_request_free(handle);
    let outcome = probe.single();
    assert_eq!(outcome.status, SCAMPI_REQUEST_CANCELLED);
    assert!(outcome.response.is_none());
}

#[test]
fn free_does_not_cancel() {
    let probe = Probe::new();
    let (release, gate) = tokio::sync::oneshot::channel::<()>();
    let handle = request(&probe, async move {
        gate.await.map_err(|error| error.to_string())?;
        Ok("finished")
    });
    scampi_request_free(handle);
    release.send(()).unwrap();
    assert_eq!(probe.done()["data"], "finished");
}

#[test]
fn argument_errors_resolve_asynchronously() {
    let probe = Probe::new();
    let handle = scampi_group_create(ptr::null(), Some(record), probe.ctx());
    let response = probe.done();
    assert_eq!(response["ok"], false);
    assert_eq!(response["error"], "missing group name");
    scampi_request_free(handle);
}

#[test]
fn block_on_refuses_runtime_threads() {
    let result = runtime().block_on(async { block_on(async { 1 }) });
    assert!(result.is_err());
    assert_eq!(block_on(async { 1 }), Ok(1));
}

fn init(path: &Path) -> Value {
    let path = CString::new(path.to_str().unwrap()).unwrap();
    let response = scampi_init(path.as_ptr());
    // SAFETY: `scampi_init` returns an owned NUL-terminated string.
    let text = unsafe { CStr::from_ptr(response) }
        .to_str()
        .unwrap()
        .to_owned();
    unsafe { scampi_string_free(response) };
    serde_json::from_str(&text).unwrap()
}

#[test]
fn async_call_before_init_reports_not_initialised() {
    let _state = lock_state();
    *APP_STATE.write().unwrap_or_else(PoisonError::into_inner) = None;
    let probe = Probe::new();
    let handle = scampi_snapshot(Some(record), probe.ctx());
    let response = probe.done();
    assert_eq!(response["ok"], false);
    assert_eq!(response["error"], NOT_INITIALISED);
    scampi_request_free(handle);
}

#[test]
fn mutation_returns_result_and_newer_snapshot() {
    let _state = lock_state();
    let dir = tempfile::tempdir().unwrap();
    let database = dir.path().join("scampi.db");
    let response = init(&database);
    assert_eq!(response["ok"], true, "{response}");
    assert_eq!(response["data"]["database"], database.to_str().unwrap());

    let probe = Probe::new();
    let name = CString::new("Prod").unwrap();
    let handle = scampi_group_create(name.as_ptr(), Some(record), probe.ctx());
    let created = probe.done();
    scampi_request_free(handle);
    assert_eq!(created["ok"], true, "{created}");
    let id = created["data"]["result"]["id"].as_i64().unwrap();
    let snapshot = &created["data"]["snapshot"];
    assert_eq!(snapshot["groups"][0]["id"], id);
    assert_eq!(snapshot["groups"][0]["name"], "Prod");
    assert_eq!(snapshot["exists"], true);

    let handle = scampi_snapshot(Some(record), probe.ctx());
    let later = probe.done();
    scampi_request_free(handle);
    assert!(
        later["data"]["generation"].as_u64().unwrap() > snapshot["generation"].as_u64().unwrap()
    );

    let handle = scampi_group_delete(id, Some(record), probe.ctx());
    let deleted = probe.done();
    scampi_request_free(handle);
    assert_eq!(deleted["data"]["result"], true);
    assert_eq!(deleted["data"]["snapshot"]["groups"], serde_json::json!([]));
}

#[test]
fn init_replace_keeps_in_flight_requests_on_their_database() {
    let _state = lock_state();
    let dir = tempfile::tempdir().unwrap();
    let first = dir.path().join("first.db");
    let second = dir.path().join("second.db");
    assert_eq!(init(&first)["ok"], true);

    let probe = Probe::new();
    let (release, gate) = tokio::sync::oneshot::channel::<()>();
    let state = app_state();
    let handle = request(&probe, async move {
        gate.await.map_err(|error| error.to_string())?;
        with_db(state, read_snapshot).await
    });

    assert_eq!(init(&second)["ok"], true);
    release.send(()).unwrap();
    let in_flight = probe.done();
    scampi_request_free(handle);
    assert_eq!(in_flight["ok"], true, "{in_flight}");
    assert_eq!(in_flight["data"]["database"], first.to_str().unwrap());

    let handle = scampi_snapshot(Some(record), probe.ctx());
    let current = probe.done();
    scampi_request_free(handle);
    assert_eq!(current["data"]["database"], second.to_str().unwrap());
}
