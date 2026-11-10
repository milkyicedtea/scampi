//! RDP sessions through an external client.
//!
//! Linux uses `xfreerdp`. Windows prefers `wfreerdp` when present and falls
//! back to `mstsc` with a UTF-16LE `.rdp` file whose password field is a DPAPI
//! blob (`password 51:b:`). FreeRDP passwords are passed through a 0600 args
//! file, never through the process command line.

use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use scampi_core::paths::AppPaths;

static ARGS_COUNTER: AtomicU64 = AtomicU64::new(0);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RdpBackend {
    FreeRdp,
    Mstsc,
}

impl RdpBackend {
    pub fn label(self) -> &'static str {
        match self {
            Self::FreeRdp => "FreeRDP",
            Self::Mstsc => "mstsc",
        }
    }
}

pub struct RdpConfig {
    pub host: String,
    pub port: u16,
    pub username: String,
    pub password: Option<String>,
    pub domain: Option<String>,
    pub width: Option<u32>,
    pub height: Option<u32>,
    pub fullscreen: bool,
    pub network: String,
    pub cert_ignore: bool,
    pub security: String,
}

pub struct RdpSession {
    child: Child,
    log_path: PathBuf,
    log_offset: u64,
    args_file: Option<PathBuf>,
    rdp_file: Option<PathBuf>,
    clipboard_bridge: Option<Child>,
    #[cfg_attr(not(target_os = "linux"), allow(dead_code))]
    host: String,
    backend: RdpBackend,
    exit_code: Option<i32>,
}

impl RdpSession {
    pub fn start(config: RdpConfig) -> std::result::Result<Self, String> {
        validate(&config)?;
        let log_dir = AppPaths::discover()
            .map_err(|error| error.to_string())?
            .log_dir;
        fs::create_dir_all(&log_dir).map_err(|error| error.to_string())?;
        let log_path = log_dir.join(format!(
            "rdp_{}_{}.log",
            safe_log_name(&config.host),
            config.port
        ));
        let log_offset = fs::metadata(&log_path).map(|m| m.len()).unwrap_or(0);
        let log = OpenOptions::new()
            .create(true)
            .append(true)
            .open(&log_path)
            .map_err(|error| error.to_string())?;
        let log_err = log.try_clone().map_err(|error| error.to_string())?;
        set_file_mode(&log_path);

        let (mut command, args_file, rdp_file, backend) = prepare_command(&config)?;
        command
            .stdout(Stdio::from(log))
            .stderr(Stdio::from(log_err));
        configure_environment(&mut command);

        let child = command
            .spawn()
            .map_err(|error| format!("impossibile avviare {} per RDP: {error}", backend.label()))?;
        if let Some(path) = &args_file {
            schedule_cleanup(path.clone());
        }
        if let Some(path) = &rdp_file {
            schedule_cleanup(path.clone());
        }
        let clipboard_bridge = start_clipboard_bridge();

        Ok(Self {
            child,
            log_path,
            log_offset,
            args_file,
            rdp_file,
            clipboard_bridge,
            host: config.host,
            backend,
            exit_code: None,
        })
    }

    pub fn backend(&self) -> RdpBackend {
        self.backend
    }

    pub fn is_running(&mut self) -> bool {
        if self.exit_code.is_some() {
            return false;
        }
        match self.child.try_wait() {
            Ok(Some(status)) => {
                self.exit_code = status.code();
                false
            }
            Ok(None) => true,
            Err(_) => false,
        }
    }

    pub fn exit_code(&mut self) -> Option<i32> {
        if self.exit_code.is_none() && self.is_running() {
            return None;
        }
        self.exit_code
    }

    pub fn log_tail(&self, max_lines: usize) -> String {
        read_log_tail(&self.log_path, self.log_offset, max_lines)
    }

    /// Toggle the external FreeRDP window between fullscreen and windowed.
    ///
    /// Linux uses `wmctrl`, falling back to `xdotool`. `mstsc` has no
    /// equivalent runtime toggle, so Windows returns `false`.
    pub fn toggle_fullscreen(&self) -> bool {
        #[cfg(target_os = "linux")]
        {
            toggle_x11_fullscreen(&self.host)
        }
        #[cfg(not(target_os = "linux"))]
        {
            false
        }
    }

