use scampi_network::{
    DefaultRoute, Iface, build_netinfo, is_vpn_iface, parse_default_routes, parse_ip_addr,
};
use serde_json::json;

const ADDR_JSON: &str = r#"[
  {"ifname":"lo","flags":["LOOPBACK","UP","LOWER_UP"],"operstate":"UNKNOWN","link_type":"loopback","addr_info":[{"family":"inet","local":"127.0.0.1","prefixlen":8,"scope":"host"}]},
  {"ifname":"enp1s0","flags":["BROADCAST","MULTICAST","UP","LOWER_UP"],"operstate":"UP","link_type":"ether","addr_info":[{"family":"inet","local":"192.168.30.16","prefixlen":24,"scope":"global","dynamic":true},{"family":"inet","local":"192.168.30.198","prefixlen":24,"scope":"global","secondary":true},{"family":"inet6","local":"fe80::1","prefixlen":64,"scope":"link"}]},
  {"ifname":"wlan0","flags":["BROADCAST","MULTICAST"],"operstate":"DOWN","link_type":"ether","addr_info":[{"family":"inet","local":"10.9.9.9","prefixlen":24,"scope":"global"}]},
  {"ifname":"tailscale0","flags":["POINTOPOINT","MULTICAST","NOARP","UP","LOWER_UP"],"operstate":"UNKNOWN","link_type":"none","addr_info":[{"family":"inet6","local":"fe80::2","prefixlen":64,"scope":"link"}]},
  {"ifname":"tun0","flags":["POINTOPOINT","MULTICAST","NOARP","UP","LOWER_UP"],"operstate":"UNKNOWN","link_type":"none","addr_info":[{"family":"inet","local":"10.50.0.2","prefixlen":24,"scope":"global"}]}
]"#;

const ROUTE_JSON: &str = r#"[
  {"dst":"default","gateway":"10.50.0.1","dev":"tun0","protocol":"static","metric":50},
  {"dst":"default","gateway":"192.168.30.1","dev":"enp1s0","protocol":"dhcp","prefsrc":"192.168.30.16","metric":100},
  {"dst":"default","gateway":"192.168.30.1","dev":"enp1s0","protocol":"dhcp","prefsrc":"192.168.30.198","metric":100}
]"#;

const ROUTE_JSON_NO_VPN: &str = r#"[
  {"dst":"default","gateway":"192.168.30.1","dev":"enp1s0","protocol":"dhcp","metric":100}
]"#;

#[test]
fn parses_real_ip_addr_output() {
    let ifaces = parse_ip_addr(ADDR_JSON);
    let names: Vec<_> = ifaces.iter().map(|iface| iface.name.as_str()).collect();
    assert_eq!(names, ["enp1s0", "tun0"]);
    assert_eq!(ifaces[0].ip, "192.168.30.16");
    assert_eq!(ifaces[0].prefixlen, Some(24));
    assert_eq!(
        ifaces[1],
        Iface {
            name: "tun0".into(),
            ip: "10.50.0.2".into(),
            prefixlen: Some(24),
            gateway: None
        }
    );
}

#[test]
fn parse_ip_addr_includes_up_unknown_operstate() {
    let raw = json!([{
        "ifname": "wg0", "flags": ["UP"], "operstate": "UNKNOWN",
        "addr_info": [{"family": "inet", "local": "10.8.0.2", "prefixlen": 24}]
    }])
    .to_string();
    assert_eq!(
        parse_ip_addr(&raw),
        vec![Iface {
            name: "wg0".into(),
            ip: "10.8.0.2".into(),
            prefixlen: Some(24),
            gateway: None
        }]
    );
}

#[test]
fn parse_ip_addr_skips_garbage() {
    for raw in ["", "not json", "{}", r#"{"ifname":"x"}"#] {
        assert!(parse_ip_addr(raw).is_empty(), "{raw}");
    }
}

#[test]
fn default_routes_are_sorted_by_metric() {
    let routes = parse_default_routes(ROUTE_JSON);
    assert_eq!(routes.len(), 3);
    assert_eq!(
        routes[0],
        DefaultRoute {
            dev: "tun0".into(),
            gateway: Some("10.50.0.1".into()),
            metric: 50
        }
    );
    assert_eq!(routes[1].dev, "enp1s0");
}

#[test]
fn default_routes_skip_garbage() {
    for raw in ["", "[]", "garbage", r#"[{"dst":"default"}]"#] {
        assert!(parse_default_routes(raw).is_empty(), "{raw}");
    }
}

#[test]
fn build_netinfo_with_vpn() {
    let info = build_netinfo(parse_ip_addr(ADDR_JSON), parse_default_routes(ROUTE_JSON));
    assert!(info.detailed);
    assert_eq!(info.lan.as_ref().unwrap().name, "enp1s0");
    assert_eq!(
        info.lan.as_ref().unwrap().gateway.as_deref(),
        Some("192.168.30.1")
    );
    assert_eq!(info.vpn.as_ref().unwrap().name, "tun0");
    assert_eq!(
        info.vpn.as_ref().unwrap().gateway.as_deref(),
        Some("10.50.0.1")
    );
    assert_eq!(info.default_dev.as_deref(), Some("tun0"));
    assert!(info.via_vpn);
}

