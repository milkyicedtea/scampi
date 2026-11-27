#pragma once

#include <QFuture>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>

#include <QCoro/QCoroTask>

#include <coroutine>
#include <memory>
#include <utility>

#include "rust_api.h"

// Closed string sets produced by the Rust side, parsed once at the bridge.
// SSH auth method ("password", "key", "agent", "keyboard-interactive");
// empty or unknown values mean password, as in scampi-bridge.
enum class AuthType { Password, Key, Agent, KeyboardInteractive };
AuthType parseAuthType(const QString &value);
// Wire name sent back to Rust in connect configs.
QString authTypeName(AuthType type);

// Tailscale daemon state ("running", "stopped", "needs_login", else unknown).
enum class TailscaleState { Running, Stopped, NeedsLogin, Unknown };
TailscaleState parseTailscaleState(const QString &value);
QString tailscaleStateName(TailscaleState state);

// Reachability probe result; Unknown = not checked yet or unrecognised.
enum class Reachability { Unknown, Reachable, Unverified, Unreachable, Mismatch };
Reachability parseReachability(const QString &value);

struct ReviewMarkRecord {
    QString field;
    QString reason;
};

// Italian label of a connection field named in a review mark.
QString reviewFieldLabel(const QString &field);

// One "• Campo: motivo" line per mark, for banners and tooltips.
QString reviewSummary(const QVector<ReviewMarkRecord> &marks);

struct ConnectionRecord {
    qint64 id = 0;
    QString name;
    QString host;
    QString username;
    qint64 port = 22;
    QString connectionType;
    QString color;
    AuthType authType = AuthType::Password;
    QString keyPath;
    QString fingerprint;
    QString bitwardenId;
    QString lastError;
    QString lastErrorAt;
    QString domain;
    int rdpWidth = 1280;
    int rdpHeight = 720;
    bool rdpFullscreen = false;
    QString rdpNetwork = QStringLiteral("auto");
    bool rdpCertIgnore = false;
    QString rdpSecurity = QStringLiteral("nla");
    qint64 group = -1;
    qint64 jumpHostId = -1;
    bool pinned = false;
    QVector<ReviewMarkRecord> reviewMarks;
};

struct GroupRecord {
    qint64 id = 0;
    QString name;
    QString color;
};

struct TagRecord {
    qint64 id = 0;
    QString name;
    QString color;
};

struct Snapshot {
    QString database;
    bool exists = false;
    QVector<ConnectionRecord> connections;
    QVector<GroupRecord> groups;
    QVector<TagRecord> tags;
    // Process-wide read counter taken when the read started: a snapshot with a
    // lower generation than the one shown is stale.
    quint64 generation = 0;
};

struct XpipeInspection {
    QString client; // "mstsc" or "remmina"
    QString xpipeType; // XPipe rdpClientType; empty when inferred from the OS
    int ssh = 0;
    int rdp = 0;
    QVector<QPair<QString, int>> unsupported;
};

struct SavedTunnelRecord {
    QString targetName;
    int localPort = 0;
    QString remoteHost;
    int remotePort = 0;
    QString description;
};

struct SettingsRecord {
    QString theme = QStringLiteral("dark");
    QString terminalColors = QStringLiteral("standard");
    QString terminalScheme;
    QString terminalFont;
    int terminalFontSize = 11;
    int windowWidth = 1200;
    int windowHeight = 800;
    QVector<int> splitterSizes{280, 920};
    bool confirmDelete = true;
    bool bitwardenCloud = false;
    QString bitwardenUrl;
    QString bitwardenEmail;
    int sshKeepaliveSeconds = 30;
    bool sshLegacyAlgorithms = false;
    // New SSH terminals attach to tmux; the sidebar can open one the other way.
    bool sshTmux = true;
    bool sshLegacyTmux = false;
    bool sftpMirrorSearch = false;
    QVector<qint64> collapsedGroups;
    QVector<SavedTunnelRecord> savedTunnels;
};

struct JumpHostRecord {
    bool present = false;
    ConnectionRecord connection;
    QString password;
    QString passphrase;
};

struct ManagedKeyRecord {
    QString path;
    QString name;
    QString algorithm;
    QString fingerprintSha256;
    QString fingerprintMd5;
    QString publicKey;
    bool encrypted = false;
};

struct TunnelTraffic {
    quint64 bytesIn = 0;
    quint64 bytesOut = 0;
};

struct TransferStatus {
    quint64 transferred = 0;
    quint64 total = 0;
    bool done = false;
    bool cancelled = false;
    QString error;
};

struct PasteUploadItem {
    QString name;
    QByteArray data;
    QString localPath;
};

struct SftpEntryRecord {
    QString name;
    QString path;
    qint64 size = 0;
    bool isDir = false;
    bool isSymlink = false;
    QString permissions;
    qint64 modified = 0;
};

struct SftpListing {
    QString path; // server-canonical absolute directory
    QVector<SftpEntryRecord> entries;
};