    pub fn stop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        self.stop_helpers();
        self.exit_code = Some(-1);
        self.cleanup_files();
    }

    fn stop_helpers(&mut self) {
        if let Some(mut bridge) = self.clipboard_bridge.take() {
            let _ = bridge.kill();
            let _ = bridge.wait();
        }
    }

    fn cleanup_files(&mut self) {
        if let Some(path) = self.args_file.take() {
            let _ = fs::remove_file(path);
        }
        if let Some(path) = self.rdp_file.take() {
            let _ = fs::remove_file(path);
        }
    }
}

impl Drop for RdpSession {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        self.stop_helpers();
        self.cleanup_files();
    }
}

pub fn validate(config: &RdpConfig) -> std::result::Result<(), String> {
    if config.host.trim().is_empty() {
        return Err("Host RDP mancante".to_owned());
    }
    for (name, value) in [
        ("host", Some(config.host.as_str())),
        ("username", Some(config.username.as_str())),
        ("domain", config.domain.as_deref()),
        ("password", config.password.as_deref()),
    ] {
        if let Some(value) = value {
            if value.contains('\r') || value.contains('\n') || value.contains('\0') {
                return Err(format!("Il campo {name} contiene caratteri di controllo"));
            }
        }
    }
    if !(1..=65535).contains(&config.port) {
        return Err("Porta RDP fuori range".to_owned());
    }
    if !config.network.is_empty()
        && !["auto", "lan", "wan", "modem"].contains(&config.network.as_str())
    {
        return Err("Valore rdp_network non riconosciuto".to_owned());
    }
    if !config.security.is_empty()
        && !["nla", "tls", "rdp", "any"].contains(&config.security.as_str())
    {
        return Err("Valore rdp_security non riconosciuto".to_owned());
    }
    Ok(())
}

#[cfg(not(windows))]
fn prepare_command(
    config: &RdpConfig,
) -> std::result::Result<(Command, Option<PathBuf>, Option<PathBuf>, RdpBackend), String> {
    let binary = find_free_rdp()
        .ok_or_else(|| "xfreerdp non trovato: installa il pacchetto freerdp".to_owned())?;
    let args = build_args(config);
    let args_file = write_args_file(&args)?;
    let mut command = Command::new(binary);
    command.arg(format!("/args-from:file:{}", args_file.display()));
    Ok((command, Some(args_file), None, RdpBackend::FreeRdp))
}

#[cfg(windows)]
fn prepare_command(
    config: &RdpConfig,
) -> std::result::Result<(Command, Option<PathBuf>, Option<PathBuf>, RdpBackend), String> {
    if let Some(binary) = find_free_rdp() {
        let args = build_args(config);
        let args_file = write_args_file(&args)?;
        let mut command = Command::new(binary);
        command.arg(format!("/args-from:file:{}", args_file.display()));
        return Ok((command, Some(args_file), None, RdpBackend::FreeRdp));
    }

    let rdp_file = write_mstsc_file(config)?;
    let mut command = Command::new("mstsc.exe");
    command.arg(&rdp_file);
    Ok((command, None, Some(rdp_file), RdpBackend::Mstsc))
}

fn configure_environment(command: &mut Command) {
    #[cfg(unix)]
    {
        command
            .env("LIBVA_DRIVERS_PATH", "/nonexistent_vaapi_drivers")
            .env("LIBVA_DRIVER_NAME", "none")
            .env("LIBVA_DRI3_DISABLE", "1");
        if std::env::var_os("DISPLAY").is_none() {
            command.env("DISPLAY", ":0");
        }
    }
    #[cfg(not(unix))]
    {
        let _ = command;
    }
}

