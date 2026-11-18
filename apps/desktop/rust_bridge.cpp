#include "rust_bridge.h"

#include "rust_api.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QStringList>

#include <stdexcept>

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

QString authTypeName(AuthType type) {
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

QString tailscaleStateName(TailscaleState state) {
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
        const QString message = response.value(QStringLiteral("error")).toString(
            QStringLiteral("Unknown Scampi bridge error"));
        throw std::runtime_error(message.toStdString());
    }
    return response;
}

QJsonObject responseData(const QJsonObject &response) {
    return response.value(QStringLiteral("data")).toObject();
}

QString text(const QJsonObject &object, const char *key) {
    return object.value(QLatin1String(key)).toString();
}

qint64 integer(const QJsonObject &object, const char *key, qint64 fallback = 0) {
    const QJsonValue value = object.value(QLatin1String(key));
    return value.isDouble() ? static_cast<qint64>(value.toDouble()) : fallback;
}

bool boolean(const QJsonObject &object, const char *key) {
    return object.value(QLatin1String(key)).toBool(false);
}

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
    for (const QJsonValue &value : object.value(QStringLiteral("review_marks")).toArray()) {
        const QJsonObject mark = value.toObject();
        connection.reviewMarks.append({text(mark, "field"), text(mark, "reason")});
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

Snapshot loadSnapshot(const QString &databasePath) {
    const QByteArray path = databasePath.toUtf8();
    const char *pathPointer = path.isEmpty() ? nullptr : path.constData();
    const QJsonObject response = parseResponse(takeString(scampi_snapshot(pathPointer)));
    const QJsonObject data = responseData(response);

    Snapshot snapshot;
    snapshot.database = text(data, "database");
    snapshot.exists = boolean(data, "exists");

    for (const QJsonValue &value : data.value(QStringLiteral("connections")).toArray()) {
        if (value.isObject()) {
            snapshot.connections.append(parseConnection(value.toObject()));
        }
    }
    for (const QJsonValue &value : data.value(QStringLiteral("groups")).toArray()) {
        if (value.isObject()) {
            snapshot.groups.append(parseGroup(value.toObject()));
        }
    }
    for (const QJsonValue &value : data.value(QStringLiteral("tags")).toArray()) {
        if (value.isObject()) {
            snapshot.tags.append(parseTag(value.toObject()));
        }
    }
    return snapshot;
}

SettingsRecord loadSettings() {
    const QJsonObject response = parseResponse(takeString(scampi_settings()));
    const QJsonObject settings = responseData(response)
                                     .value(QStringLiteral("settings"))
                                     .toObject();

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
    record.terminalFontSize =
        static_cast<int>(integer(settings, "terminal_font_size", 11));
    record.windowWidth = static_cast<int>(integer(settings, "window_width", 1200));
    record.windowHeight = static_cast<int>(integer(settings, "window_height", 800));
    record.confirmDelete = boolean(settings, "confirm_delete");
    record.bitwardenCloud = boolean(settings, "bitwarden_cloud");
    record.bitwardenUrl = text(settings, "bitwarden_url");
    record.bitwardenEmail = text(settings, "bitwarden_email");
    record.sshKeepaliveSeconds =
        static_cast<int>(integer(settings, "ssh_keepalive_seconds", 30));
    record.sshLegacyAlgorithms = boolean(settings, "ssh_legacy_algorithms");
    record.sshLegacyTmux = boolean(settings, "ssh_legacy_tmux");

    for (const QJsonValue &value :
         settings.value(QStringLiteral("saved_tunnels")).toArray()) {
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

    for (const QJsonValue &value :
         settings.value(QStringLiteral("sidebar_collapsed_groups")).toArray()) {
        if (value.isDouble()) {
            record.collapsedGroups.append(static_cast<qint64>(value.toDouble()));
        }
    }

    const QJsonArray splitter = settings.value(QStringLiteral("splitter_sizes")).toArray();
    if (!splitter.isEmpty()) {
        record.splitterSizes.clear();
        for (const QJsonValue &value : splitter) {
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

bool saveSettings(const QJsonObject &patch) {
    const QByteArray json = QJsonDocument(patch).toJson(QJsonDocument::Compact);
    return scampi_settings_patch(json.constData()) == 0;
}

QString storedPassword(qint64 connectionId) {
    return takeString(scampi_password_get(connectionId));
}

bool storePassword(qint64 connectionId, const QString &password) {
    if (password.isEmpty()) {
        scampi_password_delete(connectionId);
        return true;
    }
    const QByteArray value = password.toUtf8();
    return scampi_password_set(connectionId, value.constData()) == 0;
}

StoredPassphrase storedPassphraseInfo(const QString &keyPath) {
    StoredPassphrase result;
    const QByteArray path = keyPath.toUtf8();
    result.present = scampi_passphrase_has(path.constData()) == 1;
    if (result.present) {
        result.value = takeString(scampi_passphrase_get(path.constData()));
    }
    return result;
}

bool storePassphrase(const QString &keyPath, const QString &passphrase) {
    // Unlike passwords, an empty passphrase is a meaningful value: it records
    // that the key needs none, so Scampi stops asking.
    const QByteArray path = keyPath.toUtf8();
    const QByteArray value = passphrase.toUtf8();
    return scampi_passphrase_set(path.constData(), value.constData()) == 0;
}

bool deleteStoredPassphrase(const QString &keyPath) {
    const QByteArray path = keyPath.toUtf8();
    return scampi_passphrase_delete(path.constData()) == 0;
}

QJsonObject getConnection(qint64 connectionId) {
    const QJsonObject response =
        parseResponse(takeString(scampi_connection_get(connectionId)));
    return response.value(QStringLiteral("data")).toObject();
}

qint64 saveConnection(const QJsonObject &data, qint64 connectionId) {
    const QByteArray json = QJsonDocument(data).toJson(QJsonDocument::Compact);
    const QJsonObject response = parseResponse(
        takeString(scampi_connection_save(json.constData(), connectionId)));
    return static_cast<qint64>(
        response.value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("id"))
            .toDouble());
}

bool deleteConnection(qint64 connectionId) {
    return scampi_connection_delete(connectionId) == 0;
}

qint64 duplicateConnection(qint64 connectionId) {
    const QJsonObject response =
        parseResponse(takeString(scampi_connection_duplicate(connectionId)));
    const QJsonValue data = response.value(QStringLiteral("data"));
    return data.isDouble() ? static_cast<qint64>(data.toDouble()) : 0;
}

bool setConnectionPinned(qint64 connectionId, bool pinned) {
    return scampi_connection_set_pinned(connectionId, pinned ? 1 : 0) == 0;
}

bool setConnectionGroup(qint64 connectionId, qint64 groupId) {
    return scampi_connection_set_group(connectionId, groupId) == 0;
}

bool setConnectionLastError(qint64 connectionId, const QString &message) {
    const QByteArray value = message.toUtf8();
    return scampi_connection_set_last_error(
               connectionId, value.isEmpty() ? nullptr : value.constData()) == 0;
}

qint64 createGroup(const QString &name) {
    const QByteArray value = name.toUtf8();
    const QJsonObject response =
        parseResponse(takeString(scampi_group_create(value.constData())));
    return static_cast<qint64>(
        response.value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("id"))
            .toDouble());
}

bool renameGroup(qint64 groupId, const QString &name) {
    const QByteArray value = name.toUtf8();
    return scampi_group_rename(groupId, value.constData()) == 0;
}

bool deleteGroup(qint64 groupId) {
    return scampi_group_delete(groupId) == 0;
}

QJsonArray lastSession() {
    const QJsonObject response =
        parseResponse(takeString(scampi_last_session_get()));
    return response.value(QStringLiteral("data")).toArray();
}

bool saveLastSession(const QJsonArray &ids) {
    const QByteArray json = QJsonDocument(ids).toJson(QJsonDocument::Compact);
    return scampi_last_session_save(json.constData()) == 0;
}

QString exportConnectionsJson() {
    const QJsonObject response = parseResponse(takeString(scampi_export_json()));
    return response.value(QStringLiteral("data")).toString();
}

QJsonObject importConnectionsJson(const QString &json, QString *error) {
    const QByteArray payload = json.toUtf8();
    const QJsonObject response =
        parseResponse(takeString(scampi_import_json(payload.constData())));
    if (error != nullptr) {
        error->clear();
    }
    return response.value(QStringLiteral("data")).toObject();
}

XpipeInspection inspectXpipeVault(const QString &storageDir, QString *error) {
    const QByteArray dir = storageDir.toUtf8();
    XpipeInspection inspection;
    try {
        const QJsonObject data =
            responseData(parseResponse(takeString(scampi_xpipe_inspect(dir.constData()))));
        inspection.client = text(data, "client");
        inspection.xpipeType = text(data, "xpipe_type");
        inspection.ssh = static_cast<int>(integer(data, "ssh"));
        inspection.rdp = static_cast<int>(integer(data, "rdp"));
        const QJsonObject unsupported = data.value(QStringLiteral("unsupported")).toObject();
        for (auto it = unsupported.constBegin(); it != unsupported.constEnd(); ++it) {
            inspection.unsupported.append({it.key(), it.value().toInt()});
        }
        error->clear();
    } catch (const std::exception &exception) {
        *error = QString::fromUtf8(exception.what());
    }
    return inspection;
}

QJsonObject importXpipeVault(const QString &storageDir, const QString &rdpClient,
                             QString *error) {
    const QByteArray dir = storageDir.toUtf8();
    const QByteArray client = rdpClient.toUtf8();
    try {
        const QJsonObject data = responseData(parseResponse(
            takeString(scampi_import_xpipe(dir.constData(), client.constData()))));
        error->clear();
        return data;
    } catch (const std::exception &exception) {
        *error = QString::fromUtf8(exception.what());
        return {};
    }
}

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
    for (const ReviewMarkRecord &mark : marks) {
        lines << QStringLiteral("• %1: %2").arg(reviewFieldLabel(mark.field), mark.reason);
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

} // namespace

QVector<ManagedKeyRecord> listManagedKeys() {
    const QJsonObject response = parseResponse(takeString(scampi_keys_list()));
    QVector<ManagedKeyRecord> keys;
    for (const QJsonValue &value :
         response.value(QStringLiteral("data")).toArray()) {
        keys.append(parseKey(value.toObject()));
    }
    return keys;
}

bool generateManagedKey(const QString &path, const QString &algorithm,
                        const QString &passphrase, QString *error) {
    const QByteArray pathValue = path.toUtf8();
    const QByteArray algorithmValue = algorithm.toUtf8();
    const QByteArray passphraseValue = passphrase.toUtf8();
    try {
        parseResponse(takeString(scampi_key_generate(
            pathValue.constData(), algorithmValue.constData(),
            passphraseValue.isEmpty() ? nullptr : passphraseValue.constData())));
    } catch (const std::exception &exception) {
        if (error != nullptr) {
            *error = QString::fromUtf8(exception.what());
        }
        return false;
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

bool importManagedKey(const QString &source, const QString &destination,
                      const QString &passphrase, QString *error) {
    const QByteArray sourceValue = source.toUtf8();
    const QByteArray destinationValue = destination.toUtf8();
    const QByteArray passphraseValue = passphrase.toUtf8();
    try {
        parseResponse(takeString(scampi_key_import(
            sourceValue.constData(), destinationValue.constData(),
            passphraseValue.isEmpty() ? nullptr : passphraseValue.constData())));
    } catch (const std::exception &exception) {
        if (error != nullptr) {
            *error = QString::fromUtf8(exception.what());
        }
        return false;
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

QString exportManagedPublicKey(const QString &path, QString *error) {
    const QByteArray pathValue = path.toUtf8();
    try {
        const QJsonObject response =
            parseResponse(takeString(scampi_key_export_public(pathValue.constData())));
        if (error != nullptr) {
            error->clear();
        }
        return response.value(QStringLiteral("data")).toString();
    } catch (const std::exception &exception) {
        if (error != nullptr) {
            *error = QString::fromUtf8(exception.what());
        }
        return {};
    }
}

bool deleteManagedKey(const QString &path, QString *error) {
    const QByteArray pathValue = path.toUtf8();
    if (scampi_key_delete(pathValue.constData()) != 0) {
        if (error != nullptr) {
            *error = QStringLiteral("Impossibile eliminare la chiave.");
        }
        return false;
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

ScampiSsh *sshConnect(const QJsonObject &config) {
    const QByteArray json = QJsonDocument(config).toJson(QJsonDocument::Compact);
    return scampi_ssh_connect_json(json.constData());
}

int sshErrorKind(ScampiSsh *session) {
    return session == nullptr ? SCAMPI_SSH_ERROR_NONE
                              : scampi_ssh_error_kind(session);
}

QString sshExec(ScampiSsh *session, const QString &command, QString *error) {
    const QByteArray value = command.toUtf8();
    try {
        const QJsonObject response =
            parseResponse(takeString(scampi_ssh_exec(session, value.constData())));
        if (error != nullptr) {
            error->clear();
        }
        return response.value(QStringLiteral("data")).toString();
    } catch (const std::exception &exception) {
        if (error != nullptr) {
            *error = QString::fromUtf8(exception.what());
        }
        return {};
    }
}

QVector<QString> pasteUpload(ScampiSsh *session,
                             const QVector<PasteUploadItem> &items,
                             QString *error) {
    QJsonArray payload;
    for (const PasteUploadItem &item : items) {
        QJsonObject object{
            {QStringLiteral("name"), item.name},
        };
        if (!item.data.isEmpty()) {
            object.insert(QStringLiteral("data_base64"),
                          QString::fromLatin1(item.data.toBase64()));
        }
        if (!item.localPath.isEmpty()) {
            object.insert(QStringLiteral("local_path"), item.localPath);
        }
        payload.append(object);
    }
    const QByteArray json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    try {
        const QJsonObject response = parseResponse(
            takeString(scampi_paste_upload(session, json.constData())));
        QVector<QString> paths;
        for (const QJsonValue &value :
             response.value(QStringLiteral("data")).toArray()) {
            paths.append(value.toString());
        }
        if (error != nullptr) {
            error->clear();
        }
        return paths;
    } catch (const std::exception &exception) {
        if (error != nullptr) {
            *error = QString::fromUtf8(exception.what());
        }
        return {};
    }
}

namespace {

TransferStatus parseTransferStatus(const QJsonObject &data) {
    TransferStatus status;
    status.transferred = static_cast<quint64>(
        data.value(QStringLiteral("transferred")).toDouble());
    status.total =
        static_cast<quint64>(data.value(QStringLiteral("total")).toDouble());
    status.done = data.value(QStringLiteral("done")).toBool();
    status.cancelled = data.value(QStringLiteral("cancelled")).toBool();
    const QJsonValue error = data.value(QStringLiteral("error"));
    if (error.isString()) {
        status.error = error.toString();
    }
    return status;
}

} // namespace

ScampiTransfer *newSftpTransfer() {
    return scampi_sftp_transfer_new();
}

void freeSftpTransfer(ScampiTransfer *transfer) {
    if (transfer != nullptr) {
        scampi_sftp_transfer_free(transfer);
    }
}

bool startSftpTransfer(ScampiSsh *session, int slot, bool upload,
                       const QString &local, const QString &remote,
                       ScampiTransfer *transfer, QString *error) {
    const QByteArray operation = upload ? QByteArray("upload") : QByteArray("download");
    const QByteArray localValue = local.toUtf8();
    const QByteArray remoteValue = remote.toUtf8();
    try {
        parseResponse(takeString(scampi_sftp_transfer_start(
            session, static_cast<uint32_t>(slot), operation.constData(),
            localValue.constData(), remoteValue.constData(), transfer)));
        if (error != nullptr) {
            error->clear();
        }
        return true;
    } catch (const std::exception &exception) {
        if (error != nullptr) {
            *error = QString::fromUtf8(exception.what());
        }
        return false;
    }
}

TransferStatus sftpTransferStatus(ScampiTransfer *transfer) {
    const QJsonObject response =
        parseResponse(takeString(scampi_sftp_transfer_status(transfer)));
    return parseTransferStatus(response.value(QStringLiteral("data")).toObject());
}

TransferStatus waitSftpTransfer(ScampiTransfer *transfer) {
    const QJsonObject response =
        parseResponse(takeString(scampi_sftp_transfer_wait(transfer)));
    return parseTransferStatus(response.value(QStringLiteral("data")).toObject());
}

void cancelSftpTransfer(ScampiTransfer *transfer) {
    if (transfer != nullptr) {
        scampi_sftp_transfer_cancel(transfer);
    }
}

QVector<SftpEntryRecord> sftpList(ScampiSsh *session, const QString &path,
                                  QString *error) {
    const QByteArray value = path.toUtf8();
    const QJsonObject response =
        parseResponse(takeString(scampi_sftp_list(session, value.constData())));
    QVector<SftpEntryRecord> entries;
    for (const QJsonValue &item :
         response.value(QStringLiteral("data")).toArray()) {
        const QJsonObject object = item.toObject();
        SftpEntryRecord entry;
        entry.name = text(object, "name");
        entry.path = text(object, "path");
        entry.size = integer(object, "size");
        entry.isDir = boolean(object, "is_dir");
        entry.isSymlink = boolean(object, "is_symlink");
        entry.permissions = text(object, "permissions");
        entry.modified = integer(object, "modified");
        entries.append(entry);
    }
    if (error != nullptr) {
        error->clear();
    }
    return entries;
}

namespace {

bool sftpResult(const QString &json, QString *error) {
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &parseError);
    const QJsonObject response = document.object();
    if (parseError.error != QJsonParseError::NoError || !response.value(QStringLiteral("ok")).toBool()) {
        if (error != nullptr) {
            *error = response.value(QStringLiteral("error")).toString(
                QStringLiteral("Operazione SFTP fallita"));
        }
        return false;
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

QString takeJson(char *raw) {
    if (raw == nullptr) {
        return {};
    }
    const QString value = QString::fromUtf8(raw);
    scampi_string_free(raw);
    return value;
}

} // namespace

bool sftpMkdir(ScampiSsh *session, const QString &path, QString *error) {
    const QByteArray value = path.toUtf8();
    return sftpResult(takeJson(scampi_sftp_mkdir(session, value.constData())), error);
}

bool sftpChmod(ScampiSsh *session, const QString &path, uint32_t mode,
               QString *error) {
    const QByteArray value = path.toUtf8();
    return sftpResult(takeJson(scampi_sftp_chmod(session, value.constData(), mode)),
                      error);
}

bool sftpRename(ScampiSsh *session, const QString &oldPath,
                const QString &newPath, QString *error) {
    const QByteArray oldValue = oldPath.toUtf8();
    const QByteArray newValue = newPath.toUtf8();
    return sftpResult(takeJson(scampi_sftp_rename(session, oldValue.constData(),
                                                  newValue.constData())),
                      error);
}

bool sftpDelete(ScampiSsh *session, const QString &path, QString *error) {
    const QByteArray value = path.toUtf8();
    return sftpResult(takeJson(scampi_sftp_delete(session, value.constData())), error);
}

bool sftpUpload(ScampiSsh *session, const QString &localPath,
                const QString &remotePath, QString *error) {
    const QByteArray local = localPath.toUtf8();
    const QByteArray remote = remotePath.toUtf8();
    return sftpResult(takeJson(scampi_sftp_upload(session, local.constData(),
                                                  remote.constData())),
                      error);
}

bool sftpDownload(ScampiSsh *session, const QString &remotePath,
                  const QString &localPath, QString *error) {
    const QByteArray remote = remotePath.toUtf8();
    const QByteArray local = localPath.toUtf8();
    return sftpResult(takeJson(scampi_sftp_download(session, remote.constData(),
                                                    local.constData())),
                      error);
}

int createTunnel(ScampiSsh *session, int localPort, const QString &remoteHost,
                 int remotePort, QString *error) {
    const QByteArray host = remoteHost.toUtf8();
    char *raw = scampi_ssh_create_tunnel(
        session, static_cast<uint16_t>(localPort), host.constData(),
        static_cast<uint16_t>(remotePort));
    const QString json = takeJson(raw);
    QJsonParseError parseError{};
    const QJsonObject response =
        QJsonDocument::fromJson(json.toUtf8(), &parseError).object();
    if (parseError.error != QJsonParseError::NoError ||
        !response.value(QStringLiteral("ok")).toBool()) {
        if (error != nullptr) {
            *error = response.value(QStringLiteral("error")).toString(
                QStringLiteral("Creazione tunnel fallita"));
        }
        return -1;
    }
    if (error != nullptr) {
        error->clear();
    }
    return response.value(QStringLiteral("data"))
        .toObject()
        .value(QStringLiteral("local_port"))
        .toInt(-1);
}

bool stopTunnel(ScampiSsh *session, int localPort) {
    return scampi_ssh_stop_tunnel(session, static_cast<uint16_t>(localPort)) == 0;
}

TunnelTraffic tunnelStats(ScampiSsh *session, int localPort) {
    TunnelTraffic traffic;
    if (session == nullptr || localPort <= 0 || localPort > 65535) {
        return traffic;
    }
    uint64_t bytesIn = 0;
    uint64_t bytesOut = 0;
    if (scampi_ssh_tunnel_stats(session, static_cast<uint16_t>(localPort),
                                &bytesIn, &bytesOut) == 0) {
        traffic.bytesIn = static_cast<quint64>(bytesIn);
        traffic.bytesOut = static_cast<quint64>(bytesOut);
    }
    return traffic;
}

NetworkInfoRecord networkInfo() {
    const QJsonObject response = parseResponse(takeString(scampi_network_info()));
    const QJsonObject data = response.value(QStringLiteral("data")).toObject();
    NetworkInfoRecord record;
    record.detailed = data.value(QStringLiteral("detailed")).toBool();
    record.viaVpn = data.value(QStringLiteral("via_vpn")).toBool();
    const QJsonValue lanValue = data.value(QStringLiteral("lan"));
    if (lanValue.isObject()) {
        const QJsonObject lan = lanValue.toObject();
        record.hasLan = true;
        record.lanName = lan.value(QStringLiteral("name")).toString();
        record.lanIp = lan.value(QStringLiteral("ip")).toString();
        record.lanGateway = lan.value(QStringLiteral("gateway")).toString();
    }
    const QJsonValue vpnValue = data.value(QStringLiteral("vpn"));
    if (vpnValue.isObject()) {
        const QJsonObject vpn = vpnValue.toObject();
        record.hasVpn = true;
        record.vpnName = vpn.value(QStringLiteral("name")).toString();
        record.vpnIp = vpn.value(QStringLiteral("ip")).toString();
    }

    const QJsonObject tailscaleResponse =
        parseResponse(takeString(scampi_tailscale_status()));
    const QJsonObject tailscale =
        tailscaleResponse.value(QStringLiteral("data")).toObject();
    record.tailscaleAvailable =
        tailscale.value(QStringLiteral("available")).toBool();
    record.tailscaleState =
        parseTailscaleState(tailscale.value(QStringLiteral("state")).toString());
    const QJsonValue tailscaleIp = tailscale.value(QStringLiteral("ip"));
    if (tailscaleIp.isString()) {
        record.tailscaleIp = tailscaleIp.toString();
    }
    return record;
}

TailscaleCommandResult setTailscale(bool up) {
    TailscaleCommandResult result;
    try {
        const QJsonObject response =
            parseResponse(takeString(scampi_tailscale_set(up ? 1 : 0)));
        const QJsonObject data = response.value(QStringLiteral("data")).toObject();
        result.ok = data.value(QStringLiteral("ok")).toBool();
        result.message = data.value(QStringLiteral("message")).toString();
    } catch (const std::exception &exception) {
        result.ok = false;
        result.message = QString::fromUtf8(exception.what());
    }
    return result;
}

bool tailscaleDownSync() {
    return scampi_tailscale_down_sync() != 0;
}

ScampiReachability *newReachability() {
    return scampi_reachability_new();
}

void updateReachability(ScampiReachability *handle,
                        const QVector<ConnectionRecord> &connections) {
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
            {QStringLiteral("fingerprint"),
             connection.fingerprint.isEmpty() ? QJsonValue(QJsonValue::Null)
                                              : QJsonValue(connection.fingerprint)},
        });
    }
    const QByteArray json = QJsonDocument(targets).toJson(QJsonDocument::Compact);
    scampi_reachability_update(handle, json.constData());
}

QVector<ReachabilityEvent> pollReachability(ScampiReachability *handle) {
    if (handle == nullptr) {
        return {};
    }
    const QJsonObject response =
        parseResponse(takeString(scampi_reachability_poll(handle)));
    QVector<ReachabilityEvent> events;
    for (const QJsonValue &value :
         response.value(QStringLiteral("data")).toArray()) {
        const QJsonObject object = value.toObject();
        events.append(ReachabilityEvent{
            static_cast<qint64>(object.value(QStringLiteral("id")).toDouble()),
            parseReachability(object.value(QStringLiteral("status")).toString()),
        });
    }
    return events;
}

void freeReachability(ScampiReachability *handle) {
    if (handle != nullptr) {
        scampi_reachability_free(handle);
    }
}

bool recordHostFingerprint(ScampiSsh *session, qint64 connectionId) {
    return session != nullptr &&
           scampi_ssh_record_host_fingerprint(session, connectionId) == 1;
}

ScampiRdp *startRdp(const ConnectionRecord &connection, const QString &password) {
    const QByteArray host = connection.host.toUtf8();
    const QByteArray username = connection.username.toUtf8();
    const QByteArray passwordValue = password.toUtf8();
    const QByteArray domain = connection.domain.toUtf8();
    const QByteArray network = connection.rdpNetwork.toUtf8();
    const QByteArray security = connection.rdpSecurity.toUtf8();
    return scampi_rdp_start(
        host.constData(), static_cast<uint16_t>(connection.port),
        username.constData(),
        passwordValue.isEmpty() ? nullptr : passwordValue.constData(),
        domain.isEmpty() ? nullptr : domain.constData(),
        static_cast<uint32_t>(connection.rdpWidth),
        static_cast<uint32_t>(connection.rdpHeight),
        connection.rdpFullscreen ? 1 : 0,
        network.constData(), connection.rdpCertIgnore ? 1 : 0,
        security.constData());
}

bool rdpRunning(ScampiRdp *handle) {
    return handle != nullptr && scampi_rdp_running(handle) != 0;
}

int rdpExitCode(ScampiRdp *handle) {
    return handle != nullptr ? scampi_rdp_exit_code(handle) : -1;
}

QString rdpFailure(ScampiRdp *handle) {
    return handle != nullptr ? takeString(scampi_rdp_failure(handle)) : QString();
}

bool toggleRdpFullscreen(ScampiRdp *handle) {
    return handle != nullptr && scampi_rdp_toggle_fullscreen(handle) != 0;
}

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

bool bitwardenAvailable() {
    return scampi_bitwarden_available() != 0;
}

QJsonObject bitwardenSync(const QString &server, const QString &email,
                          const QString &password, bool cloud,
                          const QString &method, const QString &code,
                          QString *error) {
    const QByteArray serverValue = server.toUtf8();
    const QByteArray emailValue = email.toUtf8();
    const QByteArray passwordValue = password.toUtf8();
    const QByteArray methodValue = method.toUtf8();
    const QByteArray codeValue = code.toUtf8();
    const QJsonObject response = parseResponse(takeString(scampi_bitwarden_sync(
        serverValue.constData(), emailValue.constData(),
        passwordValue.constData(), cloud ? 1 : 0, methodValue.constData(),
        codeValue.constData())));
    if (error != nullptr) {
        error->clear();
        if (!response.value(QStringLiteral("ok")).toBool()) {
            *error = response.value(QStringLiteral("error")).toString();
        }
    }
    return response.value(QStringLiteral("data")).toObject();
}

QJsonObject bitwardenAutoSync(QString *error) {
    const QJsonObject response =
        parseResponse(takeString(scampi_bitwarden_auto_sync()));
    if (error != nullptr) {
        error->clear();
        if (!response.value(QStringLiteral("ok")).toBool()) {
            *error = response.value(QStringLiteral("error")).toString();
        }
    }
    return response.value(QStringLiteral("data")).toObject();
}

bool bitwardenDeleteConnection(qint64 id, QString *error) {
    const QJsonObject response = parseResponse(
        takeString(scampi_bitwarden_delete_connection(id)));
    if (error != nullptr) {
        error->clear();
        if (!response.value(QStringLiteral("ok")).toBool()) {
            *error = response.value(QStringLiteral("error")).toString();
        }
    }
    return response.value(QStringLiteral("ok")).toBool() &&
           response.value(QStringLiteral("data"))
               .toObject()
               .value(QStringLiteral("deleted"))
               .toBool();
}
