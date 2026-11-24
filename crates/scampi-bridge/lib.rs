//! C ABI bridge consumed by the Qt Widgets desktop shell.
//!
//! Every JSON-returning function returns a heap-allocated string. The caller
//! owns it and must release it with `scampi_string_free`.
//!
//! Database access goes through the pool opened by [`scampi_init`] and
//! closed by [`scampi_shutdown`]. I/O functions (database, keyring,
//! settings writes, XPipe, SSH keys, Bitwarden) are asynchronous (see
//! [`request`]): they return a [`ScampiRequest`] handle and report through
//! a [`ScampiCallback`].
#![allow(clippy::not_unsafe_ptr_arg_deref)]

#[cfg(test)]
#[path = "bridge_tests.rs"]
mod contract_tests;
mod request;

use std::ffi::{CStr, CString, c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::{Path, PathBuf};
use std::ptr;
use std::slice;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, LazyLock, Mutex, PoisonError, RwLock};

use base64::Engine as _;
use serde::{Deserialize, Serialize};

use scampi_bitwarden::{
    BwClient, Login, auto_sync as bitwarden_auto_sync, available as bitwarden_available,
    delete_remote_connection as bitwarden_delete_remote_connection, sync_connections,
};
use scampi_core::paths::AppPaths;
use scampi_core::settings::{SavedTunnel, Settings, load_or_migrate, save};
use scampi_credentials::CredentialError;
use scampi_network::{collect_netinfo, tailscale_down_sync, tailscale_set, tailscale_status};
use scampi_rdp::{RdpConfig, RdpSession, classify_exit_with_backend};
use scampi_reachability::{Reachability, Target, host_key_fingerprint};
use scampi_ssh::{
    ExecClient, JumpHost, PasteItem, SftpClient, SftpFactory, SshAuth, SshConfig, SshSession,
    TransferKind, TransferProgress, delete_key, export_public_key, generate_key, import_key,
    inspect_key,
};
use scampi_storage::{
    Connection, ConnectionInput, Group, ReviewMark, SqliteConnection, Storage, StorageError, Tag,
    ops,
};
use scampi_terminal::{TerminalCell, TerminalFrame, TerminalSession};
use scampi_xpipe::{RdpClient, detect_rdp_client, read_vault};

use request::{PANIC_MESSAGE, ScampiNotify, block_on, runtime_handle, spawn_request};
pub use request::{
    SCAMPI_REQUEST_CANCELLED, SCAMPI_REQUEST_DONE, ScampiCallback, ScampiRequest,
    scampi_request_cancel, scampi_request_free,
};

#[derive(Debug, Serialize)]
struct ApiResponse<T> {
    ok: bool,
    data: Option<T>,
    error: Option<String>,
}

impl<T> ApiResponse<T> {
    fn ok(data: T) -> Self {
        Self {
            ok: true,
            data: Some(data),
            error: None,
        }
    }

    fn error(message: impl Into<String>) -> Self {
        Self {
            ok: false,
            data: None,
            error: Some(message.into()),
        }
    }
}

#[derive(Debug, Serialize)]
struct Snapshot {
    database: String,
    exists: bool,
    connections: Vec<Connection>,
    groups: Vec<Group>,
    tags: Vec<Tag>,
    /// Process-wide, monotonic: a higher value never holds older data.
    generation: u64,
}

/// `data` of every async mutation: its own result plus the snapshot read
/// right after it in the same task.
#[derive(Debug, Serialize)]
struct MutationDto<T> {
    result: T,
    snapshot: Snapshot,
}

#[derive(Debug, Serialize)]
struct InitDto {
    database: String,
}

#[derive(Debug, Serialize)]
struct PathsDto {
    data_dir: String,
    config_dir: String,
    log_dir: String,
    database: String,
    settings: String,
    legacy_database: String,
    legacy_settings: String,
}

#[derive(Debug, Serialize)]
struct SettingsDto {
    settings: Settings,
    settings_path: String,
    migration: String,
}

#[derive(Debug, Deserialize)]
struct SettingsPatch {
    theme: Option<String>,
    terminal_colors: Option<String>,
    terminal_scheme: Option<String>,
    terminal_font: Option<String>,
    terminal_font_size: Option<u32>,
    window_width: Option<u32>,
    window_height: Option<u32>,
    splitter_sizes: Option<Vec<u32>>,
    confirm_delete: Option<bool>,
    bitwarden_verify_ssl: Option<bool>,
    bitwarden_cloud: Option<bool>,
    bitwarden_url: Option<String>,
    bitwarden_email: Option<String>,
    ssh_keepalive_seconds: Option<u32>,
    ssh_legacy_algorithms: Option<bool>,
    ssh_tmux: Option<bool>,
    ssh_legacy_tmux: Option<bool>,
    sftp_mirror_search: Option<bool>,
    sidebar_collapsed_groups: Option<Vec<i64>>,
    managed_keys: Option<Vec<String>>,
    saved_tunnels: Option<Vec<SavedTunnel>>,
}

#[derive(Debug, Serialize)]
struct IdDto {
    id: i64,
}

#[derive(Debug, Serialize)]
struct ExportDto<'a> {
    format: &'static str,
    version: u32,
    connections: &'a [Connection],
    groups: &'a [Group],
    tags: &'a [Tag],
}

#[derive(Debug, Deserialize)]
struct ImportGroup {
    #[serde(default)]
    id: Option<i64>,
    name: String,
}

#[derive(Debug, Deserialize)]
struct ImportPayload {
    #[serde(default)]
    connections: Vec<ConnectionInput>,
    #[serde(default)]
    groups: Vec<ImportGroup>,
}

#[derive(Debug, Serialize)]
struct ImportResult {
    connections: usize,
    groups: usize,
    skipped: usize,
}

#[derive(Debug, Deserialize)]
struct PasteItemDto {
    name: String,
    data_base64: Option<String>,
    local_path: Option<String>,
}

#[derive(Debug, Deserialize)]
struct ConnectJump {
    host: String,
    port: u16,
    username: String,
    #[serde(default)]
    auth_type: String,
    password: Option<String>,
    key_path: Option<String>,
    passphrase: Option<String>,
}

#[derive(Debug, Deserialize)]
struct ConnectConfig {
    host: String,
    port: u16,
    username: String,
    #[serde(default)]
    auth_type: String,
    password: Option<String>,
    key_path: Option<String>,
    passphrase: Option<String>,
    cols: u32,
    rows: u32,
    #[serde(default)]
    connection_id: i64,
    #[serde(default)]
    keepalive_seconds: u32,
    #[serde(default)]
    legacy_algorithms: bool,
    #[serde(default)]
    legacy_tmux: bool,
    /// Missing means attach to tmux, as before the setting existed.
    #[serde(default = "default_true")]
    tmux: bool,
    jump: Option<ConnectJump>,
}

fn default_true() -> bool {
    true
}

/// `auth_type` decides, like Remmona: a stored `key_path` is kept when the user
/// switches to password or agent and must then be ignored.
fn auth_from_fields(
    auth_type: &str,
    password: Option<String>,
    key_path: Option<String>,
    passphrase: Option<String>,
) -> SshAuth {
    match (auth_type, key_path) {
        ("key", Some(path)) => {
            return SshAuth::Key {
                path: PathBuf::from(path),
                passphrase,
            };
        }
        ("agent", _) => return SshAuth::Agent,
        _ => {}
    }
    match password {
        Some(password) if auth_type == "keyboard-interactive" => {
            SshAuth::KeyboardInteractive(password)
        }
        Some(password) => SshAuth::Password(password),
        None => SshAuth::Agent,
    }
}

/// Process state set up by [`scampi_init`].
struct AppState {
    storage: Storage,
}

/// Replaced atomically by [`scampi_init`]; requests already running keep
/// the `Arc` they started with.
static APP_STATE: RwLock<Option<Arc<AppState>>> = RwLock::new(None);

const NOT_INITIALISED: &str = "bridge not initialised";

fn app_state() -> Option<Arc<AppState>> {
    APP_STATE
        .read()
        .unwrap_or_else(PoisonError::into_inner)
        .clone()
}

fn require_state(state: Option<Arc<AppState>>) -> Result<Arc<AppState>, String> {
    state.ok_or_else(|| NOT_INITIALISED.to_owned())
}

fn db_error(error: StorageError) -> String {
    error.to_string()
}

static SNAPSHOT_GENERATION: AtomicU64 = AtomicU64::new(0);
/// Orders "pin the read snapshot" with "take a generation", so a higher
/// generation always comes from an equal or newer database state.
static SNAPSHOT_ORDER: Mutex<()> = Mutex::new(());

fn read_snapshot(conn: &mut SqliteConnection, database: &Path) -> Result<Snapshot, String> {
    let tx = conn.transaction().map_err(|error| error.to_string())?;
    let (generation, groups) = {
        let _order = SNAPSHOT_ORDER
            .lock()
            .unwrap_or_else(PoisonError::into_inner);
        // The first read pins the WAL snapshot of this transaction.
        let groups = ops::list_groups(&tx).map_err(db_error)?;
        (
            SNAPSHOT_GENERATION.fetch_add(1, Ordering::SeqCst) + 1,
            groups,
        )
    };
    let connections = ops::list_connections(&tx).map_err(db_error)?;
    let tags = ops::list_tags(&tx).map_err(db_error)?;
    tx.commit().map_err(|error| error.to_string())?;
    Ok(Snapshot {
        database: database.display().to_string(),
        exists: database.is_file(),
        connections,
        groups,
        tags,
        generation,
    })
}

/// Run `work` on a pooled connection of the initialised database.
async fn with_db<T, F>(state: Option<Arc<AppState>>, work: F) -> Result<T, String>
where
    T: Send + 'static,
    F: FnOnce(&mut SqliteConnection, &Path) -> Result<T, String> + Send + 'static,
{
    let state = require_state(state)?;
    let database = state.storage.path().to_path_buf();
    state
        .storage
        .interact(move |conn| work(conn, &database))
        .await
        .map_err(db_error)?
}

/// Run the mutation `work`, then read the new snapshot in the same task.
async fn mutate<T, F>(state: Option<Arc<AppState>>, work: F) -> Result<MutationDto<T>, String>
where
    T: Send + 'static,
    F: FnOnce(&mut SqliteConnection) -> Result<T, String> + Send + 'static,
{
    with_db(state, move |conn, database| {
        let result = work(conn)?;
        let snapshot = read_snapshot(conn, database)?;
        Ok(MutationDto { result, snapshot })
    })
    .await
}

/// Run blocking file work off the runtime workers.
async fn blocking<T, F>(work: F) -> Result<T, String>
where
    T: Send + 'static,
    F: FnOnce() -> Result<T, String> + Send + 'static,
{
    match tokio::task::spawn_blocking(work).await {
        Ok(result) => result,
        Err(error) if error.is_panic() => Err(PANIC_MESSAGE.to_owned()),
        Err(_) => Err("blocking task aborted".to_owned()),
    }
}

/// The settings file is read-modify-written by patches and managed-key
/// manifest updates; `load_or_migrate` may write too and `save` is not
/// atomic. Every async settings access holds this lock.
static SETTINGS_LOCK: LazyLock<Arc<tokio::sync::Mutex<()>>> =
    LazyLock::new(|| Arc::new(tokio::sync::Mutex::new(())));