fn build_args(config: &RdpConfig) -> Vec<String> {
    let mut args = vec![format!("/v:{}:{}", config.host, config.port)];
    if !config.username.is_empty() {
        args.push(format!("/u:{}", config.username));
    }
    if let Some(password) = &config.password {
        args.push(format!("/p:{password}"));
    }
    args.push(format!("/d:{}", config.domain.as_deref().unwrap_or(".")));
    if config.fullscreen {
        args.push("/f".to_owned());
    } else {
        args.push(format!("/w:{}", config.width.unwrap_or(1280)));
        args.push(format!("/h:{}", config.height.unwrap_or(720)));
    }
    if config.security != "any" {
        args.push(format!("/sec:{}", config.security));
    }
    if ["nla", "any", "tls"].contains(&config.security.as_str()) {
        args.push("/auth-pkg-list:!kerberos".to_owned());
    }
    args.push(if config.cert_ignore {
        "/cert:ignore".to_owned()
    } else {
        "/cert:tofu".to_owned()
    });
    args.push(format!("/network:{}", config.network));
    if config.network == "lan" {
        args.push("/bpp:32".to_owned());
        args.push("+rfx".to_owned());
    } else {
        args.push("/bpp:16".to_owned());
        args.push("/compression".to_owned());
        args.push("/compression-level:2".to_owned());
    }
    args.push("/dynamic-resolution".to_owned());
    args.push("-wallpaper".to_owned());
    args.push("-themes".to_owned());
    args.push("-fonts".to_owned());
    args.push("+clipboard".to_owned());
    args.push("/log-level:INFO".to_owned());
    args
}

fn find_free_rdp() -> Option<String> {
    #[cfg(windows)]
    let names = ["wfreerdp3", "wfreerdp", "xfreerdp3", "xfreerdp"];
    #[cfg(not(windows))]
    let names = ["xfreerdp3", "xfreerdp"];
    names.iter().find_map(|name| which(name))
}

fn which(name: &str) -> Option<String> {
    let path = std::env::var_os("PATH")?;
    for dir in std::env::split_paths(&path) {
        let candidate = dir.join(name);
        if candidate.is_file() {
            return Some(candidate.display().to_string());
        }
        #[cfg(windows)]
        {
            let candidate = dir.join(format!("{name}.exe"));
            if candidate.is_file() {
                return Some(candidate.display().to_string());
            }
        }
    }
    None
}

fn write_args_file(args: &[String]) -> std::result::Result<PathBuf, String> {
    let mut content = args.join("\n");
    content.push('\n');
    write_temp_file("args", content.as_bytes())
}

#[cfg(windows)]
fn write_mstsc_file(config: &RdpConfig) -> std::result::Result<PathBuf, String> {
    let password_hex = match config.password.as_deref() {
        Some(password) if !password.is_empty() => Some(dpapi::protect_password(password)?),
        _ => None,
    };
    let content = build_mstsc_content(config, password_hex.as_deref());
    let mut bytes = vec![0xFF, 0xFE];
    for unit in content.encode_utf16() {
        bytes.extend_from_slice(&unit.to_le_bytes());
    }
    write_temp_file("rdp", &bytes)
}

