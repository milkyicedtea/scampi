#include "rust_bridge.hpp"

#include "rust_api.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QPromise>
#include <QStringList>

#include <memory>
#include <stdexcept>
#include <utility>

AuthType parseAuthType(const QString &value) {
    if (value == QLatin1String("key")) {
        return AuthType::Key;
    }
    if (value == QLatin1String("agent")) {
        return AuthType::Agent;
    }
    if (value == QLatin1String("keyboard-interactive")) {
        return AuthType::KeyboardInteractive;
    }
    return AuthType::Password;
}

QString authTypeName(const AuthType type) {
    switch (type) {
    case AuthType::Password:
        return QStringLiteral("password");
    case AuthType::Key:
        return QStringLiteral("key");
    case AuthType::Agent:
        return QStringLiteral("agent");
    case AuthType::KeyboardInteractive:
        return QStringLiteral("keyboard-interactive");
    }
    return QStringLiteral("password");
}

TailscaleState parseTailscaleState(const QString &value) {
    if (value == QLatin1String("running")) {
        return TailscaleState::Running;
    }
    if (value == QLatin1String("stopped")) {
        return TailscaleState::Stopped;
    }
    if (value == QLatin1String("needs_login")) {
        return TailscaleState::NeedsLogin;
    }
    return TailscaleState::Unknown;
}

QString tailscaleStateName(const TailscaleState state) {
    switch (state) {
    case TailscaleState::Running:
        return QStringLiteral("running");
    case TailscaleState::Stopped:
        return QStringLiteral("stopped");
    case TailscaleState::NeedsLogin:
        return QStringLiteral("needs_login");
    case TailscaleState::Unknown:
        break;
    }
    return QStringLiteral("unknown");
}

Reachability parseReachability(const QString &value) {
    if (value == QLatin1String("reachable")) {
        return Reachability::Reachable;
    }
    if (value == QLatin1String("unverified")) {
        return Reachability::Unverified;
    }
    if (value == QLatin1String("unreachable")) {
        return Reachability::Unreachable;
    }
    if (value == QLatin1String("mismatch")) {
        return Reachability::Mismatch;
    }
    return Reachability::Unknown;
}

namespace {

QString takeString(char *raw) {
    if (raw == nullptr) {
        throw std::runtime_error("Scampi bridge returned a null string");
    }
    const QString value = QString::fromUtf8(raw);
    scampi_string_free(raw);
    return value;
}

QJsonObject parseResponse(const QString &json) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        throw std::runtime_error("Invalid JSON from Scampi bridge");
    }
    const QJsonObject response = document.object();
    if (!response.value(QStringLiteral("ok")).toBool()) {
        const QString message =
            response.value(QStringLiteral("error")).toString(QStringLiteral("Unknown Scampi bridge error"));
        throw std::runtime_error(message.toStdString());
    }
    return response;
}

QJsonObject responseData(const QJsonObject &response) { return response.value(QStringLiteral("data")).toObject(); }

QString text(const QJsonObject &object, const char *key) { return object.value(QLatin1String(key)).toString(); }

qint64 integer(const QJsonObject &object, const char *key, const qint64 fallback = 0) {
    const QJsonValue value = object.value(QLatin1String(key));
    return value.isDouble() ? static_cast<qint64>(value.toDouble()) : fallback;
}

bool boolean(const QJsonObject &object, const char *key) { return object.value(QLatin1String(key)).toBool(false); }

ConnectionRecord parseConnection(const QJsonObject &object) {
    ConnectionRecord connection;
    connection.id = integer(object, "id");
    connection.name = text(object, "name");
    connection.host = text(object, "host");
    connection.username = text(object, "username");
    connection.port = integer(object, "port", 22);
    connection.connectionType = text(object, "connection_type");
    connection.color = text(object, "color");
    connection.authType = parseAuthType(text(object, "auth_type"));
    connection.keyPath = text(object, "key_path");
    connection.fingerprint = text(object, "host_fingerprint");
    connection.bitwardenId = text(object, "bitwarden_id");
    connection.lastError = text(object, "last_error");
    connection.lastErrorAt = text(object, "last_error_at");
    connection.domain = text(object, "domain");
    connection.rdpWidth = static_cast<int>(integer(object, "rdp_width", 1280));
    connection.rdpHeight = static_cast<int>(integer(object, "rdp_height", 720));
    connection.rdpFullscreen = boolean(object, "rdp_fullscreen");
    connection.rdpNetwork = text(object, "rdp_network");
    connection.rdpCertIgnore = boolean(object, "rdp_cert_ignore");
    connection.rdpSecurity = text(object, "rdp_security");
    connection.pinned = boolean(object, "pinned");
    const QJsonValue group = object.value(QStringLiteral("group"));
    connection.group = group.isDouble() ? static_cast<qint64>(group.toDouble()) : -1;
    const QJsonValue jump = object.value(QStringLiteral("jump_host_id"));
    connection.jumpHostId = jump.isDouble() ? static_cast<qint64>(jump.toDouble()) : -1;
    for (const QJsonArray marks = object.value(QStringLiteral("review_marks")).toArray(); const auto &value : marks) {
        const QJsonObject mark = value.toObject();
        connection.reviewMarks.append({.field = text(mark, "field"), .reason = text(mark, "reason")});
    }
    return connection;
}

GroupRecord parseGroup(const QJsonObject &object) {
    GroupRecord group;
    group.id = integer(object, "id");
    group.name = text(object, "name");
    group.color = text(object, "color");
    return group;
}

TagRecord parseTag(const QJsonObject &object) {
    TagRecord tag;
    tag.id = integer(object, "id");
    tag.name = text(object, "name");
    tag.color = text(object, "color");
    return tag;
}

} // namespace

