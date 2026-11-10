#include "sftp_browser.h"

#include <QComboBox>
#include <QDateTime>
#include <QDirIterator>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QSet>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <exception>
#include <functional>

namespace {

QString joinRemotePath(const QString &directory, const QString &name) {
    return directory.endsWith(QLatin1Char('/'))
               ? directory + name
               : directory + QLatin1Char('/') + name;
}

QString formatSize(qint64 size) {
    if (size < 1024) {
        return QStringLiteral("%1 B").arg(size);
    }
    if (size < 1024 * 1024) {
        return QStringLiteral("%1 KB").arg(size / 1024.0, 0, 'f', 1);
    }
    if (size < 1024LL * 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(size / 1024.0 / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1 GB").arg(size / 1024.0 / 1024.0 / 1024.0, 0, 'f', 1);
}

QTreeWidgetItem *makeItem(QTreeWidget *tree, const QString &name,
                          const QString &path, qint64 size, bool isDir,
                          const QString &permissions, qint64 modified,
                          bool isSymlink = false) {
    auto *item = new QTreeWidgetItem(tree);
    const QString icon = isSymlink ? QStringLiteral("🔗 ")
                                   : (isDir ? QStringLiteral("📁 ") : QStringLiteral("📄 "));
    item->setText(0, icon + name);
    item->setText(1, isDir ? QString() : formatSize(size));
    item->setText(2, permissions);
    item->setText(3, modified > 0
                        ? QDateTime::fromSecsSinceEpoch(modified)
                              .toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                        : QString());
    item->setData(0, Qt::UserRole, path);
    item->setData(0, Qt::UserRole + 1, isDir);
    item->setData(0, Qt::UserRole + 2, isSymlink);
    return item;
}

} // namespace

struct SftpTransferJob {
    quint64 id = 0;
    bool upload = false;
    QString source;
    QString destination;
    int slot = -1;
    int row = -1;
    ScampiTransfer *transfer = nullptr;
    QFutureWatcherBase *watcher = nullptr;
    QProgressBar *progress = nullptr;
    QTableWidgetItem *statusItem = nullptr;
    bool cancelled = false;
};

SftpBrowserWidget::SftpBrowserWidget(ScampiSsh *session, const QString &title,
                                     QWidget *parent)
    : QWidget(parent), m_session(session) {
    setupUi(title);
    loadLocal(QDir::homePath());
    loadRemote(".");
}

SftpBrowserWidget::~SftpBrowserWidget() {
    if (m_transferTimer != nullptr) {
        m_transferTimer->stop();
    }
    for (SftpTransferJob *job : m_jobs) {
        if (job->transfer != nullptr) {
            cancelSftpTransfer(job->transfer);
        }
    }
    for (QFutureWatcherBase *watcher : m_watchers) {
        watcher->waitForFinished();
    }
    for (SftpTransferJob *job : m_jobs) {
        if (job->transfer != nullptr) {
            freeSftpTransfer(job->transfer);
            job->transfer = nullptr;
        }
        delete job;
    }
    m_jobs.clear();
    m_pending.clear();
    m_active.clear();
}

void SftpBrowserWidget::trackWatcher(QFutureWatcherBase *watcher) {
    m_watchers.append(watcher);
}

void SftpBrowserWidget::untrackWatcher(QFutureWatcherBase *watcher) {
    m_watchers.removeAll(watcher);
}

ScampiSsh *SftpBrowserWidget::sshHandle() const {
    return m_session;
}

QString SftpBrowserWidget::currentRemotePath() const {
    return m_remotePath->text();
}

void SftpBrowserWidget::setupUi(const QString &title) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *toolbar = new QWidget(this);
    auto *toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(8, 5, 8, 5);
    toolbarLayout->setSpacing(6);
    auto *label = new QLabel(title, toolbar);
    label->setStyleSheet(QStringLiteral("font-weight: bold;"));
    toolbarLayout->addWidget(label);
    toolbarLayout->addStretch();

    auto *upload = new QPushButton(QStringLiteral("↑ Carica"), toolbar);
    auto *download = new QPushButton(QStringLiteral("↓ Scarica"), toolbar);
    auto *mkdir = new QPushButton(QStringLiteral("+ Cartella"), toolbar);
    auto *rename = new QPushButton(QStringLiteral("Rinomina"), toolbar);
    auto *permissions = new QPushButton(QStringLiteral("Permessi"), toolbar);
    auto *remove = new QPushButton(QStringLiteral("Elimina"), toolbar);
    auto *refresh = new QPushButton(QStringLiteral("⟳"), toolbar);
    toolbarLayout->addWidget(upload);
    toolbarLayout->addWidget(download);
    toolbarLayout->addWidget(mkdir);
    toolbarLayout->addWidget(rename);
    toolbarLayout->addWidget(permissions);
    toolbarLayout->addWidget(remove);
    toolbarLayout->addWidget(refresh);
    toolbarLayout->addSpacing(8);
    toolbarLayout->addWidget(new QLabel(QStringLiteral("Symlink:"), toolbar));
    m_symlinks = new QComboBox(toolbar);
    m_symlinks->addItem(QStringLiteral("Salta"), false);
    m_symlinks->addItem(QStringLiteral("Segui"), true);
    toolbarLayout->addWidget(m_symlinks);
    toolbarLayout->addWidget(new QLabel(QStringLiteral("Trasferimenti:"), toolbar));
    m_policy = new QComboBox(toolbar);
    m_policy->addItem(QStringLiteral("Seriale"), 1);
    m_policy->addItem(QStringLiteral("Parallelo (2)"), 2);
    toolbarLayout->addWidget(m_policy);
    layout->addWidget(toolbar);

    auto *splitter = new QSplitter(Qt::Horizontal, this);

    auto *localPane = new QWidget(splitter);
    auto *localLayout = new QVBoxLayout(localPane);
    localLayout->setContentsMargins(0, 0, 0, 0);
    localLayout->setSpacing(4);
    auto *localNav = new QHBoxLayout();
    localNav->setContentsMargins(6, 4, 6, 0);
    m_localPath = new QLineEdit(localPane);
    localNav->addWidget(m_localPath);
    localLayout->addLayout(localNav);
    m_localTree = new QTreeWidget(localPane);
    m_localTree->setHeaderLabels({QStringLiteral("Nome"), QStringLiteral("Dimensione"),
                                  QStringLiteral("Permessi"), QStringLiteral("Modificato")});
    m_localTree->setRootIsDecorated(false);
    m_localTree->setColumnWidth(0, 200);
    localLayout->addWidget(m_localTree);
    splitter->addWidget(localPane);

    auto *remotePane = new QWidget(splitter);
    auto *remoteLayout = new QVBoxLayout(remotePane);
    remoteLayout->setContentsMargins(0, 0, 0, 0);
    remoteLayout->setSpacing(4);
    auto *remoteNav = new QHBoxLayout();
    remoteNav->setContentsMargins(6, 4, 6, 0);
    m_remotePath = new QLineEdit(remotePane);
    remoteNav->addWidget(m_remotePath);
    remoteLayout->addLayout(remoteNav);
    m_remoteTree = new QTreeWidget(remotePane);
    m_remoteTree->setHeaderLabels({QStringLiteral("Nome"), QStringLiteral("Dimensione"),
                                   QStringLiteral("Permessi"), QStringLiteral("Modificato")});
    m_remoteTree->setRootIsDecorated(false);
    m_remoteTree->setColumnWidth(0, 200);
    remoteLayout->addWidget(m_remoteTree);
    splitter->addWidget(remotePane);
    splitter->setSizes({500, 500});
    layout->addWidget(splitter, 1);

    m_transferPanel = new QWidget(this);
    auto *transferLayout = new QVBoxLayout(m_transferPanel);
    transferLayout->setContentsMargins(8, 4, 8, 4);
    transferLayout->setSpacing(4);
    auto *transferHeader = new QHBoxLayout();
    m_transferSummary = new QLabel(QStringLiteral("Trasferimenti"), m_transferPanel);
    transferHeader->addWidget(m_transferSummary);
    transferHeader->addStretch();
    m_cancelSelected =
        new QPushButton(QStringLiteral("Annulla selezionato"), m_transferPanel);
    m_cancelAll = new QPushButton(QStringLiteral("Annulla tutto"), m_transferPanel);
    m_cancelSelected->setEnabled(false);
    m_cancelAll->setEnabled(false);
    transferHeader->addWidget(m_cancelSelected);
    transferHeader->addWidget(m_cancelAll);
    transferLayout->addLayout(transferHeader);

    m_transferTable = new QTableWidget(0, 4, m_transferPanel);
    m_transferTable->setHorizontalHeaderLabels(
        {QStringLiteral("Direzione"), QStringLiteral("File"),
         QStringLiteral("Progresso"), QStringLiteral("Stato")});
    m_transferTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_transferTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_transferTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_transferTable->verticalHeader()->setVisible(false);
    m_transferTable->horizontalHeader()->setSectionResizeMode(
        0, QHeaderView::ResizeToContents);
    m_transferTable->horizontalHeader()->setStretchLastSection(true);
    m_transferTable->setColumnWidth(1, 220);
    m_transferTable->setColumnWidth(2, 170);
    m_transferTable->setMaximumHeight(128);
    transferLayout->addWidget(m_transferTable);
    m_transferPanel->hide();
    layout->addWidget(m_transferPanel);

    m_status = new QLabel(QStringLiteral("Pronto"), this);
    m_status->setStyleSheet(QStringLiteral("padding: 4px 8px;"));
    layout->addWidget(m_status);

    connect(m_localPath, &QLineEdit::returnPressed, this,
            [this]() { loadLocal(m_localPath->text()); });
    connect(m_remotePath, &QLineEdit::returnPressed, this,
            [this]() { loadRemote(m_remotePath->text()); });
    connect(m_localTree, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item) {
                if (item->data(0, Qt::UserRole + 1).toBool()) {
                    loadLocal(item->data(0, Qt::UserRole).toString());
                }
            });
    connect(m_remoteTree, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item) {
                if (item->data(0, Qt::UserRole + 1).toBool()) {
                    loadRemote(item->data(0, Qt::UserRole).toString());
                }
            });
    connect(upload, &QPushButton::clicked, this, &SftpBrowserWidget::uploadSelection);
    connect(download, &QPushButton::clicked, this, &SftpBrowserWidget::downloadSelection);
    connect(mkdir, &QPushButton::clicked, this, &SftpBrowserWidget::createRemoteDirectory);
    connect(rename, &QPushButton::clicked, this, &SftpBrowserWidget::renameRemoteSelection);
    connect(permissions, &QPushButton::clicked, this, &SftpBrowserWidget::chmodRemoteSelection);
    connect(remove, &QPushButton::clicked, this, &SftpBrowserWidget::deleteRemoteSelection);
    connect(refresh, &QPushButton::clicked, this,
            [this]() { loadRemote(m_remotePath->text()); });
    connect(m_policy, &QComboBox::currentIndexChanged, this, [this](int) {
        m_concurrency = m_policy->currentData().toInt();
        startNextTransfers();
    });
    connect(m_cancelSelected, &QPushButton::clicked, this,
            &SftpBrowserWidget::cancelSelectedTransfer);
    connect(m_cancelAll, &QPushButton::clicked, this,
            &SftpBrowserWidget::cancelAllTransfers);
    connect(m_transferTable, &QTableWidget::itemSelectionChanged, this, [this]() {
        m_cancelSelected->setEnabled(!m_transferTable->selectedItems().isEmpty());
    });

    m_transferTimer = new QTimer(this);
    m_transferTimer->setInterval(100);
    connect(m_transferTimer, &QTimer::timeout, this, &SftpBrowserWidget::pollTransfers);
    m_transferTimer->start();
}

