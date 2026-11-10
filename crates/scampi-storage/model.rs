use serde::{Deserialize, Serialize};

/// A saved SSH or RDP connection.
///
/// Field names and storage types intentionally mirror the Python schema so the
/// legacy importer can preserve ids, timestamps, and nullability.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Connection {
    pub id: i64,
    pub name: String,
    pub group: Option<i64>,
    pub host: String,
    pub port: i64,
    pub username: String,
    pub auth_type: String,
    pub key_path: Option<String>,
    pub description: Option<String>,
    pub color: Option<String>,
    pub jump_host_id: Option<i64>,
    pub bitwarden_id: Option<String>,
    pub host_fingerprint: Option<String>,
    pub connection_type: String,
    pub domain: Option<String>,
    pub rdp_width: Option<i64>,
    pub rdp_height: Option<i64>,
    pub rdp_fullscreen: bool,
    pub rdp_network: String,
    pub rdp_cert_ignore: bool,
    pub rdp_security: String,
    pub pinned: bool,
    pub last_connected_at: Option<String>,
    pub last_error: Option<String>,
    pub last_error_at: Option<String>,
    pub created_at: Option<String>,
    pub updated_at: Option<String>,
    #[serde(default)]
    pub tags: Vec<String>,
    /// Fields the user must check, set by importers (e.g. XPipe). Local-only.
    #[serde(default)]
    pub review_marks: Vec<ReviewMark>,
}

impl Default for Connection {
    fn default() -> Self {
        Self {
            id: 0,
            name: String::new(),
            group: None,
            host: String::new(),
            port: 22,
            username: String::new(),
            auth_type: "password".to_owned(),
            key_path: None,
            description: None,
            color: None,
            jump_host_id: None,
            bitwarden_id: None,
            host_fingerprint: None,
            connection_type: "ssh".to_owned(),
            domain: None,
            rdp_width: None,
            rdp_height: None,
            rdp_fullscreen: false,
            rdp_network: "auto".to_owned(),
            rdp_cert_ignore: false,
            rdp_security: "nla".to_owned(),
            pinned: false,
            last_connected_at: None,
            last_error: None,
            last_error_at: None,
            created_at: None,
            updated_at: None,
            tags: Vec::new(),
            review_marks: Vec::new(),
        }
    }
}

/// Writable connection fields used by the desktop CRUD dialog.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(default)]
pub struct ConnectionInput {
    pub name: String,
    pub group: Option<i64>,
    pub host: String,
    pub port: i64,
    pub username: String,
    pub auth_type: String,
    pub key_path: Option<String>,
    pub description: Option<String>,
    pub color: Option<String>,
    pub jump_host_id: Option<i64>,
    pub connection_type: String,
    pub domain: Option<String>,
    pub rdp_width: Option<i64>,
    pub rdp_height: Option<i64>,
    pub rdp_fullscreen: bool,
    pub rdp_network: String,
    pub rdp_cert_ignore: bool,
    pub rdp_security: String,
    pub pinned: bool,
}

impl Default for ConnectionInput {
    fn default() -> Self {
        Self {
            name: String::new(),
            group: None,
            host: String::new(),
            port: 22,
            username: String::new(),
            auth_type: "password".to_owned(),
            key_path: None,
            description: None,
            color: None,
            jump_host_id: None,
            connection_type: "ssh".to_owned(),
            domain: None,
            rdp_width: None,
            rdp_height: None,
            rdp_fullscreen: false,
            rdp_network: "auto".to_owned(),
            rdp_cert_ignore: false,
            rdp_security: "nla".to_owned(),
            pinned: false,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Group {
    pub id: i64,
    pub name: String,
    pub color: Option<String>,
    pub parent_id: Option<i64>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Tag {
    pub id: i64,
    pub name: String,
    pub color: Option<String>,
}

/// A connection field an importer could not carry over faithfully.
///
/// `field` uses the connection column names (`password`, `host`,
/// `jump_host_id`, `rdp_security`, …); `reason` is shown to the user.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ReviewMark {
    pub field: String,
    pub reason: String,
}