QString bridgeVersion() {
    const QJsonObject response = parseResponse(takeString(scampi_bridge_version()));
    return response.value(QStringLiteral("data")).toString();
}

SettingsRecord loadSettings() {
    const QJsonObject response = parseResponse(takeString(scampi_settings()));
    const QJsonObject settings = responseData(response).value(QStringLiteral("settings")).toObject();

    SettingsRecord record;
    record.theme = text(settings, "theme");
    if (record.theme.isEmpty()) {
        record.theme = QStringLiteral("dark");
    }
    record.terminalColors = text(settings, "terminal_colors");
    if (record.terminalColors.isEmpty()) {
        record.terminalColors = QStringLiteral("standard");
    }
    record.terminalScheme = text(settings, "terminal_scheme");
    record.terminalFont = text(settings, "terminal_font");
    record.terminalFontSize = static_cast<int>(integer(settings, "terminal_font_size", 11));
    record.windowWidth = static_cast<int>(integer(settings, "window_width", 1200));
    record.windowHeight = static_cast<int>(integer(settings, "window_height", 800));
    record.confirmDelete = boolean(settings, "confirm_delete");
    record.bitwardenCloud = boolean(settings, "bitwarden_cloud");
    record.bitwardenUrl = text(settings, "bitwarden_url");
    record.bitwardenEmail = text(settings, "bitwarden_email");
    record.sshKeepaliveSeconds = static_cast<int>(integer(settings, "ssh_keepalive_seconds", 30));
    record.sshLegacyAlgorithms = boolean(settings, "ssh_legacy_algorithms");
    record.sshTmux = settings.value(QStringLiteral("ssh_tmux")).toBool(true);
    record.sshLegacyTmux = boolean(settings, "ssh_legacy_tmux");
    record.sftpMirrorSearch = boolean(settings, "sftp_mirror_search");

    for (const QJsonArray savedTunnels = settings.value(QStringLiteral("saved_tunnels")).toArray();
         const auto &value : savedTunnels) {
        const QJsonObject object = value.toObject();
        SavedTunnelRecord tunnel;
        tunnel.targetName = text(object, "target_name");
        tunnel.localPort = static_cast<int>(integer(object, "local_port", 0));
        tunnel.remoteHost = text(object, "remote_host");
        tunnel.remotePort = static_cast<int>(integer(object, "remote_port", 0));
        tunnel.description = text(object, "description");
        if (!tunnel.targetName.isEmpty() && tunnel.remotePort > 0) {
            record.savedTunnels.append(tunnel);
        }
    }

    for (const QJsonArray collapsedGroups = settings.value(QStringLiteral("sidebar_collapsed_groups")).toArray();
         const auto &value : collapsedGroups) {
        if (value.isDouble()) {
            record.collapsedGroups.append(static_cast<qint64>(value.toDouble()));
        }
    }

    if (const QJsonArray splitter = settings.value(QStringLiteral("splitter_sizes")).toArray(); !splitter.isEmpty()) {
        record.splitterSizes.clear();
        for (const auto &value : splitter) {
            if (value.isDouble()) {
                record.splitterSizes.append(static_cast<int>(value.toDouble()));
            }
        }
    }
    if (record.splitterSizes.isEmpty()) {
        record.splitterSizes = {280, 920};
    }
    return record;
}

namespace {

Snapshot parseSnapshot(const QJsonObject &data) {
    Snapshot snapshot;
    snapshot.database = text(data, "database");
    snapshot.exists = boolean(data, "exists");
    snapshot.generation = static_cast<quint64>(data.value(QStringLiteral("generation")).toInteger());
    for (const QJsonArray connections = data.value(QStringLiteral("connections")).toArray();
         const auto &value : connections) {
        if (value.isObject()) {
            snapshot.connections.append(parseConnection(value.toObject()));
        }
    }
    for (const QJsonArray groups = data.value(QStringLiteral("groups")).toArray(); const auto &value : groups) {
        if (value.isObject()) {
            snapshot.groups.append(parseGroup(value.toObject()));
        }
    }
    for (const QJsonArray tags = data.value(QStringLiteral("tags")).toArray(); const auto &value : tags) {
        if (value.isObject()) {
            snapshot.tags.append(parseTag(value.toObject()));
        }
    }
    return snapshot;
}

// Envelope {"ok", "data", "error"} → its `data`, or the error message.
Result<QJsonValue> parseEnvelope(const char *response) {
    Result<QJsonValue> result;
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(response), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        result.error = QStringLiteral("Invalid JSON from Scampi bridge");
        return result;
    }
    const QJsonObject envelope = document.object();
    if (!envelope.value(QStringLiteral("ok")).toBool()) {
        result.error = envelope.value(QStringLiteral("error")).toString(QStringLiteral("Unknown Scampi bridge error"));
        return result;
    }
    result.ok = true;
    result.value = envelope.value(QStringLiteral("data"));
    return result;
}

// Typed view of an envelope's `data`; lenient like the record parsers above.
template <typename T> using DataParser = T (*)(const QJsonValue &data);

Snapshot snapshotData(const QJsonValue &data) { return parseSnapshot(data.toObject()); }
bool boolData(const QJsonValue &data) { return data.toBool(); }
qint64 integerData(const QJsonValue &data) { return data.toInteger(); }
qint64 idData(const QJsonValue &data) { return data.toObject().value(QStringLiteral("id")).toInteger(); }
QString stringData(const QJsonValue &data) { return data.toString(); }
QJsonObject objectData(const QJsonValue &data) { return data.toObject(); }

