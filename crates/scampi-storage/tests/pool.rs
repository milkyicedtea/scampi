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

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn close_removes_wal_files_and_later_calls_fail_cleanly() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("scampi.db");
    let storage = Storage::open(&path).await.unwrap();
    // Several pooled connections, all idle again afterwards.
    let writes = (0..4).map(|index| {
        let storage = storage.clone();
        tokio::spawn(async move { storage.create_connection(input(&format!("c{index}"))).await })
    });
    for write in writes.collect::<Vec<_>>() {
        write.await.unwrap().unwrap();
    }
    let wal = dir.path().join("scampi.db-wal");
    let shm = dir.path().join("scampi.db-shm");
    assert!(wal.exists());

    // An in-flight request holding a connection across the close.
    let (started, running) = tokio::sync::oneshot::channel();
    let (release, gate) = std::sync::mpsc::channel::<()>();
    let in_flight = tokio::spawn({
        let storage = storage.clone();
        async move {
            storage
                .interact(move |conn| {
                    started.send(()).unwrap();
                    gate.recv().unwrap();
                    scampi_storage::ops::count_connections(conn)
                })
                .await
        }
    });
    running.await.unwrap();
    storage.close().await.unwrap();
    assert!(storage.list_connections().await.is_err());
    release.send(()).unwrap();
    assert_eq!(in_flight.await.unwrap().unwrap().unwrap(), 4);

    // The in-flight connection is closed by the pool in the background.
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
    while (wal.exists() || shm.exists()) && std::time::Instant::now() < deadline {
        tokio::time::sleep(std::time::Duration::from_millis(10)).await;
    }
    assert!(!wal.exists() && !shm.exists());
    assert!(storage.clone().count_connections().await.is_err());
    drop(storage);

    // Data survived; a fresh open works.
    let reopened = Storage::open(&path).await.unwrap();
    assert_eq!(reopened.count_connections().await.unwrap(), 4);
}

#[tokio::test]
async fn close_with_only_idle_connections_leaves_no_wal_immediately() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("scampi.db");
    let storage = Storage::open(&path).await.unwrap();
    storage.create_connection(input("one")).await.unwrap();
    storage.close().await.unwrap();
    assert!(!dir.path().join("scampi.db-wal").exists());
    assert!(!dir.path().join("scampi.db-shm").exists());
    assert!(storage.create_connection(input("two")).await.is_err());
}
