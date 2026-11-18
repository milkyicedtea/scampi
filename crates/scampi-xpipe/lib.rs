//! Read-only importer for XPipe vaults (`~/.xpipe/storage`).
//!
//! Each entry lives in `stores/<uuid>/` as `entry.json` (name, category,
//! color, tags), `store.json` (connection data) and an optional `notes.md`.
//! Any JSON node may be wrapped as `{"secrets": [...]}`, encrypted under the
//! vault key from `vaultkey`. Vaults locked with a user passphrase use keys
//! that are not on disk: those connections are imported without credentials
//! and carry [`ReviewMark`]s.
//!
//! Layouts follow XPipe's open-source core plus the serialized field names of
//! its closed `io.xpipe.ext.proc` module: `ssh`, `rdpSimple`, `rdpTunnel`.
//! Everything Scampi cannot reproduce exactly becomes a review mark instead
//! of being dropped silently.

mod client;
mod crypto;
mod rdp;

use std::collections::{BTreeMap, HashMap};
use std::fs;
use std::path::{Path, PathBuf};

use scampi_storage::{ConnectionInput, ReviewMark};
use serde::{Deserialize, Serialize};
use serde_json::Value;

pub use crate::client::{RdpClient, RdpClientDetection, detect_rdp_client};
use crate::crypto::{VaultKey, decrypt_internal};

const DEFAULT_CATEGORY: &str = "97458c07-75c0-4f9d-a06e-92d8cdf67c40";
const LOCAL_MACHINE: &str = "f0ec68aa-63f5-405c-b178-9a4454556d6b";

const LOCKED: &str = "cifrata per un altro utente del vault XPipe";

#[derive(Debug, thiserror::Error)]
pub enum XpipeError {
    #[error("{0} non è una cartella storage di XPipe (manca stores/)")]
    NotAVault(PathBuf),
    #[error("errore di lettura su {path}: {source}")]
    Io {
        path: PathBuf,
        source: std::io::Error,
    },
    #[error("chiave del vault XPipe non valida: {0}")]
    VaultKey(String),
}

/// One XPipe connection mapped onto Scampi's fields.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct XpipeConnection {
    pub uuid: String,
    pub input: ConnectionInput,
    /// Category path below "All connections", e.g. `Clienti / Acme`.
    pub group: Option<String>,
    pub tags: Vec<String>,
    /// UUID of the XPipe SSH entry used as jump host.
    pub gateway: Option<String>,
    pub password: Option<String>,
    pub key_passphrase: Option<String>,
    pub review_marks: Vec<ReviewMark>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct XpipeVault {
    pub connections: Vec<XpipeConnection>,
    /// Entry type → count, for entries Scampi cannot represent
    /// (docker, scripts, shells, identities, RD gateways, VNC…).
    pub unsupported: BTreeMap<String, usize>,
}

/// Read every SSH and RDP connection from an XPipe `storage` directory.
///
/// `rdp_client` is the client XPipe launched RDP entries with; see
/// [`detect_rdp_client`].
pub fn read_vault(storage: &Path, rdp_client: RdpClient) -> Result<XpipeVault, XpipeError> {
    let stores_dir = storage.join("stores");
    if !stores_dir.is_dir() {
        return Err(XpipeError::NotAVault(storage.to_path_buf()));
    }
    let key_file = storage.join("vaultkey");
    let mut reader = Reader {
        storage: storage.to_path_buf(),
        key: if key_file.is_file() {
            Some(VaultKey::load(&key_file)?)
        } else {
            None
        },
        categories: HashMap::new(),
        rdp_client,
    };
    reader.categories = reader.categories();

    let mut vault = XpipeVault::default();
    for dir in read_dir(&stores_dir)? {
        let Some(entry) = reader.node_file(&dir.join("entry.json")) else {
            continue;
        };
        let Some(store) = reader.node_file(&dir.join("store.json")) else {
            continue;
        };
        if entry["template"].as_bool() == Some(true) {
            continue;
        }
        let kind = store["type"].as_str().unwrap_or("sconosciuto");
        let connection = match kind {
            "ssh" => reader.ssh(&dir, &entry, &store),
            "rdpSimple" => reader.rdp_simple(&dir, &entry, &store),
            "rdpTunnel" => reader.rdp_tunnel(&dir, &entry, &store),
            _ => None,
        };
        match connection {
            Some(connection) => vault.connections.push(connection),
            None => *vault.unsupported.entry(kind.to_owned()).or_default() += 1,
        }
    }
    Ok(vault)
}

/// Outcome of decoding an `OptionalEncryptedValue` node.
enum Node {
    Absent,
    Locked,
    Value(Value),
}

