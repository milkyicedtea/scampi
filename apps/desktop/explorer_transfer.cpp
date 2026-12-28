#include "explorer_widget.hpp"

#include "explorer_format.hpp"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace {

QString joinRemotePath(const QString &directory, const QString &name) {
    return directory.endsWith(QLatin1Char('/')) ? directory + name : directory + QLatin1Char('/') + name;
}

void stampTime(QTableWidgetItem *item) {
    const QDateTime now = QDateTime::currentDateTime();
    item->setText(now.toString(QStringLiteral("HH:mm:ss")));
    item->setToolTip(now.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
}

} // namespace

void updateTransferSpeed(const SftpTransferJob *job, const quint64 transferred) {
    if (job->speedItem == nullptr || transferred == 0 || !job->speedTimer.isValid()) {
        return;
    }
    const qint64 elapsed = job->speedTimer.elapsed();
    if (elapsed <= 0) {
        return;
    }
    const double rate = static_cast<double>(transferred) * 1000.0 / static_cast<double>(elapsed);
    job->speedItem->setText(explorerFormatSpeed(static_cast<qint64>(rate)));
}

QCoro::Task<> ExplorerWidget::uploadEntries(const QVector<SftpDropEntry> entries, const QString remoteDirectory) {
    if (m_busy || m_session == nullptr) {
        co_return;
    }
    if (remoteDirectory.isEmpty()) {
        showError(QStringLiteral("Directory remota non ancora caricata."));
        co_return;
    }
    QSet<QString> visited;
    int skipped = 0;
    int queued = 0;
    for (const SftpDropEntry &entry : entries) {
        if (entry.isSymlink && !followSymlinks()) {
            skipped++;
            continue;
        }
        const QString remote = joinRemotePath(remoteDirectory, QFileInfo(entry.path).fileName());
        if (entry.isDir) {
            if (m_protocol == ExplorerTransferProtocol::Rsync) {
                SftpTransferOptions options;
                options.directory = true;
                enqueueTransfer(true, entry.path, remote, options);
            } else {
                co_await uploadDirectoryRecursive(entry.path, remote, visited);
            }
        } else {
            enqueueTransfer(true, entry.path, remote);
        }
        queued++;
    }
    if (queued == 0) {
        showError(skipped > 0 ? QStringLiteral("Symlink saltati dalla policy corrente.")
                              : QStringLiteral("Nessun elemento da caricare."));
    }
}

QCoro::Task<> ExplorerWidget::downloadEntries(const QVector<SftpDropEntry> entries, const QString localDirectory) {
    if (m_busy || m_session == nullptr) {
        co_return;
    }
    QSet<QString> visited;
    int skipped = 0;
    int queued = 0;
    for (const SftpDropEntry &entry : entries) {
        if (entry.isSymlink && !followSymlinks()) {
            skipped++;
            continue;
        }
        const QString local = QDir(localDirectory).filePath(QFileInfo(entry.path).fileName());
        if (entry.isDir) {
            if (m_protocol == ExplorerTransferProtocol::Rsync) {
                SftpTransferOptions options;
                options.directory = true;
                enqueueTransfer(false, local, entry.path, options);
            } else {
                co_await downloadDirectoryRecursive(entry.path, local, visited);
            }
        } else {
            enqueueTransfer(false, local, entry.path);
        }
        queued++;
    }
    if (queued == 0) {
        showError(skipped > 0 ? QStringLiteral("Symlink saltati dalla policy corrente.")
                              : QStringLiteral("Nessun elemento da scaricare."));
    }
}

