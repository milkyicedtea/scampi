//! Background reachability checks with per-connection SSH fingerprints.
//!
//! SSH checks perform an unauthenticated handshake, capture the host key, and
//! compare it with the fingerprint saved for the connection. RDP checks are a
//! plain TCP connect.
//!
//! Statuses: `reachable` (SSH: key matches the saved one; RDP: port open),
//! `unverified` (SSH host answers but no key is saved yet), `mismatch` (SSH
//! key differs from the saved one), `unreachable`.

use std::sync::{Arc, Mutex, mpsc};
use std::thread::{self, JoinHandle};
use std::time::Duration;

use base64::Engine;
use russh::client::{self, Handler};
use russh::keys::{PublicKey, PublicKeyOrCertificate};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use tokio::net::TcpStream;
use tokio::sync::{Semaphore, mpsc as tokio_mpsc};

const CHECK_TIMEOUT: Duration = Duration::from_secs(4);
const POLL_INTERVAL: Duration = Duration::from_secs(20);
const MAX_CONCURRENT: usize = 8;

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
    Update(Vec<Target>),
    Stop,
}

pub struct Reachability {
    commands: tokio_mpsc::UnboundedSender<Command>,
    events: Mutex<mpsc::Receiver<Event>>,
    thread: Option<JoinHandle<()>>,
}

impl Reachability {
    pub fn new() -> Self {
        let (command_tx, command_rx) = tokio_mpsc::unbounded_channel();
        let (event_tx, event_rx) = mpsc::channel();
        let thread = thread::Builder::new()
            .name("scampi-reachability".to_owned())
            .spawn(move || run(command_rx, event_tx))
            .ok();
        Self {
            commands: command_tx,
            events: Mutex::new(event_rx),
            thread,
        }
    }

    pub fn update(&self, targets: Vec<Target>) {
        let _ = self.commands.send(Command::Update(targets));
    }

    pub fn poll(&self) -> Vec<Event> {
        let mut events = Vec::new();
        if let Ok(receiver) = self.events.lock() {
            while let Ok(event) = receiver.try_recv() {
                events.push(event);
            }
        }
        events
    }
}

impl Default for Reachability {
    fn default() -> Self {
        Self::new()
    }
}

impl Drop for Reachability {
    fn drop(&mut self) {
        let _ = self.commands.send(Command::Stop);
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

fn run(mut commands: tokio_mpsc::UnboundedReceiver<Command>, events: mpsc::Sender<Event>) {
    let Ok(runtime) = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    else {
        return;
    };
    runtime.block_on(async move {
        let semaphore = Arc::new(Semaphore::new(MAX_CONCURRENT));
        let mut targets: Vec<Target> = Vec::new();
        let mut interval = tokio::time::interval(POLL_INTERVAL);
        loop {
            tokio::select! {
                command = commands.recv() => {
                    match command {
                        Some(Command::Update(next)) => {
                            targets = next;
                            spawn_checks(&targets, &events, Arc::clone(&semaphore));
                        }
                        Some(Command::Stop) | None => break,
                    }
                }
                _ = interval.tick() => {
                    spawn_checks(&targets, &events, Arc::clone(&semaphore));
                }
            }
        }
    });
}

fn spawn_checks(targets: &[Target], events: &mpsc::Sender<Event>, semaphore: Arc<Semaphore>) {
    for target in targets {
        let target = target.clone();
        let events = events.clone();
        let semaphore = Arc::clone(&semaphore);
        tokio::spawn(async move {
            let Ok(_permit) = semaphore.acquire().await else {
                return;
            };
            let status = if target.connection_type.eq_ignore_ascii_case("rdp") {
                check_tcp(&target.host, target.port).await
            } else {
                check_ssh(&target.host, target.port, target.fingerprint.as_deref()).await
            };
            let _ = events.send(Event {
                id: target.id,
                status,
            });
        });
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
    ) -> std::result::Result<bool, Self::Error> {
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

    #[test]
    fn refused_tcp_target_is_unreachable() {
        let runtime = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()
            .unwrap();
        let status = runtime.block_on(check_tcp("127.0.0.1", 1));
        assert_eq!(status, "unreachable");
    }
}
