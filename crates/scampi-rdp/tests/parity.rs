use std::fs;

use scampi_rdp::{
    RdpConfig, build_mstsc_content, classify_exit, read_log_tail, safe_log_name, validate,
};

fn config() -> RdpConfig {
    RdpConfig {
        host: "192.168.1.10".to_owned(),
        port: 3389,
        username: "admin".to_owned(),
        password: Some("s3cret".to_owned()),
        domain: Some("DOM".to_owned()),
        width: Some(1280),
        height: Some(720),
        fullscreen: false,
        network: "auto".to_owned(),
        cert_ignore: false,
        security: "nla".to_owned(),
    }
}

const LOGON_FAIL_LOG: &str = "[12:00:01:000] [1:2] [INFO][com.freerdp.core] - connecting\n\
[12:00:01:100] [1:2] [ERROR][com.freerdp.core] - [rdp_recv_logon_failure]: ERRCONNECT_LOGON_FAILURE [0x00020014]\n";
const CANCELLED_LOG: &str = "[12:00:01:000] [1:2] [INFO][com.freerdp.client.x11] - closing\n\
[12:00:01:100] [1:2] [ERROR][com.freerdp.core] - [freerdp_abort_connect_context]: ERRCONNECT_CONNECT_CANCELLED [0x0002000B]\n";
const TRANSPORT_LOG: &str = "[12:00:01:000] [1:2] [ERROR][com.freerdp.core.transport] - BIO_read returned a system error 110: Connessione scaduta\n\
[12:00:01:100] [1:2] [ERROR][com.freerdp.core] - [transport_check_fds]: ERRCONNECT_CONNECT_TRANSPORT_FAILED [0x0002000D]\n";
const NOISE_LOG: &str = "[VAAPI @ 0x7f] Failed to initialise VAAPI connection: -1 (unknown libva error).\n\
[12:00:01:100] [1:2] [ERROR][com.freerdp.codec] - [libavcodec_init]: Could not initialize hardware decoder, falling back to software\n";

#[test]
fn valid_fields_pass() {
    validate(&config()).unwrap();
}

#[test]
fn host_is_required() {
    let mut value = config();
    value.host.clear();
    assert!(validate(&value).unwrap_err().contains("Host"));
}

#[test]
fn control_characters_are_rejected_in_all_string_fields() {
    for bad in ["srv\n/drive:root,/", "srv\rx", "srv\0"] {
        let mut value = config();
        value.host = bad.to_owned();
        assert!(
            validate(&value)
                .unwrap_err()
                .contains("caratteri di controllo")
        );
    }
    let mut value = config();
    value.username = "admin\n/sec:rdp".to_owned();
    assert!(
        validate(&value)
            .unwrap_err()
            .contains("caratteri di controllo")
    );
    let mut value = config();
    value.domain = Some("DOM\r\ndrivestoredirect:s:*".to_owned());
    assert!(
        validate(&value)
            .unwrap_err()
            .contains("caratteri di controllo")
    );
    let mut value = config();
    value.password = Some("pw\n/cert:ignore".to_owned());
    assert!(
        validate(&value)
            .unwrap_err()
            .contains("caratteri di controllo")
    );
}

#[test]
fn port_must_be_in_range() {
    let mut value = config();
    value.port = 0;
    assert!(validate(&value).unwrap_err().contains("Porta"));
}

#[test]
fn network_and_security_whitelists_accept_documented_values() {
    for network in ["auto", "lan", "wan", "modem"] {
        let mut value = config();
        value.network = network.to_owned();
        validate(&value).unwrap();
    }
    for security in ["nla", "tls", "rdp", "any"] {
        let mut value = config();
        value.security = security.to_owned();
        validate(&value).unwrap();
    }
}

#[test]
fn network_and_security_whitelists_reject_unknown_values() {
    let mut value = config();
    value.network = "lan\n/gdi:sw".to_owned();
    assert!(validate(&value).unwrap_err().contains("rdp_network"));
    let mut value = config();
    value.security = "none".to_owned();
    assert!(validate(&value).unwrap_err().contains("rdp_security"));
}