/// Run settings file work off the runtime workers, serialised with every
/// other settings access. The guard moves into the blocking task, so a
/// cancelled request cannot release it while its write still runs.
async fn with_settings<T, F>(work: F) -> Result<T, String>
where
    T: Send + 'static,
    F: FnOnce() -> Result<T, String> + Send + 'static,
{
    let guard = Arc::clone(&SETTINGS_LOCK).lock_owned().await;
    blocking(move || {
        let _guard = guard;
        work()
    })
    .await
}

/// Settings file and legacy settings file of the current environment.
fn settings_paths() -> Result<(PathBuf, PathBuf), String> {
    let paths = AppPaths::discover().map_err(|error| error.to_string())?;
    Ok((paths.settings(), paths.legacy_settings()))
}

/// Mutation shape for flows whose writes ran outside one `interact`
/// (Bitwarden): `result` plus the snapshot read after them.
async fn with_snapshot<T>(state: Arc<AppState>, result: T) -> Result<MutationDto<T>, String> {
    let snapshot = with_db(Some(state), read_snapshot).await?;
    Ok(MutationDto { result, snapshot })
}

fn default_last_session_path() -> std::result::Result<PathBuf, String> {
    let paths = AppPaths::discover().map_err(|error| error.to_string())?;
    Ok(paths.last_session())
}

fn into_c_string(value: impl Into<String>) -> *mut c_char {
    let text = value.into();
    match CString::new(text) {
        Ok(value) => value.into_raw(),
        Err(_) => CString::new(r#"{"ok":false,"data":null,"error":"response contained NUL"}"#)
            .expect("static JSON")
            .into_raw(),
    }
}

fn respond<T: Serialize>(result: Result<T, String>) -> *mut c_char {
    let response = match result {
        Ok(data) => ApiResponse::ok(data),
        Err(error) => ApiResponse::error(error),
    };
    match serde_json::to_string(&response) {
        Ok(json) => into_c_string(json),
        Err(error) => into_c_string(
            serde_json::json!({
                "ok": false,
                "data": null,
                "error": format!("serialization error: {error}")
            })
            .to_string(),
        ),
    }
}

fn ffi_guard<T, F>(work: F) -> *mut c_char
where
    T: Serialize,
    F: FnOnce() -> Result<T, String>,
{
    match catch_unwind(AssertUnwindSafe(work)) {
        Ok(result) => respond(result),
        Err(_) => respond::<T>(Err(PANIC_MESSAGE.to_owned())),
    }
}

/// NULL and empty strings are `None`.
fn read_c_string(pointer: *const c_char, field: &str) -> Result<Option<String>, String> {
    Ok(read_c_string_raw(pointer, field)?.filter(|value| !value.is_empty()))
}

/// NULL is `None`; an empty string is kept.
fn read_c_string_raw(pointer: *const c_char, field: &str) -> Result<Option<String>, String> {
    if pointer.is_null() {
        return Ok(None);
    }
    let value = unsafe { CStr::from_ptr(pointer) }
        .to_str()
        .map_err(|error| format!("{field} is not valid UTF-8: {error}"))?;
    Ok(Some(value.to_owned()))
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_bridge_version() -> *mut c_char {
    ffi_guard(|| Ok(env!("CARGO_PKG_VERSION").to_owned()))
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_paths() -> *mut c_char {
    ffi_guard(|| {
        let paths = AppPaths::discover().map_err(|error| error.to_string())?;
        Ok(PathsDto {
            data_dir: paths.data_dir.display().to_string(),
            config_dir: paths.config_dir.display().to_string(),
            log_dir: paths.log_dir.display().to_string(),
            database: paths.database().display().to_string(),
            settings: paths.settings().display().to_string(),
            legacy_database: paths.legacy_database().display().to_string(),
            legacy_settings: paths.legacy_settings().display().to_string(),
        })
    })
}

/// Open (creating and migrating if needed) the database and set up the
/// process state every DB call uses. NULL or empty `database_path` selects
/// the default `AppPaths` database.
///
/// Synchronous; call from a non-runtime thread (normally once at startup,
/// before any async DB call). Calling it again replaces the state
/// atomically: requests already in flight finish on the database they
/// started with. Returns the envelope with `data: {"database": "<absolute
/// path>"}`; the caller frees it with `scampi_string_free`.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_init(database_path: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let database = match read_c_string(database_path, "database_path")? {
            Some(path) => std::path::absolute(path).map_err(|error| error.to_string())?,
            None => AppPaths::discover()
                .map_err(|error| error.to_string())?
                .database(),
        };
        let storage = block_on(Storage::open(&database))?.map_err(db_error)?;
        let database = storage.path().display().to_string();
        *APP_STATE.write().unwrap_or_else(PoisonError::into_inner) =
            Some(Arc::new(AppState { storage }));
        log::info!("database aperto: {database}");
        Ok(InitDto { database })
    })
}

/// Close the database at exit: drop the app state and close its pool, so
/// SQLite checkpoints the WAL and removes the `-wal`/`-shm` files.
///
/// Synchronous; call from the Qt thread after the event loop ended (never
/// from a runtime thread), after the last awaited request. Later async DB
/// calls fail with `"bridge not initialised"`. A request still in flight
/// finishes on its connection, which then closes in the background.
/// Calling it without (or after) `scampi_init` does nothing.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_shutdown() {
    let closed = catch_unwind(|| {
        let Some(state) = APP_STATE
            .write()
            .unwrap_or_else(PoisonError::into_inner)
            .take()
        else {
            return;
        };
        match block_on(state.storage.close()) {
            Ok(Ok(())) => log::info!("database chiuso: {}", state.storage.path().display()),
            Ok(Err(error)) => log::warn!("chiusura database: {error}"),
            Err(error) => log::warn!("chiusura database: {error}"),
        }
    });
    if closed.is_err() {
        log::error!("{PANIC_MESSAGE} (scampi_shutdown)");
    }
}

/// Read connections, groups and tags of the initialised database.
///
/// `data`: `{database, exists, connections, groups, tags, generation}`.
/// Returns a never-NULL handle (free with `scampi_request_free`); the result
/// arrives once through `callback` on a runtime thread (see
/// [`ScampiCallback`] for ownership).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_snapshot(
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, with_db(app_state(), read_snapshot))
}

/// Load (creating or migrating if needed) the settings. Synchronous: the
/// window geometry and theme are needed before the first paint. Call from
/// a non-runtime thread; `data`: `{settings, settings_path, migration}`.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_settings() -> *mut c_char {
    ffi_guard(|| {
        let paths = AppPaths::discover().map_err(|error| error.to_string())?;
        let (settings, migration) = load_or_migrate(&paths.settings(), &paths.legacy_settings())
            .map_err(|error| error.to_string())?;
        Ok(SettingsDto {
            settings,
            settings_path: paths.settings().display().to_string(),
            migration: migration_label(&migration),
        })
    })
}

fn migration_label(migration: &scampi_core::settings::SettingsMigration) -> String {
    match migration {
        scampi_core::settings::SettingsMigration::Loaded => "loaded",
        scampi_core::settings::SettingsMigration::Created => "created",
        scampi_core::settings::SettingsMigration::Migrated { .. } => "migrated",
    }
    .to_owned()
}

/// Apply a partial settings update (`patch_json`: object with any of the
/// `SettingsPatch` fields). `data`: `true`.
///
/// Patches and managed-key manifest updates are serialised, so concurrent
/// patches never lose each other's fields; the file work runs off the
/// runtime workers. `patch_json` is copied before returning. Async request:
/// never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_settings_patch(
    patch_json: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let patch = read_c_string(patch_json, "patch_json").and_then(|json| {
        let json = json.ok_or_else(|| "missing settings patch".to_owned())?;
        serde_json::from_str::<SettingsPatch>(&json)
            .map_err(|error| format!("invalid settings patch: {error}"))
    });
    spawn_request(callback, ctx, async move {
        let patch = patch?;
        with_settings(move || {
            let (settings, legacy) = settings_paths()?;
            apply_settings_patch(&settings, &legacy, patch)
        })
        .await
    })
}

/// Read-modify-write of the settings file; run under [`with_settings`].
fn apply_settings_patch(
    settings_path: &Path,
    legacy_path: &Path,
    patch: SettingsPatch,
) -> Result<bool, String> {
    let (mut settings, _) =
        load_or_migrate(settings_path, legacy_path).map_err(|error| error.to_string())?;
    if let Some(theme) = patch.theme {
        settings.theme = scampi_core::settings::Theme::parse(&theme);
    }
    if let Some(colors) = patch.terminal_colors {
        settings.terminal_colors = match colors.trim().to_ascii_lowercase().as_str() {
            "theme" => scampi_core::settings::TerminalColors::Theme,
            "scheme" => scampi_core::settings::TerminalColors::Scheme,
            _ => scampi_core::settings::TerminalColors::Standard,
        };
    }
    if let Some(scheme) = patch.terminal_scheme {
        settings.terminal_scheme = scheme;
    }
    if let Some(font) = patch.terminal_font {
        settings.terminal_font = font;
    }
    if let Some(size) = patch.terminal_font_size {
        settings.terminal_font_size = size.clamp(6, 48);
    }
    if let Some(value) = patch.window_width {
        settings.window_width = value;
    }
    if let Some(value) = patch.window_height {
        settings.window_height = value;
    }
    if let Some(value) = patch.splitter_sizes
        && !value.is_empty()
    {
        settings.splitter_sizes = value;
    }
    if let Some(value) = patch.confirm_delete {
        settings.confirm_delete = value;
    }
    if let Some(value) = patch.bitwarden_verify_ssl {
        settings.bitwarden_verify_ssl = value;
    }
    if let Some(value) = patch.bitwarden_cloud {
        settings.bitwarden_cloud = value;
    }
    if let Some(value) = patch.bitwarden_url {
        settings.bitwarden_url = value;
    }
    if let Some(value) = patch.bitwarden_email {
        settings.bitwarden_email = value;
    }
    if let Some(value) = patch.ssh_keepalive_seconds {
        settings.ssh_keepalive_seconds = value;
    }
    if let Some(value) = patch.ssh_legacy_algorithms {
        settings.ssh_legacy_algorithms = value;
    }
    if let Some(value) = patch.ssh_tmux {
        settings.ssh_tmux = value;
    }
    if let Some(value) = patch.ssh_legacy_tmux {
        settings.ssh_legacy_tmux = value;
    }
    if let Some(value) = patch.sftp_mirror_search {
        settings.sftp_mirror_search = value;
    }
    if let Some(value) = patch.sidebar_collapsed_groups {
        settings.sidebar_collapsed_groups = value;
    }
    if let Some(value) = patch.managed_keys {
        settings.managed_keys = value;
    }
    if let Some(value) = patch.saved_tunnels {
        settings.saved_tunnels = value;
    }
    save(settings_path, &settings).map_err(|error| {
        log::warn!("settings save: {error}");
        error.to_string()
    })?;
    Ok(true)
}

fn keyring_error(error: CredentialError) -> String {
    error.to_string()
}

/// Read the stored password of a connection. `data`: the password, or
/// `null` when none is stored.
///
/// Keyring calls are serialised process-wide and time out after 60 s
/// (`"keyring non risponde"`). Async request: never-NULL handle, one
/// callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_password_get(
    connection_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, async move {
        scampi_credentials::system()
            .password(connection_id)
            .await
            .map_err(keyring_error)
    })
}

