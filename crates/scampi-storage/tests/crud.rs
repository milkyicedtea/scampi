use scampi_storage::{ConnectionInput, ReviewMark, Storage};

fn input(name: &str) -> ConnectionInput {
    ConnectionInput {
        name: name.to_owned(),
        host: "127.0.0.1".to_owned(),
        port: 22,
        username: "tester".to_owned(),
        ..ConnectionInput::default()
    }
}

#[tokio::test]
async fn create_read_update_pin_group_duplicate_delete() {
    let dir = tempfile::tempdir().unwrap();
    let storage = Storage::open(&dir.path().join("scampi.db")).await.unwrap();

    let id = storage.create_connection(input("Alpha")).await.unwrap();
    let loaded = storage.get_connection(id).await.unwrap().unwrap();
    assert_eq!(loaded.name, "Alpha");
    assert_eq!(loaded.port, 22);

    let mut update = input("Beta");
    update.port = 2222;
    update.auth_type = "key".to_owned();
    update.key_path = Some("/tmp/key".to_owned());
    assert!(storage.update_connection(id, update).await.unwrap());
    assert_eq!(
        storage.get_connection(id).await.unwrap().unwrap().port,
        2222
    );

    assert!(storage.set_pinned(id, true).await.unwrap());
    let group = storage.create_group("Prod").await.unwrap();
    assert!(storage.set_group(id, Some(group)).await.unwrap());
    let loaded = storage.get_connection(id).await.unwrap().unwrap();
    assert!(loaded.pinned);
    assert_eq!(loaded.group, Some(group));

    let copy = storage.duplicate_connection(id).await.unwrap().unwrap();
    let copied = storage.get_connection(copy).await.unwrap().unwrap();
    assert_eq!(copied.name, "Beta (Copy)");
    assert_eq!(copied.port, 2222);

    assert!(storage.delete_group(group).await.unwrap());
    assert_eq!(
        storage.get_connection(id).await.unwrap().unwrap().group,
        None
    );

    assert!(storage.delete_connection(copy).await.unwrap());
    assert!(storage.delete_connection(id).await.unwrap());
    assert!(storage.get_connection(id).await.unwrap().is_none());
}

#[tokio::test]
async fn review_marks_round_trip_through_duplicate_export_and_clear() {
    let dir = tempfile::tempdir().unwrap();
    let storage = Storage::open(&dir.path().join("scampi.db")).await.unwrap();
    let id = storage.create_connection(input("Imported")).await.unwrap();
    assert!(
        storage
            .get_connection(id)
            .await
            .unwrap()
            .unwrap()
            .review_marks
            .is_empty()
    );

    let marks = vec![
        ReviewMark {
            field: "password".to_owned(),
            reason: "non importata".to_owned(),
        },
        ReviewMark {
            field: "rdp_security".to_owned(),
            reason: "da verificare".to_owned(),
        },
    ];
    assert!(storage.set_review_marks(id, marks.clone()).await.unwrap());
    assert_eq!(
        storage
            .get_connection(id)
            .await
            .unwrap()
            .unwrap()
            .review_marks,
        marks
    );

    let copy = storage.duplicate_connection(id).await.unwrap().unwrap();
    assert_eq!(
        storage
            .get_connection(copy)
            .await
            .unwrap()
            .unwrap()
            .review_marks,
        marks
    );

    let exported = storage.export_all().await.unwrap();
    storage.import_all(exported).await.unwrap();
    assert_eq!(
        storage
            .get_connection(id)
            .await
            .unwrap()
            .unwrap()
            .review_marks,
        marks
    );

    assert!(storage.set_review_marks(id, Vec::new()).await.unwrap());
    assert!(
        storage
            .get_connection(id)
            .await
            .unwrap()
            .unwrap()
            .review_marks
            .is_empty()
    );
    assert_eq!(
        storage
            .get_connection(copy)
            .await
            .unwrap()
            .unwrap()
            .review_marks,
        marks
    );
}
