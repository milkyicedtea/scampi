use scampi_credentials::{
    CredentialBackend, CredentialStore, LEGACY_SERVICE, MemoryBackend, SERVICE,
};

fn store() -> CredentialStore<MemoryBackend> {
    CredentialStore::new(MemoryBackend::new())
}

#[test]
fn save_get_and_delete_password() {
    let store = store();
    assert!(store.set_password(1, "my_password"));
    assert_eq!(store.password(1).as_deref(), Some("my_password"));
    store.delete_password(1);
    assert_eq!(store.password(1), None);
}

#[test]
fn missing_password_is_none() {
    assert_eq!(store().password(99), None);
}

#[test]
fn save_and_get_passphrase() {
    let store = store();
    assert!(store.set_passphrase("/home/user/.ssh/id_rsa", "passphrase123"));
    assert_eq!(
        store.passphrase("/home/user/.ssh/id_rsa").as_deref(),
        Some("passphrase123")
    );
    assert!(store.has_passphrase("/home/user/.ssh/id_rsa"));
    assert!(!store.has_passphrase("/home/user/.ssh/id_ed25519"));
}

#[test]
fn empty_passphrase_marks_the_key_as_not_needing_one() {
    let store = store();
    assert!(store.set_passphrase("/home/user/.ssh/id_ed25519", ""));
    assert_eq!(
        store.passphrase("/home/user/.ssh/id_ed25519").as_deref(),
        Some("")
    );
    assert!(store.has_passphrase("/home/user/.ssh/id_ed25519"));
    store.delete_passphrase("/home/user/.ssh/id_ed25519");
    assert_eq!(store.passphrase("/home/user/.ssh/id_ed25519"), None);
    assert!(!store.has_passphrase("/home/user/.ssh/id_ed25519"));
}

#[test]
fn save_get_and_delete_secret() {
    let store = store();
    assert!(store.set_secret("sync_token", "tok_abc123"));
    assert_eq!(store.secret("sync_token").as_deref(), Some("tok_abc123"));
    store.delete_password(0);
    assert!(store.secret("sync_token").is_some());
}

#[test]
fn missing_secret_is_none() {
    assert_eq!(store().secret("nonexistent_key"), None);
}

#[test]
fn secret_and_connection_password_do_not_collide() {
    let store = store();
    store.set_secret("foo", "segreto");
    store.set_password(0, "password_conn");
    assert_eq!(store.secret("foo").as_deref(), Some("segreto"));
    assert_eq!(store.password(0).as_deref(), Some("password_conn"));
    assert!(store.set_secret("nonexistent_key", "x"));
    store.delete_password(0);
    assert_eq!(store.secret("foo").as_deref(), Some("segreto"));
}

#[test]
fn legacy_service_value_is_migrated_to_scampi() {
    let backend = MemoryBackend::new();
    backend.insert(LEGACY_SERVICE, "conn_7", "legacy");
    let store = CredentialStore::new(backend);
    assert_eq!(store.password(7).as_deref(), Some("legacy"));
    assert_eq!(store.password(7).as_deref(), Some("legacy"));
}

struct UnavailableBackend;

impl CredentialBackend for UnavailableBackend {
    fn get(&self, _service: &str, _account: &str) -> Option<String> {
        None
    }

    fn set(&self, _service: &str, _account: &str, _value: &str) -> bool {
        false
    }

    fn delete(&self, _service: &str, _account: &str) {}
}

#[test]
fn unavailable_keyring_returns_none_without_panicking() {
    let store = CredentialStore::new(UnavailableBackend);
    assert!(!store.set_password(1, "pwd"));
    assert_eq!(store.password(1), None);
}

#[test]
fn writes_use_scampi_service_only() {
    let backend = MemoryBackend::new();
    let store = CredentialStore::new(backend);
    store.set_password(3, "pwd");
    assert!(store.backend().contains(SERVICE, "conn_3"));
    assert!(!store.backend().contains(LEGACY_SERVICE, "conn_3"));
}
