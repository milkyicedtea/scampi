//! Interactive SSH sessions over `russh`.
//!
//! The session runs on its own Tokio runtime thread. The UI writes bytes and
//! resize commands through an unbounded command channel and drains PTY data
//! from a non-blocking standard channel. No Qt types cross this boundary.

use std::borrow::Cow;
use std::cmp::Ordering as CmpOrdering;
use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU8, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, mpsc};
use std::thread::{self, JoinHandle};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use anyhow::{Context, Result, bail};
use russh::client;
use russh::keys::{
    HashAlg, PrivateKey, PrivateKeyWithHashAlg, PublicKey, PublicKeyOrCertificate, known_hosts,
    load_secret_key,
};
use russh::{ChannelMsg, Disconnect, Preferred};
use russh_sftp::client::SftpSession;
use russh_sftp::protocol::OpenFlags;
use serde::{Deserialize, Serialize};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};
use tokio::sync::mpsc as tokio_mpsc;

mod key_manager;
pub use key_manager::{
    ManagedKeyInfo, delete_key, export_public_key, generate_key, import_key, inspect_key,
};

pub const STATUS_CONNECTING: u8 = 0;
pub const STATUS_CONNECTED: u8 = 1;
pub const STATUS_DISCONNECTED: u8 = 2;
pub const STATUS_ERROR: u8 = 3;

/// `SshSession::error_kind` values, exposed through the bridge.
pub const ERROR_KIND_NONE: u8 = 0;
/// The private key is encrypted and the passphrase was missing or wrong.
pub const ERROR_KIND_PASSPHRASE: u8 = 1;

#[derive(Debug, Clone)]
pub struct PendingHostKey {
    pub host: String,
    pub port: u16,
    pub fingerprint: String,
    pub key: PublicKey,
    pub changed: bool,
}

#[derive(Clone)]
pub enum SshAuth {
    Password(String),
    KeyboardInteractive(String),
    Key {
        path: PathBuf,
        passphrase: Option<String>,
    },
    Agent,
}

#[derive(Clone)]
pub struct JumpHost {
    pub host: String,
    pub port: u16,
    pub username: String,
    pub auth: SshAuth,
}

#[derive(Clone)]
pub struct SshConfig {
    pub host: String,
    pub port: u16,
    pub username: String,
    pub auth: SshAuth,
    pub cols: u32,
    pub rows: u32,
    pub term: String,
    pub tmux_session: Option<String>,
    pub legacy_tmux: bool,
    pub jump: Option<JumpHost>,
    pub keepalive_interval: Option<Duration>,
    pub legacy_algorithms: bool,
    pub known_hosts_path: Option<PathBuf>,
}

impl SshConfig {
    pub fn new(
        host: impl Into<String>,
        port: u16,
        username: impl Into<String>,
        auth: SshAuth,
        cols: u32,
        rows: u32,
    ) -> Self {
        Self {
            host: host.into(),
            port,
            username: username.into(),
            auth,
            cols: cols.max(2),
            rows: rows.max(1),
            term: "xterm-256color".to_owned(),
            tmux_session: None,
            legacy_tmux: false,
            jump: None,
            keepalive_interval: None,
            legacy_algorithms: false,
            known_hosts_path: None,
        }
    }

    pub fn with_tmux_session(mut self, session: impl Into<String>) -> Self {
        self.tmux_session = Some(session.into());
        self
    }

    pub fn with_legacy_tmux(mut self, enabled: bool) -> Self {
        self.legacy_tmux = enabled;
        self
    }

    pub fn with_jump_host(mut self, jump: JumpHost) -> Self {
        self.jump = Some(jump);
        self
    }

    pub fn with_keepalive(mut self, interval: Duration) -> Self {
        self.keepalive_interval = (!interval.is_zero()).then_some(interval);
        self
    }

    pub fn with_legacy_algorithms(mut self, enabled: bool) -> Self {
        self.legacy_algorithms = enabled;
        self
    }

    pub fn with_known_hosts_path(mut self, path: impl Into<PathBuf>) -> Self {
        self.known_hosts_path = Some(path.into());
        self
    }
}

enum Command {
    Write(Vec<u8>),
    Resize {
        cols: u32,
        rows: u32,
    },
    Scroll {
        lines: i32,
    },
    Exec {
        command: String,
        reply: mpsc::Sender<std::result::Result<String, String>>,
    },
    OpenSftp {
        reply: mpsc::Sender<std::result::Result<SftpClient, String>>,
    },
    CreateTunnel {
        local_port: u16,
        remote_host: String,
        remote_port: u16,
        reply: mpsc::Sender<std::result::Result<u16, String>>,
    },
    CloseTunnel {
        local_port: u16,
        reply: mpsc::Sender<bool>,
    },
    TunnelStats {
        local_port: u16,
        reply: mpsc::Sender<Option<TunnelTraffic>>,
    },
    OpenShell(Box<ChildShell>),
    Close,
}

/// State of an extra PTY shell opened on an existing authenticated session.
///
/// The parent worker opens the channel; a pump task then owns this value.
/// Dropping it (pump end, failed open, parent runtime shutdown) marks the
/// child disconnected unless an error was already recorded.
struct ChildShell {
    commands: tokio_mpsc::UnboundedReceiver<Command>,
    output: mpsc::Sender<Vec<u8>>,
    status: Arc<AtomicU8>,
    error: Arc<SessionError>,
    cols: u32,
    rows: u32,
    start_dir: Option<String>,
    parent: tokio_mpsc::UnboundedSender<Command>,
}

impl ChildShell {
    fn fail(&self, message: String) {
        store_error(&self.error, message);
        self.status.store(STATUS_ERROR, Ordering::SeqCst);
    }
}

impl Drop for ChildShell {
    fn drop(&mut self) {
        let _ = self
            .status
            .fetch_update(Ordering::SeqCst, Ordering::SeqCst, |value| {
                (value != STATUS_ERROR).then_some(STATUS_DISCONNECTED)
            });
    }
}

/// Remote command for a child shell starting in `directory`. Exec'ing the
/// login shell keeps the `cd` out of the interactive shell's history.
pub fn child_shell_command(directory: &str) -> String {
    format!(
        "cd -- {} 2>/dev/null; exec \"${{SHELL:-/bin/sh}}\" -l",
        posix_single_quote(directory)
    )
}

fn posix_single_quote(value: &str) -> String {
    format!("'{}'", value.replace('\'', "'\\''"))
}

struct TunnelOpen {
    local_port: u16,
    socket: tokio::net::TcpStream,
    remote_host: String,
    remote_port: u16,
    counters: Arc<TunnelCounters>,
}

#[derive(Default)]
struct TunnelCounters {
    bytes_in: AtomicU64,
    bytes_out: AtomicU64,
}

#[derive(Debug, Clone, Copy, Serialize)]
pub struct TunnelTraffic {
    pub bytes_in: u64,
    pub bytes_out: u64,
}

/// Local content to place in the remote paste directory.
#[derive(Debug, Clone)]
pub struct PasteItem {
    pub name: String,
    pub data: Option<Vec<u8>>,
    pub local_path: Option<PathBuf>,
}

pub const PASTE_MAX_BYTES: u64 = 32 * 1024 * 1024;
pub const PASTE_MAX_AGE_SECONDS: u64 = 7 * 86400;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TransferKind {
    Upload,
    Download,
}

#[derive(Debug, Clone, Serialize)]
pub struct TransferSnapshot {
    pub transferred: u64,
    pub total: u64,
    pub done: bool,
    pub cancelled: bool,
    pub error: Option<String>,
}

#[derive(Default)]
pub struct TransferProgress {
    transferred: AtomicU64,
    total: AtomicU64,
    done: AtomicBool,
    cancelled: AtomicBool,
    error: Mutex<Option<String>>,
}

impl TransferProgress {
    pub fn snapshot(&self) -> TransferSnapshot {
        TransferSnapshot {
            transferred: self.transferred.load(Ordering::SeqCst),
            total: self.total.load(Ordering::SeqCst),
            done: self.done.load(Ordering::SeqCst),
            cancelled: self.cancelled.load(Ordering::SeqCst),
            error: self.error.lock().ok().and_then(|value| value.clone()),
        }
    }

    pub fn cancel(&self) {
        self.cancelled.store(true, Ordering::SeqCst);
    }

    fn is_cancelled(&self) -> bool {
        self.cancelled.load(Ordering::SeqCst)
    }

    fn set_total(&self, total: u64) {
        self.total.store(total, Ordering::SeqCst);
    }

    fn add_transferred(&self, bytes: u64) {
        self.transferred.fetch_add(bytes, Ordering::SeqCst);
    }

    fn finish(&self) {
        self.done.store(true, Ordering::SeqCst);
    }

    pub fn fail(&self, message: impl Into<String>) {
        if let Ok(mut slot) = self.error.lock() {
            *slot = Some(message.into());
        }
        self.done.store(true, Ordering::SeqCst);
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct SftpEntry {
    pub name: String,
    pub path: String,
    pub size: u64,
    pub is_dir: bool,
    pub is_symlink: bool,
    pub permissions: String,
    pub modified: Option<u64>,
}

/// One remote directory listing: `path` is the server-canonicalized absolute
/// directory, `entries` are sorted directories first, then by name ignoring case.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct SftpListing {
    pub path: String,
    pub entries: Vec<SftpEntry>,
}

type SftpReply<T> = mpsc::Sender<std::result::Result<T, String>>;

/// A handle that runs one-off remote commands on the authenticated session.
///
/// Cloning is cheap and commands do not contend with terminal reads/writes:
/// the worker opens a separate SSH channel for each request.
#[derive(Clone)]
pub struct ExecClient {
    sender: tokio_mpsc::UnboundedSender<Command>,
}

impl ExecClient {
    pub fn exec(&self, command: &str) -> std::result::Result<String, String> {
        let (reply, receiver) = mpsc::channel();
        self.sender
            .send(Command::Exec {
                command: command.to_owned(),
                reply,
            })
            .map_err(|_| "sessione SSH terminata".to_owned())?;
        receiver
            .recv_timeout(Duration::from_secs(15))
            .map_err(|_| "timeout esecuzione comando remoto".to_owned())?
    }
}

#[derive(Clone)]
pub struct SftpFactory {
    commands: tokio_mpsc::UnboundedSender<Command>,
}

impl SftpFactory {
    /// Open an additional SFTP subsystem channel on the authenticated session.
    pub fn open(&self) -> std::result::Result<SftpClient, String> {
        let (reply, receiver) = mpsc::channel();
        self.commands
            .send(Command::OpenSftp { reply })
            .map_err(|_| "sessione SSH terminata".to_owned())?;
        receiver
            .recv_timeout(Duration::from_secs(30))
            .map_err(|_| "timeout apertura SFTP".to_owned())?
    }
}

#[derive(Clone)]
pub struct SftpClient {
    sender: tokio_mpsc::UnboundedSender<SftpRequest>,
}

impl SftpClient {
    pub fn list(&self, path: &str) -> std::result::Result<SftpListing, String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::List {
            path: path.to_owned(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(30))
    }

    pub fn mkdir(&self, path: &str) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Mkdir {
            path: path.to_owned(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(30))
    }

    pub fn chmod(&self, path: &str, mode: u32) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Chmod {
            path: path.to_owned(),
            mode,
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(30))
    }

    pub fn rename(&self, old: &str, new: &str) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Rename {
            old: old.to_owned(),
            new: new.to_owned(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(30))
    }

    pub fn delete(&self, path: &str) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Delete {
            path: path.to_owned(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(60))
    }

    /// Create an empty file, failing if `path` already exists.
    pub fn create_file(&self, path: &str) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::CreateFile {
            path: path.to_owned(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(30))
    }

    /// Create the symbolic link `link` pointing at `target`.
    pub fn symlink(&self, link: &str, target: &str) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Symlink {
            link: link.to_owned(),
            target: target.to_owned(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(30))
    }

