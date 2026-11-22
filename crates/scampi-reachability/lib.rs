//! Background reachability checks with per-connection SSH fingerprints.
//!
//! SSH checks perform an unauthenticated handshake, capture the host key, and
//! compare it with the fingerprint saved for the connection. RDP checks are a
//! plain TCP connect.
//!
//! Statuses: `reachable` (SSH: key matches the saved one; RDP: port open),
//! `unverified` (SSH host answers but no key is saved yet), `mismatch` (SSH
//! key differs from the saved one), `unreachable`.

use std::pin::Pin;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, mpsc};
use std::time::Duration;

use base64::Engine;
use russh::client::{self, Handler};
use russh::keys::{PublicKey, PublicKeyOrCertificate};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use tokio::net::TcpStream;
use tokio::runtime::Handle;
use tokio::sync::{Semaphore, mpsc as tokio_mpsc};
use tokio::task::{JoinHandle, JoinSet};
use tokio::time::MissedTickBehavior;

const CHECK_TIMEOUT: Duration = Duration::from_secs(4);
const POLL_INTERVAL: Duration = Duration::from_secs(20);
const MAX_CONCURRENT: usize = 8;

type CheckFuture = Pin<Box<dyn Future<Output = String> + Send>>;
/// Produces the status string for one target; production uses `check_target`.
type Checker = Arc<dyn Fn(Target) -> CheckFuture + Send + Sync>;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Target {
    pub id: i64,
    pub host: String,
    pub port: u16,
    #[serde(default = "default_connection_type")]
    pub connection_type: String,
    #[serde(default)]
    pub fingerprint: Option<String>,
}

