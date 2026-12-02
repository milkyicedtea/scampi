#include "sftp_dav_server.hpp"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QLocale>
#include <QPointer>
#include <QTcpSocket>
#include <QUuid>
#include <QXmlStreamWriter>

#include <algorithm>

namespace {

constexpr qint64 kMaxHeaderBytes = qint64{64} * 1024;
constexpr qint64 kMaxBodyBytes = qint64{1024} * 1024;
constexpr qint64 kChunkBytes = qint64{64} * 1024;
constexpr qint64 kMaxBufferedBytes = qint64{1024} * 1024;
constexpr qint64 kTokenIdleMs = qint64{30} * 60 * 1000;
constexpr const char *kAllow = "OPTIONS, GET, HEAD, PROPFIND";

QString davNamespace() { return QStringLiteral("DAV:"); }

QByteArray httpDate(const qint64 secondsSinceEpoch) {
    return QLocale::c()
        .toString(QDateTime::fromSecsSinceEpoch(secondsSinceEpoch).toUTC(),
                  QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"))
        .toLatin1();
}

// Decoded, non-empty path segments of a request target; the query is ignored.
QStringList pathSegments(const QByteArray &target) {
    QByteArray path = target;
    if (const qsizetype query = path.indexOf('?'); query >= 0) {
        path.truncate(query);
    }
    if (path.startsWith("http://") || path.startsWith("https://")) {
        path = QUrl(QString::fromLatin1(path)).path(QUrl::FullyEncoded).toLatin1();
    }
    QStringList segments;
    const QList<QByteArray> parts = path.split('/');
    for (const QByteArray &part : parts) {
        if (!part.isEmpty()) {
            segments.append(QUrl::fromPercentEncoding(part));
        }
    }
    return segments;
}

QString href(const QString &token, const QStringList &names, const bool collection) {
    QByteArray path = '/' + token.toLatin1();
    for (const QString &name : names) {
        path += '/' + QUrl::toPercentEncoding(name);
    }
    if (collection) {
        path += '/';
    }
    return QString::fromLatin1(path);
}

bool ownerExecutable(const QString &permissions) {
    return permissions.size() > 3 && (permissions.at(3) == QLatin1Char('x') || permissions.at(3) == QLatin1Char('s'));
}

void writeResponse(QXmlStreamWriter &xml, const QString &path, const SftpDavEntry &entry) {
    xml.writeStartElement(davNamespace(), QStringLiteral("response"));
    xml.writeTextElement(davNamespace(), QStringLiteral("href"), path);
    xml.writeStartElement(davNamespace(), QStringLiteral("propstat"));
    xml.writeStartElement(davNamespace(), QStringLiteral("prop"));
    xml.writeTextElement(davNamespace(), QStringLiteral("displayname"), entry.name);
    xml.writeStartElement(davNamespace(), QStringLiteral("resourcetype"));
    if (entry.isDir) {
        xml.writeEmptyElement(davNamespace(), QStringLiteral("collection"));
    }
    xml.writeEndElement();
    if (!entry.isDir) {
        xml.writeTextElement(davNamespace(), QStringLiteral("getcontentlength"), QString::number(entry.size));
        if (ownerExecutable(entry.permissions)) {
            xml.writeTextElement(davNamespace(), QStringLiteral("executable"), QStringLiteral("T"));
        }
    }
    if (entry.modified > 0) {
        xml.writeTextElement(davNamespace(), QStringLiteral("getlastmodified"),
                             QString::fromLatin1(httpDate(entry.modified)));
    }
    xml.writeEndElement(); // prop
    xml.writeTextElement(davNamespace(), QStringLiteral("status"), QStringLiteral("HTTP/1.1 200 OK"));
    xml.writeEndElement(); // propstat
    xml.writeEndElement(); // response
}

} // namespace

struct SftpDavServer::Directory {
    // Server-canonical path; a cycle guard against followed symlinks.
    QString canonical;
    QVector<SftpDavEntry> children;
};

struct SftpDavServer::Token {
    QString id;
    QVector<SftpDavEntry> roots;
    bool followSymlinks = false;
    bool cancelled = false;
    qint64 lastUsed = 0;
    int streams = 0;
    // Keyed by the '/'-joined names below the token (names never hold '/').
    QHash<QString, std::shared_ptr<const Directory>> directories;
};

struct SftpDavServer::Connection {
    QByteArray buffer;
    bool handled = false;
};

struct SftpDavServer::Stream {
    std::shared_ptr<Token> token;
    // `key` stays valid as a hash key after the socket is gone.
    QTcpSocket *key = nullptr;
    QPointer<QTcpSocket> socket;
    std::shared_ptr<SftpDavDownload> download;
    QFile file;
    qint64 modified = 0;
    qint64 total = -1;
    qint64 sent = 0;
    bool headersSent = false;
    bool closed = false;
};

namespace {

void writeHead(QTcpSocket *socket, const int code, const char *reason,
               const QList<std::pair<QByteArray, QByteArray>> &headers, const qint64 contentLength) {
    QByteArray head = "HTTP/1.1 " + QByteArray::number(code) + ' ' + reason + "\r\n";
    for (const auto &[name, value] : headers) {
        head += name + ": " + value + "\r\n";
    }
    head += "Content-Length: " + QByteArray::number(contentLength) + "\r\nConnection: close\r\n\r\n";
    socket->write(head);
}

void respond(QTcpSocket *socket, const int code, const char *reason,
             const QList<std::pair<QByteArray, QByteArray>> &headers = {}, const QByteArray &body = {}) {
    writeHead(socket, code, reason, headers, body.size());
    socket->write(body);
    socket->disconnectFromHost();
}

} // namespace

SftpDavServer::SftpDavServer(Lister lister, Downloader downloader, QObject *parent)
    : QObject(parent)
    , m_lister(std::move(lister))
    , m_downloader(std::move(downloader)) {
    m_server.listen(QHostAddress::LocalHost, 0);
    connect(&m_server, &QTcpServer::newConnection, this, &SftpDavServer::acceptConnections);
}

SftpDavServer::~SftpDavServer() {
    // Sockets are children of `m_server` and close with it; detach them first
    // so their signals never reach this half-destroyed server.
    const QList<QTcpSocket *> sockets = m_server.findChildren<QTcpSocket *>();
    for (QTcpSocket *socket : sockets) {
        QObject::disconnect(socket, nullptr, this, nullptr);
    }
    const QHash<QTcpSocket *, std::shared_ptr<Stream>> streams = std::exchange(m_streams, {});
    for (const std::shared_ptr<Stream> &stream : streams) {
        closeStream(stream, true);
    }
}

bool SftpDavServer::isListening() const { return m_server.isListening(); }

quint16 SftpDavServer::port() const { return m_server.serverPort(); }

QList<QUrl> SftpDavServer::registerDrag(const QVector<SftpDavEntry> &roots, const bool followSymlinks,
                                        const QString &scheme) {
    if (!m_server.isListening() || roots.isEmpty()) {
        return {};
    }
    pruneTokens();
    auto token = std::make_shared<Token>();
    token->id = QUuid::createUuid().toString(QUuid::Id128);
    token->roots = roots;
    token->followSymlinks = followSymlinks;
    token->lastUsed = QDateTime::currentMSecsSinceEpoch();
    m_tokens.insert(token->id, token);

    QList<QUrl> urls;
    urls.reserve(roots.size());
    for (const SftpDavEntry &root : roots) {
        QUrl url;
        url.setScheme(scheme);
        url.setHost(QStringLiteral("127.0.0.1"));
        url.setPort(m_server.serverPort());
        url.setPath(QLatin1Char('/') + token->id + QLatin1Char('/') + root.name +
                    (root.isDir ? QStringLiteral("/") : QString()));
        urls.append(url);
    }
    return urls;
}

void SftpDavServer::pruneTokens() {
    const qint64 cutoff = QDateTime::currentMSecsSinceEpoch() - kTokenIdleMs;
    for (auto it = m_tokens.begin(); it != m_tokens.end();) {
        const Token &token = *it.value();
        it = token.streams == 0 && token.lastUsed < cutoff ? m_tokens.erase(it) : std::next(it);
    }
}

void SftpDavServer::acceptConnections() {
    while (QTcpSocket *socket = m_server.nextPendingConnection()) {
        m_connections.insert(socket, std::make_shared<Connection>());
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] { readRequest(socket); });
        connect(socket, &QTcpSocket::bytesWritten, this, [this, socket] {
            if (const std::shared_ptr<Stream> stream = m_streams.value(socket); stream != nullptr) {
                pump(stream);
            }
        });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] { socketClosed(socket); });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }
}