    pub fn upload(&self, local: &Path, remote: &str) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Upload {
            local: local.to_path_buf(),
            remote: remote.to_owned(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(300))
    }

    pub fn download(&self, remote: &str, local: &Path) -> std::result::Result<(), String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Download {
            remote: remote.to_owned(),
            local: local.to_path_buf(),
            reply,
        })?;
        receive_sftp(receiver, Duration::from_secs(300))
    }

    /// Upload clipboard/drag items into `~/.cache/scampi/paste` on the remote
    /// host, pruning entries older than seven days. Returns absolute paths.
    pub fn upload_paste(&self, items: Vec<PasteItem>) -> std::result::Result<Vec<String>, String> {
        let (reply, receiver) = mpsc::channel();
        self.send(SftpRequest::Paste { items, reply })?;
        receive_sftp(receiver, Duration::from_secs(300))
    }

    /// Enqueue a chunked transfer with progress and cancellation.
    pub fn start_transfer(
        &self,
        kind: TransferKind,
        local: &Path,
        remote: &str,
        progress: Arc<TransferProgress>,
    ) -> std::result::Result<(), String> {
        self.send(SftpRequest::Transfer {
            kind,
            local: local.to_path_buf(),
            remote: remote.to_owned(),
            progress,
        })
    }

    fn send(&self, request: SftpRequest) -> std::result::Result<(), String> {
        self.sender
            .send(request)
            .map_err(|_| "worker SFTP terminato".to_owned())
    }
}

enum SftpRequest {
    List {
        path: String,
        reply: SftpReply<SftpListing>,
    },
    Mkdir {
        path: String,
        reply: SftpReply<()>,
    },
    Chmod {
        path: String,
        mode: u32,
        reply: SftpReply<()>,
    },
    Rename {
        old: String,
        new: String,
        reply: SftpReply<()>,
    },
    Delete {
        path: String,
        reply: SftpReply<()>,
    },
    CreateFile {
        path: String,
        reply: SftpReply<()>,
    },
    Symlink {
        link: String,
        target: String,
        reply: SftpReply<()>,
    },
    Upload {
        local: PathBuf,
        remote: String,
        reply: SftpReply<()>,
    },
    Download {
        remote: String,
        local: PathBuf,
        reply: SftpReply<()>,
    },
    Paste {
        items: Vec<PasteItem>,
        reply: SftpReply<Vec<String>>,
    },
    Transfer {
        kind: TransferKind,
        local: PathBuf,
        remote: String,
        progress: Arc<TransferProgress>,
    },
}

/// Last worker error, shared with the UI thread. `kind` lets the UI react to
/// specific failures (e.g. prompt for a passphrase) without parsing strings.
#[derive(Default)]
struct SessionError {
    message: Mutex<Option<String>>,
    kind: AtomicU8,
}

pub struct SshSession {
    commands: tokio_mpsc::UnboundedSender<Command>,
    output: Mutex<mpsc::Receiver<Vec<u8>>>,
    pending: Mutex<VecDeque<u8>>,
    status: Arc<AtomicU8>,
    error: Arc<SessionError>,
    host_keys: HostKeySlots,
    tmux_wheel: Arc<AtomicBool>,
    tmux_available: Arc<AtomicBool>,
    known_hosts_path: Option<PathBuf>,
    sftp: Option<SftpClient>,
    thread: Option<JoinHandle<()>>,
}

impl SshSession {
    /// Start connecting in the background. Poll `status()` and `read()`.
    pub fn connect(config: SshConfig) -> std::result::Result<Self, String> {
        let (command_tx, command_rx) = tokio_mpsc::unbounded_channel();
        let (output_tx, output_rx) = mpsc::channel();
        let (sftp_tx, sftp_rx) = tokio_mpsc::unbounded_channel();
        let status = Arc::new(AtomicU8::new(STATUS_CONNECTING));
        let error = Arc::new(SessionError::default());
        let host_keys = HostKeySlots::default();

        let thread_status = Arc::clone(&status);
        let thread_error = Arc::clone(&error);
        let tmux_wheel = Arc::new(AtomicBool::new(false));
        let tmux_available = Arc::new(AtomicBool::new(false));
        let slots = WorkerSlots {
            host_keys: host_keys.clone(),
            tmux_wheel: Arc::clone(&tmux_wheel),
            tmux_available: Arc::clone(&tmux_available),
        };
        let known_hosts_path = config.known_hosts_path.clone();
        let thread = thread::Builder::new()
            .name("scampi-ssh".to_owned())
            .spawn(move || {
                run(
                    config,
                    command_rx,
                    output_tx,
                    sftp_rx,
                    thread_status,
                    thread_error,
                    slots,
                );
            })
            .map_err(|e| format!("could not start SSH thread: {e}"))?;

        Ok(Self {
            commands: command_tx,
            output: Mutex::new(output_rx),
            pending: Mutex::new(VecDeque::new()),
            status,
            error,
            host_keys,
            tmux_wheel,
            tmux_available,
            known_hosts_path,
            sftp: Some(SftpClient { sender: sftp_tx }),
            thread: Some(thread),
        })
    }

    /// Open another PTY shell on this already authenticated connection.
    ///
    /// Returns immediately in `STATUS_CONNECTING`. The child has its own
    /// terminal stream and closes only its own channel; exec, SFTP and tunnel
    /// requests on it are served by this connection. It becomes
    /// `STATUS_DISCONNECTED` when its shell exits or this connection ends.
    pub fn open_shell(&self, cols: u32, rows: u32, start_dir: Option<&str>) -> SshSession {
        let (command_tx, command_rx) = tokio_mpsc::unbounded_channel();
        let (output_tx, output_rx) = mpsc::channel();
        let status = Arc::new(AtomicU8::new(STATUS_CONNECTING));
        let error = Arc::new(SessionError::default());
        let child = ChildShell {
            commands: command_rx,
            output: output_tx,
            status: Arc::clone(&status),
            error: Arc::clone(&error),
            cols: cols.max(2),
            rows: rows.max(1),
            start_dir: start_dir
                .filter(|value| !value.is_empty())
                .map(str::to_owned),
            parent: self.commands.clone(),
        };
        if let Err(failed) = self.commands.send(Command::OpenShell(Box::new(child))) {
            drop(failed);
            store_error(&error, "sessione SSH terminata".to_owned());
            status.store(STATUS_ERROR, Ordering::SeqCst);
        }
        SshSession {
            commands: command_tx,
            output: Mutex::new(output_rx),
            pending: Mutex::new(VecDeque::new()),
            status,
            error,
            host_keys: self.host_keys.clone(),
            tmux_wheel: Arc::new(AtomicBool::new(false)),
            tmux_available: Arc::new(AtomicBool::new(false)),
            known_hosts_path: self.known_hosts_path.clone(),
            sftp: self.sftp.clone(),
            thread: None,
        }
    }

    pub fn status(&self) -> u8 {
        self.status.load(Ordering::SeqCst)
    }

    /// True when the remote target had tmux and the shell was attached to it.
    pub fn uses_tmux(&self) -> bool {
        self.tmux_available.load(Ordering::SeqCst)
    }

    pub fn error(&self) -> Option<String> {
        self.error
            .message
            .lock()
            .ok()
            .and_then(|value| value.clone())
    }

    pub fn error_kind(&self) -> u8 {
        self.error.kind.load(Ordering::SeqCst)
    }

    pub fn pending_host_key(&self) -> Option<PendingHostKey> {
        self.host_keys
            .pending
            .lock()
            .ok()
            .and_then(|value| value.clone())
    }

    /// The target's host key once it has been verified against known_hosts,
    /// i.e. the key of a successfully established session.
    pub fn verified_host_key(&self) -> Option<PublicKey> {
        self.host_keys
            .verified
            .lock()
            .ok()
            .and_then(|value| value.clone())
    }

    /// Trust the currently pending unknown host key. Changed keys are never
    /// overwritten automatically.
    pub fn trust_pending_host_key(&self) -> bool {
        let pending = self
            .host_keys
            .pending
            .lock()
            .ok()
            .and_then(|mut value| value.take());
        let Some(pending) = pending else {
            return false;
        };
        if pending.changed {
            return false;
        }
        if let Some(path) = self.known_hosts_path.as_deref() {
            known_hosts::learn_known_hosts_path(&pending.host, pending.port, &pending.key, path)
                .is_ok()
        } else {
            known_hosts::learn_known_hosts(&pending.host, pending.port, &pending.key).is_ok()
        }
    }

    /// Drain available PTY bytes into `buffer`; returns the copied byte count.
    pub fn read(&self, buffer: &mut [u8]) -> usize {
        if buffer.is_empty() {
            return 0;
        }
        let mut pending = match self.pending.lock() {
            Ok(value) => value,
            Err(poisoned) => poisoned.into_inner(),
        };
        if pending.is_empty() {
            if let Ok(receiver) = self.output.lock() {
                while let Ok(chunk) = receiver.try_recv() {
                    pending.extend(chunk);
                }
            }
        }
        let count = buffer.len().min(pending.len());
        for slot in &mut buffer[..count] {
            *slot = pending.pop_front().unwrap_or(0);
        }
        count
    }

    pub fn write(&self, data: &[u8]) -> bool {
        self.commands.send(Command::Write(data.to_vec())).is_ok()
    }

    pub fn resize(&self, cols: u32, rows: u32) -> bool {
        self.commands
            .send(Command::Resize {
                cols: cols.max(2),
                rows: rows.max(1),
            })
            .is_ok()
    }

    /// Route wheel lines to tmux copy-mode. Returns false when the target has
    /// no usable tmux, so the caller falls back to local scrollback.
    pub fn scroll(&self, lines: i32) -> bool {
        if lines == 0 || !self.tmux_wheel.load(Ordering::SeqCst) {
            return false;
        }
        self.commands.send(Command::Scroll { lines }).is_ok()
        // `legacy_tmux` is consumed by the worker, which knows which session
        // names the attach command may have selected.
    }

    pub fn sftp_list(&self, path: &str) -> std::result::Result<SftpListing, String> {
        self.sftp
            .as_ref()
            .ok_or_else(|| "SFTP non disponibile su questa sessione".to_owned())?
            .list(path)
    }

    pub fn sftp_mkdir(&self, path: &str) -> std::result::Result<(), String> {
        self.sftp
            .as_ref()
            .ok_or_else(|| "SFTP non disponibile su questa sessione".to_owned())?
            .mkdir(path)
    }

    pub fn sftp_rename(&self, old: &str, new: &str) -> std::result::Result<(), String> {
        self.sftp
            .as_ref()
            .ok_or_else(|| "SFTP non disponibile su questa sessione".to_owned())?
            .rename(old, new)
    }

    pub fn sftp_delete(&self, path: &str) -> std::result::Result<(), String> {
        self.sftp
            .as_ref()
            .ok_or_else(|| "SFTP non disponibile su questa sessione".to_owned())?
            .delete(path)
    }

    pub fn sftp_upload(&self, local: &Path, remote: &str) -> std::result::Result<(), String> {
        self.sftp
            .as_ref()
            .ok_or_else(|| "SFTP non disponibile su questa sessione".to_owned())?
            .upload(local, remote)
    }

    pub fn sftp_download(&self, remote: &str, local: &Path) -> std::result::Result<(), String> {
        self.sftp
            .as_ref()
            .ok_or_else(|| "SFTP non disponibile su questa sessione".to_owned())?
            .download(remote, local)
    }

    pub fn sftp_client(&self) -> Option<SftpClient> {
        self.sftp.clone()
    }

    pub fn exec_client(&self) -> ExecClient {
        ExecClient {
            sender: self.commands.clone(),
        }
    }

    pub fn sftp_factory(&self) -> SftpFactory {
        SftpFactory {
            commands: self.commands.clone(),
        }
    }

