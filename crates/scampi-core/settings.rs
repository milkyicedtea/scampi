//! Application settings and one-way migration from Python QSettings.

use std::fs;
use std::path::{Path, PathBuf};

use log::{debug, warn};
use serde::{Deserialize, Serialize};

use crate::error::Result;
use crate::paths::backup_file;

#[derive(Debug, Clone, Copy, Default, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Theme {
    #[default]
    Dark,
    Light,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq, Eq)]
pub struct SavedTunnel {
    pub target_name: String,
    pub local_port: u16,
    pub remote_host: String,
    pub remote_port: u16,
    pub description: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(default)]
pub struct Settings {
    pub theme: Theme,
    pub window_width: u32,
    pub window_height: u32,
    pub splitter_sizes: Vec<u32>,
    pub confirm_delete: bool,
    pub bitwarden_verify_ssl: bool,
    pub bitwarden_cloud: bool,
    pub bitwarden_url: String,
    pub bitwarden_email: String,
    pub ssh_keepalive_seconds: u32,
    pub ssh_legacy_algorithms: bool,
    pub ssh_legacy_tmux: bool,
    pub sidebar_collapsed_groups: Vec<i64>,
    pub managed_keys: Vec<String>,
    pub saved_tunnels: Vec<SavedTunnel>,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            theme: Theme::Dark,
            window_width: 1200,
            window_height: 800,
            splitter_sizes: vec![280, 920],
            confirm_delete: true,
            bitwarden_verify_ssl: true,
            bitwarden_cloud: false,
            bitwarden_url: String::new(),
            bitwarden_email: String::new(),
            ssh_keepalive_seconds: 30,
            ssh_legacy_algorithms: false,
            ssh_legacy_tmux: false,
            sidebar_collapsed_groups: Vec::new(),
            managed_keys: Vec::new(),
            saved_tunnels: Vec::new(),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub enum SettingsMigration {
    Loaded,
    Created,
    Migrated { backup: PathBuf },
}

/// Load TOML settings, or migrate the Python QSettings file on first run.
pub fn load_or_migrate(
    settings_path: &Path,
    legacy_path: &Path,
) -> Result<(Settings, SettingsMigration)> {
    if settings_path.is_file() {
        return Ok((load(settings_path)?, SettingsMigration::Loaded));
    }
    if legacy_path.is_file() {
        let (settings, backup) = migrate_legacy(settings_path, legacy_path)?;
        return Ok((settings, SettingsMigration::Migrated { backup }));
    }
    let settings = Settings::default();
    save(settings_path, &settings)?;
    Ok((settings, SettingsMigration::Created))
}

pub fn load(path: &Path) -> Result<Settings> {
    let text = fs::read_to_string(path)?;
    Ok(toml::from_str(&text)?)
}

pub fn save(path: &Path, settings: &Settings) -> Result<()> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)?;
        }
    }
    let text = toml::to_string_pretty(settings)?;
    fs::write(path, text)?;
    set_file_permissions(path)?;
    Ok(())
}

/// Parse QSettings INI, back up the original, then write TOML.
pub fn migrate_legacy(settings_path: &Path, legacy_path: &Path) -> Result<(Settings, PathBuf)> {
    let text = fs::read_to_string(legacy_path)?;
    let settings = parse_legacy_ini(&text);
    let backup = backup_file(legacy_path)?;
    save(settings_path, &settings)?;
    Ok((settings, backup))
}

/// Tolerant parser for the `[General]` section of a QSettings INI file.
///
/// Unknown keys are ignored. `sync_token` is intentionally not migrated: it is
/// a secret and belongs in the OS keyring, not in a TOML file.
pub fn parse_legacy_ini(text: &str) -> Settings {
    let mut settings = Settings::default();
    let mut section = String::new();

    for raw_line in text.trim_start_matches('\u{feff}').lines() {
        let line = raw_line.trim();
        if line.is_empty() || line.starts_with(';') || line.starts_with('#') {
            continue;
        }
        if line.starts_with('[') && line.ends_with(']') {
            section = line[1..line.len() - 1].trim().to_owned();
            continue;
        }
        if !section.is_empty() && section != "General" {
            continue;
        }
        let Some((raw_key, raw_value)) = line.split_once('=') else {
            continue;
        };
        let key = raw_key.trim();
        let value = unquote(raw_value.trim());

        match key {
            "theme" => {
                settings.theme = if value.eq_ignore_ascii_case("light") {
                    Theme::Light
                } else {
                    Theme::Dark
                };
            }
            "window_width" => set_u32(&mut settings.window_width, key, value),
            "window_height" => set_u32(&mut settings.window_height, key, value),
            "splitter_sizes" => match parse_u32_list(value) {
                Some(values) if !values.is_empty() => settings.splitter_sizes = values,
                _ => warn!("legacy setting splitter_sizes is not a numeric list: {value:?}"),
            },
            "confirm_delete" => set_bool(&mut settings.confirm_delete, key, value),
            "bitwarden_verify_ssl" => set_bool(&mut settings.bitwarden_verify_ssl, key, value),
            "bitwarden_cloud" => set_bool(&mut settings.bitwarden_cloud, key, value),
            "bitwarden_url" => settings.bitwarden_url = value.to_owned(),
            "bitwarden_email" => settings.bitwarden_email = value.to_owned(),
            "sync_token" => {
                warn!("legacy sync_token found in QSettings; migrate it to the keyring, not TOML")
            }
            other => debug!("ignoring unknown legacy setting {other:?}"),
        }
    }

    settings
}

fn unquote(value: &str) -> &str {
    if value.len() >= 2 {
        let bytes = value.as_bytes();
        if (bytes[0] == b'"' && bytes[value.len() - 1] == b'"')
            || (bytes[0] == b'\'' && bytes[value.len() - 1] == b'\'')
        {
            return &value[1..value.len() - 1];
        }
    }
    value
}

fn set_u32(target: &mut u32, key: &str, value: &str) {
    match value.parse::<u32>() {
        Ok(parsed) => *target = parsed,
        Err(_) => warn!("invalid legacy setting {key}={value:?}; keeping default"),
    }
}

fn set_bool(target: &mut bool, key: &str, value: &str) {
    match parse_bool(value) {
        Some(parsed) => *target = parsed,
        None => warn!("invalid legacy boolean {key}={value:?}; keeping default"),
    }
}

fn parse_bool(value: &str) -> Option<bool> {
    match value.trim().to_ascii_lowercase().as_str() {
        "true" | "1" | "yes" | "on" => Some(true),
        "false" | "0" | "no" | "off" => Some(false),
        _ => None,
    }
}

fn parse_u32_list(value: &str) -> Option<Vec<u32>> {
    value
        .split(',')
        .map(|part| part.trim().parse::<u32>().ok())
        .collect()
}

#[cfg(unix)]
fn set_file_permissions(path: &Path) -> Result<()> {
    use std::os::unix::fs::PermissionsExt;
    let mut perms = fs::metadata(path)?.permissions();
    perms.set_mode(0o600);
    fs::set_permissions(path, perms)?;
    Ok(())
}

#[cfg(not(unix))]
fn set_file_permissions(_path: &Path) -> Result<()> {
    Ok(())
}
