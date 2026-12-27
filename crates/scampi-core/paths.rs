//! Cross-platform application paths.
//!
//! New Scampi data uses XDG/`APPDATA` under `scampi` on Unix and `Scampi` on
//! Windows. Legacy Python paths use `Remmona` and are resolved separately so
//! migration never assumes the two trees are the same. Existing Unix `Scampi`
//! directories are renamed to `scampi` on first resolution.

use std::ffi::OsString;
use std::fs;
use std::path::{Path, PathBuf};

use chrono::Local;
use serde::{Deserialize, Serialize};

use crate::error::{CoreError, Result};

#[cfg(windows)]
pub const APP_DIR: &str = "Scampi";
#[cfg(not(windows))]
pub const APP_DIR: &str = "scampi";
pub const LEGACY_APP_DIR: &str = "Remmona";
pub const LEGACY_DB_FILE: &str = "remmona.db";
pub const LEGACY_SETTINGS_FILE: &str = "Remmona.conf";

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct AppPaths {
    pub data_dir: PathBuf,
    pub config_dir: PathBuf,
    pub log_dir: PathBuf,
    pub legacy_data_dir: PathBuf,
    pub legacy_config_dir: PathBuf,
}

impl AppPaths {
    /// Resolve paths from the current process environment.
    pub fn discover() -> Result<Self> {
        Self::from_env(|key| std::env::var_os(key))
    }

    /// Resolve paths from an injectable environment lookup (useful in tests).
    pub fn from_env<F>(mut var: F) -> Result<Self>
    where
        F: FnMut(&str) -> Option<OsString>,
    {
        if cfg!(windows) {
            let base = var("APPDATA")
                .map(PathBuf::from)
                .or_else(|| {
                    let profile = var("USERPROFILE")?;
                    Some(PathBuf::from(profile).join("AppData").join("Roaming"))
                })
                .ok_or(CoreError::MissingBaseDir("APPDATA"))?;
            // Remmona used platformdirs with roaming=False: %LOCALAPPDATA%\Remmona
            // for both data and config (and QSettings in the registry).
            let legacy_base = var("LOCALAPPDATA")
                .map(PathBuf::from)
                .or_else(|| {
                    let profile = var("USERPROFILE")?;
                    Some(PathBuf::from(profile).join("AppData").join("Local"))
                })
                .ok_or(CoreError::MissingBaseDir("LOCALAPPDATA"))?;
            return Ok(Self::with_legacy(
                base.join(APP_DIR),
                base.join(APP_DIR),
                legacy_base.join(LEGACY_APP_DIR),
                legacy_base.join(LEGACY_APP_DIR),
            ));
        }

        let home = var("HOME")
            .map(PathBuf::from)
            .ok_or(CoreError::MissingHome)?;
        let data_base = absolute_var(&mut var, "XDG_DATA_HOME")
            .unwrap_or_else(|| home.join(".local").join("share"));
        let config_base =
            absolute_var(&mut var, "XDG_CONFIG_HOME").unwrap_or_else(|| home.join(".config"));
        Ok(Self::with_legacy(
            migrate_app_dir(&data_base)?,
            migrate_app_dir(&config_base)?,
            legacy_dir(&data_base),
            legacy_dir(&config_base),
        ))
    }

    /// Build target paths. Legacy lookup defaults to the same roots.
    pub fn new(data_dir: PathBuf, config_dir: PathBuf) -> Self {
        Self::with_legacy(data_dir.clone(), config_dir.clone(), data_dir, config_dir)
    }

    pub fn with_legacy(
        data_dir: PathBuf,
        config_dir: PathBuf,
        legacy_data_dir: PathBuf,
        legacy_config_dir: PathBuf,
    ) -> Self {
        Self {
            log_dir: data_dir.join("logs"),
            data_dir,
            config_dir,
            legacy_data_dir,
            legacy_config_dir,
        }
    }

    /// Create the Scampi data/config/log directories and tighten permissions.
    pub fn ensure(&self) -> Result<()> {
        for dir in [&self.data_dir, &self.config_dir, &self.log_dir] {
            fs::create_dir_all(dir)?;
            set_dir_permissions(dir)?;
        }
        Ok(())
    }