void SftpBrowserWidget::loadLocal(const QString &path) {
    const QDir directory(path);
    if (!directory.exists()) {
        showError(QStringLiteral("Directory locale non trovata: %1").arg(path));
        return;
    }
    m_localPath->setText(directory.absolutePath());
    m_localTree->clear();
    const QFileInfoList entries = directory.entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
        QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &entry : entries) {
        makeItem(m_localTree, entry.fileName(), entry.absoluteFilePath(),
                 entry.size(), entry.isDir(), QString(), 0, entry.isSymLink());
    }
}

void SftpBrowserWidget::loadRemote(const QString &path) {
    if (m_busy || m_session == nullptr) {
        return;
    }
    setBusy(true, QStringLiteral("Lettura %1…").arg(path));
    m_remotePath->setText(path);
    ScampiSsh *session = m_session;
    auto *watcher = new QFutureWatcher<SftpListResult>(this);
    trackWatcher(watcher);
    connect(watcher, &QFutureWatcher<SftpListResult>::finished, this,
            [this, watcher]() {
                const SftpListResult result = watcher->result();
                untrackWatcher(watcher);
                watcher->deleteLater();
                setBusy(false, result.error.isEmpty()
                                   ? QStringLiteral("%1 elementi").arg(result.entries.size())
                                   : QStringLiteral("Errore SFTP"));
                if (!result.error.isEmpty()) {
                    showError(result.error);
                    return;
                }
                populateRemote(result);
            });
    watcher->setFuture(QtConcurrent::run([session, path]() {
        SftpListResult result;
        try {
            result.entries = sftpList(session, path, &result.error);
        } catch (const std::exception &error) {
            result.error = QString::fromUtf8(error.what());
        }
        return result;
    }));
}

