#include "explorer_rsync.hpp"

#include "explorer_format.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QProgressBar>
#include <QRegularExpression>
#include <QTableWidgetItem>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

QString shellQuote(const QString &value) {
    QString quoted = value;
    quoted.replace(QStringLiteral("'"), QStringLiteral("'\\''"));
    return QStringLiteral("'") + quoted + QStringLiteral("'");
}

QString remoteHost(const ExplorerConnection &connection) {
    QString host = connection.connection.host;
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))) {
        return QStringLiteral("[%1]").arg(host);
    }
    return host;
}

QString remoteSpec(const ExplorerConnection &connection, QString path) {
    if (!path.endsWith(QLatin1Char('/'))) {
        path += QLatin1Char('/');
    }
    return QStringLiteral("%1:%2").arg(remoteHost(connection), path);
}

QString jumpSpec(const JumpHostRecord &jump) {
    const ConnectionRecord &connection = jump.connection;
    QString host = connection.host;
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))) {
        host = QStringLiteral("[%1]").arg(host);
    }
    QString target = connection.username.isEmpty() ? host : QStringLiteral("%1@%2").arg(connection.username, host);
    if (connection.port > 0 && connection.port != 22) {
        return QStringLiteral("%1:%2").arg(target).arg(connection.port);
    }
    return target;
}

// rsync groups digits with ',' or '.' depending on the locale and uses the
// other one as decimal point. A lone separator before exactly three digits is
// grouping, unless the number is scaled by a unit prefix ("1.234M").
double parseRsyncNumber(QString text, const bool scaled) {
    const qsizetype last = std::max(text.lastIndexOf(QLatin1Char(',')), text.lastIndexOf(QLatin1Char('.')));
    QString fraction;
    if (last >= 0) {
        const QChar separator = text.at(last);
        const QChar other = separator == QLatin1Char(',') ? QLatin1Char('.') : QLatin1Char(',');
        const bool grouping =
            text.count(separator) > 1 || (!scaled && !text.contains(other) && text.size() - last - 1 == 3);
        if (!grouping) {
            fraction = QLatin1Char('.') + text.mid(last + 1);
            text.truncate(last);
        }
        text.remove(QLatin1Char(',')).remove(QLatin1Char('.'));
    }
    return (text + fraction).toDouble();
}

// rsync's rate units are powers of 1024, whatever the case of the prefix.
qint64 parseRsyncBytes(const QString &number, const QString &prefix) {
    const int exponent =
        prefix.isEmpty() ? 0 : static_cast<int>(QStringLiteral("KMGTP").indexOf(prefix, 0, Qt::CaseInsensitive)) + 1;
    return static_cast<qint64>(std::ldexp(parseRsyncNumber(number, exponent > 0), 10 * exponent));
}

