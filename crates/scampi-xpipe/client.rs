//! Which RDP client XPipe launched.
//!
//! XPipe keeps every RDP entry in its own vault and only hands it to an
//! external client at launch, so the data is the same for every client. The
//! client still matters: entries tuned for mstsc (credentials remembered by
//! Windows, automatic security negotiation) may not work with Scampi's
//! FreeRDP backend, while Remmina is FreeRDP like Scampi.

use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};
use serde_json::Value;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum RdpClient {
    /// mstsc and the other Microsoft-stack clients (msrdc, Windows App,
    /// Microsoft Remote Desktop, Devolutions) and custom commands.
    Mstsc,
    /// Remmina, FreeRDP and KRDC: the FreeRDP stack Scampi also uses.
    Remmina,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RdpClientDetection {
    pub client: RdpClient,
    /// `rdpClientType.type` from XPipe's preferences; `None` means the client
    /// was inferred from the operating system Scampi runs on.
    pub xpipe_type: Option<String>,
}

/// Read XPipe's global RDP client from `<storage>/../settings/preferences.json`.
///
/// The settings directory is local to each XPipe installation; a vault picked
/// from elsewhere (e.g. a git sync checkout) falls back to XPipe's per-OS
/// default: mstsc on Windows, Microsoft's app on macOS, Remmina on Linux.
pub fn detect_rdp_client(storage: &Path) -> RdpClientDetection {
    let xpipe_type = storage.parent().and_then(|root| {
        let text = fs::read_to_string(root.join("settings").join("preferences.json")).ok()?;
        let preferences = serde_json::from_str::<Value>(&text)
            .inspect_err(|error| log::warn!("XPipe: preferences.json illeggibile: {error}"))
            .ok()?;
        preferences["rdpClientType"]["type"]
            .as_str()
            .map(str::to_owned)
    });
    let client = match xpipe_type.as_deref() {
        Some("remmina" | "freeRdp" | "krdc") => RdpClient::Remmina,
        Some(_) => RdpClient::Mstsc,
        None if cfg!(any(windows, target_os = "macos")) => RdpClient::Mstsc,
        None => RdpClient::Remmina,
    };
    RdpClientDetection { client, xpipe_type }
}