/// Credentials resolved from an `identity` value.
#[derive(Default)]
struct Identity {
    username: Option<String>,
    password: Option<String>,
    /// Why a configured password could not be imported.
    password_issue: Option<String>,
    auth: SshAuth,
    auth_issue: Option<(&'static str, String)>,
}

#[derive(Default)]
enum SshAuth {
    #[default]
    Password,
    Key {
        path: String,
        passphrase: Option<String>,
    },
    Agent,
}

struct Reader {
    storage: PathBuf,
    key: Option<VaultKey>,
    categories: HashMap<String, Option<String>>,
    rdp_client: RdpClient,
}

impl Reader {
    fn node(&self, value: &Value) -> Node {
        match (value.get("secrets").and_then(Value::as_array), &self.key) {
            (None, _) if value.is_null() => Node::Absent,
            (None, _) => Node::Value(value.clone()),
            (Some(_), None) => Node::Locked,
            (Some(secrets), Some(key)) => secrets
                .iter()
                .filter_map(|entry| {
                    let iteration = entry["iteration"].as_i64().unwrap_or(0);
                    let plain = key.decrypt(entry["secret"].as_str()?)?;
                    Some((iteration, serde_json::from_str::<Value>(&plain).ok()?))
                })
                .max_by_key(|(iteration, _)| *iteration)
                .map_or(Node::Locked, |(_, value)| Node::Value(value)),
        }
    }

    fn node_file(&self, path: &Path) -> Option<Value> {
        let text = fs::read_to_string(path).ok()?;
        let raw = serde_json::from_str::<Value>(&text)
            .inspect_err(|error| log::warn!("XPipe: {} illeggibile: {error}", path.display()))
            .ok()?;
        match self.node(&raw) {
            Node::Value(value) => Some(value),
            Node::Absent | Node::Locked => None,
        }
    }

    fn store(&self, uuid: &str) -> Option<Value> {
        self.node_file(&self.storage.join("stores").join(uuid).join("store.json"))
    }

    /// Display name of a referenced entry, for review messages.
    fn entry_name(&self, uuid: &str) -> String {
        self.node_file(&self.storage.join("stores").join(uuid).join("entry.json"))
            .and_then(|entry| entry["name"].as_str().map(str::to_owned))
            .unwrap_or_else(|| uuid.to_owned())
    }

    /// Category uuid → display path, skipping the "All connections" root and "Default".
    fn categories(&self) -> HashMap<String, Option<String>> {
        let mut raw: HashMap<String, (String, Option<String>)> = HashMap::new();
        for dir in read_dir(&self.storage.join("categories")).unwrap_or_default() {
            let Some(category) = self.node_file(&dir.join("category.json")) else {
                continue;
            };
            let (Some(uuid), Some(name)) = (category["uuid"].as_str(), category["name"].as_str())
            else {
                continue;
            };
            let parent = category["parentUuid"].as_str().map(str::to_owned);
            raw.insert(uuid.to_owned(), (name.trim().to_owned(), parent));
        }
        raw.keys()
            .map(|uuid| {
                let mut names = Vec::new();
                let mut current = Some(uuid.as_str());
                while let Some(id) = current {
                    let Some((name, parent)) = raw.get(id) else {
                        break;
                    };
                    // Roots ("All connections") have no parent.
                    if parent.is_none() || names.len() > 16 {
                        break;
                    }
                    if id != DEFAULT_CATEGORY {
                        names.push(name.as_str());
                    }
                    current = parent.as_deref();
                }
                names.reverse();
                let path = (!names.is_empty()).then(|| names.join(" / "));
                (uuid.clone(), path)
            })
            .collect()
    }

    /// Fields shared by every entry type: name, look, notes, group, tags.
    fn base(&self, dir: &Path, entry: &Value, connection_type: &str) -> Option<XpipeConnection> {
        let uuid = entry["uuid"].as_str()?.to_owned();
        let name = entry["name"].as_str()?.trim().to_owned();
        if name.is_empty() {
            return None;
        }
        Some(XpipeConnection {
            uuid,
            input: ConnectionInput {
                name,
                connection_type: connection_type.to_owned(),
                color: entry["color"].as_str().and_then(color).map(str::to_owned),
                pinned: entry["pinToTop"].as_bool().unwrap_or(false),
                description: fs::read_to_string(dir.join("notes.md"))
                    .ok()
                    .map(|notes| notes.trim().to_owned())
                    .filter(|notes| !notes.is_empty()),
                ..ConnectionInput::default()
            },
            group: entry["categoryUuid"]
                .as_str()
                .and_then(|id| self.categories.get(id).cloned().flatten()),
            tags: entry["tags"]
                .as_array()
                .map(|tags| {
                    tags.iter()
                        .filter_map(Value::as_str)
                        .map(str::trim)
                        .filter(|tag| !tag.is_empty())
                        .map(str::to_owned)
                        .collect()
                })
                .unwrap_or_default(),
            gateway: None,
            password: None,
            key_passphrase: None,
            review_marks: Vec::new(),
        })
    }

