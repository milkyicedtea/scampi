//! Opt-in live Vaultwarden/Bitwarden tests.
//!
//! These tests never log in or write to the vault. Prepare an unlocked `bw`
//! session token, then run:
//!
//! ```text
//! SCAMPI_TEST_BW_SESSION=... cargo test -p scampi-bitwarden --test live -- --ignored
//! ```
//!
//! For Vaultwarden, point the CLI at the server first:
//! `bw config server https://vault.example.com`.

use scampi_bitwarden::{BwClient, available};

#[tokio::test]
#[ignore = "requires SCAMPI_TEST_BW_SESSION from an unlocked bw CLI"]
async fn live_vault_sync_and_read_items() {
    assert!(available(), "bw CLI is not installed");
    let session = std::env::var("SCAMPI_TEST_BW_SESSION")
        .expect("SCAMPI_TEST_BW_SESSION must contain an unlocked session token");
    let client = BwClient::from_session(session);
    client.sync().await.expect("bw sync failed");
    let items = client.list_items().await.expect("bw list items failed");
    assert!(items.iter().all(serde_json::Value::is_object));
}