void SftpDavServer::socketClosed(QTcpSocket *socket) {
    m_connections.remove(socket);
    if (const std::shared_ptr<Stream> stream = m_streams.value(socket); stream != nullptr) {
        closeStream(stream, true);
    }
}

void SftpDavServer::readRequest(QTcpSocket *socket) {
    const std::shared_ptr<Connection> connection = m_connections.value(socket);
    if (connection == nullptr || connection->handled) {
        socket->readAll();
        return;
    }
    connection->buffer.append(socket->readAll());
    const qsizetype headerEnd = connection->buffer.indexOf("\r\n\r\n");
    if (headerEnd < 0) {
        if (connection->buffer.size() > kMaxHeaderBytes) {
            connection->handled = true;
            respond(socket, 431, "Request Header Fields Too Large");
        }
        return;
    }
    const QList<QByteArray> lines = connection->buffer.left(headerEnd).split('\n');
    const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
    QByteArray depth;
    qint64 contentLength = 0;
    for (qsizetype i = 1; i < lines.size(); ++i) {
        const QByteArray &line = lines.at(i);
        const qsizetype colon = line.indexOf(':');
        if (colon <= 0) {
            continue;
        }
        const QByteArray name = line.left(colon).trimmed().toLower();
        const QByteArray value = line.mid(colon + 1).trimmed();
        if (name == "content-length") {
            contentLength = value.toLongLong();
        } else if (name == "depth") {
            depth = value;
        }
    }
    if (requestLine.size() < 2 || contentLength < 0) {
        connection->handled = true;
        respond(socket, 400, "Bad Request");
        return;
    }
    if (contentLength > kMaxBodyBytes) {
        connection->handled = true;
        respond(socket, 413, "Content Too Large");
        return;
    }
    // The body is read before answering: closing with unread input would
    // reset the connection and lose the response.
    if (connection->buffer.size() < headerEnd + 4 + contentLength) {
        return;
    }
    connection->handled = true;
    connection->buffer.clear();
    dispatch(socket, requestLine.at(0), requestLine.at(1), depth);
}