std::optional<ExplorerRsyncProgress> parseRsyncProgress(const QString &line) {
    static const QRegularExpression pattern(
        QStringLiteral(R"(^\s*(\d[\d.,]*)\s*([KMGTP]?)i?B?\s+(\d+)%(?:\s+(\d[\d.,]*)\s*([KMGTP]?)i?B/s)?)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = pattern.match(line);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    ExplorerRsyncProgress progress;
    progress.bytes = parseRsyncBytes(match.captured(1), match.captured(2));
    progress.percent = std::clamp(match.captured(3).toInt(), 0, 100);
    if (match.hasCaptured(4)) {
        progress.speed = parseRsyncBytes(match.captured(4), match.captured(5));
    }
    return progress;
}

} // namespace

std::optional<ExplorerRsyncProgress> explorerTakeRsyncProgress(QByteArray &buffer) {
    std::optional<ExplorerRsyncProgress> latest;
    qsizetype start = 0;
    // rsync puts '\r' before each update, not after it, so the newest one is
    // the unterminated tail: parse it now instead of one update late.
    for (qsizetype i = 0; i <= buffer.size(); ++i) {
        const bool tail = i == buffer.size();
        if (!tail && buffer.at(i) != '\r' && buffer.at(i) != '\n') {
            continue;
        }
        std::optional<ExplorerRsyncProgress> progress =
            parseRsyncProgress(QString::fromLocal8Bit(buffer.mid(start, i - start)));
        if (progress.has_value()) {
            if (!progress->speed.has_value() && latest.has_value()) {
                progress->speed = latest->speed;
            }
            latest = progress;
        }
        if (!tail) {
            start = i + 1;
        }
    }
    buffer.remove(0, start);
    return latest;
}

QString explorerRsyncSshCommand(const ExplorerConnection &connection, const QString &askpassPath) {
    Q_UNUSED(askpassPath);
    QString ssh = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    if (ssh.isEmpty()) {
        ssh = QStringLiteral("ssh");
    }
    QStringList args{
        shellQuote(ssh),
        QStringLiteral("-p"),
        QString::number(connection.connection.port > 0 ? connection.connection.port : 22),
    };
    if (!connection.connection.username.isEmpty()) {
        args << QStringLiteral("-l") << shellQuote(connection.connection.username);
    }
    if (connection.connection.authType == AuthType::Key && !connection.connection.keyPath.isEmpty()) {
        args << QStringLiteral("-i") << shellQuote(connection.connection.keyPath) << QStringLiteral("-o")
             << QStringLiteral("IdentitiesOnly=yes");
    }
    args << QStringLiteral("-o") << QStringLiteral("StrictHostKeyChecking=accept-new") << QStringLiteral("-o")
         << QStringLiteral("LogLevel=ERROR");
    const bool hasSecret = !connection.password.isEmpty() || !connection.passphrase.isEmpty() ||
        (connection.jump.present && (!connection.jump.password.isEmpty() || !connection.jump.passphrase.isEmpty()));
    if (!hasSecret) {
        args << QStringLiteral("-o") << QStringLiteral("BatchMode=yes");
    }
    if (connection.jump.present) {
        args << QStringLiteral("-J") << shellQuote(jumpSpec(connection.jump));
    }
    return args.join(QLatin1Char(' '));
}

QStringList explorerRsyncArguments(const ExplorerConnection &connection, const bool upload, const bool directory,
                                   const QString &local, const QString &remote, const ExplorerRsyncOptions &options,
                                   const bool followSymlinks, const QString &sshCommand) {
    QStringList args{
        QStringLiteral("--info=progress2"),
        QStringLiteral("--no-inc-recursive"),
        // Plain digits for byte counts, without locale-dependent grouping.
        QStringLiteral("--no-human-readable"),
        QStringLiteral("--protect-args"),
    };
    if (options.archive) {
        args << QStringLiteral("--archive");
    } else if (directory) {
        args << QStringLiteral("--recursive");
    }
    if (options.compress) {
        args << QStringLiteral("--compress");
    }
    if (directory && options.deleteExtras) {
        args << QStringLiteral("--delete");
    }
    if (followSymlinks) {
        args << QStringLiteral("--copy-links");
    } else {
        args << QStringLiteral("--links");
    }
    args << QStringLiteral("-e") << sshCommand;

    QString localPath = local;
    QString remotePath = remote;
    if (upload) {
        if (directory) {
            if (!localPath.endsWith(QLatin1Char('/'))) {
                localPath += QLatin1Char('/');
            }
            remotePath = remoteSpec(connection, remotePath);
        } else {
            remotePath = remoteSpec(connection, remotePath);
            remotePath.chop(1);
        }
        args << localPath << remotePath;
    } else {
        if (directory) {
            remotePath = remoteSpec(connection, remotePath);
            if (!localPath.endsWith(QLatin1Char('/'))) {
                localPath += QLatin1Char('/');
            }
        } else {
            remotePath = remoteSpec(connection, remotePath);
            remotePath.chop(1);
        }
        args << remotePath << localPath;
    }
    return args;
}

QString explorerRsyncAskpassScript() {
    return QStringLiteral(
        "#!/bin/sh\n"
        "if [ -n \"$SCAMPI_EXPLORER_PASSPHRASE\" ] && printf '%s' \"$1\" | grep -qi passphrase; then\n"
        "  printf '%s\\n' \"$SCAMPI_EXPLORER_PASSPHRASE\"\n"
        "elif [ -n \"$SCAMPI_EXPLORER_JUMP_HOST\" ] && printf '%s' \"$1\" | grep -qiF -- "
        "\"$SCAMPI_EXPLORER_JUMP_HOST\"; then\n"
        "  printf '%s\\n' \"$SCAMPI_EXPLORER_JUMP_PASSWORD\"\n"
        "else\n"
        "  printf '%s\\n' \"$SCAMPI_EXPLORER_PASSWORD\"\n"
        "fi\n");
}

QString ExplorerWidget::ensureRsyncAskpassScript() {
    if (!m_rsyncAskpassPath.isEmpty()) {
        return m_rsyncAskpassPath;
    }
    QString path = QDir::temp().filePath(
        QStringLiteral("scampi-explorer-askpass-%1.sh").arg(QUuid::createUuid().toString(QUuid::Id128)));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return {};
    }
    const QByteArray script = explorerRsyncAskpassScript().toUtf8();
    if (file.write(script) != script.size()) {
        file.close();
        QFile::remove(path);
        return {};
    }
    file.close();
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    m_rsyncAskpassPath = path;
    return path;
}

