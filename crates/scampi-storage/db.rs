use std::fs;
use std::path::{Path, PathBuf};

use rusqlite::{Connection as SqliteConnection, OpenFlags, Row, params};
use serde::{Deserialize, Serialize};

use scampi_core::paths::unique_backup_path;

use crate::model::{Connection, ConnectionInput, Group, ReviewMark, Tag};

#[derive(Debug, thiserror::Error)]
pub enum StorageError {
    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),

    #[error("SQLite error: {0}")]
    Sqlite(#[from] rusqlite::Error),

    #[error("core error: {0}")]
    Core(#[from] scampi_core::CoreError),

    #[error("legacy database does not exist: {0}")]
    LegacyMissing(PathBuf),

    #[error("legacy database is missing required table: {0}")]
    MissingTable(&'static str),

    #[error("legacy data is inconsistent: {0}")]
    InvalidData(String),

    #[error("could not back up to {path}: {source}")]
    Backup {
        path: PathBuf,
        source: rusqlite::Error,
    },
}

pub type Result<T, E = StorageError> = std::result::Result<T, E>;

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ImportReport {
    pub groups: usize,
    pub tags: usize,
    pub connections: usize,
    pub connection_tags: usize,
    /// Consistent copy of the legacy DB, stored next to `scampi.db`.
    pub legacy_snapshot: PathBuf,
    /// Copy of `scampi.db` taken before its contents were replaced; `None`
    /// when it was empty.
    pub previous_backup: Option<PathBuf>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ExportData {
    pub connections: Vec<Connection>,
    pub groups: Vec<Group>,
    pub tags: Vec<Tag>,
}

pub struct Storage {
    conn: SqliteConnection,
    path: PathBuf,
}

const SCHEMA: &str = r#"
CREATE TABLE IF NOT EXISTS groups (
    id INTEGER NOT NULL,
    name VARCHAR(255) NOT NULL,
    color VARCHAR(7),
    parent_id INTEGER,
    PRIMARY KEY (id),
    FOREIGN KEY(parent_id) REFERENCES groups (id) ON DELETE SET NULL
);

CREATE TABLE IF NOT EXISTS tags (
    id INTEGER NOT NULL,
    name VARCHAR(100) NOT NULL,
    color VARCHAR(7),
    PRIMARY KEY (id),
    UNIQUE (name)
);

CREATE TABLE IF NOT EXISTS connections (
    id INTEGER NOT NULL,
    name VARCHAR(255) NOT NULL,
    "group" INTEGER,
    host VARCHAR(255) NOT NULL,
    port INTEGER NOT NULL,
    username VARCHAR(255) NOT NULL,
    auth_type VARCHAR(20) NOT NULL,
    key_path VARCHAR(512),
    description TEXT,
    color VARCHAR(7),
    jump_host_id INTEGER,
    bitwarden_id TEXT,
    host_fingerprint TEXT,
    connection_type VARCHAR(10) NOT NULL,
    domain VARCHAR(255),
    rdp_width INTEGER,
    rdp_height INTEGER,
    rdp_fullscreen BOOLEAN NOT NULL,
    rdp_network VARCHAR(20) NOT NULL,
    rdp_cert_ignore BOOLEAN NOT NULL,
    rdp_security VARCHAR(10) NOT NULL,
    pinned INTEGER NOT NULL DEFAULT 0,
    last_connected_at DATETIME,
    last_error TEXT,
    last_error_at DATETIME,
    created_at DATETIME NOT NULL,
    updated_at DATETIME NOT NULL,
    review_marks TEXT,
    PRIMARY KEY (id),
    FOREIGN KEY("group") REFERENCES groups (id) ON DELETE SET NULL,
    FOREIGN KEY(jump_host_id) REFERENCES connections (id) ON DELETE SET NULL
);

CREATE TABLE IF NOT EXISTS connection_tags (
    connection_id INTEGER NOT NULL,
    tag_id INTEGER NOT NULL,
    PRIMARY KEY (connection_id, tag_id),
    CONSTRAINT uq_connection_tag UNIQUE (connection_id, tag_id),
    FOREIGN KEY(connection_id) REFERENCES connections (id) ON DELETE CASCADE,
    FOREIGN KEY(tag_id) REFERENCES tags (id) ON DELETE CASCADE
);
"#;

const SELECT_CONNECTIONS: &str = r#"
SELECT id, name, "group", host, port, username, auth_type, key_path,
       description, color, jump_host_id, bitwarden_id, host_fingerprint,
       connection_type, domain, rdp_width, rdp_height, rdp_fullscreen,
       rdp_network, rdp_cert_ignore, rdp_security, pinned,
       last_connected_at, last_error, last_error_at, created_at, updated_at,
       review_marks
FROM connections
ORDER BY name
"#;

const SELECT_CONNECTION_BY_ID: &str = r#"
SELECT id, name, "group", host, port, username, auth_type, key_path,
       description, color, jump_host_id, bitwarden_id, host_fingerprint,
       connection_type, domain, rdp_width, rdp_height, rdp_fullscreen,
       rdp_network, rdp_cert_ignore, rdp_security, pinned,
       last_connected_at, last_error, last_error_at, created_at, updated_at,
       review_marks
FROM connections
WHERE id = ?1
"#;

const SELECT_CONNECTIONS_BY_GROUP: &str = r#"
SELECT id, name, "group", host, port, username, auth_type, key_path,
       description, color, jump_host_id, bitwarden_id, host_fingerprint,
       connection_type, domain, rdp_width, rdp_height, rdp_fullscreen,
       rdp_network, rdp_cert_ignore, rdp_security, pinned,
       last_connected_at, last_error, last_error_at, created_at, updated_at,
       review_marks
FROM connections
WHERE "group" IS ?1
ORDER BY name
"#;

const INSERT_CONNECTION_FULL: &str = r#"
INSERT INTO connections (
    id, name, "group", host, port, username, auth_type, key_path, description,
    color, jump_host_id, bitwarden_id, host_fingerprint, connection_type,
    domain, rdp_width, rdp_height, rdp_fullscreen, rdp_network,
    rdp_cert_ignore, rdp_security, pinned, last_connected_at, last_error,
    last_error_at, created_at, updated_at, review_marks
) VALUES (
    ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15,
    ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25,
    COALESCE(?26, CURRENT_TIMESTAMP), COALESCE(?27, CURRENT_TIMESTAMP), ?28
)
"#;

const INSERT_CONNECTION_INPUT: &str = r#"
INSERT INTO connections (
    name, "group", host, port, username, auth_type, key_path, description,
    color, jump_host_id, connection_type, domain, rdp_width, rdp_height,
    rdp_fullscreen, rdp_network, rdp_cert_ignore, rdp_security, pinned,
    created_at, updated_at
) VALUES (
    ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15,
    ?16, ?17, ?18, ?19, CURRENT_TIMESTAMP, CURRENT_TIMESTAMP
)
"#;

const UPDATE_CONNECTION: &str = r#"
UPDATE connections SET
    name = ?2, "group" = ?3, host = ?4, port = ?5, username = ?6,
    auth_type = ?7, key_path = ?8, description = ?9, color = ?10,
    jump_host_id = ?11, connection_type = ?12, domain = ?13,
    rdp_width = ?14, rdp_height = ?15, rdp_fullscreen = ?16,
    rdp_network = ?17, rdp_cert_ignore = ?18, rdp_security = ?19,
    pinned = ?20, updated_at = CURRENT_TIMESTAMP
WHERE id = ?1
"#;

impl Storage {
    pub fn open(path: &Path) -> Result<Self> {
        if let Some(parent) = path.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent)?;
            }
        }
        let conn = SqliteConnection::open(path)?;
        let storage = Self {
            conn,
            path: path.to_path_buf(),
        };
        storage.init_schema()?;
        storage.ensure_connection_columns()?;
        set_file_permissions(path)?;
        Ok(storage)
    }

    /// List connections of any Scampi or Remmona database without opening it
    /// for writing (no schema upgrade, file left byte-identical).
    pub fn peek_connections(path: &Path) -> Result<Vec<Connection>> {
        let conn = SqliteConnection::open_with_flags(
            path,
            OpenFlags::SQLITE_OPEN_READ_ONLY | OpenFlags::SQLITE_OPEN_NO_MUTEX,
        )?;
        if !table_exists(&conn, "connections")? {
            return Err(StorageError::MissingTable("connections"));
        }
        read_connections(&conn)
    }

    fn init_schema(&self) -> Result<()> {
        self.conn.execute_batch(SCHEMA)?;
        Ok(())
    }

    fn ensure_connection_columns(&self) -> Result<()> {
        let existing = table_columns(&self.conn, "connections")?;
        let additions: &[(&str, &str)] = &[
            ("bitwarden_id", "TEXT"),
            ("connection_type", "TEXT NOT NULL DEFAULT 'ssh'"),
            ("domain", "TEXT"),
            ("rdp_width", "INTEGER"),
            ("rdp_height", "INTEGER"),
            ("rdp_fullscreen", "INTEGER NOT NULL DEFAULT 0"),
            ("rdp_network", "TEXT NOT NULL DEFAULT 'auto'"),
            ("rdp_cert_ignore", "INTEGER NOT NULL DEFAULT 0"),
            ("rdp_security", "TEXT NOT NULL DEFAULT 'nla'"),
            ("pinned", "INTEGER NOT NULL DEFAULT 0"),
            ("last_connected_at", "DATETIME"),
            ("host_fingerprint", "TEXT"),
            ("last_error", "TEXT"),
            ("last_error_at", "DATETIME"),
            ("review_marks", "TEXT"),
        ];
        for (name, declaration) in additions {
            if !existing.iter().any(|column| column == name) {
                let sql = format!("ALTER TABLE connections ADD COLUMN {name} {declaration}");
                self.conn.execute(&sql, [])?;
            }
        }
        Ok(())
    }

    pub fn list_connections(&self) -> Result<Vec<Connection>> {
        let mut stmt = self.conn.prepare(SELECT_CONNECTIONS)?;
        let rows = stmt.query_map([], row_to_connection)?;
        let mut connections = rows.collect::<std::result::Result<Vec<_>, _>>()?;
        for connection in &mut connections {
            connection.tags = self.tag_names_for_connection(connection.id)?;
        }
        Ok(connections)
    }

    pub fn count_connections(&self) -> Result<usize> {
        let count: i64 = self
            .conn
            .query_row("SELECT COUNT(*) FROM connections", [], |row| row.get(0))?;
        Ok(count.max(0) as usize)
    }

    pub fn get_connections_by_group(&self, group: Option<i64>) -> Result<Vec<Connection>> {
        let mut stmt = self.conn.prepare(SELECT_CONNECTIONS_BY_GROUP)?;
        let rows = stmt.query_map([group], row_to_connection)?;
        let mut connections = rows.collect::<std::result::Result<Vec<_>, _>>()?;
        for connection in &mut connections {
            connection.tags = self.tag_names_for_connection(connection.id)?;
        }
        Ok(connections)
    }

    pub fn search_connections(&self, query: &str) -> Result<Vec<Connection>> {
        let pattern = format!("%{query}%");
        let mut stmt = self.conn.prepare(
            r#"
            SELECT id, name, "group", host, port, username, auth_type, key_path,
                   description, color, jump_host_id, bitwarden_id, host_fingerprint,
                   connection_type, domain, rdp_width, rdp_height, rdp_fullscreen,
                   rdp_network, rdp_cert_ignore, rdp_security, pinned,
                   last_connected_at, last_error, last_error_at, created_at, updated_at,
                   review_marks
            FROM connections
            WHERE LOWER(name) LIKE LOWER(?1)
               OR LOWER(host) LIKE LOWER(?1)
               OR LOWER(COALESCE(description, '')) LIKE LOWER(?1)
            ORDER BY name
            "#,
        )?;
        let rows = stmt.query_map([pattern], row_to_connection)?;
        let mut connections = rows.collect::<std::result::Result<Vec<_>, _>>()?;
        for connection in &mut connections {
            connection.tags = self.tag_names_for_connection(connection.id)?;
        }
        Ok(connections)
    }

    pub fn get_connection(&self, id: i64) -> Result<Option<Connection>> {
        let mut stmt = self.conn.prepare(SELECT_CONNECTION_BY_ID)?;
        let mut rows = stmt.query_map([id], row_to_connection)?;
        match rows.next() {
            Some(row) => {
                let mut connection = row?;
                connection.tags = self.tag_names_for_connection(connection.id)?;
                Ok(Some(connection))
            }
            None => Ok(None),
        }
    }

    pub fn create_connection(&self, input: &ConnectionInput) -> Result<i64> {
        self.conn.execute(
            INSERT_CONNECTION_INPUT,
            params![
                input.name,
                input.group,
                input.host,
                input.port,
                input.username,
                input.auth_type,
                input.key_path,
                input.description,
                input.color,
                input.jump_host_id,
                input.connection_type,
                input.domain,
                input.rdp_width,
                input.rdp_height,
                i64::from(input.rdp_fullscreen),
                input.rdp_network,
                i64::from(input.rdp_cert_ignore),
                input.rdp_security,
                i64::from(input.pinned),
            ],
        )?;
        Ok(self.conn.last_insert_rowid())
    }

    pub fn update_connection(&self, id: i64, input: &ConnectionInput) -> Result<bool> {
        let changed = self.conn.execute(
            UPDATE_CONNECTION,
            params![
                id,
                input.name,
                input.group,
                input.host,
                input.port,
                input.username,
                input.auth_type,
                input.key_path,
                input.description,
                input.color,
                input.jump_host_id,
                input.connection_type,
                input.domain,
                input.rdp_width,
                input.rdp_height,
                i64::from(input.rdp_fullscreen),
                input.rdp_network,
                i64::from(input.rdp_cert_ignore),
                input.rdp_security,
                i64::from(input.pinned),
            ],
        )?;
        Ok(changed > 0)
    }

    pub fn delete_connection(&self, id: i64) -> Result<bool> {
        self.conn
            .execute("DELETE FROM connection_tags WHERE connection_id = ?1", [id])?;
        let changed = self
            .conn
            .execute("DELETE FROM connections WHERE id = ?1", [id])?;
        Ok(changed > 0)
    }

    pub fn duplicate_connection(&self, id: i64) -> Result<Option<i64>> {
        let changed = self.conn.execute(
            r#"
            INSERT INTO connections (
                name, "group", host, port, username, auth_type, key_path,
                description, color, jump_host_id, connection_type, domain,
                rdp_width, rdp_height, rdp_fullscreen, rdp_network,
                rdp_cert_ignore, rdp_security, pinned, review_marks,
                created_at, updated_at
            )
            SELECT name || ' (Copy)', "group", host, port, username, auth_type,
                   key_path, description, color, jump_host_id, connection_type,
                   domain, rdp_width, rdp_height, rdp_fullscreen, rdp_network,
                   rdp_cert_ignore, rdp_security, pinned, review_marks,
                   CURRENT_TIMESTAMP, CURRENT_TIMESTAMP
            FROM connections WHERE id = ?1
            "#,
            [id],
        )?;
        if changed == 0 {
            Ok(None)
        } else {
            Ok(Some(self.conn.last_insert_rowid()))
        }
    }

    pub fn set_pinned(&self, id: i64, pinned: bool) -> Result<bool> {
        let changed = self.conn.execute(
            "UPDATE connections SET pinned = ?2, updated_at = CURRENT_TIMESTAMP WHERE id = ?1",
            params![id, i64::from(pinned)],
        )?;
        Ok(changed > 0)
    }

    pub fn set_last_error(&self, id: i64, message: Option<&str>) -> Result<bool> {
        let text = message
            .map(|value| value.split_whitespace().collect::<Vec<_>>().join(" "))
            .filter(|value| !value.is_empty())
            .map(|value| value.chars().take(160).collect::<String>());
        // Local time, like Remmona (`datetime.now()`), so imported and new
        // values read the same way.
        let changed = self.conn.execute(
            "UPDATE connections SET last_error = ?2, \
             last_error_at = CASE WHEN ?2 IS NULL THEN NULL \
             ELSE datetime('now', 'localtime') END \
             WHERE id = ?1",
            params![id, text],
        )?;
        Ok(changed > 0)
    }

    /// Replace the review marks; an empty slice clears them.
    pub fn set_review_marks(&self, id: i64, marks: &[ReviewMark]) -> Result<bool> {
        let changed = self.conn.execute(
            "UPDATE connections SET review_marks = ?2 WHERE id = ?1",
            params![id, encode_review_marks(marks)],
        )?;
        Ok(changed > 0)
    }

    /// Store the SSH host-key fingerprint learned from a verified session.
    pub fn set_host_fingerprint(&self, id: i64, fingerprint: &str) -> Result<bool> {
        let changed = self.conn.execute(
            "UPDATE connections SET host_fingerprint = ?2 WHERE id = ?1",
            params![id, fingerprint],
        )?;
        Ok(changed > 0)
    }

    pub fn set_group(&self, id: i64, group: Option<i64>) -> Result<bool> {
        let changed = self.conn.execute(
            r#"UPDATE connections SET "group" = ?2, updated_at = CURRENT_TIMESTAMP WHERE id = ?1"#,
            params![id, group],
        )?;
        Ok(changed > 0)
    }

    pub fn set_bitwarden_id(&self, id: i64, bitwarden_id: Option<&str>) -> Result<bool> {
        let changed = self.conn.execute(
            "UPDATE connections SET bitwarden_id = ?2, updated_at = CURRENT_TIMESTAMP WHERE id = ?1",
            params![id, bitwarden_id],
        )?;
        Ok(changed > 0)
    }

    pub fn create_group(&self, name: &str) -> Result<i64> {
        self.create_group_with_color(name, "#89b4fa")
    }

    pub fn create_group_with_color(&self, name: &str, color: &str) -> Result<i64> {
        self.conn.execute(
            "INSERT INTO groups (name, color, parent_id) VALUES (?1, ?2, NULL)",
            params![name, color],
        )?;
        Ok(self.conn.last_insert_rowid())
    }

    pub fn rename_group(&self, id: i64, name: &str) -> Result<bool> {
        let changed = self.conn.execute(
            "UPDATE groups SET name = ?2 WHERE id = ?1",
            params![id, name],
        )?;
        Ok(changed > 0)
    }

    pub fn delete_group(&self, id: i64) -> Result<bool> {
        let tx = self.conn.unchecked_transaction()?;
        tx.execute(
            r#"UPDATE connections SET "group" = NULL WHERE "group" = ?1"#,
            [id],
        )?;
        let changed = tx.execute("DELETE FROM groups WHERE id = ?1", [id])?;
        tx.commit()?;
        Ok(changed > 0)
    }

    pub fn list_groups(&self) -> Result<Vec<Group>> {
        let mut stmt = self
            .conn
            .prepare("SELECT id, name, color, parent_id FROM groups ORDER BY name")?;
        let rows = stmt.query_map([], |row| {
            Ok(Group {
                id: row.get(0)?,
                name: row.get(1)?,
                color: row.get(2)?,
                parent_id: row.get(3)?,
            })
        })?;
        rows.collect::<std::result::Result<Vec<_>, _>>()
            .map_err(StorageError::from)
    }

    pub fn list_tags(&self) -> Result<Vec<Tag>> {
        let mut stmt = self
            .conn
            .prepare("SELECT id, name, color FROM tags ORDER BY name")?;
        let rows = stmt.query_map([], |row| {
            Ok(Tag {
                id: row.get(0)?,
                name: row.get(1)?,
                color: row.get(2)?,
            })
        })?;
        rows.collect::<std::result::Result<Vec<_>, _>>()
            .map_err(StorageError::from)
    }

    pub fn create_tag(&self, name: &str, color: &str) -> Result<i64> {
        self.conn.execute(
            "INSERT INTO tags (name, color) VALUES (?1, ?2)",
            params![name, color],
        )?;
        Ok(self.conn.last_insert_rowid())
    }

    pub fn get_or_create_tag(&self, name: &str, color: &str) -> Result<i64> {
        if let Ok(id) = self
            .conn
            .query_row("SELECT id FROM tags WHERE name = ?1", [name], |row| {
                row.get::<_, i64>(0)
            })
        {
            return Ok(id);
        }
        self.create_tag(name, color)
    }

    pub fn delete_tag(&self, tag_id: i64) -> Result<bool> {
        let tx = self.conn.unchecked_transaction()?;
        tx.execute("DELETE FROM connection_tags WHERE tag_id = ?1", [tag_id])?;
        let changed = tx.execute("DELETE FROM tags WHERE id = ?1", [tag_id])?;
        tx.commit()?;
        Ok(changed > 0)
    }

    pub fn add_tag_to_connection(&self, connection_id: i64, tag_id: i64) -> Result<bool> {
        let changed = self.conn.execute(
            "INSERT OR IGNORE INTO connection_tags (connection_id, tag_id) VALUES (?1, ?2)",
            params![connection_id, tag_id],
        )?;
        Ok(changed > 0)
    }

    pub fn remove_tag_from_connection(&self, connection_id: i64, tag_id: i64) -> Result<bool> {
        let changed = self.conn.execute(
            "DELETE FROM connection_tags WHERE connection_id = ?1 AND tag_id = ?2",
            params![connection_id, tag_id],
        )?;
        Ok(changed > 0)
    }

    pub fn tags_for_connection(&self, connection_id: i64) -> Result<Vec<Tag>> {
        let mut stmt = self.conn.prepare(
            r#"
            SELECT tags.id, tags.name, tags.color
            FROM tags
            JOIN connection_tags ON connection_tags.tag_id = tags.id
            WHERE connection_tags.connection_id = ?1
            ORDER BY tags.name
            "#,
        )?;
        let rows = stmt.query_map([connection_id], |row| {
            Ok(Tag {
                id: row.get(0)?,
                name: row.get(1)?,
                color: row.get(2)?,
            })
        })?;
        rows.collect::<std::result::Result<Vec<_>, _>>()
            .map_err(StorageError::from)
    }

    fn tag_names_for_connection(&self, connection_id: i64) -> Result<Vec<String>> {
        self.tags_for_connection(connection_id)
            .map(|tags| tags.into_iter().map(|tag| tag.name).collect())
    }

    pub fn export_all(&self) -> Result<ExportData> {
        Ok(ExportData {
            connections: self.list_connections()?,
            groups: self.list_groups()?,
            tags: self.list_tags()?,
        })
    }

    /// Replace all groups, tags, and connections, preserving their ids.
    pub fn import_all(&mut self, data: &ExportData) -> Result<()> {
        let tx = self.conn.transaction()?;
        tx.execute("DELETE FROM connection_tags", [])?;
        tx.execute("DELETE FROM connections", [])?;
        tx.execute("DELETE FROM tags", [])?;
        tx.execute("DELETE FROM groups", [])?;
        for group in &data.groups {
            tx.execute(
                "INSERT INTO groups (id, name, color, parent_id) VALUES (?1, ?2, ?3, ?4)",
                params![group.id, group.name, group.color, group.parent_id],
            )?;
        }
        for tag in &data.tags {
            tx.execute(
                "INSERT INTO tags (id, name, color) VALUES (?1, ?2, ?3)",
                params![tag.id, tag.name, tag.color],
            )?;
        }
        for connection in &data.connections {
            tx.execute(
                INSERT_CONNECTION_FULL,
                params![
                    connection.id,
                    connection.name,
                    connection.group,
                    connection.host,
                    connection.port,
                    connection.username,
                    connection.auth_type,
                    connection.key_path,
                    connection.description,
                    connection.color,
                    connection.jump_host_id,
                    connection.bitwarden_id,
                    connection.host_fingerprint,
                    connection.connection_type,
                    connection.domain,
                    connection.rdp_width,
                    connection.rdp_height,
                    i64::from(connection.rdp_fullscreen),
                    connection.rdp_network,
                    i64::from(connection.rdp_cert_ignore),
                    connection.rdp_security,
                    i64::from(connection.pinned),
                    connection.last_connected_at,
                    connection.last_error,
                    connection.last_error_at,
                    connection.created_at,
                    connection.updated_at,
                    encode_review_marks(&connection.review_marks),
                ],
            )?;
        }
        tx.commit()?;
        Ok(())
    }

    /// Replace the target tables with the contents of a legacy Python DB.
    ///
    /// The legacy DB is only opened read-only and never written next to: a
    /// consistent snapshot of it goes beside `scampi.db`. When `scampi.db`
    /// already holds data it is backed up first, so re-running a migration
    /// never silently loses Scampi-side edits.
    pub fn import_legacy(&mut self, legacy_path: &Path) -> Result<ImportReport> {
        if !legacy_path.is_file() {
            return Err(StorageError::LegacyMissing(legacy_path.to_path_buf()));
        }
        let legacy = SqliteConnection::open_with_flags(
            legacy_path,
            OpenFlags::SQLITE_OPEN_READ_ONLY | OpenFlags::SQLITE_OPEN_NO_MUTEX,
        )?;

        if !table_exists(&legacy, "connections")? {
            return Err(StorageError::MissingTable("connections"));
        }

        let dir = self
            .path
            .parent()
            .filter(|parent| !parent.as_os_str().is_empty())
            .unwrap_or_else(|| Path::new("."));
        let legacy_name = legacy_path
            .file_name()
            .map(|name| name.to_string_lossy().into_owned())
            .unwrap_or_else(|| "remmona.db".to_owned());
        let legacy_snapshot = unique_backup_path(dir, &legacy_name);
        vacuum_into(&legacy, &legacy_snapshot)?;
        let previous_backup = if self.has_data()? {
            let name = self
                .path
                .file_name()
                .map(|name| name.to_string_lossy().into_owned())
                .unwrap_or_else(|| "scampi.db".to_owned());
            let backup = unique_backup_path(dir, &name);
            vacuum_into(&self.conn, &backup)?;
            Some(backup)
        } else {
            None
        };

        let groups = read_groups(&legacy)?;
        let tags = read_tags(&legacy)?;
        let connections = read_connections(&legacy)?;
        let connection_tags = read_connection_tags(&legacy)?;

        let tx = self.conn.transaction()?;
        tx.execute("DELETE FROM connection_tags", [])?;
        tx.execute("DELETE FROM connections", [])?;
        tx.execute("DELETE FROM tags", [])?;
        tx.execute("DELETE FROM groups", [])?;

        for group in &groups {
            tx.execute(
                "INSERT OR REPLACE INTO groups (id, name, color, parent_id) VALUES (?1, ?2, ?3, ?4)",
                params![group.id, group.name, group.color, group.parent_id],
            )?;
        }
        for tag in &tags {
            tx.execute(
                "INSERT OR REPLACE INTO tags (id, name, color) VALUES (?1, ?2, ?3)",
                params![tag.id, tag.name, tag.color],
            )?;
        }
        for connection in &connections {
            tx.execute(
                INSERT_CONNECTION,
                params![
                    connection.id,
                    connection.name,
                    connection.group,
                    connection.host,
                    connection.port,
                    connection.username,
                    connection.auth_type,
                    connection.key_path,
                    connection.description,
                    connection.color,
                    connection.jump_host_id,
                    connection.bitwarden_id,
                    connection.host_fingerprint,
                    connection.connection_type,
                    connection.domain,
                    connection.rdp_width,
                    connection.rdp_height,
                    i64::from(connection.rdp_fullscreen),
                    connection.rdp_network,
                    i64::from(connection.rdp_cert_ignore),
                    connection.rdp_security,
                    i64::from(connection.pinned),
                    connection.last_connected_at,
                    connection.last_error,
                    connection.last_error_at,
                    connection.created_at,
                    connection.updated_at,
                ],
            )?;
        }
        for (connection_id, tag_id) in &connection_tags {
            tx.execute(
                "INSERT OR IGNORE INTO connection_tags (connection_id, tag_id) VALUES (?1, ?2)",
                params![connection_id, tag_id],
            )?;
        }
        tx.commit()?;

        Ok(ImportReport {
            groups: groups.len(),
            tags: tags.len(),
            connections: connections.len(),
            connection_tags: connection_tags.len(),
            legacy_snapshot,
            previous_backup,
        })
    }

    fn has_data(&self) -> Result<bool> {
        Ok(self.conn.query_row(
            "SELECT EXISTS(SELECT 1 FROM connections) OR EXISTS(SELECT 1 FROM groups) \
             OR EXISTS(SELECT 1 FROM tags)",
            [],
            |row| row.get(0),
        )?)
    }
}

