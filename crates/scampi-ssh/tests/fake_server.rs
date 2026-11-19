use std::collections::{HashMap, HashSet};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use russh::keys::{Algorithm, PrivateKey, PublicKey};
use russh::server::{self, Auth, Msg, Server as _, Session};
use russh::{Channel, ChannelId};
use russh_sftp::protocol::{
    File, FileAttributes, Handle, Name, OpenFlags, Status, StatusCode, Version,
};
use scampi_ssh::{
    STATUS_CONNECTED, STATUS_DISCONNECTED, STATUS_ERROR, SshAuth, SshConfig, SshSession,
};

#[derive(Clone)]
struct EchoServer {
    accept_password: bool,
    clients: Arc<tokio::sync::Mutex<HashMap<ChannelId, Channel<Msg>>>>,
    echo_channels: Arc<tokio::sync::Mutex<HashSet<ChannelId>>>,
    exec_commands: Arc<Mutex<Vec<String>>>,
    sftp_calls: Arc<Mutex<Vec<SftpCall>>>,
}

impl server::Server for EchoServer {
    type Handler = Self;

    fn new_client(&mut self, _: Option<std::net::SocketAddr>) -> Self {
        self.clone()
    }
}

impl server::Handler for EchoServer {
    type Error = russh::Error;

    async fn auth_password(&mut self, _user: &str, password: &str) -> Result<Auth, Self::Error> {
        if self.accept_password && password == "secret" {
            Ok(Auth::Accept)
        } else {
            Ok(Auth::reject())
        }
    }

    async fn channel_open_session(
        &mut self,
        channel: Channel<Msg>,
        reply: server::ChannelOpenHandle,
        _session: &mut Session,
    ) -> Result<(), Self::Error> {
        let id = channel.id();
        self.clients.lock().await.insert(id, channel);
        self.echo_channels.lock().await.insert(id);
        reply.accept().await;
        Ok(())
    }

    async fn pty_request(
        &mut self,
        channel: ChannelId,
        _term: &str,
        _col_width: u32,
        _row_height: u32,
        _pix_width: u32,
        _pix_height: u32,
        _modes: &[(russh::Pty, u32)],
        session: &mut Session,
    ) -> Result<(), Self::Error> {
        session.channel_success(channel)?;
        Ok(())
    }

    async fn shell_request(
        &mut self,
        channel: ChannelId,
        session: &mut Session,
    ) -> Result<(), Self::Error> {
        session.channel_success(channel)?;
        Ok(())
    }

    async fn exec_request(
        &mut self,
        channel: ChannelId,
        data: &[u8],
        session: &mut Session,
    ) -> Result<(), Self::Error> {
        self.exec_commands
            .lock()
            .unwrap()
            .push(String::from_utf8_lossy(data).into_owned());
        // Like a target without tmux: the probe exits 127 and the channel closes.
        if data == b"tmux -V" {
            session.channel_success(channel)?;
            session.exit_status_request(channel, 127)?;
            session.close(channel)?;
            return Ok(());
        }
        self.echo_channels.lock().await.insert(channel);
        session.channel_success(channel)?;
        Ok(())
    }

    async fn channel_open_direct_tcpip(
        &mut self,
        _channel: Channel<Msg>,
        _host: &str,
        _port: u32,
        _originator_address: &str,
        _originator_port: u32,
        reply: server::ChannelOpenHandle,
        _session: &mut Session,
    ) -> Result<(), Self::Error> {
        self.echo_channels.lock().await.insert(_channel.id());
        reply.accept().await;
        Ok(())
    }

    async fn subsystem_request(
        &mut self,
        channel: ChannelId,
        name: &str,
        session: &mut Session,
    ) -> Result<(), Self::Error> {
        if name != "sftp" {
            session.channel_failure(channel)?;
            return Ok(());
        }
        let Some(channel) = self.clients.lock().await.remove(&channel) else {
            session.channel_failure(channel)?;
            return Ok(());
        };
        self.echo_channels.lock().await.remove(&channel.id());
        session.channel_success(channel.id())?;
        let handler = FakeSftp {
            calls: Arc::clone(&self.sftp_calls),
            ..FakeSftp::default()
        };
        russh_sftp::server::run(channel.into_stream(), handler).await;
        Ok(())
    }