struct NetworkInfoRecord {
    bool detailed = false;
    bool viaVpn = false;
    bool hasLan = false;
    QString lanName;
    QString lanIp;
    QString lanGateway;
    bool hasVpn = false;
    QString vpnName;
    QString vpnIp;
    bool tailscaleAvailable = false;
    TailscaleState tailscaleState = TailscaleState::Unknown;
    QString tailscaleIp;
};

struct TailscaleCommandResult {
    bool ok = false;
    QString message;
};

struct ReachabilityEvent {
    qint64 id = 0;
    Reachability status = Reachability::Unknown;
};

// Value result of a bridge call: errors travel as values, never as exceptions
// through a future.
template <typename T> struct Result {
    bool ok = false;
    // Cancelled before it finished; `error` says so too.
    bool cancelled = false;
    T value{};
    QString error;
};

// A DB mutation's own result plus the snapshot Rust read right after it, in
// the same task: apply it instead of reloading.
template <typename T> struct Mutation {
    T result{};
    Snapshot snapshot;
};

// One in-flight bridge request; it starts when created and dropping it does
// not cancel it. co_await it inside a QCoro::Task: the coroutine resumes on
// the awaiting thread's event loop (the GUI thread), never on the Rust thread
// that completed the request. Outside a coroutine, QCoro::waitFor() it.
template <typename T> class BridgeRequest {
public:
    explicit BridgeRequest(QFuture<Result<T>> future)
        : m_future(std::move(future)) { }

    // Blocking wait without an event loop; only where none may run (shutdown).
    void waitForFinished() { m_future.waitForFinished(); }

    [[nodiscard]] bool await_ready() const { return m_future.isFinished(); }
    void await_suspend(const std::coroutine_handle<> awaiting) {
        // Owned by the awaiter, which lives in the suspended coroutine frame
        // until the resume, instead of by a QObject parent.
        m_watcher = std::make_unique<QFutureWatcher<Result<T>>>();
        QObject::connect(m_watcher.get(), &QFutureWatcherBase::finished, m_watcher.get(),
                         [awaiting] { awaiting.resume(); });
        m_watcher->setFuture(m_future);
    }
    // The adapter always adds exactly one result, also on cancel and errors.
    Result<T> await_resume() const { return m_future.result(); }

private:
    QFuture<Result<T>> m_future;
    std::unique_ptr<QFutureWatcher<Result<T>>> m_watcher;
};

// Opens the database (empty = default path) used by every bridge:: DB call;
// the value is its absolute path. Synchronous: call it before any window
// exists. Calling it again (UI tests) replaces the database.
Result<QString> initBridge(const QString &databasePath);
// Closes the database (the pool checkpoints the WAL). Synchronous: call it
// after the event loop ended; later bridge:: DB calls fail.
void shutdownBridge();

struct StoredPassphrase {
    bool present = false;
    // Empty while present: the key needs no passphrase.
    QString value;
};

// Async calls, run on the Rust runtime (DB, keyring, settings writes, keys,
// XPipe, Bitwarden).
namespace bridge {
BridgeRequest<Snapshot> snapshot();
BridgeRequest<QJsonObject> getConnection(qint64 connectionId);
// Mutation result: the connection id (new or updated).
BridgeRequest<Mutation<qint64>> saveConnection(const QJsonObject &data, qint64 connectionId = 0);
BridgeRequest<Mutation<bool>> deleteConnection(qint64 connectionId);
// Mutation result: the copy's id (0 when nothing was copied).
BridgeRequest<Mutation<qint64>> duplicateConnection(qint64 connectionId);
BridgeRequest<Mutation<bool>> setConnectionPinned(qint64 connectionId, bool pinned);
// groupId < 0 removes the connection from its group.
BridgeRequest<Mutation<bool>> setConnectionGroup(qint64 connectionId, qint64 groupId);
// An empty message clears the error.
BridgeRequest<Mutation<bool>> setConnectionLastError(qint64 connectionId, const QString &message);
// Mutation result: the new group's id.
BridgeRequest<Mutation<qint64>> createGroup(const QString &name);
BridgeRequest<Mutation<bool>> renameGroup(qint64 groupId, const QString &name);
BridgeRequest<Mutation<bool>> deleteGroup(qint64 groupId);
// Mutation result: {connections, groups, skipped} counts.
BridgeRequest<Mutation<QJsonObject>> importConnectionsJson(const QString &json);
BridgeRequest<QString> exportConnectionsJson();
BridgeRequest<QVector<qint64>> lastSession();
BridgeRequest<bool> saveLastSession(const QVector<qint64> &ids);

// Keyring (serialised in Rust, 60 s timeout). Empty value = none stored.
BridgeRequest<QString> storedPassword(qint64 connectionId);
// An empty password deletes the stored one.
BridgeRequest<bool> storePassword(qint64 connectionId, const QString &password);
BridgeRequest<StoredPassphrase> storedPassphrase(const QString &keyPath);
// Unlike passwords, an empty passphrase is stored: it records that the key
// needs none, so Scampi stops asking.
BridgeRequest<bool> storePassphrase(const QString &keyPath, const QString &passphrase);
BridgeRequest<bool> deleteStoredPassphrase(const QString &keyPath);

BridgeRequest<bool> saveSettings(const QJsonObject &patch);

BridgeRequest<XpipeInspection> inspectXpipeVault(const QString &storageDir);
// Mutation result: {connections, groups, skipped, unsupported, review,
// credentials_failed}.
BridgeRequest<Mutation<QJsonObject>> importXpipeVault(const QString &storageDir, const QString &rdpClient);

BridgeRequest<QVector<ManagedKeyRecord>> listManagedKeys();
BridgeRequest<bool> generateManagedKey(const QString &path, const QString &algorithm, const QString &passphrase);
BridgeRequest<bool> importManagedKey(const QString &source, const QString &destination, const QString &passphrase);
BridgeRequest<QString> exportManagedPublicKey(const QString &path);
BridgeRequest<bool> deleteManagedKey(const QString &path);

// Mutation result: {pushed, pulled, conflicts, errors}.
BridgeRequest<Mutation<QJsonObject>> bitwardenSync(const QString &server, const QString &email, const QString &password,
                                                   bool cloud, const QString &method, const QString &code);
// Mutation result: {synced, pushed, pulled, conflicts, errors}.
BridgeRequest<Mutation<QJsonObject>> bitwardenAutoSync();
// Value: whether a Bitwarden item was deleted.
BridgeRequest<bool> bitwardenDeleteConnection(qint64 connectionId);

// Saves the connected session's verified host key as the connection's
// reachability fingerprint; result: whether the stored value changed. The key
// is read from `session` before this returns, so it may be freed afterwards.
BridgeRequest<Mutation<bool>> recordHostFingerprint(const ScampiSsh *session, qint64 connectionId);
} // namespace bridge