#[test]
fn safe_log_names_neutralize_paths_and_specials() {
    assert_eq!(safe_log_name("../../etc/passwd"), ".._.._etc_passwd");
    assert_eq!(safe_log_name("srv-01.example.com"), "srv-01.example.com");
    assert_eq!(safe_log_name("host\nx y:z"), "host_x_y_z");
}

#[test]
fn base_rdp_file_has_safe_defaults() {
    let mut value = config();
    value.password = None;
    let content = build_mstsc_content(&value, None);
    let lines: Vec<_> = content.split("\r\n").collect();
    assert!(lines.contains(&"full address:s:192.168.1.10:3389"));
    assert!(lines.contains(&"username:s:admin"));
    assert!(lines.contains(&"domain:s:DOM"));
    assert!(lines.contains(&"authentication level:i:2"));
}

#[test]
fn cert_ignore_lowers_authentication_level() {
    let mut value = config();
    value.password = None;
    value.cert_ignore = true;
    assert!(
        build_mstsc_content(&value, None)
            .split("\r\n")
            .any(|line| line == "authentication level:i:0")
    );
}

#[test]
fn normal_exits_and_benign_tokens_are_none() {
    for (code, log) in [
        (-15, LOGON_FAIL_LOG),
        (-9, ""),
        (0, ""),
        (1, ""),
        (2, ""),
        (11, ""),
        (255, CANCELLED_LOG),
        (0, "x ERRINFO_RPC_INITIATED_DISCONNECT y"),
        (0, NOISE_LOG),
        (0, ""),
    ] {
        assert_eq!(
            classify_exit(Some(code), log),
            None,
            "code={code} log={log}"
        );
    }
    assert_eq!(classify_exit(None, ""), None);
    assert_eq!(
        classify_exit(Some(0), &format!("{LOGON_FAIL_LOG}{CANCELLED_LOG}")),
        None
    );
}

#[test]
fn real_failure_tokens_and_networks_are_reported() {
    assert_eq!(
        classify_exit(Some(134), LOGON_FAIL_LOG).as_deref(),
        Some("Logon fallito (utente/password)")
    );
    assert_eq!(
        classify_exit(Some(0), TRANSPORT_LOG).as_deref(),
        Some("Connessione di rete interrotta")
    );
    assert_eq!(
        classify_exit(Some(134), &format!("{CANCELLED_LOG}{LOGON_FAIL_LOG}")).as_deref(),
        Some("Logon fallito (utente/password)")
    );
    assert_eq!(
        classify_exit(Some(137), "ERRCONNECT_FOO_BAR [0x1]").as_deref(),
        Some("Foo bar (ERRCONNECT_FOO_BAR)")
    );
}

#[test]
fn exit_code_fallbacks_match_remmona() {
    assert_eq!(
        classify_exit(Some(131), "").as_deref(),
        Some("Connessione fallita")
    );
    assert_eq!(
        classify_exit(Some(134), "").as_deref(),
        Some("Logon fallito (utente/password)")
    );
    assert_eq!(
        classify_exit(Some(18), "").as_deref(),
        Some("Errore licenza RDS (exit 18)")
    );
    assert_eq!(
        classify_exit(Some(200), "").as_deref(),
        Some("xfreerdp exit 200")
    );
}

#[test]
fn log_tail_only_reads_current_session() {
    let dir = tempfile::tempdir().unwrap();
    let log = dir.path().join("rdp.log");
    fs::write(&log, b"vecchia riga 1\nvecchia riga 2\n").unwrap();
    let offset = fs::metadata(&log).unwrap().len();
    let mut file = fs::OpenOptions::new().append(true).open(&log).unwrap();
    use std::io::Write as _;
    file.write_all(b"nuova 1\nnuova 2\nnuova 3\n").unwrap();
    assert_eq!(read_log_tail(&log, offset, 60), "nuova 1\nnuova 2\nnuova 3");
    assert_eq!(read_log_tail(&log, offset, 2), "nuova 2\nnuova 3");
    assert_eq!(read_log_tail(&dir.path().join("manca.log"), 0, 60), "");
}
