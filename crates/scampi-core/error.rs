use std::path::PathBuf;

/// Errors that can occur while resolving paths or migrating settings.
#[derive(Debug, thiserror::Error)]
pub enum CoreError {
    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),

    #[error("could not serialize settings: {0}")]
    TomlSerialize(#[from] toml::ser::Error),

    #[error("could not parse settings: {0}")]
    TomlDeserialize(#[from] toml::de::Error),

    #[error("could not determine the user home directory (HOME/USERPROFILE is unset)")]
    MissingHome,

    #[error("no valid base directory for {0}")]
    MissingBaseDir(&'static str),

    #[error("file does not exist: {0}")]
    MissingFile(PathBuf),

    #[error("could not back up {from} to {to}: {source}")]
    Backup {
        from: PathBuf,
        to: PathBuf,
        source: std::io::Error,
    },

    #[error("invalid value for setting {key}: {value}")]
    InvalidSetting { key: String, value: String },
}

pub type Result<T, E = CoreError> = std::result::Result<T, E>;