    async fn data(
        &mut self,
        channel: ChannelId,
        data: &[u8],
        session: &mut Session,
    ) -> Result<(), Self::Error> {
        if self.echo_channels.lock().await.contains(&channel) {
            session.data(channel, data.to_vec())?;
        }
        Ok(())
    }
}

struct FakeServer {
    port: u16,
    public_key: PublicKey,
    exec_commands: Arc<Mutex<Vec<String>>>,
    sftp_calls: Arc<Mutex<Vec<SftpCall>>>,
    _runtime: tokio::runtime::Runtime,
    _task: tokio::task::JoinHandle<()>,
}

impl FakeServer {
    fn start(accept_password: bool) -> Self {
        let listener = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let port = listener.local_addr().unwrap().port();
        listener.set_nonblocking(true).unwrap();
        let runtime = tokio::runtime::Runtime::new().unwrap();
        let listener =
            runtime.block_on(async { tokio::net::TcpListener::from_std(listener).unwrap() });
        let key = PrivateKey::random(&mut rand::rng(), Algorithm::Ed25519).unwrap();
        let public_key = key.public_key().clone();
        let config = Arc::new(server::Config {
            keys: vec![key],
            ..server::Config::default()
        });
        let exec_commands = Arc::new(Mutex::new(Vec::new()));
        let sftp_calls = Arc::new(Mutex::new(Vec::new()));
        let mut server = EchoServer {
            accept_password,
            clients: Arc::new(tokio::sync::Mutex::new(HashMap::new())),
            echo_channels: Arc::new(tokio::sync::Mutex::new(HashSet::new())),
            exec_commands: Arc::clone(&exec_commands),
            sftp_calls: Arc::clone(&sftp_calls),
        };
        let task = runtime.spawn(async move {
            let _ = server.run_on_socket(config, &listener).await;
        });
        Self {
            port,
            public_key,
            exec_commands,
            sftp_calls,
            _runtime: runtime,
            _task: task,
        }
    }

    fn config(&self, password: &str, known_hosts: &std::path::Path) -> SshConfig {
        SshConfig::new(
            "127.0.0.1",
            self.port,
            "tester",
            SshAuth::Password(password.to_owned()),
            80,
            24,
        )
        .with_known_hosts_path(known_hosts)
    }
}

fn wait_for(session: &SshSession, status: u8) -> bool {
    let deadline = Instant::now() + Duration::from_secs(5);
    while Instant::now() < deadline {
        if session.status() == status {
            return true;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    false
}

fn read_until(session: &SshSession, expected: &[u8]) -> Vec<u8> {
    let deadline = Instant::now() + Duration::from_secs(5);
    let mut received = Vec::new();
    let mut buffer = [0u8; 256];
    while Instant::now() < deadline {
        let count = session.read(&mut buffer);
        received.extend_from_slice(&buffer[..count]);
        if received
            .windows(expected.len())
            .any(|window| window == expected)
        {
            break;
        }
        if count == 0 {
            std::thread::sleep(Duration::from_millis(10));
        }
    }
    received
}

fn known_hosts_with(server: &FakeServer, dir: &std::path::Path) -> std::path::PathBuf {
    let path = dir.join("known_hosts");
    russh::keys::known_hosts::learn_known_hosts_path(
        "127.0.0.1",
        server.port,
        &server.public_key,
        &path,
    )
    .unwrap();
    path
}

#[test]
fn password_auth_succeeds_and_disconnect_closes_session() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let known_hosts = known_hosts_with(&server, dir.path());
    let mut session = SshSession::connect(server.config("secret", &known_hosts)).unwrap();
    assert!(
        wait_for(&session, STATUS_CONNECTED),
        "error={:?}",
        session.error()
    );
    assert_eq!(session.verified_host_key(), Some(server.public_key.clone()));
    session.close();
    assert!(wait_for(&session, STATUS_DISCONNECTED));
}

#[test]
fn wrong_password_reaches_error_state() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let known_hosts = known_hosts_with(&server, dir.path());
    let session = SshSession::connect(server.config("wrong", &known_hosts)).unwrap();
    assert!(wait_for(&session, STATUS_ERROR));
    assert!(session.error().is_some());
}

