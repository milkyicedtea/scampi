//! `bw` driven through a stub script (no `PATH` change, no OS keyring).
#![cfg(unix)]

use std::os::unix::fs::PermissionsExt;

use scampi_bitwarden::{BwCli, BwClient, Login, TWO_FACTOR_PREFIX};
use scampi_credentials::{Keyring, MemoryBackend};

const STUB: &str = r#"#!/bin/sh
case "$1" in
  config) exit 0 ;;
  login)
    read -r password
    if [ "$password" = "master" ]; then echo "session-token"; exit 0; fi
    echo "Two-step login code required" >&2
    exit 1 ;;
  sync)
    [ "$BW_SESSION" = "session-token" ] || exit 3
    echo "first line" >&2
    echo "Not logged in." >&2
    exit 1 ;;
esac
exit 2
"#;

fn login(password: &str) -> Login<'_> {
    Login {
        server: "",
        email: "me@example.com",
        password,
        cloud: true,
        method: None,
        code: None,
    }
}

// One test function: the stub is written and closed before any child is
// spawned, so no concurrent fork can keep it open for writing (ETXTBSY).
#[tokio::test]
async fn stub_cli_login_session_and_errors() {
    let dir = tempfile::tempdir().unwrap();
    let stub = dir.path().join("bw");
    std::fs::write(&stub, STUB).unwrap();
    std::fs::set_permissions(&stub, std::fs::Permissions::from_mode(0o755)).unwrap();
    let keyring = Keyring::new(MemoryBackend::new());

    // The session printed by `login` is saved and passed through BW_SESSION.
    let client = BwClient::connect_with(BwCli::at(&stub), &keyring, &login("master"))
        .await
        .unwrap();
    assert_eq!(
        keyring.secret("bw_session").await,
        Ok(Some("session-token".to_owned()))
    );
    // A non-zero exit reports the last stderr line.
    assert_eq!(client.sync().await, Err("Not logged in.".to_owned()));

    // A login asking for a second factor keeps the prefix contract.
    let error = BwClient::connect_with(BwCli::at(&stub), &keyring, &login("wrong"))
        .await
        .err()
        .unwrap();
    assert_eq!(
        error,
        format!("{TWO_FACTOR_PREFIX}Two-step login code required")
    );

    let missing = BwClient::connect_with(
        BwCli::at(dir.path().join("missing")),
        &keyring,
        &login("master"),
    )
    .await
    .err()
    .unwrap();
    assert_eq!(missing, "Bitwarden CLI (`bw`) non installato");
}