void SftpDavServer::dispatch(QTcpSocket *socket, const QByteArray &method, const QByteArray &target,
                             const QByteArray &depth) {
    if (method == "OPTIONS") {
        respond(socket, 200, "OK", {{"DAV", "1"}, {"Allow", kAllow}, {"MS-Author-Via", "DAV"}});
        return;
    }
    const bool propfindRequest = method == "PROPFIND";
    const bool getRequest = method == "GET";
    const bool headRequest = method == "HEAD";
    if (!propfindRequest && !getRequest && !headRequest) {
        respond(socket, 405, "Method Not Allowed", {{"Allow", kAllow}});
        return;
    }
    const QStringList segments = pathSegments(target);
    const std::shared_ptr<Token> token = segments.isEmpty() ? nullptr : m_tokens.value(segments.first());
    if (token == nullptr || segments.size() < 2) {
        respond(socket, 404, "Not Found");
        return;
    }
    if (token->cancelled) {
        respond(socket, 410, "Gone");
        return;
    }
    token->lastUsed = QDateTime::currentMSecsSinceEpoch();
    const QStringList names = segments.mid(1);
    if (propfindRequest) {
        propfind(socket, token, names, depth != "0");
    } else {
        get(socket, token, names, headRequest);
    }
}

QCoro::Task<> SftpDavServer::propfind(QTcpSocket *socket, const std::shared_ptr<Token> token, const QStringList names,
                                      const bool children) {
    const QPointer<SftpDavServer> self(this);
    const QPointer<QTcpSocket> guard(socket);
    const std::optional<SftpDavEntry> node = co_await resolve(token, names);
    if (self.isNull() || guard.isNull()) {
        co_return;
    }
    if (token->cancelled) {
        respond(socket, 410, "Gone");
        co_return;
    }
    if (!node.has_value()) {
        respond(socket, 404, "Not Found");
        co_return;
    }

    QByteArray body;
    QXmlStreamWriter xml(&body);
    xml.writeStartDocument();
    xml.writeDefaultNamespace(davNamespace());
    xml.writeStartElement(davNamespace(), QStringLiteral("multistatus"));
    writeResponse(xml, href(token->id, names, node->isDir), *node);
    if (children && node->isDir) {
        const std::shared_ptr<const Directory> listing = co_await directory(token, names, *node);
        if (self.isNull() || guard.isNull()) {
            co_return;
        }
        if (listing == nullptr) {
            // An empty answer would copy an empty folder in place of an
            // unreadable one; the file manager must see the error.
            respond(socket, 403, "Forbidden");
            co_return;
        }
        for (const SftpDavEntry &child : listing->children) {
            QStringList childNames = names;
            childNames.append(child.name);
            const SftpDavEntry entry = co_await classify(token, childNames, child);
            if (self.isNull() || guard.isNull()) {
                co_return;
            }
            writeResponse(xml, href(token->id, childNames, entry.isDir), entry);
        }
    }
    xml.writeEndElement();
    xml.writeEndDocument();
    respond(socket, 207, "Multi-Status", {{"Content-Type", "application/xml; charset=utf-8"}}, body);
}