void SftpBrowserWidget::populateRemote(const SftpListResult &result) {
    m_remoteTree->clear();
    for (const SftpEntryRecord &entry : result.entries) {
        makeItem(m_remoteTree, entry.name, entry.path, entry.size, entry.isDir,
                 entry.permissions, entry.modified, entry.isSymlink);
    }
}

bool SftpBrowserWidget::followSymlinks() const {
    return m_symlinks != nullptr && m_symlinks->currentData().toBool();
}

bool SftpBrowserWidget::ensureRemoteDirectory(const QString &path) {
    QString error;
    if (sftpMkdir(m_session, path, &error)) {
        return true;
    }
    QString listError;
    sftpList(m_session, path, &listError);
    if (listError.isEmpty()) {
        return true;
    }
    showError(error);
    return false;
}

void SftpBrowserWidget::uploadSelection() {
    if (m_busy || m_session == nullptr) {
        return;
    }
    const QList<QTreeWidgetItem *> selected = m_localTree->selectedItems();
    if (selected.isEmpty()) {
        showError(QStringLiteral("Seleziona almeno un file locale."));
        return;
    }
    const QString remoteDirectory = m_remotePath->text();
    QSet<QString> visited;
    int skipped = 0;
    int queued = 0;
    for (QTreeWidgetItem *item : selected) {
        const QString local = item->data(0, Qt::UserRole).toString();
        const bool isDir = item->data(0, Qt::UserRole + 1).toBool();
        const bool isSymlink = item->data(0, Qt::UserRole + 2).toBool();
        if (isSymlink && !followSymlinks()) {
            skipped++;
            continue;
        }
        const QString remote = joinRemotePath(remoteDirectory, QFileInfo(local).fileName());
        if (isDir) {
            uploadDirectoryRecursive(local, remote, visited);
        } else {
            enqueueTransfer(true, local, remote);
        }
        queued++;
    }
    if (queued == 0) {
        showError(skipped > 0 ? QStringLiteral("Symlink saltati dalla policy corrente.")
                              : QStringLiteral("Nessun elemento da caricare."));
    }
}