fn default_connection_type() -> String {
    "ssh".to_owned()
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Event {
    pub id: i64,
    pub status: String,
}

enum Command {
    Update {
        targets: Vec<Target>,
        generation: u64,
    },
    Stop,
}

/// Called after every event is queued, so the GUI can drain without a timer.
pub type Notify = Arc<dyn Fn() + Send + Sync>;

pub struct Reachability {
    commands: tokio_mpsc::UnboundedSender<Command>,
    events: Mutex<mpsc::Receiver<(u64, Event)>>,
    /// Bumped by every `update`; `poll` drops events from older target sets.
    generation: AtomicU64,
    task: JoinHandle<()>,
}

impl Reachability {
    pub fn new(handle: &Handle, notify: Option<Notify>) -> Self {
        Self::build(
            handle,
            Arc::new(|target| Box::pin(check_target(target))),
            notify,
        )
    }

    pub fn with_checker(handle: &Handle, checker: Checker) -> Self {
        Self::build(handle, checker, None)
    }

    fn build(handle: &Handle, checker: Checker, notify: Option<Notify>) -> Self {
        let (command_tx, command_rx) = tokio_mpsc::unbounded_channel();
        let (event_tx, event_rx) = mpsc::channel();
        let task = handle.spawn(schedule(command_rx, event_tx, checker, notify));
        Self {
            commands: command_tx,
            events: Mutex::new(event_rx),
            generation: AtomicU64::new(0),
            task,
        }
    }

    pub fn update(&self, targets: Vec<Target>) {
        let generation = self.generation.fetch_add(1, Ordering::SeqCst) + 1;
        let _ = self.commands.send(Command::Update {
            targets,
            generation,
        });
    }

    pub fn poll(&self) -> Vec<Event> {
        let current = self.generation.load(Ordering::SeqCst);
        let mut events = Vec::new();
        if let Ok(receiver) = self.events.lock() {
            while let Ok((generation, event)) = receiver.try_recv() {
                if generation == current {
                    events.push(event);
                }
            }
        }
        events
    }
}

impl Drop for Reachability {
    fn drop(&mut self) {
        // No join: `tailscaleDownSync` and window teardown run on the GUI
        // thread, and the task dies with its aborted handle.
        let _ = self.commands.send(Command::Stop);
        self.task.abort();
    }
}

/// One round of checks in flight at most. `Update` aborts the running round,
/// starts the new one at once and restarts the periodic schedule from there;
/// a periodic tick while a round is still running is skipped. Without this,
/// rounds slower than `POLL_INTERVAL` (many timing-out hosts) pile up.
async fn schedule(
    mut commands: tokio_mpsc::UnboundedReceiver<Command>,
    events: mpsc::Sender<(u64, Event)>,
    checker: Checker,
    notify: Option<Notify>,
) {
    let semaphore = Arc::new(Semaphore::new(MAX_CONCURRENT));
    let mut targets: Vec<Target> = Vec::new();
    let mut generation = 0;
    let mut round: JoinSet<()> = JoinSet::new();
    let mut interval = tokio::time::interval(POLL_INTERVAL);
    interval.set_missed_tick_behavior(MissedTickBehavior::Delay);
    loop {
        tokio::select! {
            command = commands.recv() => {
                match command {
                    Some(Command::Update { targets: next, generation: next_generation }) => {
                        // Dropping the old set aborts its tasks, which frees their permits.
                        round = JoinSet::new();
                        targets = next;
                        generation = next_generation;
                        start_round(
                            &mut round,
                            &targets,
                            generation,
                            &events,
                            &semaphore,
                            &checker,
                            notify.as_ref(),
                        );
                        // Also swallows the immediate first tick when this is the first update.
                        interval.reset();
                    }
                    Some(Command::Stop) | None => break,
                }
            }
            _ = interval.tick() => {
                while round.try_join_next().is_some() {}
                if round.is_empty() {
                    start_round(
                        &mut round,
                        &targets,
                        generation,
                        &events,
                        &semaphore,
                        &checker,
                        notify.as_ref(),
                    );
                }
            }
        }
    }
}

fn start_round(
    round: &mut JoinSet<()>,
    targets: &[Target],
    generation: u64,
    events: &mpsc::Sender<(u64, Event)>,
    semaphore: &Arc<Semaphore>,
    checker: &Checker,
    notify: Option<&Notify>,
) {
    for target in targets {
        let target = target.clone();
        let events = events.clone();
        let semaphore = Arc::clone(semaphore);
        let checker = Arc::clone(checker);
        let notify = notify.cloned();
        round.spawn(async move {
            let Ok(_permit) = semaphore.acquire().await else {
                return;
            };
            let id = target.id;
            let status = checker(target).await;
            let _ = events.send((generation, Event { id, status }));
            if let Some(notify) = notify {
                notify();
            }
        });
    }
}

async fn check_target(target: Target) -> String {
    if target.connection_type.eq_ignore_ascii_case("rdp") {
        check_tcp(&target.host, target.port).await
    } else {
        check_ssh(&target.host, target.port, target.fingerprint.as_deref()).await
    }
}

async fn check_tcp(host: &str, port: u16) -> String {
    match tokio::time::timeout(CHECK_TIMEOUT, TcpStream::connect((host, port))).await {
        Ok(Ok(_)) => "reachable".to_owned(),
        _ => "unreachable".to_owned(),
    }
}

struct CaptureKey {
    key: Arc<Mutex<Option<PublicKey>>>,
}

impl Handler for CaptureKey {
    type Error = russh::Error;

    async fn check_server_key(
        &mut self,
        server_public_key: &PublicKeyOrCertificate,
    ) -> Result<bool, Self::Error> {
        if let Ok(mut key) = self.key.lock() {
            *key = Some(server_public_key.public_key());
        }
        Ok(true)
    }
}

async fn check_ssh(host: &str, port: u16, expected: Option<&str>) -> String {
    let key_slot = Arc::new(Mutex::new(None));
    let handler = CaptureKey {
        key: Arc::clone(&key_slot),
    };
    let config = Arc::new(client::Config {
        inactivity_timeout: Some(CHECK_TIMEOUT),
        ..client::Config::default()
    });
    let result = tokio::time::timeout(
        CHECK_TIMEOUT,
        client::connect(config, (host, port), handler),
    )
    .await;
    let Ok(Ok(session)) = result else {
        return "unreachable".to_owned();
    };
    drop(session);
    let key = key_slot.lock().ok().and_then(|key| key.clone());
    let Some(key) = key else {
        return "unreachable".to_owned();
    };
    let actual = host_key_fingerprint(&key);
    classify_fingerprint(expected, actual.as_deref()).to_owned()
}

/// Classify a completed handshake against the stored fingerprint.
pub fn classify_fingerprint(expected: Option<&str>, actual: Option<&str>) -> &'static str {
    match (expected, actual) {
        (None, Some(_)) => "unverified",
        (Some(expected), Some(actual)) if expected == actual => "reachable",
        (Some(_), Some(_)) => "mismatch",
        _ => "unreachable",
    }
}

