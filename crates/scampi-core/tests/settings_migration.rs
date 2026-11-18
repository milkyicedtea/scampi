use std::fs;

use scampi_core::settings::{SettingsMigration, Theme, load_or_migrate};

#[test]
fn migrates_qsettings_once_and_keeps_backup() {
    let dir = tempfile::tempdir().unwrap();
    let legacy = dir.path().join("Remmona.conf");
    let target = dir.path().join("config.toml");
    fs::write(
        &legacy,
        "[General]\n\
         theme=light\n\
         window_width=1453\n\
         window_height=900\n\
         splitter_sizes=338, 1111\n\
         confirm_delete=false\n\
         bitwarden_cloud=true\n\
         bitwarden_verify_ssl=false\n\
         bitwarden_url=https://bw.example.com\n\
         bitwarden_email=user@example.com\n\
         unknown_key=ignored\n",
    )
    .unwrap();

    let (settings, outcome) = load_or_migrate(&target, &legacy).unwrap();
    match outcome {
        SettingsMigration::Migrated { backup } => assert!(backup.exists()),
        other => panic!("expected migration, got {other:?}"),
    }
    assert_eq!(settings.theme, Theme::Light);
    assert_eq!(settings.window_width, 1453);
    assert_eq!(settings.window_height, 900);
    assert_eq!(settings.splitter_sizes, vec![338, 1111]);
    assert!(!settings.confirm_delete);
    assert!(settings.bitwarden_cloud);
    assert!(!settings.bitwarden_verify_ssl);
    assert_eq!(settings.bitwarden_url, "https://bw.example.com");
    assert_eq!(settings.bitwarden_email, "user@example.com");

    let toml = fs::read_to_string(&target).unwrap();
    assert!(toml.contains("theme = \"light\""));
    assert!(toml.contains("splitter_sizes = [\n    338,\n    1111,\n]"));

    let (_, second) = load_or_migrate(&target, &legacy).unwrap();
    assert_eq!(second, SettingsMigration::Loaded);
}

#[test]
fn creates_defaults_when_nothing_exists() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("config.toml");
    let legacy = dir.path().join("Remmona.conf");

    let (settings, outcome) = load_or_migrate(&target, &legacy).unwrap();
    assert_eq!(outcome, SettingsMigration::Created);
    assert_eq!(settings.theme, Theme::Dark);
    assert_eq!(settings.splitter_sizes, vec![280, 920]);
    assert!(target.exists());
}

#[test]
fn malformed_legacy_values_fall_back_to_defaults() {
    let dir = tempfile::tempdir().unwrap();
    let legacy = dir.path().join("Remmona.conf");
    let target = dir.path().join("config.toml");
    fs::write(
        &legacy,
        "[General]\nwindow_width=wide\nconfirm_delete=maybe\nsplitter_sizes=none\n",
    )
    .unwrap();

    let (settings, _) = load_or_migrate(&target, &legacy).unwrap();
    assert_eq!(settings.window_width, 1200);
    assert!(settings.confirm_delete);
    assert_eq!(settings.splitter_sizes, vec![280, 920]);
}

#[test]
fn decodes_qt_ini_escapes_and_keeps_legacy_file_untouched() {
    let dir = tempfile::tempdir().unwrap();
    let legacy_dir = dir.path().join("Remmona");
    let target_dir = dir.path().join("Scampi");
    fs::create_dir_all(&legacy_dir).unwrap();
    let legacy = legacy_dir.join("Remmona.conf");
    // As written by Qt for a URL containing `,`, `;`, quotes and a backslash.
    let original = "[General]\n\
         bitwarden_url=\"https://vault.example.com/x?a=b,c;\\\"q\\\"\\\\p\"\n\
         bitwarden_email=\"\\x00fcser@example.com\"\n";
    fs::write(&legacy, original).unwrap();

    let (settings, outcome) = load_or_migrate(&target_dir.join("config.toml"), &legacy).unwrap();
    assert_eq!(
        settings.bitwarden_url,
        "https://vault.example.com/x?a=b,c;\"q\"\\p"
    );
    assert_eq!(settings.bitwarden_email, "üser@example.com");
    let SettingsMigration::Migrated { backup } = outcome else {
        panic!("expected migration");
    };
    assert_eq!(
        backup.parent(),
        Some(target_dir.as_path()),
        "copy lives with Scampi"
    );
    assert_eq!(fs::read_to_string(&legacy).unwrap(), original);
    assert_eq!(
        fs::read_dir(&legacy_dir).unwrap().count(),
        1,
        "nothing written to Remmona"
    );
}
