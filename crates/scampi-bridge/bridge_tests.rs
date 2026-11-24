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

impl Probe {
    /// The responses of `count` requests sharing this probe, in any order.
    fn done_many(&self, count: usize) -> Vec<Value> {
        (0..count)
            .map(|_| {
                let outcome = self
                    .receiver
                    .recv_timeout(Duration::from_secs(10))
                    .expect("callback did not fire");
                assert_eq!(outcome.status, SCAMPI_REQUEST_DONE);
                outcome.response.expect("DONE carries a response")
            })
            .collect()
    }
}

#[test]
fn concurrent_settings_patches_all_land() {
    let dir = tempfile::tempdir().unwrap();
    let settings = dir.path().join("settings.toml");
    let legacy = dir.path().join("missing.conf");
    let patches = [
        serde_json::json!({ "window_width": 1500 }),
        serde_json::json!({ "window_height": 900 }),
        serde_json::json!({ "terminal_font_size": 15 }),
        serde_json::json!({ "confirm_delete": false }),
        serde_json::json!({ "ssh_keepalive_seconds": 45 }),
        serde_json::json!({ "bitwarden_email": "me@example.com" }),
        serde_json::json!({ "bitwarden_url": "https://vault.example.com" }),
        serde_json::json!({ "terminal_font": "Iosevka" }),
        serde_json::json!({ "ssh_legacy_tmux": true }),
        serde_json::json!({ "ssh_tmux": false }),
        serde_json::json!({ "sftp_mirror_search": true }),
        serde_json::json!({ "managed_keys": ["/k1"] }),
        serde_json::json!({ "sidebar_collapsed_groups": [3] }),
    ];
    let probe = Probe::new();
    let handles: Vec<_> = patches
        .iter()
        .map(|patch| {
            let patch: SettingsPatch = serde_json::from_value(patch.clone()).unwrap();
            let (settings, legacy) = (settings.clone(), legacy.clone());
            request(
                &probe,
                with_settings(move || apply_settings_patch(&settings, &legacy, patch)),
            )
        })
        .collect();
    for response in probe.done_many(handles.len()) {
        assert_eq!(response["ok"], true, "{response}");
    }
    for handle in handles {
        scampi_request_free(handle);
    }

    let saved = scampi_core::settings::load(&settings).unwrap();
    assert_eq!(saved.window_width, 1500);
    assert_eq!(saved.window_height, 900);
    assert_eq!(saved.terminal_font_size, 15);
    assert!(!saved.confirm_delete);
    assert_eq!(saved.ssh_keepalive_seconds, 45);
    assert_eq!(saved.bitwarden_email, "me@example.com");
    assert_eq!(saved.bitwarden_url, "https://vault.example.com");
    assert_eq!(saved.terminal_font, "Iosevka");
    assert!(saved.ssh_legacy_tmux);
    assert!(!saved.ssh_tmux);
    assert!(saved.sftp_mirror_search);
    assert_eq!(saved.managed_keys, ["/k1"]);
    assert_eq!(saved.sidebar_collapsed_groups, [3]);
}

#[test]
fn settings_patch_argument_errors_resolve_asynchronously() {
    let probe = Probe::new();
    let patch = CString::new("{not json").unwrap();
    let handle = scampi_settings_patch(patch.as_ptr(), Some(record), probe.ctx());
    let response = probe.done();
    assert_eq!(response["ok"], false);
    assert!(
        response["error"]
            .as_str()
            .unwrap()
            .starts_with("invalid settings patch"),
        "{response}"
    );
    scampi_request_free(handle);
}

#[test]
fn shutdown_closes_the_database_and_later_calls_are_not_initialised() {
    let _state = lock_state();
    let dir = tempfile::tempdir().unwrap();
    let database = dir.path().join("scampi.db");
    assert_eq!(init(&database)["ok"], true);

    let probe = Probe::new();
    let name = CString::new("Ops").unwrap();
    let handle = scampi_group_create(name.as_ptr(), Some(record), probe.ctx());
    assert_eq!(probe.done()["ok"], true);
    scampi_request_free(handle);
    let wal = dir.path().join("scampi.db-wal");
    let shm = dir.path().join("scampi.db-shm");
    assert!(wal.exists());

    scampi_shutdown();
    assert!(!wal.exists(), "-wal left after shutdown");
    assert!(!shm.exists(), "-shm left after shutdown");
    // Idempotent.
    scampi_shutdown();

    let handle = scampi_snapshot(Some(record), probe.ctx());
    let response = probe.done();
    scampi_request_free(handle);
    assert_eq!(response["ok"], false);
    assert_eq!(response["error"], NOT_INITIALISED);
}

#[test]
fn record_fingerprint_rejects_a_null_session_asynchronously() {
    let probe = Probe::new();
    let handle = scampi_ssh_record_host_fingerprint(ptr::null(), 1, Some(record), probe.ctx());
    let response = probe.done();
    assert_eq!(response["ok"], false);
    assert_eq!(response["error"], "null SSH session");
    scampi_request_free(handle);
}

fn write_json(path: &Path, value: &Value) {
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, value.to_string()).unwrap();
}

#[test]
fn xpipe_import_returns_the_mutation_shape() {
    let _state = lock_state();
    let dir = tempfile::tempdir().unwrap();
    assert_eq!(init(&dir.path().join("scampi.db"))["ok"], true);

    // Plain (unencrypted) vault with one SSH entry and no credentials, so
    // the import never reaches the OS keyring.
    let vault = dir.path().join("xpipe");
    let entry = vault.join("stores").join("a-web");
    write_json(
        &entry.join("entry.json"),
        &serde_json::json!({ "uuid": "a-web", "name": "Web", "tags": ["prod"] }),
    );
    write_json(
        &entry.join("store.json"),
        &serde_json::json!({
            "type": "ssh", "host": "web.example", "port": 2222,
            "identity": { "type": "inPlace",
                "identityStore": { "type": "localIdentity", "username": "root" } }
        }),
    );

    let probe = Probe::new();
    let path = CString::new(vault.to_str().unwrap()).unwrap();
    let client = CString::new("remmina").unwrap();
    let handle = scampi_import_xpipe(path.as_ptr(), client.as_ptr(), Some(record), probe.ctx());
    let response = probe.done();
    scampi_request_free(handle);
    assert_eq!(response["ok"], true, "{response}");
    let result = &response["data"]["result"];
    assert_eq!(result["connections"], 1);
    assert_eq!(result["skipped"], 0);
    assert_eq!(result["credentials_failed"], 0);
    let snapshot = &response["data"]["snapshot"];
    assert!(snapshot["generation"].as_u64().unwrap() > 0);
    assert_eq!(snapshot["connections"][0]["host"], "web.example");
    assert_eq!(snapshot["connections"][0]["username"], "root");
}
