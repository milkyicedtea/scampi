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

#[test]
fn create_read_update_pin_group_duplicate_delete() {
    let dir = tempfile::tempdir().unwrap();
    let storage = Storage::open(&dir.path().join("scampi.db")).unwrap();

    let id = storage.create_connection(&input("Alpha")).unwrap();
    let loaded = storage.get_connection(id).unwrap().unwrap();
    assert_eq!(loaded.name, "Alpha");
    assert_eq!(loaded.port, 22);

    let mut update = input("Beta");
    update.port = 2222;
    update.auth_type = "key".to_owned();
    update.key_path = Some("/tmp/key".to_owned());
    assert!(storage.update_connection(id, &update).unwrap());
    assert_eq!(storage.get_connection(id).unwrap().unwrap().port, 2222);

    assert!(storage.set_pinned(id, true).unwrap());
    let group = storage.create_group("Prod").unwrap();
    assert!(storage.set_group(id, Some(group)).unwrap());
    let loaded = storage.get_connection(id).unwrap().unwrap();
    assert!(loaded.pinned);
    assert_eq!(loaded.group, Some(group));

    let copy = storage.duplicate_connection(id).unwrap().unwrap();
    let copied = storage.get_connection(copy).unwrap().unwrap();
    assert_eq!(copied.name, "Beta (Copy)");
    assert_eq!(copied.port, 2222);

    assert!(storage.delete_group(group).unwrap());
    assert_eq!(storage.get_connection(id).unwrap().unwrap().group, None);

    assert!(storage.delete_connection(copy).unwrap());
    assert!(storage.delete_connection(id).unwrap());
    assert!(storage.get_connection(id).unwrap().is_none());
}

#[test]
fn review_marks_round_trip_through_duplicate_export_and_clear() {
    let dir = tempfile::tempdir().unwrap();
    let mut storage = Storage::open(&dir.path().join("scampi.db")).unwrap();
    let id = storage.create_connection(&input("Imported")).unwrap();
    assert!(
        storage
            .get_connection(id)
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
    assert!(storage.set_review_marks(id, &marks).unwrap());
    assert_eq!(
        storage.get_connection(id).unwrap().unwrap().review_marks,
        marks
    );

    let copy = storage.duplicate_connection(id).unwrap().unwrap();
    assert_eq!(
        storage.get_connection(copy).unwrap().unwrap().review_marks,
        marks
    );

    let exported = storage.export_all().unwrap();
    storage.import_all(&exported).unwrap();
    assert_eq!(
        storage.get_connection(id).unwrap().unwrap().review_marks,
        marks
    );

    assert!(storage.set_review_marks(id, &[]).unwrap());
    assert!(
        storage
            .get_connection(id)
            .unwrap()
            .unwrap()
            .review_marks
            .is_empty()
    );
    assert_eq!(
        storage.get_connection(copy).unwrap().unwrap().review_marks,
        marks
    );
}