/// Build the textual `.rdp` payload before UTF-16LE encoding.
pub fn build_mstsc_content(config: &RdpConfig, password_hex: Option<&str>) -> String {
    let mut lines = Vec::new();
    lines.push(format!(
        "screen mode id:i:{}",
        if config.fullscreen { 2 } else { 1 }
    ));
    lines.push("use multimon:i:0".to_owned());
    if !config.fullscreen {
        lines.push(format!("desktopwidth:i:{}", config.width.unwrap_or(1280)));
        lines.push(format!("desktopheight:i:{}", config.height.unwrap_or(720)));
    }
    lines.push("session bpp:i:32".to_owned());
    lines.push(format!("full address:s:{}:{}", config.host, config.port));
    if !config.username.is_empty() {
        lines.push(format!("username:s:{}", config.username));
    }
    if let Some(domain) = config.domain.as_deref() {
        if !domain.is_empty() && domain != "." {
            lines.push(format!("domain:s:{domain}"));
        }
    }
    if let Some(password_hex) = password_hex {
        lines.push(format!("password 51:b:{password_hex}"));
    }
    lines.push(format!(
        "prompt for credentials:i:{}",
        if password_hex.is_some() { 0 } else { 1 }
    ));
    lines.push("promptcredentialonce:i:0".to_owned());
    let ignore_certificate = config.cert_ignore || config.security == "rdp";
    lines.push(format!(
        "authentication level:i:{}",
        if ignore_certificate { 0 } else { 2 }
    ));
    lines.push(format!(
        "enablecredsspsupport:i:{}",
        if matches!(config.security.as_str(), "nla" | "any") {
            1
        } else {
            0
        }
    ));
    lines.push(format!(
        "negotiate security layer:i:{}",
        if config.security == "rdp" { 0 } else { 1 }
    ));
    lines.push("autoreconnection enabled:i:1".to_owned());
    lines.push("bandwidthautodetect:i:1".to_owned());
    lines.push(format!(
        "networkautodetect:i:{}",
        if config.network == "auto" { 1 } else { 0 }
    ));
    let connection_type = match config.network.as_str() {
        "modem" => 1,
        "wan" => 2,
        "lan" => 6,
        _ => 0,
    };
    lines.push(format!("connection type:i:{connection_type}"));
    lines.push("redirectclipboard:i:1".to_owned());
    lines.push("audiomode:i:0".to_owned());
    lines.push("disable wallpaper:i:1".to_owned());
    lines.push("disable full window drag:i:1".to_owned());
    lines.push("disable menu anims:i:1".to_owned());
    lines.push("disable themes:i:1".to_owned());
    lines.push("allow font smoothing:i:0".to_owned());
    lines.push("bitmapcachepersistenable:i:1".to_owned());
    lines.join("\r\n") + "\r\n"
}

fn write_temp_file(extension: &str, bytes: &[u8]) -> std::result::Result<PathBuf, String> {
    let dir = if cfg!(unix) && Path::new("/dev/shm").is_dir() {
        PathBuf::from("/dev/shm")
    } else {
        std::env::temp_dir()
    };
    for _ in 0..20 {
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let count = ARGS_COUNTER.fetch_add(1, Ordering::Relaxed);
        let path = dir.join(format!(
            "scampi-rdp-{}-{stamp}-{count}.{extension}",
            std::process::id()
        ));
        match OpenOptions::new().write(true).create_new(true).open(&path) {
            Ok(mut file) => {
                set_file_mode(&path);
                file.write_all(bytes).map_err(|error| error.to_string())?;
                return Ok(path);
            }
            Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(error) => return Err(error.to_string()),
        }
    }
    Err("impossibile creare il file temporaneo RDP".to_owned())
}

fn schedule_cleanup(path: PathBuf) {
    std::thread::spawn(move || {
        std::thread::sleep(Duration::from_secs(2));
        let _ = fs::remove_file(path);
    });
}

/// Read only the bytes appended after `offset`, keeping the last lines.
pub fn read_log_tail(path: &Path, offset: u64, max_lines: usize) -> String {
    let Ok(mut file) = fs::File::open(path) else {
        return String::new();
    };
    use std::io::{Read, Seek, SeekFrom};
    if file.seek(SeekFrom::Start(offset)).is_err() {
        return String::new();
    }
    let mut data = Vec::new();
    if file.read_to_end(&mut data).is_err() {
        return String::new();
    }
    let text = String::from_utf8_lossy(&data);
    let lines: Vec<&str> = text.lines().collect();
    lines[lines.len().saturating_sub(max_lines)..].join("\n")
}

pub fn safe_log_name(value: &str) -> String {
    value
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '-') {
                c
            } else {
                '_'
            }
        })
        .collect()
}

#[cfg(unix)]
fn set_file_mode(path: &Path) {
    use std::os::unix::fs::PermissionsExt;
    let _ = fs::set_permissions(path, fs::Permissions::from_mode(0o600));
}

#[cfg(not(unix))]
fn set_file_mode(_path: &Path) {}

