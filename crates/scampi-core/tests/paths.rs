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