SftpTransferJob *ExplorerWidget::enqueueTransfer(const bool upload, const QString &local, const QString &remote,
                                                 SftpTransferOptions options) {
    if (m_session == nullptr) {
        return nullptr;
    }
    auto *job = new SftpTransferJob;
    job->id = m_nextJob++;
    job->upload = upload;
    job->openWhenDone = options.openWhenDone;
    job->refreshPanes = options.refreshPanes;
    job->directory = options.directory;
    job->protocol = m_protocol;
    job->rsyncOptions = rsyncOptions();
    job->followSymlinks = followSymlinks();
    job->local = local;
    job->remote = remote;
    job->publishPath = std::move(options.publishPath);
    job->onProgress = std::move(options.onProgress);
    job->onFinished = std::move(options.onFinished);
    job->row = m_transferTable->rowCount();
    m_transferTable->insertRow(job->row);
    QString direction = options.label;
    if (direction.isEmpty()) {
        direction = upload ? QStringLiteral("↑ Upload") : QStringLiteral("↓ Download");
    }
    m_transferTable->setItem(job->row, TransferDirection, new QTableWidgetItem(direction));
    const QString &publishPath = job->publishPath;
    auto *nameItem = new QTableWidgetItem(QFileInfo(publishPath.isEmpty() ? local : publishPath).fileName());
    QString displayLocal = options.destination;
    if (displayLocal.isEmpty()) {
        displayLocal = publishPath.isEmpty() ? local : publishPath;
    }
    nameItem->setToolTip(upload ? QStringLiteral("%1 → %2").arg(local, remote)
                                : QStringLiteral("%1 → %2").arg(remote, displayLocal));
    m_transferTable->setItem(job->row, TransferFile, nameItem);
    auto *progressCell = new QWidget(m_transferTable);
    auto *progressLayout = new QVBoxLayout(progressCell);
    progressLayout->setContentsMargins(0, 0, 0, 0);
    job->progress = new QProgressBar(progressCell);
    job->progress->setRange(0, 0);
    job->progress->setTextVisible(true);
    job->progress->setFixedHeight(16);
    progressLayout->addStretch(1);
    progressLayout->addWidget(job->progress);
    progressLayout->addStretch(1);
    m_transferTable->setCellWidget(job->row, TransferProgress, progressCell);
    job->speedItem = new QTableWidgetItem(explorerFormatSpeed(0));
    m_transferTable->setItem(job->row, TransferSpeed, job->speedItem);
    job->statusItem = new QTableWidgetItem(QStringLiteral("In coda"));
    m_transferTable->setItem(job->row, TransferState, job->statusItem);
    job->startedItem = new QTableWidgetItem;
    m_transferTable->setItem(job->row, TransferStarted, job->startedItem);
    job->endedItem = new QTableWidgetItem;
    m_transferTable->setItem(job->row, TransferEnded, job->endedItem);
    m_jobs.append(job);
    m_pending.append(job);
    const bool wasVisible = m_transferPanel->isVisible();
    m_transferPanel->show();
    if (!wasVisible && m_splitter->height() > 0) {
        const int total = m_splitter->height();
        const int panelHeight = std::min(180, total / 2);
        m_splitter->setSizes({total - panelHeight, panelHeight});
    }
    m_transferTable->scrollToBottom();
    updateQueueLabel();
    startNextTransfers();
    return job;
}

void ExplorerWidget::startNextTransfers() {
    if (m_session == nullptr) {
        return;
    }
    while (m_active.size() < m_concurrency && !m_pending.isEmpty()) {
        SftpTransferJob *job = m_pending.takeFirst();
        job->slot = nextFreeSlot();
        job->statusItem->setText(QStringLiteral("Avvio…"));
        job->speedItem->setText(explorerFormatSpeed(0));
        job->speedTimer.start();
        stampTime(job->startedItem);
        m_active.append(job);
        if (job->protocol == ExplorerTransferProtocol::Sftp) {
            startSftpJob(job);
        } else {
            startRsyncJob(job);
        }
    }
    updateQueueLabel();
    updateTransferUi();
}

void ExplorerWidget::notifyTransferProgress(void *ctx) {
    auto *widget = static_cast<ExplorerWidget *>(ctx);
    // Runtime thread: post to the GUI thread, then let one timer coalesce
    // every wake-up until the next poll acknowledges the Rust pending flag.
    QTimer::singleShot(0, widget, [widget] {
        if (widget != nullptr) {
            widget->scheduleTransferPoll();
        }
    });
}

void ExplorerWidget::scheduleTransferPoll() {
    if (m_transferPollTimer != nullptr && !m_transferPollTimer->isActive()) {
        m_transferPollTimer->start();
    }
}

void ExplorerWidget::pollTransfers() {
    for (SftpTransferJob *job : std::as_const(m_active)) {
        if (job->protocol == ExplorerTransferProtocol::Sftp) {
            pollSftpJob(job);
        } else {
            pollRsyncJob(job);
        }
    }
}

