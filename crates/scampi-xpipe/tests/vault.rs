use std::fs;
use std::path::Path;

use aes_gcm::aead::Aead;
use aes_gcm::{Aes128Gcm, Aes256Gcm, KeyInit};
use argon2::{Algorithm, Argon2, Params, Version};
use base64::Engine;
use base64::engine::general_purpose::{STANDARD, URL_SAFE_NO_PAD};
use scampi_xpipe::{RdpClient, XpipeConnection, XpipeVault, detect_rdp_client, read_vault};
use serde_json::{Value, json};

const VAULT_ID: &str = "11111111-2222-3333-4444-555555555555";
const SALT: [u8; 32] = [7; 32];
const INTERNAL_KEY: [u8; 16] = [
    0xac, 0x89, 0x0c, 0x8e, 0xaa, 0x4b, 0x79, 0x63, 0x19, 0xe6, 0x65, 0xde, 0x88, 0x3b, 0x4b, 0xa7,
];
const DEFAULT: &str = "97458c07-75c0-4f9d-a06e-92d8cdf67c40";
const ROOT: &str = "bfb0b51a-e7a3-4ce4-8878-8d4cb5828d6c";

fn seal<C: Aead>(cipher: &C, plain: &str) -> String {
    let nonce = [3u8; 12];
    let mut out = nonce.to_vec();
    out.extend(
        cipher
            .encrypt(nonce.as_slice().try_into().unwrap(), plain.as_bytes())
            .unwrap(),
    );
    URL_SAFE_NO_PAD.encode(out)
}

fn vault_cipher() -> Aes256Gcm {
    let mut key = [0u8; 32];
    Argon2::new(
        Algorithm::Argon2id,
        Version::V0x13,
        Params::new(12_288, 3, 1, Some(32)).unwrap(),
    )
    .hash_password_into(VAULT_ID.as_bytes(), &SALT, &mut key)
    .unwrap();
    Aes256Gcm::new_from_slice(&key).unwrap()
}

fn wrap(cipher: &Aes256Gcm, value: &Value) -> Value {
    json!({"secrets": [{"name": "vault", "principal": "p", "iteration": 1,
        "secret": seal(cipher, &value.to_string()), "token": "t"}]})
}

fn in_place(password: &str) -> Value {
    let cipher = Aes128Gcm::new_from_slice(&INTERNAL_KEY).unwrap();
    json!({"type": "inPlace", "value": {"type": "internal", "encryptedValue": seal(&cipher, password)}})
}

fn identity(cipher: &Aes256Gcm, user: &str, password: Value, ssh: Value) -> Value {
    json!({"type": "inPlace", "identityStore": {
        "type": "localIdentity", "username": user,
        "password": wrap(cipher, &password),
        "sshIdentity": wrap(cipher, &ssh)}})
}

fn write(path: &Path, value: &Value) {
    fs::create_dir_all(path.parent().unwrap()).unwrap();
    fs::write(path, serde_json::to_string_pretty(value).unwrap()).unwrap();
}

fn entry(storage: &Path, uuid: &str, name: &str, category: &str, store: Value) {
    let dir = storage.join("stores").join(uuid);
    write(
        &dir.join("entry.json"),
        &json!({
            "uuid": uuid, "name": name, "categoryUuid": category, "color": "green",
            "pinToTop": true, "template": false, "tags": ["prod", " "]
        }),
    );
    write(&dir.join("store.json"), &store);
}

fn category(storage: &Path, uuid: &str, name: &str, parent: Option<&str>) {
    write(
        &storage.join("categories").join(uuid).join("category.json"),
        &json!({"uuid": uuid, "name": name, "parentUuid": parent}),
    );
}

fn new_vault(storage: &Path) -> Aes256Gcm {
    fs::write(
        storage.join("vaultkey"),
        format!("{VAULT_ID}\n{}", STANDARD.encode(SALT)),
    )
    .unwrap();
    category(storage, ROOT, "All connections", None);
    category(storage, DEFAULT, "Default", Some(ROOT));
    vault_cipher()
}

fn find<'a>(vault: &'a XpipeVault, uuid: &str) -> &'a XpipeConnection {
    vault.connections.iter().find(|c| c.uuid == uuid).unwrap()
}

fn marked(connection: &XpipeConnection) -> Vec<&str> {
    connection
        .review_marks
        .iter()
        .map(|review| review.field.as_str())
        .collect()
}

