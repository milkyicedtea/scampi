//! The async [`Keyring`] front end: serialisation, timeout, error mapping.

use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Duration;

use scampi_credentials::{CredentialBackend, CredentialError, Keyring, MemoryBackend, SERVICE};

/// Sleeps in every call and records how many calls overlapped.
#[derive(Default)]
struct SlowState {
    delay: Duration,
    running: AtomicUsize,
    max_running: AtomicUsize,
    calls: AtomicUsize,
}

impl SlowState {
    fn new(delay: Duration) -> Arc<Self> {
        Arc::new(Self {
            delay,
            ..Self::default()
        })
    }

    fn call(&self) {
        let now = self.running.fetch_add(1, Ordering::SeqCst) + 1;
        self.max_running.fetch_max(now, Ordering::SeqCst);
        std::thread::sleep(self.delay);
        self.running.fetch_sub(1, Ordering::SeqCst);
        self.calls.fetch_add(1, Ordering::SeqCst);
    }
}

struct SlowBackend(Arc<SlowState>);

impl CredentialBackend for SlowBackend {
    fn get(&self, _service: &str, _account: &str) -> Option<String> {
        self.0.call();
        None
    }

    fn set(&self, _service: &str, _account: &str, _value: &str) -> bool {
        self.0.call();
        true
    }

    fn delete(&self, _service: &str, _account: &str) {
        self.0.call();
    }
}

#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn calls_are_serialised_through_one_permit() {
    let backend = SlowState::new(Duration::from_millis(50));
    let keyring = Arc::new(Keyring::new(SlowBackend(Arc::clone(&backend))));
    let calls = (0..4).map(|id| {
        let keyring = Arc::clone(&keyring);
        tokio::spawn(async move { keyring.set_password(id, "pw").await })
    });
    for call in calls.collect::<Vec<_>>() {
        assert_eq!(call.await.unwrap(), Ok(()));
    }
    assert_eq!(backend.calls.load(Ordering::SeqCst), 4);
    assert_eq!(backend.max_running.load(Ordering::SeqCst), 1);
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn slow_backend_surfaces_the_timeout_error_and_blocks_the_next_call() {
    let backend = SlowState::new(Duration::from_millis(400));
    let keyring = Keyring::with_timeout(
        SlowBackend(Arc::clone(&backend)),
        Duration::from_millis(100),
    );
    assert_eq!(keyring.password(1).await, Err(CredentialError::Timeout));
    assert_eq!(CredentialError::Timeout.to_string(), "keyring non risponde");
    // The hung call still holds the permit: the next one queues behind it
    // and times out without reaching the backend concurrently.
    assert_eq!(keyring.password(2).await, Err(CredentialError::Timeout));
    assert_eq!(backend.max_running.load(Ordering::SeqCst), 1);
}

#[tokio::test]
async fn memory_backend_round_trip() {
    let keyring = Keyring::new(MemoryBackend::new());
    keyring.set_password(1, "secret").await.unwrap();
    assert_eq!(keyring.password(1).await, Ok(Some("secret".to_owned())));
    assert!(keyring.store().backend().contains(SERVICE, "conn_1"));
    keyring.delete_password(1).await.unwrap();
    assert_eq!(keyring.password(1).await, Ok(None));

    // Presence and value come from one read; empty = "no passphrase needed".
    assert_eq!(keyring.passphrase("/k").await, Ok(None));
    keyring.set_passphrase("/k", "").await.unwrap();
    assert_eq!(keyring.passphrase("/k").await, Ok(Some(String::new())));
    keyring.delete_passphrase("/k").await.unwrap();
    assert_eq!(keyring.passphrase("/k").await, Ok(None));

    keyring.set_secret("bw_session", "tok").await.unwrap();
    assert_eq!(
        keyring.secret("bw_session").await,
        Ok(Some("tok".to_owned()))
    );
}

struct RefusingBackend;

impl CredentialBackend for RefusingBackend {
    fn get(&self, _service: &str, _account: &str) -> Option<String> {
        None
    }

    fn set(&self, _service: &str, _account: &str, _value: &str) -> bool {
        false
    }

    fn delete(&self, _service: &str, _account: &str) {}
}

#[tokio::test]
async fn refused_write_is_unavailable_and_reads_stay_none() {
    let keyring = Keyring::new(RefusingBackend);
    assert_eq!(
        keyring.set_password(1, "pw").await,
        Err(CredentialError::Unavailable)
    );
    assert_eq!(keyring.password(1).await, Ok(None));
}