#[test]
fn build_netinfo_without_vpn() {
    let ifaces = parse_ip_addr(ADDR_JSON)
        .into_iter()
        .filter(|iface| iface.name != "tun0")
        .collect();
    let info = build_netinfo(ifaces, parse_default_routes(ROUTE_JSON_NO_VPN));
    assert!(info.vpn.is_none());
    assert_eq!(info.default_dev.as_deref(), Some("enp1s0"));
    assert!(!info.via_vpn);
    assert_eq!(
        info.lan.as_ref().unwrap().gateway.as_deref(),
        Some("192.168.30.1")
    );
}

#[test]
fn build_netinfo_prefers_interface_with_default_route() {
    let ifaces = vec![
        Iface {
            name: "docker0".into(),
            ip: "172.17.0.1".into(),
            prefixlen: Some(16),
            gateway: None,
        },
        Iface {
            name: "enp1s0".into(),
            ip: "192.168.1.2".into(),
            prefixlen: Some(24),
            gateway: None,
        },
    ];
    let info = build_netinfo(
        ifaces.clone(),
        vec![DefaultRoute {
            dev: "enp1s0".into(),
            gateway: Some("192.168.1.1".into()),
            metric: 100,
        }],
    );
    assert_eq!(info.lan.as_ref().unwrap().name, "enp1s0");
    let info = build_netinfo(ifaces, vec![]);
    assert_eq!(info.lan.as_ref().unwrap().name, "docker0");
    assert!(info.lan.as_ref().unwrap().gateway.is_none());
    assert!(info.default_dev.is_none());
}

#[test]
fn vpn_interface_names_match_remmona() {
    for name in ["wg0", "tun1", "ppp0", "proton0", "nordlynx"] {
        assert!(is_vpn_iface(name), "{name}");
    }
    for name in ["tailscale0", "enp1s0", "wlan0", "docker0"] {
        assert!(!is_vpn_iface(name), "{name}");
    }
}

#[test]
fn collect_netinfo_from_linux_outputs_and_fallback() {
    let info = scampi_network::collect_netinfo_from(
        scampi_network::NetPlatform::Linux,
        Some(ADDR_JSON),
        Some(ROUTE_JSON),
        Some("192.168.1.5".into()),
    );
    assert!(info.detailed);
    assert_eq!(info.lan.as_ref().unwrap().name, "enp1s0");
    assert_eq!(info.vpn.as_ref().unwrap().name, "tun0");
    assert!(info.via_vpn);

    let info = scampi_network::collect_netinfo_from(
        scampi_network::NetPlatform::Linux,
        None,
        None,
        Some("192.168.1.5".into()),
    );
    assert!(!info.detailed);
    assert_eq!(info.lan.as_ref().unwrap().ip, "192.168.1.5");
    assert!(info.vpn.is_none());
    assert!(info.default_dev.is_none());

    let info = scampi_network::collect_netinfo_from(
        scampi_network::NetPlatform::Windows,
        Some(ADDR_JSON),
        Some(ROUTE_JSON),
        None,
    );
    assert!(!info.detailed);
    assert!(info.lan.is_none());
}

#[test]
fn tailscale_parse_helpers_are_public() {
    assert_eq!(
        scampi_network::parse_cli_tailscale_status(
            r#"{"BackendState":"Running","Self":{"TailscaleIPs":["100.64.0.9"]}}"#
        ),
        ("running".to_owned(), Some("100.64.0.9".to_owned()))
    );
    assert_eq!(
        scampi_network::map_backend_state_name(Some("Stopped")),
        "stopped"
    );
    assert_eq!(
        scampi_network::map_backend_state_name(Some("NeedsLogin")),
        "needs_login"
    );
}

#[test]
fn tailscale_set_seam_handles_success_and_errors() {
    let (ok, detail) = scampi_network::tailscale_set_with(true, |_| (true, String::new()));
    assert!(ok);
    assert!(detail.is_empty());

    let (ok, detail) =
        scampi_network::tailscale_set_with(false, |_| (false, "access denied".to_owned()));
    assert!(!ok);
    assert!(detail.contains("operator"));

    let (ok, detail) = scampi_network::tailscale_set_with(true, |_| {
        (false, "Error: changing settings".to_owned())
    });
    assert!(!ok);
    assert!(detail.contains("changing settings"));
}

#[test]
fn tailscale_down_sync_seam_reports_result() {
    assert!(scampi_network::tailscale_down_sync_with(|_| (
        true,
        String::new()
    )));
    assert!(!scampi_network::tailscale_down_sync_with(|_| (
        false,
        "down failed".to_owned()
    )));
}

