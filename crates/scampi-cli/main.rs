use std::fs;
use std::io::{self, Write};
use std::path::PathBuf;

use anyhow::{Context, Result, bail};
use clap::{Parser, Subcommand};
use scampi_core::paths::{AppPaths, LEGACY_DB_FILE, LEGACY_SETTINGS_FILE};
use scampi_core::settings::{SettingsMigration, load_or_migrate};
use scampi_storage::Storage;

#[derive(Debug, Parser)]
#[command(name = "scampi-cli", version, about = "Scampi SSH/RDP CLI")]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Debug, Subcommand)]
enum Command {
    /// Import settings and connections from the Python installation.
    Migrate {
        #[arg(long)]
        legacy_data_dir: Option<PathBuf>,
        #[arg(long)]
        legacy_config_dir: Option<PathBuf>,
        #[arg(long)]
        target_data_dir: Option<PathBuf>,
        #[arg(long)]
        target_config_dir: Option<PathBuf>,
    },
    /// List imported connections.
    List {
        #[arg(long)]
        db: Option<PathBuf>,
    },
    /// Print the effective TOML settings file.
    Settings {
        #[arg(long)]
        file: Option<PathBuf>,
    },
    /// Print resolved application paths.
    Paths,
}

#[tokio::main(flavor = "current_thread")]
async fn main() -> Result<()> {
    env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("info")).init();
    let cli = Cli::parse();
    match cli.command {
        Command::Migrate {
            legacy_data_dir,
            legacy_config_dir,
            target_data_dir,
            target_config_dir,
        } => {
            migrate(
                legacy_data_dir,
                legacy_config_dir,
                target_data_dir,
                target_config_dir,
            )
            .await
        }
        Command::List { db } => list(db).await,
        Command::Settings { file } => show_settings(file),
        Command::Paths => show_paths(),
    }
}

async fn migrate(
    legacy_data_dir: Option<PathBuf>,
    legacy_config_dir: Option<PathBuf>,
    target_data_dir: Option<PathBuf>,
    target_config_dir: Option<PathBuf>,
) -> Result<()> {
    let defaults = AppPaths::discover().context("resolving default paths")?;
    let legacy_data = legacy_data_dir.unwrap_or_else(|| defaults.legacy_data_dir.clone());
    let legacy_config = legacy_config_dir.unwrap_or_else(|| defaults.legacy_config_dir.clone());
    let target = AppPaths::new(
        target_data_dir.unwrap_or_else(|| defaults.data_dir.clone()),
        target_config_dir.unwrap_or_else(|| defaults.config_dir.clone()),
    );
    // Reject an unusable legacy DB before writing anything on the Scampi side.
    let legacy_db = legacy_data.join(LEGACY_DB_FILE);
    if legacy_db.is_file() {
        Storage::peek_connections(&legacy_db)
            .await
            .with_context(|| format!("reading legacy database {}", legacy_db.display()))?;
    }
    target.ensure()?;

    let legacy_settings = legacy_config.join(LEGACY_SETTINGS_FILE);
    let (_settings, outcome) = load_or_migrate(&target.settings(), &legacy_settings)?;
    let mut out = io::stdout();
    match outcome {
        SettingsMigration::Migrated { backup } => writeln!(
            out,
            "settings: migrated QSettings (backup: {})",
            backup.display()
        )?,
        SettingsMigration::Created => writeln!(out, "settings: created defaults")?,
        SettingsMigration::Loaded => writeln!(out, "settings: loaded existing TOML")?,
    }

    let legacy_session = legacy_config.join("last_session.json");
    let target_session = target.last_session();
    if legacy_session.is_file() {
        if target_session.is_file() {
            writeln!(out, "session: kept existing {}", target_session.display())?;
        } else {
            fs::copy(&legacy_session, &target_session).with_context(|| {
                format!(
                    "copying session file {} to {}",
                    legacy_session.display(),
                    target_session.display()
                )
            })?;
            writeln!(out, "session: imported {}", target_session.display())?;
        }
    }

    if legacy_db.is_file() {
        let storage = Storage::open(&target.database()).await?;
        let report = storage.import_legacy(&legacy_db).await?;
        writeln!(
            out,
            "database: {} connections, {} groups, {} tags, {} tag links",
            report.connections, report.groups, report.tags, report.connection_tags
        )?;
        writeln!(
            out,
            "legacy database copy: {}",
            report.legacy_snapshot.display()
        )?;
        if let Some(backup) = report.previous_backup {
            writeln!(
                out,
                "previous scampi database (replaced): {}",
                backup.display()
            )?;
        }
        writeln!(out, "scampi database: {}", target.database().display())?;
    } else {
        log::warn!("legacy database not found at {}", legacy_db.display());
        writeln!(
            out,
            "database: legacy DB not found at {}; nothing imported",
            legacy_db.display()
        )?;
    }

    Ok(())
}

async fn list(db: Option<PathBuf>) -> Result<()> {
    let paths = AppPaths::discover()?;
    let db = db.unwrap_or_else(|| paths.database());
    if !db.is_file() {
        bail!(
            "database not found: {} (run `scampi-cli migrate` first)",
            db.display()
        );
    }
    let connections = Storage::peek_connections(&db).await?;
    let mut out = io::stdout();
    writeln!(
        out,
        "{:<4} {:<18} {:<28} {:<8} NAME",
        "ID", "USER", "HOST", "PROTO"
    )?;
    for connection in connections {
        writeln!(
            out,
            "{:<4} {:<18} {:<28} {:<8} {}",
            connection.id,
            connection.username,
            connection.host,
            connection.connection_type.to_uppercase(),
            connection.name
        )?;
    }
    Ok(())
}

fn show_settings(file: Option<PathBuf>) -> Result<()> {
    let paths = AppPaths::discover()?;
    let file = file.unwrap_or_else(|| paths.settings());
    if !file.is_file() {
        let defaults = AppPaths::discover()?;
        load_or_migrate(&file, &defaults.legacy_settings())?;
    }
    let text = fs::read_to_string(&file)?;
    let mut out = io::stdout();
    write!(out, "{text}")?;
    Ok(())
}

fn show_paths() -> Result<()> {
    let paths = AppPaths::discover()?;
    let mut out = io::stdout();
    writeln!(out, "data:     {}", paths.data_dir.display())?;
    writeln!(out, "config:   {}", paths.config_dir.display())?;
    writeln!(out, "logs:     {}", paths.log_dir.display())?;
    writeln!(out, "database: {}", paths.database().display())?;
    writeln!(out, "settings: {}", paths.settings().display())?;
    writeln!(out, "legacy:   {}", paths.legacy_database().display())?;
    Ok(())
}
