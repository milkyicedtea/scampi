//! Bitwarden synchronization through the official `bw` CLI.
//!
//! The CLI owns the E2E encryption and supports cloud, self-hosted Bitwarden,
//! and Vaultwarden. Passwords are written to the child stdin, and the session
//! token is passed through `BW_SESSION`, never through argv.

use std::collections::HashSet;
use std::io::Write;
use std::process::{Command, Stdio};

use chrono::NaiveDateTime;
use serde::{Deserialize, Serialize};
use serde_json::Value;

use scampi_credentials::CredentialManager;
use scampi_storage::{Connection, ConnectionInput, Storage};

const ITEM_PREFIXES: &[&str] = &["[Scampi] ", "[Remmona] "];
const CLOUD_SERVER: &str = "https://vault.bitwarden.com";
pub const TWO_FACTOR_PREFIX: &str = "2FA_RICHIESTA: ";

pub fn is_managed_item_name(name: &str) -> bool {
    ITEM_PREFIXES.iter().any(|prefix| name.starts_with(prefix))
}

const STRING_FIELDS: &[&str] = &[
    "name",
    "host",
    "username",
    "domain",
    "group_name",
    "key_path",
    "description",
    "color",
    "auth_type",
    "rdp_network",
    "connection_type",
];

/// Reject control characters in string fields that ultimately reach the
/// database, keyring and SSH/RDP command lines.
pub fn sanitize_item(item: &Value) -> Value {
    let Some(object) = item.as_object() else {
        return Value::Null;
    };
    let mut result = object.clone();
    for field in STRING_FIELDS {
        if let Some(value) = result.get(*field) {
            let invalid = match value {
                Value::Null => false,
                Value::String(text) => text
                    .chars()
                    .any(|character| matches!(character, '\r' | '\n' | '\0')),
                _ => true,
            };
            if invalid {
                result.remove(*field);
            }
        }
    }
    if let Some(value) = result.get("port") {
        let port = match value {
            Value::Number(number) => number.as_i64(),
            Value::String(text) => text.trim().parse::<i64>().ok(),
            Value::Bool(value) => Some(i64::from(*value)),
            _ => None,
        };
        match port {
            Some(port) => {
                result.insert("port".to_owned(), Value::from(port));
            }
            None => {
                result.remove("port");
            }
        }
    }
    if let Some(value) = result.get("pinned") {
        let pinned = match value {
            Value::Bool(value) => Some(*value),
            Value::Number(number) => number.as_i64().map(|value| value != 0),
            _ => None,
        };
        match pinned {
            Some(pinned) => {
                result.insert("pinned".to_owned(), Value::Bool(pinned));
            }
            None => {
                result.remove("pinned");
            }
        }
    }
    Value::Object(result)
}

/// Build the JSON payload stored in the Bitwarden secure note.
///
/// `last_error`, `last_error_at` and `host_fingerprint` are intentionally
/// local-only and must never leave the machine.
pub fn connection_payload(
    connection: &Connection,
    group_name: Option<&str>,
    password: Option<&str>,
    passphrase: Option<&str>,
) -> Value {
    let mut payload = serde_json::json!({
        "remmona_version": 1,
        "connection_type": connection.connection_type,
        "name": connection.name,
        "host": connection.host,
        "port": connection.port,
        "username": connection.username,
        "auth_type": connection.auth_type,
        "key_path": connection.key_path,
        "description": connection.description,
        "color": connection.color,
        "group_name": group_name,
        "tags": connection.tags,
        "domain": connection.domain,
        "rdp_width": connection.rdp_width,
        "rdp_height": connection.rdp_height,
        "rdp_fullscreen": connection.rdp_fullscreen,
        "rdp_network": connection.rdp_network,
        "rdp_cert_ignore": connection.rdp_cert_ignore,
        "rdp_security": connection.rdp_security,
        "pinned": connection.pinned,
        "updated_at": connection.updated_at,
    });
    if let Some(password) = password.filter(|value| !value.is_empty()) {
        payload["password"] = Value::String(password.to_owned());
    }
    if let Some(passphrase) = passphrase.filter(|value| !value.is_empty()) {
        payload["passphrase"] = Value::String(passphrase.to_owned());
    }
    payload
}

