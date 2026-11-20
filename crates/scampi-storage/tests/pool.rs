use scampi_storage::{ConnectionInput, Storage};

fn input(name: &str) -> ConnectionInput {
    ConnectionInput {
        name: name.to_owned(),
        host: "10.0.0.1".to_owned(),
        username: "admin".to_owned(),
        ..ConnectionInput::default()
    }
}

#[test]
fn storage_can_be_dropped_outside_the_runtime() {
    let dir = tempfile::tempdir().unwrap();
    let runtime = tokio::runtime::Builder::new_multi_thread()
        .enable_all()
        .build()
        .unwrap();
    let storage = runtime
        .block_on(Storage::open(&dir.path().join("scampi.db")))
        .unwrap();
    runtime.block_on(storage.list_connections()).unwrap();
    // Idle pooled connections close through the runtime, not this thread.
    drop(storage);
}

#[tokio::test]
async fn wal_and_connection_pragmas_are_active_after_open() {
    let dir = tempfile::tempdir().unwrap();
    let storage = Storage::open(&dir.path().join("scampi.db")).await.unwrap();
    let (journal, synchronous, busy) = storage
        .interact(|conn| {
            let journal: String = conn.query_row("PRAGMA journal_mode", [], |row| row.get(0))?;
            let synchronous: i64 = conn.query_row("PRAGMA synchronous", [], |row| row.get(0))?;
            let busy: i64 = conn.query_row("PRAGMA busy_timeout", [], |row| row.get(0))?;
            Ok::<_, rusqlite::Error>((journal, synchronous, busy))
        })
        .await
        .unwrap()
        .unwrap();
    assert_eq!(journal, "wal");
    assert_eq!(synchronous, 1, "synchronous=NORMAL");
    assert_eq!(busy, 5000);
}

#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn concurrent_writers_and_readers_on_one_file_do_not_fail_busy() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("scampi.db");
    // Two pools on the same file, like the desktop app and `scampi-cli`.
    let first = Storage::open(&path).await.unwrap();
    let second = Storage::open(&path).await.unwrap();

    let mut tasks = Vec::new();
    for (index, storage) in [first.clone(), second.clone()].into_iter().enumerate() {
        tasks.push(tokio::spawn(async move {
            for round in 0..50 {
                let id = storage
                    .create_connection(input(&format!("w{index}-{round}")))
                    .await?;
                storage.set_pinned(id, round % 2 == 0).await?;
                let group = storage.create_group(format!("g{index}-{round}")).await?;
                storage.delete_group(group).await?;
            }
            Ok::<_, scampi_storage::StorageError>(())
        }));
    }
    for storage in [first.clone(), second.clone(), first.clone(), second.clone()] {
        tasks.push(tokio::spawn(async move {
            for _ in 0..50 {
                storage.export_all().await?;
            }
            Ok(())
        }));
    }
    for task in tasks {
        task.await.unwrap().unwrap();
    }
    assert_eq!(first.count_connections().await.unwrap(), 100);
}

#[tokio::test]
async fn snapshot_tags_match_per_connection_tag_query() {
    let dir = tempfile::tempdir().unwrap();
    let storage = Storage::open(&dir.path().join("scampi.db")).await.unwrap();
    let alpha = storage.create_connection(input("Alpha")).await.unwrap();
    let beta = storage.create_connection(input("Beta")).await.unwrap();
    storage.create_connection(input("Gamma")).await.unwrap();
    let zulu = storage.create_tag("zulu", "#000000").await.unwrap();
    let alpha_tag = storage.create_tag("alpha", "#000000").await.unwrap();
    let mid = storage.create_tag("mid", "#000000").await.unwrap();
    for (connection, tag) in [(alpha, zulu), (alpha, alpha_tag), (alpha, mid), (beta, mid)] {
        storage
            .add_tag_to_connection(connection, tag)
            .await
            .unwrap();
    }

    let connections = storage.list_connections().await.unwrap();
    assert_eq!(connections.len(), 3);
    for connection in &connections {
        let per_row: Vec<String> = storage
            .tags_for_connection(connection.id)
            .await
            .unwrap()
            .into_iter()
            .map(|tag| tag.name)
            .collect();
        assert_eq!(connection.tags, per_row, "{}", connection.name);
    }
    assert_eq!(connections[0].tags, ["alpha", "mid", "zulu"]);
    assert_eq!(connections[1].tags, ["mid"]);
    assert!(connections[2].tags.is_empty());
}
