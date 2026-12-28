#include "explorer_widget.hpp"

#include "explorer_format.hpp"

#include <QDir>
#include <QFileInfo>
#include <QLineEdit>
#include <QPointer>
#include <QProgressBar>
#include <QSet>
#include <QTableWidgetItem>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <exception>

namespace {

QString joinRemotePath(const QString &directory, const QString &name) {
    return directory.endsWith(QLatin1Char('/')) ? directory + name : directory + QLatin1Char('/') + name;
}

} // namespace

QCoro::Task<> ExplorerWidget::loadRemote(const QString path) {
    if (m_busy || m_session == nullptr) {
        co_return;
    }
    setBusy(true, QStringLiteral("Lettura %1…").arg(path));
    m_remote.path->setText(path);
    const QPointer<ExplorerWidget> self(this);
    const Result<SftpListing> result = co_await sftpList(m_session, path);
    if (self.isNull()) {
        co_return;
    }
    setBusy(false,
            result.ok ? QStringLiteral("%1 elementi").arg(result.value.entries.size())
                      : QStringLiteral("Errore Explorer"));
    if (!result.ok) {
        m_remote.path->setText(m_remote.directory);
        showError(result.error);
        co_return;
    }
    m_remote.directory = result.value.path;
    m_remote.path->setText(m_remote.directory);
    m_remote.up->setEnabled(m_remote.directory != QStringLiteral("/"));
    populateRemote(result.value.entries);
}

QCoro::Task<> ExplorerWidget::uploadDirectoryRecursive(const QString localDir, const QString remoteDir,
                                                       QSet<QString> visited) {
    const QFileInfo directory(localDir);
    if (!directory.exists()) {
        co_return;
    }
    const QString canonical = directory.canonicalFilePath();
    if (directory.isSymLink()) {
        if (!followSymlinks()) {
            co_return;
        }
        if (visited.contains(canonical)) {
            co_return;
        }
        visited.insert(canonical);
    }
    if (!co_await ensureRemoteDirectory(remoteDir)) {
        co_return;
    }
    const QFileInfoList entries = QDir(localDir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                                                               QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &entry : entries) {
        if (entry.isSymLink() && !followSymlinks()) {
            continue;
        }
        const QString remote = joinRemotePath(remoteDir, entry.fileName());
        if (entry.isDir()) {
            co_await uploadDirectoryRecursive(entry.absoluteFilePath(), remote, visited);
        } else {
            enqueueTransfer(true, entry.absoluteFilePath(), remote);
        }
    }
}

QCoro::Task<> ExplorerWidget::downloadDirectoryRecursive(const QString remoteDir, const QString localDir,
                                                         QSet<QString> visited) {
    if (visited.contains(remoteDir)) {
        co_return;
    }
    visited.insert(remoteDir);
    const QPointer<ExplorerWidget> self(this);
    const Result<SftpListing> listing = co_await sftpList(m_session, remoteDir);
    if (self.isNull()) {
        co_return;
    }
    if (!listing.ok) {
        showError(listing.error);
        co_return;
    }
    if (!QDir().mkpath(localDir)) {
        showError(QStringLiteral("Impossibile creare la directory locale: %1").arg(localDir));
        co_return;
    }
    for (const SftpEntryRecord &entry : listing.value.entries) {
        if (entry.isSymlink && !followSymlinks()) {
            continue;
        }
        const QString local = QDir(localDir).filePath(entry.name);
        if (entry.isDir) {
            co_await downloadDirectoryRecursive(entry.path, local, visited);
        } else {
            enqueueTransfer(false, local, entry.path);
        }
    }
}

QCoro::Task<bool> ExplorerWidget::ensureRemoteDirectory(const QString path) {
    const QPointer<ExplorerWidget> self(this);
    const Result<bool> made = co_await sftpMkdir(m_session, path);
    if (self.isNull()) {
        co_return false;
    }
    if (made.ok) {
        co_return true;
    }
    const Result<SftpListing> listing = co_await sftpList(m_session, path);
    if (self.isNull()) {
        co_return false;
    }
    if (listing.ok) {
        co_return true;
    }
    showError(made.error);
    co_return false;
}

void ExplorerWidget::startSftpJob(SftpTransferJob *job) {
    if (m_session == nullptr) {
        QTimer::singleShot(0, this, [this, job] {
            if (m_active.contains(job)) {
                TransferStatus status;
                status.done = true;
                status.error = QStringLiteral("Sessione SSH non disponibile.");
                finishTransfer(job, status);
            }
        });
        return;
    }
    job->transfer = newSftpTransfer();
    // Enqueued on the shared runtime: opening the pool client happens
    // inside the request, never on the GUI thread.
    job->request = std::make_shared<BridgeRequest<TransferStatus>>(
        startSftpTransfer(m_session, job->slot, job->upload, job->local, job->remote, job->transfer,
                          &ExplorerWidget::notifyTransferProgress, this));
    runSftpTransfer(job);
}

QCoro::Task<> ExplorerWidget::runSftpTransfer(SftpTransferJob *job) {
    const QPointer<ExplorerWidget> self(this);
    const std::shared_ptr<BridgeRequest<TransferStatus>> request = job->request;
    const Result<TransferStatus> response = co_await *request;
    if (self.isNull()) {
        co_return;
    }
    TransferStatus status = response.value;
    if (!response.ok) {
        status = {};
        status.done = true;
        status.error = response.error;
    }
    job->request.reset();
    finishTransfer(job, status);
}

void ExplorerWidget::pollSftpJob(SftpTransferJob *job) {
    if (job->transfer == nullptr) {
        return;
    }
    TransferStatus status;
    try {
        status = sftpTransferStatus(job->transfer);
    } catch (const std::exception &) {
        return;
    }
    if (status.total > 0) {
        job->progress->setRange(0, 1000);
        job->progress->setValue(static_cast<int>(std::min<quint64>(1000, status.transferred * 1000 / status.total)));
        job->statusItem->setText(
            QStringLiteral("%1 / %2").arg(explorerFormatSize(static_cast<qint64>(status.transferred)),
                                          explorerFormatSize(static_cast<qint64>(status.total))));
    } else if (!status.done) {
        job->progress->setRange(0, 0);
        job->statusItem->setText(QStringLiteral("Trasferimento…"));
    }
    if (status.cancelled && !status.done) {
        job->statusItem->setText(QStringLiteral("Annullamento…"));
    }
    updateTransferSpeed(job, status.transferred);
    if (job->onProgress != nullptr) {
        job->onProgress(status);
    }
}

void ExplorerWidget::cancelSftpJob(SftpTransferJob *job) {
    if (job->transfer != nullptr) {
        cancelSftpTransfer(job->transfer);
    } else {
        QTimer::singleShot(0, this, [this, job] {
            if (m_active.contains(job)) {
                TransferStatus status;
                status.done = true;
                status.cancelled = true;
                finishTransfer(job, status);
            }
        });
    }
}