#[cfg(any(windows, test))]
fn hex_encode(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    let mut encoded = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        encoded.push(DIGITS[(byte >> 4) as usize] as char);
        encoded.push(DIGITS[(byte & 0x0f) as usize] as char);
    }
    encoded
}

#[cfg(windows)]
mod dpapi {
    use std::ffi::c_void;

    #[repr(C)]
    struct DataBlob {
        cb_data: u32,
        pb_data: *mut u8,
    }

    #[link(name = "crypt32")]
    unsafe extern "system" {
        fn CryptProtectData(
            data_in: *const DataBlob,
            data_description: *const u16,
            optional_entropy: *const DataBlob,
            reserved: *mut c_void,
            prompt_struct: *mut c_void,
            flags: u32,
            data_out: *mut DataBlob,
        ) -> i32;
    }

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn LocalFree(memory: *mut c_void) -> *mut c_void;
    }

    pub fn protect_password(password: &str) -> Result<String, String> {
        let bytes: Vec<u8> = password
            .encode_utf16()
            .flat_map(|unit| unit.to_le_bytes())
            .collect();
        let protected = protect(&bytes)?;
        Ok(super::hex_encode(&protected))
    }

    fn protect(data: &[u8]) -> Result<Vec<u8>, String> {
        let input = DataBlob {
            cb_data: data.len() as u32,
            pb_data: data.as_ptr() as *mut u8,
        };
        let mut output = DataBlob {
            cb_data: 0,
            pb_data: std::ptr::null_mut(),
        };
        let ok = unsafe {
            CryptProtectData(
                &input,
                std::ptr::null(),
                std::ptr::null(),
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                0x1,
                &mut output,
            )
        };
        if ok == 0 {
            return Err(format!(
                "DPAPI non disponibile: {}",
                std::io::Error::last_os_error()
            ));
        }
        let protected =
            unsafe { std::slice::from_raw_parts(output.pb_data, output.cb_data as usize).to_vec() };
        unsafe {
            LocalFree(output.pb_data as *mut c_void);
        }
        Ok(protected)
    }
}

fn start_clipboard_bridge() -> Option<Child> {
    std::env::var_os("WAYLAND_DISPLAY")?;
    let wl_paste = which("wl-paste")?;
    let xclip = which("xclip")?;
    Command::new(wl_paste)
        .args(["--watch", &xclip, "-selection", "clipboard"])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
        .ok()
}

#[cfg(target_os = "linux")]
fn toggle_x11_fullscreen(host: &str) -> bool {
    if let Some(wmctrl) = which("wmctrl") {
        let Ok(output) = Command::new(&wmctrl).arg("-l").output() else {
            return false;
        };
        let host = host.to_ascii_lowercase();
        let windows = String::from_utf8_lossy(&output.stdout);
        let window_id = windows
            .lines()
            .find(|line| {
                let line = line.to_ascii_lowercase();
                (!host.is_empty() && line.contains(&host)) || line.contains("freerdp")
            })
            .and_then(|line| line.split_whitespace().next())
            .map(str::to_owned);
        if let Some(window_id) = window_id {
            return Command::new(wmctrl)
                .args(["-i", "-r", &window_id, "-b", "toggle,fullscreen"])
                .status()
                .map(|status| status.success())
                .unwrap_or(false);
        }
    }

    let Some(xdotool) = which("xdotool") else {
        return false;
    };
    let Ok(output) = Command::new(&xdotool)
        .args(["search", "--class", "xfreerdp"])
        .output()
    else {
        return false;
    };
    let Some(window_id) = String::from_utf8_lossy(&output.stdout)
        .lines()
        .next()
        .map(str::to_owned)
    else {
        return false;
    };
    Command::new(xdotool)
        .args(["key", "--window", &window_id, "ctrl+alt+Return"])
        .status()
        .map(|status| status.success())
        .unwrap_or(false)
}

pub fn classify_exit(exit_code: Option<i32>, log_tail: &str) -> Option<String> {
    classify_exit_with_backend(exit_code, log_tail, RdpBackend::FreeRdp)
}

