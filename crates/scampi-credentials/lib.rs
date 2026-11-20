//! OS keyring access with legacy Python service fallback.
//!
//! New entries use service `scampi`; reads fall back to the Python service
//! `remmona` (in Python `keyring`'s Windows layout on Windows) and copy the
//! value forward. Deletes remove both, because connection ids are reused.
//! Failures never block the app: callers fall back to an interactive prompt.
//!
//! [`CredentialStore`] is the sync implementation over any
//! [`CredentialBackend`]; [`Keyring`] is the async API the app uses
//! ([`system`] for the OS keyring).

use std::collections::HashMap;
use std::sync::{Arc, LazyLock, Mutex};
use std::time::Duration;

use log::{debug, warn};
use tokio::sync::Semaphore;

use keyring::Entry;

pub const SERVICE: &str = "scampi";
pub const LEGACY_SERVICE: &str = "remmona";

/// Backend seam used by tests and by the real OS keyring.
pub trait CredentialBackend: Send + Sync {
    fn get(&self, service: &str, account: &str) -> Option<String>;
    fn set(&self, service: &str, account: &str, value: &str) -> bool;
    fn delete(&self, service: &str, account: &str);
}

#[derive(Debug, Clone, Copy, Default)]
pub struct SystemBackend;

impl CredentialBackend for SystemBackend {
    fn get(&self, service: &str, account: &str) -> Option<String> {
        read_service(service, account)
    }

    fn set(&self, service: &str, account: &str, value: &str) -> bool {
        write_service(service, account, value)
    }

    fn delete(&self, service: &str, account: &str) {
        delete_service(service, account);
    }
}

/// In-memory backend for tests and for environments without a keyring.
#[derive(Debug, Default)]
pub struct MemoryBackend {
    entries: Mutex<HashMap<(String, String), String>>,
}

impl MemoryBackend {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn insert(&self, service: &str, account: &str, value: &str) {
        self.entries
            .lock()
            .expect("memory credential store")
            .insert((service.to_owned(), account.to_owned()), value.to_owned());
    }

    pub fn contains(&self, service: &str, account: &str) -> bool {
        self.entries
            .lock()
            .expect("memory credential store")
            .contains_key(&(service.to_owned(), account.to_owned()))
    }
}

impl CredentialBackend for MemoryBackend {
    fn get(&self, service: &str, account: &str) -> Option<String> {
        self.entries
            .lock()
            .expect("memory credential store")
            .get(&(service.to_owned(), account.to_owned()))
            .cloned()
    }

    fn set(&self, service: &str, account: &str, value: &str) -> bool {
        self.entries
            .lock()
            .expect("memory credential store")
            .insert((service.to_owned(), account.to_owned()), value.to_owned());
        true
    }

    fn delete(&self, service: &str, account: &str) {
        self.entries
            .lock()
            .expect("memory credential store")
            .remove(&(service.to_owned(), account.to_owned()));
    }
}

/// Keyring operations implemented over any [`CredentialBackend`].
pub struct CredentialStore<B> {
    backend: B,
}

impl<B: CredentialBackend> CredentialStore<B> {
    pub fn new(backend: B) -> Self {
        Self { backend }
    }

    pub fn backend(&self) -> &B {
        &self.backend
    }

    pub fn password(&self, connection_id: i64) -> Option<String> {
        self.read(&account_password(connection_id))
    }

    pub fn set_password(&self, connection_id: i64, password: &str) -> bool {
        self.write(&account_password(connection_id), password)
    }

    pub fn delete_password(&self, connection_id: i64) {
        self.delete(&account_password(connection_id));
    }

    /// The stored passphrase; `Some("")` is a stored empty value meaning
    /// "this key needs no passphrase; do not ask again".
    pub fn passphrase(&self, key_path: &str) -> Option<String> {
        self.read(&account_passphrase(key_path))
    }

    pub fn set_passphrase(&self, key_path: &str, passphrase: &str) -> bool {
        self.write(&account_passphrase(key_path), passphrase)
    }

    pub fn delete_passphrase(&self, key_path: &str) {
        self.delete(&account_passphrase(key_path));
    }

    pub fn secret(&self, name: &str) -> Option<String> {
        self.read(&account_secret(name))
    }

    pub fn set_secret(&self, name: &str, value: &str) -> bool {
        self.write(&account_secret(name), value)
    }

    fn read(&self, account: &str) -> Option<String> {
        if let Some(value) = self.backend.get(SERVICE, account) {
            return Some(value);
        }
        let legacy = self.backend.get(LEGACY_SERVICE, account)?;
        debug!("migrating legacy keyring entry {account}");
        let _ = self.backend.set(SERVICE, account, &legacy);
        Some(legacy)
    }

