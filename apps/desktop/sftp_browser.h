#pragma once

#include <QWidget>

#include "rust_bridge.h"
#include "theme.h"

class QAction;
class QComboBox;
class QFutureWatcherBase;
class QGraphicsOpacityEffect;
class QLabel;
class QLineEdit;
class QMenu;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

struct SftpListResult {
    SftpListing listing;
    QString error;
};

struct SftpDropEntry {
    QString path;
    bool isDir = false;
    bool isSymlink = false;
};

struct SftpTransferJob;

enum class SftpPane : quint8 {
    Local,
    Remote,
};

enum class SftpNewKind : quint8 {
    Directory,
    File,
    Symlink,
};

class SftpBrowserWidget : public QWidget {
    Q_OBJECT

public:
    SftpBrowserWidget(ScampiSsh *session, const QString &title, QWidget *parent = nullptr);
    ~SftpBrowserWidget() override;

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
    void trackWatcher(QFutureWatcherBase *watcher);
    void untrackWatcher(QFutureWatcherBase *watcher);
    void loadLocal(const QString &path);
    void loadRemote(const QString &path);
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
    void renameSelection(SftpPane pane);
    void deleteSelection(SftpPane pane);
    void chmodSelection(SftpPane pane);
    void createEntry(SftpPane pane, SftpNewKind kind, const QString &directory);
    void openTerminal(SftpPane pane, const QString &directory);
    void uploadEntries(const QVector<SftpDropEntry> &entries, const QString &remoteDirectory);
    void downloadEntries(const QVector<SftpDropEntry> &entries, const QString &localDirectory);
    void uploadDirectoryRecursive(const QString &localDir, const QString &remoteDir, QSet<QString> &visited);
    void downloadDirectoryRecursive(const QString &remoteDir, const QString &localDir, QSet<QString> &visited);
    bool ensureRemoteDirectory(const QString &path);
    [[nodiscard]] bool followSymlinks() const;
    void enqueueTransfer(bool upload, const QString &local, const QString &remote, bool openWhenDone = false);
    void startNextTransfers();
    void pollTransfers();
    void finishTransfer(SftpTransferJob *job, const TransferStatus &status);
    void cancelSelectedTransfer();
    void cancelAllTransfers();
    void updateTransferUi() const;
    void updateQueueLabel() const;
    [[nodiscard]] int nextFreeSlot() const;
    [[nodiscard]] SftpTransferJob *jobForRow(int row) const;
    void setBusy(bool busy, const QString &message = {});
    void showStatus(const QString &message) const;
    void showError(const QString &message);

    ScampiSsh *m_session = nullptr;
    PaneUi m_local;
    PaneUi m_remote;
    Palette m_palette = darkPalette();
    QPushButton *m_upload = nullptr;
    QPushButton *m_download = nullptr;
    SftpPane m_activePane = SftpPane::Remote;
    QAction *m_mirrorSearch = nullptr;
    QLabel *m_status = nullptr;
    QWidget *m_transferPanel = nullptr;
    QTableWidget *m_transferTable = nullptr;
    QLabel *m_transferSummary = nullptr;
    QComboBox *m_policy = nullptr;
    QComboBox *m_symlinks = nullptr;
    QPushButton *m_cancelSelected = nullptr;
    QPushButton *m_cancelAll = nullptr;
    QTimer *m_transferTimer = nullptr;
    QVector<SftpTransferJob *> m_pending;
    QVector<SftpTransferJob *> m_active;
    QVector<SftpTransferJob *> m_jobs;
    QVector<QFutureWatcherBase *> m_watchers;
    int m_concurrency = 1;
    quint64 m_nextJob = 1;
    bool m_busy = false;
};
