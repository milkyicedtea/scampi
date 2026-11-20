use std::fs;
use std::path::Path;

use rusqlite::Connection;

use scampi_storage::{ConnectionInput, Storage};

fn create_legacy_db(path: &Path) {
    let conn = Connection::open(path).unwrap();
    conn.execute_batch(
        r#"
        CREATE TABLE groups (
            id INTEGER NOT NULL,
            name VARCHAR(255) NOT NULL,
            color VARCHAR(7),
            parent_id INTEGER,
            PRIMARY KEY (id)
        );
        CREATE TABLE tags (
            id INTEGER NOT NULL,
            name VARCHAR(100) NOT NULL,
            color VARCHAR(7),
            PRIMARY KEY (id),
            UNIQUE (name)
        );
        CREATE TABLE connections (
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
            last_connected_at DATETIME,
            created_at DATETIME NOT NULL,
            updated_at DATETIME NOT NULL,
            PRIMARY KEY (id)
        );
        CREATE TABLE connection_tags (
            connection_id INTEGER NOT NULL,
            tag_id INTEGER NOT NULL,
            PRIMARY KEY (connection_id, tag_id)
        );
        INSERT INTO groups VALUES (4, 'Prod', '#89b4fa', NULL);
        INSERT INTO tags VALUES (9, 'web', '#a6e3a1');
        INSERT INTO connections VALUES (
            2, 'BlackFries', 4, '159.195.57.19', 2222, 'cheek', 'key',
            '/home/cheek/.ssh/arch-blackfries-2026', NULL, NULL, NULL, NULL,
            'FHSdx3lpvJu+dLy+wik0Tovpbap6G9PkpaFC/Pe5r2M=', 'ssh', NULL,
            1280, 720, 0, 'auto', 1, 'nla',
            '2026-03-27 21:01:08.044435',
            '2026-03-27 19:36:32', '2026-03-27 20:01:08'
        );
        INSERT INTO connection_tags VALUES (2, 9);
        "#,
    )
    .unwrap();
}

#[tokio::test]
async fn imports_old_python_schema_and_adds_new_columns() {
    let dir = tempfile::tempdir().unwrap();
    let legacy = dir.path().join("remmona.db");
    let target = dir.path().join("scampi.db");
    create_legacy_db(&legacy);

    let storage = Storage::open(&target).await.unwrap();
    let report = storage.import_legacy(&legacy).await.unwrap();

    assert_eq!(report.groups, 1);
    assert_eq!(report.tags, 1);
    assert_eq!(report.connections, 1);
    assert_eq!(report.connection_tags, 1);
    assert!(report.legacy_snapshot.exists());
    assert_eq!(report.legacy_snapshot.parent(), target.parent());
    assert!(
        report.previous_backup.is_none(),
        "empty target needs no backup"
    );

    let connections = storage.list_connections().await.unwrap();
    assert_eq!(connections.len(), 1);
    let connection = &connections[0];
    assert_eq!(connection.id, 2);
    assert_eq!(connection.name, "BlackFries");
    assert_eq!(connection.group, Some(4));
    assert_eq!(connection.port, 2222);
    assert_eq!(connection.connection_type, "ssh");
    assert_eq!(connection.rdp_security, "nla");
    assert_eq!(
        connection.host_fingerprint.as_deref(),
        Some("FHSdx3lpvJu+dLy+wik0Tovpbap6G9PkpaFC/Pe5r2M=")
    );
    assert!(!connection.pinned);
    assert!(connection.last_error.is_none());
    assert!(connection.last_error_at.is_none());
    assert_eq!(
        connection.last_connected_at.as_deref(),
        Some("2026-03-27 21:01:08.044435")
    );

    // The Rust target schema has the dashboard columns that the legacy DB lacks.
    let check = Connection::open(&target).unwrap();
    let pinned: i64 = check
        .query_row("SELECT pinned FROM connections WHERE id = 2", [], |row| {
            row.get(0)
        })
        .unwrap();
    assert_eq!(pinned, 0);
    let last_error: Option<String> = check
        .query_row(
            "SELECT last_error FROM connections WHERE id = 2",
            [],
            |row| row.get(0),
        )
        .unwrap();
    assert_eq!(last_error, None);
}

#[tokio::test]
async fn missing_legacy_database_is_reported() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("scampi.db");
    let storage = Storage::open(&target).await.unwrap();
    let error = storage
        .import_legacy(&dir.path().join("does-not-exist.db"))
        .await
        .unwrap_err();
    assert!(error.to_string().contains("legacy database does not exist"));
}

#[tokio::test]
async fn imported_database_is_replaced_not_duplicated() {
    let dir = tempfile::tempdir().unwrap();
    let legacy = dir.path().join("remmona.db");
    let target = dir.path().join("scampi.db");
    create_legacy_db(&legacy);

    let storage = Storage::open(&target).await.unwrap();
    storage.import_legacy(&legacy).await.unwrap();
    storage.import_legacy(&legacy).await.unwrap();

    assert_eq!(storage.count_connections().await.unwrap(), 1);
    assert!(fs::metadata(&target).unwrap().len() > 0);
}

#[cfg(unix)]
#[tokio::test]
async fn read_only_legacy_dir_migrates_and_reimport_backs_up_scampi_data() {
    use std::os::unix::fs::PermissionsExt;

    let dir = tempfile::tempdir().unwrap();
    let legacy_dir = dir.path().join("Remmona");
    let target_dir = dir.path().join("Scampi");
    fs::create_dir_all(&legacy_dir).unwrap();
    let legacy = legacy_dir.join("remmona.db");
    create_legacy_db(&legacy);
    fs::set_permissions(&legacy_dir, fs::Permissions::from_mode(0o555)).unwrap();

    let storage = Storage::open(&target_dir.join("scampi.db")).await.unwrap();
    storage.import_legacy(&legacy).await.unwrap();
    let scampi_only = storage
        .create_connection(ConnectionInput {
            name: "Scampi only".to_owned(),
            host: "10.9.9.9".to_owned(),
            username: "me".to_owned(),
            ..ConnectionInput::default()
        })
        .await
        .unwrap();

    let report = storage.import_legacy(&legacy).await.unwrap();
    let backup = report
        .previous_backup
        .expect("non-empty target is backed up");
    assert_eq!(backup.parent(), Some(target_dir.as_path()));
    let saved = Storage::open(&backup).await.unwrap();
    assert!(saved.get_connection(scampi_only).await.unwrap().is_some());
    assert!(storage.get_connection(scampi_only).await.unwrap().is_none());

    fs::set_permissions(&legacy_dir, fs::Permissions::from_mode(0o755)).unwrap();
    assert_eq!(
        fs::read_dir(&legacy_dir).unwrap().count(),
        1,
        "Remmona dir untouched"
    );
}