void SftpBrowserWidget::uploadDirectoryRecursive(const QString &localDir,
                                                 const QString &remoteDir,
                                                 QSet<QString> &visited) {
    const QFileInfo directory(localDir);
    if (!directory.exists()) {
        return;
    }
    const QString canonical = directory.canonicalFilePath();
    if (directory.isSymLink()) {
        if (!followSymlinks()) {
            return;
        }
        if (visited.contains(canonical)) {
            return;
        }
        visited.insert(canonical);
    }
    if (!ensureRemoteDirectory(remoteDir)) {
        return;
    }
    const QFileInfoList entries = QDir(localDir).entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
        QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &entry : entries) {
        if (entry.isSymLink() && !followSymlinks()) {
            continue;
        }
        const QString remote = joinRemotePath(remoteDir, entry.fileName());
        if (entry.isDir()) {
            uploadDirectoryRecursive(entry.absoluteFilePath(), remote, visited);
        } else {
            enqueueTransfer(true, entry.absoluteFilePath(), remote);
        }
    }
}

void SftpBrowserWidget::downloadSelection() {
    if (m_busy || m_session == nullptr) {
        return;
    }
    const QList<QTreeWidgetItem *> selected = m_remoteTree->selectedItems();
    if (selected.isEmpty()) {
        showError(QStringLiteral("Seleziona almeno un file remoto."));
        return;
    }
    const QString localDirectory = m_localPath->text();
    QSet<QString> visited;
    int skipped = 0;
    int queued = 0;
    for (QTreeWidgetItem *item : selected) {
        const QString remote = item->data(0, Qt::UserRole).toString();
        const bool isDir = item->data(0, Qt::UserRole + 1).toBool();
        const bool isSymlink = item->data(0, Qt::UserRole + 2).toBool();
        if (isSymlink && !followSymlinks()) {
            skipped++;
            continue;
        }
        const QString local = QDir(localDirectory).filePath(QFileInfo(remote).fileName());
        if (isDir) {
            downloadDirectoryRecursive(remote, local, visited);
        } else {
            enqueueTransfer(false, remote, local);
        }
        queued++;
    }
    if (queued == 0) {
        showError(skipped > 0 ? QStringLiteral("Symlink saltati dalla policy corrente.")
                              : QStringLiteral("Nessun elemento da scaricare."));
    }
}

