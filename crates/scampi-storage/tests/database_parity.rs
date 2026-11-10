use scampi_storage::{ConnectionInput, Storage};

fn input(name: &str) -> ConnectionInput {
    ConnectionInput {
        name: name.to_owned(),
        host: "192.168.1.1".to_owned(),
        port: 22,
        username: "admin".to_owned(),
        auth_type: "password".to_owned(),
        ..ConnectionInput::default()
    }
}

fn storage() -> (tempfile::TempDir, Storage) {
    let dir = tempfile::tempdir().unwrap();
    let storage = Storage::open(&dir.path().join("scampi.db")).unwrap();
    (dir, storage)
}

#[test]
fn get_connection_not_found() {
    let (_dir, storage) = storage();
    assert!(storage.get_connection(9999).unwrap().is_none());
}

#[test]
fn list_connections_is_sorted_by_name() {
    let (_dir, storage) = storage();
    storage.create_connection(&input("B Server")).unwrap();
    storage.create_connection(&input("A Server")).unwrap();
    let names: Vec<_> = storage
        .list_connections()
        .unwrap()
        .into_iter()
        .map(|connection| connection.name)
        .collect();
    assert_eq!(names, ["A Server", "B Server"]);
}

#[test]
fn delete_and_duplicate_missing_return_false_or_none() {
    let (_dir, storage) = storage();
    assert!(!storage.delete_connection(9999).unwrap());
    assert!(storage.duplicate_connection(9999).unwrap().is_none());
}

#[test]
fn search_matches_name_host_and_description() {
    let (_dir, storage) = storage();
    let mut web = input("Web Server");
    web.host = "web.example.com".to_owned();
    storage.create_connection(&web).unwrap();
    let mut db = input("DB Server");
    db.host = "db.example.com".to_owned();
    db.description = Some("primary database".to_owned());
    storage.create_connection(&db).unwrap();
    assert_eq!(storage.search_connections("web").unwrap().len(), 1);
    assert_eq!(storage.search_connections("example").unwrap().len(), 2);
    assert_eq!(storage.search_connections("primary").unwrap().len(), 1);
}

#[test]
fn connections_by_group_and_no_group() {
    let (_dir, storage) = storage();
    let group = storage
        .create_group_with_color("Production", "#ff0000")
        .unwrap();
    let mut grouped = input("Prod A");
    grouped.group = Some(group);
    storage.create_connection(&grouped).unwrap();
    storage.create_connection(&input("No Group")).unwrap();
    assert_eq!(
        storage.get_connections_by_group(Some(group)).unwrap().len(),
        1
    );
    assert_eq!(storage.get_connections_by_group(None).unwrap().len(), 1);
}

#[test]
fn create_group_preserves_color() {
    let (_dir, storage) = storage();
    let id = storage
        .create_group_with_color("Production", "#ff0000")
        .unwrap();
    let groups = storage.list_groups().unwrap();
    let group = groups.iter().find(|group| group.id == id).unwrap();
    assert_eq!(group.color.as_deref(), Some("#ff0000"));
}

#[test]
fn tag_crud_and_connection_association() {
    let (_dir, storage) = storage();
    let connection = storage.create_connection(&input("Tagged")).unwrap();
    let tag = storage.create_tag("production", "#0000ff").unwrap();

    assert!(storage.add_tag_to_connection(connection, tag).unwrap());
    assert!(!storage.add_tag_to_connection(connection, tag).unwrap());
    let tags = storage.tags_for_connection(connection).unwrap();
    assert_eq!(tags.len(), 1);
    assert_eq!(tags[0].name, "production");
    assert_eq!(
        storage.get_connection(connection).unwrap().unwrap().tags,
        ["production"]
    );
    assert_eq!(storage.list_connections().unwrap()[0].tags, ["production"]);

    assert!(storage.remove_tag_from_connection(connection, tag).unwrap());
    assert!(storage.tags_for_connection(connection).unwrap().is_empty());
    assert!(storage.delete_tag(tag).unwrap());
    assert!(!storage.delete_tag(tag).unwrap());
}

#[test]
fn get_or_create_tag_is_idempotent() {
    let (_dir, storage) = storage();
    let first = storage.get_or_create_tag("linux", "#a6e3a1").unwrap();
    let second = storage.get_or_create_tag("linux", "#ff0000").unwrap();
    assert_eq!(first, second);
    assert_eq!(storage.list_tags().unwrap().len(), 1);
}

#[test]
fn export_is_empty_for_new_database() {
    let (_dir, storage) = storage();
    let exported = storage.export_all().unwrap();
    assert!(exported.connections.is_empty());
    assert!(exported.groups.is_empty());
    assert!(exported.tags.is_empty());
}