QString bridgeVersion();
SettingsRecord loadSettings();
// `notify`/`ctx`: coalesced wake-ups; drain output with scampi_ssh_read, then
// re-read status. `ctx` must stay alive until the handle is freed.
ScampiSsh *sshConnect(const QJsonObject &config, ScampiNotify notify, void *ctx);
ScampiSsh *sshOpenShell(ScampiSsh *parent, int cols, int rows, const QString &directory, ScampiNotify notify,
                        void *ctx);
int sshErrorKind(const ScampiSsh *session);
BridgeRequest<bool> trustHostKey(ScampiSsh *session);
BridgeRequest<QString> sshExec(ScampiSsh *session, const QString &command);
BridgeRequest<QVector<QString>> pasteUpload(ScampiSsh *session, const QVector<PasteUploadItem> &items);
ScampiTransfer *newSftpTransfer();
void freeSftpTransfer(ScampiTransfer *transfer);
BridgeRequest<TransferStatus> startSftpTransfer(ScampiSsh *session, int slot, bool upload, const QString &local,
                                                const QString &remote, ScampiTransfer *transfer, ScampiNotify progress,
                                                void *progressCtx);
TransferStatus sftpTransferStatus(ScampiTransfer *transfer);
void cancelSftpTransfer(ScampiTransfer *transfer);
BridgeRequest<SftpListing> sftpList(ScampiSsh *session, const QString &path);
BridgeRequest<bool> sftpMkdir(ScampiSsh *session, const QString &path);
BridgeRequest<bool> sftpCreateFile(ScampiSsh *session, const QString &path);
BridgeRequest<bool> sftpSymlink(ScampiSsh *session, const QString &linkPath, const QString &target);
BridgeRequest<bool> sftpChmod(ScampiSsh *session, const QString &path, uint32_t mode);
BridgeRequest<bool> sftpRename(ScampiSsh *session, const QString &oldPath, const QString &newPath);
BridgeRequest<bool> sftpDelete(ScampiSsh *session, const QString &path);
BridgeRequest<bool> sftpUpload(ScampiSsh *session, const QString &localPath, const QString &remotePath);
BridgeRequest<bool> sftpDownload(ScampiSsh *session, const QString &remotePath, const QString &localPath);
BridgeRequest<int> createTunnel(ScampiSsh *session, int localPort, const QString &remoteHost, int remotePort);
BridgeRequest<bool> stopTunnel(ScampiSsh *session, int localPort);
TunnelTraffic tunnelStats(ScampiSsh *session, int localPort);
QCoro::Task<NetworkInfoRecord> networkInfo();
BridgeRequest<TailscaleCommandResult> setTailscale(bool up);
bool tailscaleDownSync();
ScampiReachability *newReachability(ScampiNotify callback, void *ctx);
void updateReachability(ScampiReachability *handle, const QVector<ConnectionRecord> &connections);
QVector<ReachabilityEvent> pollReachability(ScampiReachability *handle);
void freeReachability(ScampiReachability *handle);
ScampiRdp *startRdp(const ConnectionRecord &connection, const QString &password);
bool rdpRunning(ScampiRdp *handle);
int rdpExitCode(ScampiRdp *handle);
QString rdpFailure(ScampiRdp *handle);
bool toggleRdpFullscreen(ScampiRdp *handle);
void stopRdp(ScampiRdp *handle);
void freeRdp(ScampiRdp *handle);
bool bitwardenAvailable();