void SftpBrowserWidget::downloadDirectoryRecursive(const QString &remoteDir,
                                                   const QString &localDir,
                                                   QSet<QString> &visited) {
    if (visited.contains(remoteDir)) {
        return;
    }
    visited.insert(remoteDir);
    QString error;
    const QVector<SftpEntryRecord> entries = sftpList(m_session, remoteDir, &error);
    if (!error.isEmpty()) {
        showError(error);
        return;
    }
    QDir().mkpath(localDir);
    for (const SftpEntryRecord &entry : entries) {
        if (entry.isSymlink && !followSymlinks()) {
            continue;
        }
        const QString local = QDir(localDir).filePath(entry.name);
        if (entry.isDir) {
            downloadDirectoryRecursive(entry.path, local, visited);
        } else {
            enqueueTransfer(false, entry.path, local);
        }
    }
}

void SftpBrowserWidget::enqueueTransfer(bool upload, const QString &source,
                                        const QString &destination) {
    if (m_session == nullptr) {
        return;
    }
    auto *job = new SftpTransferJob;
    job->id = m_nextJob++;
    job->upload = upload;
    job->source = source;
    job->destination = destination;
    job->row = m_transferTable->rowCount();
    m_transferTable->insertRow(job->row);
    m_transferTable->setItem(
        job->row, 0,
        new QTableWidgetItem(upload ? QStringLiteral("↑ Upload")
                                    : QStringLiteral("↓ Download")));
    auto *nameItem = new QTableWidgetItem(QFileInfo(source).fileName());
    nameItem->setToolTip(QStringLiteral("%1 → %2").arg(source, destination));
    m_transferTable->setItem(job->row, 1, nameItem);
    job->progress = new QProgressBar(m_transferTable);
    job->progress->setRange(0, 0);
    job->progress->setTextVisible(true);
    job->progress->setFixedHeight(16);
    m_transferTable->setCellWidget(job->row, 2, job->progress);
    job->statusItem = new QTableWidgetItem(QStringLiteral("In coda"));
    m_transferTable->setItem(job->row, 3, job->statusItem);
    m_jobs.append(job);
    m_pending.append(job);
    m_transferPanel->show();
    m_transferTable->scrollToBottom();
    updateQueueLabel();
    startNextTransfers();
}

int SftpBrowserWidget::nextFreeSlot() const {
    QSet<int> used;
    for (SftpTransferJob *job : m_active) {
        used.insert(job->slot);
    }
    int slot = 0;
    while (used.contains(slot)) {
        ++slot;
    }
    return slot;
}