/// The per-connection fingerprint stored in `connections.host_fingerprint`:
/// SHA256 of the SSH wire-format key, standard base64 (Remmona's format).
pub fn host_key_fingerprint(key: &PublicKey) -> Option<String> {
    let bytes = key.to_bytes().ok()?;
    let digest = Sha256::digest(bytes);
    Some(base64::engine::general_purpose::STANDARD.encode(digest))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fingerprint_classification() {
        assert_eq!(classify_fingerprint(Some("abc"), Some("abc")), "reachable");
        assert_eq!(classify_fingerprint(Some("abc"), Some("other")), "mismatch");
        assert_eq!(classify_fingerprint(None, Some("abc")), "unverified");
        assert_eq!(classify_fingerprint(Some("abc"), None), "unreachable");
        assert_eq!(classify_fingerprint(None, None), "unreachable");
    }

    #[test]
    fn host_key_fingerprint_is_remmona_format() {
        // Remmona: base64(sha256(paramiko key.asbytes())), i.e. the SSH wire
        // blob that appears base64-encoded in an OpenSSH public key line.
        let blob = "AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";
        let key = PublicKey::from_openssh(&format!("ssh-ed25519 {blob}")).unwrap();
        let raw = base64::engine::general_purpose::STANDARD
            .decode(blob)
            .unwrap();
        let expected = base64::engine::general_purpose::STANDARD.encode(Sha256::digest(raw));
        assert_eq!(host_key_fingerprint(&key), Some(expected));
    }

    #[tokio::test]
    async fn refused_tcp_target_is_unreachable() {
        let status = check_tcp("127.0.0.1", 1).await;
        assert_eq!(status, "unreachable");
    }

    fn target(id: i64) -> Target {
        Target {
            id,
            host: String::new(),
            port: 0,
            connection_type: "ssh".to_owned(),
            fingerprint: None,
        }
    }

    fn counting_checker(calls: &Arc<std::sync::atomic::AtomicUsize>, hang: bool) -> Checker {
        let calls = Arc::clone(calls);
        Arc::new(move |_| {
            calls.fetch_add(1, Ordering::SeqCst);
            Box::pin(async move {
                if hang {
                    std::future::pending::<()>().await;
                }
                "reachable".to_owned()
            })
        })
    }

    fn update(targets: Vec<Target>, generation: u64) -> Command {
        Command::Update {
            targets,
            generation,
        }
    }

    #[tokio::test(start_paused = true)]
    async fn ticks_during_a_running_round_start_no_new_checks() {
        let calls = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        let (commands, receiver) = tokio_mpsc::unbounded_channel();
        let (events, _events) = mpsc::channel();
        let scheduler = tokio::spawn(schedule(
            receiver,
            events,
            counting_checker(&calls, true),
            None,
        ));
        commands
            .send(update(vec![target(1), target(2), target(3)], 1))
            .unwrap();
        tokio::time::sleep(POLL_INTERVAL * 5).await;
        assert_eq!(calls.load(Ordering::SeqCst), 3);
        commands.send(Command::Stop).unwrap();
        scheduler.await.unwrap();
    }

    #[tokio::test(start_paused = true)]
    async fn update_runs_one_round_and_restarts_the_schedule() {
        let calls = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        let (commands, receiver) = tokio_mpsc::unbounded_channel();
        let (events, _events) = mpsc::channel();
        let targets = vec![target(1), target(2), target(3)];
        // Queued before the scheduler first runs, like the app's first snapshot.
        commands.send(update(targets.clone(), 1)).unwrap();
        let scheduler = tokio::spawn(schedule(
            receiver,
            events,
            counting_checker(&calls, false),
            None,
        ));
        let second = Duration::from_secs(1);

        tokio::time::sleep(POLL_INTERVAL - second).await; // t = 19 s
        assert_eq!(
            calls.load(Ordering::SeqCst),
            3,
            "the first update ran twice"
        );
        tokio::time::sleep(2 * second).await; // t = 21 s
        assert_eq!(
            calls.load(Ordering::SeqCst),
            6,
            "the periodic round did not run"
        );

        tokio::time::sleep(POLL_INTERVAL - 2 * second).await; // t = 39 s
        commands.send(update(targets, 2)).unwrap();
        tokio::time::sleep(2 * second).await; // t = 41 s: the tick due at 40 s moved to 59 s
        assert_eq!(
            calls.load(Ordering::SeqCst),
            9,
            "update did not restart the schedule"
        );
        tokio::time::sleep(POLL_INTERVAL).await; // t = 61 s
        assert_eq!(calls.load(Ordering::SeqCst), 12);

        commands.send(Command::Stop).unwrap();
        scheduler.await.unwrap();
    }

    async fn poll_ids(reachability: &Reachability, expected: usize) -> Vec<i64> {
        let deadline = tokio::time::Instant::now() + Duration::from_secs(5);
        let mut ids = Vec::new();
        while ids.len() < expected && tokio::time::Instant::now() < deadline {
            ids.extend(reachability.poll().into_iter().map(|event| event.id));
            tokio::time::sleep(Duration::from_millis(5)).await;
        }
        ids
    }

    #[tokio::test]
    async fn update_aborts_the_hung_round_and_drops_stale_events() {
        // Ids below 100 never answer and hold every permit; the others answer at once.
        let hung_started = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        let started = Arc::clone(&hung_started);
        let checker: Checker = Arc::new(move |target| {
            if target.id < 100 {
                started.fetch_add(1, Ordering::SeqCst);
            }
            Box::pin(async move {
                if target.id < 100 {
                    std::future::pending::<()>().await;
                }
                "reachable".to_owned()
            })
        });
        let reachability = Reachability::with_checker(&Handle::current(), checker);
        reachability.update(
            (1..=i64::try_from(MAX_CONCURRENT).unwrap())
                .map(target)
                .collect(),
        );
        let deadline = tokio::time::Instant::now() + Duration::from_secs(5);
        while hung_started.load(Ordering::SeqCst) < MAX_CONCURRENT
            && tokio::time::Instant::now() < deadline
        {
            tokio::time::sleep(Duration::from_millis(5)).await;
        }
        assert_eq!(hung_started.load(Ordering::SeqCst), MAX_CONCURRENT);
        reachability.update(vec![target(100)]);
        assert_eq!(
            poll_ids(&reachability, 1).await,
            [100],
            "permits of the aborted round were not freed"
        );

        // Let target 101's event reach the channel, then replace the target set
        // before anyone polls: the queued event belongs to an old generation.
        reachability.update(vec![target(101)]);
        tokio::time::sleep(Duration::from_millis(200)).await;
        reachability.update(vec![target(102)]);
        assert_eq!(poll_ids(&reachability, 1).await, [102]);
    }
}