    pub fn create_tunnel(
        &self,
        local_port: u16,
        remote_host: &str,
        remote_port: u16,
    ) -> std::result::Result<u16, String> {
        let (reply, receiver) = mpsc::channel();
        self.commands
            .send(Command::CreateTunnel {
                local_port,
                remote_host: remote_host.to_owned(),
                remote_port,
                reply,
            })
            .map_err(|_| "sessione SSH terminata".to_owned())?;
        receiver
            .recv_timeout(Duration::from_secs(15))
            .map_err(|_| "timeout creazione tunnel".to_owned())?
    }

    pub fn stop_tunnel(&self, local_port: u16) -> bool {
        let (reply, receiver) = mpsc::channel();
        if self
            .commands
            .send(Command::CloseTunnel { local_port, reply })
            .is_err()
        {
            return false;
        }
        receiver
            .recv_timeout(Duration::from_secs(5))
            .unwrap_or(false)
    }

    pub fn tunnel_stats(&self, local_port: u16) -> Option<TunnelTraffic> {
        let (reply, receiver) = mpsc::channel();
        self.commands
            .send(Command::TunnelStats { local_port, reply })
            .ok()?;
        receiver.recv_timeout(Duration::from_millis(100)).ok()?
    }

    pub fn close(&mut self) {
        let _ = self.commands.send(Command::Close);
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

impl Drop for SshSession {
    fn drop(&mut self) {
        let _ = self.commands.send(Command::Close);
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum HostKeyStatus {
    Trusted,
    Unknown,
    Changed,
    Error(String),
}

pub fn evaluate_host_key_path(
    host: &str,
    port: u16,
    public_key: &PublicKey,
    path: &Path,
) -> HostKeyStatus {
    match known_hosts::check_known_hosts_path(host, port, public_key, path) {
        Ok(true) => HostKeyStatus::Trusted,
        Ok(false) => HostKeyStatus::Unknown,
        Err(russh::keys::Error::KeyChanged { .. }) => HostKeyStatus::Changed,
        Err(error) => HostKeyStatus::Error(error.to_string()),
    }
}

pub fn evaluate_host_key(host: &str, port: u16, public_key: &PublicKey) -> HostKeyStatus {
    match known_hosts::check_known_hosts(host, port, public_key) {
        Ok(true) => HostKeyStatus::Trusted,
        Ok(false) => HostKeyStatus::Unknown,
        Err(russh::keys::Error::KeyChanged { .. }) => HostKeyStatus::Changed,
        Err(error) => HostKeyStatus::Error(error.to_string()),
    }
}

/// Host-key state shared between a session handle and its runtime thread.
#[derive(Clone, Default)]
struct HostKeySlots {
    /// Unknown or changed key awaiting the user's decision.
    pending: Arc<Mutex<Option<PendingHostKey>>>,
    /// Key verified against known_hosts for the established session.
    verified: Arc<Mutex<Option<PublicKey>>>,
}

/// What the worker publishes back to `SshSession` besides status and error.
#[derive(Clone, Default)]
struct WorkerSlots {
    host_keys: HostKeySlots,
    /// Set once the target's tmux can scroll through copy-mode.
    tmux_wheel: Arc<AtomicBool>,
    /// Set once the target has a working tmux on the exec PATH.
    tmux_available: Arc<AtomicBool>,
}

struct ClientHandler {
    host: String,
    port: u16,
    reason: Arc<Mutex<Option<String>>>,
    host_keys: HostKeySlots,
    known_hosts_path: Option<PathBuf>,
}

impl client::Handler for ClientHandler {
    type Error = russh::Error;

    async fn check_server_key(
        &mut self,
        server_public_key: &PublicKeyOrCertificate,
    ) -> std::result::Result<bool, Self::Error> {
        let public_key = server_public_key.public_key();
        let fingerprint = public_key.fingerprint(HashAlg::Sha256).to_string();
        match self
            .known_hosts_path
            .as_deref()
            .map(|path| evaluate_host_key_path(&self.host, self.port, &public_key, path))
            .unwrap_or_else(|| evaluate_host_key(&self.host, self.port, &public_key))
        {
            HostKeyStatus::Trusted => {
                if let Ok(mut pending) = self.host_keys.pending.lock() {
                    *pending = None;
                }
                if let Ok(mut verified) = self.host_keys.verified.lock() {
                    *verified = Some(public_key);
                }
                Ok(true)
            }
            HostKeyStatus::Unknown => {
                if let Ok(mut pending) = self.host_keys.pending.lock() {
                    *pending = Some(PendingHostKey {
                        host: self.host.clone(),
                        port: self.port,
                        fingerprint: fingerprint.clone(),
                        key: public_key,
                        changed: false,
                    });
                }
                set_reason(
                    &self.reason,
                    format!(
                        "host key for {}:{} is not in known_hosts ({fingerprint})",
                        self.host, self.port
                    ),
                );
                Ok(false)
            }
            status @ (HostKeyStatus::Changed | HostKeyStatus::Error(_)) => {
                let changed = matches!(status, HostKeyStatus::Changed);
                if let Ok(mut pending) = self.host_keys.pending.lock() {
                    *pending = Some(PendingHostKey {
                        host: self.host.clone(),
                        port: self.port,
                        fingerprint: fingerprint.clone(),
                        key: public_key,
                        changed,
                    });
                }
                let detail = match status {
                    HostKeyStatus::Changed => "key changed".to_owned(),
                    HostKeyStatus::Error(error) => error,
                    _ => unreachable!(),
                };
                set_reason(
                    &self.reason,
                    format!(
                        "host key check failed for {}:{} ({fingerprint}): {detail}",
                        self.host, self.port
                    ),
                );
                Ok(false)
            }
        }
    }
}

fn set_reason(reason: &Arc<Mutex<Option<String>>>, message: String) {
    if let Ok(mut slot) = reason.lock() {
        *slot = Some(message);
    }
}

fn run(
    config: SshConfig,
    commands: tokio_mpsc::UnboundedReceiver<Command>,
    output: mpsc::Sender<Vec<u8>>,
    sftp: tokio_mpsc::UnboundedReceiver<SftpRequest>,
    status: Arc<AtomicU8>,
    error: Arc<SessionError>,
    slots: WorkerSlots,
) {
    let runtime = match tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    {
        Ok(runtime) => runtime,
        Err(build_error) => {
            store_error(
                &error,
                format!("could not create Tokio runtime: {build_error}"),
            );
            status.store(STATUS_ERROR, Ordering::SeqCst);
            return;
        }
    };

    let result = runtime.block_on(run_async(config, commands, output, sftp, &status, slots));
    match result {
        Ok(()) => {
            if status.load(Ordering::SeqCst) != STATUS_ERROR {
                status.store(STATUS_DISCONNECTED, Ordering::SeqCst);
            }
        }
        Err(run_error) => {
            if run_error.downcast_ref::<PassphraseRequired>().is_some() {
                error.kind.store(ERROR_KIND_PASSPHRASE, Ordering::SeqCst);
            }
            let detail = error
                .message
                .lock()
                .ok()
                .and_then(|value| value.clone())
                .unwrap_or_else(|| run_error.to_string());
            store_error(&error, detail);
            status.store(STATUS_ERROR, Ordering::SeqCst);
        }
    }
}

async fn run_async(
    config: SshConfig,
    mut commands: tokio_mpsc::UnboundedReceiver<Command>,
    output: mpsc::Sender<Vec<u8>>,
    sftp: tokio_mpsc::UnboundedReceiver<SftpRequest>,
    status: &Arc<AtomicU8>,
    slots: WorkerSlots,
) -> Result<()> {
    let reason = Arc::new(Mutex::new(None));
    let target_handler = ClientHandler {
        host: config.host.clone(),
        port: config.port,
        reason: Arc::clone(&reason),
        host_keys: slots.host_keys,
        known_hosts_path: config.known_hosts_path.clone(),
    };
    let client_config = Arc::new(client::Config {
        inactivity_timeout: Some(Duration::from_secs(60)),
        keepalive_interval: config.keepalive_interval,
        preferred: preferred_algorithms(config.legacy_algorithms),
        ..client::Config::default()
    });

    // `jump_session` must stay alive for the whole target session: the
    // direct-tcpip channel it owns carries the target's SSH stream.
    let mut jump_session = if let Some(jump) = &config.jump {
        let jump_handler = ClientHandler {
            host: jump.host.clone(),
            port: jump.port,
            reason: Arc::clone(&reason),
            host_keys: HostKeySlots::default(),
            known_hosts_path: config.known_hosts_path.clone(),
        };
        let mut session = client::connect(
            Arc::clone(&client_config),
            (jump.host.as_str(), jump.port),
            jump_handler,
        )
        .await
        .with_context(|| format!("could not connect to jump host {}:{}", jump.host, jump.port))?;
        authenticate(&mut session, &jump.username, &jump.auth).await?;
        Some(session)
    } else {
        None
    };

    let mut session = if let Some(jump) = jump_session.as_mut() {
        let channel = jump
            .channel_open_direct_tcpip(config.host.clone(), u32::from(config.port), "127.0.0.1", 0)
            .await
            .with_context(|| {
                format!(
                    "could not open a direct-tcpip channel to {}:{} through the jump host",
                    config.host, config.port
                )
            })?;
        client::connect_stream(
            Arc::clone(&client_config),
            channel.into_stream(),
            target_handler,
        )
        .await
        .with_context(|| {
            reason
                .lock()
                .ok()
                .and_then(|value| value.clone())
                .unwrap_or_else(|| format!("could not connect to {}:{}", config.host, config.port))
        })?
    } else {
        client::connect(
            Arc::clone(&client_config),
            (config.host.as_str(), config.port),
            target_handler,
        )
        .await
        .with_context(|| {
            reason
                .lock()
                .ok()
                .and_then(|value| value.clone())
                .unwrap_or_else(|| format!("could not connect to {}:{}", config.host, config.port))
        })?
    };

    authenticate(&mut session, &config.username, &config.auth).await?;

    match open_sftp(&session).await {
        Ok(sftp_session) => {
            tokio::spawn(sftp_worker(sftp_session, sftp));
        }
        Err(error) => {
            let message = format!("SFTP non disponibile: {error}");
            tokio::spawn(sftp_error_worker(sftp, message));
        }
    }

    if config.tmux_session.is_some() {
        let version = remote_tmux_version(&session).await;
        slots
            .tmux_available
            .store(version.is_some(), Ordering::SeqCst);
        slots.tmux_wheel.store(
            version.is_some() && tmux_supports_copy_mode_wheel(version.as_deref()),
            Ordering::SeqCst,
        );
    }

    let channel = session
        .channel_open_session()
        .await
        .context("could not open SSH session channel")?;
    channel
        .request_pty(false, &config.term, config.cols, config.rows, 0, 0, &[])
        .await
        .context("could not request a remote PTY")?;

    if let Some(session_name) = config.tmux_session.as_deref() {
        let legacy_name = session_name.replacen("scampi-", "remmona-", 1);
        let command = if config.legacy_tmux {
            format!(
                "if command -v tmux >/dev/null 2>&1; then \
                 if tmux has-session -t {legacy_name} 2>/dev/null; then exec tmux attach-session -t {legacy_name}; \
                 elif tmux has-session -t {session_name} 2>/dev/null; then exec tmux attach-session -t {session_name}; \
                 else exec tmux new-session -As {session_name}; fi; \
                 else exec \"${{SHELL:-/bin/sh}}\" -l; fi"
            )
        } else {
            format!(
                "if command -v tmux >/dev/null 2>&1; then exec tmux new-session -As {session_name}; else exec \"${{SHELL:-/bin/sh}}\" -l; fi"
            )
        };
        channel
            .exec(true, command)
            .await
            .context("could not start tmux session")?;
    } else {
        channel
            .request_shell(true)
            .await
            .context("could not request a remote shell")?;
    }

    status.store(STATUS_CONNECTED, Ordering::SeqCst);
    let (mut read_half, write_half) = channel.split();
    let (tunnel_open_tx, mut tunnel_open_rx) = tokio_mpsc::unbounded_channel::<TunnelOpen>();
    let mut tunnel_tasks: std::collections::HashMap<u16, tokio::task::JoinHandle<()>> =
        std::collections::HashMap::new();
    let mut tunnel_counters: std::collections::HashMap<u16, Arc<TunnelCounters>> =
        std::collections::HashMap::new();
    let mut tunnel_connections: std::collections::HashMap<u16, Vec<tokio::task::JoinHandle<()>>> =
        std::collections::HashMap::new();

    loop {
        tokio::select! {
            command = commands.recv() => {
                match command {
                    Some(Command::Write(data)) => {
                        write_half.data_bytes(data).await.context("SSH write failed")?;
                    }
                    Some(Command::Resize { cols, rows }) => {
                        write_half
                            .window_change(cols, rows, 0, 0)
                            .await
                            .context("SSH resize failed")?;
                    }
                    Some(Command::Scroll { lines }) => {
                        if let Some(session_name) = config.tmux_session.as_deref() {
                            if let Some(command) =
                                tmux_scroll_command(session_name, config.legacy_tmux, lines)
                            {
                                if let Ok(extra) = session.channel_open_session().await {
                                    let _ = extra.exec(true, command).await;
                                    let _ = extra.close().await;
                                }
                            }
                        }
                    }
                    Some(Command::Exec { command, reply }) => {
                        match session.channel_open_session().await {
                            Ok(mut channel) => {
                                let exec = channel.exec(true, command).await;
                                match exec {
                                    Err(error) => {
                                        let _ = reply.send(Err(error.to_string()));
                                    }
                                    Ok(()) => {
                                        tokio::spawn(async move {
                                            let mut output = Vec::new();
                                            while let Some(message) = channel.wait().await {
                                                match message {
                                                    ChannelMsg::Data { data } => {
                                                        output.extend_from_slice(&data);
                                                    }
                                                    ChannelMsg::ExtendedData { data, .. } => {
                                                        output.extend_from_slice(&data);
                                                    }
                                                    ChannelMsg::Eof | ChannelMsg::Close => break,
                                                    _ => {}
                                                }
                                                if output.len() > 256 * 1024 {
                                                    break;
                                                }
                                            }
                                            let _ = reply.send(Ok(
                                                String::from_utf8_lossy(&output).into_owned()
                                            ));
                                        });
                                    }
                                }
                            }
                            Err(error) => {
                                let _ = reply.send(Err(error.to_string()));
                            }
                        }
                    }
                    Some(Command::OpenSftp { reply }) => {
                        match open_sftp(&session).await {
                            Ok(sftp_session) => {
                                let (sender, receiver) = tokio_mpsc::unbounded_channel();
                                tokio::spawn(sftp_worker(sftp_session, receiver));
                                let _ = reply.send(Ok(SftpClient { sender }));
                            }
                            Err(error) => {
                                let _ = reply.send(Err(error.to_string()));
                            }
                        }
                    }
                    Some(Command::CreateTunnel { local_port, remote_host, remote_port, reply }) => {
                        let result = async {
                            let listener = tokio::net::TcpListener::bind(("127.0.0.1", local_port))
                                .await
                                .map_err(|e| format!("bind 127.0.0.1:{local_port}: {e}"))?;
                            let actual = listener.local_addr().map_err(|e| e.to_string())?.port();
                            let open_tx = tunnel_open_tx.clone();
                            let counters = Arc::new(TunnelCounters::default());
                            let task_counters = counters.clone();
                            let task = tokio::spawn(async move {
                                loop {
                                    let Ok((socket, _)) = listener.accept().await else { break };
                                    if open_tx
                                        .send(TunnelOpen {
                                            local_port: actual,
                                            socket,
                                            remote_host: remote_host.clone(),
                                            remote_port,
                                            counters: task_counters.clone(),
                                        })
                                        .is_err()
                                    {
                                        break;
                                    }
                                }
                            });
                            Ok::<(u16, tokio::task::JoinHandle<()>, Arc<TunnelCounters>), String>((
                                actual, task, counters,
                            ))
                        }
                        .await;
                        match result {
                            Ok((actual, task, counters)) => {
                                tunnel_tasks.insert(actual, task);
                                tunnel_counters.insert(actual, counters);
                                let _ = reply.send(Ok(actual));
                            }
                            Err(error) => {
                                let _ = reply.send(Err(error));
                            }
                        }
                    }
                    Some(Command::CloseTunnel { local_port, reply }) => {
                        let found = tunnel_tasks.remove(&local_port);
                        tunnel_counters.remove(&local_port);
                        if let Some(handles) = tunnel_connections.remove(&local_port) {
                            for handle in handles {
                                handle.abort();
                            }
                        }
                        if let Some(task) = found {
                            task.abort();
                            let _ = reply.send(true);
                        } else {
                            let _ = reply.send(false);
                        }
                    }
                    Some(Command::TunnelStats { local_port, reply }) => {
                        let traffic = tunnel_counters.get(&local_port).map(|counters| TunnelTraffic {
                            bytes_in: counters.bytes_in.load(Ordering::Relaxed),
                            bytes_out: counters.bytes_out.load(Ordering::Relaxed),
                        });
                        let _ = reply.send(traffic);
                    }
                    Some(Command::OpenShell(child)) => {
                        match start_child_shell(&session, &config.term, &child).await {
                            Ok(channel) => {
                                child.status.store(STATUS_CONNECTED, Ordering::SeqCst);
                                tokio::spawn(child_shell_pump(channel, child));
                            }
                            Err(error) => child.fail(format!("{error:#}")),
                        }
                    }
                    Some(Command::Close) | None => {
                        let _ = write_half.eof().await;
                        let _ = write_half.close().await;
                        break;
                    }
                }
            }
            open = tunnel_open_rx.recv() => {
                if let Some(open) = open {
                    let session_ref = &session;
                    if let Ok(channel) = session_ref
                        .channel_open_direct_tcpip(
                            open.remote_host,
                            u32::from(open.remote_port),
                            "127.0.0.1",
                            0,
                        )
                        .await
                    {
                        let counters = open.counters.clone();
                        let local_port = open.local_port;
                        let socket = open.socket;
                        let stream = channel.into_stream();
                        let handle = tokio::spawn(async move {
                            let (mut socket_read, mut socket_write) = tokio::io::split(socket);
                            let (mut stream_read, mut stream_write) = tokio::io::split(stream);
                            let out_counters = counters.clone();
                            let out = async move {
                                let _ = copy_counted(
                                    &mut socket_read,
                                    &mut stream_write,
                                    &out_counters.bytes_out,
                                )
                                .await;
                            };
                            let in_counters = counters.clone();
                            let input = async move {
                                let _ = copy_counted(
                                    &mut stream_read,
                                    &mut socket_write,
                                    &in_counters.bytes_in,
                                )
                                .await;
                            };
                            tokio::join!(out, input);
                        });
                        tunnel_connections
                            .entry(local_port)
                            .or_default()
                            .push(handle);
                    }
                }
            }
            message = read_half.wait() => {
                match message {
                    Some(ChannelMsg::Data { data } | ChannelMsg::ExtendedData { data, .. })
                        if output.send(data.to_vec()).is_err() =>
                    {
                        break;
                    }
                    Some(ChannelMsg::Eof | ChannelMsg::Close) | None => break,
                    _ => {}
                }
            }
        }
    }

    for (_, task) in tunnel_tasks {
        task.abort();
    }
    for (_, handles) in tunnel_connections {
        for handle in handles {
            handle.abort();
        }
    }
    let _ = session
        .disconnect(Disconnect::ByApplication, "", "en")
        .await;
    Ok(())
}

/// The key could not be decrypted: the UI should ask for a passphrase.
#[derive(Debug)]
struct PassphraseRequired {
    path: PathBuf,
    incorrect: bool,
}

impl std::fmt::Display for PassphraseRequired {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        if self.incorrect {
            write!(
                formatter,
                "passphrase non valida per la chiave {}",
                self.path.display()
            )
        } else {
            write!(
                formatter,
                "la chiave {} è cifrata: inserisci la passphrase",
                self.path.display()
            )
        }
    }
}

impl std::error::Error for PassphraseRequired {}

/// Load a private key like `russh::keys::load_secret_key`, but report a
/// missing or wrong passphrase with a typed error so the bridge can expose
/// `ERROR_KIND_PASSPHRASE` and the UI can prompt and retry.
fn load_private_key(path: &Path, passphrase: Option<&str>) -> Result<PrivateKey> {
    let passphrase = passphrase.filter(|value| !value.is_empty());
    let result = load_secret_key(path, passphrase);
    match result {
        Ok(key) => Ok(key),
        Err(russh::keys::Error::KeyIsEncrypted) => Err(PassphraseRequired {
            path: path.to_path_buf(),
            incorrect: false,
        }
        .into()),
        Err(error) => {
            // A passphrase was supplied and the key still failed to decrypt:
            // prompt again rather than reporting a corrupt key.
            let encrypted = matches!(
                load_secret_key(path, None),
                Err(russh::keys::Error::KeyIsEncrypted)
            );
            if passphrase.is_some() && encrypted {
                Err(PassphraseRequired {
                    path: path.to_path_buf(),
                    incorrect: true,
                }
                .into())
            } else {
                Err(error).with_context(|| format!("could not load SSH key {}", path.display()))
            }
        }
    }
}

async fn authenticate(
    session: &mut client::Handle<ClientHandler>,
    username: &str,
    auth: &SshAuth,
) -> Result<()> {
    let accepted = match auth {
        SshAuth::Password(password) => {
            let result = session
                .authenticate_password(username.to_owned(), password.clone())
                .await
                .context("password authentication failed")?;
            if result.success() {
                true
            } else {
                // Many servers advertise only keyboard-interactive for
                // password logins. Try the same secret before giving up.
                authenticate_keyboard_interactive(session, username, password).await?
            }
        }
        SshAuth::KeyboardInteractive(password) => {
            authenticate_keyboard_interactive(session, username, password).await?
        }
        SshAuth::Key { path, passphrase } => {
            let key = load_private_key(path, passphrase.as_deref())?;
            let hash = session
                .best_supported_rsa_hash()
                .await
                .context("could not negotiate RSA hash")?
                .flatten();
            session
                .authenticate_publickey(
                    username.to_owned(),
                    PrivateKeyWithHashAlg::new(Arc::new(key), hash),
                )
                .await
                .context("public-key authentication failed")?
                .success()
        }
        SshAuth::Agent => authenticate_with_agent(session, username).await?,
    };

    if !accepted {
        bail!("SSH authentication was rejected");
    }
    Ok(())
}

async fn authenticate_keyboard_interactive(
    session: &mut client::Handle<ClientHandler>,
    username: &str,
    password: &str,
) -> Result<bool> {
    use client::KeyboardInteractiveAuthResponse;

    let mut response = session
        .authenticate_keyboard_interactive_start(username.to_owned(), None)
        .await
        .context("keyboard-interactive authentication failed")?;
    for _ in 0..8 {
        match response {
            KeyboardInteractiveAuthResponse::Success => return Ok(true),
            KeyboardInteractiveAuthResponse::Failure { .. } => return Ok(false),
            KeyboardInteractiveAuthResponse::InfoRequest { prompts, .. } => {
                let responses = prompts.iter().map(|_| password.to_owned()).collect();
                response = session
                    .authenticate_keyboard_interactive_respond(responses)
                    .await
                    .context("keyboard-interactive response failed")?;
            }
        }
    }
    Ok(false)
}

#[cfg(unix)]
async fn authenticate_with_agent(
    session: &mut client::Handle<ClientHandler>,
    username: &str,
) -> Result<bool> {
    use russh::keys::agent::client::AgentClient;

    let mut agent = AgentClient::connect_env()
        .await
        .context("could not connect to the SSH agent (SSH_AUTH_SOCK)")?;
    let identities = agent
        .request_identities()
        .await
        .context("could not list SSH agent identities")?;
    if identities.is_empty() {
        bail!("the SSH agent has no identities");
    }

    for identity in identities {
        let public_key = identity.public_key().into_owned();
        let hash = if public_key.algorithm().is_rsa() {
            session
                .best_supported_rsa_hash()
                .await
                .context("could not negotiate RSA hash")?
                .flatten()
        } else {
            None
        };
        let accepted = session
            .authenticate_publickey_with(username.to_owned(), public_key, hash, &mut agent)
            .await
            .map_err(|error| anyhow::anyhow!("SSH agent signing failed: {error}"))?
            .success();
        if accepted {
            return Ok(true);
        }
    }
    Ok(false)
}

#[cfg(not(unix))]
async fn authenticate_with_agent(
    _session: &mut client::Handle<ClientHandler>,
    _username: &str,
) -> Result<bool> {
    bail!("SSH agent authentication is not implemented on this platform");
}

fn preferred_algorithms(legacy: bool) -> Preferred {
    if !legacy {
        return Preferred::DEFAULT;
    }
    let mut preferred = Preferred::DEFAULT.clone();
    let mut kex = preferred.kex.to_vec();
    kex.push(russh::kex::DH_G14_SHA1);
    kex.push(russh::kex::DH_G1_SHA1);
    preferred.kex = Cow::Owned(kex);

    let mut cipher = preferred.cipher.to_vec();
    cipher.push(russh::cipher::AES_128_CBC);
    cipher.push(russh::cipher::AES_192_CBC);
    cipher.push(russh::cipher::AES_256_CBC);
    preferred.cipher = Cow::Owned(cipher);

    let mut mac = preferred.mac.to_vec();
    mac.push(russh::mac::HMAC_SHA1_ETM);
    mac.push(russh::mac::HMAC_SHA1);
    preferred.mac = Cow::Owned(mac);
    preferred
}

fn store_error(error: &SessionError, message: String) {
    if let Ok(mut slot) = error.message.lock() {
        *slot = Some(message);
    }
}

fn tmux_scroll_command(session: &str, legacy: bool, lines: i32) -> Option<String> {
    let count = lines.unsigned_abs().min(500);
    if count == 0 {
        return None;
    }
    let legacy_name = session.replacen("scampi-", "remmona-", 1);
    let sessions: &[&str] = if legacy {
        &[legacy_name.as_str(), session]
    } else {
        &[session]
    };
    let target = sessions
        .iter()
        .map(|name| format!("(tmux has-session -t {name} 2>/dev/null && echo {name})"))
        .collect::<Vec<_>>()
        .join(" || ");
    // `$( (` keeps the space: `$((` would be parsed as arithmetic expansion.
    match lines.cmp(&0) {
        CmpOrdering::Equal => None,
        CmpOrdering::Less => Some(format!(
            "s=$( {target} ); tmux copy-mode -e -t \"$s\" \\; send-keys -t \"$s\" -X -N {count} scroll-up"
        )),
        CmpOrdering::Greater => Some(format!(
            "s=$( {target} ); tmux send-keys -t \"$s\" -X -N {count} scroll-down 2>/dev/null"
        )),
    }
}

/// tmux versions with `send-keys -X` copy-mode commands.
pub fn tmux_supports_copy_mode_wheel(version_output: Option<&str>) -> bool {
    let output = version_output.unwrap_or("");
    let bytes = output.as_bytes();
    let mut index = 0;
    while index + 2 < bytes.len() {
        if bytes[index].is_ascii_digit() {
            let major_start = index;
            while index < bytes.len() && bytes[index].is_ascii_digit() {
                index += 1;
            }
            if index < bytes.len() && bytes[index] == b'.' {
                let major = std::str::from_utf8(&bytes[major_start..index])
                    .ok()
                    .and_then(|value| value.parse::<u32>().ok());
                index += 1;
                let minor_start = index;
                while index < bytes.len() && bytes[index].is_ascii_digit() {
                    index += 1;
                }
                if let Some(major) = major {
                    if index > minor_start {
                        let minor = std::str::from_utf8(&bytes[minor_start..index])
                            .ok()
                            .and_then(|value| value.parse::<u32>().ok());
                        if let Some(minor) = minor {
                            return (major, minor) >= (2, 4);
                        }
                    }
                }
            }
        } else {
            index += 1;
        }
    }
    true
}

pub fn tmux_diagnostic_command(session: &str) -> String {
    format!(
        "tmux display -t {session} -p 'mode=#{{pane_in_mode}} hist=#{{history_size}} \
alt=#{{alternate_on}} mouse=#{{mouse_any_flag}} cmd=#{{pane_current_command}} \
panes=#{{window_panes}} wins=#{{session_windows}}'"
    )
}

/// Standalone tmux scroll command without the legacy-session wrapper.
pub fn tmux_scroll_simple(session: &str, lines: i32) -> Option<String> {
    let count = lines.unsigned_abs().min(500);
    match lines.cmp(&0) {
        CmpOrdering::Equal => None,
        CmpOrdering::Less => Some(format!(
            "tmux copy-mode -e -t {session} \\; send-keys -t {session} -X -N {count} scroll-up"
        )),
        CmpOrdering::Greater => Some(format!(
            "tmux send-keys -t {session} -X -N {count} scroll-down 2>/dev/null"
        )),
    }
}

/// Mouse wheel event bytes for the remote PTY (SGR or legacy X10).
pub fn wheel_event_bytes(
    up: bool,
    column: i32,
    row: i32,
    columns: i32,
    rows: i32,
    sgr: bool,
) -> Vec<u8> {
    let column = column.max(1).min(columns.max(1));
    let row = row.max(1).min(rows.max(1));
    let button = if up { 64 } else { 65 };
    if sgr {
        format!("\x1b[<{button};{column};{row}M").into_bytes()
    } else {
        vec![
            0x1b,
            b'[',
            b'M',
            (32 + button) as u8,
            (32 + column).min(223) as u8,
            (32 + row).min(223) as u8,
        ]
    }
}

#[derive(Debug, Default)]
pub struct MouseModeTracker {
    pub wants_mouse: bool,
    pub sgr: bool,
}

impl MouseModeTracker {
    pub fn feed(&mut self, data: &[u8]) -> bool {
        if !contains_bytes(data, b"\x1b[?10") {
            return false;
        }
        let last_on = [
            b"\x1b[?1000h".as_slice(),
            b"\x1b[?1002h".as_slice(),
            b"\x1b[?1003h".as_slice(),
        ]
        .iter()
        .filter_map(|needle| rfind_bytes(data, needle).map(|index| index as i64))
        .max()
        .unwrap_or(-1);
        let last_off = [
            b"\x1b[?1000l".as_slice(),
            b"\x1b[?1002l".as_slice(),
            b"\x1b[?1003l".as_slice(),
        ]
        .iter()
        .filter_map(|needle| rfind_bytes(data, needle).map(|index| index as i64))
        .max()
        .unwrap_or(-1);
        let changed = match last_on.cmp(&last_off) {
            CmpOrdering::Greater => {
                let changed = !self.wants_mouse;
                self.wants_mouse = true;
                changed
            }
            CmpOrdering::Less => {
                let changed = self.wants_mouse;
                self.wants_mouse = false;
                changed
            }
            CmpOrdering::Equal => false,
        };
        let sgr_on = rfind_bytes(data, b"\x1b[?1006h")
            .map(|index| index as i64)
            .unwrap_or(-1);
        let sgr_off = rfind_bytes(data, b"\x1b[?1006l")
            .map(|index| index as i64)
            .unwrap_or(-1);
        match sgr_on.cmp(&sgr_off) {
            CmpOrdering::Greater => self.sgr = true,
            CmpOrdering::Less => self.sgr = false,
            CmpOrdering::Equal => {}
        }
        changed
    }
}

fn contains_bytes(haystack: &[u8], needle: &[u8]) -> bool {
    haystack
        .windows(needle.len())
        .any(|window| window == needle)
}

fn rfind_bytes(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    haystack
        .windows(needle.len())
        .rposition(|window| window == needle)
}

type PumpResult = Option<(i32, String, String)>;

struct PumpState {
    pending: i32,
    active: bool,
    stopped: bool,
    logged_first: bool,
    warned_fail: bool,
}

/// Coalesce wheel events so at most one tmux command is in flight.
pub struct TmuxScrollPump {
    session: String,
    runner: Arc<dyn Fn(&str) -> PumpResult + Send + Sync>,
    state: Arc<Mutex<PumpState>>,
}

impl TmuxScrollPump {
    pub fn new<F>(session: impl Into<String>, runner: F) -> Self
    where
        F: Fn(&str) -> PumpResult + Send + Sync + 'static,
    {
        Self {
            session: session.into(),
            runner: Arc::new(runner),
            state: Arc::new(Mutex::new(PumpState {
                pending: 0,
                active: false,
                stopped: false,
                logged_first: false,
                warned_fail: false,
            })),
        }
    }

    pub fn push(&self, lines: i32) {
        let mut state = self.state.lock().expect("tmux pump state");
        if state.stopped {
            return;
        }
        state.pending += lines;
        if state.active {
            return;
        }
        state.active = true;
        drop(state);
        let session = self.session.clone();
        let runner = Arc::clone(&self.runner);
        let state = Arc::clone(&self.state);
        thread::spawn(move || drain_pump(&session, runner, state));
    }

    pub fn stop(&self) {
        let mut state = self.state.lock().expect("tmux pump state");
        state.stopped = true;
        state.pending = 0;
    }

    pub fn is_active(&self) -> bool {
        self.state.lock().expect("tmux pump state").active
    }
}

fn drain_pump(
    session: &str,
    runner: Arc<dyn Fn(&str) -> PumpResult + Send + Sync>,
    state: Arc<Mutex<PumpState>>,
) {
    loop {
        let lines = {
            let mut state = state.lock().expect("tmux pump state");
            let lines = state.pending;
            state.pending = 0;
            if lines == 0 || state.stopped {
                state.active = false;
                return;
            }
            lines
        };
        let Some(command) = tmux_scroll_simple(session, lines) else {
            continue;
        };
        let result =
            match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| runner(&command))) {
                Ok(result) => result,
                Err(_) => {
                    let mut state = state.lock().expect("tmux pump state");
                    state.pending = 0;
                    state.active = false;
                    return;
                }
            };
        let Some((code, _stdout, _stderr)) = result else {
            continue;
        };
        let mut state = state.lock().expect("tmux pump state");
        if code == 0 && !state.logged_first {
            state.logged_first = true;
            drop(state);
            let _ = runner(&tmux_diagnostic_command(session));
        } else if code != 0 && lines < 0 && !state.warned_fail {
            state.warned_fail = true;
        }
    }
}

/// `tmux -V` output when tmux is on the exec PATH (the lookup the attach
/// command uses), `None` when it is missing or the probe times out.
async fn remote_tmux_version(session: &client::Handle<ClientHandler>) -> Option<String> {
    let probe = async {
        let mut channel = session.channel_open_session().await.ok()?;
        channel.exec(true, "tmux -V").await.ok()?;
        let mut output = Vec::new();
        let mut exit_status = None;
        while let Some(message) = channel.wait().await {
            match message {
                ChannelMsg::Data { data } => output.extend_from_slice(&data),
                ChannelMsg::ExitStatus { exit_status: code } => exit_status = Some(code),
                ChannelMsg::Close => break,
                _ => {}
            }
        }
        (exit_status == Some(0)).then(|| String::from_utf8_lossy(&output).trim().to_owned())
    };
    tokio::time::timeout(Duration::from_secs(5), probe)
        .await
        .ok()
        .flatten()
}

async fn start_child_shell(
    session: &client::Handle<ClientHandler>,
    term: &str,
    child: &ChildShell,
) -> Result<russh::Channel<client::Msg>> {
    let channel = session
        .channel_open_session()
        .await
        .context("could not open SSH session channel")?;
    channel
        .request_pty(false, term, child.cols, child.rows, 0, 0, &[])
        .await
        .context("could not request a remote PTY")?;
    match child.start_dir.as_deref() {
        Some(directory) => channel
            .exec(true, child_shell_command(directory))
            .await
            .context("could not start the remote shell")?,
        None => channel
            .request_shell(true)
            .await
            .context("could not request a remote shell")?,
    }
    Ok(channel)
}

/// Serve one child shell: terminal traffic stays on its own channel, every
/// other request goes to the parent connection's worker. Ends (and marks the
/// child disconnected via `ChildShell::drop`) when the channel or child closes.
async fn child_shell_pump(channel: russh::Channel<client::Msg>, mut child: Box<ChildShell>) {
    let (mut read_half, write_half) = channel.split();
    loop {
        tokio::select! {
            command = child.commands.recv() => {
                match command {
                    Some(Command::Write(data)) => {
                        if write_half.data_bytes(data).await.is_err() {
                            break;
                        }
                    }
                    Some(Command::Resize { cols, rows }) => {
                        if write_half.window_change(cols, rows, 0, 0).await.is_err() {
                            break;
                        }
                    }
                    Some(Command::Scroll { .. }) => {}
                    Some(Command::Close) | None => {
                        let _ = write_half.eof().await;
                        let _ = write_half.close().await;
                        break;
                    }
                    Some(other) => {
                        if child.parent.send(other).is_err() {
                            break;
                        }
                    }
                }
            }
            message = read_half.wait() => {
                match message {
                    Some(ChannelMsg::Data { data } | ChannelMsg::ExtendedData { data, .. })
                        if child.output.send(data.to_vec()).is_err() =>
                    {
                        break;
                    }
                    Some(ChannelMsg::Eof | ChannelMsg::Close) | None => break,
                    _ => {}
                }
            }
        }
    }
}

async fn open_sftp(session: &client::Handle<ClientHandler>) -> Result<SftpSession> {
    let channel = session
        .channel_open_session()
        .await
        .context("could not open SFTP channel")?;
    channel
        .request_subsystem(true, "sftp")
        .await
        .context("could not request the SFTP subsystem")?;
    SftpSession::new(channel.into_stream())
        .await
        .map_err(|error| anyhow::anyhow!("could not initialize SFTP: {error}"))
}

async fn sftp_error_worker(
    mut requests: tokio_mpsc::UnboundedReceiver<SftpRequest>,
    message: String,
) {
    while let Some(request) = requests.recv().await {
        request.fail(&message);
    }
}

async fn sftp_worker(sftp: SftpSession, mut requests: tokio_mpsc::UnboundedReceiver<SftpRequest>) {
    while let Some(request) = requests.recv().await {
        match request {
            SftpRequest::List { path, reply } => {
                let result = async {
                    let directory = sftp.canonicalize(path).await.map_err(|e| e.to_string())?;
                    let mut entries = Vec::new();
                    for entry in sftp
                        .read_dir(directory.as_str())
                        .await
                        .map_err(|e| e.to_string())?
                    {
                        let name = entry.file_name();
                        if !is_safe_entry_name(&name) {
                            continue;
                        }
                        let metadata = entry.metadata();
                        entries.push(SftpEntry {
                            name,
                            path: entry.path(),
                            size: metadata.size.unwrap_or(0),
                            is_dir: metadata.is_dir(),
                            is_symlink: metadata.is_symlink(),
                            permissions: permissions_string(metadata.permissions),
                            modified: metadata.mtime.map(u64::from),
                        });
                    }
                    sort_entries(&mut entries);
                    Ok(SftpListing {
                        path: directory,
                        entries,
                    })
                }
                .await;
                let _ = reply.send(result);
            }
            SftpRequest::Mkdir { path, reply } => {
                let result = sftp.create_dir(&path).await.map_err(|e| e.to_string());
                let _ = reply.send(result);
            }
            SftpRequest::Chmod { path, mode, reply } => {
                let metadata = russh_sftp::protocol::FileAttributes {
                    permissions: Some(mode & 0o7777),
                    ..Default::default()
                };
                let result = sftp
                    .set_metadata(&path, metadata)
                    .await
                    .map_err(|e| e.to_string());
                let _ = reply.send(result);
            }
            SftpRequest::Rename { old, new, reply } => {
                let result = sftp.rename(&old, &new).await.map_err(|e| e.to_string());
                let _ = reply.send(result);
            }
            SftpRequest::Delete { path, reply } => {
                let result = remove_recursive(&sftp, &path).await;
                let _ = reply.send(result);
            }
            SftpRequest::CreateFile { path, reply } => {
                let result = async {
                    // EXCLUDE makes the server fail on existing paths, so an
                    // existing file is never truncated.
                    let mut file = sftp
                        .open_with_flags(
                            &path,
                            OpenFlags::CREATE | OpenFlags::EXCLUDE | OpenFlags::WRITE,
                        )
                        .await
                        .map_err(|e| format!("{path}: {e}"))?;
                    file.shutdown().await.map_err(|e| format!("{path}: {e}"))
                }
                .await;
                let _ = reply.send(result);
            }
            SftpRequest::Symlink {
                link,
                target,
                reply,
            } => {
                // OpenSSH's sftp-server reverses SSH_FXP_SYMLINK arguments
                // (documented in OpenSSH's PROTOCOL file): it reads the
                // target first. russh-sftp writes its first argument first,
                // so the target goes first to create `link` -> `target`.
                let result = sftp
                    .symlink(&target, &link)
                    .await
                    .map_err(|e| format!("{link}: {e}"));
                let _ = reply.send(result);
            }
            SftpRequest::Upload {
                local,
                remote,
                reply,
            } => {
                let result = async {
                    let bytes = tokio::fs::read(&local)
                        .await
                        .map_err(|e| format!("{}: {e}", local.display()))?;
                    sftp.write(&remote, &bytes).await.map_err(|e| e.to_string())
                }
                .await;
                let _ = reply.send(result);
            }
            SftpRequest::Download {
                remote,
                local,
                reply,
            } => {
                let result = async {
                    let bytes = sftp.read(&remote).await.map_err(|e| e.to_string())?;
                    if let Some(parent) = local.parent() {
                        tokio::fs::create_dir_all(parent)
                            .await
                            .map_err(|e| format!("{}: {e}", parent.display()))?;
                    }
                    tokio::fs::write(&local, bytes)
                        .await
                        .map_err(|e| format!("{}: {e}", local.display()))
                }
                .await;
                let _ = reply.send(result);
            }
            SftpRequest::Paste { items, reply } => {
                let result = upload_paste_items(&sftp, items).await;
                let _ = reply.send(result);
            }
            SftpRequest::Transfer {
                kind,
                local,
                remote,
                progress,
            } => {
                if progress.is_cancelled() {
                    progress.fail("annullato");
                    continue;
                }
                match transfer_file(&sftp, kind, &local, &remote, &progress).await {
                    Ok(()) if progress.is_cancelled() => progress.fail("annullato"),
                    Ok(()) => progress.finish(),
                    Err(error) => {
                        if progress.is_cancelled() {
                            progress.fail("annullato");
                        } else {
                            progress.fail(error);
                        }
                    }
                }
            }
        }
    }
}

/// Directories first, then by name ignoring case (ties broken by exact name),
/// matching the local pane's `QDir::DirsFirst | Name | IgnoreCase` order.
fn sort_entries(entries: &mut [SftpEntry]) {
    entries.sort_by(|a, b| {
        b.is_dir
            .cmp(&a.is_dir)
            .then_with(|| {
                a.name
                    .chars()
                    .flat_map(char::to_lowercase)
                    .cmp(b.name.chars().flat_map(char::to_lowercase))
            })
            .then_with(|| a.name.cmp(&b.name))
    });
}

async fn transfer_file(
    sftp: &SftpSession,
    kind: TransferKind,
    local: &Path,
    remote: &str,
    progress: &TransferProgress,
) -> std::result::Result<(), String> {
    match kind {
        TransferKind::Upload => upload_file(sftp, local, remote, progress).await,
        TransferKind::Download => download_file(sftp, remote, local, progress).await,
    }
}

async fn upload_file(
    sftp: &SftpSession,
    local: &Path,
    remote: &str,
    progress: &TransferProgress,
) -> std::result::Result<(), String> {
    let mut source = tokio::fs::File::open(local)
        .await
        .map_err(|error| format!("{}: {error}", local.display()))?;
    let size = source
        .metadata()
        .await
        .map_err(|error| format!("{}: {error}", local.display()))?
        .len();
    progress.set_total(size);
    let mut target = sftp
        .open_with_flags(
            remote,
            OpenFlags::WRITE | OpenFlags::CREATE | OpenFlags::TRUNCATE,
        )
        .await
        .map_err(|error| format!("{remote}: {error}"))?;

    let mut buffer = vec![0u8; 64 * 1024];
    loop {
        if progress.is_cancelled() {
            let _ = sftp.remove_file(remote).await;
            return Err("annullato".to_owned());
        }
        let read = source
            .read(&mut buffer)
            .await
            .map_err(|error| format!("{}: {error}", local.display()))?;
        if read == 0 {
            break;
        }
        if let Err(error) = target.write_all(&buffer[..read]).await {
            let _ = sftp.remove_file(remote).await;
            return Err(format!("{remote}: {error}"));
        }
        progress.add_transferred(read as u64);
    }
    target
        .shutdown()
        .await
        .map_err(|error| format!("{remote}: {error}"))?;
    Ok(())
}

async fn download_file(
    sftp: &SftpSession,
    remote: &str,
    local: &Path,
    progress: &TransferProgress,
) -> std::result::Result<(), String> {
    let metadata = sftp
        .metadata(remote)
        .await
        .map_err(|error| format!("{remote}: {error}"))?;
    progress.set_total(metadata.size.unwrap_or(0));
    let mut source = sftp
        .open(remote)
        .await
        .map_err(|error| format!("{remote}: {error}"))?;
    if let Some(parent) = local.parent() {
        tokio::fs::create_dir_all(parent)
            .await
            .map_err(|error| format!("{}: {error}", parent.display()))?;
    }
    let mut target = tokio::fs::File::create(local)
        .await
        .map_err(|error| format!("{}: {error}", local.display()))?;

    let mut buffer = vec![0u8; 64 * 1024];
    loop {
        if progress.is_cancelled() {
            drop(target);
            let _ = tokio::fs::remove_file(local).await;
            return Err("annullato".to_owned());
        }
        let read = source
            .read(&mut buffer)
            .await
            .map_err(|error| format!("{remote}: {error}"))?;
        if read == 0 {
            break;
        }
        if let Err(error) = target.write_all(&buffer[..read]).await {
            drop(target);
            let _ = tokio::fs::remove_file(local).await;
            return Err(format!("{}: {error}", local.display()));
        }
        progress.add_transferred(read as u64);
    }
    target
        .shutdown()
        .await
        .map_err(|error| format!("{}: {error}", local.display()))?;
    Ok(())
}

async fn upload_paste_items(
    sftp: &SftpSession,
    items: Vec<PasteItem>,
) -> std::result::Result<Vec<String>, String> {
    if items.is_empty() {
        return Ok(Vec::new());
    }
    let home = sftp
        .canonicalize(".")
        .await
        .map_err(|error| format!("home remota: {error}"))?;
    let directory = format!("{}/.cache/scampi/paste", home.trim_end_matches('/'));
    ensure_remote_dir(sftp, &directory).await?;

    let mut paths = Vec::with_capacity(items.len());
    for item in items {
        if item.name.is_empty()
            || item.name == "."
            || item.name == ".."
            || item.name.contains('/')
            || item.name.contains('\\')
        {
            return Err(format!("nome file non valido: {:?}", item.name));
        }
        let bytes = match (item.data, item.local_path) {
            (Some(data), _) => data,
            (None, Some(path)) => tokio::fs::read(&path)
                .await
                .map_err(|error| format!("{}: {error}", path.display()))?,
            (None, None) => return Err(format!("{}: nessun contenuto", item.name)),
        };
        if bytes.len() as u64 > PASTE_MAX_BYTES {
            return Err(format!(
                "{}: troppo grande ({} MB, max {} MB)",
                item.name,
                bytes.len() / 1024 / 1024,
                PASTE_MAX_BYTES / 1024 / 1024
            ));
        }
        let remote = format!("{directory}/{}", item.name);
        sftp.write(&remote, &bytes)
            .await
            .map_err(|error| format!("upload {}: {error}", item.name))?;
        if let Err(error) = sftp
            .set_metadata(
                &remote,
                russh_sftp::protocol::FileAttributes {
                    permissions: Some(0o600),
                    ..Default::default()
                },
            )
            .await
        {
            let _ = sftp.remove_file(&remote).await;
            return Err(format!("permessi {}: {error}", item.name));
        }
        paths.push(remote);
    }

    prune_paste_dir(sftp, &directory).await;
    Ok(paths)
}

async fn ensure_remote_dir(sftp: &SftpSession, path: &str) -> std::result::Result<(), String> {
    let absolute = path.starts_with('/');
    let parts: Vec<&str> = path.split('/').filter(|part| !part.is_empty()).collect();
    let mut current = String::new();
    for (index, part) in parts.iter().enumerate() {
        if current.is_empty() && !absolute {
            current.push_str(part);
        } else {
            current.push('/');
            current.push_str(part);
        }
        // Existing directories make create_dir fail; that is expected.
        let _ = sftp.create_dir(&current).await;
        // Only the paste directory and its immediate parent are private.
        // Never chmod ancestors such as $HOME or /home.
        if index + 1 >= parts.len().saturating_sub(1) {
            let _ = sftp
                .set_metadata(
                    &current,
                    russh_sftp::protocol::FileAttributes {
                        permissions: Some(0o700),
                        ..Default::default()
                    },
                )
                .await;
        }
    }
    Ok(())
}

async fn prune_paste_dir(sftp: &SftpSession, directory: &str) {
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_secs())
        .unwrap_or(0);
    let cutoff = now.saturating_sub(PASTE_MAX_AGE_SECONDS);
    let Ok(entries) = sftp.read_dir(directory).await else {
        return;
    };
    for entry in entries {
        let name = entry.file_name();
        if name.is_empty() || name.contains('/') || name.contains("..") {
            continue;
        }
        let metadata = entry.metadata();
        if !metadata.is_regular() {
            continue;
        }
        let Some(modified) = metadata.mtime else {
            continue;
        };
        if u64::from(modified) >= cutoff {
            continue;
        }
        let path = format!("{directory}/{name}");
        let _ = sftp.remove_file(&path).await;
    }
}