void ExplorerWidget::finishTransfer(SftpTransferJob *job, const TransferStatus &status) {
    m_active.removeAll(job);
    job->slot = -1;
    if (job->protocol == ExplorerTransferProtocol::Sftp) {
        if (job->transfer != nullptr) {
            freeSftpTransfer(job->transfer);
            job->transfer = nullptr;
        }
    } else {
        freeRsyncJob(job);
    }
    stampTime(job->endedItem);
    if (job->protocol == ExplorerTransferProtocol::Sftp) {
        updateTransferSpeed(job, status.transferred);
    }
    const bool cancelled = status.cancelled || job->cancelled;
    bool ok = !cancelled && status.error.isEmpty();
    if (ok && !job->publishPath.isEmpty()) {
        QDir().mkpath(QFileInfo(job->publishPath).absolutePath());
        const QFileInfo target(job->publishPath);
        if (target.exists()) {
            if (target.isDir()) {
                QDir(job->publishPath).removeRecursively();
            } else {
                QFile::remove(job->publishPath);
            }
        }
        if (!QFile::rename(job->local, job->publishPath)) {
            ok = false;
            job->statusItem->setText(QStringLiteral("Errore: pubblicazione nella cache"));
        }
    }
    if (cancelled) {
        job->statusItem->setText(QStringLiteral("Annullato"));
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
    } else if (!status.error.isEmpty()) {
        job->statusItem->setText(QStringLiteral("Errore: %1").arg(status.error));
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
        emit statusMessage(QStringLiteral("Trasferimento fallito: %1").arg(status.error), true);
    } else if (!ok) {
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
        emit statusMessage(QStringLiteral("Preparazione dell'esportazione non riuscita."), true);
    } else {
        job->statusItem->setText(QStringLiteral("Completato"));
        job->progress->setRange(0, 1000);
        job->progress->setValue(1000);
        if (job->openWhenDone && !QDesktopServices::openUrl(QUrl::fromLocalFile(job->local))) {
            emit statusMessage(QStringLiteral("Nessun programma disponibile per aprire %1").arg(job->local), true);
        }
    }
    updateQueueLabel();
    startNextTransfers();
    // Only rows that wrote into a visible folder refresh the panes.
    m_refreshWhenIdle = m_refreshWhenIdle || job->refreshPanes;
    if (m_refreshWhenIdle && m_pending.isEmpty() && m_active.isEmpty()) {
        m_refreshWhenIdle = false;
        loadRemote(m_remote.directory);
        loadLocal(m_local.directory);
    }
    notifyJobFinished(job, ok);
}

void ExplorerWidget::notifyJobFinished(SftpTransferJob *job, const bool ok) {
    if (job->onFinished == nullptr) {
        return;
    }
    auto callback = std::move(job->onFinished);
    job->onFinished = nullptr;
    QTimer::singleShot(0, this,
                       [callback = std::move(callback), ok, cancelled = job->cancelled] { callback(ok, cancelled); });
}

void ExplorerWidget::cancelJob(SftpTransferJob *job) {
    job->cancelled = true;
    if (m_pending.removeAll(job) > 0) {
        job->statusItem->setText(QStringLiteral("Annullato"));
        stampTime(job->endedItem);
        job->progress->setRange(0, 100);
        job->progress->setValue(0);
        notifyJobFinished(job, false);
    } else if (job->protocol == ExplorerTransferProtocol::Sftp) {
        job->statusItem->setText(QStringLiteral("Annullamento…"));
        cancelSftpJob(job);
    } else {
        job->statusItem->setText(QStringLiteral("Annullamento…"));
        cancelRsyncJob(job);
    }
    updateQueueLabel();
}

void ExplorerWidget::cancelSelectedTransfer() {
    if (SftpTransferJob *job = jobForRow(m_transferTable->currentRow()); job != nullptr) {
        cancelJob(job);
    }
}

void ExplorerWidget::cancelAllTransfers() {
    // cancelJob() takes pending jobs out of m_pending.
    const QVector<SftpTransferJob *> pending = m_pending;
    for (SftpTransferJob *job : pending) {
        cancelJob(job);
    }
    for (SftpTransferJob *job : std::as_const(m_active)) {
        cancelJob(job);
    }
}

void ExplorerWidget::updateTransferUi() const {
    if (m_transferPanel != nullptr) {
        m_transferPanel->setVisible(!m_jobs.isEmpty());
    }
}

void ExplorerWidget::updateQueueLabel() const {
    if (m_transferSummary != nullptr) {
        m_transferSummary->setText(
            QStringLiteral("Trasferimenti · %1 attivi · %2 in coda").arg(m_active.size()).arg(m_pending.size()));
    }
    if (m_cancelAll != nullptr) {
        m_cancelAll->setEnabled(!m_active.isEmpty() || !m_pending.isEmpty());
    }
}

int ExplorerWidget::nextFreeSlot() const {
    QSet<int> used;
    for (const SftpTransferJob *job : m_active) {
        used.insert(job->slot);
    }
    int slot = 0;
    while (used.contains(slot)) {
        ++slot;
    }
    return slot;
}

SftpTransferJob *ExplorerWidget::jobForRow(const int row) const {
    for (SftpTransferJob *job : m_jobs) {
        if (job->row == row) {
            return job;
        }
    }
    return nullptr;
}

void ExplorerWidget::setBusy(const bool busy, const QString &message) {
    m_busy = busy;
    if (!message.isEmpty()) {
        m_status->setText(message);
    }
}

void ExplorerWidget::showStatus(const QString &message) const { m_status->setText(message); }

void ExplorerWidget::showError(const QString &message) {
    m_status->setText(message);
    QMessageBox::warning(this, QStringLiteral("Errore Explorer"), message);
}
