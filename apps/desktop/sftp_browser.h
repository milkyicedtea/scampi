#pragma once

#include <QSet>
#include <QWidget>

#include "rust_bridge.h"

class QComboBox;
class QLineEdit;
class QLabel;
class QPushButton;
class QTreeWidget;
class QTableWidget;
class QTableWidgetItem;
class QProgressBar;
class QTimer;
class QFutureWatcherBase;
class QWidget;

struct SftpListResult {
    QVector<SftpEntryRecord> entries;
    QString error;
};

struct SftpDropEntry {
    QString path;
    bool isDir = false;
    bool isSymlink = false;
};

struct SftpTransferJob;

class SftpBrowserWidget : public QWidget {
    Q_OBJECT

public:
    SftpBrowserWidget(ScampiSsh *session, const QString &title,
                      QWidget *parent = nullptr);
    ~SftpBrowserWidget() override;

    ScampiSsh *sshHandle() const;
    QString currentRemotePath() const;

signals:
    void statusMessage(const QString &message, bool error);

private:
    void setupUi(const QString &title);
    void trackWatcher(QFutureWatcherBase *watcher);
    void untrackWatcher(QFutureWatcherBase *watcher);
    void loadLocal(const QString &path);
    void loadRemote(const QString &path);
    void populateRemote(const SftpListResult &result);
    void uploadSelection();
    void downloadSelection();
    void uploadEntries(const QVector<SftpDropEntry> &entries,
                       const QString &remoteDirectory);
    void downloadEntries(const QVector<SftpDropEntry> &entries,
                         const QString &localDirectory);
    void uploadDirectoryRecursive(const QString &localDir,
                                  const QString &remoteDir,
                                  QSet<QString> &visited);
    void downloadDirectoryRecursive(const QString &remoteDir,
                                    const QString &localDir,
                                    QSet<QString> &visited);
    bool ensureRemoteDirectory(const QString &path);
    bool followSymlinks() const;
    void enqueueTransfer(bool upload, const QString &source,
                         const QString &destination);
    void startNextTransfers();
    void pollTransfers();
    void finishTransfer(SftpTransferJob *job, const TransferStatus &status);
    void cancelSelectedTransfer();
    void cancelAllTransfers();
    void updateTransferUi();
    void updateQueueLabel();
    int nextFreeSlot() const;
    SftpTransferJob *jobForRow(int row) const;
    void createRemoteDirectory();
    void deleteRemoteSelection();
    void renameRemoteSelection();
    void chmodRemoteSelection();
    void setBusy(bool busy, const QString &message = {});
    void showError(const QString &message);

    ScampiSsh *m_session = nullptr;
    QLineEdit *m_localPath = nullptr;
    QLineEdit *m_remotePath = nullptr;
    QTreeWidget *m_localTree = nullptr;
    QTreeWidget *m_remoteTree = nullptr;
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