#[test]
fn unknown_host_key_is_pending_then_can_be_trusted() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let known_hosts = dir.path().join("known_hosts");
    let first = SshSession::connect(server.config("secret", &known_hosts)).unwrap();
    assert!(wait_for(&first, STATUS_ERROR));
    let pending = first.pending_host_key().expect("pending host key");
    assert_eq!(
        first.verified_host_key(),
        None,
        "unknown keys are not verified"
    );
    assert!(!pending.changed);
    assert!(first.trust_pending_host_key());
    drop(first);

    let second = SshSession::connect(server.config("secret", &known_hosts)).unwrap();
    assert!(
        wait_for(&second, STATUS_CONNECTED),
        "error={:?}",
        second.error()
    );
}

#[test]
fn changed_host_key_is_never_trusted() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("known_hosts");
    let other = PrivateKey::random(&mut rand::rng(), Algorithm::Ed25519)
        .unwrap()
        .public_key()
        .clone();
    russh::keys::known_hosts::learn_known_hosts_path("127.0.0.1", server.port, &other, &path)
        .unwrap();
    let session = SshSession::connect(server.config("secret", &path)).unwrap();
    assert!(wait_for(&session, STATUS_ERROR));
    let pending = session.pending_host_key().expect("changed host key");
    assert!(pending.changed);
    assert!(!session.trust_pending_host_key());
}

#[test]
fn tunnel_forwards_echoes_counts_bytes_and_closes() {
    use std::io::{Read, Write};

    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let known_hosts = known_hosts_with(&server, dir.path());
    let session = SshSession::connect(server.config("secret", &known_hosts)).unwrap();
    assert!(
        wait_for(&session, STATUS_CONNECTED),
        "error={:?}",
        session.error()
    );
    let local_port = session.create_tunnel(0, "127.0.0.1", 1234).expect("tunnel");
    let mut stream = std::net::TcpStream::connect(("127.0.0.1", local_port)).unwrap();
    stream.write_all(b"hello tunnel").unwrap();
    stream
        .set_read_timeout(Some(Duration::from_secs(5)))
        .unwrap();
    let mut buffer = [0u8; 12];
    stream.read_exact(&mut buffer).unwrap();
    assert_eq!(&buffer, b"hello tunnel");
    let mut traffic = session.tunnel_stats(local_port).expect("stats");
    for _ in 0..100 {
        if traffic.bytes_in > 0 && traffic.bytes_out > 0 {
            break;
        }
        std::thread::sleep(Duration::from_millis(10));
        traffic = session.tunnel_stats(local_port).expect("stats");
    }
    assert!(traffic.bytes_in > 0);
    assert!(traffic.bytes_out > 0);
    assert!(session.stop_tunnel(local_port));
    std::thread::sleep(Duration::from_millis(100));
    stream
        .set_read_timeout(Some(Duration::from_millis(200)))
        .unwrap();
    let mut tail = [0u8; 1];
    assert!(matches!(stream.read(&mut tail), Ok(0) | Err(_)));
    assert!(session.tunnel_stats(local_port).is_none());
}

/// SFTP requests recorded by `FakeSftp`, in arrival order.
#[derive(Debug, Clone, PartialEq, Eq)]
enum SftpCall {
    Open {
        path: String,
        flags: u32,
    },
    Close {
        handle: String,
    },
    Symlink {
        linkpath: String,
        targetpath: String,
    },
    Rename {
        old: String,
        new: String,
    },
    Setstat {
        path: String,
        permissions: Option<u32>,
        other_fields: bool,
    },
}

#[derive(Default)]
struct FakeSftp {
    version: Option<u32>,
    read_done: bool,
    calls: Arc<Mutex<Vec<SftpCall>>>,
}

impl FakeSftp {
    fn record(&self, call: SftpCall) {
        self.calls.lock().unwrap().push(call);
    }
}

fn ok_status(id: u32) -> Status {
    Status {
        id,
        status_code: StatusCode::Ok,
        error_message: "Ok".to_owned(),
        language_tag: "en-US".to_owned(),
    }
}

impl russh_sftp::server::Handler for FakeSftp {
    type Error = StatusCode;

    fn unimplemented(&self) -> Self::Error {
        StatusCode::OpUnsupported
    }