/// Store the password of a connection. `data`: `true`; NULL/empty
/// `password` fails with `"password mancante"`.
///
/// `password` is copied before returning. Keyring and request semantics as
/// [`scampi_password_get`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_password_set(
    connection_id: i64,
    password: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let password = read_c_string(password, "password")
        .and_then(|password| password.ok_or_else(|| "password mancante".to_owned()));
    spawn_request(callback, ctx, async move {
        let password = password?;
        scampi_credentials::system()
            .set_password(connection_id, &password)
            .await
            .map_err(keyring_error)?;
        Ok(true)
    })
}

/// Delete the stored password of a connection (also the legacy entry).
/// `data`: `true`.
///
/// Keyring and request semantics as [`scampi_password_get`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_password_delete(
    connection_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, async move {
        scampi_credentials::system()
            .delete_password(connection_id)
            .await
            .map_err(keyring_error)?;
        Ok(true)
    })
}

#[derive(Debug, Serialize)]
struct PassphraseDto {
    /// An entry exists; with an empty `value` it means "the key needs no
    /// passphrase, do not ask".
    present: bool,
    value: String,
}

fn read_key_path(key_path: *const c_char) -> Result<String, String> {
    read_c_string(key_path, "key_path")?.ok_or_else(|| "percorso chiave mancante".to_owned())
}

/// Read the stored passphrase of a private key. `data`: `{"present": bool,
/// "value": string}`.
///
/// `key_path` is copied before returning. Keyring and request semantics as
/// [`scampi_password_get`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_passphrase_get(
    key_path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let key_path = read_key_path(key_path);
    spawn_request(callback, ctx, async move {
        let stored = scampi_credentials::system()
            .passphrase(&key_path?)
            .await
            .map_err(keyring_error)?;
        Ok(PassphraseDto {
            present: stored.is_some(),
            value: stored.unwrap_or_default(),
        })
    })
}

/// Store the passphrase of a private key. `data`: `true`. An empty
/// passphrase is stored as the "needs no passphrase" marker; NULL fails
/// with `"passphrase mancante"`.
///
/// Strings are copied before returning. Keyring and request semantics as
/// [`scampi_password_get`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_passphrase_set(
    key_path: *const c_char,
    passphrase: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let key_path = read_key_path(key_path);
    let passphrase = read_c_string_raw(passphrase, "passphrase")
        .and_then(|passphrase| passphrase.ok_or_else(|| "passphrase mancante".to_owned()));
    spawn_request(callback, ctx, async move {
        let (key_path, passphrase) = (key_path?, passphrase?);
        scampi_credentials::system()
            .set_passphrase(&key_path, &passphrase)
            .await
            .map_err(keyring_error)?;
        Ok(true)
    })
}

/// Delete the stored passphrase of a private key. `data`: `true`.
///
/// `key_path` is copied before returning. Keyring and request semantics as
/// [`scampi_password_get`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_passphrase_delete(
    key_path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let key_path = read_key_path(key_path);
    spawn_request(callback, ctx, async move {
        scampi_credentials::system()
            .delete_passphrase(&key_path?)
            .await
            .map_err(keyring_error)?;
        Ok(true)
    })
}

/// Load one connection (`data`: the connection or `null`).
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_get(
    connection_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(
        callback,
        ctx,
        with_db(app_state(), move |conn, _| {
            ops::get_connection(conn, connection_id).map_err(db_error)
        }),
    )
}

/// Create (`connection_id == 0`) or update a connection from
/// `ConnectionInput` JSON. `data`: `{"result": {"id"}, "snapshot"}`.
///
/// `input_json` is copied before returning. Async request: never-NULL
/// handle, one callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_save(
    input_json: *const c_char,
    connection_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let input = read_c_string(input_json, "input_json").and_then(|json| {
        let json = json.ok_or_else(|| "missing connection JSON".to_owned())?;
        serde_json::from_str::<ConnectionInput>(&json)
            .map_err(|error| format!("invalid connection: {error}"))
    });
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let input = input?;
        mutate(state, move |conn| {
            let id = if connection_id == 0 {
                ops::create_connection(conn, &input).map_err(db_error)?
            } else {
                if !ops::update_connection(conn, connection_id, &input).map_err(db_error)? {
                    return Err(format!("connection {connection_id} not found"));
                }
                // Saving from the dialog is the user's review of imported fields.
                ops::set_review_marks(conn, connection_id, &[]).map_err(db_error)?;
                connection_id
            };
            Ok(IdDto { id })
        })
        .await
    })
}

/// Delete a connection. `data`: `{"result": <deleted: bool>, "snapshot"}`.
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_delete(
    connection_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(
        callback,
        ctx,
        mutate(app_state(), move |conn| {
            ops::delete_connection(conn, connection_id).map_err(db_error)
        }),
    )
}

/// Duplicate a connection. `data`: `{"result": <new id or null>,
/// "snapshot"}`.
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_duplicate(
    connection_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(
        callback,
        ctx,
        mutate(app_state(), move |conn| {
            ops::duplicate_connection(conn, connection_id).map_err(db_error)
        }),
    )
}

/// Pin (`pinned != 0`) or unpin a connection. `data`: `{"result": <changed:
/// bool>, "snapshot"}`.
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_set_pinned(
    connection_id: i64,
    pinned: i32,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(
        callback,
        ctx,
        mutate(app_state(), move |conn| {
            ops::set_pinned(conn, connection_id, pinned != 0).map_err(db_error)
        }),
    )
}

/// Move a connection to `group_id` (negative = no group). `data`:
/// `{"result": <changed: bool>, "snapshot"}`.
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_set_group(
    connection_id: i64,
    group_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let group = if group_id < 0 { None } else { Some(group_id) };
    spawn_request(
        callback,
        ctx,
        mutate(app_state(), move |conn| {
            ops::set_group(conn, connection_id, group).map_err(db_error)
        }),
    )
}

/// Store (or clear, with NULL/empty `message`) the last connection error.
/// `data`: `{"result": <changed: bool>, "snapshot"}`.
///
/// `message` is copied before returning. Async request: never-NULL handle,
/// one callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_set_last_error(
    connection_id: i64,
    message: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let message = read_c_string(message, "message");
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let message = message?;
        mutate(state, move |conn| {
            ops::set_last_error(conn, connection_id, message.as_deref()).map_err(db_error)
        })
        .await
    })
}

/// Create a group. `data`: `{"result": {"id"}, "snapshot"}`.
///
/// `name` is copied before returning. Async request: never-NULL handle, one
/// callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_group_create(
    name: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let name = read_group_name(name);
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let name = name?;
        mutate(state, move |conn| {
            let id = ops::create_group(conn, &name).map_err(db_error)?;
            Ok(IdDto { id })
        })
        .await
    })
}

/// Rename a group. `data`: `{"result": <changed: bool>, "snapshot"}`.
///
/// `name` is copied before returning. Async request: never-NULL handle, one
/// callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_group_rename(
    group_id: i64,
    name: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let name = read_group_name(name);
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let name = name?;
        mutate(state, move |conn| {
            ops::rename_group(conn, group_id, &name).map_err(db_error)
        })
        .await
    })
}

/// Delete a group; its connections become ungrouped. `data`: `{"result":
/// <deleted: bool>, "snapshot"}`.
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_group_delete(
    group_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(
        callback,
        ctx,
        mutate(app_state(), move |conn| {
            ops::delete_group(conn, group_id).map_err(db_error)
        }),
    )
}

fn read_group_name(name: *const c_char) -> Result<String, String> {
    read_c_string(name, "name")?.ok_or_else(|| "missing group name".to_owned())
}

/// Connection ids open at the last exit (`data`: array of ids).
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_last_session_get(
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, blocking(read_last_session))
}

fn read_last_session() -> Result<Vec<i64>, String> {
    let path = default_last_session_path()?;
    if !path.is_file() {
        return Ok(Vec::new());
    }
    let text = std::fs::read_to_string(&path).map_err(|error| error.to_string())?;
    let value: serde_json::Value =
        serde_json::from_str(&text).map_err(|error| error.to_string())?;
    let ids = value
        .get("open_connections")
        .and_then(|value| value.as_array())
        .map(|items| {
            items
                .iter()
                .filter_map(|item| item.as_i64())
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();
    Ok(ids)
}

/// Save the open connection ids (`ids_json`: JSON array). `data`: `true`.
///
/// `ids_json` is copied before returning. Async request: never-NULL handle,
/// one callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_last_session_save(
    ids_json: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let json = read_c_string(ids_json, "ids_json");
    spawn_request(callback, ctx, async move {
        let json = json?.ok_or_else(|| "missing ids JSON".to_owned())?;
        blocking(move || write_last_session(&json)).await
    })
}

fn write_last_session(json: &str) -> Result<bool, String> {
    let ids: Vec<i64> = serde_json::from_str(json).map_err(|error| {
        log::warn!("invalid last-session JSON: {error}");
        format!("invalid last-session JSON: {error}")
    })?;
    let path = default_last_session_path()?;
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent).map_err(|error| {
            log::warn!("last-session directory: {error}");
            error.to_string()
        })?;
    }
    let payload = serde_json::json!({ "open_connections": ids });
    std::fs::write(
        &path,
        serde_json::to_string_pretty(&payload).unwrap_or_default(),
    )
    .map_err(|error| {
        log::warn!("last-session save: {error}");
        error.to_string()
    })?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if let Ok(metadata) = std::fs::metadata(&path) {
            let mut permissions = metadata.permissions();
            permissions.set_mode(0o600);
            let _ = std::fs::set_permissions(&path, permissions);
        }
    }
    Ok(true)
}

/// Export every connection, group and tag (`data`: the export JSON text).
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_export_json(
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(
        callback,
        ctx,
        with_db(app_state(), |conn, _| {
            let data = ops::export_all(conn).map_err(db_error)?;
            let export = ExportDto {
                format: "scampi-export",
                version: 1,
                connections: &data.connections,
                groups: &data.groups,
                tags: &data.tags,
            };
            serde_json::to_string_pretty(&export).map_err(|error| error.to_string())
        }),
    )
}

/// Import connections (and groups) from export JSON or a plain connection
/// array, skipping duplicates. `data`: `{"result": {"connections", "groups",
/// "skipped"}, "snapshot"}`.
///
/// `json` is copied before returning. Async request: never-NULL handle, one
/// callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_import_json(
    json: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let json = read_c_string(json, "json");
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let json = json?.ok_or_else(|| "JSON vuoto".to_owned())?;
        let payload = parse_import_payload(&json)?;
        mutate(state, move |conn| import_payload(conn, payload)).await
    })
}

fn parse_import_payload(json: &str) -> Result<ImportPayload, String> {
    let value: serde_json::Value =
        serde_json::from_str(json).map_err(|error| format!("JSON non valido: {error}"))?;
    if value.is_array() {
        Ok(ImportPayload {
            connections: serde_json::from_value(value)
                .map_err(|error| format!("JSON non valido: {error}"))?,
            groups: Vec::new(),
        })
    } else {
        serde_json::from_value(value).map_err(|error| format!("JSON non valido: {error}"))
    }
}