QCoro::Task<> SftpDavServer::get(QTcpSocket *socket, const std::shared_ptr<Token> token, const QStringList names,
                                 const bool headOnly) {
    const QPointer<SftpDavServer> self(this);
    const QPointer<QTcpSocket> guard(socket);
    const std::optional<SftpDavEntry> node = co_await resolve(token, names);
    if (self.isNull() || guard.isNull()) {
        co_return;
    }
    if (token->cancelled) {
        respond(socket, 410, "Gone");
        co_return;
    }
    if (!node.has_value()) {
        respond(socket, 404, "Not Found");
        co_return;
    }
    if (node->isDir) {
        respond(socket, 405, "Method Not Allowed", {{"Allow", "OPTIONS, PROPFIND"}});
        co_return;
    }
    QList<Header> headers{{"Content-Type", "application/octet-stream"}};
    if (node->modified > 0) {
        headers.emplaceBack("Last-Modified", httpDate(node->modified));
    }
    if (headOnly) {
        writeHead(socket, 200, "OK", headers, node->size);
        socket->disconnectFromHost();
        co_return;
    }

    const std::shared_ptr<SftpDavDownload> download = m_downloader(node->remotePath);
    if (download == nullptr) {
        respond(socket, 503, "Service Unavailable");
        co_return;
    }
    auto stream = std::make_shared<Stream>();
    stream->token = token;
    stream->key = socket;
    stream->socket = socket;
    stream->download = download;
    stream->modified = node->modified;
    token->streams++;
    m_streams.insert(socket, stream);
    const std::weak_ptr<Stream> weak = stream;
    download->changed = [this, weak] {
        if (const std::shared_ptr<Stream> locked = weak.lock(); locked != nullptr) {
            pump(locked);
        }
    };
    pump(stream);
}

QCoro::Task<std::optional<SftpDavEntry>> SftpDavServer::resolve(const std::shared_ptr<Token> token,
                                                                const QStringList names) {
    const QPointer<SftpDavServer> self(this);
    const QVector<SftpDavEntry> &roots = token->roots;
    const QString &rootName = names.constFirst();
    const auto root =
        std::ranges::find_if(roots, [&rootName](const SftpDavEntry &entry) { return entry.name == rootName; });
    if (root == roots.cend()) {
        co_return std::nullopt;
    }
    SftpDavEntry node = *root;
    for (qsizetype i = 1; i < names.size(); ++i) {
        const std::shared_ptr<const Directory> parent = co_await directory(token, names.mid(0, i), node);
        if (self.isNull() || parent == nullptr) {
            co_return std::nullopt;
        }
        const QString &name = names.at(i);
        const auto child =
            std::ranges::find_if(parent->children, [&name](const SftpDavEntry &entry) { return entry.name == name; });
        if (child == parent->children.cend()) {
            co_return std::nullopt;
        }
        node = *child;
    }
    node = co_await classify(token, names, node);
    if (self.isNull()) {
        co_return std::nullopt;
    }
    co_return node;
}

QCoro::Task<std::shared_ptr<const SftpDavServer::Directory>>
SftpDavServer::directory(const std::shared_ptr<Token> token, const QStringList names, const SftpDavEntry node) {
    const QString key = names.join(QLatin1Char('/'));
    if (std::shared_ptr<const Directory> cached = token->directories.value(key); cached != nullptr) {
        co_return cached;
    }
    if (!node.isDir && !(node.isSymlink && token->followSymlinks)) {
        co_return nullptr;
    }
    const QPointer<SftpDavServer> self(this);
    const Result<SftpListing> listing = co_await m_lister(node.remotePath);
    if (self.isNull() || !listing.ok) {
        co_return nullptr;
    }
    if (std::shared_ptr<const Directory> cached = token->directories.value(key); cached != nullptr) {
        co_return cached;
    }
    auto result = std::make_shared<Directory>();
    result->canonical = listing.value.path;
    bool cycle = false;
    for (qsizetype i = 1; i < names.size() && !cycle; ++i) {
        const std::shared_ptr<const Directory> ancestor =
            token->directories.value(names.mid(0, i).join(QLatin1Char('/')));
        cycle = ancestor != nullptr && ancestor->canonical == result->canonical;
    }
    if (!cycle) {
        result->children.reserve(listing.value.entries.size());
        for (const SftpEntryRecord &entry : listing.value.entries) {
            if (entry.isSymlink && !token->followSymlinks) {
                continue;
            }
            result->children.append(SftpDavEntry{
                .name = entry.name,
                .remotePath = entry.path,
                .size = entry.size,
                .modified = entry.modified,
                .isDir = entry.isDir,
                .isSymlink = entry.isSymlink,
                .permissions = entry.permissions,
            });
        }
    }
    token->directories.insert(key, result);
    co_return result;
}