    async fn init(
        &mut self,
        version: u32,
        _extensions: HashMap<String, String>,
    ) -> Result<Version, Self::Error> {
        if self.version.is_some() {
            return Err(StatusCode::ConnectionLost);
        }
        self.version = Some(version);
        Ok(Version::new())
    }

    async fn realpath(&mut self, id: u32, _path: String) -> Result<Name, Self::Error> {
        Ok(Name {
            id,
            files: vec![File::dummy("/")],
        })
    }

    async fn opendir(&mut self, id: u32, path: String) -> Result<Handle, Self::Error> {
        self.read_done = false;
        Ok(Handle { id, handle: path })
    }

    async fn readdir(&mut self, id: u32, _handle: String) -> Result<Name, Self::Error> {
        if self.read_done {
            return Err(StatusCode::Eof);
        }
        self.read_done = true;
        let file = FileAttributes {
            size: Some(10),
            permissions: Some(0o100644),
            ..FileAttributes::default()
        };
        let directory = FileAttributes {
            permissions: Some(0o040755),
            ..FileAttributes::default()
        };
        Ok(Name {
            id,
            files: vec![
                File::new("..", directory.clone()),
                File::new("../etc", directory.clone()),
                File::new("/etc/passwd", file.clone()),
                File::new("", file.clone()),
                File::new("file_sicuro.txt", file.clone()),
                File::new("immagini", directory),
            ],
        })
    }

    async fn close(&mut self, id: u32, handle: String) -> Result<Status, Self::Error> {
        self.record(SftpCall::Close { handle });
        Ok(ok_status(id))
    }

    async fn open(
        &mut self,
        id: u32,
        filename: String,
        pflags: OpenFlags,
        _attrs: FileAttributes,
    ) -> Result<Handle, Self::Error> {
        self.record(SftpCall::Open {
            path: filename.clone(),
            flags: pflags.bits(),
        });
        Ok(Handle {
            id,
            handle: format!("file:{filename}"),
        })
    }

    async fn symlink(
        &mut self,
        id: u32,
        linkpath: String,
        targetpath: String,
    ) -> Result<Status, Self::Error> {
        self.record(SftpCall::Symlink {
            linkpath,
            targetpath,
        });
        Ok(ok_status(id))
    }

    async fn rename(
        &mut self,
        id: u32,
        oldpath: String,
        newpath: String,
    ) -> Result<Status, Self::Error> {
        self.record(SftpCall::Rename {
            old: oldpath,
            new: newpath,
        });
        Ok(ok_status(id))
    }

    async fn setstat(
        &mut self,
        id: u32,
        path: String,
        attrs: FileAttributes,
    ) -> Result<Status, Self::Error> {
        let other_fields = attrs.size.is_some()
            || attrs.uid.is_some()
            || attrs.user.is_some()
            || attrs.gid.is_some()
            || attrs.group.is_some()
            || attrs.atime.is_some()
            || attrs.mtime.is_some();
        self.record(SftpCall::Setstat {
            path,
            permissions: attrs.permissions,
            other_fields,
        });
        Ok(ok_status(id))
    }
}

#[test]
fn sftp_listing_filters_dangerous_names_through_fake_server() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let known_hosts = known_hosts_with(&server, dir.path());
    let session = SshSession::connect(server.config("secret", &known_hosts)).unwrap();
    assert!(
        wait_for(&session, STATUS_CONNECTED),
        "error={:?}",
        session.error()
    );
    let listing = session.sftp_list(".").unwrap();
    assert_eq!(listing.path, "/");
    let names: Vec<_> = listing
        .entries
        .iter()
        .map(|entry| entry.name.as_str())
        .collect();
    assert_eq!(names, ["immagini", "file_sicuro.txt"]);
    let paths: Vec<_> = listing
        .entries
        .iter()
        .map(|entry| entry.path.as_str())
        .collect();
    assert_eq!(paths, ["/immagini", "/file_sicuro.txt"]);
    assert!(listing.entries[0].is_dir);
}

fn connected_session(server: &FakeServer, dir: &std::path::Path) -> SshSession {
    let known_hosts = known_hosts_with(server, dir);
    let session = SshSession::connect(server.config("secret", &known_hosts)).unwrap();
    assert!(
        wait_for(&session, STATUS_CONNECTED),
        "error={:?}",
        session.error()
    );
    session
}

