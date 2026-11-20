use std::mem::ManuallyDrop;
use std::ops::Deref;
use std::path::{Path, PathBuf};

use deadpool_sqlite::{Config, Hook, HookError, InteractError, Pool, PoolError, Runtime};
use rusqlite::Connection as SqliteConnection;
use serde::{Deserialize, Serialize};
use tokio::runtime::Handle;

use crate::model::{Connection, ConnectionInput, Group, ReviewMark, Tag};
use crate::ops;

/// Pooled connections: one writer at a time is enough for a desktop DB, the
/// rest serve concurrent snapshot reads (WAL).
const POOL_MAX_SIZE: usize = 4;

#[derive(Debug, thiserror::Error)]
pub enum StorageError {
    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),

    #[error("SQLite error: {0}")]
    Sqlite(#[from] rusqlite::Error),

    #[error("core error: {0}")]
    Core(#[from] scampi_core::CoreError),

    #[error("database pool error: {0}")]
    Pool(#[from] PoolError),

    #[error("could not create the database pool: {0}")]
    Build(#[from] deadpool_sqlite::BuildError),

    /// The blocking database task panicked or was aborted.
    #[error("database task failed: {0}")]
    Interact(String),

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

impl From<InteractError> for StorageError {
    fn from(error: InteractError) -> Self {
        match error {
            InteractError::Panic(_) => Self::Interact("panicked".to_owned()),
            InteractError::Cancelled => Self::Interact("aborted".to_owned()),
        }
    }
}

impl From<tokio::task::JoinError> for StorageError {
    fn from(error: tokio::task::JoinError) -> Self {
        if error.is_panic() {
            Self::Interact("panicked".to_owned())
        } else {
            Self::Interact("aborted".to_owned())
        }
    }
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

/// Async handle to one Scampi database: a small `deadpool-sqlite` pool.
///
/// Cloning is cheap and shares the pool. Every method borrows a pooled
/// connection and runs the matching [`crate::ops`] function on a blocking
/// thread of the current tokio runtime.
///
/// The handle may be dropped on any thread: the pool is released inside the
/// runtime it was opened on (pooled connections close on its blocking pool).
#[derive(Debug, Clone)]
pub struct Storage {
    pool: RuntimePool,
    path: PathBuf,
}

/// A pool that enters its runtime while dropping: `deadpool-sync` closes
/// idle connections with `spawn_blocking`, which panics outside a runtime.
#[derive(Debug, Clone)]
struct RuntimePool {
    pool: ManuallyDrop<Pool>,
    runtime: Handle,
}

impl Deref for RuntimePool {
    type Target = Pool;

    fn deref(&self) -> &Pool {
        &self.pool
    }
}

impl Drop for RuntimePool {
    fn drop(&mut self) {
        let _context = self.runtime.enter();
        // SAFETY: `pool` is dropped exactly once, here, and never used after.
        unsafe { ManuallyDrop::drop(&mut self.pool) };
    }
}

impl Storage {
    /// Open (creating if needed) the database at `path`: create the pool,
    /// then run the schema/column migrations and restrict the file to the
    /// owner once. Every pooled connection uses WAL, `synchronous=NORMAL`
    /// and a 5 s busy timeout.
    pub async fn open(path: &Path) -> Result<Self> {
        let path = path.to_path_buf();
        if let Some(parent) = path.parent()
            && !parent.as_os_str().is_empty()
        {
            let parent = parent.to_path_buf();
            tokio::task::spawn_blocking(move || std::fs::create_dir_all(parent)).await??;
        }
        let Ok(builder) = Config::new(&path).builder(Runtime::Tokio1);
        let pool = builder
            .max_size(POOL_MAX_SIZE)
            .post_create(Hook::async_fn(|conn, _| {
                Box::pin(async move {
                    conn.interact(|conn| ops::configure_connection(conn))
                        .await
                        .map_err(|error| HookError::message(error.to_string()))?
                        .map_err(HookError::Backend)
                })
            }))
            .build()?;
        let storage = Self {
            pool: RuntimePool {
                pool: ManuallyDrop::new(pool),
                runtime: Handle::current(),
            },
            path,
        };
        let file = storage.path.clone();
        storage
            .interact(move |conn| {
                ops::migrate(conn)?;
                ops::set_file_permissions(&file)
            })
            .await??;
        Ok(storage)
    }

    /// Path of the database file this pool is open on.
    pub fn path(&self) -> &Path {
        &self.path
    }

    /// Close the pool and wait until its idle connections are closed.
    ///
    /// Closing the last connection to the file checkpoints the WAL and
    /// removes the `-wal`/`-shm` files. Later calls on this pool (and every
    /// clone of it) fail with [`StorageError::Pool`] (`Closed`); nothing is
    /// reopened.
    ///
    /// Connections checked out at close time (an in-flight request) finish
    /// their work and are then dropped by the pool in the background
    /// instead of being returned; the WAL goes away when the last of them
    /// closes. Idle connections are taken out of the pool first so their
    /// close is awaited here: the pool's own drop closes them in
    /// fire-and-forget blocking tasks, which may not run before process
    /// exit.
    pub async fn close(&self) -> Result<()> {
        let idle = self.pool.retain(|_, _| false).removed;
        self.pool.close();
        tokio::task::spawn_blocking(move || {
            let mut outcome = Ok(());
            for wrapper in idle {
                let file = match wrapper.lock() {
                    // The wrapper still drops its content in the background:
                    // hand it an in-memory connection instead of the file.
                    Ok(mut guard) => {
                        std::mem::replace(&mut *guard, SqliteConnection::open_in_memory()?)
                    }
                    Err(poisoned) => match poisoned.into_inner().take() {
                        Some(file) => file,
                        None => continue,
                    },
                };
                if let Err((_, error)) = file.close() {
                    outcome = Err(error.into());
                }
            }
            outcome
        })
        .await?
    }

    /// Run `work` with a pooled connection on a blocking thread.
    ///
    /// For flows that need several [`crate::ops`] calls on one connection
    /// (e.g. inside one transaction). A panic in `work` comes back as
    /// [`StorageError::Interact`]; the connection is then discarded.
    pub async fn interact<F, R>(&self, work: F) -> Result<R>
    where
        F: FnOnce(&mut SqliteConnection) -> R + Send + 'static,
        R: Send + 'static,
    {
        let conn = self.pool.get().await?;
        Ok(conn.interact(work).await?)
    }

    async fn run<F, R>(&self, work: F) -> Result<R>
    where
        F: FnOnce(&mut SqliteConnection) -> Result<R> + Send + 'static,
        R: Send + 'static,
    {
        self.interact(work).await?
    }

    /// List connections of any Scampi or Remmona database without opening it
    /// for writing (no schema upgrade, file left byte-identical).
    pub async fn peek_connections(path: &Path) -> Result<Vec<Connection>> {
        let path = path.to_path_buf();
        tokio::task::spawn_blocking(move || ops::peek_connections(&path)).await?
    }

    pub async fn list_connections(&self) -> Result<Vec<Connection>> {
        self.run(|conn| ops::list_connections(conn)).await
    }

    pub async fn count_connections(&self) -> Result<usize> {
        self.run(|conn| ops::count_connections(conn)).await
    }

    pub async fn get_connections_by_group(&self, group: Option<i64>) -> Result<Vec<Connection>> {
        self.run(move |conn| ops::get_connections_by_group(conn, group))
            .await
    }

    pub async fn search_connections(&self, query: impl Into<String>) -> Result<Vec<Connection>> {
        let query = query.into();
        self.run(move |conn| ops::search_connections(conn, &query))
            .await
    }

    pub async fn get_connection(&self, id: i64) -> Result<Option<Connection>> {
        self.run(move |conn| ops::get_connection(conn, id)).await
    }

    pub async fn create_connection(&self, input: ConnectionInput) -> Result<i64> {
        self.run(move |conn| ops::create_connection(conn, &input))
            .await
    }

    pub async fn update_connection(&self, id: i64, input: ConnectionInput) -> Result<bool> {
        self.run(move |conn| ops::update_connection(conn, id, &input))
            .await
    }

    pub async fn delete_connection(&self, id: i64) -> Result<bool> {
        self.run(move |conn| ops::delete_connection(conn, id)).await
    }

    pub async fn duplicate_connection(&self, id: i64) -> Result<Option<i64>> {
        self.run(move |conn| ops::duplicate_connection(conn, id))
            .await
    }

    pub async fn set_pinned(&self, id: i64, pinned: bool) -> Result<bool> {
        self.run(move |conn| ops::set_pinned(conn, id, pinned))
            .await
    }

    pub async fn set_last_error(&self, id: i64, message: Option<String>) -> Result<bool> {
        self.run(move |conn| ops::set_last_error(conn, id, message.as_deref()))
            .await
    }

    /// Replace the review marks; an empty list clears them.
    pub async fn set_review_marks(&self, id: i64, marks: Vec<ReviewMark>) -> Result<bool> {
        self.run(move |conn| ops::set_review_marks(conn, id, &marks))
            .await
    }

    /// Store the SSH host-key fingerprint learned from a verified session.
    pub async fn set_host_fingerprint(
        &self,
        id: i64,
        fingerprint: impl Into<String>,
    ) -> Result<bool> {
        let fingerprint = fingerprint.into();
        self.run(move |conn| ops::set_host_fingerprint(conn, id, &fingerprint))
            .await
    }

    pub async fn set_group(&self, id: i64, group: Option<i64>) -> Result<bool> {
        self.run(move |conn| ops::set_group(conn, id, group)).await
    }

    pub async fn set_bitwarden_id(&self, id: i64, bitwarden_id: Option<String>) -> Result<bool> {
        self.run(move |conn| ops::set_bitwarden_id(conn, id, bitwarden_id.as_deref()))
            .await
    }

    pub async fn create_group(&self, name: impl Into<String>) -> Result<i64> {
        let name = name.into();
        self.run(move |conn| ops::create_group(conn, &name)).await
    }

    pub async fn create_group_with_color(
        &self,
        name: impl Into<String>,
        color: impl Into<String>,
    ) -> Result<i64> {
        let (name, color) = (name.into(), color.into());
        self.run(move |conn| ops::create_group_with_color(conn, &name, &color))
            .await
    }

    pub async fn rename_group(&self, id: i64, name: impl Into<String>) -> Result<bool> {
        let name = name.into();
        self.run(move |conn| ops::rename_group(conn, id, &name))
            .await
    }

    pub async fn delete_group(&self, id: i64) -> Result<bool> {
        self.run(move |conn| ops::delete_group(conn, id)).await
    }

    pub async fn list_groups(&self) -> Result<Vec<Group>> {
        self.run(|conn| ops::list_groups(conn)).await
    }

    pub async fn list_tags(&self) -> Result<Vec<Tag>> {
        self.run(|conn| ops::list_tags(conn)).await
    }

    pub async fn create_tag(
        &self,
        name: impl Into<String>,
        color: impl Into<String>,
    ) -> Result<i64> {
        let (name, color) = (name.into(), color.into());
        self.run(move |conn| ops::create_tag(conn, &name, &color))
            .await
    }

    pub async fn get_or_create_tag(
        &self,
        name: impl Into<String>,
        color: impl Into<String>,
    ) -> Result<i64> {
        let (name, color) = (name.into(), color.into());
        self.run(move |conn| ops::get_or_create_tag(conn, &name, &color))
            .await
    }

    pub async fn delete_tag(&self, tag_id: i64) -> Result<bool> {
        self.run(move |conn| ops::delete_tag(conn, tag_id)).await
    }

    pub async fn add_tag_to_connection(&self, connection_id: i64, tag_id: i64) -> Result<bool> {
        self.run(move |conn| ops::add_tag_to_connection(conn, connection_id, tag_id))
            .await
    }

    pub async fn remove_tag_from_connection(
        &self,
        connection_id: i64,
        tag_id: i64,
    ) -> Result<bool> {
        self.run(move |conn| ops::remove_tag_from_connection(conn, connection_id, tag_id))
            .await
    }

    pub async fn tags_for_connection(&self, connection_id: i64) -> Result<Vec<Tag>> {
        self.run(move |conn| ops::tags_for_connection(conn, connection_id))
            .await
    }

    pub async fn export_all(&self) -> Result<ExportData> {
        self.run(ops::export_all).await
    }

    /// Replace all groups, tags, and connections, preserving their ids.
    pub async fn import_all(&self, data: ExportData) -> Result<()> {
        self.run(move |conn| ops::import_all(conn, &data)).await
    }

    /// Replace the target tables with the contents of a legacy Python DB.
    ///
    /// The legacy DB is only opened read-only and never written next to: a
    /// consistent snapshot of it goes beside `scampi.db`. When `scampi.db`
    /// already holds data it is backed up first, so re-running a migration
    /// never silently loses Scampi-side edits.
    pub async fn import_legacy(&self, legacy_path: &Path) -> Result<ImportReport> {
        let database = self.path.clone();
        let legacy_path = legacy_path.to_path_buf();
        self.run(move |conn| ops::import_legacy(conn, &database, &legacy_path))
            .await
    }
}
