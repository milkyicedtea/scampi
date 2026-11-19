//! C ABI bridge consumed by the Qt Widgets desktop shell.
//!
//! Every JSON-returning function returns a heap-allocated string. The caller
//! owns it and must release it with `scampi_string_free`.
#![allow(clippy::not_unsafe_ptr_arg_deref)]

use std::ffi::{CStr, CString, c_char};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::{Path, PathBuf};
use std::ptr;
use std::slice;
use std::time::{Duration as StdDuration, Instant};

use base64::Engine as _;
use serde::{Deserialize, Serialize};

use scampi_bitwarden::{
    BwClient, auto_sync as bitwarden_auto_sync, available as bitwarden_available,
    delete_remote_connection as bitwarden_delete_remote_connection, sync_connections,
};
use scampi_core::paths::AppPaths;
use scampi_core::settings::{SavedTunnel, Settings, load_or_migrate, save};
use scampi_credentials::CredentialManager;
use scampi_network::{collect_netinfo, tailscale_down_sync, tailscale_set, tailscale_status};
use scampi_rdp::{RdpConfig, RdpSession, classify_exit_with_backend};
use scampi_reachability::{Reachability, Target, host_key_fingerprint};
use scampi_ssh::{
    ExecClient, JumpHost, PasteItem, SftpClient, SftpFactory, SshAuth, SshConfig, SshSession,
    TransferKind, TransferProgress, delete_key, export_public_key, generate_key, import_key,
    inspect_key,
};
use scampi_storage::{Connection, ConnectionInput, Group, ReviewMark, Storage, Tag};
use scampi_terminal::{TerminalCell, TerminalFrame, TerminalSession};
use scampi_xpipe::{RdpClient, detect_rdp_client, read_vault};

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
    jump: Option<ConnectJump>,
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

fn open_default_storage() -> std::result::Result<Storage, String> {
    let paths = AppPaths::discover().map_err(|error| error.to_string())?;
    Storage::open(&paths.database()).map_err(|error| error.to_string())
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
        Err(_) => respond::<T>(Err("panic inside Scampi bridge".to_owned())),
    }
}