    fn ssh(&self, dir: &Path, entry: &Value, store: &Value) -> Option<XpipeConnection> {
        let mut connection = self.base(dir, entry, "ssh")?;
        connection.input.host = host_of(store)?;
        connection.input.port = store["port"].as_i64().unwrap_or(22);

        let identity = self.identity(&store["identity"]);
        if let Some(username) = identity.username {
            connection.input.username = username;
        } else {
            mark(
                &mut connection,
                "username",
                "utente non specificato in XPipe",
            );
        }
        connection.password = identity.password;
        if let Some(issue) = identity.password_issue {
            mark(
                &mut connection,
                "password",
                &format!("password non importata: {issue}"),
            );
        }
        match identity.auth {
            SshAuth::Password => {}
            SshAuth::Key { path, passphrase } => {
                connection.input.auth_type = "key".to_owned();
                if !Path::new(&path).is_file() {
                    mark(
                        &mut connection,
                        "key_path",
                        &format!("la chiave {path} non esiste su questo computer"),
                    );
                }
                connection.input.key_path = Some(path);
                connection.key_passphrase = passphrase;
            }
            SshAuth::Agent => connection.input.auth_type = "agent".to_owned(),
        }
        if let Some((field, issue)) = identity.auth_issue {
            mark(&mut connection, field, &issue);
        }

        if let Some(gateway) = store["gateway"].as_str().filter(|id| *id != LOCAL_MACHINE) {
            match self
                .store(gateway)
                .as_ref()
                .and_then(|g| g["type"].as_str())
            {
                Some("ssh") => connection.gateway = Some(gateway.to_owned()),
                kind => mark(
                    &mut connection,
                    "jump_host_id",
                    &format!(
                        "XPipe passava da «{}» ({}), che non è un host SSH importabile",
                        self.entry_name(gateway),
                        kind.unwrap_or("non leggibile")
                    ),
                ),
            }
        }
        if let Some(options) = store["additionalOptions"]
            .as_str()
            .map(str::trim)
            .filter(|options| !options.is_empty())
        {
            append_description(
                &mut connection,
                &format!("Opzioni SSH aggiuntive in XPipe:\n{options}"),
            );
            mark(
                &mut connection,
                "description",
                "opzioni SSH aggiuntive di XPipe non applicate (copiate nella descrizione)",
            );
        }
        Some(connection)
    }

    /// Resolve an `IdentityValue` (`inPlace` or `ref`).
    fn identity(&self, identity: &Value) -> Identity {
        let store = match identity["type"].as_str() {
            Some("inPlace") => identity["identityStore"].clone(),
            Some("ref") => {
                let Some(id) = identity["ref"].as_str() else {
                    return Identity::default();
                };
                match self.store(id) {
                    Some(store) => store,
                    None => {
                        return Identity {
                            password_issue: Some(format!(
                                "l'identità XPipe «{}» è {LOCKED} o mancante",
                                self.entry_name(id)
                            )),
                            ..Identity::default()
                        };
                    }
                }
            }
            _ => return Identity::default(),
        };
        let kind = store["type"].as_str().unwrap_or("sconosciuto");
        if !matches!(kind, "localIdentity" | "syncedIdentity") {
            return Identity {
                password_issue: Some(format!("identità XPipe di tipo {kind} non supportata")),
                ..Identity::default()
            };
        }

        let mut result = Identity {
            username: store["username"]
                .as_str()
                .map(str::trim)
                .filter(|username| !username.is_empty())
                .map(str::to_owned),
            ..Identity::default()
        };
        match self.node(&store["password"]) {
            Node::Value(strategy) => {
                (result.password, result.password_issue) = password_strategy(&strategy);
            }
            Node::Locked => result.password_issue = Some(LOCKED.to_owned()),
            Node::Absent => {}
        }
        match self.node(&store["sshIdentity"]) {
            Node::Value(strategy) => (result.auth, result.auth_issue) = self.ssh_auth(&strategy),
            Node::Locked => {
                result.auth_issue = Some(("auth_type", format!("chiave SSH {LOCKED}")));
            }
            Node::Absent => {}
        }
        result
    }

