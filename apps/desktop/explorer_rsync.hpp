#pragma once

#include <QString>
#include <QStringList>

#include "explorer_widget.hpp"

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