async fn copy_counted<R, W>(
    reader: &mut R,
    writer: &mut W,
    counter: &AtomicU64,
) -> std::io::Result<()>
where
    R: AsyncRead + Unpin,
    W: AsyncWrite + Unpin,
{
    let mut buffer = vec![0u8; 16 * 1024];
    loop {
        let read = reader.read(&mut buffer).await?;
        if read == 0 {
            break;
        }
        writer.write_all(&buffer[..read]).await?;
        counter.fetch_add(read as u64, Ordering::Relaxed);
    }
    let _ = writer.shutdown().await;
    Ok(())
}

async fn remove_recursive(sftp: &SftpSession, path: &str) -> std::result::Result<(), String> {
    let metadata = sftp.metadata(path).await.map_err(|e| e.to_string())?;
    if metadata.is_dir() {
        let entries = sftp.read_dir(path).await.map_err(|e| e.to_string())?;
        for entry in entries {
            Box::pin(remove_recursive(sftp, &entry.path())).await?;
        }
        sftp.remove_dir(path).await.map_err(|e| e.to_string())
    } else {
        sftp.remove_file(path).await.map_err(|e| e.to_string())
    }
}

/// Sanitize a clipboard/drag filename for use under the remote paste directory.
pub fn sanitize_paste_basename(raw: &str) -> String {
    let normalized = raw.replace('\\', "/");
    let mut base = normalized.rsplit('/').next().unwrap_or_default().to_owned();
    let mut sanitized = String::with_capacity(base.len());
    for c in base.chars() {
        match c {
            'a'..='z' | 'A'..='Z' | '0'..='9' | '.' | '_' | '-' => sanitized.push(c),
            _ if !sanitized.ends_with('_') => sanitized.push('_'),
            _ => {}
        }
    }
    base = sanitized;
    while base.starts_with('.') || base.starts_with('-') || base.starts_with('_') {
        base.remove(0);
    }
    const MAX_LENGTH: usize = 80;
    if base.len() > MAX_LENGTH {
        let extension = base
            .rfind('.')
            .map(|dot| base[dot..].to_owned())
            .filter(|extension| extension.len() <= 16)
            .unwrap_or_default();
        base.truncate(MAX_LENGTH - extension.len());
        base.push_str(&extension);
    }
    if base.is_empty() {
        "file".to_owned()
    } else {
        base
    }
}

