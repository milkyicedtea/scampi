use std::fs;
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

    assert_eq!(paths.data_dir, data.join("scampi"));
    assert_eq!(paths.config_dir, config.join("scampi"));
    assert_eq!(paths.log_dir, data.join("scampi").join("logs"));
    assert_eq!(paths.legacy_data_dir, data.join("Remmona"));
    assert_eq!(paths.legacy_config_dir, config.join("Remmona"));

    assert_eq!(paths.database(), data.join("scampi").join("scampi.db"));
    assert_eq!(
        paths.legacy_database(),
        data.join("Remmona").join("remmona.db")
    );
    assert_eq!(paths.settings(), config.join("scampi").join("config.toml"));
    assert_eq!(
        paths.legacy_settings(),
        config.join("Remmona").join("Remmona.conf")
    );
    assert_eq!(
        paths.log_file(),
        data.join("scampi").join("logs").join("scampi.log")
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

#[cfg(not(windows))]
#[test]
fn renames_old_capitalised_dirs_on_resolution() {
    let home = tempfile::tempdir().unwrap();
    let data = home.path().join(".local").join("share");
    let config = home.path().join(".config");
    let old_data = data.join("Scampi");
    let old_config = config.join("Scampi");
    fs::create_dir_all(&old_data).unwrap();
    fs::create_dir_all(&old_config).unwrap();
    fs::write(old_data.join("marker.db"), b"data").unwrap();
    fs::write(old_config.join("marker.toml"), b"config").unwrap();

    let paths = AppPaths::from_env(|key| match key {
        "HOME" => Some(home.path().as_os_str().to_owned()),
        _ => None,
    })
    .unwrap();

    assert_eq!(paths.data_dir, data.join("scampi"));
    assert_eq!(paths.config_dir, config.join("scampi"));
    assert_eq!(fs::read(paths.data_dir.join("marker.db")).unwrap(), b"data");
    assert_eq!(
        fs::read(paths.config_dir.join("marker.toml")).unwrap(),
        b"config"
    );
    assert!(!old_data.exists());
    assert!(!old_config.exists());
}

#[cfg(not(windows))]
#[test]
fn keeps_existing_lowercase_dir_over_stale_capitalised() {
    let home = tempfile::tempdir().unwrap();
    let data = home.path().join(".local").join("share");
    let current_data = data.join("scampi");
    let old_data = data.join("Scampi");
    fs::create_dir_all(&current_data).unwrap();
    fs::create_dir_all(&old_data).unwrap();
    fs::write(current_data.join("marker.db"), b"current").unwrap();
    fs::write(old_data.join("marker.db"), b"stale").unwrap();

    let paths = AppPaths::from_env(|key| match key {
        "HOME" => Some(home.path().as_os_str().to_owned()),
        _ => None,
    })
    .unwrap();

    assert_eq!(paths.data_dir, current_data);
    assert_eq!(
        fs::read(paths.data_dir.join("marker.db")).unwrap(),
        b"current"
    );
    assert_eq!(fs::read(old_data.join("marker.db")).unwrap(), b"stale");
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