/// Write a consistent copy of `conn`'s main database to `destination`
/// (works on read-only connections) and restrict it to the owner.
fn vacuum_into(conn: &SqliteConnection, destination: &Path) -> Result<()> {
    conn.execute("VACUUM INTO ?1", [destination.to_string_lossy()])
        .map_err(|source| StorageError::Backup {
            path: destination.to_path_buf(),
            source,
        })?;
    set_file_permissions(destination)
}

const INSERT_CONNECTION: &str = r#"
INSERT OR REPLACE INTO connections (
    id, name, "group", host, port, username, auth_type, key_path,
    description, color, jump_host_id, bitwarden_id, host_fingerprint,
    connection_type, domain, rdp_width, rdp_height, rdp_fullscreen,
    rdp_network, rdp_cert_ignore, rdp_security, pinned,
    last_connected_at, last_error, last_error_at, created_at, updated_at
) VALUES (
    ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14,
    ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25,
    COALESCE(?26, CURRENT_TIMESTAMP), COALESCE(?27, CURRENT_TIMESTAMP)
)
"#;

fn row_to_connection(row: &Row<'_>) -> rusqlite::Result<Connection> {
    Ok(Connection {
        id: row.get(0)?,
        name: row.get(1)?,
        group: row.get(2)?,
        host: row.get(3)?,
        port: row.get(4)?,
        username: row.get(5)?,
        auth_type: row.get(6)?,
        key_path: row.get(7)?,
        description: row.get(8)?,
        color: row.get(9)?,
        jump_host_id: row.get(10)?,
        bitwarden_id: row.get(11)?,
        host_fingerprint: row.get(12)?,
        connection_type: row.get(13)?,
        domain: row.get(14)?,
        rdp_width: row.get(15)?,
        rdp_height: row.get(16)?,
        rdp_fullscreen: row.get::<_, i64>(17)? != 0,
        rdp_network: row.get(18)?,
        rdp_cert_ignore: row.get::<_, i64>(19)? != 0,
        rdp_security: row.get(20)?,
        pinned: row.get::<_, i64>(21)? != 0,
        last_connected_at: row.get(22)?,
        last_error: row.get(23)?,
        last_error_at: row.get(24)?,
        created_at: row.get(25)?,
        updated_at: row.get(26)?,
        tags: Vec::new(),
        review_marks: decode_review_marks(row.get(27)?),
    })
}