const REAL_TAILSCALE_STOPPED: &str = r#"{
  "BackendState": "Stopped",
  "TailscaleIPs": ["100.101.102.103", "fd7a:115c:a1e0::1"],
  "Self": {
    "HostName": "nodo",
    "DNSName": "nodo.tail1234.ts.net.",
    "TailscaleIPs": ["100.101.102.103", "fd7a:115c:a1e0::1"],
    "Online": false
  }
}"#;

#[test]
fn tailscale_real_stopped_output_keeps_ipv4() {
    assert_eq!(
        scampi_network::parse_tailscale_status(REAL_TAILSCALE_STOPPED),
        ("stopped".to_owned(), vec!["100.101.102.103".to_owned()])
    );
}

#[test]
fn tailscale_running_ipv6_only_returns_no_ipv4() {
    assert_eq!(
        scampi_network::parse_tailscale_status(
            r#"{"BackendState":"Running","Self":{"TailscaleIPs":["fd7a::1"]}}"#
        ),
        ("running".to_owned(), Vec::new())
    );
}

#[test]
fn tailscale_falls_back_to_top_level_ips() {
    assert_eq!(
        scampi_network::parse_tailscale_status(
            r#"{"BackendState":"Running","TailscaleIPs":["100.64.0.9"]}"#
        ),
        ("running".to_owned(), vec!["100.64.0.9".to_owned()])
    );
    assert_eq!(
        scampi_network::parse_tailscale_status(
            r#"{"BackendState":"Running","Self":{"TailscaleIPs":[]},"TailscaleIPs":["100.64.0.9"]}"#
        ),
        ("running".to_owned(), vec!["100.64.0.9".to_owned()])
    );
}

#[test]
fn tailscale_non_object_self_falls_back_to_top_level_ips() {
    assert_eq!(
        scampi_network::parse_tailscale_status(
            r#"{"BackendState":"Running","Self":"x","TailscaleIPs":["100.64.0.9"]}"#
        ),
        ("running".to_owned(), vec!["100.64.0.9".to_owned()])
    );
}

#[test]
fn tailscale_self_ips_win_over_top_level_ips() {
    assert_eq!(
        scampi_network::parse_tailscale_status(
            r#"{"BackendState":"Running","Self":{"TailscaleIPs":["100.64.0.1"]},"TailscaleIPs":["100.64.0.9"]}"#
        ),
        ("running".to_owned(), vec!["100.64.0.1".to_owned()])
    );
}

#[test]
fn tailscale_garbage_is_unknown() {
    for raw in ["nope", "[]", "", "{}"] {
        assert_eq!(
            scampi_network::parse_tailscale_status(raw),
            ("unknown".to_owned(), Vec::new()),
            "{raw}"
        );
    }
}

#[test]
fn tailscale_backend_state_wrapper_matches_status() {
    for (raw, expected) in [
        (r#"{"BackendState":"Running"}"#, "running"),
        (r#"{"BackendState":"Stopped"}"#, "stopped"),
        (r#"{"BackendState":"NeedsLogin"}"#, "needs_login"),
        (r#"{"BackendState":"NeedsMachineAuth"}"#, "needs_login"),
        ("not json", "unknown"),
        ("", "unknown"),
        (r#"["Running"]"#, "unknown"),
    ] {
        assert_eq!(scampi_network::parse_backend_state(raw), expected, "{raw}");
    }
}

#[test]
fn tailscale_operator_error_hints_cover_permission_variants() {
    for detail in [
        "access denied",
        "Permission denied",
        "must be root",
        "not an operator",
    ] {
        let (ok, message) =
            scampi_network::tailscale_set_with(true, |_| (false, detail.to_owned()));
        assert!(!ok, "{detail}");
        assert!(message.contains("operator"), "{detail}: {message}");
        assert!(message.contains(detail), "{detail}: {message}");
    }
}

#[test]
fn tailscale_generic_error_is_preserved_without_hint() {
    let (ok, message) = scampi_network::tailscale_set_with(true, |_| {
        (false, "Error: changing settings".to_owned())
    });
    assert!(!ok);
    assert_eq!(message, "Error: changing settings");
}

#[test]
fn tailscale_commands_never_receive_extra_flags() {
    let (_, up) = scampi_network::tailscale_set_with(true, |args| {
        assert_eq!(args, ["tailscale", "up"]);
        (true, String::new())
    });
    assert!(up.is_empty());
    assert!(scampi_network::tailscale_down_sync_with(|args| {
        assert_eq!(args, ["tailscale", "down"]);
        (true, String::new())
    }));
}

#[test]
fn tailscale_parse_cli_returns_first_ipv4() {
    assert_eq!(
        scampi_network::parse_cli_tailscale_status(REAL_TAILSCALE_STOPPED),
        ("stopped".to_owned(), Some("100.101.102.103".to_owned()))
    );
    assert_eq!(
        scampi_network::parse_cli_tailscale_status("nope"),
        ("unknown".to_owned(), None)
    );
}