pub fn classify_exit_with_backend(
    exit_code: Option<i32>,
    log_tail: &str,
    backend: RdpBackend,
) -> Option<String> {
    if exit_code.is_some_and(|code| code < 0) {
        return None;
    }
    let tokens: Vec<&str> = log_tail
        .split(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))
        .filter(|token| token.starts_with("ERRCONNECT_") || token.starts_with("ERRINFO_"))
        .collect();
    let token = tokens.last().copied();
    if token.is_some_and(is_benign_token) {
        return None;
    }
    if exit_code.is_none() || exit_code.is_some_and(|code| [0, 1, 2, 11].contains(&code)) {
        return token.and_then(|token| {
            if token == "ERRCONNECT_CONNECT_TRANSPORT_FAILED" {
                Some("Connessione di rete interrotta".to_owned())
            } else {
                None
            }
        });
    }
    if let Some(token) = token {
        return Some(token_message(token));
    }
    if exit_code.is_some_and(|code| (16..=26).contains(&code)) {
        return Some(format!(
            "Errore licenza RDS (exit {})",
            exit_code.unwrap_or(0)
        ));
    }
    if let Some(code) = exit_code {
        if let Some(message) = exit_message(code) {
            return Some(message.to_owned());
        }
    }
    let label = match backend {
        RdpBackend::FreeRdp => "xfreerdp",
        RdpBackend::Mstsc => "mstsc",
    };
    exit_code.map(|code| format!("{label} exit {code}"))
}

fn exit_message(code: i32) -> Option<&'static str> {
    Some(match code {
        3 => "Sessione chiusa per inattività",
        4 => "Timeout di logon",
        5 => "Sessione sostituita da un'altra connessione",
        6 => "Server senza memoria",
        7 => "Connessione negata dal server",
        8 => "Connessione negata (FIPS)",
        9 => "Privilegi insufficienti",
        10 => "Il server richiede nuove credenziali",
        32 => "Errore protocollo RDP",
        131 => "Connessione fallita",
        132 => "Autenticazione fallita",
        133 => "Negoziazione sicurezza fallita",
        134 => "Logon fallito (utente/password)",
        135 => "Account bloccato",
        255 => "xfreerdp: errore sconosciuto",
        _ => return None,
    })
}

fn is_benign_token(token: &str) -> bool {
    matches!(
        token,
        "ERRCONNECT_CONNECT_CANCELLED"
            | "ERRINFO_LOGOFF_BY_USER"
            | "ERRINFO_RPC_INITIATED_DISCONNECT"
            | "ERRINFO_RPC_INITIATED_DISCONNECT_BY_USER"
            | "ERRINFO_RPC_INITIATED_LOGOFF"
    )
}

