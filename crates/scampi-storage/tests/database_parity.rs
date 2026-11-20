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

async fn storage() -> (tempfile::TempDir, Storage) {
    let dir = tempfile::tempdir().unwrap();
    let storage = Storage::open(&dir.path().join("scampi.db")).await.unwrap();
    (dir, storage)
}

#[tokio::test]
async fn get_connection_not_found() {
    let (_dir, storage) = storage().await;
    assert!(storage.get_connection(9999).await.unwrap().is_none());
}

#[tokio::test]
async fn list_connections_is_sorted_by_name() {
    let (_dir, storage) = storage().await;
    storage.create_connection(input("B Server")).await.unwrap();
    storage.create_connection(input("A Server")).await.unwrap();
    let names: Vec<_> = storage
        .list_connections()
        .await
        .unwrap()
        .into_iter()
        .map(|connection| connection.name)
        .collect();
    assert_eq!(names, ["A Server", "B Server"]);
}

#[tokio::test]
async fn delete_and_duplicate_missing_return_false_or_none() {
    let (_dir, storage) = storage().await;
    assert!(!storage.delete_connection(9999).await.unwrap());
    assert!(storage.duplicate_connection(9999).await.unwrap().is_none());
}

#[tokio::test]
async fn search_matches_name_host_and_description() {
    let (_dir, storage) = storage().await;
    let mut web = input("Web Server");
    web.host = "web.example.com".to_owned();
    storage.create_connection(web).await.unwrap();
    let mut db = input("DB Server");
    db.host = "db.example.com".to_owned();
    db.description = Some("primary database".to_owned());
    storage.create_connection(db).await.unwrap();
    assert_eq!(storage.search_connections("web").await.unwrap().len(), 1);
    assert_eq!(
        storage.search_connections("example").await.unwrap().len(),
        2
    );
    assert_eq!(
        storage.search_connections("primary").await.unwrap().len(),
        1
    );
}

#[tokio::test]
async fn connections_by_group_and_no_group() {
    let (_dir, storage) = storage().await;
    let group = storage
        .create_group_with_color("Production", "#ff0000")
        .await
        .unwrap();
    let mut grouped = input("Prod A");
    grouped.group = Some(group);
    storage.create_connection(grouped).await.unwrap();
    storage.create_connection(input("No Group")).await.unwrap();
    assert_eq!(
        storage
            .get_connections_by_group(Some(group))
            .await
            .unwrap()
            .len(),
        1
    );
    assert_eq!(
        storage.get_connections_by_group(None).await.unwrap().len(),
        1
    );
}

#[tokio::test]
async fn create_group_preserves_color() {
    let (_dir, storage) = storage().await;
    let id = storage
        .create_group_with_color("Production", "#ff0000")
        .await
        .unwrap();
    let groups = storage.list_groups().await.unwrap();
    let group = groups.iter().find(|group| group.id == id).unwrap();
    assert_eq!(group.color.as_deref(), Some("#ff0000"));
}

#[tokio::test]
async fn tag_crud_and_connection_association() {
    let (_dir, storage) = storage().await;
    let connection = storage.create_connection(input("Tagged")).await.unwrap();
    let tag = storage.create_tag("production", "#0000ff").await.unwrap();

    assert!(
        storage
            .add_tag_to_connection(connection, tag)
            .await
            .unwrap()
    );
    assert!(
        !storage
            .add_tag_to_connection(connection, tag)
            .await
            .unwrap()
    );
    let tags = storage.tags_for_connection(connection).await.unwrap();
    assert_eq!(tags.len(), 1);
    assert_eq!(tags[0].name, "production");
    assert_eq!(
        storage
            .get_connection(connection)
            .await
            .unwrap()
            .unwrap()
            .tags,
        ["production"]
    );
    assert_eq!(
        storage.list_connections().await.unwrap()[0].tags,
        ["production"]
    );

    assert!(
        storage
            .remove_tag_from_connection(connection, tag)
            .await
            .unwrap()
    );
    assert!(
        storage
            .tags_for_connection(connection)
            .await
            .unwrap()
            .is_empty()
    );
    assert!(storage.delete_tag(tag).await.unwrap());
    assert!(!storage.delete_tag(tag).await.unwrap());
}

#[tokio::test]
async fn get_or_create_tag_is_idempotent() {
    let (_dir, storage) = storage().await;
    let first = storage.get_or_create_tag("linux", "#a6e3a1").await.unwrap();
    let second = storage.get_or_create_tag("linux", "#ff0000").await.unwrap();
    assert_eq!(first, second);
    assert_eq!(storage.list_tags().await.unwrap().len(), 1);
}

#[tokio::test]
async fn export_is_empty_for_new_database() {
    let (_dir, storage) = storage().await;
    let exported = storage.export_all().await.unwrap();
    assert!(exported.connections.is_empty());
    assert!(exported.groups.is_empty());
    assert!(exported.tags.is_empty());
}

