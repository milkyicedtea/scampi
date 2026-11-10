use scampi_bitwarden::{
    connection_payload, is_managed_item_name, local_is_newer, login_requires_two_factor_text,
    sanitize_item,
};
use scampi_storage::Connection;
use serde_json::{Value, json};

#[test]
fn sanitize_rejects_control_characters_and_non_strings() {
    let clean = sanitize_item(&json!({
        "host": "10.0.0.1\n/drive:root,/",
        "username": "admin",
        "domain": "DOM\r\nx",
        "description": "bad\0note",
        "name": ["not", "a", "string"]
    }));
    assert!(clean.get("host").is_none());
    assert!(clean.get("domain").is_none());
    assert!(clean.get("description").is_none());
    assert!(clean.get("name").is_none());
    assert_eq!(clean["username"], json!("admin"));
}

#[test]
fn sanitize_preserves_explicit_null_group_and_normal_strings() {
    let clean = sanitize_item(&json!({
        "group_name": null,
        "key_path": null,
        "host": "10.0.0.1",
        "connection_type": "ssh"
    }));
    assert!(clean.get("group_name").is_some_and(Value::is_null));
    assert!(clean.get("key_path").is_some_and(Value::is_null));
    assert_eq!(clean["host"], json!("10.0.0.1"));
    assert_eq!(clean["connection_type"], json!("ssh"));
}

#[test]
fn sanitize_coerces_ports() {
    for (raw, expected) in [
        (json!("22"), 22),
        (json!(" 2222 "), 2222),
        (json!(2200), 2200),
        (json!(true), 1),
    ] {
        assert_eq!(
            sanitize_item(&json!({ "port": raw }))["port"],
            json!(expected)
        );
    }
}

#[test]
fn sanitize_rejects_invalid_ports() {
    for raw in [json!("abc"), json!(null), json!([22]), json!(2.5)] {
        assert!(
            sanitize_item(&json!({ "port": raw })).get("port").is_none(),
            "{raw}"
        );
    }
}

#[test]
fn sanitize_coerces_pinned_bools_and_ints() {
    for (raw, expected) in [
        (json!(1), true),
        (json!(true), true),
        (json!(0), false),
        (json!(false), false),
        (json!(2), true),
    ] {
        assert_eq!(
            sanitize_item(&json!({ "pinned": raw }))["pinned"],
            json!(expected)
        );
    }
}

#[test]
fn sanitize_rejects_invalid_pinned_values() {
    for raw in [
        json!("yes"),
        json!("1"),
        json!([1]),
        json!(null),
        json!(2.5),
    ] {
        assert!(
            sanitize_item(&json!({ "pinned": raw }))
                .get("pinned")
                .is_none(),
            "{raw}"
        );
    }
}

#[test]
fn sanitize_leaves_absent_fields_absent() {
    let clean = sanitize_item(&json!({ "name": "x" }));
    assert!(clean.get("pinned").is_none());
    assert!(clean.get("port").is_none());
}

#[test]
fn sanitize_non_object_returns_null() {
    assert!(sanitize_item(&json!([1, 2, 3])).is_null());
    assert!(sanitize_item(&json!("string")).is_null());
}

#[test]
fn connection_payload_excludes_local_only_fields_and_keeps_pinned_and_tags() {
    let connection = Connection {
        name: "P".to_owned(),
        host: "10.0.0.1".to_owned(),
        port: 22,
        username: "u".to_owned(),
        pinned: true,
        tags: vec!["prod".to_owned(), "web".to_owned()],
        last_error: Some("boom".to_owned()),
        last_error_at: Some("2026-01-01 00:00:00".to_owned()),
        host_fingerprint: Some("SHA256:abc".to_owned()),
        ..Connection::default()
    };
    let payload = connection_payload(&connection, Some("Ops"), None, None);
    assert_eq!(payload["pinned"], json!(true));
    assert_eq!(payload["group_name"], json!("Ops"));
    assert_eq!(payload["tags"], json!(["prod", "web"]));
    assert!(payload.get("last_error").is_none());
    assert!(payload.get("last_error_at").is_none());
    assert!(payload.get("host_fingerprint").is_none());
}

#[test]
fn connection_payload_only_includes_non_empty_credentials() {
    let connection = Connection::default();
    let payload = connection_payload(&connection, None, Some(""), Some(""));
    assert!(payload.get("password").is_none());
    assert!(payload.get("passphrase").is_none());

    let payload = connection_payload(&connection, None, Some("secret"), Some("phrase"));
    assert_eq!(payload["password"], json!("secret"));
    assert_eq!(payload["passphrase"], json!("phrase"));
    assert!(payload.get("group_name").is_some_and(Value::is_null));
}

#[test]
fn two_factor_output_detection() {
    for (stdout, stderr) in [
        ("Two-step verification code", ""),
        ("", "Authenticator app"),
        ("2FA required", ""),
        ("", "Email code sent"),
        ("", "YubiKey"),
        ("", "verification code"),
    ] {
        assert!(
            login_requires_two_factor_text(stdout, stderr),
            "{stdout} {stderr}"
        );
    }
    assert!(!login_requires_two_factor_text("logged in", ""));
    assert!(!login_requires_two_factor_text("", "wrong password"));
}

#[test]
fn managed_item_prefixes() {
    assert!(is_managed_item_name("[Scampi] prod"));
    assert!(is_managed_item_name("[Remmona] legacy"));
    assert!(!is_managed_item_name("prod"));
    assert!(!is_managed_item_name("[Other] prod"));
}

#[test]
fn local_newer_handles_sql_and_rfc3339_timestamps() {
    assert!(local_is_newer(
        Some("2026-01-02 00:00:00"),
        Some("2026-01-01T00:00:00Z")
    ));
    assert!(!local_is_newer(
        Some("2026-01-01 00:00:00"),
        Some("2026-01-01T00:00:00Z")
    ));
    assert!(!local_is_newer(Some("2026-01-02 00:00:00"), None));
    assert!(!local_is_newer(None, Some("2026-01-01 00:00:00")));
}