TailscaleCommandResult tailscaleResultData(const QJsonValue &data) {
    const QJsonObject object = data.toObject();
    return {
        .ok = object.value(QStringLiteral("ok")).toBool(),
        .message = object.value(QStringLiteral("message")).toString(),
    };
}

QVector<qint64> idsData(const QJsonValue &data) {
    QVector<qint64> ids;
    for (const QJsonArray values = data.toArray(); const auto &value : values) {
        if (value.isDouble()) {
            ids.append(value.toInteger());
        }
    }
    return ids;
}

// Mutations answer {"result": <value>, "snapshot": <snapshot>}.
template <typename T, DataParser<T> ParseResult> Mutation<T> mutationData(const QJsonValue &data) {
    const QJsonObject object = data.toObject();
    return {
        .result = ParseResult(object.value(QStringLiteral("result"))),
        .snapshot = parseSnapshot(object.value(QStringLiteral("snapshot")).toObject()),
    };
}

// Heap state of one async request; ScampiCallback's ctx. The callback owns it.
template <typename T> struct PendingRequest {
    QPromise<Result<T>> promise;
    DataParser<T> parse = nullptr;
};

// ScampiCallback: runs exactly once on a Rust runtime thread. It only parses
// and completes the promise (QFutureWatcher delivers to the GUI thread);
// noexcept so nothing unwinds into Rust.
template <typename T> void completeRequest(void *ctx, const int32_t status, char *response) noexcept {
    const std::unique_ptr<PendingRequest<T>> pending(static_cast<PendingRequest<T> *>(ctx));
    Result<T> result;
    try {
        if (status == SCAMPI_REQUEST_CANCELLED) {
            result.cancelled = true;
            result.error = QStringLiteral("Richiesta annullata.");
        } else if (response == nullptr) {
            result.error = QStringLiteral("Scampi bridge returned a null string");
        } else if (const Result<QJsonValue> envelope = parseEnvelope(response); envelope.ok) {
            result.value = pending->parse(envelope.value);
            result.ok = true;
        } else {
            result.error = envelope.error;
        }
    } catch (const std::exception &exception) {
        result = {};
        result.error = QString::fromUtf8(exception.what());
    }
    if (response != nullptr) {
        scampi_string_free(response);
    }
    pending->promise.addResult(std::move(result));
    pending->promise.finish();
}

// Starts one request: `start(callback, ctx)` calls the scampi_* function. The
// future always gets exactly one result (never cancelled itself), so awaiting
// it is safe. No DB caller cancels, so the handle is released right away.
template <typename T, typename Start> BridgeRequest<T> startRequest(const DataParser<T> parse, Start start) {
    auto pending = std::make_unique<PendingRequest<T>>();
    pending->parse = parse;
    pending->promise.start();
    QFuture<Result<T>> future = pending->promise.future();
    scampi_request_free(start(&completeRequest<T>, pending.release()));
    return BridgeRequest<T>(std::move(future));
}

} // namespace

Result<QString> initBridge(const QString &databasePath) {
    const QByteArray path = databasePath.toUtf8();
    Result<QString> result;
    char *raw = scampi_init(path.isEmpty() ? nullptr : path.constData());
    if (raw == nullptr) {
        result.error = QStringLiteral("Scampi bridge returned a null string");
        return result;
    }
    const Result<QJsonValue> envelope = parseEnvelope(raw);
    scampi_string_free(raw);
    if (!envelope.ok) {
        result.error = envelope.error;
        return result;
    }
    result.ok = true;
    result.value = envelope.value.toObject().value(QStringLiteral("database")).toString();
    return result;
}

void shutdownBridge() { scampi_shutdown(); }

