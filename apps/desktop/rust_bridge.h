#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QVector>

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

QString bridgeVersion();
Snapshot loadSnapshot(const QString &databasePath = {});
SettingsRecord loadSettings();
bool saveSettings(const QJsonObject &patch);
QString storedPassword(qint64 connectionId);
bool storePassword(qint64 connectionId, const QString &password);
struct StoredPassphrase {
    bool present = false;
    QString value;
};
StoredPassphrase storedPassphraseInfo(const QString &keyPath);
bool storePassphrase(const QString &keyPath, const QString &passphrase);
bool deleteStoredPassphrase(const QString &keyPath);
QJsonObject getConnection(qint64 connectionId);
qint64 saveConnection(const QJsonObject &data, qint64 connectionId = 0);
bool deleteConnection(qint64 connectionId);
qint64 duplicateConnection(qint64 connectionId);
bool setConnectionPinned(qint64 connectionId, bool pinned);
bool setConnectionGroup(qint64 connectionId, qint64 groupId);
bool setConnectionLastError(qint64 connectionId, const QString &message);
qint64 createGroup(const QString &name);
bool renameGroup(qint64 groupId, const QString &name);
bool deleteGroup(qint64 groupId);
QJsonArray lastSession();
bool saveLastSession(const QJsonArray &ids);
QString exportConnectionsJson();
QJsonObject importConnectionsJson(const QString &json, QString *error = nullptr);
XpipeInspection inspectXpipeVault(const QString &storageDir, QString *error);
QJsonObject importXpipeVault(const QString &storageDir, const QString &rdpClient, QString *error);
QVector<ManagedKeyRecord> listManagedKeys();
bool generateManagedKey(const QString &path, const QString &algorithm, const QString &passphrase,
                        QString *error = nullptr);
bool importManagedKey(const QString &source, const QString &destination, const QString &passphrase,
                      QString *error = nullptr);
QString exportManagedPublicKey(const QString &path, QString *error = nullptr);
bool deleteManagedKey(const QString &path, QString *error = nullptr);
ScampiSsh *sshConnect(const QJsonObject &config);
ScampiSsh *sshOpenShell(ScampiSsh *parent, int cols, int rows, const QString &directory);
int sshErrorKind(const ScampiSsh *session);
QString sshExec(ScampiSsh *session, const QString &command, QString *error = nullptr);
QVector<QString> pasteUpload(ScampiSsh *session, const QVector<PasteUploadItem> &items, QString *error = nullptr);
ScampiTransfer *newSftpTransfer();
void freeSftpTransfer(ScampiTransfer *transfer);
bool startSftpTransfer(ScampiSsh *session, int slot, bool upload, const QString &local, const QString &remote,
                       ScampiTransfer *transfer, QString *error = nullptr);
TransferStatus sftpTransferStatus(ScampiTransfer *transfer);
TransferStatus waitSftpTransfer(ScampiTransfer *transfer);
void cancelSftpTransfer(ScampiTransfer *transfer);
SftpListing sftpList(ScampiSsh *session, const QString &path, QString *error = nullptr);
bool sftpMkdir(ScampiSsh *session, const QString &path, QString *error = nullptr);
bool sftpCreateFile(ScampiSsh *session, const QString &path, QString *error = nullptr);
bool sftpSymlink(ScampiSsh *session, const QString &linkPath, const QString &target, QString *error = nullptr);
bool sftpChmod(ScampiSsh *session, const QString &path, uint32_t mode, QString *error = nullptr);
bool sftpRename(ScampiSsh *session, const QString &oldPath, const QString &newPath, QString *error = nullptr);
bool sftpDelete(ScampiSsh *session, const QString &path, QString *error = nullptr);
bool sftpUpload(ScampiSsh *session, const QString &localPath, const QString &remotePath, QString *error = nullptr);
bool sftpDownload(ScampiSsh *session, const QString &remotePath, const QString &localPath, QString *error = nullptr);
int createTunnel(ScampiSsh *session, int localPort, const QString &remoteHost, int remotePort,
                 QString *error = nullptr);
bool stopTunnel(ScampiSsh *session, int localPort);
TunnelTraffic tunnelStats(ScampiSsh *session, int localPort);
NetworkInfoRecord networkInfo();
TailscaleCommandResult setTailscale(bool up);
bool tailscaleDownSync();
ScampiReachability *newReachability();
void updateReachability(ScampiReachability *handle, const QVector<ConnectionRecord> &connections);
QVector<ReachabilityEvent> pollReachability(ScampiReachability *handle);
void freeReachability(ScampiReachability *handle);
// Saves the connected session's verified host key as the connection's
// reachability fingerprint; true when the stored value changed.
bool recordHostFingerprint(const ScampiSsh *session, qint64 connectionId);
ScampiRdp *startRdp(const ConnectionRecord &connection, const QString &password);
bool rdpRunning(ScampiRdp *handle);
int rdpExitCode(ScampiRdp *handle);
QString rdpFailure(ScampiRdp *handle);
bool toggleRdpFullscreen(ScampiRdp *handle);
void stopRdp(ScampiRdp *handle);
void freeRdp(ScampiRdp *handle);
bool bitwardenAvailable();
QJsonObject bitwardenSync(const QString &server, const QString &email, const QString &password, bool cloud,
                          const QString &method, const QString &code, QString *error);
QJsonObject bitwardenAutoSync(QString *error);
bool bitwardenDeleteConnection(qint64 id, QString *error = nullptr);
