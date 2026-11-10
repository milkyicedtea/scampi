//! SQLite persistence for Scampi.

pub mod db;
pub mod model;

pub use db::{ExportData, ImportReport, Storage, StorageError};
pub use model::{Connection, ConnectionInput, Group, ReviewMark, Tag};