    /// New Scampi database. The Python DB is never overwritten in place.
    pub fn database(&self) -> PathBuf {
        self.data_dir.join("scampi.db")
    }

    /// Database written by the Python application.
    pub fn legacy_database(&self) -> PathBuf {
        self.legacy_data_dir.join(LEGACY_DB_FILE)
    }

    pub fn settings(&self) -> PathBuf {
        self.config_dir.join("config.toml")
    }

    /// QSettings INI written by the Python application on Linux.
    pub fn legacy_settings(&self) -> PathBuf {
        self.legacy_config_dir.join(LEGACY_SETTINGS_FILE)
    }

    pub fn last_session(&self) -> PathBuf {
        self.config_dir.join("last_session.json")
    }

    pub fn legacy_last_session(&self) -> PathBuf {
        self.legacy_config_dir.join("last_session.json")
    }

    pub fn log_file(&self) -> PathBuf {
        self.log_dir.join("scampi.log")
    }
}

fn absolute_var<F>(var: &mut F, key: &str) -> Option<PathBuf>
where
    F: FnMut(&str) -> Option<OsString>,
{
    let value = var(key)?;
    if value.is_empty() {
        return None;
    }
    let path = PathBuf::from(value);
    path.is_absolute().then_some(path)
}

/// Current Unix app directory, renaming a pre-lowercase `Scampi` directory once.
///
/// Two processes may resolve paths at the same time; if the destination
/// appeared first, the rename error is treated as success.
#[cfg(not(windows))]
fn migrate_app_dir(base: &Path) -> Result<PathBuf> {
    let current = base.join(APP_DIR);
    let old = base.join("Scampi");
    if !current.exists() && old.is_dir() {
        match fs::rename(&old, &current) {
            Ok(()) => {}
            Err(_) if current.exists() => {}
            Err(error) => return Err(error.into()),
        }
    }
    Ok(current)
}

/// On Windows the app directory has always been `Scampi`; no rename is needed.
#[cfg(windows)]
fn migrate_app_dir(base: &Path) -> Result<PathBuf> {
    Ok(base.join(APP_DIR))
}

/// `Remmona`, or the lowercase `remmona` used before April 2026 when only that
/// one exists (newer Remmona copies it forward on start, Scampi may run first).
fn legacy_dir(base: &Path) -> PathBuf {
    let current = base.join(LEGACY_APP_DIR);
    let old = base.join(LEGACY_APP_DIR.to_ascii_lowercase());
    if !current.exists() && old.is_dir() {
        old
    } else {
        current
    }
}

/// Copy `path` into `dir` as a timestamped `<name>.bak-<stamp>` and return it.
///
/// Legacy files are only read: the copy goes to a Scampi directory, so a
/// read-only Remmona tree still migrates.
pub fn backup_file(path: &Path, dir: &Path) -> Result<PathBuf> {
    if !path.is_file() {
        return Err(CoreError::MissingFile(path.to_path_buf()));
    }
    let name = path
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_else(|| "backup".to_owned());
    let backup = unique_backup_path(dir, &name);
    fs::copy(path, &backup).map_err(|source| CoreError::Backup {
        from: path.to_path_buf(),
        to: backup.clone(),
        source,
    })?;
    Ok(backup)
}

/// First free `<dir>/<name>.bak-<stamp>[-N]`.
pub fn unique_backup_path(dir: &Path, name: &str) -> PathBuf {
    let stamp = Local::now().format("%Y%m%d-%H%M%S");
    let base = format!("{name}.bak-{stamp}");
    let mut candidate = dir.join(&base);
    let mut counter = 1u32;
    while candidate.exists() {
        candidate = dir.join(format!("{base}-{counter}"));
        counter += 1;
    }
    candidate
}

#[cfg(unix)]
fn set_dir_permissions(path: &Path) -> Result<()> {
    use std::os::unix::fs::PermissionsExt;
    let mut perms = fs::metadata(path)?.permissions();
    perms.set_mode(0o700);
    fs::set_permissions(path, perms)?;
    Ok(())
}

#[cfg(not(unix))]
fn set_dir_permissions(_path: &Path) -> Result<()> {
    Ok(())
}