fn encode_review_marks(marks: &[ReviewMark]) -> Option<String> {
    if marks.is_empty() {
        return None;
    }
    serde_json::to_string(marks)
        .inspect_err(|error| log::error!("review_marks non serializzabili: {error}"))
        .ok()
}

fn decode_review_marks(text: Option<String>) -> Vec<ReviewMark> {
    text.and_then(|text| {
        serde_json::from_str(&text)
            .inspect_err(|error| log::warn!("review_marks illeggibili ignorati: {error}"))
            .ok()
    })
    .unwrap_or_default()
}

fn read_groups(conn: &SqliteConnection) -> Result<Vec<Group>> {
    if !table_exists(conn, "groups")? {
        return Ok(Vec::new());
    }
    let available = table_columns(conn, "groups")?;
    let select = select_list(&available, &["id", "name", "color", "parent_id"]);
    let sql = format!("SELECT {select} FROM groups ORDER BY id");
    let mut stmt = conn.prepare(&sql)?;
    let rows = stmt.query_map([], |row| {
        Ok(Group {
            id: row.get("id")?,
            name: row.get("name")?,
            color: row.get("color")?,
            parent_id: row.get("parent_id")?,
        })
    })?;
    rows.collect::<std::result::Result<Vec<_>, _>>()
        .map_err(StorageError::from)
}