pub fn available() -> bool {
    which("bw").is_some()
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SyncReport {
    pub pushed: usize,
    pub pulled: usize,
    pub conflicts: usize,
    pub errors: Vec<String>,
}

impl SyncReport {
    fn new() -> Self {
        Self {
            pushed: 0,
            pulled: 0,
            conflicts: 0,
            errors: Vec::new(),
        }
    }
}

pub struct BwClient {
    session: String,
}

impl BwClient {
    pub fn connect(
        server: &str,
        email: &str,
        password: &str,
        cloud: bool,
        method: Option<&str>,
        code: Option<&str>,
    ) -> std::result::Result<Self, String> {
        if !available() {
            return Err("Bitwarden CLI (`bw`) non installato".to_owned());
        }
        if !cloud {
            if !server.starts_with("https://") {
                return Err("URL Bitwarden: https:// obbligatorio".to_owned());
            }
            let output = run(&["config", "server", server], None, None)?;
            if !output.status.success() {
                return Err(last_line(&output.stderr, "config server fallito"));
            }
        } else {
            let _ = run(&["config", "server", CLOUD_SERVER], None, None);
        }

        // Login prompts for the password on stdin; re-running when already
        // logged in is harmless because unlock is tried next. Two-factor
        // methods use the CLI's `--method`/`--code` flags.
        let mut login_args = vec!["login", email];
        if let Some(method) = method.filter(|method| !method.is_empty()) {
            login_args.push("--method");
            login_args.push(method);
        }
        if let Some(code) = code.filter(|code| !code.is_empty()) {
            login_args.push("--code");
            login_args.push(code);
        }
        login_args.push("--raw");
        let login = run(&login_args, None, Some(password));
        if let Ok(output) = login {
            if output.status.success() {
                let session = String::from_utf8_lossy(&output.stdout).trim().to_owned();
                if !session.is_empty() {
                    CredentialManager::set_secret("bw_session", &session);
                    return Ok(Self { session });
                }
            }
            match code {
                None if login_requires_two_factor(&output) => {
                    return Err(format!(
                        "{TWO_FACTOR_PREFIX}{}",
                        last_line(&output.stderr, "verifica in due passaggi richiesta")
                    ));
                }
                Some(_) => return Err(last_line(&output.stderr, "login Bitwarden fallito")),
                None => {}
            }
        }

        let unlock = run(&["unlock", "--raw"], None, Some(password))?;
        if !unlock.status.success() {
            return Err(last_line(&unlock.stderr, "unlock Bitwarden fallito"));
        }
        let session = String::from_utf8_lossy(&unlock.stdout).trim().to_owned();
        if session.is_empty() {
            return Err("Bitwarden: sessione vuota".to_owned());
        }
        CredentialManager::set_secret("bw_session", &session);
        Ok(Self { session })
    }

    /// Use an already unlocked CLI session token, for tests and hosts that
    /// manage `bw` outside the desktop app.
    pub fn from_session(session: impl Into<String>) -> Self {
        Self {
            session: session.into(),
        }
    }

    pub fn from_saved_session() -> Option<Self> {
        let session = CredentialManager::secret("bw_session")?;
        if session.is_empty() {
            None
        } else {
            Some(Self { session })
        }
    }

    pub fn sync(&self) -> std::result::Result<(), String> {
        let output = run(&["sync"], Some(&self.session), None)?;
        if output.status.success() {
            Ok(())
        } else {
            Err(last_line(&output.stderr, "sync Bitwarden fallito"))
        }
    }

    pub fn list_items(&self) -> std::result::Result<Vec<Value>, String> {
        let output = run(&["list", "items"], Some(&self.session), None)?;
        if !output.status.success() {
            return Err(last_line(&output.stderr, "lettura vault fallita"));
        }
        serde_json::from_slice(&output.stdout)
            .map_err(|error| format!("JSON Bitwarden non valido: {error}"))
    }

    pub fn create_item(&self, item: &Value) -> std::result::Result<String, String> {
        let encoded = self.encode(item)?;
        let output = run(&["create", "item", &encoded], Some(&self.session), None)?;
        if !output.status.success() {
            return Err(last_line(&output.stderr, "creazione item fallita"));
        }
        let value: Value = serde_json::from_slice(&output.stdout)
            .map_err(|error| format!("item creato senza JSON: {error}"))?;
        value
            .get("id")
            .and_then(Value::as_str)
            .map(str::to_owned)
            .ok_or_else(|| "item creato senza id".to_owned())
    }

    pub fn edit_item(&self, id: &str, item: &Value) -> std::result::Result<(), String> {
        let encoded = self.encode(item)?;
        let output = run(&["edit", "item", id, &encoded], Some(&self.session), None)?;
        if output.status.success() {
            Ok(())
        } else {
            Err(last_line(&output.stderr, "modifica item fallita"))
        }
    }

    pub fn delete_item(&self, id: &str) -> std::result::Result<(), String> {
        let output = run(&["delete", "item", id], Some(&self.session), None)?;
        if output.status.success() {
            Ok(())
        } else {
            Err(last_line(&output.stderr, "eliminazione item fallita"))
        }
    }

    fn encode(&self, item: &Value) -> std::result::Result<String, String> {
        let json = serde_json::to_string(item).map_err(|error| error.to_string())?;
        let output = run(&["encode"], Some(&self.session), Some(&json))?;
        if output.status.success() {
            Ok(String::from_utf8_lossy(&output.stdout).trim().to_owned())
        } else {
            Err(last_line(&output.stderr, "encode Bitwarden fallito"))
        }
    }
}

/// Sync with the saved `bw` session, if any.
///
/// Transitional: `bw` still runs through blocking `std::process`, so the
/// future blocks its executor thread while a subprocess is running.
pub async fn auto_sync(storage: &Storage) -> std::result::Result<Option<SyncReport>, String> {
    let Some(client) = BwClient::from_saved_session() else {
        return Ok(None);
    };
    sync_connections(&client, storage).await.map(Some)
}

pub async fn sync_connections(
    client: &BwClient,
    storage: &Storage,
) -> std::result::Result<SyncReport, String> {
    let mut report = SyncReport::new();
    client.sync()?;

    let items = client
        .list_items()
        .map_err(|error| format!("lista vault: {error}"))?;
    let remote_ids: HashSet<String> = items
        .iter()
        .filter_map(|item| item.get("id").and_then(Value::as_str).map(str::to_owned))
        .collect();

    // Pull first so a remote edit is never overwritten before it is seen.
    for item in &items {
        let Some(name) = item.get("name").and_then(Value::as_str) else {
            continue;
        };
        if !is_managed_item_name(name) {
            continue;
        }
        if item.get("type").and_then(Value::as_i64) != Some(2) {
            continue;
        }
        let Some(notes) = item.get("notes").and_then(Value::as_str) else {
            continue;
        };
        let Ok(payload) = serde_json::from_str::<Value>(notes) else {
            continue;
        };
        if !payload.is_object() {
            continue;
        }
        let Some(id) = item.get("id").and_then(Value::as_str) else {
            continue;
        };
        let existing = storage
            .list_connections()
            .await
            .map_err(|error| error.to_string())?
            .into_iter()
            .find(|connection| connection.bitwarden_id.as_deref() == Some(id));
        if let Some(existing) = &existing
            && local_is_newer(
                existing.updated_at.as_deref(),
                payload.get("updated_at").and_then(Value::as_str),
            )
        {
            report.conflicts += 1;
            report
                .errors
                .push(format!("{name}: modifica locale più recente, pull saltato"));
            continue;
        }
        match pull_item(storage, id, &payload).await {
            Ok(()) => report.pulled += 1,
            Err(error) => report.errors.push(format!("{name}: {error}")),
        }
    }

    let local = storage
        .list_connections()
        .await
        .map_err(|error| error.to_string())?;
    for connection in &local {
        // A remote item deleted elsewhere should not make every later edit fail.
        if let Some(bw_id) = connection.bitwarden_id.as_deref()
            && !remote_ids.contains(bw_id)
        {
            storage
                .set_bitwarden_id(connection.id, None)
                .await
                .map_err(|error| error.to_string())?;
        }
        match push_connection(client, storage, connection.id).await {
            Ok(()) => report.pushed += 1,
            Err(error) => report.errors.push(format!("{}: {error}", connection.name)),
        }
    }

    Ok(report)
}

/// Delete the Bitwarden item linked to a local connection, if a vault session
/// is available. Returns `false` when there is no saved session or no link.
pub async fn delete_remote_connection(
    storage: &Storage,
    id: i64,
) -> std::result::Result<bool, String> {
    let Some(client) = BwClient::from_saved_session() else {
        return Ok(false);
    };
    let Some(connection) = storage
        .get_connection(id)
        .await
        .map_err(|error| error.to_string())?
    else {
        return Ok(false);
    };
    let Some(bw_id) = connection.bitwarden_id.as_deref() else {
        return Ok(false);
    };
    client.delete_item(bw_id)?;
    storage
        .set_bitwarden_id(id, None)
        .await
        .map_err(|error| error.to_string())?;
    Ok(true)
}

fn login_requires_two_factor(output: &std::process::Output) -> bool {
    login_requires_two_factor_text(
        &String::from_utf8_lossy(&output.stdout),
        &String::from_utf8_lossy(&output.stderr),
    )
}

pub fn login_requires_two_factor_text(stdout: &str, stderr: &str) -> bool {
    let text = format!("{stdout}{stderr}").to_ascii_lowercase();
    [
        "two-step",
        "two step",
        "2fa",
        "verification code",
        "authenticator",
        "yubikey",
        "email code",
    ]
    .iter()
    .any(|needle| text.contains(needle))
}

pub fn local_is_newer(local: Option<&str>, remote: Option<&str>) -> bool {
    let (Some(local), Some(remote)) = (local, remote) else {
        return false;
    };
    match (timestamp(local), timestamp(remote)) {
        (Some(local), Some(remote)) => local > remote,
        _ => local > remote,
    }
}

fn timestamp(value: &str) -> Option<i64> {
    NaiveDateTime::parse_from_str(value, "%Y-%m-%d %H:%M:%S")
        .ok()
        .map(|value| value.and_utc().timestamp())
        .or_else(|| {
            chrono::DateTime::parse_from_rfc3339(value)
                .ok()
                .map(|value| value.timestamp())
        })
}

async fn push_connection(
    client: &BwClient,
    storage: &Storage,
    id: i64,
) -> std::result::Result<(), String> {
    let connection = storage
        .get_connection(id)
        .await
        .map_err(|error| error.to_string())?
        .ok_or_else(|| "connessione non trovata".to_owned())?;
    let group_name = match connection.group {
        Some(group_id) => storage
            .list_groups()
            .await
            .ok()
            .and_then(|groups| groups.into_iter().find(|g| g.id == group_id))
            .map(|group| group.name),
        None => None,
    };
    let password = CredentialManager::password(id);
    let passphrase = connection
        .key_path
        .as_deref()
        .and_then(CredentialManager::passphrase);
    let payload = connection_payload(
        &connection,
        group_name.as_deref(),
        password.as_deref(),
        passphrase.as_deref(),
    );
    let item = serde_json::json!({
        "type": 2,
        "name": format!("[Scampi] {}", connection.name),
        "notes": payload.to_string(),
        "secureNote": {"type": 0},
        "favorite": false,
        "fields": [],
    });
    if let Some(bw_id) = connection.bitwarden_id.as_deref() {
        client.edit_item(bw_id, &item)?;
    } else {
        let new_id = client.create_item(&item)?;
        storage
            .set_bitwarden_id(id, Some(new_id))
            .await
            .map_err(|error| error.to_string())?;
    }
    Ok(())
}

async fn pull_item(
    storage: &Storage,
    bw_id: &str,
    payload: &Value,
) -> std::result::Result<(), String> {
    let payload = sanitize_item(payload);
    let existing = storage
        .list_connections()
        .await
        .map_err(|error| error.to_string())?
        .into_iter()
        .find(|connection| connection.bitwarden_id.as_deref() == Some(bw_id));
    let group = match payload.get("group_name").and_then(Value::as_str) {
        Some(name) => {
            let found = storage
                .list_groups()
                .await
                .ok()
                .and_then(|groups| groups.into_iter().find(|group| group.name == name))
                .map(|group| group.id);
            Some(match found {
                Some(id) => id,
                None => storage.create_group(name).await.unwrap_or(0),
            })
        }
        None => None,
    };
    let input = ConnectionInput {
        name: payload
            .get("name")
            .and_then(Value::as_str)
            .unwrap_or("Imported")
            .to_owned(),
        group: group.filter(|id| *id > 0),
        host: payload
            .get("host")
            .and_then(Value::as_str)
            .unwrap_or("")
            .to_owned(),
        port: payload.get("port").and_then(Value::as_i64).unwrap_or(22),
        username: payload
            .get("username")
            .and_then(Value::as_str)
            .unwrap_or("")
            .to_owned(),
        auth_type: payload
            .get("auth_type")
            .and_then(Value::as_str)
            .unwrap_or("password")
            .to_owned(),
        key_path: payload
            .get("key_path")
            .and_then(Value::as_str)
            .map(str::to_owned),
        description: payload
            .get("description")
            .and_then(Value::as_str)
            .map(str::to_owned),
        color: payload
            .get("color")
            .and_then(Value::as_str)
            .map(str::to_owned),
        connection_type: payload
            .get("connection_type")
            .and_then(Value::as_str)
            .unwrap_or("ssh")
            .to_owned(),
        domain: payload
            .get("domain")
            .and_then(Value::as_str)
            .map(str::to_owned),
        rdp_width: payload.get("rdp_width").and_then(Value::as_i64),
        rdp_height: payload.get("rdp_height").and_then(Value::as_i64),
        rdp_fullscreen: payload
            .get("rdp_fullscreen")
            .and_then(Value::as_bool)
            .unwrap_or(false),
        rdp_network: payload
            .get("rdp_network")
            .and_then(Value::as_str)
            .unwrap_or("auto")
            .to_owned(),
        rdp_cert_ignore: payload
            .get("rdp_cert_ignore")
            .and_then(Value::as_bool)
            .unwrap_or(false),
        rdp_security: payload
            .get("rdp_security")
            .and_then(Value::as_str)
            .unwrap_or("nla")
            .to_owned(),
        pinned: payload
            .get("pinned")
            .and_then(Value::as_bool)
            .unwrap_or(false),
        ..ConnectionInput::default()
    };
    let id = if let Some(existing) = existing {
        storage
            .update_connection(existing.id, input.clone())
            .await
            .map_err(|error| error.to_string())?;
        existing.id
    } else {
        storage
            .create_connection(input.clone())
            .await
            .map_err(|error| error.to_string())?
    };
    storage
        .set_bitwarden_id(id, Some(bw_id.to_owned()))
        .await
        .map_err(|error| error.to_string())?;
    if let Some(password) = payload.get("password").and_then(Value::as_str) {
        CredentialManager::set_password(id, password);
    }
    if let (Some(passphrase), Some(key_path)) = (
        payload.get("passphrase").and_then(Value::as_str),
        input.key_path.as_deref(),
    ) {
        CredentialManager::set_passphrase(key_path, passphrase);
    }
    Ok(())
}

fn run(
    args: &[&str],
    session: Option<&str>,
    stdin_text: Option<&str>,
) -> std::result::Result<std::process::Output, String> {
    let binary = which("bw").ok_or_else(|| "bw non installato".to_owned())?;
    let mut command = Command::new(binary);
    command.args(args);
    command.stdin(if stdin_text.is_some() {
        Stdio::piped()
    } else {
        Stdio::null()
    });
    command.stdout(Stdio::piped()).stderr(Stdio::piped());
    if let Some(session) = session {
        command.env("BW_SESSION", session);
    }
    let mut child = command.spawn().map_err(|error| error.to_string())?;
    if let Some(text) = stdin_text
        && let Some(mut stdin) = child.stdin.take()
    {
        stdin
            .write_all(text.as_bytes())
            .and_then(|_| stdin.write_all(b"\n"))
            .map_err(|error| error.to_string())?;
    }
    child.wait_with_output().map_err(|error| error.to_string())
}

fn last_line(stderr: &[u8], fallback: &str) -> String {
    String::from_utf8_lossy(stderr)
        .lines()
        .last()
        .map(str::trim)
        .filter(|line| !line.is_empty())
        .unwrap_or(fallback)
        .to_owned()
}

fn which(name: &str) -> Option<String> {
    let path = std::env::var_os("PATH")?;
    std::env::split_paths(&path)
        .map(|dir| dir.join(name))
        .find(|candidate| candidate.is_file())
        .map(|candidate| candidate.display().to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_sqlite_and_rfc3339_timestamps() {
        assert_eq!(timestamp("2026-11-05 01:20:00"), Some(1793841600));
        assert_eq!(timestamp("2026-11-05T01:20:00Z"), Some(1793841600));
        assert_eq!(timestamp("not a date"), None);
    }

    #[test]
    fn detects_newer_local_revision() {
        assert!(local_is_newer(
            Some("2026-11-05 02:00:00"),
            Some("2026-11-05 01:00:00")
        ));
        assert!(!local_is_newer(
            Some("2026-11-05 01:00:00"),
            Some("2026-11-05 02:00:00")
        ));
        assert!(!local_is_newer(None, Some("2026-11-05 02:00:00")));
    }
}