void ExplorerWidget::startRsyncJob(SftpTransferJob *job) {
    const auto fail = [this, job](const QString &error) {
        job->rsyncError = error;
        QTimer::singleShot(0, this, [this, job] {
            if (m_active.contains(job)) {
                finishRsyncJob(job, -1, false);
            }
        });
    };
    const QString askpass = ensureRsyncAskpassScript();
    if (askpass.isEmpty()) {
        fail(QStringLiteral("Impossibile creare lo script askpass per rsync."));
        return;
    }
    const QString rsync = QStandardPaths::findExecutable(QStringLiteral("rsync"));
    if (rsync.isEmpty()) {
        fail(QStringLiteral("rsync non trovato nel PATH."));
        return;
    }
    // rsync creates the target itself but not the folders above it.
    if (const QString parent = QFileInfo(job->local).absolutePath(); !job->upload && !QDir().mkpath(parent)) {
        fail(QStringLiteral("Impossibile creare la cartella %1.").arg(parent));
        return;
    }
    const QString sshCommand = explorerRsyncSshCommand(m_connection, askpass);
    const QStringList args = explorerRsyncArguments(m_connection, job->upload, job->directory, job->local, job->remote,
                                                    job->rsyncOptions, job->followSymlinks, sshCommand);
    auto *process = new QProcess(this);
    job->rsyncProcess = process;
    job->rsyncStdout.clear();
    job->rsyncStderr.clear();
    job->rsyncPercent = -1;
    job->rsyncSpeed = 0;
    job->rsyncBytes = 0;
    job->rsyncError.clear();
    job->rsyncDone = false;

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("SSH_ASKPASS"), askpass);
    env.insert(QStringLiteral("SSH_ASKPASS_REQUIRE"), QStringLiteral("force"));
    if (env.value(QStringLiteral("DISPLAY")).isEmpty()) {
        env.insert(QStringLiteral("DISPLAY"), QStringLiteral(":0"));
    }
    env.insert(QStringLiteral("SCAMPI_EXPLORER_PASSWORD"), m_connection.password);
    env.insert(QStringLiteral("SCAMPI_EXPLORER_PASSPHRASE"), m_connection.passphrase);
    if (m_connection.jump.present) {
        env.insert(QStringLiteral("SCAMPI_EXPLORER_JUMP_HOST"), m_connection.jump.connection.host);
        env.insert(QStringLiteral("SCAMPI_EXPLORER_JUMP_PASSWORD"), m_connection.jump.password);
    }
    process->setProcessEnvironment(env);

    connect(process, &QProcess::readyReadStandardOutput, this, [this, job] { handleRsyncOutput(job); });
    connect(process, &QProcess::readyReadStandardError, this, [job] {
        if (job->rsyncProcess != nullptr) {
            job->rsyncStderr.append(job->rsyncProcess->readAllStandardError());
        }
    });
    connect(process, &QProcess::finished, this, [this, job](const int exitCode, const QProcess::ExitStatus status) {
        finishRsyncJob(job, exitCode, status == QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [this, job](const QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            job->rsyncError = job->rsyncProcess != nullptr ? job->rsyncProcess->errorString()
                                                           : QStringLiteral("Impossibile avviare rsync.");
            finishRsyncJob(job, -1, false);
        }
    });
    process->start(rsync, args);
}

