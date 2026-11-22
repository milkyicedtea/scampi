//! Opt-in live SSH tests. They never touch your normal `known_hosts`: an
//! unknown test host is trusted only inside the temp directory used here.
//!
//! Required:
//! `SCAMPI_TEST_SSH_HOST`, `SCAMPI_TEST_SSH_USER`, and either
//! `SCAMPI_TEST_SSH_PASSWORD` or `SCAMPI_TEST_SSH_KEY`.
//! Optional: `SCAMPI_TEST_SSH_PORT` (default 22),
//! `SCAMPI_TEST_SSH_PASSPHRASE`.
//!
//! ```text
//! SCAMPI_TEST_SSH_HOST=... SCAMPI_TEST_SSH_USER=... \
//! SCAMPI_TEST_SSH_PASSWORD=... \
//! cargo test -p scampi-ssh --test live -- --ignored
//! ```

use std::path::PathBuf;
use std::time::{Duration, Instant};

use scampi_ssh::{STATUS_CONNECTED, SshAuth, SshConfig, SshSession};
use tokio::runtime::Handle;

fn env(name: &str) -> String {
    std::env::var(name).unwrap_or_else(|_| panic!("{name} must be set"))
}

fn config(known_hosts: PathBuf) -> SshConfig {
    let key = std::env::var("SCAMPI_TEST_SSH_KEY").ok();
    let auth = if let Some(path) = key {
        SshAuth::Key {
            path: PathBuf::from(path),
            passphrase: std::env::var("SCAMPI_TEST_SSH_PASSPHRASE").ok(),
        }
    } else {
        SshAuth::Password(env("SCAMPI_TEST_SSH_PASSWORD"))
    };
    let port = std::env::var("SCAMPI_TEST_SSH_PORT")
        .ok()
        .and_then(|value| value.parse().ok())
        .unwrap_or(22);
    SshConfig::new(
        env("SCAMPI_TEST_SSH_HOST"),
        port,
        env("SCAMPI_TEST_SSH_USER"),
        auth,
        120,
        32,
    )
    .with_known_hosts_path(known_hosts)
}

async fn wait_for(session: &SshSession, status: u8, timeout: Duration) -> bool {
    let deadline = Instant::now() + timeout;
    while Instant::now() < deadline {
        if session.status() == status {
            return true;
        }
        tokio::time::sleep(Duration::from_millis(25)).await;
    }
    false
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
#[ignore = "requires SCAMPI_TEST_SSH_HOST/USER and password or key"]
async fn live_ssh_exec_and_sftp_read() {
    let dir = tempfile::tempdir().unwrap();
    let known_hosts = dir.path().join("known_hosts");

    let mut session =
        SshSession::connect(config(known_hosts.clone()), &Handle::current(), None).unwrap();
    if !wait_for(&session, STATUS_CONNECTED, Duration::from_secs(10)).await {
        let pending = session
            .pending_host_key()
            .expect("connection failed without a pending host key");
        assert!(!pending.changed, "live host key changed unexpectedly");
        assert!(session.trust_pending_host_key());
        drop(session);
        session = SshSession::connect(config(known_hosts), &Handle::current(), None).unwrap();
        assert!(
            wait_for(&session, STATUS_CONNECTED, Duration::from_secs(10)).await,
            "error={:?}",
            session.error()
        );
    }

    let output = session
        .exec_client()
        .exec("printf scampi-live")
        .await
        .expect("remote exec failed");
    assert_eq!(output.trim(), "scampi-live");

    let listing = session
        .sftp_client()
        .expect("sftp client")
        .list(".")
        .await
        .expect("SFTP listing failed");
    assert!(listing.path.starts_with('/'), "listing path not canonical");
    assert!(
        listing.entries.iter().any(|entry| !entry.name.is_empty()),
        "SFTP listing was empty"
    );

    session.close();
}
