#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <optional>

#include "explorer_widget.hpp"

struct ExplorerRsyncProgress {
    qint64 bytes = 0;
    int percent = 0;
    // Bytes per second; empty when the line carries no readable rate.
    std::optional<qint64> speed;
};

// Returns the newest `--info=progress2` update in `buffer` and drops the
// complete lines, keeping an unterminated tail for the next read. Accepts any
// unit from B/s to PB/s in any case, and both `1,234.56` and `1.234,56`.
[[nodiscard]] std::optional<ExplorerRsyncProgress> explorerTakeRsyncProgress(QByteArray &buffer);

// Builds the `ssh` command string passed to rsync's `-e`, including port,
// key/agent, jump host, and host-key handling. `askpassPath` is exported to
// the child by ExplorerWidget when password/key-passphrase auth is needed.
[[nodiscard]] QString explorerRsyncSshCommand(const ExplorerConnection &connection, const QString &askpassPath);

// Builds the rsync argument vector for one upload/download job. Directory
// jobs use trailing slashes so rsync copies the directory contents into the
// destination path; `--delete` is only ever emitted for directory jobs.
[[nodiscard]] QStringList explorerRsyncArguments(const ExplorerConnection &connection, bool upload, bool directory,
                                                 const QString &local, const QString &remote,
                                                 const ExplorerRsyncOptions &options, bool followSymlinks,
                                                 const QString &sshCommand);

// Script text for SSH_ASKPASS; reads secrets from the child environment so no
// credential is written to disk.
[[nodiscard]] QString explorerRsyncAskpassScript();