#[test]
fn tmux_session_without_remote_tmux_reports_no_tmux() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let known_hosts = known_hosts_with(&server, dir.path());
    let session = SshSession::connect(
        server
            .config("secret", &known_hosts)
            .with_tmux_session("scampi-1"),
    )
    .unwrap();
    assert!(
        wait_for(&session, STATUS_CONNECTED),
        "error={:?}",
        session.error()
    );
    assert!(!session.uses_tmux());
}

#[test]
fn child_shell_starts_in_quoted_directory_and_closes_alone() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let parent = connected_session(&server, dir.path());

    let mut child = parent.open_shell(80, 24, Some("/tmp/a b'c"));
    assert!(
        wait_for(&child, STATUS_CONNECTED),
        "error={:?}",
        child.error()
    );
    assert_eq!(
        server.exec_commands.lock().unwrap().as_slice(),
        ["cd -- '/tmp/a b'\\''c' 2>/dev/null; exec \"${SHELL:-/bin/sh}\" -l"]
    );
    assert!(child.write(b"hello child"));
    let echoed = read_until(&child, b"hello child");
    assert!(
        echoed.windows(11).any(|window| window == b"hello child"),
        "child echo: {echoed:?}"
    );
    assert_eq!(child.read(&mut [0u8; 64]), 0, "parent output leaked");

    child.close();
    assert!(wait_for(&child, STATUS_DISCONNECTED));
    assert_eq!(parent.status(), STATUS_CONNECTED);
    assert!(parent.write(b"parent ok"));
    let echoed = read_until(&parent, b"parent ok");
    assert!(
        echoed.windows(9).any(|window| window == b"parent ok"),
        "parent echo: {echoed:?}"
    );
}

#[test]
fn child_shell_without_directory_uses_plain_shell_and_forwards_exec() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let parent = connected_session(&server, dir.path());

    let child = parent.open_shell(80, 24, None);
    assert!(
        wait_for(&child, STATUS_CONNECTED),
        "error={:?}",
        child.error()
    );
    assert!(server.exec_commands.lock().unwrap().is_empty());
    let tunnel = child.create_tunnel(0, "127.0.0.1", 1234).expect("tunnel");
    assert!(child.stop_tunnel(tunnel));
}

#[test]
fn dropping_parent_disconnects_child() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let parent = connected_session(&server, dir.path());
    let mut child = parent.open_shell(80, 24, Some("/srv"));
    assert!(
        wait_for(&child, STATUS_CONNECTED),
        "error={:?}",
        child.error()
    );
    drop(parent);
    assert!(wait_for(&child, STATUS_DISCONNECTED));
    child.close();
    assert_eq!(child.status(), STATUS_DISCONNECTED);
}

#[test]
fn sftp_mutations_send_expected_wire_arguments() {
    let server = FakeServer::start(true);
    let dir = tempfile::tempdir().unwrap();
    let session = connected_session(&server, dir.path());
    let client = session.sftp_client().expect("sftp client");

    client.create_file("/home/u/new.txt").unwrap();
    client.symlink("/home/u/link", "/srv/target").unwrap();
    client.rename("/home/u/old", "/home/u/new").unwrap();
    client.chmod("/home/u/new", 0o100_755).unwrap();

    let calls = server.sftp_calls.lock().unwrap().clone();
    let flags = (OpenFlags::CREATE | OpenFlags::EXCLUDE | OpenFlags::WRITE).bits();
    assert_eq!(
        calls,
        [
            SftpCall::Open {
                path: "/home/u/new.txt".to_owned(),
                flags,
            },
            SftpCall::Close {
                handle: "file:/home/u/new.txt".to_owned(),
            },
            // OpenSSH reads SSH_FXP_SYMLINK's first string as the target.
            SftpCall::Symlink {
                linkpath: "/srv/target".to_owned(),
                targetpath: "/home/u/link".to_owned(),
            },
            SftpCall::Rename {
                old: "/home/u/old".to_owned(),
                new: "/home/u/new".to_owned(),
            },
            SftpCall::Setstat {
                path: "/home/u/new".to_owned(),
                permissions: Some(0o755),
                other_fields: false,
            },
        ]
    );
    assert_eq!(flags & OpenFlags::TRUNCATE.bits(), 0);
}
