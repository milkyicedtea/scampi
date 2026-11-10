use std::path::PathBuf;

use scampi_core::paths::AppPaths;

#[cfg(not(windows))]
#[test]
fn resolves_scampi_roots_and_separate_legacy_roots() {
    let paths = AppPaths::from_env(|key| match key {
        "HOME" => Some("/home/tester".into()),
        _ => None,
    })
    .unwrap();

    let data = PathBuf::from("/home/tester/.local/share");
    let config = PathBuf::from("/home/tester/.config");

    assert_eq!(paths.data_dir, data.join("Scampi"));
    assert_eq!(paths.config_dir, config.join("Scampi"));
    assert_eq!(paths.log_dir, data.join("Scampi").join("logs"));
    assert_eq!(paths.legacy_data_dir, data.join("Remmona"));
    assert_eq!(paths.legacy_config_dir, config.join("Remmona"));

    assert_eq!(paths.database(), data.join("Scampi").join("scampi.db"));
    assert_eq!(
        paths.legacy_database(),
        data.join("Remmona").join("remmona.db")
    );
    assert_eq!(paths.settings(), config.join("Scampi").join("config.toml"));
    assert_eq!(
        paths.legacy_settings(),
        config.join("Remmona").join("Remmona.conf")
    );
    assert_eq!(
        paths.log_file(),
        data.join("Scampi").join("logs").join("scampi.log")
    );
}

#[cfg(not(windows))]
#[test]
fn falls_back_to_pre_2026_lowercase_legacy_dirs_only_when_alone() {
    let home = tempfile::tempdir().unwrap();
    let data = home.path().join(".local").join("share");
    let config = home.path().join(".config");
    std::fs::create_dir_all(data.join("remmona")).unwrap();
    std::fs::create_dir_all(config.join("remmona")).unwrap();
    let resolve = || {
        AppPaths::from_env(|key| match key {
            "HOME" => Some(home.path().as_os_str().to_owned()),
            _ => None,
        })
        .unwrap()
    };

    let paths = resolve();
    assert_eq!(paths.legacy_data_dir, data.join("remmona"));
    assert_eq!(paths.legacy_config_dir, config.join("remmona"));

    std::fs::create_dir_all(data.join("Remmona")).unwrap();
    assert_eq!(resolve().legacy_data_dir, data.join("Remmona"));
}

#[cfg(windows)]
#[test]
fn windows_legacy_dirs_use_local_appdata_like_platformdirs() {
    let paths = AppPaths::from_env(|key| match key {
        "APPDATA" => Some(r"C:\Users\me\AppData\Roaming".into()),
        "LOCALAPPDATA" => Some(r"C:\Users\me\AppData\Local".into()),
        _ => None,
    })
    .unwrap();
    let local = PathBuf::from(r"C:\Users\me\AppData\Local").join("Remmona");
    assert_eq!(paths.legacy_data_dir, local);
    assert_eq!(paths.legacy_config_dir, local);
    assert_eq!(
        paths.data_dir,
        PathBuf::from(r"C:\Users\me\AppData\Roaming").join("Scampi")
    );
}