#[test]
fn maps_ssh_entries_identities_and_categories() {
    let dir = tempfile::tempdir().unwrap();
    let storage = dir.path();
    let cipher = new_vault(storage);
    let other = Aes256Gcm::new_from_slice(&[9u8; 32]).unwrap();
    category(storage, "c-clienti", "Clienti", Some(ROOT));
    category(storage, "c-acme", "Acme", Some("c-clienti"));

    entry(
        storage,
        "a-bastion",
        "Bastion",
        "c-clienti",
        json!({
            "type": "ssh", "host": {"value": "10.0.0.1", "available": ["10.0.0.1"]}, "port": 2222,
            "gateway": "f0ec68aa-63f5-405c-b178-9a4454556d6b",
            "identity": identity(&cipher, "root", in_place("s3cret"), json!({"type": "none"}))
        }),
    );
    entry(
        storage,
        "b-web",
        "Web",
        "c-acme",
        json!({
            "type": "ssh", "host": "web.acme", "port": 22, "gateway": "a-bastion",
            "identity": {"type": "ref", "ref": "i-deploy"}
        }),
    );
    entry(
        storage,
        "i-deploy",
        "Deploy",
        "e784de4e-abea-4cb8-a839-fc557cd23097",
        json!({
            "type": "localIdentity", "username": "deploy",
            "password": {"type": "none"},
            "sshIdentity": wrap(&cipher, &json!({"type": "file", "file": "<DATA>/keys/id_ed25519",
                "password": in_place("phrase")}))
        }),
    );
    entry(
        storage,
        "c-locked",
        "Locked",
        DEFAULT,
        json!({
            "type": "ssh", "host": "locked.example", "port": 22, "gateway": "d-docker",
            "additionalOptions": "Compression yes",
            "identity": {"type": "inPlace", "identityStore": {
                "type": "localIdentity", "username": "me",
                "password": wrap(&other, &in_place("nope")),
                "sshIdentity": wrap(&cipher, &json!({"type": "pageant"}))}}
        }),
    );
    entry(
        storage,
        "d-docker",
        "Container",
        DEFAULT,
        json!({"type": "docker", "containerName": "x"}),
    );

    let vault = read_vault(storage, RdpClient::Remmina).unwrap();
    assert_eq!(vault.unsupported.get("docker"), Some(&1));
    assert_eq!(vault.unsupported.get("localIdentity"), Some(&1));

    let bastion = find(&vault, "a-bastion");
    assert_eq!(
        (bastion.input.host.as_str(), bastion.input.port),
        ("10.0.0.1", 2222)
    );
    assert_eq!(bastion.input.username, "root");
    assert_eq!(bastion.input.auth_type, "password");
    assert_eq!(bastion.password.as_deref(), Some("s3cret"));
    assert_eq!(bastion.group.as_deref(), Some("Clienti"));
    assert_eq!(bastion.tags, ["prod"]);
    assert!(bastion.input.pinned);
    assert_eq!(bastion.input.color.as_deref(), Some("#a6e3a1"));
    assert_eq!(bastion.gateway, None);
    assert!(bastion.review_marks.is_empty());

    let web = find(&vault, "b-web");
    assert_eq!(web.input.username, "deploy");
    assert_eq!(web.input.auth_type, "key");
    let key = storage.join("data").join("keys/id_ed25519");
    assert_eq!(web.input.key_path.as_deref(), Some(key.to_str().unwrap()));
    assert_eq!(web.key_passphrase.as_deref(), Some("phrase"));
    assert_eq!(web.group.as_deref(), Some("Clienti / Acme"));
    assert_eq!(web.gateway.as_deref(), Some("a-bastion"));
    assert_eq!(marked(web), ["key_path"], "key file is not on this machine");

    let locked = find(&vault, "c-locked");
    assert_eq!(locked.password, None);
    assert_eq!(locked.input.auth_type, "agent");
    assert_eq!(locked.group, None);
    assert_eq!(locked.gateway, None);
    assert_eq!(
        marked(locked),
        ["password", "auth_type", "jump_host_id", "description"]
    );
    assert!(
        locked
            .input
            .description
            .as_deref()
            .unwrap()
            .contains("Compression yes")
    );
}