fn read_tags(conn: &SqliteConnection) -> Result<Vec<Tag>> {
    if !table_exists(conn, "tags")? {
        return Ok(Vec::new());
    }
    let available = table_columns(conn, "tags")?;
    let select = select_list(&available, &["id", "name", "color"]);
    let sql = format!("SELECT {select} FROM tags ORDER BY id");
    let mut stmt = conn.prepare(&sql)?;
    let rows = stmt.query_map([], |row| {
        Ok(Tag {
            id: row.get("id")?,
            name: row.get("name")?,
            color: row.get("color")?,
        })
    })?;
    rows.collect::<std::result::Result<Vec<_>, _>>()
        .map_err(StorageError::from)
}

fn read_connections(conn: &SqliteConnection) -> Result<Vec<Connection>> {
    let available = table_columns(conn, "connections")?;
    let select = select_list(
        &available,
        &[
            "id",
            "name",
            "group",
            "host",
            "port",
            "username",
            "auth_type",
            "key_path",
            "description",
            "color",
            "jump_host_id",
            "bitwarden_id",
            "host_fingerprint",
            "connection_type",
            "domain",
            "rdp_width",
            "rdp_height",
            "rdp_fullscreen",
            "rdp_network",
            "rdp_cert_ignore",
            "rdp_security",
            "pinned",
            "last_connected_at",
            "last_error",
            "last_error_at",
            "created_at",
            "updated_at",
        ],
    );
    let sql = format!("SELECT {select} FROM connections ORDER BY id");
    let mut stmt = conn.prepare(&sql)?;
    let rows = stmt.query_map([], |row| {
        Ok(Connection {
            id: row.get("id")?,
            name: row.get("name")?,
            group: row.get("group")?,
            host: row.get("host")?,
            port: row.get::<_, Option<i64>>("port")?.unwrap_or(22),
            username: row.get("username")?,
            auth_type: row
                .get::<_, Option<String>>("auth_type")?
                .unwrap_or_else(|| "password".to_owned()),
            key_path: row.get("key_path")?,
            description: row.get("description")?,
            color: row.get("color")?,
            jump_host_id: row.get("jump_host_id")?,
            bitwarden_id: row.get("bitwarden_id")?,
            host_fingerprint: row.get("host_fingerprint")?,
            connection_type: row
                .get::<_, Option<String>>("connection_type")?
                .unwrap_or_else(|| "ssh".to_owned()),
            domain: row.get("domain")?,
            rdp_width: row.get("rdp_width")?,
            rdp_height: row.get("rdp_height")?,
            rdp_fullscreen: row.get::<_, Option<i64>>("rdp_fullscreen")?.unwrap_or(0) != 0,
            rdp_network: row
                .get::<_, Option<String>>("rdp_network")?
                .unwrap_or_else(|| "auto".to_owned()),
            rdp_cert_ignore: row.get::<_, Option<i64>>("rdp_cert_ignore")?.unwrap_or(0) != 0,
            rdp_security: row
                .get::<_, Option<String>>("rdp_security")?
                .unwrap_or_else(|| "nla".to_owned()),
            pinned: row.get::<_, Option<i64>>("pinned")?.unwrap_or(0) != 0,
            last_connected_at: row.get("last_connected_at")?,
            last_error: row.get("last_error")?,
            last_error_at: row.get("last_error_at")?,
            created_at: row.get("created_at")?,
            updated_at: row.get("updated_at")?,
            tags: Vec::new(),
            review_marks: Vec::new(),
        })
    })?;
    rows.collect::<std::result::Result<Vec<_>, _>>()
        .map_err(StorageError::from)
}

