//! SQLite persistence for Scampi.

pub mod db;
pub mod model;
pub mod ops;

pub use db::{ExportData, ImportReport, Storage, StorageError};
pub use model::{Connection, ConnectionInput, Group, ReviewMark, Tag};
pub use rusqlite::Connection as SqliteConnection;