fn read_c_string(pointer: *const c_char, field: &str) -> Result<Option<String>, String> {
    if pointer.is_null() {
        return Ok(None);
    }
    let value = unsafe { CStr::from_ptr(pointer) }
        .to_str()
        .map_err(|error| format!("{field} is not valid UTF-8: {error}"))?;
    if value.is_empty() {
        Ok(None)
    } else {
        Ok(Some(value.to_owned()))
    }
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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_snapshot(database_path: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let paths = AppPaths::discover().map_err(|error| error.to_string())?;
        let requested = read_c_string(database_path, "database_path")?;
        let database = requested.map_or_else(|| paths.database(), PathBuf::from);
        let exists = database.is_file();

        let (connections, groups, tags) = if exists {
            let storage = Storage::open(&database).map_err(|error| error.to_string())?;
            let connections = storage
                .list_connections()
                .map_err(|error| error.to_string())?;
            let groups = storage.list_groups().map_err(|error| error.to_string())?;
            let tags = storage.list_tags().map_err(|error| error.to_string())?;
            (connections, groups, tags)
        } else {
            (Vec::new(), Vec::new(), Vec::new())
        };

        Ok(Snapshot {
            database: database.display().to_string(),
            exists,
            connections,
            groups,
            tags,
        })
    })
}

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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_settings_patch(patch_json: *const c_char) -> i32 {
    let patch = match read_c_string(patch_json, "patch_json") {
        Ok(Some(value)) => value,
        _ => return -1,
    };
    let patch: SettingsPatch = match serde_json::from_str(&patch) {
        Ok(value) => value,
        Err(error) => {
            log::warn!("invalid settings patch: {error}");
            return -1;
        }
    };
    let paths = match AppPaths::discover() {
        Ok(paths) => paths,
        Err(error) => {
            log::warn!("settings paths: {error}");
            return -1;
        }
    };
    let (mut settings, _) = match load_or_migrate(&paths.settings(), &paths.legacy_settings()) {
        Ok(value) => value,
        Err(error) => {
            log::warn!("settings load: {error}");
            return -1;
        }
    };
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
    if let Some(value) = patch.splitter_sizes {
        if !value.is_empty() {
            settings.splitter_sizes = value;
        }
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
    match save(&paths.settings(), &settings) {
        Ok(()) => 0,
        Err(error) => {
            log::warn!("settings save: {error}");
            -1
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_password_get(connection_id: i64) -> *mut c_char {
    into_c_string(CredentialManager::password(connection_id).unwrap_or_default())
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_password_set(connection_id: i64, password: *const c_char) -> i32 {
    let password = match read_c_string(password, "password") {
        Ok(Some(value)) => value,
        _ => return -1,
    };
    if CredentialManager::set_password(connection_id, &password) {
        0
    } else {
        -1
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_password_delete(connection_id: i64) {
    CredentialManager::delete_password(connection_id);
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_passphrase_get(key_path: *const c_char) -> *mut c_char {
    let key_path = match read_c_string(key_path, "key_path") {
        Ok(Some(value)) => value,
        _ => return into_c_string(""),
    };
    into_c_string(CredentialManager::passphrase(&key_path).unwrap_or_default())
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_passphrase_set(key_path: *const c_char, passphrase: *const c_char) -> i32 {
    let key_path = match read_c_string(key_path, "key_path") {
        Ok(Some(value)) => value,
        _ => return -1,
    };
    // Empty is meaningful here: it records "this key needs no passphrase".
    if passphrase.is_null() {
        return -1;
    }
    let passphrase = match unsafe { CStr::from_ptr(passphrase) }.to_str() {
        Ok(value) => value,
        Err(_) => return -1,
    };
    if CredentialManager::set_passphrase(&key_path, passphrase) {
        0
    } else {
        -1
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_passphrase_has(key_path: *const c_char) -> i32 {
    let key_path = match read_c_string(key_path, "key_path") {
        Ok(Some(value)) => value,
        _ => return -1,
    };
    if CredentialManager::has_passphrase(&key_path) {
        1
    } else {
        0
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_passphrase_delete(key_path: *const c_char) -> i32 {
    let key_path = match read_c_string(key_path, "key_path") {
        Ok(Some(value)) => value,
        _ => return -1,
    };
    CredentialManager::delete_passphrase(&key_path);
    0
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_get(connection_id: i64) -> *mut c_char {
    ffi_guard(|| {
        let storage = open_default_storage()?;
        let connection = storage
            .get_connection(connection_id)
            .map_err(|error| error.to_string())?;
        Ok(connection)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_save(
    input_json: *const c_char,
    connection_id: i64,
) -> *mut c_char {
    ffi_guard(|| {
        let json = read_c_string(input_json, "input_json")?
            .ok_or_else(|| "missing connection JSON".to_owned())?;
        let input: ConnectionInput =
            serde_json::from_str(&json).map_err(|error| format!("invalid connection: {error}"))?;
        let storage = open_default_storage()?;
        let id = if connection_id == 0 {
            storage
                .create_connection(&input)
                .map_err(|error| error.to_string())?
        } else {
            if !storage
                .update_connection(connection_id, &input)
                .map_err(|error| error.to_string())?
            {
                return Err(format!("connection {connection_id} not found"));
            }
            // Saving from the dialog is the user's review of imported fields.
            storage
                .set_review_marks(connection_id, &[])
                .map_err(|error| error.to_string())?;
            connection_id
        };
        Ok(IdDto { id })
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_delete(connection_id: i64) -> i32 {
    match open_default_storage() {
        Ok(storage) => match storage.delete_connection(connection_id) {
            Ok(true) => 0,
            _ => -1,
        },
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_duplicate(connection_id: i64) -> *mut c_char {
    ffi_guard(|| {
        let storage = open_default_storage()?;
        let id = storage
            .duplicate_connection(connection_id)
            .map_err(|error| error.to_string())?;
        Ok(id)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_set_pinned(connection_id: i64, pinned: bool) -> i32 {
    match open_default_storage() {
        Ok(storage) => match storage.set_pinned(connection_id, pinned) {
            Ok(true) => 0,
            _ => -1,
        },
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_set_group(connection_id: i64, group_id: i64) -> i32 {
    let group = if group_id < 0 { None } else { Some(group_id) };
    match open_default_storage() {
        Ok(storage) => match storage.set_group(connection_id, group) {
            Ok(true) => 0,
            _ => -1,
        },
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_connection_set_last_error(
    connection_id: i64,
    message: *const c_char,
) -> i32 {
    let message = match read_c_string(message, "message") {
        Ok(value) => value,
        Err(_) => return -1,
    };
    match open_default_storage() {
        Ok(storage) => match storage.set_last_error(connection_id, message.as_deref()) {
            Ok(true) => 0,
            _ => -1,
        },
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_group_create(name: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let name = read_c_string(name, "name")?.ok_or_else(|| "missing group name".to_owned())?;
        let storage = open_default_storage()?;
        let id = storage
            .create_group(&name)
            .map_err(|error| error.to_string())?;
        Ok(IdDto { id })
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_group_rename(group_id: i64, name: *const c_char) -> i32 {
    let name = match read_c_string(name, "name") {
        Ok(Some(value)) => value,
        _ => return -1,
    };
    match open_default_storage() {
        Ok(storage) => match storage.rename_group(group_id, &name) {
            Ok(true) => 0,
            _ => -1,
        },
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_group_delete(group_id: i64) -> i32 {
    match open_default_storage() {
        Ok(storage) => match storage.delete_group(group_id) {
            Ok(true) => 0,
            _ => -1,
        },
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_last_session_get() -> *mut c_char {
    ffi_guard(|| {
        let path = default_last_session_path()?;
        if !path.is_file() {
            return Ok(Vec::<i64>::new());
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
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_last_session_save(ids_json: *const c_char) -> i32 {
    let json = match read_c_string(ids_json, "ids_json") {
        Ok(Some(value)) => value,
        _ => return -1,
    };
    let ids: Vec<i64> = match serde_json::from_str(&json) {
        Ok(value) => value,
        Err(error) => {
            log::warn!("invalid last-session JSON: {error}");
            return -1;
        }
    };
    let path = match default_last_session_path() {
        Ok(path) => path,
        Err(_) => return -1,
    };
    if let Some(parent) = path.parent() {
        if let Err(error) = std::fs::create_dir_all(parent) {
            log::warn!("last-session directory: {error}");
            return -1;
        }
    }
    let payload = serde_json::json!({ "open_connections": ids });
    match std::fs::write(
        &path,
        serde_json::to_string_pretty(&payload).unwrap_or_default(),
    ) {
        Ok(()) => {
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                if let Ok(metadata) = std::fs::metadata(&path) {
                    let mut permissions = metadata.permissions();
                    permissions.set_mode(0o600);
                    let _ = std::fs::set_permissions(&path, permissions);
                }
            }
            0
        }
        Err(error) => {
            log::warn!("last-session save: {error}");
            -1
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_export_json() -> *mut c_char {
    ffi_guard(|| {
        let storage = open_default_storage()?;
        let connections = storage
            .list_connections()
            .map_err(|error| error.to_string())?;
        let groups = storage.list_groups().map_err(|error| error.to_string())?;
        let tags = storage.list_tags().map_err(|error| error.to_string())?;
        let export = ExportDto {
            format: "scampi-export",
            version: 1,
            connections: &connections,
            groups: &groups,
            tags: &tags,
        };
        serde_json::to_string_pretty(&export).map_err(|error| error.to_string())
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_import_json(json: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let json = read_c_string(json, "json")?.ok_or_else(|| "JSON vuoto".to_owned())?;
        let value: serde_json::Value =
            serde_json::from_str(&json).map_err(|error| format!("JSON non valido: {error}"))?;
        let payload: ImportPayload = if value.is_array() {
            ImportPayload {
                connections: serde_json::from_value(value)
                    .map_err(|error| format!("JSON non valido: {error}"))?,
                groups: Vec::new(),
            }
        } else {
            serde_json::from_value(value).map_err(|error| format!("JSON non valido: {error}"))?
        };
        let storage = open_default_storage()?;
        let mut groups = storage.list_groups().map_err(|error| error.to_string())?;
        let existing = storage
            .list_connections()
            .map_err(|error| error.to_string())?;
        let mut group_count = 0usize;
        let mut group_map = std::collections::HashMap::new();
        for group in &payload.groups {
            let name = group.name.trim();
            if name.is_empty() {
                continue;
            }
            let id = group_id_by_name(&storage, &mut groups, name, &mut group_count)?;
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
            storage
                .create_connection(&input)
                .map_err(|error| error.to_string())?;
            imported += 1;
        }
        Ok(ImportResult {
            connections: imported,
            groups: group_count,
            skipped,
        })
    })
}

/// Existing group with `name`, or a new one (counted in `created`).
fn group_id_by_name(
    storage: &Storage,
    groups: &mut Vec<Group>,
    name: &str,
    created: &mut usize,
) -> Result<i64, String> {
    if let Some(existing) = groups.iter().find(|candidate| candidate.name == name) {
        return Ok(existing.id);
    }
    let id = storage
        .create_group(name)
        .map_err(|error| error.to_string())?;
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
#[unsafe(no_mangle)]
pub extern "C" fn scampi_xpipe_inspect(storage_dir: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let dir = read_c_string(storage_dir, "storage_dir")?
            .ok_or_else(|| "Cartella XPipe mancante".to_owned())?;
        let dir = Path::new(&dir);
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

/// Import SSH and RDP entries from an XPipe `storage` directory.
///
/// `rdp_client` is `"mstsc"` or `"remmina"`: the client XPipe launched RDP
/// entries with, as confirmed by the user.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_import_xpipe(
    storage_dir: *const c_char,
    rdp_client: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        let dir = read_c_string(storage_dir, "storage_dir")?
            .ok_or_else(|| "Cartella XPipe mancante".to_owned())?;
        let client = read_c_string(rdp_client, "rdp_client")?
            .ok_or_else(|| "Client RDP mancante".to_owned())?;
        let client: RdpClient = serde_json::from_value(serde_json::Value::String(client))
            .map_err(|error| format!("Client RDP non valido: {error}"))?;
        let vault = read_vault(Path::new(&dir), client).map_err(|error| error.to_string())?;

        let storage = open_default_storage()?;
        let mut groups = storage.list_groups().map_err(|error| error.to_string())?;
        let mut known: std::collections::HashMap<(String, i64, String, String), i64> = storage
            .list_connections()
            .map_err(|error| error.to_string())?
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
                    &storage,
                    &mut groups,
                    name,
                    &mut result.groups,
                )?);
            }
            let id = storage
                .create_connection(&input)
                .map_err(|error| error.to_string())?;
            known.insert(identity, id);
            ids.insert(connection.uuid, id);
            for tag in &connection.tags {
                let tag_id = storage
                    .get_or_create_tag(tag, "#89b4fa")
                    .map_err(|error| error.to_string())?;
                storage
                    .add_tag_to_connection(id, tag_id)
                    .map_err(|error| error.to_string())?;
            }
            if let Some(password) = &connection.password {
                if !CredentialManager::set_password(id, password) {
                    result.credentials_failed += 1;
                }
            }
            if let (Some(key_path), Some(passphrase)) =
                (&input.key_path, &connection.key_passphrase)
            {
                if !CredentialManager::set_passphrase(key_path, passphrase) {
                    result.credentials_failed += 1;
                }
            }
            match connection.gateway {
                Some(gateway) => gateways.push((id, input, gateway, connection.review_marks)),
                None => {
                    if !connection.review_marks.is_empty() {
                        storage
                            .set_review_marks(id, &connection.review_marks)
                            .map_err(|error| error.to_string())?;
                        result.review += 1;
                    }
                }
            }
            result.connections += 1;
        }
        for (id, mut input, gateway, mut marks) in gateways {
            if let Some(&jump_host_id) = ids.get(&gateway) {
                input.jump_host_id = Some(jump_host_id);
                storage
                    .update_connection(id, &input)
                    .map_err(|error| error.to_string())?;
            } else {
                marks.push(ReviewMark {
                    field: "jump_host_id".to_owned(),
                    reason: "il jump host di XPipe non è stato importato".to_owned(),
                });
            }
            if !marks.is_empty() {
                storage
                    .set_review_marks(id, &marks)
                    .map_err(|error| error.to_string())?;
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
        Ok(result)
    })
}

fn managed_keys() -> Result<Vec<String>, String> {
    let paths = AppPaths::discover().map_err(|error| error.to_string())?;
    let (settings, _) = load_or_migrate(&paths.settings(), &paths.legacy_settings())
        .map_err(|error| error.to_string())?;
    Ok(settings.managed_keys)
}

fn update_managed_keys<F>(update: F) -> Result<(), String>
where
    F: FnOnce(&mut Vec<String>),
{
    let paths = AppPaths::discover().map_err(|error| error.to_string())?;
    let (mut settings, _) = load_or_migrate(&paths.settings(), &paths.legacy_settings())
        .map_err(|error| error.to_string())?;
    update(&mut settings.managed_keys);
    settings.managed_keys.sort();
    settings.managed_keys.dedup();
    save(&paths.settings(), &settings).map_err(|error| error.to_string())
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_keys_list() -> *mut c_char {
    ffi_guard(|| {
        let mut result = Vec::new();
        for path in managed_keys()? {
            if Path::new(&path).is_file() {
                match inspect_key(Path::new(&path)) {
                    Ok(info) => result.push(info),
                    Err(error) => log::warn!("managed SSH key {path}: {error}"),
                }
            }
        }
        Ok(result)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_inspect(path: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let path =
            read_c_string(path, "path")?.ok_or_else(|| "percorso chiave mancante".to_owned())?;
        inspect_key(Path::new(&path))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_generate(
    path: *const c_char,
    algorithm: *const c_char,
    passphrase: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        let path =
            read_c_string(path, "path")?.ok_or_else(|| "percorso chiave mancante".to_owned())?;
        let algorithm =
            read_c_string(algorithm, "algorithm")?.unwrap_or_else(|| "ed25519".to_owned());
        let passphrase = read_c_string(passphrase, "passphrase")?;
        let info = generate_key(Path::new(&path), &algorithm, passphrase.as_deref())?;
        update_managed_keys(|keys| keys.push(path))?;
        Ok(info)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_import(
    source: *const c_char,
    destination: *const c_char,
    passphrase: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        let source = read_c_string(source, "source")?
            .ok_or_else(|| "chiave di origine mancante".to_owned())?;
        let destination = read_c_string(destination, "destination")?
            .ok_or_else(|| "destinazione mancante".to_owned())?;
        let passphrase = read_c_string(passphrase, "passphrase")?;
        let info = import_key(
            Path::new(&source),
            Path::new(&destination),
            passphrase.as_deref(),
        )?;
        update_managed_keys(|keys| keys.push(destination))?;
        Ok(info)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_export_public(path: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let path =
            read_c_string(path, "path")?.ok_or_else(|| "percorso chiave mancante".to_owned())?;
        export_public_key(Path::new(&path))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_key_delete(path: *const c_char) -> i32 {
    let Ok(Some(path)) = read_c_string(path, "path") else {
        return -1;
    };
    let removed = match delete_key(Path::new(&path)) {
        Ok(()) => true,
        Err(error) => {
            log::warn!("managed SSH key deletion: {error}");
            false
        }
    };
    let manifest = update_managed_keys(|keys| keys.retain(|key| key != &path));
    if removed && manifest.is_ok() { 0 } else { -1 }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_network_info() -> *mut c_char {
    ffi_guard(|| Ok(collect_netinfo()))
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_tailscale_status() -> *mut c_char {
    ffi_guard(|| Ok(tailscale_status()))
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_tailscale_set(up: bool) -> *mut c_char {
    ffi_guard(|| {
        let (ok, message) = tailscale_set(up);
        Ok(serde_json::json!({ "ok": ok, "message": message }))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_tailscale_down_sync() -> i32 {
    i32::from(tailscale_down_sync())
}

pub struct ScampiReachability {
    inner: std::sync::Mutex<Reachability>,
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_reachability_new() -> *mut ScampiReachability {
    Box::into_raw(Box::new(ScampiReachability {
        inner: std::sync::Mutex::new(Reachability::new()),
    }))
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
    match unsafe { (*handle).inner.lock() } {
        Ok(reachability) => {
            reachability.update(targets);
            0
        }
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_reachability_poll(handle: *mut ScampiReachability) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() {
            return Err("null reachability handle".to_owned());
        }
        let reachability = unsafe { (*handle).inner.lock() }
            .map_err(|_| "reachability lock poisoned".to_owned())?;
        Ok(reachability.poll())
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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_bitwarden_available() -> i32 {
    i32::from(bitwarden_available())
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_bitwarden_sync(
    server: *const c_char,
    email: *const c_char,
    password: *const c_char,
    cloud: bool,
    method: *const c_char,
    code: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        let server = read_c_string(server, "server")?.unwrap_or_default();
        let email =
            read_c_string(email, "email")?.ok_or_else(|| "email Bitwarden mancante".to_owned())?;
        let password = read_c_string(password, "password")?
            .ok_or_else(|| "master password Bitwarden mancante".to_owned())?;
        let method = read_c_string(method, "method")?;
        let code = read_c_string(code, "code")?;
        let client = BwClient::connect(
            &server,
            &email,
            &password,
            cloud,
            method.as_deref(),
            code.as_deref(),
        )?;
        let storage = open_default_storage()?;
        sync_connections(&client, &storage)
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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_bitwarden_auto_sync() -> *mut c_char {
    ffi_guard(|| {
        let storage = open_default_storage()?;
        match bitwarden_auto_sync(&storage)? {
            Some(report) => Ok(AutoSyncDto {
                synced: true,
                pushed: report.pushed,
                pulled: report.pulled,
                conflicts: report.conflicts,
                errors: report.errors,
            }),
            None => Ok(AutoSyncDto {
                synced: false,
                pushed: 0,
                pulled: 0,
                conflicts: 0,
                errors: Vec::new(),
            }),
        }
    })
}

#[derive(Serialize)]
struct DeleteRemoteDto {
    deleted: bool,
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_bitwarden_delete_connection(id: i64) -> *mut c_char {
    ffi_guard(|| {
        let storage = open_default_storage()?;
        Ok(DeleteRemoteDto {
            deleted: bitwarden_delete_remote_connection(&storage, id)?,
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

/// An SSH session plus its Tokio runtime thread.
pub struct ScampiSsh {
    session: std::sync::Mutex<SshSession>,
    sftp: Option<SftpClient>,
    sftp_factory: SftpFactory,
    transfer_clients: std::sync::Mutex<Vec<SftpClient>>,
    exec: ExecClient,
}

pub struct ScampiTransfer {
    progress: std::sync::Arc<TransferProgress>,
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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_trust_host(handle: *mut ScampiSsh) -> i32 {
    if handle.is_null() {
        return 0;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => {
            if session.trust_pending_host_key() {
                1
            } else {
                0
            }
        }
        Err(_) => 0,
    }
}

/// Save the verified host key of a connected session as the connection's
/// reachability fingerprint. Returns 1 when the stored value changed, 0 when
/// unchanged or not yet verified, -1 on error.
#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_record_host_fingerprint(
    handle: *const ScampiSsh,
    connection_id: i64,
) -> i32 {
    if handle.is_null() || connection_id <= 0 {
        return -1;
    }
    let key = match unsafe { (*handle).session.lock() } {
        Ok(session) => session.verified_host_key(),
        Err(_) => return -1,
    };
    let Some(fingerprint) = key.as_ref().and_then(host_key_fingerprint) else {
        return 0;
    };
    let result = open_default_storage().and_then(|storage| {
        let current = storage
            .get_connection(connection_id)
            .map_err(|error| error.to_string())?
            .and_then(|connection| connection.host_fingerprint);
        if current.as_deref() == Some(fingerprint.as_str()) {
            return Ok(false);
        }
        storage
            .set_host_fingerprint(connection_id, &fingerprint)
            .map_err(|error| error.to_string())
    });
    match result {
        Ok(true) => 1,
        Ok(false) => 0,
        Err(error) => {
            log::warn!("impronta host non salvata per la connessione {connection_id}: {error}");
            -1
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_connect_json(config_json: *const c_char) -> *mut ScampiSsh {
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
    if request.connection_id > 0 {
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
    match SshSession::connect(config) {
        Ok(session) => ssh_handle(session),
        Err(error) => {
            log::warn!("SSH session start: {error}");
            ptr::null_mut()
        }
    }
}

fn ssh_handle(session: SshSession) -> *mut ScampiSsh {
    let sftp = session.sftp_client();
    let sftp_factory = session.sftp_factory();
    let exec = session.exec_client();
    Box::into_raw(Box::new(ScampiSsh {
        session: std::sync::Mutex::new(session),
        sftp,
        sftp_factory,
        transfer_clients: std::sync::Mutex::new(Vec::new()),
        exec,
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
    ssh_handle(child)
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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_read(
    handle: *mut ScampiSsh,
    buffer: *mut u8,
    capacity: usize,
) -> isize {
    if handle.is_null() || buffer.is_null() {
        return -1;
    }
    let destination = unsafe { slice::from_raw_parts_mut(buffer, capacity) };
    match unsafe { (*handle).session.lock() } {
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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_scroll(handle: *mut ScampiSsh, lines: i32) -> i32 {
    if handle.is_null() {
        return -1;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => {
            if session.scroll(lines) {
                0
            } else {
                -1
            }
        }
        Err(_) => -1,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_ssh_exec(handle: *mut ScampiSsh, command: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() {
            return Err("null SSH session".to_owned());
        }
        let command = read_c_string(command, "command")?
            .ok_or_else(|| "missing remote command".to_owned())?;
        unsafe { (*handle).exec.exec(&command) }
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_paste_upload(
    handle: *mut ScampiSsh,
    items_json: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() {
            return Err("null SSH session".to_owned());
        }
        let json = read_c_string(items_json, "items_json")?
            .ok_or_else(|| "missing paste items".to_owned())?;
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
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.upload_paste(items)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_new() -> *mut ScampiTransfer {
    Box::into_raw(Box::new(ScampiTransfer {
        progress: std::sync::Arc::new(TransferProgress::default()),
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

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_status(transfer: *mut ScampiTransfer) -> *mut c_char {
    ffi_guard(|| {
        if transfer.is_null() {
            return Err("null transfer".to_owned());
        }
        Ok(unsafe { (*transfer).progress.snapshot() })
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_wait(transfer: *mut ScampiTransfer) -> *mut c_char {
    ffi_guard(|| {
        if transfer.is_null() {
            return Err("null transfer".to_owned());
        }
        let progress = unsafe { (*transfer).progress.clone() };
        let deadline = Instant::now() + StdDuration::from_secs(1800);
        loop {
            let snapshot = progress.snapshot();
            if snapshot.done || snapshot.cancelled {
                return Ok(snapshot);
            }
            if Instant::now() >= deadline {
                progress.fail("timeout trasferimento");
                return Ok(progress.snapshot());
            }
            std::thread::sleep(StdDuration::from_millis(50));
        }
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_transfer_start(
    handle: *mut ScampiSsh,
    slot: u32,
    operation: *const c_char,
    local_path: *const c_char,
    remote_path: *const c_char,
    transfer: *mut ScampiTransfer,
) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() || transfer.is_null() {
            return Err("null SSH session or transfer".to_owned());
        }
        let operation = read_c_string(operation, "operation")?
            .ok_or_else(|| "missing transfer operation".to_owned())?;
        let local = read_c_string(local_path, "local_path")?
            .ok_or_else(|| "missing local path".to_owned())?;
        let remote = read_c_string(remote_path, "remote_path")?
            .ok_or_else(|| "missing remote path".to_owned())?;
        let kind = match operation.as_str() {
            "upload" => TransferKind::Upload,
            "download" => TransferKind::Download,
            other => return Err(format!("operazione non valida: {other}")),
        };
        let slot = slot.min(3) as usize;
        let client = {
            let session = unsafe { &*handle };
            let mut clients = session
                .transfer_clients
                .lock()
                .map_err(|_| "transfer pool lock poisoned".to_owned())?;
            while clients.len() <= slot {
                clients.push(session.sftp_factory.open()?);
            }
            clients[slot].clone()
        };
        let progress = unsafe { (*transfer).progress.clone() };
        if let Err(error) =
            client.start_transfer(kind, Path::new(&local), &remote, progress.clone())
        {
            progress.fail(error.clone());
            return Err(error);
        }
        Ok(serde_json::json!({ "started": true }))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_list(handle: *mut ScampiSsh, path: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let path = read_c_string(path, "path")?.ok_or_else(|| "missing SFTP path".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.list(&path)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_chmod(
    handle: *mut ScampiSsh,
    path: *const c_char,
    mode: u32,
) -> *mut c_char {
    ffi_guard(|| {
        let path = read_c_string(path, "path")?.ok_or_else(|| "missing path".to_owned())?;
        let session = unsafe { (*handle).session.lock() }
            .map_err(|_| "SSH session lock poisoned".to_owned())?;
        let client = session
            .sftp_client()
            .ok_or_else(|| "SFTP non disponibile su questa sessione".to_owned())?;
        client.chmod(&path, mode)?;
        Ok(())
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_mkdir(handle: *mut ScampiSsh, path: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let path = read_c_string(path, "path")?.ok_or_else(|| "missing SFTP path".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.mkdir(&path)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_create_file(
    handle: *mut ScampiSsh,
    path: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() {
            return Err("null SSH session".to_owned());
        }
        let path = read_c_string(path, "path")?.ok_or_else(|| "missing SFTP path".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.create_file(&path)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_symlink(
    handle: *mut ScampiSsh,
    link_path: *const c_char,
    target: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        if handle.is_null() {
            return Err("null SSH session".to_owned());
        }
        let link =
            read_c_string(link_path, "link_path")?.ok_or_else(|| "missing link path".to_owned())?;
        let target =
            read_c_string(target, "target")?.ok_or_else(|| "missing link target".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.symlink(&link, &target)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_rename(
    handle: *mut ScampiSsh,
    old_path: *const c_char,
    new_path: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        let old =
            read_c_string(old_path, "old_path")?.ok_or_else(|| "missing old path".to_owned())?;
        let new =
            read_c_string(new_path, "new_path")?.ok_or_else(|| "missing new path".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.rename(&old, &new)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_delete(handle: *mut ScampiSsh, path: *const c_char) -> *mut c_char {
    ffi_guard(|| {
        let path = read_c_string(path, "path")?.ok_or_else(|| "missing SFTP path".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.delete(&path)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_upload(
    handle: *mut ScampiSsh,
    local_path: *const c_char,
    remote_path: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        let local = read_c_string(local_path, "local_path")?
            .ok_or_else(|| "missing local path".to_owned())?;
        let remote = read_c_string(remote_path, "remote_path")?
            .ok_or_else(|| "missing remote path".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.upload(Path::new(&local), &remote)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn scampi_sftp_download(
    handle: *mut ScampiSsh,
    remote_path: *const c_char,
    local_path: *const c_char,
) -> *mut c_char {
    ffi_guard(|| {
        let remote = read_c_string(remote_path, "remote_path")?
            .ok_or_else(|| "missing remote path".to_owned())?;
        let local = read_c_string(local_path, "local_path")?
            .ok_or_else(|| "missing local path".to_owned())?;
        let sftp =
            unsafe { (*handle).sftp.as_ref() }.ok_or_else(|| "SFTP non disponibile".to_owned())?;
        sftp.download(&remote, Path::new(&local))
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
) -> *mut c_char {
    ffi_guard(|| {
        let remote_host = read_c_string(remote_host, "remote_host")?
            .ok_or_else(|| "missing remote host".to_owned())?;
        let session = unsafe { (*handle).session.lock() }
            .map_err(|_| "SSH session lock poisoned".to_owned())?;
        let local_port = session.create_tunnel(local_port, &remote_host, remote_port)?;
        Ok(TunnelDto { local_port })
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
pub extern "C" fn scampi_ssh_stop_tunnel(handle: *mut ScampiSsh, local_port: u16) -> i32 {
    if handle.is_null() {
        return -1;
    }
    match unsafe { (*handle).session.lock() } {
        Ok(session) => {
            if session.stop_tunnel(local_port) {
                0
            } else {
                -1
            }
        }
        Err(_) => -1,
    }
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
