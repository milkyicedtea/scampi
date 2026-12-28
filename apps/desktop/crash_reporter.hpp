#pragma once

#include <QString>
#include <QStringList>

#include "theme.hpp"

// Parsed form of the internal `--crash-dialog <report> -- <original args…>`
// command line used when a fresh Scampi process shows the crash window.
struct CrashDialogInvocation {
    bool valid = false;
    QString reportPath;
    QStringList restartArgs;
};

// Parses the crash-dialog invocation from the raw process arguments. Returns
// an invalid invocation for a normal start.
CrashDialogInvocation parseCrashDialogInvocation(int argc, char **argv);

// Applies the crash dialog theme and runs it. `main` returns this value.
int runCrashDialog(const CrashDialogInvocation &invocation);

// Installs the crash handlers: POSIX fatal signals, unhandled C++ exceptions,
// Qt fatal messages and (on Windows) the unhandled exception filter. On a
// crash the report is persisted and a detached copy of this executable opens
// `CrashDialog`.
void installCrashReporter();

// Keeps the crash dialog in the theme of the main window. Called from
// MainWindow::applyTheme; affects the environment inherited by the dialog.
void setCrashReporterTheme(UiTheme theme);

// Executable that starts a new Scampi: the AppImage file when running from one
// (its mount disappears with the process that mounted it), otherwise this binary.
QString relaunchExecutable();

// Directory where this run's crash report is written
// (`<GenericDataLocation>/scampi/crashes` on Unix, `Scampi/crashes` on Windows,
// matching the Rust core).
QString crashReportDirectory();