QCoro::Task<SftpDavEntry> SftpDavServer::classify(const std::shared_ptr<Token> token, const QStringList names,
                                                  SftpDavEntry node) {
    // Listings report the link itself: a followed link is a directory when it
    // can be listed.
    if (node.isDir || !node.isSymlink || !token->followSymlinks) {
        co_return node;
    }
    const std::shared_ptr<const Directory> listing = co_await directory(token, names, node);
    node.isDir = listing != nullptr;
    co_return node;
}

void SftpDavServer::pump(const std::shared_ptr<Stream> &stream) {
    if (stream->closed) {
        return;
    }
    if (stream->socket.isNull()) {
        closeStream(stream, true);
        return;
    }
    const SftpDavDownload &download = *stream->download;
    if (download.finished && !download.ok) {
        if (download.userCancelled) {
            cancelToken(stream->token);
        } else {
            failStream(stream, 502, "Bad Gateway");
        }
        return;
    }
    QTcpSocket *socket = stream->socket;
    if (!stream->headersSent) {
        qint64 total = download.total;
        if (total < 0 && download.finished) {
            total = QFileInfo(download.localPath).size();
        }
        if (total < 0) {
            return;
        }
        stream->total = total;
        QList<Header> headers{{"Content-Type", "application/octet-stream"}};
        if (stream->modified > 0) {
            headers.emplaceBack("Last-Modified", httpDate(stream->modified));
        }
        writeHead(socket, 200, "OK", headers, total);
        stream->headersSent = true;
    }
    if (!stream->file.isOpen()) {
        stream->file.setFileName(download.localPath);
        // Unbuffered: the transfer keeps appending; every read asks the file.
        if (!stream->file.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) {
            if (download.finished) {
                closeStream(stream, true);
            }
            return;
        }
    }
    bool drained = false;
    while (stream->sent < stream->total && socket->bytesToWrite() < kMaxBufferedBytes) {
        const QByteArray chunk = stream->file.read(std::min(kChunkBytes, stream->total - stream->sent));
        if (chunk.isEmpty()) {
            drained = true;
            break;
        }
        socket->write(chunk);
        stream->sent += chunk.size();
    }
    if (!download.finished) {
        return;
    }
    if (stream->sent < stream->total) {
        // More to send once the socket drains; a file shorter than announced
        // must not end like a complete body.
        if (drained) {
            closeStream(stream, true);
        }
        return;
    }
    // The file changed size during the transfer: the body sent is not it.
    closeStream(stream, stream->file.size() != stream->total);
}

void SftpDavServer::failStream(const std::shared_ptr<Stream> &stream, const int code, const char *reason) {
    if (stream->closed) {
        return;
    }
    if (!stream->headersSent && !stream->socket.isNull()) {
        writeHead(stream->socket, code, reason, {}, 0);
        closeStream(stream, false);
        return;
    }
    closeStream(stream, true);
}

void SftpDavServer::closeStream(const std::shared_ptr<Stream> &stream, const bool abort) {
    if (stream->closed) {
        return;
    }
    stream->closed = true;
    m_streams.remove(stream->key);
    m_connections.remove(stream->key);
    stream->token->streams--;
    stream->file.close();
    if (QTcpSocket *socket = stream->socket; socket != nullptr) {
        QObject::disconnect(socket, nullptr, this, nullptr);
        if (abort) {
            socket->abort();
        } else {
            socket->disconnectFromHost();
        }
    }
    const SftpDavDownload &download = *stream->download;
    const bool delivered = stream->headersSent && stream->sent >= stream->total;
    if (download.release != nullptr && (download.finished || !delivered)) {
        download.release();
    }
}

void SftpDavServer::cancelToken(const std::shared_ptr<Token> &token) {
    token->cancelled = true;
    QVector<std::shared_ptr<Stream>> streams;
    for (const std::shared_ptr<Stream> &stream : std::as_const(m_streams)) {
        if (stream->token == token) {
            streams.append(stream);
        }
    }
    for (const std::shared_ptr<Stream> &stream : std::as_const(streams)) {
        failStream(stream, 410, "Gone");
    }
}