    fn ssh_auth(&self, strategy: &Value) -> (SshAuth, Option<(&'static str, String)>) {
        let kind = strategy["type"].as_str().unwrap_or("none");
        match kind {
            "none" => (SshAuth::Password, None),
            "file" | "certificateFile" => {
                let Some(file) = strategy["file"].as_str() else {
                    return (
                        SshAuth::Password,
                        Some(("key_path", "percorso della chiave mancante".to_owned())),
                    );
                };
                let (passphrase, passphrase_issue) = password_strategy(&strategy["password"]);
                let issue = match kind {
                    "certificateFile" => Some((
                        "auth_type",
                        "XPipe usava anche un certificato SSH, non supportato da Scampi".to_owned(),
                    )),
                    _ => passphrase_issue.map(|issue| ("key_path", format!("passphrase: {issue}"))),
                };
                let path = self.resolve_path(file);
                (SshAuth::Key { path, passphrase }, issue)
            }
            "inPlaceKey" => (
                SshAuth::Password,
                Some((
                    "key_path",
                    "la chiave privata è salvata dentro XPipe: esportala in un file e selezionala"
                        .to_owned(),
                )),
            ),
            "sshAgent" => (SshAuth::Agent, None),
            _ => (
                SshAuth::Agent,
                Some((
                    "auth_type",
                    format!("XPipe usava «{kind}»: Scampi usa l'agente SSH di sistema"),
                )),
            ),
        }
    }

    /// Expand XPipe's `<DATA>` (vault `storage/data`) and a leading `~`.
    fn resolve_path(&self, file: &str) -> String {
        if let Some(rest) = file.strip_prefix("<DATA>") {
            return self
                .storage
                .join("data")
                .join(rest.trim_start_matches(['/', '\\']))
                .to_string_lossy()
                .into_owned();
        }
        if let Some(rest) = file.strip_prefix('~') {
            if let Some(home) = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE"))
            {
                return PathBuf::from(home)
                    .join(rest.trim_start_matches(['/', '\\']))
                    .to_string_lossy()
                    .into_owned();
            }
        }
        file.to_owned()
    }
}

/// `(secret, issue)` for a `SecretRetrievalStrategy`. Prompt and none have
/// nothing to import and are not an issue: Scampi asks at connect time too.
fn password_strategy(strategy: &Value) -> (Option<String>, Option<String>) {
    match strategy["type"].as_str() {
        Some("inPlace") => {
            let value = &strategy["value"];
            let secret = (value["type"].as_str() == Some("internal"))
                .then(|| value["encryptedValue"].as_str())
                .flatten()
                .and_then(decrypt_internal);
            match secret {
                Some(secret) if secret.is_empty() => (None, None),
                Some(secret) => (Some(secret), None),
                None => (None, Some("valore XPipe non decifrabile".to_owned())),
            }
        }
        Some("passwordManager") => (
            None,
            Some("XPipe la leggeva dal password manager configurato".to_owned()),
        ),
        Some("customCommand") => (
            None,
            Some("XPipe la otteneva da un comando personalizzato".to_owned()),
        ),
        _ => (None, None),
    }
}

/// `host` is a plain string or `{"value": …, "available": [...]}`.
fn host_of(store: &Value) -> Option<String> {
    let host = match &store["host"] {
        Value::String(host) => host.as_str(),
        other => other["value"].as_str()?,
    };
    let host = host.trim();
    (!host.is_empty()).then(|| host.to_owned())
}

fn mark(connection: &mut XpipeConnection, field: &str, reason: &str) {
    connection.review_marks.push(ReviewMark {
        field: field.to_owned(),
        reason: reason.to_owned(),
    });
}

fn append_description(connection: &mut XpipeConnection, text: &str) {
    let description = connection.input.description.get_or_insert_with(String::new);
    if !description.is_empty() {
        description.push_str("\n\n");
    }
    description.push_str(text);
}

/// XPipe's `DataStoreColor` ids onto the Catppuccin palette used by Scampi.
fn color(id: &str) -> Option<&'static str> {
    Some(match id {
        "red" => "#f38ba8",
        "yellow" => "#f9e2af",
        "green" => "#a6e3a1",
        "cyan" => "#94e2d5",
        "blue" => "#89b4fa",
        "purple" => "#cba6f7",
        _ => return None,
    })
}

fn read_dir(path: &Path) -> Result<Vec<PathBuf>, XpipeError> {
    let io = |source| XpipeError::Io {
        path: path.to_path_buf(),
        source,
    };
    let mut dirs = Vec::new();
    for entry in fs::read_dir(path).map_err(io)? {
        let entry = entry.map_err(io)?;
        if entry.file_type().map_err(io)?.is_dir() {
            dirs.push(entry.path());
        }
    }
    dirs.sort();
    Ok(dirs)
}