namespace bridge {

BridgeRequest<Snapshot> snapshot() {
    return startRequest(&snapshotData,
                        [](const ScampiCallback callback, void *ctx) { return scampi_snapshot(callback, ctx); });
}

BridgeRequest<QJsonObject> getConnection(const qint64 connectionId) {
    return startRequest(&objectData, [connectionId](const ScampiCallback callback, void *ctx) {
        return scampi_connection_get(connectionId, callback, ctx);
    });
}

BridgeRequest<Mutation<qint64>> saveConnection(const QJsonObject &data, const qint64 connectionId) {
    const QByteArray json = QJsonDocument(data).toJson(QJsonDocument::Compact);
    return startRequest(&mutationData<qint64, &idData>,
                        [&json, connectionId](const ScampiCallback callback, void *ctx) {
                            return scampi_connection_save(json.constData(), connectionId, callback, ctx);
                        });
}

BridgeRequest<Mutation<bool>> deleteConnection(const qint64 connectionId) {
    return startRequest(&mutationData<bool, &boolData>, [connectionId](const ScampiCallback callback, void *ctx) {
        return scampi_connection_delete(connectionId, callback, ctx);
    });
}

BridgeRequest<Mutation<qint64>> duplicateConnection(const qint64 connectionId) {
    return startRequest(&mutationData<qint64, &integerData>, [connectionId](const ScampiCallback callback, void *ctx) {
        return scampi_connection_duplicate(connectionId, callback, ctx);
    });
}

BridgeRequest<Mutation<bool>> setConnectionPinned(const qint64 connectionId, const bool pinned) {
    return startRequest(&mutationData<bool, &boolData>,
                        [connectionId, pinned](const ScampiCallback callback, void *ctx) {
                            return scampi_connection_set_pinned(connectionId, pinned ? 1 : 0, callback, ctx);
                        });
}

BridgeRequest<Mutation<bool>> setConnectionGroup(const qint64 connectionId, const qint64 groupId) {
    return startRequest(&mutationData<bool, &boolData>,
                        [connectionId, groupId](const ScampiCallback callback, void *ctx) {
                            return scampi_connection_set_group(connectionId, groupId, callback, ctx);
                        });
}

BridgeRequest<Mutation<bool>> setConnectionLastError(const qint64 connectionId, const QString &message) {
    const QByteArray value = message.toUtf8();
    return startRequest(&mutationData<bool, &boolData>,
                        [&value, connectionId](const ScampiCallback callback, void *ctx) {
                            return scampi_connection_set_last_error(
                                connectionId, value.isEmpty() ? nullptr : value.constData(), callback, ctx);
                        });
}

BridgeRequest<Mutation<qint64>> createGroup(const QString &name) {
    const QByteArray value = name.toUtf8();
    return startRequest(&mutationData<qint64, &idData>, [&value](const ScampiCallback callback, void *ctx) {
        return scampi_group_create(value.constData(), callback, ctx);
    });
}

BridgeRequest<Mutation<bool>> renameGroup(const qint64 groupId, const QString &name) {
    const QByteArray value = name.toUtf8();
    return startRequest(&mutationData<bool, &boolData>, [&value, groupId](const ScampiCallback callback, void *ctx) {
        return scampi_group_rename(groupId, value.constData(), callback, ctx);
    });
}

BridgeRequest<Mutation<bool>> deleteGroup(const qint64 groupId) {
    return startRequest(&mutationData<bool, &boolData>, [groupId](const ScampiCallback callback, void *ctx) {
        return scampi_group_delete(groupId, callback, ctx);
    });
}

BridgeRequest<Mutation<QJsonObject>> importConnectionsJson(const QString &json) {
    const QByteArray payload = json.toUtf8();
    return startRequest(&mutationData<QJsonObject, &objectData>, [&payload](const ScampiCallback callback, void *ctx) {
        return scampi_import_json(payload.constData(), callback, ctx);
    });
}

BridgeRequest<QString> exportConnectionsJson() {
    return startRequest(&stringData,
                        [](const ScampiCallback callback, void *ctx) { return scampi_export_json(callback, ctx); });
}

BridgeRequest<QVector<qint64>> lastSession() {
    return startRequest(
        &idsData, [](const ScampiCallback callback, void *ctx) { return scampi_last_session_get(callback, ctx); });
}

BridgeRequest<bool> saveLastSession(const QVector<qint64> &ids) {
    QJsonArray values;
    for (const qint64 id : ids) {
        values.append(id);
    }
    const QByteArray json = QJsonDocument(values).toJson(QJsonDocument::Compact);
    return startRequest(&boolData, [&json](const ScampiCallback callback, void *ctx) {
        return scampi_last_session_save(json.constData(), callback, ctx);
    });
}

} // namespace bridge

QString reviewFieldLabel(const QString &field) {
    static const QHash<QString, QString> labels{
        {QStringLiteral("name"), QStringLiteral("Nome")},
        {QStringLiteral("host"), QStringLiteral("Host")},
        {QStringLiteral("port"), QStringLiteral("Porta")},
        {QStringLiteral("username"), QStringLiteral("Utente")},
        {QStringLiteral("password"), QStringLiteral("Password")},
        {QStringLiteral("auth_type"), QStringLiteral("Autenticazione")},
        {QStringLiteral("key_path"), QStringLiteral("Chiave SSH")},
        {QStringLiteral("jump_host_id"), QStringLiteral("Jump host")},
        {QStringLiteral("domain"), QStringLiteral("Dominio")},
        {QStringLiteral("rdp_security"), QStringLiteral("Sicurezza RDP")},
        {QStringLiteral("rdp_cert_ignore"), QStringLiteral("Certificato RDP")},
        {QStringLiteral("description"), QStringLiteral("Descrizione")},
    };
    return labels.value(field, field);
}

QString reviewSummary(const QVector<ReviewMarkRecord> &marks) {
    QStringList lines;
    for (const auto &[field, reason] : marks) {
        lines << QStringLiteral("• %1: %2").arg(reviewFieldLabel(field), reason);
    }
    return lines.join(QLatin1Char('\n'));
}

namespace {

ManagedKeyRecord parseKey(const QJsonObject &object) {
    ManagedKeyRecord key;
    key.path = text(object, "path");
    key.name = text(object, "name");
    key.algorithm = text(object, "algorithm");
    key.fingerprintSha256 = text(object, "fingerprint_sha256");
    key.fingerprintMd5 = text(object, "fingerprint_md5");
    key.publicKey = text(object, "public_key");
    key.encrypted = boolean(object, "encrypted");
    return key;
}

StoredPassphrase passphraseData(const QJsonValue &data) {
    const QJsonObject object = data.toObject();
    return {.present = boolean(object, "present"), .value = text(object, "value")};
}

XpipeInspection inspectionData(const QJsonValue &value) {
    const QJsonObject data = value.toObject();
    XpipeInspection inspection;
    inspection.client = text(data, "client");
    inspection.xpipeType = text(data, "xpipe_type");
    inspection.ssh = static_cast<int>(integer(data, "ssh"));
    inspection.rdp = static_cast<int>(integer(data, "rdp"));
    const QJsonObject unsupported = data.value(QStringLiteral("unsupported")).toObject();
    for (auto it = unsupported.constBegin(); it != unsupported.constEnd(); ++it) {
        inspection.unsupported.append({it.key(), it.value().toInt()});
    }
    return inspection;
}

QVector<ManagedKeyRecord> keysData(const QJsonValue &data) {
    QVector<ManagedKeyRecord> keys;
    for (const QJsonArray items = data.toArray(); const auto &value : items) {
        keys.append(parseKey(value.toObject()));
    }
    return keys;
}

bool deletedData(const QJsonValue &data) { return data.toObject().value(QStringLiteral("deleted")).toBool(); }

// NULL for an empty value, which Rust reads as "none".
const char *optional(const QByteArray &value) { return value.isEmpty() ? nullptr : value.constData(); }

} // namespace