fn import_payload(conn: &SqliteConnection, payload: ImportPayload) -> Result<ImportResult, String> {
    let mut groups = ops::list_groups(conn).map_err(db_error)?;
    let existing = ops::list_connections(conn).map_err(db_error)?;
    let mut group_count = 0usize;
    let mut group_map = std::collections::HashMap::new();
    for group in &payload.groups {
        let name = group.name.trim();
        if name.is_empty() {
            continue;
        }
        let id = group_id_by_name(conn, &mut groups, name, &mut group_count)?;
        if let Some(exported_id) = group.id {
            group_map.insert(exported_id, id);
        }
    }

    let mut seen: std::collections::HashSet<(String, i64, String, String)> = existing
        .iter()
        .map(|connection| {
            (
                connection.host.clone(),
                connection.port,
                connection.username.clone(),
                connection.name.clone(),
            )
        })
        .collect();
    let mut imported = 0usize;
    let mut skipped = 0usize;
    for mut input in payload.connections {
        input.group = input.group.and_then(|id| group_map.get(&id).copied());
        let identity = (
            input.host.clone(),
            input.port,
            input.username.clone(),
            input.name.clone(),
        );
        if input.name.trim().is_empty() || input.host.trim().is_empty() {
            skipped += 1;
            continue;
        }
        if !seen.insert(identity) {
            skipped += 1;
            continue;
        }
        ops::create_connection(conn, &input).map_err(db_error)?;
        imported += 1;
    }
    Ok(ImportResult {
        connections: imported,
        groups: group_count,
        skipped,
    })
}

/// Existing group with `name`, or a new one (counted in `created`).
fn group_id_by_name(
    conn: &SqliteConnection,
    groups: &mut Vec<Group>,
    name: &str,
    created: &mut usize,
) -> Result<i64, String> {
    if let Some(existing) = groups.iter().find(|candidate| candidate.name == name) {
        return Ok(existing.id);
    }
    let id = ops::create_group(conn, name).map_err(db_error)?;
    groups.push(Group {
        id,
        name: name.to_owned(),
        color: Some("#89b4fa".to_owned()),
        parent_id: None,
    });
    *created += 1;
    Ok(id)
}

#[derive(Debug, Serialize)]
struct XpipeInspectDto {
    /// RDP client XPipe used, as detected (`mstsc` or `remmina`).
    client: RdpClient,
    /// `rdpClientType` from XPipe's preferences; `null` when inferred from the OS.
    xpipe_type: Option<String>,
    ssh: usize,
    rdp: usize,
    unsupported: std::collections::BTreeMap<String, usize>,
}

/// Detect XPipe's RDP client and count what an import would bring in.
/// `data`: `{client, xpipe_type, ssh, rdp, unsupported}`.
///
/// The vault is read (Argon2id key derivation) off the runtime workers.
/// `storage_dir` is copied before returning. Async request: never-NULL
/// handle, one callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_xpipe_inspect(
    storage_dir: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let dir = read_xpipe_dir(storage_dir);
    spawn_request(callback, ctx, async move {
        let dir = dir?;
        blocking(move || inspect_xpipe_vault(Path::new(&dir))).await
    })
}

fn read_xpipe_dir(storage_dir: *const c_char) -> Result<String, String> {
    read_c_string(storage_dir, "storage_dir")?.ok_or_else(|| "Cartella XPipe mancante".to_owned())
}

fn inspect_xpipe_vault(dir: &Path) -> Result<XpipeInspectDto, String> {
    let detection = detect_rdp_client(dir);
    let vault = read_vault(dir, detection.client).map_err(|error| error.to_string())?;
    let rdp = vault
        .connections
        .iter()
        .filter(|connection| connection.input.connection_type == "rdp")
        .count();
    Ok(XpipeInspectDto {
        client: detection.client,
        xpipe_type: detection.xpipe_type,
        ssh: vault.connections.len() - rdp,
        rdp,
        unsupported: vault.unsupported,
    })
}

#[derive(Debug, Default, Serialize)]
struct XpipeImportResult {
    connections: usize,
    groups: usize,
    skipped: usize,
    unsupported: usize,
    /// Imported connections carrying review marks.
    review: usize,
    credentials_failed: usize,
}

/// A credential of an imported connection, stored after the DB work.
enum ImportedSecret {
    Password {
        connection_id: i64,
        password: String,
    },
    Passphrase {
        key_path: String,
        passphrase: String,
    },
}

/// Import SSH and RDP entries from an XPipe `storage` directory.
/// `data`: `{"result": {connections, groups, skipped, unsupported, review,
/// credentials_failed}, "snapshot"}`.
///
/// `rdp_client` is `"mstsc"` or `"remmina"`: the client XPipe launched RDP
/// entries with, as confirmed by the user. The vault is read off the
/// runtime workers, the DB work runs on one pooled connection, then the
/// passwords/passphrases go to the keyring (serialised, after the DB work;
/// failures are counted in `credentials_failed`). Strings are copied before
/// returning. Async request: never-NULL handle, one callback on a runtime
/// thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_import_xpipe(
    storage_dir: *const c_char,
    rdp_client: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let dir = read_xpipe_dir(storage_dir);
    let client = read_c_string(rdp_client, "rdp_client").and_then(|client| {
        let client = client.ok_or_else(|| "Client RDP mancante".to_owned())?;
        serde_json::from_value::<RdpClient>(serde_json::Value::String(client))
            .map_err(|error| format!("Client RDP non valido: {error}"))
    });
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let (dir, client) = (dir?, client?);
        let state = require_state(state)?;
        let vault = blocking(move || {
            read_vault(Path::new(&dir), client).map_err(|error| error.to_string())
        })
        .await?;
        let MutationDto {
            result: (mut result, secrets),
            snapshot,
        } = mutate(Some(state), move |conn| {
            import_xpipe_vault(conn, vault, client)
        })
        .await?;
        result.credentials_failed = store_imported_secrets(secrets).await;
        Ok(MutationDto { result, snapshot })
    })
}

/// Store the imported credentials; returns how many could not be stored.
/// A keyring that stopped answering fails the rest without waiting for
/// each one to time out.
async fn store_imported_secrets(secrets: Vec<ImportedSecret>) -> usize {
    let keyring = scampi_credentials::system();
    let total = secrets.len();
    let mut failed = 0;
    for (index, secret) in secrets.into_iter().enumerate() {
        let stored = match &secret {
            ImportedSecret::Password {
                connection_id,
                password,
            } => keyring.set_password(*connection_id, password).await,
            ImportedSecret::Passphrase {
                key_path,
                passphrase,
            } => keyring.set_passphrase(key_path, passphrase).await,
        };
        match stored {
            Ok(()) => {}
            Err(CredentialError::Timeout) => {
                log::warn!("Import XPipe: keyring non risponde, credenziali non salvate");
                return failed + (total - index);
            }
            Err(error) => {
                log::warn!("Import XPipe: credenziale non salvata: {error}");
                failed += 1;
            }
        }
    }
    failed
}

/// The DB part of an XPipe import; returns the credentials to store.
fn import_xpipe_vault(
    conn: &SqliteConnection,
    vault: scampi_xpipe::XpipeVault,
    client: RdpClient,
) -> Result<(XpipeImportResult, Vec<ImportedSecret>), String> {
    let mut groups = ops::list_groups(conn).map_err(db_error)?;
    let mut known: std::collections::HashMap<(String, i64, String, String), i64> =
        ops::list_connections(conn)
            .map_err(db_error)?
            .into_iter()
            .map(|connection| {
                (
                    (
                        connection.host,
                        connection.port,
                        connection.username,
                        connection.name,
                    ),
                    connection.id,
                )
            })
            .collect();
    let mut result = XpipeImportResult {
        unsupported: vault.unsupported.values().sum(),
        ..XpipeImportResult::default()
    };
    // XPipe uuid -> Scampi id, including already-present duplicates, so
    // gateways resolve on re-import too.
    let mut ids = std::collections::HashMap::new();
    let mut gateways = Vec::new();
    let mut secrets = Vec::new();
    for connection in vault.connections {
        let mut input = connection.input;
        let identity = (
            input.host.clone(),
            input.port,
            input.username.clone(),
            input.name.clone(),
        );
        if let Some(&existing) = known.get(&identity) {
            ids.insert(connection.uuid, existing);
            result.skipped += 1;
            continue;
        }
        if let Some(name) = &connection.group {
            input.group = Some(group_id_by_name(
                conn,
                &mut groups,
                name,
                &mut result.groups,
            )?);
        }
        let id = ops::create_connection(conn, &input).map_err(db_error)?;
        known.insert(identity, id);
        ids.insert(connection.uuid, id);
        for tag in &connection.tags {
            let tag_id = ops::get_or_create_tag(conn, tag, "#89b4fa").map_err(db_error)?;
            ops::add_tag_to_connection(conn, id, tag_id).map_err(db_error)?;
        }
        if let Some(password) = connection.password {
            secrets.push(ImportedSecret::Password {
                connection_id: id,
                password,
            });
        }
        if let (Some(key_path), Some(passphrase)) = (&input.key_path, connection.key_passphrase) {
            secrets.push(ImportedSecret::Passphrase {
                key_path: key_path.clone(),
                passphrase,
            });
        }
        match connection.gateway {
            Some(gateway) => gateways.push((id, input, gateway, connection.review_marks)),
            None => {
                if !connection.review_marks.is_empty() {
                    ops::set_review_marks(conn, id, &connection.review_marks).map_err(db_error)?;
                    result.review += 1;
                }
            }
        }
        result.connections += 1;
    }
    for (id, mut input, gateway, mut marks) in gateways {
        if let Some(&jump_host_id) = ids.get(&gateway) {
            input.jump_host_id = Some(jump_host_id);
            ops::update_connection(conn, id, &input).map_err(db_error)?;
        } else {
            marks.push(ReviewMark {
                field: "jump_host_id".to_owned(),
                reason: "il jump host di XPipe non è stato importato".to_owned(),
            });
        }
        if !marks.is_empty() {
            ops::set_review_marks(conn, id, &marks).map_err(db_error)?;
            result.review += 1;
        }
    }
    log::info!(
        "Import XPipe ({client:?}): {} connessioni, {} gruppi, {} saltate, {} non supportate, {} da verificare",
        result.connections,
        result.groups,
        result.skipped,
        result.unsupported,
        result.review
    );
    Ok((result, secrets))
}

/// Run under [`with_settings`].
fn managed_keys() -> Result<Vec<String>, String> {
    let (settings_path, legacy_path) = settings_paths()?;
    let (settings, _) =
        load_or_migrate(&settings_path, &legacy_path).map_err(|error| error.to_string())?;
    Ok(settings.managed_keys)
}

/// Run under [`with_settings`].
fn update_managed_keys<F>(update: F) -> Result<(), String>
where
    F: FnOnce(&mut Vec<String>),
{
    let (settings_path, legacy_path) = settings_paths()?;
    let (mut settings, _) =
        load_or_migrate(&settings_path, &legacy_path).map_err(|error| error.to_string())?;
    update(&mut settings.managed_keys);
    settings.managed_keys.sort();
    settings.managed_keys.dedup();
    save(&settings_path, &settings).map_err(|error| error.to_string())
}

/// Inspect every managed key that still exists. `data`: array of key info.
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_keys_list(
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, async {
        let paths = with_settings(managed_keys).await?;
        blocking(move || {
            let mut result = Vec::new();
            for path in paths {
                if Path::new(&path).is_file() {
                    match inspect_key(Path::new(&path)) {
                        Ok(info) => result.push(info),
                        Err(error) => log::warn!("managed SSH key {path}: {error}"),
                    }
                }
            }
            Ok(result)
        })
        .await
    })
}

