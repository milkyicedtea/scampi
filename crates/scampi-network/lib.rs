//! Local network state for the dashboard strip.

use std::env;
use std::net::UdpSocket;
use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};
use std::time::Duration;

use serde::{Deserialize, Serialize};
use serde_json::Value;
use tokio::process::Command;

const VPN_PREFIXES: &[&str] = &[
    "tun", "tap", "wg", "ppp", "ovpn", "proton", "nordlynx", "ipsec", "vti",
];
const TAILSCALE_PREFIX: &str = "tailscale";
/// `ip` answers in milliseconds; a hung one must not stall the caller for long.
const IP_COMMAND_TIMEOUT: Duration = Duration::from_secs(2);

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Iface {
    pub name: String,
    pub ip: String,
    pub prefixlen: Option<u8>,
    pub gateway: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct NetInfo {
    pub lan: Option<Iface>,
    pub vpn: Option<Iface>,
    pub default_dev: Option<String>,
    pub via_vpn: bool,
    pub detailed: bool,
}

impl NetInfo {
    pub fn fallback() -> Self {
        Self::fallback_with(default_local_ip())
    }

    pub fn fallback_with(ip: Option<String>) -> Self {
        Self {
            lan: ip.map(|ip| Iface {
                name: String::new(),
                ip,
                prefixlen: None,
                gateway: None,
            }),
            vpn: None,
            default_dev: None,
            via_vpn: false,
            detailed: false,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum NetPlatform {
    Linux,
    Windows,
    Macos,
    Other,
}

/// Pure platform/output seam used by collectors and tests.
pub fn collect_netinfo_from(
    platform: NetPlatform,
    addr_json: Option<&str>,
    route_json: Option<&str>,
    fallback_ip: Option<String>,
) -> NetInfo {
    match (platform, addr_json, route_json) {
        (NetPlatform::Linux, Some(addr), Some(route)) => {
            build_netinfo(parse_ip_addr(addr), parse_default_routes(route))
        }
        _ => NetInfo::fallback_with(fallback_ip),
    }
}

pub fn is_vpn_iface(name: &str) -> bool {
    VPN_PREFIXES.iter().any(|prefix| name.starts_with(prefix))
}

pub fn is_tailscale_iface(name: &str) -> bool {
    name.starts_with(TAILSCALE_PREFIX)
}

pub fn parse_ip_addr(json_text: &str) -> Vec<Iface> {
    let Ok(value) = serde_json::from_str::<Value>(json_text) else {
        return Vec::new();
    };
    let Some(items) = value.as_array() else {
        return Vec::new();
    };
    let mut result = Vec::new();
    for item in items {
        let Some(object) = item.as_object() else {
            continue;
        };
        let name = object.get("ifname").and_then(|v| v.as_str()).unwrap_or("");
        let flags = object.get("flags").and_then(|v| v.as_array());
        let up = flags.is_some_and(|flags| {
            flags
                .iter()
                .any(|flag| flag.as_str().is_some_and(|value| value == "UP"))
        });
        if name.is_empty()
            || name == "lo"
            || object.get("link_type").and_then(|v| v.as_str()) == Some("loopback")
            || !up
        {
            continue;
        }
        let Some(addresses) = object.get("addr_info").and_then(|v| v.as_array()) else {
            continue;
        };
        let mut ipv4: Vec<&serde_json::Map<String, Value>> = addresses
            .iter()
            .filter_map(|address| address.as_object())
            .filter(|address| {
                address.get("family").and_then(|v| v.as_str()) == Some("inet")
                    && address
                        .get("scope")
                        .and_then(|v| v.as_str())
                        .unwrap_or("global")
                        == "global"
                    && address.get("local").and_then(|v| v.as_str()).is_some()
            })
            .collect();
        ipv4.sort_by_key(|address| {
            address
                .get("secondary")
                .and_then(|v| v.as_bool())
                .unwrap_or(false)
        });
        if let Some(address) = ipv4.first() {
            result.push(Iface {
                name: name.to_owned(),
                ip: address
                    .get("local")
                    .and_then(|v| v.as_str())
                    .unwrap_or("")
                    .to_owned(),
                prefixlen: address
                    .get("prefixlen")
                    .and_then(|v| v.as_u64())
                    .map(|value| value as u8),
                gateway: None,
            });
        }
    }
    result
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DefaultRoute {
    pub dev: String,
    pub gateway: Option<String>,
    pub metric: i64,
}

pub fn parse_default_routes(json_text: &str) -> Vec<DefaultRoute> {
    let Ok(value) = serde_json::from_str::<Value>(json_text) else {
        return Vec::new();
    };
    let Some(items) = value.as_array() else {
        return Vec::new();
    };
    let mut routes: Vec<DefaultRoute> = items
        .iter()
        .filter_map(|item| item.as_object())
        .filter_map(|object| {
            let dev = object.get("dev").and_then(|v| v.as_str())?.to_owned();
            Some(DefaultRoute {
                dev,
                gateway: object
                    .get("gateway")
                    .and_then(|v| v.as_str())
                    .map(str::to_owned),
                metric: object.get("metric").and_then(|v| v.as_i64()).unwrap_or(0),
            })
        })
        .collect();
    routes.sort_by_key(|route| route.metric);
    routes
}

pub fn build_netinfo(ifaces: Vec<Iface>, routes: Vec<DefaultRoute>) -> NetInfo {
    let mut gateways = std::collections::HashMap::new();
    for route in &routes {
        gateways
            .entry(route.dev.clone())
            .or_insert(route.gateway.clone());
    }
    let default_dev = routes.first().map(|route| route.dev.clone());

    let mut lan_candidates: Vec<&Iface> = ifaces
        .iter()
        .filter(|iface| !is_vpn_iface(&iface.name) && !is_tailscale_iface(&iface.name))
        .collect();
    lan_candidates.sort_by_key(|iface| (!gateways.contains_key(&iface.name), iface.name.clone()));
    let lan = lan_candidates.first().map(|iface| Iface {
        gateway: gateways.get(&iface.name).cloned().flatten(),
        ..(*iface).clone()
    });
    let vpn = ifaces
        .iter()
        .find(|iface| is_vpn_iface(&iface.name))
        .map(|iface| Iface {
            gateway: gateways.get(&iface.name).cloned().flatten(),
            ..iface.clone()
        });
    NetInfo {
        lan,
        vpn,
        via_vpn: default_dev.as_deref().is_some_and(is_vpn_iface),
        default_dev,
        detailed: true,
    }
}

pub fn default_local_ip() -> Option<String> {
    let socket = UdpSocket::bind("0.0.0.0:0").ok()?;
    socket.connect("1.1.1.1:53").ok()?;
    socket
        .local_addr()
        .ok()
        .map(|address| address.ip().to_string())
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct TailscaleStatus {
    pub available: bool,
    pub state: String,
    pub ip: Option<String>,
}

impl TailscaleStatus {
    fn unavailable() -> Self {
        Self {
            available: false,
            state: "unknown".to_owned(),
            ip: None,
        }
    }
}

pub fn map_backend_state_name(state: Option<&str>) -> &'static str {
    match state {
        Some("Running") => "running",
        Some("Stopped") => "stopped",
        Some("NeedsLogin" | "NeedsMachineAuth") => "needs_login",
        _ => "unknown",
    }
}

#[derive(Debug, Deserialize)]
struct CliTailscaleStatus {
    #[serde(rename = "BackendState")]
    backend_state: Option<String>,
    #[serde(rename = "TailscaleIPs")]
    tailscale_ips: Option<Value>,
    #[serde(rename = "Self")]
    self_node: Option<Value>,
}

fn tailscale_ips(value: Option<&Value>) -> Vec<String> {
    value
        .and_then(Value::as_array)
        .map(|items| {
            items
                .iter()
                .filter_map(Value::as_str)
                .map(str::to_owned)
                .collect()
        })
        .unwrap_or_default()
}

/// Parse `tailscale status --json` into the UI state and this node's IPv4
/// addresses.
///
/// The node IPs are present even when the backend is stopped. `Self` can be a
/// non-object on some CLI versions; in that case the top-level list is used.
pub fn parse_tailscale_status(stdout: &str) -> (String, Vec<String>) {
    let Ok(status) = serde_json::from_str::<CliTailscaleStatus>(stdout) else {
        return ("unknown".to_owned(), Vec::new());
    };
    let state = map_backend_state_name(status.backend_state.as_deref()).to_owned();
    let self_ips = tailscale_ips(
        status
            .self_node
            .as_ref()
            .and_then(|node| node.as_object())
            .and_then(|node| node.get("TailscaleIPs")),
    );
    let ips = if self_ips.is_empty() {
        tailscale_ips(status.tailscale_ips.as_ref())
    } else {
        self_ips
    };
    (
        state,
        ips.into_iter()
            .filter(|ip| !ip.is_empty() && !ip.contains(':'))
            .collect(),
    )
}

pub fn parse_backend_state(stdout: &str) -> String {
    parse_tailscale_status(stdout).0
}

pub fn parse_cli_tailscale_status(stdout: &str) -> (String, Option<String>) {
    let (state, ips) = parse_tailscale_status(stdout);
    (state, ips.into_iter().next())
}

#[cfg(unix)]
fn tailscale_socket_path() -> Option<PathBuf> {
    [
        "/var/run/tailscale/tailscaled.sock",
        "/run/tailscale/tailscaled.sock",
    ]
    .iter()
    .map(PathBuf::from)
    .find(|path| path.exists())
}

#[cfg(unix)]
async fn localapi_tailscale_status(path: &Path) -> Option<TailscaleStatus> {
    let api = tailscale_localapi::LocalApi::new_with_socket_path(path);
    let status = tokio::time::timeout(Duration::from_secs(5), api.status())
        .await
        .ok()
        .and_then(Result::ok)?;
    let state = match &status.backend_state {
        tailscale_localapi::BackendState::Running => "running",
        tailscale_localapi::BackendState::Stopped => "stopped",
        tailscale_localapi::BackendState::NeedsLogin
        | tailscale_localapi::BackendState::NeedsMachineAuth => "needs_login",
        _ => "unknown",
    };
    let ip = status
        .tailscale_ips
        .iter()
        .find(|ip| ip.is_ipv4())
        .or_else(|| {
            status
                .self_status
                .tailscale_ips
                .iter()
                .find(|ip| ip.is_ipv4())
        })
        .map(ToString::to_string);
    Some(TailscaleStatus {
        available: true,
        state: state.to_owned(),
        ip,
    })
}

fn command_in_path(name: &str) -> bool {
    let Some(paths) = env::var_os("PATH") else {
        return false;
    };
    env::split_paths(&paths).any(|directory| directory.join(name).is_file())
}

async fn run_command_with_timeout(command: &mut Command, timeout: Duration) -> Option<Output> {
    command
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .kill_on_drop(true);
    // CREATE_NO_WINDOW: Scampi has no console to share, so Windows would open
    // one for every command.
    #[cfg(windows)]
    command.creation_flags(0x0800_0000);
    let child = command.spawn().ok()?;
    // Dropping the future drops the child, which `kill_on_drop` reaps.
    match tokio::time::timeout(timeout, child.wait_with_output()).await {
        Ok(Ok(output)) => Some(output),
        _ => None,
    }
}

async fn cli_tailscale_status() -> Option<TailscaleStatus> {
    let mut command = Command::new("tailscale");
    command.args(["status", "--json"]);
    let output = run_command_with_timeout(&mut command, Duration::from_secs(5)).await?;
    // The CLI can exit non-zero while the backend is stopped and still print JSON.
    let (state, ip) = parse_cli_tailscale_status(&String::from_utf8_lossy(&output.stdout));
    Some(TailscaleStatus {
        available: true,
        state,
        ip,
    })
}

pub async fn tailscale_status() -> TailscaleStatus {
    #[cfg(unix)]
    let socket = tailscale_socket_path();
    #[cfg(unix)]
    if let Some(path) = socket.as_deref()
        && let Some(status) = localapi_tailscale_status(path).await
    {
        return status;
    }

    if let Some(status) = cli_tailscale_status().await {
        return status;
    }

    #[cfg(unix)]
    let available = socket.is_some() || command_in_path("tailscale");
    #[cfg(not(unix))]
    let available = command_in_path("tailscale");
    let mut status = TailscaleStatus::unavailable();
    status.available = available;
    status
}

async fn run_tailscale_cli(command: &[&str]) -> (bool, String) {
    run_tailscale_cli_timeout(command, Duration::from_secs(120)).await
}

async fn run_tailscale_cli_timeout(command: &[&str], timeout: Duration) -> (bool, String) {
    let Some(program) = command.first() else {
        return (false, "comando Tailscale mancante".to_owned());
    };
    let mut process = Command::new(program);
    process.args(&command[1..]);
    match run_command_with_timeout(&mut process, timeout).await {
        Some(output) if output.status.success() => (true, String::new()),
        Some(output) => {
            let stderr = String::from_utf8_lossy(&output.stderr);
            let stdout = String::from_utf8_lossy(&output.stdout);
            let detail = if stderr.trim().is_empty() {
                stdout.trim()
            } else {
                stderr.trim()
            };
            (
                false,
                detail
                    .lines()
                    .last()
                    .filter(|line| !line.trim().is_empty())
                    .map(|line| line.trim().to_owned())
                    .unwrap_or_else(|| format!("exit {}", output.status)),
            )
        }
        None => (false, "timeout comando Tailscale".to_owned()),
    }
}

/// Activate or deactivate the system Tailscale daemon.
///
/// Runs as the current user. This requires the one-time
/// `sudo tailscale set --operator=$USER` setup, or a Tailscale installation that
/// already grants the invoking user operator access.
pub async fn tailscale_set(up: bool) -> (bool, String) {
    let action = if up { "up" } else { "down" };
    let (ok, detail) = run_tailscale_cli(&["tailscale", action]).await;
    classify_tailscale_result(ok, detail)
}

/// Testable Tailscale action runner.
pub fn tailscale_set_with<F>(up: bool, run: F) -> (bool, String)
where
    F: FnOnce(&[&str]) -> (bool, String),
{
    let action = if up { "up" } else { "down" };
    let (ok, detail) = run(&["tailscale", action]);
    classify_tailscale_result(ok, detail)
}

fn classify_tailscale_result(ok: bool, detail: String) -> (bool, String) {
    if ok {
        return (true, String::new());
    }
    let lower = detail.to_ascii_lowercase();
    if lower.contains("access denied")
        || lower.contains("permission denied")
        || lower.contains("must be root")
        || lower.contains("operator")
    {
        return (
            false,
            format!("{detail} (una tantum: `sudo tailscale set --operator=$USER`)"),
        );
    }
    (false, detail)
}

/// Non-interactive `tailscale down` for application shutdown.
///
/// Uses a shorter timeout than interactive up/down so closing the app cannot
/// block for two minutes on a stuck daemon.
pub async fn tailscale_down() -> bool {
    run_tailscale_cli_timeout(&["tailscale", "down"], Duration::from_secs(8))
        .await
        .0
}

pub fn tailscale_down_sync() -> bool {
    let Ok(runtime) = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    else {
        return false;
    };
    runtime.block_on(tailscale_down())
}

pub fn tailscale_down_sync_with<F>(run: F) -> bool
where
    F: FnOnce(&[&str]) -> (bool, String),
{
    run(&["tailscale", "down"]).0
}

#[cfg(target_os = "windows")]
async fn collect_windows_netinfo() -> Option<NetInfo> {
    let script = "Get-NetIPConfiguration | Select-Object InterfaceAlias,@{n='IPv4';e={$_.IPv4Address.IPAddress}},@{n='Gateway';e={$_.IPv4DefaultGateway.NextHop}} | ConvertTo-Json -Compress";
    let output = run_command_with_timeout(
        Command::new("powershell").args(["-NoProfile", "-NonInteractive", "-Command", script]),
        Duration::from_secs(10),
    )
    .await?;
    if !output.status.success() {
        return None;
    }
    parse_windows_netinfo(&String::from_utf8_lossy(&output.stdout))
}

#[cfg(target_os = "windows")]
fn parse_windows_netinfo(json_text: &str) -> Option<NetInfo> {
    let value = serde_json::from_str::<serde_json::Value>(json_text).ok()?;
    let entries: Vec<&serde_json::Value> = match &value {
        serde_json::Value::Array(items) => items.iter().collect(),
        serde_json::Value::Object(_) => vec![&value],
        _ => return None,
    };
    let mut ifaces = Vec::new();
    let mut routes = Vec::new();
    for entry in entries {
        let Some(object) = entry.as_object() else {
            continue;
        };
        let name = object
            .get("InterfaceAlias")
            .and_then(|value| value.as_str())
            .unwrap_or("");
        let address = object
            .get("IPv4")
            .and_then(|value| value.as_str())
            .or_else(|| {
                object
                    .get("IPv4")
                    .and_then(|value| value.as_array())
                    .and_then(|values| values.first())
                    .and_then(|value| value.as_str())
            })
            .unwrap_or("");
        if name.is_empty() || address.is_empty() {
            continue;
        }
        ifaces.push(Iface {
            name: name.to_owned(),
            ip: address.to_owned(),
            prefixlen: None,
            gateway: None,
        });
        if let Some(gateway) = object.get("Gateway").and_then(|value| value.as_str()) {
            if !gateway.is_empty() {
                routes.push(DefaultRoute {
                    dev: name.to_owned(),
                    gateway: Some(gateway.to_owned()),
                    metric: 0,
                });
            }
        }
    }
    if ifaces.is_empty() {
        None
    } else {
        Some(build_netinfo(ifaces, routes))
    }
}

#[cfg(target_os = "macos")]
async fn collect_macos_netinfo() -> Option<NetInfo> {
    let route = Command::new("route")
        .args(["-n", "get", "default"])
        .kill_on_drop(true)
        .output()
        .await
        .ok()?;
    let ifconfig = Command::new("ifconfig")
        .kill_on_drop(true)
        .output()
        .await
        .ok()?;
    if !route.status.success() || !ifconfig.status.success() {
        return None;
    }
    let route_text = String::from_utf8_lossy(&route.stdout);
    let mut ifaces = parse_ifconfig(&String::from_utf8_lossy(&ifconfig.stdout));
    let mut routes = Vec::new();
    let mut interface = None;
    let mut gateway = None;
    for line in route_text.lines() {
        let line = line.trim();
        match line.split_once(':') {
            Some(("interface", value)) => interface = Some(value.trim().to_owned()),
            Some(("gateway", value)) => gateway = Some(value.trim().to_owned()),
            _ => {}
        }
    }
    if let Some(dev) = interface {
        if let Some(iface) = ifaces.iter_mut().find(|iface| iface.name == dev) {
            iface.gateway = gateway.clone();
        }
        routes.push(DefaultRoute {
            dev,
            gateway,
            metric: 0,
        });
    }
    if ifaces.is_empty() {
        None
    } else {
        Some(build_netinfo(ifaces, routes))
    }
}

#[cfg(target_os = "macos")]
fn parse_ifconfig(text: &str) -> Vec<Iface> {
    let mut result = Vec::new();
    let mut current: Option<Iface> = None;
    for line in text.lines() {
        if !line.starts_with(' ') && !line.starts_with('\t') {
            if let Some(iface) = current.take() {
                result.push(iface);
            }
            let name = line.split(':').next().unwrap_or("");
            if !name.is_empty() && name != "lo0" {
                current = Some(Iface {
                    name: name.to_owned(),
                    ip: String::new(),
                    prefixlen: None,
                    gateway: None,
                });
            }
            continue;
        }
        let trimmed = line.trim();
        if let Some(iface) = current.as_mut() {
            if iface.ip.is_empty() {
                if let Some(value) = trimmed.strip_prefix("inet ") {
                    if let Some(address) = value.split_whitespace().next() {
                        iface.ip = address.to_owned();
                    }
                }
            }
        }
    }
    if let Some(iface) = current {
        result.push(iface);
    }
    result.retain(|iface| !iface.ip.is_empty());
    result
}

pub async fn collect_netinfo() -> NetInfo {
    #[cfg(target_os = "linux")]
    {
        let addr =
            run_command_with_timeout(Command::new("ip").args(["-j", "addr"]), IP_COMMAND_TIMEOUT)
                .await;
        let route = run_command_with_timeout(
            Command::new("ip").args(["-j", "route", "show", "default"]),
            IP_COMMAND_TIMEOUT,
        )
        .await;
        let addr_json = addr
            .filter(|output| output.status.success())
            .map(|output| String::from_utf8_lossy(&output.stdout).into_owned());
        let route_json = route.map(|output| String::from_utf8_lossy(&output.stdout).into_owned());
        collect_netinfo_from(
            NetPlatform::Linux,
            addr_json.as_deref(),
            route_json.as_deref(),
            default_local_ip(),
        )
    }
    #[cfg(target_os = "windows")]
    {
        if let Some(info) = collect_windows_netinfo().await {
            return info;
        }
        NetInfo::fallback()
    }
    #[cfg(target_os = "macos")]
    {
        if let Some(info) = collect_macos_netinfo().await {
            return info;
        }
        NetInfo::fallback()
    }
    #[cfg(not(any(target_os = "linux", target_os = "windows", target_os = "macos")))]
    {
        NetInfo::fallback()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_realistic_ip_json() {
        let json = r#"[
            {"ifname":"lo","flags":["LOOPBACK","UP"],"link_type":"loopback","addr_info":[]},
            {"ifname":"enp1s0","flags":["BROADCAST","UP"],"addr_info":[
                {"family":"inet","local":"192.168.1.20","prefixlen":24,"scope":"global"},
                {"family":"inet","local":"192.168.1.21","prefixlen":24,"scope":"global","secondary":true}
            ]},
            {"ifname":"tun0","flags":["POINTOPOINT","UP"],"addr_info":[
                {"family":"inet","local":"10.8.0.2","prefixlen":24,"scope":"global"}
            ]}
        ]"#;
        let ifaces = parse_ip_addr(json);
        assert_eq!(ifaces.len(), 2);
        assert_eq!(ifaces[0].name, "enp1s0");
        assert_eq!(ifaces[0].ip, "192.168.1.20");
        assert_eq!(ifaces[1].name, "tun0");
    }

    #[test]
    fn parses_tailscale_cli_status_and_ips() {
        let running = r#"{
            "BackendState": "Running",
            "TailscaleIPs": ["100.101.102.103", "fd7a:115c:a1e0::1"],
            "Self": {"TailscaleIPs": ["100.64.0.9", "fd7a::1"]}
        }"#;
        assert_eq!(
            parse_cli_tailscale_status(running),
            ("running".to_owned(), Some("100.64.0.9".to_owned()))
        );

        let stopped = r#"{
            "BackendState": "Stopped",
            "TailscaleIPs": ["100.101.102.103"]
        }"#;
        assert_eq!(
            parse_cli_tailscale_status(stopped),
            ("stopped".to_owned(), Some("100.101.102.103".to_owned()))
        );

        assert_eq!(
            parse_cli_tailscale_status("not json"),
            ("unknown".to_owned(), None)
        );
        assert_eq!(map_backend_state_name(Some("NeedsLogin")), "needs_login");
        assert_eq!(
            map_backend_state_name(Some("NeedsMachineAuth")),
            "needs_login"
        );
        assert_eq!(map_backend_state_name(Some("Starting")), "unknown");
    }

    #[test]
    fn builds_lan_and_vpn_with_metrics() {
        let ifaces = vec![
            Iface {
                name: "enp1s0".into(),
                ip: "192.168.1.20".into(),
                prefixlen: Some(24),
                gateway: None,
            },
            Iface {
                name: "tun0".into(),
                ip: "10.8.0.2".into(),
                prefixlen: Some(24),
                gateway: None,
            },
        ];
        let routes = vec![
            DefaultRoute {
                dev: "tun0".into(),
                gateway: Some("10.8.0.1".into()),
                metric: 50,
            },
            DefaultRoute {
                dev: "enp1s0".into(),
                gateway: Some("192.168.1.1".into()),
                metric: 100,
            },
        ];
        let info = build_netinfo(ifaces, routes);
        assert_eq!(info.lan.unwrap().gateway.as_deref(), Some("192.168.1.1"));
        assert_eq!(info.vpn.unwrap().name, "tun0");
        assert!(info.via_vpn);
    }

    #[cfg(unix)]
    #[tokio::test]
    async fn hung_command_is_killed_at_the_timeout() {
        let started = std::time::Instant::now();
        let output = run_command_with_timeout(
            Command::new("sh").args(["-c", "exec sleep 5"]),
            Duration::from_millis(200),
        )
        .await;
        assert!(output.is_none());
        assert!(started.elapsed() < Duration::from_secs(2));
    }

    #[cfg(unix)]
    #[tokio::test]
    async fn fast_command_returns_its_output() {
        let output = run_command_with_timeout(
            Command::new("sh").args(["-c", "printf ok"]),
            Duration::from_secs(2),
        )
        .await
        .unwrap();
        assert!(output.status.success());
        assert_eq!(output.stdout, b"ok");
    }
}