    fn write(&self, account: &str, value: &str) -> bool {
        let ok = self.backend.set(SERVICE, account, value);
        if !ok {
            warn!("could not save keyring entry {account}");
        }
        ok
    }

    fn delete(&self, account: &str) {
        self.backend.delete(SERVICE, account);
        self.backend.delete(LEGACY_SERVICE, account);
    }
}

/// Upper bound for one keyring call, including the wait for the previous
/// call: a locked keyring waiting on an unlock prompt must not hang a flow.
pub const KEYRING_TIMEOUT: Duration = Duration::from_secs(60);

#[derive(Debug, Clone, Copy, PartialEq, Eq, thiserror::Error)]
pub enum CredentialError {
    /// The call, or the queue in front of it, exceeded the timeout. The
    /// blocking backend call keeps running (and keeps later calls waiting)
    /// until it returns.
    #[error("keyring non risponde")]
    Timeout,
    /// The backend refused the write (no keyring service, read-back
    /// mismatch, …).
    #[error("keyring non disponibile")]
    Unavailable,
    /// The blocking task panicked or was aborted.
    #[error("operazione keyring interrotta")]
    Join,
}

pub type Result<T, E = CredentialError> = std::result::Result<T, E>;

/// Async front end of a [`CredentialStore`].
///
/// Every call runs the sync store on a tokio blocking thread, one call at a
/// time (keyring 3.6 warns that concurrent D-Bus access may fail), bounded
/// by a timeout. Must be awaited inside a tokio runtime. Reads keep the
/// `Option` semantics of the store; writes report a refused write as
/// [`CredentialError::Unavailable`].
pub struct Keyring<B> {
    store: Arc<CredentialStore<B>>,
    permit: Arc<Semaphore>,
    timeout: Duration,
}

impl<B: CredentialBackend + 'static> Keyring<B> {
    pub fn new(backend: B) -> Self {
        Self::with_timeout(backend, KEYRING_TIMEOUT)
    }

    pub fn with_timeout(backend: B, timeout: Duration) -> Self {
        Self {
            store: Arc::new(CredentialStore::new(backend)),
            permit: Arc::new(Semaphore::new(1)),
            timeout,
        }
    }

    /// The sync store underneath, e.g. to inspect a test backend.
    pub fn store(&self) -> &CredentialStore<B> {
        &self.store
    }

    pub async fn password(&self, connection_id: i64) -> Result<Option<String>> {
        self.run(move |store| store.password(connection_id)).await
    }

    pub async fn set_password(&self, connection_id: i64, password: &str) -> Result<()> {
        let password = password.to_owned();
        self.write(move |store| store.set_password(connection_id, &password))
            .await
    }

    pub async fn delete_password(&self, connection_id: i64) -> Result<()> {
        self.run(move |store| store.delete_password(connection_id))
            .await
    }

    /// The stored passphrase of `key_path`. `Some("")` is the stored
    /// "this key needs no passphrase; do not ask again" marker.
    pub async fn passphrase(&self, key_path: &str) -> Result<Option<String>> {
        let key_path = key_path.to_owned();
        self.run(move |store| store.passphrase(&key_path)).await
    }

    pub async fn set_passphrase(&self, key_path: &str, passphrase: &str) -> Result<()> {
        let (key_path, passphrase) = (key_path.to_owned(), passphrase.to_owned());
        self.write(move |store| store.set_passphrase(&key_path, &passphrase))
            .await
    }

    pub async fn delete_passphrase(&self, key_path: &str) -> Result<()> {
        let key_path = key_path.to_owned();
        self.run(move |store| store.delete_passphrase(&key_path))
            .await
    }

    pub async fn secret(&self, name: &str) -> Result<Option<String>> {
        let name = name.to_owned();
        self.run(move |store| store.secret(&name)).await
    }

    pub async fn set_secret(&self, name: &str, value: &str) -> Result<()> {
        let (name, value) = (name.to_owned(), value.to_owned());
        self.write(move |store| store.set_secret(&name, &value))
            .await
    }

    async fn write<F>(&self, work: F) -> Result<()>
    where
        F: FnOnce(&CredentialStore<B>) -> bool + Send + 'static,
    {
        if self.run(work).await? {
            Ok(())
        } else {
            Err(CredentialError::Unavailable)
        }
    }

    async fn run<T, F>(&self, work: F) -> Result<T>
    where
        T: Send + 'static,
        F: FnOnce(&CredentialStore<B>) -> T + Send + 'static,
    {
        let store = Arc::clone(&self.store);
        let permit = Arc::clone(&self.permit);
        let call = async move {
            // The semaphore is never closed.
            let permit = permit
                .acquire_owned()
                .await
                .map_err(|_| CredentialError::Join)?;
            // The permit moves into the blocking task: a caller that times
            // out must not let the next call run beside a hung one.
            tokio::task::spawn_blocking(move || {
                let _permit = permit;
                work(&store)
            })
            .await
            .map_err(|_| CredentialError::Join)
        };
        tokio::time::timeout(self.timeout, call)
            .await
            .unwrap_or(Err(CredentialError::Timeout))
    }
}