namespace bridge {

BridgeRequest<QString> storedPassword(const qint64 connectionId) {
    return startRequest(&stringData, [connectionId](const ScampiCallback callback, void *ctx) {
        return scampi_password_get(connectionId, callback, ctx);
    });
}

BridgeRequest<bool> storePassword(const qint64 connectionId, const QString &password) {
    if (password.isEmpty()) {
        return startRequest(&boolData, [connectionId](const ScampiCallback callback, void *ctx) {
            return scampi_password_delete(connectionId, callback, ctx);
        });
    }
    const QByteArray value = password.toUtf8();
    return startRequest(&boolData, [&value, connectionId](const ScampiCallback callback, void *ctx) {
        return scampi_password_set(connectionId, value.constData(), callback, ctx);
    });
}

BridgeRequest<StoredPassphrase> storedPassphrase(const QString &keyPath) {
    const QByteArray path = keyPath.toUtf8();
    return startRequest(&passphraseData, [&path](const ScampiCallback callback, void *ctx) {
        return scampi_passphrase_get(path.constData(), callback, ctx);
    });
}

BridgeRequest<bool> storePassphrase(const QString &keyPath, const QString &passphrase) {
    const QByteArray path = keyPath.toUtf8();
    // Never NULL: an empty passphrase is a value (see the declaration).
    const QByteArray value = passphrase.toUtf8();
    return startRequest(&boolData, [&path, &value](const ScampiCallback callback, void *ctx) {
        return scampi_passphrase_set(path.constData(), value.constData(), callback, ctx);
    });
}

BridgeRequest<bool> deleteStoredPassphrase(const QString &keyPath) {
    const QByteArray path = keyPath.toUtf8();
    return startRequest(&boolData, [&path](const ScampiCallback callback, void *ctx) {
        return scampi_passphrase_delete(path.constData(), callback, ctx);
    });
}

BridgeRequest<bool> saveSettings(const QJsonObject &patch) {
    const QByteArray json = QJsonDocument(patch).toJson(QJsonDocument::Compact);
    return startRequest(&boolData, [&json](const ScampiCallback callback, void *ctx) {
        return scampi_settings_patch(json.constData(), callback, ctx);
    });
}

BridgeRequest<XpipeInspection> inspectXpipeVault(const QString &storageDir) {
    const QByteArray dir = storageDir.toUtf8();
    return startRequest(&inspectionData, [&dir](const ScampiCallback callback, void *ctx) {
        return scampi_xpipe_inspect(dir.constData(), callback, ctx);
    });
}

BridgeRequest<Mutation<QJsonObject>> importXpipeVault(const QString &storageDir, const QString &rdpClient) {
    const QByteArray dir = storageDir.toUtf8();
    const QByteArray client = rdpClient.toUtf8();
    return startRequest(&mutationData<QJsonObject, &objectData>,
                        [&dir, &client](const ScampiCallback callback, void *ctx) {
                            return scampi_import_xpipe(dir.constData(), client.constData(), callback, ctx);
                        });
}

BridgeRequest<QVector<ManagedKeyRecord>> listManagedKeys() {
    return startRequest(&keysData,
                        [](const ScampiCallback callback, void *ctx) { return scampi_keys_list(callback, ctx); });
}

BridgeRequest<bool> generateManagedKey(const QString &path, const QString &algorithm, const QString &passphrase) {
    const QByteArray pathValue = path.toUtf8();
    const QByteArray algorithmValue = algorithm.toUtf8();
    const QByteArray passphraseValue = passphrase.toUtf8();
    return startRequest(&boolData,
                        [&pathValue, &algorithmValue, &passphraseValue](const ScampiCallback callback, void *ctx) {
                            return scampi_key_generate(pathValue.constData(), algorithmValue.constData(),
                                                       optional(passphraseValue), callback, ctx);
                        });
}

BridgeRequest<bool> importManagedKey(const QString &source, const QString &destination, const QString &passphrase) {
    const QByteArray sourceValue = source.toUtf8();
    const QByteArray destinationValue = destination.toUtf8();
    const QByteArray passphraseValue = passphrase.toUtf8();
    return startRequest(&boolData,
                        [&sourceValue, &destinationValue, &passphraseValue](const ScampiCallback callback, void *ctx) {
                            return scampi_key_import(sourceValue.constData(), destinationValue.constData(),
                                                     optional(passphraseValue), callback, ctx);
                        });
}

BridgeRequest<QString> exportManagedPublicKey(const QString &path) {
    const QByteArray pathValue = path.toUtf8();
    return startRequest(&stringData, [&pathValue](const ScampiCallback callback, void *ctx) {
        return scampi_key_export_public(pathValue.constData(), callback, ctx);
    });
}

BridgeRequest<bool> deleteManagedKey(const QString &path) {
    const QByteArray pathValue = path.toUtf8();
    return startRequest(&boolData, [&pathValue](const ScampiCallback callback, void *ctx) {
        return scampi_key_delete(pathValue.constData(), callback, ctx);
    });
}

BridgeRequest<Mutation<QJsonObject>> bitwardenSync(const QString &server, const QString &email, const QString &password,
                                                   const bool cloud, const QString &method, const QString &code) {
    const QByteArray serverValue = server.toUtf8();
    const QByteArray emailValue = email.toUtf8();
    const QByteArray passwordValue = password.toUtf8();
    const QByteArray methodValue = method.toUtf8();
    const QByteArray codeValue = code.toUtf8();
    return startRequest(&mutationData<QJsonObject, &objectData>,
                        [&serverValue, &emailValue, &passwordValue, &methodValue, &codeValue,
                         cloud](const ScampiCallback callback, void *ctx) {
                            return scampi_bitwarden_sync(serverValue.constData(), emailValue.constData(),
                                                         passwordValue.constData(), cloud ? 1 : 0,
                                                         methodValue.constData(), codeValue.constData(), callback, ctx);
                        });
}

BridgeRequest<Mutation<QJsonObject>> bitwardenAutoSync() {
    return startRequest(&mutationData<QJsonObject, &objectData>, [](const ScampiCallback callback, void *ctx) {
        return scampi_bitwarden_auto_sync(callback, ctx);
    });
}

BridgeRequest<bool> bitwardenDeleteConnection(const qint64 connectionId) {
    return startRequest(&deletedData, [connectionId](const ScampiCallback callback, void *ctx) {
        return scampi_bitwarden_delete_connection(connectionId, callback, ctx);
    });
}

BridgeRequest<Mutation<bool>> recordHostFingerprint(const ScampiSsh *session, const qint64 connectionId) {
    return startRequest(&mutationData<bool, &boolData>,
                        [session, connectionId](const ScampiCallback callback, void *ctx) {
                            return scampi_ssh_record_host_fingerprint(session, connectionId, callback, ctx);
                        });
}

} // namespace bridge