/// Remote directory used for pasted files. Scampi intentionally uses its own
/// cache path while preserving Remmona's structure.
pub fn remote_paste_dir(home: &str) -> String {
    format!("{}/.cache/scampi/paste", home.trim_end_matches('/'))
}

/// Build an image/file name for a pasted item.
///
/// `timestamp` is already formatted as `YYYYMMDD-HHMMSS`.
pub fn make_remote_paste_name(
    kind: &str,
    original: &str,
    timestamp: &str,
    token: &str,
) -> std::result::Result<String, String> {
    match kind {
        "image" => Ok(format!("img-{timestamp}-{token}.png")),
        "file" => Ok(format!("{timestamp}-{}", sanitize_paste_basename(original))),
        other => Err(format!("tipo paste non riconosciuto: {other}")),
    }
}

/// Reject traversal or absolute names coming from an SFTP directory listing.
pub fn is_safe_entry_name(name: &str) -> bool {
    !name.is_empty() && !name.contains("..") && !name.starts_with('/') && !name.contains('\\')
}

fn permissions_string(mode: Option<u32>) -> String {
    let mode = mode.unwrap_or(0);
    let mut result = String::with_capacity(10);
    result.push(match mode & 0o170000 {
        0o040000 => 'd',
        0o120000 => 'l',
        _ => '-',
    });
    for shift in [6, 3, 0] {
        result.push(if mode & (0o4 << shift) != 0 { 'r' } else { '-' });
        result.push(if mode & (0o2 << shift) != 0 { 'w' } else { '-' });
        result.push(if mode & (0o1 << shift) != 0 { 'x' } else { '-' });
    }
    result
}

