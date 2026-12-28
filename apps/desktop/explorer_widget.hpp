#pragma once

#include <QCoro/QCoroTask>
#include <QByteArray>
#include <QElapsedTimer>
#include <QPointer>
#include <QStringList>
#include <QUrl>
#include <QWidget>

#include <array>
#include <functional>
#include <memory>

#include "rust_bridge.hpp"
#include "theme.hpp"

class QAction;
class QComboBox;
class QGraphicsOpacityEffect;
class QLabel;
class QLineEdit;
class QMenu;
class QProcess;
class QProgressBar;
class QPushButton;
class QSplitter;
class QTableWidget;
class QTableWidgetItem;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

struct ExplorerConnection {
    ConnectionRecord connection;
    QString password;
    QString passphrase;
    JumpHostRecord jump;
};

enum class ExplorerTransferProtocol : quint8 {
    Sftp,
    Rsync,
};

struct ExplorerRsyncOptions {
    bool archive = true;
    bool compress = false;
    bool deleteExtras = false;
};

enum TransferColumn {
    TransferDirection = 0,
    TransferFile,
    TransferProgress,
    TransferSpeed,
    TransferState,
    TransferStarted,
    TransferEnded,
    TransferColumnCount,
};

struct SftpDropEntry {
    QString path;
    bool isDir = false;
    bool isSymlink = false;
    qint64 size = 0;
    qint64 modified = 0;
    QString permissions;
};

// Per-transfer behaviour beyond the plain upload/download.
struct SftpTransferOptions {
    bool openWhenDone = false;
    // Drag exports download to a .part path, then publish it here on success.
    QString publishPath;
    // Direction column text; empty for «↑ Upload» / «↓ Download».
    QString label;
    // Download target in the row tooltip; empty for the local path.
    QString destination;
    // Reload both panes once the queue is idle.
    bool refreshPanes = true;
    // Directory sync (trailing slash semantics for rsync; recursion for SFTP).
    bool directory = false;
    std::function<void(const TransferStatus &)> onProgress;
    // `cancelled`: cancelled from the transfer table (or by the code that
    // started the job), not failed.
    std::function<void(bool ok, bool cancelled)> onFinished;
};

struct SftpTransferJob {
    quint64 id = 0;
    bool upload = false;
    bool openWhenDone = false;
    bool refreshPanes = true;
    bool directory = false;
    bool followSymlinks = false;
    ExplorerTransferProtocol protocol = ExplorerTransferProtocol::Sftp;
    ExplorerRsyncOptions rsyncOptions;
    QString local;
    QString remote;
    // Drag exports download to a .part path, then publish it here on success.
    QString publishPath;
    std::function<void(const TransferStatus &)> onProgress;
    std::function<void(bool, bool)> onFinished;
    int slot = -1;
    int row = -1;
    ScampiTransfer *transfer = nullptr;
    std::shared_ptr<BridgeRequest<TransferStatus>> request;
    QProcess *rsyncProcess = nullptr;
    QByteArray rsyncStdout;
    QByteArray rsyncStderr;
    qint64 rsyncPercent = -1;
    qint64 rsyncSpeed = 0;
    qint64 rsyncBytes = 0;
    QString rsyncError;
    bool rsyncDone = false;
    QProgressBar *progress = nullptr;
    QTableWidgetItem *speedItem = nullptr;
    QTableWidgetItem *statusItem = nullptr;
    QTableWidgetItem *startedItem = nullptr;
    QTableWidgetItem *endedItem = nullptr;
    QElapsedTimer speedTimer;
    bool cancelled = false;
};

void updateTransferSpeed(const SftpTransferJob *job, quint64 transferred);

// Folder `name` in Scampi's cache: `~/.cache/scampi/<name>` on Linux.
[[nodiscard]] QString explorerCacheDirectory(const QString &name);

enum class SftpPane : quint8 {
    Local,
    Remote,
};

enum class SftpNewKind : quint8 {
    Directory,
    File,
    Symlink,
};

class SftpDavServer;
struct SftpDavDownload;

class ExplorerWidget : public QWidget {
    Q_OBJECT

public:
    ExplorerWidget(ScampiSsh *session, const QString &title, QWidget *parent = nullptr,
                   ExplorerConnection connection = {});
    ~ExplorerWidget() override;