ScampiSsh *sshConnect(const QJsonObject &config, ScampiNotify notify, void *ctx) {
    const QByteArray json = QJsonDocument(config).toJson(QJsonDocument::Compact);
    return scampi_ssh_connect_json(json.constData(), notify, ctx);
}

ScampiSsh *sshOpenShell(ScampiSsh *parent, const int cols, const int rows, const QString &directory,
                        ScampiNotify notify, void *ctx) {
    const QByteArray value = directory.toUtf8();
    return scampi_ssh_open_shell(parent, cols > 0 ? static_cast<uint32_t>(cols) : 0U,
                                 rows > 0 ? static_cast<uint32_t>(rows) : 0U,
                                 value.isEmpty() ? nullptr : value.constData(), notify, ctx);
}

int sshErrorKind(const ScampiSsh *session) {
    return session == nullptr ? SCAMPI_SSH_ERROR_NONE : scampi_ssh_error_kind(session);
}

namespace {

QVector<QString> stringListData(const QJsonValue &data) {
    QVector<QString> values;
    for (const QJsonArray array = data.toArray(); const auto &value : array) {
        values.append(value.toString());
    }
    return values;
}

// Rust answers `Ok(())` for SFTP mutations: a successful envelope is the value.
bool okData(const QJsonValue &data) {
    Q_UNUSED(data)
    return true;
}

SftpListing sftpListingData(const QJsonValue &data) {
    const QJsonObject object = data.toObject();
    SftpListing listing;
    listing.path = text(object, "path");
    for (const QJsonArray items = object.value(QStringLiteral("entries")).toArray(); const auto &item : items) {
        const QJsonObject entry = item.toObject();
        SftpEntryRecord record;
        record.name = text(entry, "name");
        record.path = text(entry, "path");
        record.size = integer(entry, "size");
        record.isDir = boolean(entry, "is_dir");
        record.isSymlink = boolean(entry, "is_symlink");
        record.permissions = text(entry, "permissions");
        record.modified = integer(entry, "modified");
        listing.entries.append(record);
    }
    return listing;
}

TransferStatus parseTransferStatus(const QJsonObject &data) {
    TransferStatus status;
    status.transferred = static_cast<quint64>(data.value(QStringLiteral("transferred")).toDouble());
    status.total = static_cast<quint64>(data.value(QStringLiteral("total")).toDouble());
    status.done = data.value(QStringLiteral("done")).toBool();
    status.cancelled = data.value(QStringLiteral("cancelled")).toBool();
    if (const QJsonValue error = data.value(QStringLiteral("error")); error.isString()) {
        status.error = error.toString();
    }
    return status;
}

TransferStatus transferStatusData(const QJsonValue &data) { return parseTransferStatus(data.toObject()); }

int tunnelPortData(const QJsonValue &data) {
    return static_cast<int>(data.toObject().value(QStringLiteral("local_port")).toInteger());
}

} // namespace

BridgeRequest<bool> trustHostKey(ScampiSsh *session) {
    return startRequest(&boolData, [session](const ScampiCallback callback, void *ctx) {
        return scampi_ssh_trust_host(session, callback, ctx);
    });
}

BridgeRequest<QString> sshExec(ScampiSsh *session, const QString &command) {
    const QByteArray value = command.toUtf8();
    return startRequest(&stringData, [&value, session](const ScampiCallback callback, void *ctx) {
        return scampi_ssh_exec(session, value.constData(), callback, ctx);
    });
}

BridgeRequest<QVector<QString>> pasteUpload(ScampiSsh *session, const QVector<PasteUploadItem> &items) {
    QJsonArray payload;
    for (const auto &[name, data, localPath] : items) {
        QJsonObject object{
            {QStringLiteral("name"), name},
        };
        if (!data.isEmpty()) {
            object.insert(QStringLiteral("data_base64"), QString::fromLatin1(data.toBase64()));
        }
        if (!localPath.isEmpty()) {
            object.insert(QStringLiteral("local_path"), localPath);
        }
        payload.append(object);
    }
    const QByteArray json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    return startRequest(&stringListData, [&json, session](const ScampiCallback callback, void *ctx) {
        return scampi_paste_upload(session, json.constData(), callback, ctx);
    });
}

ScampiTransfer *newSftpTransfer() { return scampi_sftp_transfer_new(); }

void freeSftpTransfer(ScampiTransfer *transfer) {
    if (transfer != nullptr) {
        scampi_sftp_transfer_free(transfer);
    }
}