fn token_message(token: &str) -> String {
    let message = match token {
        "ERRCONNECT_LOGON_FAILURE" => "Logon fallito (utente/password)",
        "ERRCONNECT_WRONG_PASSWORD" => "Password errata",
        "ERRCONNECT_AUTHENTICATION_FAILED" => "Autenticazione fallita",
        "ERRCONNECT_NO_OR_MISSING_CREDENTIALS" => "Credenziali mancanti",
        "ERRCONNECT_PASSWORD_EXPIRED" => "Password scaduta",
        "ERRCONNECT_PASSWORD_MUST_CHANGE" => "Password da cambiare",
        "ERRCONNECT_ACCOUNT_LOCKED_OUT" => "Account bloccato",
        "ERRCONNECT_ACCOUNT_DISABLED" => "Account disabilitato",
        "ERRCONNECT_ACCOUNT_EXPIRED" => "Account scaduto",
        "ERRCONNECT_ACCESS_DENIED" => "Accesso negato",
        "ERRCONNECT_INSUFFICIENT_PRIVILEGES" => "Privilegi insufficienti",
        "ERRCONNECT_KDC_UNREACHABLE" => "KDC Kerberos irraggiungibile",
        "ERRCONNECT_CONNECT_FAILED" => "Connessione rifiutata o host irraggiungibile",
        "ERRCONNECT_CONNECT_TRANSPORT_FAILED" => "Connessione di rete interrotta",
        "ERRCONNECT_DNS_ERROR" => "Errore DNS",
        "ERRCONNECT_DNS_NAME_NOT_FOUND" => "Nome host non risolto",
        "ERRCONNECT_TLS_CONNECT_FAILED" => "Handshake TLS fallito",
        "ERRCONNECT_SECURITY_NEGO_CONNECT_FAILED" => "Negoziazione sicurezza fallita",
        "ERRCONNECT_ACTIVATION_TIMEOUT" => "Timeout attivazione sessione",
        "ERRCONNECT_TARGET_BOOTING" => "Il server sta ancora avviando",
        "ERRINFO_IDLE_TIMEOUT" => "Sessione chiusa per inattività",
        "ERRINFO_LOGON_TIMEOUT" => "Timeout di logon",
        "ERRINFO_DISCONNECTED_BY_OTHER_CONNECTION" => "Disconnesso da un'altra sessione",
        "ERRINFO_SERVER_DENIED_CONNECTION" => "Connessione negata dal server",
        _ => {
            let body = token
                .trim_start_matches("ERRCONNECT_")
                .trim_start_matches("ERRINFO_")
                .replace('_', " ")
                .to_lowercase();
            let mut chars = body.chars();
            let humanized = match chars.next() {
                Some(first) => first.to_uppercase().collect::<String>() + chars.as_str(),
                None => body,
            };
            return format!("{humanized} ({token})");
        }
    };
    message.to_owned()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn config() -> RdpConfig {
        RdpConfig {
            host: "example.test".to_owned(),
            port: 3389,
            username: "alice".to_owned(),
            password: Some("pw".to_owned()),
            domain: Some("EXAMPLE".to_owned()),
            width: Some(1600),
            height: Some(900),
            fullscreen: false,
            network: "lan".to_owned(),
            cert_ignore: false,
            security: "nla".to_owned(),
        }
    }

    #[test]
    fn benign_cancel_is_normal() {
        assert_eq!(classify_exit(Some(1), "ERRCONNECT_CONNECT_CANCELLED"), None);
    }

    #[test]
    fn logon_failure_is_reported() {
        assert_eq!(
            classify_exit(Some(134), "ERRCONNECT_LOGON_FAILURE").as_deref(),
            Some("Logon fallito (utente/password)")
        );
    }

    #[test]
    fn safe_log_name_blocks_paths() {
        assert_eq!(safe_log_name("host/../../x"), "host_.._.._x");
    }

    #[test]
    fn mstsc_content_maps_connection_settings() {
        let content = build_mstsc_content(&config(), Some("deadbeef"));
        assert!(content.contains("full address:s:example.test:3389\r\n"));
        assert!(content.contains("username:s:alice\r\n"));
        assert!(content.contains("domain:s:EXAMPLE\r\n"));
        assert!(content.contains("password 51:b:deadbeef\r\n"));
        assert!(content.contains("desktopwidth:i:1600\r\n"));
        assert!(content.contains("desktopheight:i:900\r\n"));
        assert!(content.contains("enablecredsspsupport:i:1\r\n"));
        assert!(content.contains("authentication level:i:2\r\n"));
        assert!(content.contains("connection type:i:6\r\n"));
        assert!(!content.contains("screen mode id:i:2"));
    }

    #[test]
    fn mstsc_fullscreen_omits_desktop_size() {
        let mut fullscreen = config();
        fullscreen.fullscreen = true;
        fullscreen.cert_ignore = true;
        fullscreen.security = "rdp".to_owned();
        let content = build_mstsc_content(&fullscreen, None);
        assert!(content.contains("screen mode id:i:2\r\n"));
        assert!(!content.contains("desktopwidth"));
        assert!(content.contains("authentication level:i:0\r\n"));
        assert!(content.contains("enablecredsspsupport:i:0\r\n"));
        assert!(content.contains("prompt for credentials:i:1\r\n"));
    }

    #[test]
    fn hex_encoding_is_lowercase() {
        assert_eq!(hex_encode(&[0x00, 0xab, 0xff]), "00abff");
    }
}