#[test]
fn maps_rdp_entries_and_marks_mstsc_specific_fields() {
    let dir = tempfile::tempdir().unwrap();
    let storage = dir.path();
    let cipher = new_vault(storage);

    entry(
        storage,
        "r-direct",
        "Desktop",
        DEFAULT,
        json!({
            "type": "rdpSimple", "host": "win.example", "port": null, "domain": null,
            "gateway": null, "associatedHost": null,
            "additionalOptions": "desktopwidth:i:1600\ndesktopheight:i:900\nredirectcomports:i:0",
            "identity": identity(&cipher, "CORP\\alice", in_place("pw"), json!({"type": "none"}))
        }),
    );
    entry(
        storage,
        "r-gateway",
        "Behind gateway",
        DEFAULT,
        json!({
            "type": "rdpSimple", "host": "inner.example", "port": 3390, "domain": "LAB",
            "gateway": "g-rdg", "associatedHost": null,
            "additionalOptions": "enablecredsspsupport:i:0",
            "identity": identity(&cipher, "bob", json!({"type": "prompt"}), json!({"type": "none"}))
        }),
    );
    entry(
        storage,
        "g-rdg",
        "RD Gateway",
        DEFAULT,
        json!({
            "type": "rdpGateway", "host": "rdg.example", "associatedHost": null,
            "identity": null, "reusePassword": true
        }),
    );
    entry(
        storage,
        "s-server",
        "Server SSH",
        DEFAULT,
        json!({
            "type": "ssh", "host": "srv.example", "port": 22, "gateway": null,
            "identity": identity(&cipher, "admin", in_place("sshpw"), json!({"type": "none"}))
        }),
    );
    entry(
        storage,
        "r-tunnel",
        "Server RDP",
        DEFAULT,
        json!({
            "type": "rdpTunnel", "tunnelHost": "s-server", "port": null,
            "additionalOptions": null, "identity": null
        }),
    );

    let vault = read_vault(storage, RdpClient::Mstsc).unwrap();
    assert_eq!(vault.unsupported.get("rdpGateway"), Some(&1));

    let direct = find(&vault, "r-direct");
    assert_eq!(direct.input.connection_type, "rdp");
    assert_eq!(
        (direct.input.host.as_str(), direct.input.port),
        ("win.example", 3389)
    );
    assert_eq!(direct.input.username, "alice");
    assert_eq!(direct.input.domain.as_deref(), Some("CORP"));
    assert_eq!(direct.password.as_deref(), Some("pw"));
    assert_eq!(
        (direct.input.rdp_width, direct.input.rdp_height),
        (Some(1600), Some(900))
    );
    assert_eq!(direct.input.rdp_security, "any");
    assert!(
        direct
            .input
            .description
            .as_deref()
            .unwrap()
            .contains("redirectcomports:i:0")
    );
    assert_eq!(marked(direct), ["description", "rdp_security"]);

    let gateway = find(&vault, "r-gateway");
    assert_eq!(gateway.input.port, 3390);
    assert_eq!(gateway.input.domain.as_deref(), Some("LAB"));
    assert_eq!(
        gateway.input.rdp_security, "tls",
        "explicit options win, no mark"
    );
    assert_eq!(marked(gateway), ["host", "password"]);

    let tunnel = find(&vault, "r-tunnel");
    assert_eq!(
        (tunnel.input.host.as_str(), tunnel.input.port),
        ("srv.example", 3389)
    );
    assert_eq!(
        tunnel.input.username, "admin",
        "falls back to the SSH identity"
    );
    assert_eq!(tunnel.password.as_deref(), Some("sshpw"));
    assert_eq!(marked(tunnel), ["jump_host_id", "rdp_security"]);

    // Remmina is FreeRDP like Scampi: only client-independent marks remain.
    let vault = read_vault(storage, RdpClient::Remmina).unwrap();
    assert_eq!(marked(find(&vault, "r-direct")), ["description"]);
    assert_eq!(marked(find(&vault, "r-gateway")), ["host"]);
    assert_eq!(marked(find(&vault, "r-tunnel")), ["jump_host_id"]);
    assert_eq!(find(&vault, "r-direct").input.rdp_security, "any");
}

#[test]
fn detects_rdp_client_from_preferences_then_os() {
    let dir = tempfile::tempdir().unwrap();
    let storage = dir.path().join("storage");
    fs::create_dir_all(&storage).unwrap();

    let detected = detect_rdp_client(&storage);
    assert_eq!(detected.xpipe_type, None);
    let os_default = if cfg!(any(windows, target_os = "macos")) {
        RdpClient::Mstsc
    } else {
        RdpClient::Remmina
    };
    assert_eq!(detected.client, os_default);

    let preferences = dir.path().join("settings").join("preferences.json");
    for (kind, client) in [
        ("remmina", RdpClient::Remmina),
        ("freeRdp", RdpClient::Remmina),
        ("mstsc", RdpClient::Mstsc),
        ("windowsApp", RdpClient::Mstsc),
    ] {
        write(&preferences, &json!({"rdpClientType": {"type": kind}}));
        let detected = detect_rdp_client(&storage);
        let expected_type = Some(kind);
        assert_eq!(detected.client, client, "client for {}", kind);
        assert_eq!(detected.xpipe_type.as_deref(), expected_type);
    }
}

#[test]
fn rejects_non_vault_directory() {
    let dir = tempfile::tempdir().unwrap();
    assert!(matches!(
        read_vault(dir.path(), RdpClient::Remmina),
        Err(scampi_xpipe::XpipeError::NotAVault(_))
    ));
}