fn read_key_file(path: *const c_char) -> Result<String, String> {
    read_c_string(path, "path")?.ok_or_else(|| "percorso chiave mancante".to_owned())
}

/// Inspect a private key file. `data`: key info.
///
/// `path` is copied before returning. Async request: never-NULL handle,
/// one callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_inspect(
    path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let path = read_key_file(path);
    spawn_request(callback, ctx, async move {
        let path = path?;
        blocking(move || inspect_key(Path::new(&path))).await
    })
}

/// Generate a managed key at `path` (NULL/empty `algorithm` = ed25519,
/// NULL/empty `passphrase` = unencrypted) and add it to the manifest.
/// `data`: key info.
///
/// Generation runs off the runtime workers; the manifest update is
/// serialised with settings patches. Strings are copied before returning.
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_generate(
    path: *const c_char,
    algorithm: *const c_char,
    passphrase: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let args = (|| {
        let path = read_key_file(path)?;
        let algorithm =
            read_c_string(algorithm, "algorithm")?.unwrap_or_else(|| "ed25519".to_owned());
        let passphrase = read_c_string(passphrase, "passphrase")?;
        Ok::<_, String>((path, algorithm, passphrase))
    })();
    spawn_request(callback, ctx, async move {
        let (path, algorithm, passphrase) = args?;
        let target = path.clone();
        let info =
            blocking(move || generate_key(Path::new(&target), &algorithm, passphrase.as_deref()))
                .await?;
        with_settings(move || update_managed_keys(|keys| keys.push(path))).await?;
        Ok(info)
    })
}

/// Copy the private key `source` to `destination` (re-encrypting with
/// `passphrase` when given) and add it to the manifest. `data`: key info.
///
/// Same execution and ownership rules as [`scampi_key_generate`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_import(
    source: *const c_char,
    destination: *const c_char,
    passphrase: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let args = (|| {
        let source = read_c_string(source, "source")?
            .ok_or_else(|| "chiave di origine mancante".to_owned())?;
        let destination = read_c_string(destination, "destination")?
            .ok_or_else(|| "destinazione mancante".to_owned())?;
        let passphrase = read_c_string(passphrase, "passphrase")?;
        Ok::<_, String>((source, destination, passphrase))
    })();
    spawn_request(callback, ctx, async move {
        let (source, destination, passphrase) = args?;
        let target = destination.clone();
        let info = blocking(move || {
            import_key(
                Path::new(&source),
                Path::new(&target),
                passphrase.as_deref(),
            )
        })
        .await?;
        with_settings(move || update_managed_keys(|keys| keys.push(destination))).await?;
        Ok(info)
    })
}

/// The OpenSSH public key line of a private key. `data`: string.
///
/// `path` is copied before returning. Async request: never-NULL handle,
/// one callback on a runtime thread (see [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_export_public(
    path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let path = read_key_file(path);
    spawn_request(callback, ctx, async move {
        let path = path?;
        blocking(move || export_public_key(Path::new(&path))).await
    })
}

/// Delete a managed key (private and public file) and drop it from the
/// manifest; the manifest is updated even when the files could not be
/// removed. `data`: `true`; a failure of either step is the error.
///
/// Same execution and ownership rules as [`scampi_key_generate`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_delete(
    path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let path = read_key_file(path);
    spawn_request(callback, ctx, async move {
        let path = path?;
        let target = path.clone();
        let removed = blocking(move || delete_key(Path::new(&target))).await;
        if let Err(error) = &removed {
            log::warn!("managed SSH key deletion: {error}");
        }
        with_settings(move || update_managed_keys(|keys| keys.retain(|key| key != &path))).await?;
        removed.map(|()| true)
    })
}

/// Local network state for the dashboard (`data`: the `NetInfo` JSON).
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_network_info(
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, async { Ok(collect_netinfo().await) })
}

/// Tailscale daemon state (`data`: the `TailscaleStatus` JSON).
///
/// Async request: never-NULL handle, one callback on a runtime thread.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_tailscale_status(
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, async { Ok(tailscale_status().await) })
}

