use scampi_core::settings::{
    SavedTunnel, Settings, TerminalColors, Theme, load, parse_legacy_ini, save,
};

#[test]
fn theme_ids_roundtrip() {
    assert_eq!(Theme::parse("light"), Theme::Light);
    assert_eq!(Theme::parse("catppuccin-mocha"), Theme::CatppuccinMocha);
    assert_eq!(Theme::parse("catppuccin-latte"), Theme::CatppuccinLatte);
    let settings = Settings {
        theme: Theme::CatppuccinMocha,
        ..Settings::default()
    };
    let text = toml::to_string_pretty(&settings).unwrap();
    assert!(text.contains("theme = \"catppuccin-mocha\""));
    let parsed: Settings = toml::from_str(&text).unwrap();
    assert_eq!(parsed.theme, Theme::CatppuccinMocha);
    assert_eq!(parsed.terminal_colors, TerminalColors::Standard);
}

#[test]
fn terminal_scheme_settings_roundtrip() {
    let settings = Settings {
        terminal_colors: TerminalColors::Scheme,
        terminal_scheme: "Tokyo Night".to_owned(),
        ..Settings::default()
    };
    let text = toml::to_string_pretty(&settings).unwrap();
    assert!(text.contains("terminal_colors = \"scheme\""));
    let parsed: Settings = toml::from_str(&text).unwrap();
    assert_eq!(parsed.terminal_colors, TerminalColors::Scheme);
    assert_eq!(parsed.terminal_scheme, "Tokyo Night");
    assert_eq!(
        parse_legacy_ini("[General]\nterminal_colors=scheme\nterminal_scheme=Dracula\n")
            .terminal_colors,
        TerminalColors::Scheme
    );
}

#[test]
fn legacy_sync_token_is_not_migrated_to_toml() {
    let parsed =
        parse_legacy_ini("[General]\ntheme=light\nsync_token=legacy-secret\nwindow_width=1440\n");
    assert_eq!(parsed.theme, Theme::Light);
    assert_eq!(parsed.window_width, 1440);
    let text = toml::to_string_pretty(&parsed).unwrap();
    assert!(!text.contains("legacy-secret"));
    assert!(!text.contains("sync_token"));
}

#[test]
fn toml_roundtrip_preserves_settings() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("config.toml");
    let settings = Settings {
        theme: Theme::Light,
        window_width: 1440,
        bitwarden_cloud: true,
        bitwarden_url: "https://bw.example.com".to_owned(),
        saved_tunnels: vec![SavedTunnel {
            target_name: "Prod".to_owned(),
            local_port: 8080,
            remote_host: "localhost".to_owned(),
            remote_port: 80,
            description: "web".to_owned(),
        }],
        ..Settings::default()
    };
    save(&path, &settings).unwrap();
    assert_eq!(load(&path).unwrap(), settings);
}

#[test]
fn settings_defaults_remain_stable() {
    let settings = Settings::default();
    assert_eq!(settings.theme, Theme::Dark);
    assert_eq!(settings.window_width, 1200);
    assert_eq!(settings.window_height, 800);
    assert!(settings.confirm_delete);
    assert!(settings.bitwarden_verify_ssl);
    assert_eq!(settings.ssh_keepalive_seconds, 30);
    assert!(settings.saved_tunnels.is_empty());
}

#[test]
fn settings_saved_before_the_tmux_toggle_keep_tmux_on() {
    let parsed: Settings = toml::from_str("theme = \"dark\"\nssh_legacy_tmux = true\n").unwrap();
    assert!(parsed.ssh_tmux);
    assert!(parsed.ssh_legacy_tmux);
}

#[test]
fn unknown_legacy_keys_are_ignored_without_losing_known_values() {
    let parsed = parse_legacy_ini(
        "[General]\nunknown_key=value\nconfirm_delete=false\nsplitter_sizes=100, 900\nbitwarden_verify_ssl=0\n",
    );
    assert!(!parsed.confirm_delete);
    assert_eq!(parsed.splitter_sizes, vec![100, 900]);
    assert!(!parsed.bitwarden_verify_ssl);
}

#[test]
fn saved_tunnels_survive_toml_roundtrip() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("config.toml");
    let settings = Settings {
        saved_tunnels: vec![SavedTunnel {
            target_name: "Host".to_owned(),
            local_port: 0,
            remote_host: "127.0.0.1".to_owned(),
            remote_port: 5432,
            description: String::new(),
        }],
        ..Settings::default()
    };
    save(&path, &settings).unwrap();
    let loaded = load(&path).unwrap();
    assert_eq!(loaded.saved_tunnels, settings.saved_tunnels);
}