void SftpBrowserWidget::startNextTransfers() {
    if (m_session == nullptr) {
        return;
    }
    while (m_active.size() < m_concurrency && !m_pending.isEmpty()) {
        SftpTransferJob *job = m_pending.takeFirst();
        job->slot = nextFreeSlot();
        job->transfer = newSftpTransfer();
        job->statusItem->setText(QStringLiteral("Avvio…"));
        m_active.append(job);
        auto *watcher = new QFutureWatcher<TransferStatus>(this);
        job->watcher = watcher;
        trackWatcher(watcher);
        connect(watcher, &QFutureWatcher<TransferStatus>::finished, this,
                [this, job, watcher]() {
                    const TransferStatus status = watcher->result();
                    untrackWatcher(watcher);
                    watcher->deleteLater();
                    job->watcher = nullptr;
                    finishTransfer(job, status);
                });
        ScampiSsh *session = m_session;
        ScampiTransfer *transfer = job->transfer;
        const int slot = job->slot;
        const bool upload = job->upload;
        const QString source = job->source;
        const QString destination = job->destination;
        watcher->setFuture(QtConcurrent::run([session, slot, upload, source,
                                              destination, transfer]() {
            QString error;
            if (!startSftpTransfer(session, slot, upload, source, destination,
                                   transfer, &error)) {
                TransferStatus status;
                status.done = true;
                status.error = error;
                return status;
            }
            try {
                return waitSftpTransfer(transfer);
            } catch (const std::exception &exception) {
                TransferStatus status;
                status.done = true;
                status.error = QString::fromUtf8(exception.what());
                return status;
            }
        }));
    }
    updateQueueLabel();
    updateTransferUi();
}

void SftpBrowserWidget::pollTransfers() {
    for (SftpTransferJob *job : m_active) {
        if (job->transfer == nullptr) {
            continue;
        }
        TransferStatus status;
        try {
            status = sftpTransferStatus(job->transfer);
        } catch (const std::exception &) {
            continue;
        }
        if (status.total > 0) {
            job->progress->setRange(0, 1000);
            job->progress->setValue(static_cast<int>(
                std::min<quint64>(1000, status.transferred * 1000 / status.total)));
            job->statusItem->setText(
                QStringLiteral("%1 / %2")
                    .arg(formatSize(static_cast<qint64>(status.transferred)),
                         formatSize(static_cast<qint64>(status.total))));
        } else if (!status.done) {
            job->progress->setRange(0, 0);
            job->statusItem->setText(QStringLiteral("Trasferimento…"));
        }
        if (status.cancelled && !status.done) {
            job->statusItem->setText(QStringLiteral("Annullamento…"));
        }
    }
}

void SftpBrowserWidget::finishTransfer(SftpTransferJob *job,
                                       const TransferStatus &status) {
    m_active.removeAll(job);
    job->slot = -1;
    if (job->transfer != nullptr) {
        freeSftpTransfer(job->transfer);
        job->transfer = nullptr;
    }
    if (status.cancelled || job->cancelled) {
        job->statusItem->setText(QStringLiteral("Annullato"));
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
    } else if (!status.error.isEmpty()) {
        job->statusItem->setText(QStringLiteral("Errore: %1").arg(status.error));
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
        emit statusMessage(QStringLiteral("Trasferimento fallito: %1").arg(status.error),
                           true);
    } else {
        job->statusItem->setText(QStringLiteral("Completato"));
        job->progress->setRange(0, 1000);
        job->progress->setValue(1000);
    }
    updateQueueLabel();
    startNextTransfers();
    if (m_pending.isEmpty() && m_active.isEmpty()) {
        loadRemote(m_remotePath->text());
        loadLocal(m_localPath->text());
    }
}

SftpTransferJob *SftpBrowserWidget::jobForRow(int row) const {
    for (SftpTransferJob *job : m_jobs) {
        if (job->row == row) {
            return job;
        }
    }
    return nullptr;
}

void SftpBrowserWidget::cancelSelectedTransfer() {
    const int row = m_transferTable->currentRow();
    SftpTransferJob *job = jobForRow(row);
    if (job == nullptr) {
        return;
    }
    job->cancelled = true;
    if (m_pending.removeAll(job) > 0) {
        job->statusItem->setText(QStringLiteral("Annullato"));
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
    } else if (job->transfer != nullptr) {
        job->statusItem->setText(QStringLiteral("Annullamento…"));
        cancelSftpTransfer(job->transfer);
    }
    updateQueueLabel();
}

void SftpBrowserWidget::cancelAllTransfers() {
    for (SftpTransferJob *job : m_pending) {
        job->cancelled = true;
        job->statusItem->setText(QStringLiteral("Annullato"));
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
    }
    m_pending.clear();
    for (SftpTransferJob *job : m_active) {
        job->cancelled = true;
        job->statusItem->setText(QStringLiteral("Annullamento…"));
        if (job->transfer != nullptr) {
            cancelSftpTransfer(job->transfer);
        }
    }
    updateQueueLabel();
}