fn receive_sftp<T>(
    receiver: mpsc::Receiver<std::result::Result<T, String>>,
    timeout: Duration,
) -> std::result::Result<T, String> {
    receiver
        .recv_timeout(timeout)
        .map_err(|_| "timeout SFTP".to_owned())?
}

impl SftpRequest {
    fn fail(self, message: &str) {
        let error = message.to_owned();
        match self {
            SftpRequest::List { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Mkdir { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Chmod { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Rename { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Delete { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::CreateFile { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Symlink { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Upload { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Download { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Paste { reply, .. } => {
                let _ = reply.send(Err(error));
            }
            SftpRequest::Transfer { progress, .. } => {
                progress.fail(error);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    #[test]
    fn permissions_string_file_types() {
        assert_eq!(permissions_string(Some(0o040755)), "drwxr-xr-x");
        assert_eq!(permissions_string(Some(0o120777)), "lrwxrwxrwx");
        assert_eq!(permissions_string(Some(0o100644)), "-rw-r--r--");
        assert_eq!(permissions_string(Some(0o140755)), "-rwxr-xr-x");
        assert_eq!(permissions_string(Some(0o060660)), "-rw-rw----");
        assert_eq!(permissions_string(None), "----------");
    }

    /// Runs a generated tmux command through `sh` against a fake `tmux` that
    /// knows the `existing` sessions; returns its non-probe invocations.
    #[cfg(unix)]
    fn run_with_fake_tmux(command: &str, existing: &str) -> String {
        use std::os::unix::fs::PermissionsExt;
        let dir = tempfile::tempdir().unwrap();
        let fake = dir.path().join("tmux");
        std::fs::write(
            &fake,
            "#!/bin/sh\n\
             if [ \"$1\" = has-session ]; then\n\
             for name in $EXISTING; do [ \"$3\" = \"$name\" ] && exit 0; done\n\
             exit 1\n\
             fi\n\
             echo \"$*\" >> \"$LOG\"\n",
        )
        .unwrap();
        std::fs::set_permissions(&fake, std::fs::Permissions::from_mode(0o755)).unwrap();
        let log = dir.path().join("log");
        let path = format!(
            "{}:{}",
            dir.path().display(),
            std::env::var("PATH").unwrap_or_default()
        );
        let status = std::process::Command::new("sh")
            .arg("-c")
            .arg(command)
            .env("PATH", path)
            .env("EXISTING", existing)
            .env("LOG", &log)
            .status()
            .unwrap();
        assert!(status.success(), "{command}");
        std::fs::read_to_string(log).unwrap_or_default()
    }

    #[cfg(unix)]
    #[test]
    fn tmux_scroll_commands_drive_the_attached_session() {
        let up = tmux_scroll_command("scampi-7", false, -5).unwrap();
        assert_eq!(
            run_with_fake_tmux(&up, "scampi-7"),
            "copy-mode -e -t scampi-7 ; send-keys -t scampi-7 -X -N 5 scroll-up\n"
        );
        let legacy = tmux_scroll_command("scampi-7", true, -5).unwrap();
        assert_eq!(
            run_with_fake_tmux(&legacy, "remmona-7 scampi-7"),
            "copy-mode -e -t remmona-7 ; send-keys -t remmona-7 -X -N 5 scroll-up\n"
        );
        assert_eq!(
            run_with_fake_tmux(&legacy, "scampi-7"),
            "copy-mode -e -t scampi-7 ; send-keys -t scampi-7 -X -N 5 scroll-up\n"
        );
        let down = tmux_scroll_command("scampi-7", false, 3).unwrap();
        assert_eq!(
            run_with_fake_tmux(&down, "scampi-7"),
            "send-keys -t scampi-7 -X -N 3 scroll-down\n"
        );
        assert!(tmux_scroll_command("scampi-7", false, 0).is_none());
    }

    #[test]
    fn transfer_progress_tracks_bytes_and_cancellation() {
        let progress = TransferProgress::default();
        progress.set_total(4096);
        progress.add_transferred(1024);
        let snapshot = progress.snapshot();
        assert_eq!(snapshot.total, 4096);
        assert_eq!(snapshot.transferred, 1024);
        assert!(!snapshot.done);

        progress.cancel();
        assert!(progress.snapshot().cancelled);

        progress.finish();
        assert!(progress.snapshot().done);

        let failed = TransferProgress::default();
        failed.fail("boom");
        let snapshot = failed.snapshot();
        assert!(snapshot.done);
        assert_eq!(snapshot.error.as_deref(), Some("boom"));
    }

    #[test]
    fn tmux_copy_mode_version_detection() {
        assert!(tmux_supports_copy_mode_wheel(Some("tmux 3.4")));
        assert!(tmux_supports_copy_mode_wheel(Some("tmux 3.3a")));
        assert!(tmux_supports_copy_mode_wheel(Some("tmux 2.4")));
        assert!(!tmux_supports_copy_mode_wheel(Some("tmux 2.3")));
        assert!(!tmux_supports_copy_mode_wheel(Some("tmux 1.8")));
        assert!(tmux_supports_copy_mode_wheel(Some("tmux next-3.6")));
        assert!(tmux_supports_copy_mode_wheel(Some("tmux master")));
        assert!(tmux_supports_copy_mode_wheel(Some("")));
        assert!(tmux_supports_copy_mode_wheel(None));
    }

    #[test]
    fn tmux_simple_scroll_commands_match_remmona() {
        assert_eq!(
            tmux_scroll_simple("remmona-3", -5).unwrap(),
            "tmux copy-mode -e -t remmona-3 \\; send-keys -t remmona-3 -X -N 5 scroll-up"
        );
        assert_eq!(
            tmux_scroll_simple("remmona-3", 10).unwrap(),
            "tmux send-keys -t remmona-3 -X -N 10 scroll-down 2>/dev/null"
        );
        assert!(tmux_scroll_simple("remmona-1", 0).is_none());
        assert!(
            tmux_scroll_simple("remmona-1", -9999)
                .unwrap()
                .contains("-N 500 ")
        );
    }

    #[test]
    fn tmux_wheel_bytes_match_sgr_and_x10() {
        assert_eq!(
            wheel_event_bytes(true, 10, 5, 80, 24, true),
            b"\x1b[<64;10;5M"
        );
        assert_eq!(
            wheel_event_bytes(false, 10, 5, 80, 24, true),
            b"\x1b[<65;10;5M"
        );
        assert_eq!(
            wheel_event_bytes(true, 999, 999, 80, 24, true),
            b"\x1b[<64;80;24M"
        );
        assert_eq!(
            wheel_event_bytes(true, 0, -3, 80, 24, true),
            b"\x1b[<64;1;1M"
        );
        assert_eq!(
            wheel_event_bytes(true, 1, 1, 80, 24, false),
            vec![0x1b, b'[', b'M', 32 + 64, 33, 33]
        );
    }

    #[test]
    fn mouse_mode_tracker_handles_enable_disable_and_sgr() {
        let mut tracker = MouseModeTracker::default();
        assert!(!tracker.feed(b"output normale"));
        assert!(tracker.feed(b"\x1b[?1002h\x1b[?1006h"));
        assert!(tracker.wants_mouse);
        assert!(tracker.sgr);
        assert!(tracker.feed(b"\x1b[?1002l\x1b[?1006l"));
        assert!(!tracker.wants_mouse);
        assert!(!tracker.sgr);

        let mut tracker = MouseModeTracker::default();
        assert!(!tracker.feed(b"\x1b[?1002h del testo \x1b[?1002l"));
        assert!(!tracker.wants_mouse);

        let mut tracker = MouseModeTracker::default();
        tracker.feed(b"\x1b[?1000h");
        assert!(tracker.wants_mouse);
        assert!(!tracker.sgr);
    }

    fn wait_pump_idle(pump: &TmuxScrollPump) {
        for _ in 0..400 {
            if !pump.is_active() {
                return;
            }
            thread::sleep(Duration::from_millis(5));
        }
        panic!("pump still active");
    }

    #[test]
    fn tmux_pump_single_push_and_coalescing() {
        let commands = Arc::new(Mutex::new(Vec::<String>::new()));
        let recorded = Arc::clone(&commands);
        let pump = TmuxScrollPump::new("remmona-1", move |command: &str| {
            recorded.lock().unwrap().push(command.to_owned());
            None
        });
        pump.push(-5);
        wait_pump_idle(&pump);
        assert_eq!(
            commands.lock().unwrap().as_slice(),
            [tmux_scroll_simple("remmona-1", -5).unwrap()]
        );

        let first_started = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let release = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let commands = Arc::new(Mutex::new(Vec::<String>::new()));
        let recorded = Arc::clone(&commands);
        let started = Arc::clone(&first_started);
        let released = Arc::clone(&release);
        let pump = TmuxScrollPump::new("remmona-1", move |command: &str| {
            recorded.lock().unwrap().push(command.to_owned());
            let first = !started.swap(true, Ordering::SeqCst);
            if first {
                while !released.load(Ordering::SeqCst) {
                    thread::sleep(Duration::from_millis(1));
                }
            }
            None
        });
        pump.push(-5);
        while !first_started.load(Ordering::SeqCst) {
            thread::sleep(Duration::from_millis(1));
        }
        pump.push(-5);
        pump.push(-5);
        pump.push(-5);
        release.store(true, Ordering::SeqCst);
        wait_pump_idle(&pump);
        let commands = commands.lock().unwrap();
        assert_eq!(commands.len(), 2);
        assert!(commands[1].contains("-N 15 "));
        assert!(commands[1].contains("scroll-up"));
    }

    #[test]
    fn tmux_pump_opposite_directions_cancel_and_stop_discards() {
        let first_started = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let release = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let commands = Arc::new(Mutex::new(Vec::<String>::new()));
        let recorded = Arc::clone(&commands);
        let started = Arc::clone(&first_started);
        let released = Arc::clone(&release);
        let pump = TmuxScrollPump::new("remmona-1", move |command: &str| {
            recorded.lock().unwrap().push(command.to_owned());
            if !started.swap(true, Ordering::SeqCst) {
                while !released.load(Ordering::SeqCst) {
                    thread::sleep(Duration::from_millis(1));
                }
            }
            None
        });
        pump.push(-5);
        while !first_started.load(Ordering::SeqCst) {
            thread::sleep(Duration::from_millis(1));
        }
        pump.push(-5);
        pump.push(5);
        release.store(true, Ordering::SeqCst);
        wait_pump_idle(&pump);
        assert_eq!(commands.lock().unwrap().len(), 1);

        let commands = Arc::new(Mutex::new(Vec::<String>::new()));
        let recorded = Arc::clone(&commands);
        let pump = TmuxScrollPump::new("remmona-1", move |command: &str| {
            recorded.lock().unwrap().push(command.to_owned());
            None
        });
        pump.stop();
        pump.push(-5);
        wait_pump_idle(&pump);
        assert!(commands.lock().unwrap().is_empty());
    }

    #[test]
    fn tmux_pump_survives_runner_panic_and_logs_diagnostic_once() {
        let calls = Arc::new(Mutex::new(Vec::<String>::new()));
        let recorded = Arc::clone(&calls);
        let pump = TmuxScrollPump::new("remmona-1", move |command: &str| {
            recorded.lock().unwrap().push(command.to_owned());
            if command.contains("scroll-up") && !command.contains("display") {
                panic!("connection lost");
            }
            None
        });
        pump.push(-5);
        wait_pump_idle(&pump);
        assert_eq!(calls.lock().unwrap().len(), 1);
        pump.push(-5);
        wait_pump_idle(&pump);
        assert_eq!(calls.lock().unwrap().len(), 2);

        let calls = Arc::new(Mutex::new(Vec::<String>::new()));
        let recorded = Arc::clone(&calls);
        let pump = TmuxScrollPump::new("remmona-1", move |command: &str| {
            recorded.lock().unwrap().push(command.to_owned());
            Some((0, "mode=0 hist=100".to_owned(), String::new()))
        });
        pump.push(-5);
        wait_pump_idle(&pump);
        {
            let logged = calls.lock().unwrap();
            assert_eq!(logged.len(), 2);
            assert_eq!(logged[1], tmux_diagnostic_command("remmona-1"));
        }
        pump.push(-5);
        wait_pump_idle(&pump);
        let logged = calls.lock().unwrap();
        assert_eq!(logged.len(), 3);
    }

    #[test]
    fn host_key_path_classification() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("known_hosts");
        let key =
            russh::keys::PrivateKey::random(&mut rand::rng(), russh::keys::Algorithm::Ed25519)
                .unwrap();
        let public = key.public_key().clone();
        assert_eq!(
            evaluate_host_key_path("example.com", 22, &public, &path),
            HostKeyStatus::Unknown
        );
        known_hosts::learn_known_hosts_path("example.com", 22, &public, &path).unwrap();
        assert_eq!(
            evaluate_host_key_path("example.com", 22, &public, &path),
            HostKeyStatus::Trusted
        );
        let other =
            russh::keys::PrivateKey::random(&mut rand::rng(), russh::keys::Algorithm::Ed25519)
                .unwrap()
                .public_key()
                .clone();
        assert_eq!(
            evaluate_host_key_path("example.com", 22, &other, &path),
            HostKeyStatus::Changed
        );
    }

    #[test]
    fn sftp_listing_rejects_traversal_and_absolute_names() {
        assert!(!is_safe_entry_name(""));
        assert!(!is_safe_entry_name(".."));
        assert!(!is_safe_entry_name("../etc"));
        assert!(!is_safe_entry_name("/etc/passwd"));
        assert!(is_safe_entry_name("file_sicuro.txt"));
        assert!(is_safe_entry_name("immagini"));
        assert!(is_safe_entry_name(".bashrc"));
    }

    #[test]
    fn paste_names_match_remmona_rules() {
        for (raw, expected) in [
            ("Foto Gatto (1).png", "Foto_Gatto_1_.png"),
            ("città.png", "citt_.png"),
            ("..hidden", "hidden"),
            ("-rf", "rf"),
            ("../../etc/passwd", "passwd"),
            ("C:\\Users\\x\\img.png", "img.png"),
            ("???", "file"),
            ("", "file"),
        ] {
            assert_eq!(sanitize_paste_basename(raw), expected, "raw={raw:?}");
        }
        let long = sanitize_paste_basename(&format!("{}.png", "a".repeat(300)));
        assert_eq!(long.len(), 80);
        assert!(long.ends_with(".png"));
    }

    #[test]
    fn paste_remote_dir_matches_scampi_layout() {
        assert_eq!(remote_paste_dir("/home/u"), "/home/u/.cache/scampi/paste");
        assert_eq!(remote_paste_dir("/home/u/"), "/home/u/.cache/scampi/paste");
        assert_eq!(remote_paste_dir("/"), "/.cache/scampi/paste");
    }

    #[test]
    fn make_remote_paste_name_handles_images_files_and_unknown_kinds() {
        assert_eq!(
            make_remote_paste_name("image", "", "20261003-140509", "ab12").unwrap(),
            "img-20261003-140509-ab12.png"
        );
        assert_eq!(
            make_remote_paste_name("file", "Foto Gatto.jpg", "20261003-140509", "").unwrap(),
            "20261003-140509-Foto_Gatto.jpg"
        );
        assert!(make_remote_paste_name("zip", "x", "20261003-140509", "").is_err());
    }

    #[test]
    fn encrypted_key_reports_a_passphrase_error() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("id_ed25519");
        let mut rng = rand::rng();
        let key = PrivateKey::random(&mut rng, russh::keys::Algorithm::Ed25519).unwrap();
        let encrypted = key.encrypt(&mut rng, "secret").unwrap();
        std::fs::write(
            &path,
            encrypted
                .to_openssh(russh::keys::ssh_key::LineEnding::LF)
                .unwrap(),
        )
        .unwrap();

        let missing = load_private_key(&path, None).unwrap_err();
        assert!(missing.downcast_ref::<PassphraseRequired>().is_some());
        let wrong = load_private_key(&path, Some("wrong")).unwrap_err();
        assert!(wrong.downcast_ref::<PassphraseRequired>().is_some());
        assert!(load_private_key(&path, Some("secret")).is_ok());
    }

    #[test]
    fn refused_connection_reaches_error_state() {
        let config = SshConfig::new(
            "127.0.0.1",
            1,
            "nobody",
            SshAuth::Password("nobody".to_owned()),
            80,
            24,
        );
        let session = SshSession::connect(config).expect("background session");
        for _ in 0..300 {
            if session.status() != STATUS_CONNECTING {
                break;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        assert_eq!(session.status(), STATUS_ERROR);
        assert!(session.error().is_some());
    }
}