#[test]
fn export_import_roundtrip() {
    let (_dir, mut storage) = storage();
    let group = storage.create_group_with_color("Prod", "#ff0000").unwrap();
    let mut connection = input("Alpha");
    connection.group = Some(group);
    storage.create_connection(&connection).unwrap();
    storage.create_tag("web", "#a6e3a1").unwrap();

    let exported = storage.export_all().unwrap();
    storage.import_all(&exported).unwrap();
    let re_exported = storage.export_all().unwrap();

    assert_eq!(re_exported.connections.len(), 1);
    assert_eq!(re_exported.connections[0].name, "Alpha");
    assert_eq!(re_exported.groups.len(), 1);
    assert_eq!(re_exported.groups[0].name, "Prod");
    assert_eq!(re_exported.tags.len(), 1);
    assert_eq!(re_exported.tags[0].name, "web");
}

#[test]
fn import_all_overwrites_existing_data() {
    let (_dir, mut storage) = storage();
    storage.create_connection(&input("Old")).unwrap();
    let mut exported = storage.export_all().unwrap();
    exported.connections.clear();
    exported.groups.clear();
    exported.tags.clear();
    storage.import_all(&exported).unwrap();
    assert_eq!(storage.count_connections().unwrap(), 0);
}

#[test]
fn last_error_is_normalized_truncated_and_cleared() {
    let (_dir, storage) = storage();
    let connection = storage.create_connection(&input("T")).unwrap();
    assert!(
        storage
            .set_last_error(
                connection,
                Some("  Autenticazione fallita:\n  password errata  ")
            )
            .unwrap()
    );
    let loaded = storage.get_connection(connection).unwrap().unwrap();
    assert_eq!(
        loaded.last_error.as_deref(),
        Some("Autenticazione fallita: password errata")
    );
    assert!(loaded.last_error_at.is_some());

    storage
        .set_last_error(connection, Some(&"x".repeat(500)))
        .unwrap();
    assert_eq!(
        storage
            .get_connection(connection)
            .unwrap()
            .unwrap()
            .last_error
            .unwrap()
            .len(),
        160
    );
    storage.set_last_error(connection, None).unwrap();
    let loaded = storage.get_connection(connection).unwrap().unwrap();
    assert!(loaded.last_error.is_none());
    assert!(loaded.last_error_at.is_none());
}

#[test]
fn set_last_error_unknown_id_is_noop() {
    let (_dir, storage) = storage();
    assert!(!storage.set_last_error(9999, Some("boom")).unwrap());
}

#[test]
fn pinned_create_update_and_clear() {
    let (_dir, storage) = storage();
    let mut pinned = input("Pinned");
    pinned.pinned = true;
    let id = storage.create_connection(&pinned).unwrap();
    assert!(storage.get_connection(id).unwrap().unwrap().pinned);
    assert!(storage.set_pinned(id, false).unwrap());
    assert!(!storage.get_connection(id).unwrap().unwrap().pinned);
}

#[test]
fn duplicate_name_and_fields_are_copied() {
    let (_dir, storage) = storage();
    let mut original = input("Original");
    original.port = 2222;
    let id = storage.create_connection(&original).unwrap();
    let copy = storage.duplicate_connection(id).unwrap().unwrap();
    let copied = storage.get_connection(copy).unwrap().unwrap();
    assert_ne!(copy, id);
    assert_eq!(copied.name, "Original (Copy)");
    assert_eq!(copied.port, 2222);
}

#[test]
fn connection_serialization_matches_python_fields() {
    let (_dir, storage) = storage();
    let mut connection = input("Test");
    connection.port = 2222;
    connection.description = Some("A test server".to_owned());
    let id = storage.create_connection(&connection).unwrap();
    let tag = storage.create_tag("production", "#a6e3a1").unwrap();
    storage.add_tag_to_connection(id, tag).unwrap();

    let value = serde_json::to_value(storage.get_connection(id).unwrap().unwrap()).unwrap();
    assert_eq!(value["name"], "Test");
    assert_eq!(value["host"], "192.168.1.1");
    assert_eq!(value["port"], 2222);
    assert_eq!(value["username"], "admin");
    assert_eq!(value["auth_type"], "password");
    assert_eq!(value["description"], "A test server");
    assert_eq!(value["tags"], serde_json::json!(["production"]));
    assert_eq!(value["jump_host_id"], serde_json::Value::Null);
    assert!(value["id"].is_number());
    assert!(value["created_at"].is_string());
    assert!(value["updated_at"].is_string());
}

#[test]
fn group_and_tag_serialization_match_python_fields() {
    let (_dir, storage) = storage();
    let group_id = storage
        .create_group_with_color("Staging", "#00ff00")
        .unwrap();
    let tag_id = storage.create_tag("docker", "#0000ff").unwrap();
    let group = storage
        .list_groups()
        .unwrap()
        .into_iter()
        .find(|group| group.id == group_id)
        .unwrap();
    let tag = storage
        .list_tags()
        .unwrap()
        .into_iter()
        .find(|tag| tag.id == tag_id)
        .unwrap();
    let group_value = serde_json::to_value(group).unwrap();
    let tag_value = serde_json::to_value(tag).unwrap();
    assert_eq!(group_value["name"], "Staging");
    assert_eq!(group_value["color"], "#00ff00");
    assert_eq!(group_value["parent_id"], serde_json::Value::Null);
    assert_eq!(tag_value["name"], "docker");
    assert_eq!(tag_value["color"], "#0000ff");
}