    [[nodiscard]] ScampiSsh *sshHandle() const;
    [[nodiscard]] QString currentRemotePath() const;
    // Re-tints the icon buttons and menus for the active UI theme.
    void applyPalette(const Palette &palette);
    // Applies the saved «Ricerca speculare» preference without emitting mirrorSearchChanged.
    void setMirrorSearch(bool enabled);

signals:
    void statusMessage(const QString &message, bool error);
    // Open a new terminal on this browser's SSH connection, starting in `remotePath`.
    void remoteTerminalRequested(const QString &remotePath);
    // The user toggled «Ricerca speculare»; the window persists it as a setting.
    void mirrorSearchChanged(bool enabled);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct DragExport;

    struct PaneUi {
        QWidget *container = nullptr;
        QToolButton *up = nullptr;
        QLineEdit *path = nullptr;
        QToolButton *refresh = nullptr;
        QToolButton *create = nullptr;
        QToolButton *search = nullptr;
        QToolButton *terminal = nullptr;
        QLineEdit *filter = nullptr;
        QTreeWidget *tree = nullptr;
        QGraphicsOpacityEffect *dim = nullptr;
        // Last successfully loaded directory; `path` may hold unsubmitted edits.
        QString directory;
    };

    void setupUi(const QString &title);
    QWidget *buildPane(SftpPane pane, QWidget *parent);
    [[nodiscard]] PaneUi &paneUi(SftpPane pane);
    [[nodiscard]] const PaneUi &paneUi(SftpPane pane) const;
    void setActivePane(SftpPane pane);
    void applyIcons();
    [[nodiscard]] QIcon icon(const QString &name) const;
    void loadLocal(const QString &path);
    QCoro::Task<> loadRemote(QString path);
    void reload(SftpPane pane);
    void goUp(SftpPane pane);
    void populateRemote(const QVector<SftpEntryRecord> &entries) const;
    void applyFilter(SftpPane pane) const;
    void setSearchVisible(SftpPane pane, bool visible);
    void showContextMenu(SftpPane pane, const QPoint &position);
    void populateNewMenu(QMenu *menu, SftpPane pane, const QString &directory);
    [[nodiscard]] QString targetDirectory(SftpPane pane, const QTreeWidgetItem *item) const;
    [[nodiscard]] QTreeWidgetItem *singleSelectedFolder(SftpPane pane) const;
    [[nodiscard]] bool remoteReady() const;
    void transferSelection(SftpPane pane);
    void openSelection(SftpPane pane);
    QCoro::Task<> renameSelection(SftpPane pane);
    QCoro::Task<> deleteSelection(SftpPane pane);
    QCoro::Task<> chmodSelection(SftpPane pane);
    QCoro::Task<> createEntry(SftpPane pane, SftpNewKind kind, QString directory);
    void openTerminal(SftpPane pane, const QString &directory);
    QCoro::Task<> uploadEntries(QVector<SftpDropEntry> entries, QString remoteDirectory);
    QCoro::Task<> downloadEntries(QVector<SftpDropEntry> entries, QString localDirectory);
    [[nodiscard]] bool lookupDragCache(const QVector<SftpDropEntry> &entries, QStringList *paths) const;
    void beginDragExport(const QVector<SftpDropEntry> &entries, std::function<bool(const QStringList &)> done,
                         bool clipboardFallback = true);
    [[nodiscard]] QStringList exportForDragBlocking(const QVector<SftpDropEntry> &entries);
    QCoro::Task<> enqueueExportDirectory(QString remoteDir, QString staging, std::shared_ptr<DragExport> batch);
    QCoro::Task<> exportDirectoryRecursive(QString remoteDir, QString staging, QSet<QString> visited,
                                           std::shared_ptr<DragExport> batch);
    void maybeFinishDragExport(const std::shared_ptr<DragExport> &batch);
    // WebDAV URLs for a remote drag to the system file manager; empty when
    // the platform has no WebDAV-capable file manager integration.
    [[nodiscard]] QList<QUrl> davUrls(const QVector<SftpDropEntry> &entries) const;
    std::shared_ptr<SftpDavDownload> startDavDownload(const QString &remotePath);
    [[nodiscard]] QString davStagingRoot();
    QCoro::Task<> uploadDirectoryRecursive(QString localDir, QString remoteDir, QSet<QString> visited);
    QCoro::Task<> downloadDirectoryRecursive(QString remoteDir, QString localDir, QSet<QString> visited);
    QCoro::Task<bool> ensureRemoteDirectory(QString path);
    [[nodiscard]] bool followSymlinks() const;
    [[nodiscard]] ExplorerRsyncOptions rsyncOptions() const;
    [[nodiscard]] ExplorerTransferProtocol transferProtocol() const;
    void setTransferProtocol(ExplorerTransferProtocol protocol);
    void updateProtocolOptions();
    SftpTransferJob *enqueueTransfer(bool upload, const QString &local, const QString &remote,
                                     SftpTransferOptions options = {});
    void startNextTransfers();
    // SFTP protocol engine (explorer_sftp.cpp).
    void startSftpJob(SftpTransferJob *job);
    QCoro::Task<> runSftpTransfer(SftpTransferJob *job);
    static void pollSftpJob(SftpTransferJob *job);
    void cancelSftpJob(SftpTransferJob *job);
    // rsync protocol engine (explorer_rsync.cpp).
    void startRsyncJob(SftpTransferJob *job);
    static void pollRsyncJob(SftpTransferJob *job);
    void handleRsyncOutput(SftpTransferJob *job);
    void finishRsyncJob(SftpTransferJob *job, int exitCode, bool normalExit);
    void cancelRsyncJob(SftpTransferJob *job);
    void freeRsyncJob(SftpTransferJob *job);
    [[nodiscard]] QString ensureRsyncAskpassScript();
    static void notifyTransferProgress(void *ctx);
    void scheduleTransferPoll();
    void pollTransfers();
    void finishTransfer(SftpTransferJob *job, const TransferStatus &status);
    void notifyJobFinished(SftpTransferJob *job, bool ok);
    void cancelJob(SftpTransferJob *job);
    void cancelSelectedTransfer();
    void cancelAllTransfers();
    // Transfer table columns always fill the viewport, split by m_transferShares.
    [[nodiscard]] int transferColumnsWidth() const;
    void layoutTransferColumns(int first, int width);
    void transferColumnResized(int column, int size);
    void updateTransferUi() const;
    void updateQueueLabel() const;
    [[nodiscard]] int nextFreeSlot() const;
    [[nodiscard]] SftpTransferJob *jobForRow(int row) const;
    void setBusy(bool busy, const QString &message = {});
    void showStatus(const QString &message) const;
    void showError(const QString &message);