/// Run `tailscale up|down` (`data`: `{"ok", "message"}`).
///
/// Async request: never-NULL handle, one callback on a runtime thread.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_tailscale_set(
    up: bool,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    spawn_request(callback, ctx, async move {
        let (ok, message) = tailscale_set(up).await;
        Ok(serde_json::json!({ "ok": ok, "message": message }))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_tailscale_down_sync() -> i32 {
    i32::from(tailscale_down_sync())
}

/// Coalesced wake-up target: one pending flag plus a C callback.
///
/// `close` (also on drop) waits for any callback in flight and clears it, so
/// the owner may destroy `ctx` right after the handle is freed.
struct WakeSlot {
    callback: std::sync::Mutex<ScampiNotify>,
    ctx: usize,
    pending: std::sync::atomic::AtomicBool,
}

impl WakeSlot {
    fn new(callback: ScampiNotify, ctx: *mut c_void) -> Self {
        Self {
            callback: std::sync::Mutex::new(callback),
            ctx: ctx as usize,
            pending: std::sync::atomic::AtomicBool::new(false),
        }
    }

    fn fire(&self) {
        if self.pending.swap(true, std::sync::atomic::Ordering::SeqCst) {
            return;
        }
        let callback = self
            .callback
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if let Some(callback) = *callback {
            // SAFETY: the C caller keeps `ctx` alive until the handle is
            // freed; the callback only posts a queued event.
            unsafe { callback(self.ctx as *mut c_void) };
        }
    }

    fn ack(&self) {
        self.pending
            .store(false, std::sync::atomic::Ordering::SeqCst);
    }

    fn close(&self) {
        let mut callback = self
            .callback
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        *callback = None;
    }

    fn ssh_notify(self: &Arc<Self>) -> scampi_ssh::Notify {
        let slot = Arc::clone(self);
        Arc::new(move |_event| slot.fire())
    }

    fn transfer_notify(self: &Arc<Self>) -> scampi_ssh::Wake {
        let slot = Arc::clone(self);
        Arc::new(move || slot.fire())
    }
}

impl Drop for WakeSlot {
    fn drop(&mut self) {
        self.close();
    }
}

pub struct ScampiReachability {
    inner: Reachability,
    wake: Arc<WakeSlot>,
}

impl Drop for ScampiReachability {
    fn drop(&mut self) {
        // Explicitly, before the task's `Arc` clones vanish: no wake-up may
        // call the C callback after `scampi_reachability_free` returns.
        self.wake.close();
    }
}

/// Create a reachability monitor on the shared runtime. `callback` (may be
/// NULL) fires once per batch of queued events; drain with
/// [`scampi_reachability_poll`].
#[unsafe(no_mangle)]
pub extern "C" fn scampi_reachability_new(
    callback: ScampiNotify,
    ctx: *mut c_void,
) -> *mut ScampiReachability {
    let wake = Arc::new(WakeSlot::new(callback, ctx));
    let notify: scampi_reachability::Notify = {
        let wake = Arc::clone(&wake);
        Arc::new(move || wake.fire())
    };
    let inner = Reachability::new(&runtime_handle(), Some(notify));
    Box::into_raw(Box::new(ScampiReachability { inner, wake }))
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_reachability_update(
    handle: *mut ScampiReachability,
    targets_json: *const c_char,
) -> i32 {
    if handle.is_null() {
        return -1;
    }
    let Ok(Some(json)) = read_c_string(targets_json, "targets_json") else {
        return -1;
    };
    let Ok(targets) = serde_json::from_str::<Vec<Target>>(&json) else {
        return -1;
    };
    unsafe { (*handle).inner.update(targets) };
    0
}

/// Drain the queued events (`data`: `[{"id", "status"}]`). Clears the
/// pending wake-up flag first, so an event queued during the drain posts a
/// new wake-up instead of being lost.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_reachability_poll(handle: *mut ScampiReachability) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() {
            return Err("null reachability handle".to_owned());
        }
        let handle = unsafe { &*handle };
        handle.wake.ack();
        Ok(handle.inner.poll())
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_reachability_free(handle: *mut ScampiReachability) {
    if !handle.is_null() {
        unsafe {
            drop(Box::from_raw(handle));
        }
    }
}

pub struct ScampiRdp {
    session: std::sync::Mutex<RdpSession>,
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_rdp_start(
    host: *const c_char,
    port: u16,
    username: *const c_char,
    password: *const c_char,
    domain: *const c_char,
    width: u32,
    height: u32,
    fullscreen: bool,
    network: *const c_char,
    cert_ignore: bool,
    security: *const c_char,
) -> *mut ScampiRdp {
    let Ok(Some(host)) = read_c_string(host, "host") else {
        return ptr::null_mut();
    };
    let Ok(Some(username)) = read_c_string(username, "username") else {
        return ptr::null_mut();
    };
    let password = read_c_string(password, "password").ok().flatten();
    let domain = read_c_string(domain, "domain").ok().flatten();
    let network = read_c_string(network, "network")
        .ok()
        .flatten()
        .unwrap_or_else(|| "auto".to_owned());
    let security = read_c_string(security, "security")
        .ok()
        .flatten()
        .unwrap_or_else(|| "nla".to_owned());
    let config = RdpConfig {
        host,
        port,
        username,
        password,
        domain,
        width: (width > 0).then_some(width),
        height: (height > 0).then_some(height),
        fullscreen,
        network,
        cert_ignore,
        security,
    };
    match RdpSession::start(config) {
        Ok(session) => Box::into_raw(Box::new(ScampiRdp {
            session: std::sync::Mutex::new(session),
        })),
        Err(error) => {
            log::warn!("RDP start failed: {error}");
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_rdp_running(handle: *mut ScampiRdp) -> i32 {
    if handle.is_null() {
        return 0;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(mut session) => i32::from(session.is_running()),
        Err(_) => 0,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_rdp_exit_code(handle: *mut ScampiRdp) -> i32 {
    if handle.is_null() {
        return -1;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(mut session) => session.exit_code().unwrap_or(-1),
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_rdp_failure(handle: *mut ScampiRdp) -> *mut c_char {
    if handle.is_null() {
        return into_c_string("");
    }
    let message = match unsafe { (*handle).session.lock() } {
        Ok(mut session) => {
            let exit = session.exit_code();
            let backend = session.backend();
            classify_exit_with_backend(exit, &session.log_tail(60), backend).unwrap_or_default()
        }
        Err(_) => "sessione RDP non disponibile".to_owned(),
    };
    into_c_string(message)
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_rdp_toggle_fullscreen(handle: *mut ScampiRdp) -> i32 {
    if handle.is_null() {
        return 0;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => i32::from(session.toggle_fullscreen()),
        Err(_) => 0,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_rdp_stop(handle: *mut ScampiRdp) {
    if handle.is_null() {
        return;
    }
    if let Ok(mut session) = unsafe { (*handle).session.lock() } {
        session.stop();
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_rdp_free(handle: *mut ScampiRdp) {
    if !handle.is_null() {
        unsafe {
            drop(Box::from_raw(handle));
        }
    }
}

/// Whether `bw` is on `PATH` (1) or not (0). Synchronous: a `PATH` lookup.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_bitwarden_available() -> i32 {
    i32::from(bitwarden_available())
}

/// Log in to Bitwarden (`cloud != 0`: bitwarden.com, else the https
/// `server`), save the session and sync the connections both ways.
/// `data`: `{"result": {pushed, pulled, conflicts, errors}, "snapshot"}`.
///
/// A login that needs a second factor fails with an error starting with
/// `"2FA_RICHIESTA: "`; retry with `method`/`code`. `bw` runs as an async
/// child process (killed on cancel). Strings are copied before returning.
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments, reason = "C ABI fixed by the FFI contract")]
pub extern "C" fn scampi_bitwarden_sync(
    server: *const c_char,
    email: *const c_char,
    password: *const c_char,
    cloud: i32,
    method: *const c_char,
    code: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let args = (|| {
        let server = read_c_string(server, "server")?.unwrap_or_default();
        let email =
            read_c_string(email, "email")?.ok_or_else(|| "email Bitwarden mancante".to_owned())?;
        let password = read_c_string(password, "password")?
            .ok_or_else(|| "master password Bitwarden mancante".to_owned())?;
        let method = read_c_string(method, "method")?;
        let code = read_c_string(code, "code")?;
        Ok::<_, String>((server, email, password, method, code))
    })();
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let (server, email, password, method, code) = args?;
        let state = require_state(state)?;
        let client = BwClient::connect(&Login {
            server: &server,
            email: &email,
            password: &password,
            cloud: cloud != 0,
            method: method.as_deref(),
            code: code.as_deref(),
        })
        .await?;
        let report = sync_connections(&client, &state.storage).await?;
        with_snapshot(state, report).await
    })
}

#[derive(Serialize)]
struct AutoSyncDto {
    synced: bool,
    pushed: usize,
    pulled: usize,
    conflicts: usize,
    errors: Vec<String>,
}

/// Sync with the session saved by the last login, if any. `data`:
/// `{"result": {synced, pushed, pulled, conflicts, errors}, "snapshot"}`
/// (`synced: false` when no session is saved).
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_bitwarden_auto_sync(
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let state = require_state(state)?;
        let result = match bitwarden_auto_sync(&state.storage).await? {
            Some(report) => AutoSyncDto {
                synced: true,
                pushed: report.pushed,
                pulled: report.pulled,
                conflicts: report.conflicts,
                errors: report.errors,
            },
            None => AutoSyncDto {
                synced: false,
                pushed: 0,
                pulled: 0,
                conflicts: 0,
                errors: Vec::new(),
            },
        };
        with_snapshot(state, result).await
    })
}

#[derive(Serialize)]
struct DeleteRemoteDto {
    deleted: bool,
}

/// Delete the Bitwarden item linked to a connection, when a saved session
/// and a link exist. `data`: `{"deleted": bool}`.
///
/// Async request: never-NULL handle, one callback on a runtime thread (see
/// [`ScampiCallback`]).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_bitwarden_delete_connection(
    id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let state = require_state(state)?;
        Ok(DeleteRemoteDto {
            deleted: bitwarden_delete_remote_connection(&state.storage, id).await?,
        })
    })
}

/// Release a string previously returned by a Scampi bridge function.
///
/// # Safety
///
/// `pointer` must be null or a pointer returned by this library and not already freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn scampi_string_free(pointer: *mut c_char) {
    if pointer.is_null() {
        return;
    }
    unsafe {
        drop(CString::from_raw(pointer));
    }
}

/// A native terminal session owned by the Qt widget.
pub struct ScampiTerminal {
    session: TerminalSession,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ScampiCell {
    pub ch: u32,
    pub fg: u32,
    pub bg: u32,
    pub flags: u16,
    pub wide: u8,
    pub reserved: u8,
}

#[repr(C)]
pub struct ScampiFrame {
    pub cols: usize,
    pub rows: usize,
    pub history_size: usize,
    pub display_offset: usize,
    pub cursor_row: i32,
    pub cursor_col: usize,
    pub cursor_visible: u8,
    pub cursor_shape: u8,
    pub modes: u32,
    pub cells: *mut ScampiCell,
    pub cell_count: usize,
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_new(cols: u32, rows: u32) -> *mut ScampiTerminal {
    Box::into_raw(Box::new(ScampiTerminal {
        session: TerminalSession::new(cols as usize, rows as usize),
    }))
}

/// Create a terminal with an explicit ANSI palette.
///
/// # Safety
/// `ansi` must point to at least 16 readable `u32` values, or be null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn scampi_terminal_new_with_palette(
    cols: u32,
    rows: u32,
    ansi: *const u32,
    foreground: u32,
    background: u32,
    cursor: u32,
) -> *mut ScampiTerminal {
    if ansi.is_null() {
        return scampi_terminal_new(cols, rows);
    }
    let colors = unsafe { slice::from_raw_parts(ansi, 16) };
    let mut palette = scampi_terminal::TerminalPalette::mocha();
    palette.ansi.copy_from_slice(colors);
    palette.foreground = foreground;
    palette.background = background;
    palette.cursor = cursor;
    Box::into_raw(Box::new(ScampiTerminal {
        session: TerminalSession::with_palette(cols as usize, rows as usize, palette),
    }))
}

/// Replace the fallback palette of a live terminal.
///
/// # Safety
/// `ansi` must point to at least 16 readable `u32` values, or be null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn scampi_terminal_set_palette(
    handle: *mut ScampiTerminal,
    ansi: *const u32,
    foreground: u32,
    background: u32,
    cursor: u32,
) {
    if handle.is_null() || ansi.is_null() {
        return;
    }
    let colors = unsafe { slice::from_raw_parts(ansi, 16) };
    let terminal = unsafe { &mut *handle };
    let mut palette = terminal.session.palette();
    palette.ansi.copy_from_slice(colors);
    palette.foreground = foreground;
    palette.background = background;
    palette.cursor = cursor;
    terminal.session.set_palette(palette);
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_free(handle: *mut ScampiTerminal) {
    if !handle.is_null() {
        unsafe {
            drop(Box::from_raw(handle));
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_feed(
    handle: *mut ScampiTerminal,
    data: *const u8,
    len: usize,
) -> i32 {
    if handle.is_null() || (data.is_null() && len != 0) {
        return -1;
    }
    let bytes = if len == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(data, len) }
    };
    let terminal = unsafe { &mut (*handle).session };
    terminal.feed(bytes);
    0
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_resize(handle: *mut ScampiTerminal, cols: u32, rows: u32) {
    if handle.is_null() {
        return;
    }
    unsafe {
        (*handle).session.resize(cols as usize, rows as usize);
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_scroll(handle: *mut ScampiTerminal, lines: i32) {
    if handle.is_null() {
        return;
    }
    unsafe {
        (*handle).session.scroll(lines);
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_modes(handle: *const ScampiTerminal) -> u32 {
    if handle.is_null() {
        return 0;
    }
    unsafe { (*handle).session.mode_bits() }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_frame(handle: *const ScampiTerminal) -> *mut ScampiFrame {
    if handle.is_null() {
        return ptr::null_mut();
    }
    let frame = unsafe { (*handle).session.frame() };
    frame_to_ffi(&frame)
}

fn frame_to_ffi(frame: &TerminalFrame) -> *mut ScampiFrame {
    let cells: Vec<ScampiCell> = frame.cells.iter().map(cell_to_ffi).collect();
    let cell_count = cells.len();
    let boxed = cells.into_boxed_slice();
    let cells_pointer = Box::into_raw(boxed) as *mut ScampiCell;
    Box::into_raw(Box::new(ScampiFrame {
        cols: frame.cols,
        rows: frame.rows,
        history_size: frame.history_size,
        display_offset: frame.display_offset,
        cursor_row: frame.cursor_row.map_or(-1, |row| row as i32),
        cursor_col: frame.cursor_col,
        cursor_visible: u8::from(frame.cursor_visible),
        cursor_shape: frame.cursor_shape,
        modes: frame.modes,
        cells: cells_pointer,
        cell_count,
    }))
}

fn cell_to_ffi(cell: &TerminalCell) -> ScampiCell {
    ScampiCell {
        ch: u32::from(cell.ch),
        fg: cell.fg,
        bg: cell.bg,
        flags: cell.flags,
        wide: u8::from(cell.wide),
        reserved: 0,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_terminal_frame_free(frame: *mut ScampiFrame) {
    if frame.is_null() {
        return;
    }
    let frame = unsafe { Box::from_raw(frame) };
    if !frame.cells.is_null() {
        let slice = ptr::slice_from_raw_parts_mut(frame.cells, frame.cell_count);
        unsafe {
            drop(Box::from_raw(slice));
        }
    }
}

/// Read text from an absolute buffer range.
///
/// # Safety
/// `handle` must be a valid terminal handle or null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn scampi_terminal_text_range(
    handle: *const ScampiTerminal,
    start_row: usize,
    start_col: usize,
    end_row: usize,
    end_col: usize,
) -> *mut c_char {
    if handle.is_null() {
        return into_c_string("");
    }
    let text = unsafe {
        (*handle)
            .session
            .text_range(start_row, start_col, end_row, end_col)
    };
    into_c_string(text)
}

/// The latest OSC 52 copy request since the last call, or null. `primary`
/// (may be null) is set to 1 for the primary selection, 0 for the clipboard.
///
/// # Safety
/// `handle` must be a valid terminal handle or null; `primary` must be null
/// or point to a writable `int32_t`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn scampi_terminal_take_clipboard(
    handle: *const ScampiTerminal,
    primary: *mut i32,
) -> *mut c_char {
    if handle.is_null() {
        return ptr::null_mut();
    }
    let Some(copy) = (unsafe { (*handle).session.take_clipboard() }) else {
        return ptr::null_mut();
    };
    if !primary.is_null() {
        unsafe { *primary = i32::from(copy.primary) };
    }
    // A C string cannot carry NUL; dropping it keeps the rest of the copy.
    into_c_string(copy.text.replace('\0', ""))
}

/// Answers to remote queries fed since the last call, to be written to the
/// session; null when there are none.
///
/// # Safety
/// `handle` must be a valid terminal handle or null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn scampi_terminal_take_replies(
    handle: *const ScampiTerminal,
) -> *mut c_char {
    if handle.is_null() {
        return ptr::null_mut();
    }
    let replies = unsafe { (*handle).session.take_replies() };
    if replies.is_empty() {
        return ptr::null_mut();
    }
    into_c_string(replies)
}

/// An SSH session handle plus the clients copied out of it at creation, so
/// requests keep working after a concurrent `scampi_ssh_free`.
pub struct ScampiSsh {
    session: std::sync::Mutex<SshSession>,
    sftp: Option<SftpClient>,
    sftp_factory: SftpFactory,
    transfer_clients: Arc<std::sync::Mutex<[Option<SftpClient>; 8]>>,
    exec: ExecClient,
    wake: Arc<WakeSlot>,
}

impl Drop for ScampiSsh {
    fn drop(&mut self) {
        // Runs before the fields: no wake-up can reach the C callback after
        // `scampi_ssh_free` returns, so the Qt sink may be destroyed then.
        self.wake.close();
    }
}

pub struct ScampiTransfer {
    progress: Arc<TransferProgress>,
    wake: std::sync::Mutex<Option<Arc<WakeSlot>>>,
}

impl Drop for ScampiTransfer {
    fn drop(&mut self) {
        if let Ok(wake) = self.wake.lock()
            && let Some(wake) = wake.as_ref()
        {
            wake.close();
        }
    }
}

#[derive(Debug, Serialize)]
struct HostKeyDto {
    present: bool,
    host: String,
    port: u16,
    fingerprint: String,
    changed: bool,
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_host_key_info(handle: *const ScampiSsh) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() {
            return Err("null SSH session".to_owned());
        }
        let session = unsafe { (*handle).session.lock() }
            .map_err(|_| "SSH session lock poisoned".to_owned())?;
        match session.pending_host_key() {
            Some(pending) => Ok(HostKeyDto {
                present: true,
                host: pending.host,
                port: pending.port,
                fingerprint: pending.fingerprint,
                changed: pending.changed,
            }),
            None => Ok(HostKeyDto {
                present: false,
                host: String::new(),
                port: 0,
                fingerprint: String::new(),
                changed: false,
            }),
        }
    })
}

/// Trust the pending host key (`data`: whether it was written). The pending
/// key and the known_hosts path are read before returning; the file write
/// runs on a blocking worker.
///
/// Async request: never-NULL handle, one callback on a runtime thread.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_trust_host(
    handle: *mut ScampiSsh,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let pending = if handle.is_null() {
        Err("null SSH session".to_owned())
    } else {
        unsafe { (*handle).session.lock() }
            .map_err(|_| "SSH session lock poisoned".to_owned())
            .and_then(|session| {
                session
                    .take_pending_host_key()
                    .ok_or_else(|| "nessuna host key in attesa".to_owned())
            })
    };
    spawn_request(callback, ctx, async move {
        let (pending, path) = pending?;
        blocking(move || Ok(scampi_ssh::trust_host_key_blocking(pending, path))).await
    })
}

/// Save the verified host key of a connected session as the connection's
/// reachability fingerprint. `data`: `{"result": <changed: bool>,
/// "snapshot"}`; `false` when unchanged or not yet verified.
///
/// The key is read from `handle` before returning, so the handle may be
/// freed right after the call.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_record_host_fingerprint(
    handle: *const ScampiSsh,
    connection_id: i64,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let fingerprint = verified_fingerprint(handle, connection_id);
    let state = app_state();
    spawn_request(callback, ctx, async move {
        let fingerprint = fingerprint?;
        mutate(state, move |conn| {
            let Some(fingerprint) = fingerprint else {
                return Ok(false);
            };
            let current = ops::get_connection(conn, connection_id)
                .map_err(db_error)?
                .and_then(|connection| connection.host_fingerprint);
            if current.as_deref() == Some(fingerprint.as_str()) {
                return Ok(false);
            }
            ops::set_host_fingerprint(conn, connection_id, &fingerprint).map_err(db_error)
        })
        .await
        .inspect_err(|error| {
            log::warn!("impronta host non salvata per la connessione {connection_id}: {error}");
        })
    })
}

/// Fingerprint of the session's verified host key (`None`: not verified).
fn verified_fingerprint(
    handle: *const ScampiSsh,
    connection_id: i64,
) -> Result<Option<String>, String> {
    if handle.is_null() {
        return Err("null SSH session".to_owned());
    }
    if connection_id <= 0 {
        return Err(format!("invalid connection id {connection_id}"));
    }
    let key = unsafe { (*handle).session.lock() }
        .map_err(|_| "SSH session lock poisoned".to_owned())?
        .verified_host_key();
    Ok(key.as_ref().and_then(host_key_fingerprint))
}

/// Start an SSH session on the shared runtime. `callback` (may be NULL) is
/// the coalesced wake-up: drain with `scampi_ssh_read` (which clears the
/// pending flag) and re-read status/error every time it fires.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_connect_json(
    config_json: *const c_char,
    callback: ScampiNotify,
    ctx: *mut c_void,
) -> *mut ScampiSsh {
    let Ok(Some(json)) = read_c_string(config_json, "config_json") else {
        return ptr::null_mut();
    };
    let request: ConnectConfig = match serde_json::from_str(&json) {
        Ok(value) => value,
        Err(error) => {
            log::warn!("invalid SSH connect config: {error}");
            return ptr::null_mut();
        }
    };
    let auth = auth_from_fields(
        &request.auth_type,
        request.password,
        request.key_path,
        request.passphrase,
    );
    let mut config = SshConfig::new(
        request.host,
        request.port,
        request.username,
        auth,
        request.cols,
        request.rows,
    );
    if request.connection_id > 0 && request.tmux {
        config = config.with_tmux_session(format!("scampi-{}", request.connection_id));
    }
    config = config
        .with_legacy_tmux(request.legacy_tmux)
        .with_legacy_algorithms(request.legacy_algorithms)
        .with_keepalive(std::time::Duration::from_secs(u64::from(
            request.keepalive_seconds,
        )));
    if let Some(jump) = request.jump {
        let auth = auth_from_fields(
            &jump.auth_type,
            jump.password,
            jump.key_path,
            jump.passphrase,
        );
        config = config.with_jump_host(JumpHost {
            host: jump.host,
            port: jump.port,
            username: jump.username,
            auth,
        });
    }
    let wake = Arc::new(WakeSlot::new(callback, ctx));
    match SshSession::connect(config, &runtime_handle(), Some(wake.ssh_notify())) {
        Ok(session) => ssh_handle(session, wake),
        Err(error) => {
            log::warn!("SSH session start: {error}");
            wake.close();
            ptr::null_mut()
        }
    }
}

/// Dedicated slot for paste and plain upload/download, so a long one never
/// queues behind (or blocks) metadata operations on the main SFTP worker.
const MISC_SFTP_SLOT: usize = 7;

/// Reuse (or lazily open) one pooled SFTP client. Slot 7 is reserved for
/// paste/upload/download; transfers use the others.
async fn slot_client(
    clients: &Arc<std::sync::Mutex<[Option<SftpClient>; 8]>>,
    factory: &SftpFactory,
    slot: usize,
) -> Result<SftpClient, String> {
    let cached = clients
        .lock()
        .map_err(|_| "transfer pool lock poisoned".to_owned())?[slot]
        .clone();
    if let Some(client) = cached {
        return Ok(client);
    }
    let client = factory.open().await?;
    clients
        .lock()
        .map_err(|_| "transfer pool lock poisoned".to_owned())?[slot] = Some(client.clone());
    Ok(client)
}

/// Copy a client out of the handle under its lock. The returned value owns
/// everything the request needs, so the handle may be freed meanwhile.
fn client_from_handle<T>(
    handle: *mut ScampiSsh,
    read: impl FnOnce(&ScampiSsh) -> Result<T, String>,
) -> Result<T, String> {
    if handle.is_null() {
        return Err("null SSH session".to_owned());
    }
    read(unsafe { &*handle })
}

fn sftp_from_handle(handle: *mut ScampiSsh) -> Result<SftpClient, String> {
    client_from_handle(handle, |handle| {
        handle
            .sftp
            .clone()
            .ok_or_else(|| "SFTP non disponibile".to_owned())
    })
}

fn ssh_handle(session: SshSession, wake: Arc<WakeSlot>) -> *mut ScampiSsh {
    let sftp = session.sftp_client();
    let sftp_factory = session.sftp_factory();
    let exec = session.exec_client();
    Box::into_raw(Box::new(ScampiSsh {
        session: std::sync::Mutex::new(session),
        sftp,
        sftp_factory,
        transfer_clients: Arc::new(std::sync::Mutex::new(std::array::from_fn(|_| None))),
        exec,
        wake,
    }))
}

/// Open another PTY shell on `parent`'s authenticated connection, starting
/// in `start_dir` (null/empty: remote default). The returned handle is
/// independent: closing or freeing it never affects `parent`, and it only
/// becomes disconnected if `parent`'s connection ends first.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_open_shell(
    parent: *mut ScampiSsh,
    cols: u32,
    rows: u32,
    start_dir: *const c_char,
    callback: ScampiNotify,
    ctx: *mut c_void,
) -> *mut ScampiSsh {
    if parent.is_null() {
        return ptr::null_mut();
    }
    let Ok(start_dir) = read_c_string(start_dir, "start_dir") else {
        return ptr::null_mut();
    };
    let child = match unsafe { (*parent).session.lock() } {
        Ok(session) => session.open_shell(cols, rows, start_dir.as_deref()),
        Err(_) => return ptr::null_mut(),
    };
    let wake = Arc::new(WakeSlot::new(callback, ctx));
    ssh_handle(child, wake)
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_status(handle: *const ScampiSsh) -> u8 {
    if handle.is_null() {
        return scampi_ssh::STATUS_ERROR;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => session.status(),
        Err(_) => scampi_ssh::STATUS_ERROR,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_uses_tmux(handle: *const ScampiSsh) -> i32 {
    if handle.is_null() {
        return 0;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => i32::from(session.uses_tmux()),
        Err(_) => 0,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_error(handle: *const ScampiSsh) -> *mut c_char {
    if handle.is_null() {
        return into_c_string("null SSH session");
    }
    let message = match unsafe { (*handle).session.lock() } {
        Ok(session) => session.error().unwrap_or_default(),
        Err(_) => "SSH session lock poisoned".to_owned(),
    };
    into_c_string(message)
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_error_kind(handle: *const ScampiSsh) -> i32 {
    if handle.is_null() {
        return 0;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => i32::from(session.error_kind()),
        Err(_) => 0,
    }
}

/// Drain PTY bytes; clears the pending wake-up flag first, so bytes queued
/// during the drain post a new wake-up instead of being lost.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_read(
    handle: *mut ScampiSsh,
    buffer: *mut u8,
    capacity: usize,
) -> isize {
    if handle.is_null() || buffer.is_null() {
        return -1;
    }
    let handle = unsafe { &*handle };
    handle.wake.ack();
    let destination = unsafe { slice::from_raw_parts_mut(buffer, capacity) };
    match handle.session.lock() {
        Ok(session) => session.read(destination) as isize,
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_write(handle: *mut ScampiSsh, data: *const u8, len: usize) -> i32 {
    if handle.is_null() || (data.is_null() && len != 0) {
        return -1;
    }
    let bytes = if len == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(data, len) }
    };
    match unsafe { (*handle).session.lock() } {
        Ok(session) => {
            if session.write(bytes) {
                0
            } else {
                -1
            }
        }
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_resize(handle: *mut ScampiSsh, cols: u32, rows: u32) -> i32 {
    if handle.is_null() {
        return -1;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => {
            if session.resize(cols, rows) {
                0
            } else {
                -1
            }
        }
        Err(_) => -1,
    }
}

/// Run a remote command (`data`: its output). Arguments are copied before
/// returning; the request never touches the handle afterwards.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_exec(
    handle: *mut ScampiSsh,
    command: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let exec = client_from_handle(handle, |handle| Ok(handle.exec.clone()));
    let command = read_c_string(command, "command");
    spawn_request(callback, ctx, async move {
        let exec = exec?;
        let command = command?.ok_or_else(|| "missing remote command".to_owned())?;
        exec.exec(&command).await
    })
}

/// Upload paste items (`data`: absolute remote paths).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_paste_upload(
    handle: *mut ScampiSsh,
    items_json: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let clients = client_from_handle(handle, |handle| Ok(Arc::clone(&handle.transfer_clients)));
    let factory = client_from_handle(handle, |handle| Ok(handle.sftp_factory.clone()));
    let json = read_c_string(items_json, "items_json");
    spawn_request(callback, ctx, async move {
        let clients = clients?;
        let sftp = slot_client(&clients, &factory?, MISC_SFTP_SLOT).await?;
        let json = json?.ok_or_else(|| "missing paste items".to_owned())?;
        let mut items: Vec<PasteItemDto> = serde_json::from_str(&json)
            .map_err(|error| format!("paste items non validi: {error}"))?;
        items.truncate(10);
        let items = items
            .into_iter()
            .map(|item| {
                let data = match item.data_base64 {
                    Some(encoded) => Some(
                        base64::engine::general_purpose::STANDARD
                            .decode(encoded)
                            .map_err(|error| format!("immagine non valida: {error}"))?,
                    ),
                    None => None,
                };
                Ok(PasteItem {
                    name: item.name,
                    data,
                    local_path: item.local_path.map(PathBuf::from),
                })
            })
            .collect::<Result<Vec<_>, String>>()?;
        sftp.upload_paste(items).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_new() -> *mut ScampiTransfer {
    Box::into_raw(Box::new(ScampiTransfer {
        progress: Arc::new(TransferProgress::default()),
        wake: std::sync::Mutex::new(None),
    }))
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_free(transfer: *mut ScampiTransfer) {
    if !transfer.is_null() {
        unsafe {
            drop(Box::from_raw(transfer));
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_cancel(transfer: *mut ScampiTransfer) {
    if transfer.is_null() {
        return;
    }
    unsafe { (*transfer).progress.cancel() };
}

/// Read the progress snapshot; clears the pending progress wake-up flag.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_status(transfer: *mut ScampiTransfer) -> *mut c_char {
    ffi_guard(|| {
        if transfer.is_null() {
            return Err("null transfer".to_owned());
        }
        let transfer = unsafe { &*transfer };
        if let Ok(wake) = transfer.wake.lock()
            && let Some(wake) = wake.as_ref()
        {
            wake.ack();
        }
        Ok(transfer.progress.snapshot())
    })
}

/// Queue a chunked transfer. `progress_callback` (may be NULL) fires
/// coalesced progress wake-ups; `callback` completes once with the final
/// snapshot.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_start(
    handle: *mut ScampiSsh,
    slot: u32,
    operation: *const c_char,
    local_path: *const c_char,
    remote_path: *const c_char,
    transfer: *mut ScampiTransfer,
    progress_callback: ScampiNotify,
    progress_ctx: *mut c_void,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let clients = client_from_handle(handle, |handle| Ok(Arc::clone(&handle.transfer_clients)));
    let factory = client_from_handle(handle, |handle| Ok(handle.sftp_factory.clone()));
    let transfer_state = if transfer.is_null() {
        Err("null transfer".to_owned())
    } else {
        // Read the raw pointer only here: the request must not touch the
        // handle after this call returns (it may be freed at any time).
        let transfer = unsafe { &*transfer };
        let wake = Arc::new(WakeSlot::new(progress_callback, progress_ctx));
        transfer.progress.set_notify(wake.transfer_notify());
        if let Ok(mut slot) = transfer.wake.lock() {
            *slot = Some(Arc::clone(&wake));
        }
        Ok((Arc::clone(&transfer.progress), wake))
    };
    let operation = read_c_string(operation, "operation");
    let local = read_c_string(local_path, "local_path");
    let remote = read_c_string(remote_path, "remote_path");
    spawn_request(callback, ctx, async move {
        let clients = clients?;
        let factory = factory?;
        let (progress, _wake) = transfer_state?;
        let operation = operation?.ok_or_else(|| "missing transfer operation".to_owned())?;
        let local = local?.ok_or_else(|| "missing local path".to_owned())?;
        let remote = remote?.ok_or_else(|| "missing remote path".to_owned())?;
        let kind = match operation.as_str() {
            "upload" => TransferKind::Upload,
            "download" => TransferKind::Download,
            other => return Err(format!("operazione non valida: {other}")),
        };
        let client = slot_client(&clients, &factory, slot.min(6) as usize).await?;
        Ok(client
            .transfer(kind, Path::new(&local), &remote, progress)
            .await)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_list(
    handle: *mut ScampiSsh,
    path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let sftp = sftp_from_handle(handle);
    let path = read_c_string(path, "path");
    spawn_request(callback, ctx, async move {
        let sftp = sftp?;
        let path = path?.ok_or_else(|| "missing SFTP path".to_owned())?;
        sftp.list(&path).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_chmod(
    handle: *mut ScampiSsh,
    path: *const c_char,
    mode: u32,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let sftp = sftp_from_handle(handle);
    let path = read_c_string(path, "path");
    spawn_request(callback, ctx, async move {
        let sftp = sftp?;
        let path = path?.ok_or_else(|| "missing path".to_owned())?;
        sftp.chmod(&path, mode).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_mkdir(
    handle: *mut ScampiSsh,
    path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let sftp = sftp_from_handle(handle);
    let path = read_c_string(path, "path");
    spawn_request(callback, ctx, async move {
        let sftp = sftp?;
        let path = path?.ok_or_else(|| "missing SFTP path".to_owned())?;
        sftp.mkdir(&path).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_create_file(
    handle: *mut ScampiSsh,
    path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let sftp = sftp_from_handle(handle);
    let path = read_c_string(path, "path");
    spawn_request(callback, ctx, async move {
        let sftp = sftp?;
        let path = path?.ok_or_else(|| "missing SFTP path".to_owned())?;
        sftp.create_file(&path).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_symlink(
    handle: *mut ScampiSsh,
    link_path: *const c_char,
    target: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let sftp = sftp_from_handle(handle);
    let link = read_c_string(link_path, "link_path");
    let target = read_c_string(target, "target");
    spawn_request(callback, ctx, async move {
        let sftp = sftp?;
        let link = link?.ok_or_else(|| "missing link path".to_owned())?;
        let target = target?.ok_or_else(|| "missing link target".to_owned())?;
        sftp.symlink(&link, &target).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_rename(
    handle: *mut ScampiSsh,
    old_path: *const c_char,
    new_path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let sftp = sftp_from_handle(handle);
    let old = read_c_string(old_path, "old_path");
    let new = read_c_string(new_path, "new_path");
    spawn_request(callback, ctx, async move {
        let sftp = sftp?;
        let old = old?.ok_or_else(|| "missing old path".to_owned())?;
        let new = new?.ok_or_else(|| "missing new path".to_owned())?;
        sftp.rename(&old, &new).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_delete(
    handle: *mut ScampiSsh,
    path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let sftp = sftp_from_handle(handle);
    let path = read_c_string(path, "path");
    spawn_request(callback, ctx, async move {
        let sftp = sftp?;
        let path = path?.ok_or_else(|| "missing SFTP path".to_owned())?;
        sftp.delete(&path).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_upload(
    handle: *mut ScampiSsh,
    local_path: *const c_char,
    remote_path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let clients = client_from_handle(handle, |handle| Ok(Arc::clone(&handle.transfer_clients)));
    let factory = client_from_handle(handle, |handle| Ok(handle.sftp_factory.clone()));
    let local = read_c_string(local_path, "local_path");
    let remote = read_c_string(remote_path, "remote_path");
    spawn_request(callback, ctx, async move {
        let clients = clients?;
        let sftp = slot_client(&clients, &factory?, MISC_SFTP_SLOT).await?;
        let local = local?.ok_or_else(|| "missing local path".to_owned())?;
        let remote = remote?.ok_or_else(|| "missing remote path".to_owned())?;
        sftp.upload(Path::new(&local), &remote).await
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_download(
    handle: *mut ScampiSsh,
    remote_path: *const c_char,
    local_path: *const c_char,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let clients = client_from_handle(handle, |handle| Ok(Arc::clone(&handle.transfer_clients)));
    let factory = client_from_handle(handle, |handle| Ok(handle.sftp_factory.clone()));
    let remote = read_c_string(remote_path, "remote_path");
    let local = read_c_string(local_path, "local_path");
    spawn_request(callback, ctx, async move {
        let clients = clients?;
        let sftp = slot_client(&clients, &factory?, MISC_SFTP_SLOT).await?;
        let remote = remote?.ok_or_else(|| "missing remote path".to_owned())?;
        let local = local?.ok_or_else(|| "missing local path".to_owned())?;
        sftp.download(&remote, Path::new(&local)).await
    })
}

#[derive(Debug, Serialize)]
struct TunnelDto {
    local_port: u16,
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_create_tunnel(
    handle: *mut ScampiSsh,
    local_port: u16,
    remote_host: *const c_char,
    remote_port: u16,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let tunnel = client_from_handle(handle, |handle| {
        handle
            .session
            .lock()
            .map(|session| session.tunnel_client())
            .map_err(|_| "SSH session lock poisoned".to_owned())
    });
    let remote_host = read_c_string(remote_host, "remote_host");
    spawn_request(callback, ctx, async move {
        let tunnel = tunnel?;
        let remote_host = remote_host?.ok_or_else(|| "missing remote host".to_owned())?;
        let local_port = tunnel.create(local_port, &remote_host, remote_port).await?;
        Ok(TunnelDto { local_port })
    })
}

/// Stop a tunnel (`data`: whether it existed).
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_stop_tunnel(
    handle: *mut ScampiSsh,
    local_port: u16,
    callback: ScampiCallback,
    ctx: *mut c_void,
) -> *mut ScampiRequest {
    let tunnel = client_from_handle(handle, |handle| {
        handle
            .session
            .lock()
            .map(|session| session.tunnel_client())
            .map_err(|_| "SSH session lock poisoned".to_owned())
    });
    spawn_request(callback, ctx, async move {
        let tunnel = tunnel?;
        Ok(tunnel.stop(local_port).await)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_tunnel_stats(
    handle: *mut ScampiSsh,
    local_port: u16,
    bytes_in: *mut u64,
    bytes_out: *mut u64,
) -> i32 {
    if handle.is_null() || bytes_in.is_null() || bytes_out.is_null() {
        return -1;
    }
    let Ok(session) = (unsafe { (*handle).session.lock() }) else {
        return -1;
    };
    let Some(traffic) = session.tunnel_stats(local_port) else {
        return -1;
    };
    unsafe {
        *bytes_in = traffic.bytes_in;
        *bytes_out = traffic.bytes_out;
    }
    0
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_close(handle: *mut ScampiSsh) {
    if handle.is_null() {
        return;
    }
    if let Ok(mut session) = unsafe { (*handle).session.lock() } {
        session.close();
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_free(handle: *mut ScampiSsh) {
    if !handle.is_null() {
        unsafe {
            drop(Box::from_raw(handle));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn auth_type_wins_over_a_stale_key_path() {
        let key = || Some("/home/u/.ssh/id_rsa".to_owned());
        let password = || Some("pw".to_owned());
        assert!(matches!(
            &auth_from_fields("password", password(), key(), None),
            SshAuth::Password(value) if value == "pw"
        ));
        assert!(matches!(
            auth_from_fields("agent", password(), key(), None),
            SshAuth::Agent
        ));
        assert!(matches!(
            auth_from_fields("keyboard-interactive", password(), key(), None),
            SshAuth::KeyboardInteractive(_)
        ));
        assert!(matches!(
            &auth_from_fields("key", None, key(), Some("pp".to_owned())),
            SshAuth::Key { passphrase, .. } if passphrase.as_deref() == Some("pp")
        ));
    }
}