BridgeRequest<TransferStatus> startSftpTransfer(ScampiSsh *session, const int slot, const bool upload,
                                                const QString &local, const QString &remote, ScampiTransfer *transfer,
                                                ScampiNotify progress, void *progressCtx) {
    const QByteArray operation = upload ? QByteArray("upload") : QByteArray("download");
    const QByteArray localValue = local.toUtf8();
    const QByteArray remoteValue = remote.toUtf8();
    return startRequest(&transferStatusData,
                        [&operation, &localValue, &remoteValue, session, slot, transfer, progress,
                         progressCtx](const ScampiCallback callback, void *ctx) {
                            return scampi_sftp_transfer_start(
                                session, static_cast<uint32_t>(slot), operation.constData(), localValue.constData(),
                                remoteValue.constData(), transfer, progress, progressCtx, callback, ctx);
                        });
}

TransferStatus sftpTransferStatus(ScampiTransfer *transfer) {
    const QJsonObject response = parseResponse(takeString(scampi_sftp_transfer_status(transfer)));
    return parseTransferStatus(response.value(QStringLiteral("data")).toObject());
}

void cancelSftpTransfer(ScampiTransfer *transfer) {
    if (transfer != nullptr) {
        scampi_sftp_transfer_cancel(transfer);
    }
}

BridgeRequest<SftpListing> sftpList(ScampiSsh *session, const QString &path) {
    const QByteArray value = path.toUtf8();
    return startRequest(&sftpListingData, [&value, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_list(session, value.constData(), callback, ctx);
    });
}

BridgeRequest<bool> sftpMkdir(ScampiSsh *session, const QString &path) {
    const QByteArray value = path.toUtf8();
    return startRequest(&okData, [&value, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_mkdir(session, value.constData(), callback, ctx);
    });
}

BridgeRequest<bool> sftpCreateFile(ScampiSsh *session, const QString &path) {
    const QByteArray value = path.toUtf8();
    return startRequest(&okData, [&value, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_create_file(session, value.constData(), callback, ctx);
    });
}

BridgeRequest<bool> sftpSymlink(ScampiSsh *session, const QString &linkPath, const QString &target) {
    const QByteArray linkValue = linkPath.toUtf8();
    const QByteArray targetValue = target.toUtf8();
    return startRequest(&okData, [&linkValue, &targetValue, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_symlink(session, linkValue.constData(), targetValue.constData(), callback, ctx);
    });
}

BridgeRequest<bool> sftpChmod(ScampiSsh *session, const QString &path, const uint32_t mode) {
    const QByteArray value = path.toUtf8();
    return startRequest(&okData, [&value, session, mode](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_chmod(session, value.constData(), mode, callback, ctx);
    });
}

BridgeRequest<bool> sftpRename(ScampiSsh *session, const QString &oldPath, const QString &newPath) {
    const QByteArray oldValue = oldPath.toUtf8();
    const QByteArray newValue = newPath.toUtf8();
    return startRequest(&okData, [&oldValue, &newValue, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_rename(session, oldValue.constData(), newValue.constData(), callback, ctx);
    });
}

BridgeRequest<bool> sftpDelete(ScampiSsh *session, const QString &path) {
    const QByteArray value = path.toUtf8();
    return startRequest(&okData, [&value, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_delete(session, value.constData(), callback, ctx);
    });
}

BridgeRequest<bool> sftpUpload(ScampiSsh *session, const QString &localPath, const QString &remotePath) {
    const QByteArray local = localPath.toUtf8();
    const QByteArray remote = remotePath.toUtf8();
    return startRequest(&okData, [&local, &remote, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_upload(session, local.constData(), remote.constData(), callback, ctx);
    });
}

BridgeRequest<bool> sftpDownload(ScampiSsh *session, const QString &remotePath, const QString &localPath) {
    const QByteArray remote = remotePath.toUtf8();
    const QByteArray local = localPath.toUtf8();
    return startRequest(&okData, [&remote, &local, session](const ScampiCallback callback, void *ctx) {
        return scampi_sftp_download(session, remote.constData(), local.constData(), callback, ctx);
    });
}

BridgeRequest<int> createTunnel(ScampiSsh *session, const int localPort, const QString &remoteHost,
                                const int remotePort) {
    const QByteArray host = remoteHost.toUtf8();
    return startRequest(&tunnelPortData,
                        [&host, session, localPort, remotePort](const ScampiCallback callback, void *ctx) {
                            return scampi_ssh_create_tunnel(session, static_cast<uint16_t>(localPort), host.constData(),
                                                            static_cast<uint16_t>(remotePort), callback, ctx);
                        });
}

BridgeRequest<bool> stopTunnel(ScampiSsh *session, const int localPort) {
    return startRequest(&boolData, [session, localPort](const ScampiCallback callback, void *ctx) {
        return scampi_ssh_stop_tunnel(session, static_cast<uint16_t>(localPort), callback, ctx);
    });
}

TunnelTraffic tunnelStats(ScampiSsh *session, const int localPort) {
    TunnelTraffic traffic;
    if (session == nullptr || localPort <= 0 || localPort > 65535) {
        return traffic;
    }
    uint64_t bytesIn = 0;
    uint64_t bytesOut = 0;
    if (scampi_ssh_tunnel_stats(session, static_cast<uint16_t>(localPort), &bytesIn, &bytesOut) == 0) {
        traffic.bytesIn = static_cast<quint64>(bytesIn);
        traffic.bytesOut = static_cast<quint64>(bytesOut);
    }
    return traffic;
}