fn read_connection_tags(conn: &SqliteConnection) -> Result<Vec<(i64, i64)>> {
    if !table_exists(conn, "connection_tags")? {
        return Ok(Vec::new());
    }
    let available = table_columns(conn, "connection_tags")?;
    if !available.iter().any(|c| c == "connection_id") || !available.iter().any(|c| c == "tag_id") {
        return Ok(Vec::new());
    }
    let mut stmt = conn.prepare("SELECT connection_id, tag_id FROM connection_tags")?;
    let rows = stmt.query_map([], |row| Ok((row.get(0)?, row.get(1)?)))?;
    rows.collect::<std::result::Result<Vec<_>, _>>()
        .map_err(StorageError::from)
}

fn table_exists(conn: &SqliteConnection, table: &str) -> Result<bool> {
    let count: i64 = conn.query_row(
        "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name = ?1",
        [table],
        |row| row.get(0),
    )?;
    Ok(count > 0)
}

fn table_columns(conn: &SqliteConnection, table: &str) -> Result<Vec<String>> {
    let mut stmt = conn.prepare(&format!("PRAGMA table_info(\"{table}\")"))?;
    let rows = stmt.query_map([], |row| row.get::<_, String>(1))?;
    rows.collect::<std::result::Result<Vec<_>, _>>()
        .map_err(StorageError::from)
}

fn select_list(available: &[String], desired: &[&str]) -> String {
    desired
        .iter()
        .map(|column| {
            if available.iter().any(|candidate| candidate == column) {
                format!("\"{column}\"")
            } else {
                format!("NULL AS \"{column}\"")
            }
        })
        .collect::<Vec<_>>()
        .join(", ")
}

#[cfg(unix)]
fn set_file_permissions(path: &Path) -> Result<()> {
    use std::os::unix::fs::PermissionsExt;
    let mut perms = fs::metadata(path)?.permissions();
    perms.set_mode(0o600);
    fs::set_permissions(path, perms)?;
    Ok(())
}

#[cfg(not(unix))]
fn set_file_permissions(_path: &Path) -> Result<()> {
    Ok(())
}