void ExplorerWidget::handleRsyncOutput(SftpTransferJob *job) {
    if (job->rsyncProcess == nullptr) {
        return;
    }
    const QByteArray output = job->rsyncProcess->readAllStandardOutput();
    if (output.isEmpty()) {
        return;
    }
    job->rsyncStdout.append(output);
    if (const std::optional<ExplorerRsyncProgress> progress = explorerTakeRsyncProgress(job->rsyncStdout)) {
        job->rsyncBytes = progress->bytes;
        job->rsyncPercent = progress->percent;
        job->rsyncSpeed = progress->speed.value_or(job->rsyncSpeed);
    }
    // Any output means rsync is past the connection phase, even if unreadable.
    scheduleTransferPoll();
}

void ExplorerWidget::pollRsyncJob(SftpTransferJob *job) {
    if (job->progress != nullptr) {
        if (job->rsyncPercent >= 0) {
            job->progress->setRange(0, 1000);
            job->progress->setValue(job->rsyncPercent * 10);
        } else {
            job->progress->setRange(0, 0);
        }
    }
    if (job->statusItem != nullptr) {
        job->statusItem->setText(
            job->rsyncPercent >= 0
                ? QStringLiteral("%1% · %2").arg(job->rsyncPercent).arg(explorerFormatSize(job->rsyncBytes))
                : QStringLiteral("Trasferimento…"));
    }
    if (job->speedItem != nullptr && job->rsyncSpeed > 0) {
        job->speedItem->setText(explorerFormatSpeed(job->rsyncSpeed));
    }
}

void ExplorerWidget::finishRsyncJob(SftpTransferJob *job, const int exitCode, const bool normalExit) {
    if (job->rsyncDone) {
        return;
    }
    job->rsyncDone = true;
    if (job->rsyncProcess != nullptr) {
        handleRsyncOutput(job);
        // Short jobs end before the poll timer fires; show their final speed.
        pollRsyncJob(job);
        job->rsyncStderr.append(job->rsyncProcess->readAllStandardError());
    }
    QString error = job->rsyncError;
    if (!job->cancelled && error.isEmpty() && (!normalExit || exitCode != 0)) {
        const QStringList lines = QString::fromLocal8Bit(job->rsyncStderr).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        error =
            lines.isEmpty() ? QStringLiteral("rsync terminato con codice %1.").arg(exitCode) : lines.last().trimmed();
        if (error.isEmpty()) {
            error = QStringLiteral("rsync terminato con codice %1.").arg(exitCode);
        }
    }
    TransferStatus status;
    status.transferred = static_cast<quint64>(std::max<qint64>(0, job->rsyncBytes));
    status.total = status.transferred;
    status.done = true;
    status.cancelled = job->cancelled;
    if (!job->cancelled) {
        status.error = std::move(error);
    }
    finishTransfer(job, status);
}

void ExplorerWidget::cancelRsyncJob(SftpTransferJob *job) {
    job->cancelled = true;
    if (job->rsyncProcess != nullptr && job->rsyncProcess->state() != QProcess::NotRunning) {
        job->rsyncProcess->kill();
    } else if (job->rsyncProcess == nullptr) {
        QTimer::singleShot(0, this, [this, job] {
            if (m_active.contains(job)) {
                finishRsyncJob(job, -1, false);
            }
        });
    }
}

void ExplorerWidget::freeRsyncJob(SftpTransferJob *job) {
    if (job->rsyncProcess != nullptr) {
        job->rsyncProcess->disconnect(this);
        job->rsyncProcess->deleteLater();
        job->rsyncProcess = nullptr;
    }
}
