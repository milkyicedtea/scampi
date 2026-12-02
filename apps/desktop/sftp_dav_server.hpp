#pragma once

#include <QCoro/QCoroTask>
#include <QHash>
#include <QObject>
#include <QStringList>
#include <QTcpServer>
#include <QUrl>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "rust_bridge.hpp"

class QTcpSocket;

// One remote file the server streams while an SFTP transfer writes it to
// `localPath`. The provider fills the transfer state and calls `notify()`.
struct SftpDavDownload {
    QString localPath;
    // Final size; -1 until the transfer knows it.
    qint64 total = -1;
    bool finished = false;
    bool ok = false;
    // Cancelled in Scampi: the whole drag stops.
    bool userCancelled = false;
    // Provider state: the server called `release`.
    bool released = false;
    // Set by the server: new bytes, a known total, or the end.
    std::function<void()> changed;
    // Set by the provider; the server calls it when it gives up on the file
    // before the transfer ends (cancel it) or after the transfer ended (clean
    // up). A response that got every byte while the transfer is still closing
    // drops the download without calling it.
    std::function<void()> release;

    void notify() const {
        if (changed != nullptr) {
            changed();
        }
    }
};

// A dragged remote entry, or one found while listing a dragged directory.
struct SftpDavEntry {
    QString name;
    QString remotePath;
    qint64 size = 0;
    qint64 modified = 0;
    bool isDir = false;
    bool isSymlink = false;
    QString permissions;
};

// Read-only WebDAV view of dragged remote entries on 127.0.0.1. A file manager
// copies the `webdav://`/`dav://` URLs by listing collections (PROPFIND) and
// fetching files (GET); each GET starts one SFTP transfer and streams it while
// it downloads. Closing a response early cancels its transfer; a Scampi-side
// cancel aborts every open response of the drag and refuses the next ones.
class SftpDavServer : public QObject {
public:
    using Lister = std::function<BridgeRequest<SftpListing>(const QString &remotePath)>;
    // nullptr when the transfer cannot start.
    using Downloader = std::function<std::shared_ptr<SftpDavDownload>(const QString &remotePath)>;

    SftpDavServer(Lister lister, Downloader downloader, QObject *parent = nullptr);
    ~SftpDavServer() override;
    Q_DISABLE_COPY_MOVE(SftpDavServer)

    [[nodiscard]] bool isListening() const;
    [[nodiscard]] quint16 port() const;
    // One token per drag and one URL per root, in order; collections end with
    // '/'. Empty when the server is not listening or `roots` is empty.
    [[nodiscard]] QList<QUrl> registerDrag(const QVector<SftpDavEntry> &roots, bool followSymlinks,
                                           const QString &scheme);

private:
    struct Directory;
    struct Token;
    struct Connection;
    struct Stream;
    using Header = std::pair<QByteArray, QByteArray>;

    void acceptConnections();
    void readRequest(QTcpSocket *socket);
    void socketClosed(QTcpSocket *socket);
    void dispatch(QTcpSocket *socket, const QByteArray &method, const QByteArray &target, const QByteArray &depth);
    QCoro::Task<> propfind(QTcpSocket *socket, std::shared_ptr<Token> token, QStringList names, bool children);
    QCoro::Task<> get(QTcpSocket *socket, std::shared_ptr<Token> token, QStringList names, bool headOnly);
    QCoro::Task<std::optional<SftpDavEntry>> resolve(std::shared_ptr<Token> token, QStringList names);
    QCoro::Task<std::shared_ptr<const Directory>> directory(std::shared_ptr<Token> token, QStringList names,
                                                            SftpDavEntry node);
    QCoro::Task<SftpDavEntry> classify(std::shared_ptr<Token> token, QStringList names, SftpDavEntry node);
    void pump(const std::shared_ptr<Stream> &stream);
    void failStream(const std::shared_ptr<Stream> &stream, int code, const char *reason);
    void closeStream(const std::shared_ptr<Stream> &stream, bool abort);
    void cancelToken(const std::shared_ptr<Token> &token);
    void pruneTokens();

    Lister m_lister;
    Downloader m_downloader;
    QTcpServer m_server;
    QHash<QTcpSocket *, std::shared_ptr<Connection>> m_connections;
    QHash<QTcpSocket *, std::shared_ptr<Stream>> m_streams;
    QHash<QString, std::shared_ptr<Token>> m_tokens;
};