    ScampiSsh *m_session = nullptr;
    ExplorerConnection m_connection;
    ExplorerTransferProtocol m_protocol = ExplorerTransferProtocol::Sftp;
    PaneUi m_local;
    PaneUi m_remote;
    Palette m_palette = darkPalette();
    QPushButton *m_upload = nullptr;
    QPushButton *m_download = nullptr;
    SftpPane m_activePane = SftpPane::Remote;
    QAction *m_mirrorSearch = nullptr;
    QLabel *m_status = nullptr;
    QSplitter *m_splitter = nullptr;
    QTimer *m_transferPollTimer = nullptr;
    QWidget *m_transferPanel = nullptr;
    QTableWidget *m_transferTable = nullptr;
    // Fraction of the table width per TransferColumn; sums to 1.
    std::array<double, TransferColumnCount> m_transferShares{0.10, 0.25, 0.20, 0.10, 0.17, 0.09, 0.09};
    bool m_layingOutTransferColumns = false;
    QLabel *m_transferSummary = nullptr;
    QComboBox *m_protocolCombo = nullptr;
    QWidget *m_sftpOptions = nullptr;
    QToolButton *m_rsyncOptions = nullptr;
    QAction *m_rsyncArchive = nullptr;
    QAction *m_rsyncCompress = nullptr;
    QAction *m_rsyncDelete = nullptr;
    QComboBox *m_policy = nullptr;
    QComboBox *m_symlinks = nullptr;
    QString m_rsyncAskpassPath;
    QPushButton *m_cancelSelected = nullptr;
    QPushButton *m_cancelAll = nullptr;
    QVector<SftpTransferJob *> m_pending;
    QVector<SftpTransferJob *> m_active;
    QVector<SftpTransferJob *> m_jobs;
    std::shared_ptr<DragExport> m_dragExport;
    SftpDavServer *m_davServer = nullptr;
    // Per-browser staging folder for WebDAV downloads; created on first use.
    QString m_davStaging;
    quint64 m_nextDavFile = 1;
    int m_concurrency = 1;
    quint64 m_nextJob = 1;
    bool m_busy = false;
    bool m_refreshWhenIdle = false;
};