void SftpBrowserWidget::updateQueueLabel() {
    if (m_transferSummary != nullptr) {
        m_transferSummary->setText(
            QStringLiteral("Trasferimenti · %1 attivi · %2 in coda")
                .arg(m_active.size())
                .arg(m_pending.size()));
    }
    if (m_cancelAll != nullptr) {
        m_cancelAll->setEnabled(!m_active.isEmpty() || !m_pending.isEmpty());
    }
}

void SftpBrowserWidget::updateTransferUi() {
    if (m_transferPanel != nullptr) {
        m_transferPanel->setVisible(!m_jobs.isEmpty());
    }
}

void SftpBrowserWidget::createRemoteDirectory() {
    if (m_busy || m_session == nullptr) {
        return;
    }
    bool accepted = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("Nuova directory"), QStringLiteral("Nome directory:"),
        QLineEdit::Normal, QString(), &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        return;
    }
    const QString path = m_remotePath->text().endsWith(QLatin1Char('/'))
                             ? m_remotePath->text() + name.trimmed()
                             : m_remotePath->text() + QLatin1Char('/') + name.trimmed();
    QString error;
    if (!sftpMkdir(m_session, path, &error)) {
        showError(error);
        return;
    }
    loadRemote(m_remotePath->text());
}

void SftpBrowserWidget::deleteRemoteSelection() {
    if (m_busy || m_session == nullptr) {
        return;
    }
    const QList<QTreeWidgetItem *> selected = m_remoteTree->selectedItems();
    if (selected.isEmpty()) {
        return;
    }
    if (QMessageBox::question(this, QStringLiteral("Elimina"),
                              QStringLiteral("Eliminare %1 elementi remoti?")
                                  .arg(selected.size()),
                              QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    QString error;
    for (QTreeWidgetItem *item : selected) {
        if (!sftpDelete(m_session, item->data(0, Qt::UserRole).toString(), &error)) {
            showError(error);
            break;
        }
    }
    loadRemote(m_remotePath->text());
}

void SftpBrowserWidget::renameRemoteSelection() {
    if (m_busy || m_session == nullptr) {
        return;
    }
    QTreeWidgetItem *item = m_remoteTree->currentItem();
    if (item == nullptr) {
        return;
    }
    const QString oldPath = item->data(0, Qt::UserRole).toString();
    bool accepted = false;
    const QString newName = QInputDialog::getText(
        this, QStringLiteral("Rinomina"), QStringLiteral("Nuovo nome:"),
        QLineEdit::Normal, QFileInfo(oldPath).fileName(), &accepted);
    if (!accepted || newName.trimmed().isEmpty()) {
        return;
    }
    const QString parent = QFileInfo(oldPath).path();
    const QString newPath = QDir(parent).filePath(newName.trimmed());
    QString error;
    if (!sftpRename(m_session, oldPath, newPath, &error)) {
        showError(error);
        return;
    }
    loadRemote(m_remotePath->text());
}

void SftpBrowserWidget::chmodRemoteSelection() {
    if (m_busy || m_session == nullptr) {
        return;
    }
    QTreeWidgetItem *item = m_remoteTree->currentItem();
    if (item == nullptr) {
        return;
    }
    const QString path = item->data(0, Qt::UserRole).toString();
    bool accepted = false;
    const QString value = QInputDialog::getText(
        this, QStringLiteral("Permessi"),
        QStringLiteral("Permessi ottali per %1 (es. 644):").arg(QFileInfo(path).fileName()),
        QLineEdit::Normal, QStringLiteral("644"), &accepted);
    if (!accepted || value.trimmed().isEmpty()) {
        return;
    }
    bool ok = false;
    const uint mode = value.trimmed().toUInt(&ok, 8);
    if (!ok || mode > 07777) {
        showError(QStringLiteral("Permessi non validi. Usa un valore ottale tra 0 e 7777."));
        return;
    }
    QString error;
    if (!sftpChmod(m_session, path, mode, &error)) {
        showError(error);
        return;
    }
    loadRemote(m_remotePath->text());
}

void SftpBrowserWidget::setBusy(bool busy, const QString &message) {
    m_busy = busy;
    if (!message.isEmpty()) {
        m_status->setText(message);
    }
}

void SftpBrowserWidget::showError(const QString &message) {
    m_status->setText(message);
    QMessageBox::warning(this, QStringLiteral("Errore SFTP"), message);
}