static SYSTEM: LazyLock<Keyring<SystemBackend>> = LazyLock::new(|| Keyring::new(SystemBackend));

/// The OS keyring, shared by the whole process (one permit for every call).
pub fn system() -> &'static Keyring<SystemBackend> {
    &SYSTEM
}

fn read_service(service: &str, account: &str) -> Option<String> {
    #[cfg(windows)]
    if service == LEGACY_SERVICE {
        return read_python_windows(account);
    }
    let entry = match Entry::new(service, account) {
        Ok(entry) => entry,
        Err(error) => {
            debug!("keyring open {service}/{account}: {error}");
            return None;
        }
    };
    match entry.get_password() {
        Ok(value) => Some(value),
        Err(error) => {
            debug!("keyring read {service}/{account}: {error}");
            None
        }
    }
}

/// Python `keyring` on Windows stores the newest entry of a service at
/// TargetName `remmona` (UserName = account) and moves older ones to
/// `<account>@remmona`; keyring-rs would look for `<account>.remmona`.
#[cfg(windows)]
fn read_python_windows(account: &str) -> Option<String> {
    let compound = format!("{account}@{LEGACY_SERVICE}");
    if let Some(value) = Entry::new_with_target(&compound, LEGACY_SERVICE, account)
        .ok()
        .and_then(|entry| entry.get_password().ok())
    {
        return Some(value);
    }
    let entry = Entry::new_with_target(LEGACY_SERVICE, LEGACY_SERVICE, account).ok()?;
    let stored = entry
        .get_credential()
        .downcast_ref::<keyring::windows::WinCredential>()?
        .get_credential()
        .ok()?;
    // That single slot holds whichever account Python saved last.
    if stored.username != account {
        return None;
    }
    entry.get_password().ok()
}

#[cfg(windows)]
fn delete_python_windows(account: &str) {
    let compound = format!("{account}@{LEGACY_SERVICE}");
    if let Ok(entry) = Entry::new_with_target(&compound, LEGACY_SERVICE, account) {
        let _ = entry.delete_credential();
    }
    let Ok(entry) = Entry::new_with_target(LEGACY_SERVICE, LEGACY_SERVICE, account) else {
        return;
    };
    let owned = entry
        .get_credential()
        .downcast_ref::<keyring::windows::WinCredential>()
        .and_then(|credential| credential.get_credential().ok())
        .is_some_and(|stored| stored.username == account);
    if owned {
        let _ = entry.delete_credential();
    }
}

fn write_service(service: &str, account: &str, value: &str) -> bool {
    let entry = match Entry::new(service, account) {
        Ok(entry) => entry,
        Err(error) => {
            debug!("keyring open {service}/{account}: {error}");
            return false;
        }
    };
    if let Err(error) = entry.set_password(value) {
        debug!("keyring write {service}/{account}: {error}");
        return false;
    }
    match entry.get_password() {
        Ok(read_back) if read_back == value => true,
        Ok(_) => {
            warn!("keyring read-back mismatch for {service}/{account}");
            false
        }
        Err(error) => {
            debug!("keyring read-back {service}/{account}: {error}");
            false
        }
    }
}

fn delete_service(service: &str, account: &str) {
    #[cfg(windows)]
    if service == LEGACY_SERVICE {
        delete_python_windows(account);
        return;
    }
    match Entry::new(service, account) {
        Ok(entry) => {
            if let Err(error) = entry.delete_credential() {
                debug!("keyring delete {service}/{account}: {error}");
            }
        }
        Err(error) => debug!("keyring open {service}/{account}: {error}"),
    }
}

pub fn account_password(connection_id: i64) -> String {
    format!("conn_{connection_id}")
}

pub fn account_passphrase(key_path: &str) -> String {
    format!("key_{}", key_path.replace('/', "_"))
}

pub fn account_secret(name: &str) -> String {
    format!("secret_{name}")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn account_names_match_python() {
        assert_eq!(account_password(42), "conn_42");
        assert_eq!(
            account_passphrase("/home/me/.ssh/id_ed25519"),
            "key__home_me_.ssh_id_ed25519"
        );
        assert_eq!(
            account_secret("bw_refresh_token"),
            "secret_bw_refresh_token"
        );
    }
}