QCoro::Task<NetworkInfoRecord> networkInfo() {
    Result<QJsonObject> net = co_await startRequest(
        &objectData, [](const ScampiCallback callback, void *ctx) { return scampi_network_info(callback, ctx); });
    const QJsonObject data = net.ok ? net.value : QJsonObject{};
    NetworkInfoRecord record;
    record.detailed = data.value(QStringLiteral("detailed")).toBool();
    record.viaVpn = data.value(QStringLiteral("via_vpn")).toBool();
    if (const QJsonValue lanValue = data.value(QStringLiteral("lan")); lanValue.isObject()) {
        const QJsonObject lan = lanValue.toObject();
        record.hasLan = true;
        record.lanName = lan.value(QStringLiteral("name")).toString();
        record.lanIp = lan.value(QStringLiteral("ip")).toString();
        record.lanGateway = lan.value(QStringLiteral("gateway")).toString();
    }
    if (const QJsonValue vpnValue = data.value(QStringLiteral("vpn")); vpnValue.isObject()) {
        const QJsonObject vpn = vpnValue.toObject();
        record.hasVpn = true;
        record.vpnName = vpn.value(QStringLiteral("name")).toString();
        record.vpnIp = vpn.value(QStringLiteral("ip")).toString();
    }

    Result<QJsonObject> tailscaleResult = co_await startRequest(
        &objectData, [](const ScampiCallback callback, void *ctx) { return scampi_tailscale_status(callback, ctx); });
    const QJsonObject tailscale = tailscaleResult.ok ? tailscaleResult.value : QJsonObject{};
    record.tailscaleAvailable = tailscale.value(QStringLiteral("available")).toBool();
    record.tailscaleState = parseTailscaleState(tailscale.value(QStringLiteral("state")).toString());
    if (const QJsonValue tailscaleIp = tailscale.value(QStringLiteral("ip")); tailscaleIp.isString()) {
        record.tailscaleIp = tailscaleIp.toString();
    }
    co_return record;
}

BridgeRequest<TailscaleCommandResult> setTailscale(const bool up) {
    return startRequest(&tailscaleResultData, [up](const ScampiCallback callback, void *ctx) {
        return scampi_tailscale_set(up ? 1 : 0, callback, ctx);
    });
}

bool tailscaleDownSync() { return scampi_tailscale_down_sync() != 0; }

ScampiReachability *newReachability(ScampiNotify callback, void *ctx) { return scampi_reachability_new(callback, ctx); }

void updateReachability(ScampiReachability *handle, const QVector<ConnectionRecord> &connections) {
    if (handle == nullptr) {
        return;
    }
    QJsonArray targets;
    for (const ConnectionRecord &connection : connections) {
        targets.append(QJsonObject{
            {QStringLiteral("id"), static_cast<double>(connection.id)},
            {QStringLiteral("host"), connection.host},
            {QStringLiteral("port"), connection.port},
            {QStringLiteral("connection_type"), connection.connectionType},
            {
                QStringLiteral("fingerprint"),
                connection.fingerprint.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(connection.fingerprint),
            },
        });
    }
    const QByteArray json = QJsonDocument(targets).toJson(QJsonDocument::Compact);
    scampi_reachability_update(handle, json.constData());
}

QVector<ReachabilityEvent> pollReachability(ScampiReachability *handle) {
    if (handle == nullptr) {
        return {};
    }
    const QJsonObject response = parseResponse(takeString(scampi_reachability_poll(handle)));
    QVector<ReachabilityEvent> events;
    for (const QJsonArray items = response.value(QStringLiteral("data")).toArray(); const auto &value : items) {
        const QJsonObject object = value.toObject();
        events.append(ReachabilityEvent{
            .id = static_cast<qint64>(object.value(QStringLiteral("id")).toDouble()),
            .status = parseReachability(object.value(QStringLiteral("status")).toString()),
        });
    }
    return events;
}

void freeReachability(ScampiReachability *handle) {
    if (handle != nullptr) {
        scampi_reachability_free(handle);
    }
}

ScampiRdp *startRdp(const ConnectionRecord &connection, const QString &password) {
    const QByteArray host = connection.host.toUtf8();
    const QByteArray username = connection.username.toUtf8();
    const QByteArray passwordValue = password.toUtf8();
    const QByteArray domain = connection.domain.toUtf8();
    const QByteArray network = connection.rdpNetwork.toUtf8();
    const QByteArray security = connection.rdpSecurity.toUtf8();
    return scampi_rdp_start(host.constData(), static_cast<uint16_t>(connection.port), username.constData(),
                            passwordValue.isEmpty() ? nullptr : passwordValue.constData(),
                            domain.isEmpty() ? nullptr : domain.constData(), static_cast<uint32_t>(connection.rdpWidth),
                            static_cast<uint32_t>(connection.rdpHeight), connection.rdpFullscreen ? 1 : 0,
                            network.constData(), connection.rdpCertIgnore ? 1 : 0, security.constData());
}

bool rdpRunning(ScampiRdp *handle) { return handle != nullptr && scampi_rdp_running(handle) != 0; }

int rdpExitCode(ScampiRdp *handle) { return handle != nullptr ? scampi_rdp_exit_code(handle) : -1; }

QString rdpFailure(ScampiRdp *handle) { return handle != nullptr ? takeString(scampi_rdp_failure(handle)) : QString(); }

bool toggleRdpFullscreen(ScampiRdp *handle) { return handle != nullptr && scampi_rdp_toggle_fullscreen(handle) != 0; }

void stopRdp(ScampiRdp *handle) {
    if (handle != nullptr) {
        scampi_rdp_stop(handle);
    }
}

void freeRdp(ScampiRdp *handle) {
    if (handle != nullptr) {
        scampi_rdp_free(handle);
    }
}

bool bitwardenAvailable() { return scampi_bitwarden_available() != 0; }