#[tokio::test]
async fn export_import_roundtrip() {
    let (_dir, storage) = storage().await;
    let group = storage
        .create_group_with_color("Prod", "#ff0000")
        .await
        .unwrap();
    let mut connection = input("Alpha");
    connection.group = Some(group);
    storage.create_connection(connection).await.unwrap();
    storage.create_tag("web", "#a6e3a1").await.unwrap();

    let exported = storage.export_all().await.unwrap();
    storage.import_all(exported).await.unwrap();
    let re_exported = storage.export_all().await.unwrap();

    assert_eq!(re_exported.connections.len(), 1);
    assert_eq!(re_exported.connections[0].name, "Alpha");
    assert_eq!(re_exported.groups.len(), 1);
    assert_eq!(re_exported.groups[0].name, "Prod");
    assert_eq!(re_exported.tags.len(), 1);
    assert_eq!(re_exported.tags[0].name, "web");
}

#[tokio::test]
async fn import_all_overwrites_existing_data() {
    let (_dir, storage) = storage().await;
    storage.create_connection(input("Old")).await.unwrap();
    let mut exported = storage.export_all().await.unwrap();
    exported.connections.clear();
    exported.groups.clear();
    exported.tags.clear();
    storage.import_all(exported).await.unwrap();
    assert_eq!(storage.count_connections().await.unwrap(), 0);
}

#[tokio::test]
async fn last_error_is_normalized_truncated_and_cleared() {
    let (_dir, storage) = storage().await;
    let connection = storage.create_connection(input("T")).await.unwrap();
    assert!(
        storage
            .set_last_error(
                connection,
                Some("  Autenticazione fallita:\n  password errata  ".to_owned())
            )
            .await
            .unwrap()
    );
    let loaded = storage.get_connection(connection).await.unwrap().unwrap();
    assert_eq!(
        loaded.last_error.as_deref(),
        Some("Autenticazione fallita: password errata")
    );
    assert!(loaded.last_error_at.is_some());

    storage
        .set_last_error(connection, Some("x".repeat(500)))
        .await
        .unwrap();
    assert_eq!(
        storage
            .get_connection(connection)
            .await
            .unwrap()
            .unwrap()
            .last_error
            .unwrap()
            .len(),
        160
    );
    storage.set_last_error(connection, None).await.unwrap();
    let loaded = storage.get_connection(connection).await.unwrap().unwrap();
    assert!(loaded.last_error.is_none());
    assert!(loaded.last_error_at.is_none());
}

#[tokio::test]
async fn set_last_error_unknown_id_is_noop() {
    let (_dir, storage) = storage().await;
    assert!(
        !storage
            .set_last_error(9999, Some("boom".to_owned()))
            .await
            .unwrap()
    );
}

#[tokio::test]
async fn pinned_create_update_and_clear() {
    let (_dir, storage) = storage().await;
    let mut pinned = input("Pinned");
    pinned.pinned = true;
    let id = storage.create_connection(pinned).await.unwrap();
    assert!(storage.get_connection(id).await.unwrap().unwrap().pinned);
    assert!(storage.set_pinned(id, false).await.unwrap());
    assert!(!storage.get_connection(id).await.unwrap().unwrap().pinned);
}

#[tokio::test]
async fn duplicate_name_and_fields_are_copied() {
    let (_dir, storage) = storage().await;
    let mut original = input("Original");
    original.port = 2222;
    let id = storage.create_connection(original).await.unwrap();
    let copy = storage.duplicate_connection(id).await.unwrap().unwrap();
    let copied = storage.get_connection(copy).await.unwrap().unwrap();
    assert_ne!(copy, id);
    assert_eq!(copied.name, "Original (Copy)");
    assert_eq!(copied.port, 2222);
}

#[tokio::test]
async fn connection_serialization_matches_python_fields() {
    let (_dir, storage) = storage().await;
    let mut connection = input("Test");
    connection.port = 2222;
    connection.description = Some("A test server".to_owned());
    let id = storage.create_connection(connection).await.unwrap();
    let tag = storage.create_tag("production", "#a6e3a1").await.unwrap();
    storage.add_tag_to_connection(id, tag).await.unwrap();

    let value = serde_json::to_value(storage.get_connection(id).await.unwrap().unwrap()).unwrap();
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

#[tokio::test]
async fn group_and_tag_serialization_match_python_fields() {
    let (_dir, storage) = storage().await;
    let group_id = storage
        .create_group_with_color("Staging", "#00ff00")
        .await
        .unwrap();
    let tag_id = storage.create_tag("docker", "#0000ff").await.unwrap();
    let group = storage
        .list_groups()
        .await
        .unwrap()
        .into_iter()
        .find(|group| group.id == group_id)
        .unwrap();
    let tag = storage
        .list_tags()
        .await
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
