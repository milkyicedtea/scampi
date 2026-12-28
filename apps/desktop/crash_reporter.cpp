#include "crash_reporter.hpp"

#include "crash_dialog.hpp"
#include "theme.hpp"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QSysInfo>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#ifdef Q_OS_UNIX
#include <execinfo.h>
#include <fcntl.h>
#include <csignal>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#endif

// The crash path needs namespace-scope state: the fatal-signal handler cannot
// allocate, so its buffers are filled before the handlers are installed and
// only read from inside the handler.
// clazy:excludeall=non-pod-global-static
namespace {

constexpr int kMaxFrames = 96;
constexpr int kMessageLimit = 1024;
constexpr int kKeepReports = 20;

bool g_installed = false;
bool g_showDialog = true;
QtMessageHandler g_previousHandler = nullptr;
std::atomic<bool> g_handling{false};

// Everything a signal handler is allowed to touch is prepared during install
// and lives until the process exits: no allocation happens after the crash.
QByteArray g_exePathBytes;
QByteArray g_reportPathBytes;
QByteArray g_preambleBytes;
std::vector<QByteArray> g_argStorage;
std::vector<char *> g_crashArgv;
const char *g_exePathC = nullptr;
const char *g_reportPathC = nullptr;
const char *g_preambleC = nullptr;

std::array<char, kMessageLimit> g_lastMessage{};
std::atomic<int> g_lastMessageLength{0};
std::atomic<bool> g_lastMessageFatal{false};

#ifdef Q_OS_WIN
std::vector<wchar_t> g_winCommandLine;
#endif

void assignBuffer(QByteArray &storage, const char *&cached, const QByteArray &value) {
    storage = value;
    cached = storage.constData();
}

bool runningUnderDebugger() {
#ifdef Q_OS_LINUX
    QFile status(QStringLiteral("/proc/self/status"));
    if (status.open(QIODevice::ReadOnly)) {
        const QList<QByteArray> lines = status.readAll().split('\n');
        for (const QByteArray &line : lines) {
            if (line.startsWith("TracerPid:")) {
                return line.mid(10).trimmed().toInt() != 0;
            }
        }
    }
    return false;
#elif defined(Q_OS_WIN)
    return IsDebuggerPresent() != 0;
#else
    return false;
#endif
}

QByteArray buildPreamble(const QString &executable) {
    QByteArray out;
    out += "Scampi crash report\n";
    out += "===================\n";
    out += "Version: " + QCoreApplication::applicationVersion().toUtf8() + "\n";
    out += "Qt: " + QByteArray(qVersion()) + "\n";
    out += "Platform: " + QSysInfo::prettyProductName().toUtf8() + "\n";
    out += "Executable: " + executable.toUtf8() + "\n";
    out += "Started: " + QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8() + "\n";
    return out;
}

void pruneOldReports(const QString &directory) {
    QDir dir(directory);
    dir.setNameFilters({QStringLiteral("scampi-*.log")});
    const QFileInfoList reports = dir.entryInfoList(QDir::Files, QDir::Time);
    for (int i = kKeepReports; i < reports.size(); ++i) {
        QFile::remove(reports.at(i).absoluteFilePath());
    }
}

void buildCrashArgv(const QStringList &arguments) {
    g_argStorage.clear();
    g_argStorage.push_back(g_exePathBytes);
    g_argStorage.push_back(QByteArrayLiteral("--crash-dialog"));
    g_argStorage.push_back(g_reportPathBytes);
    g_argStorage.push_back(QByteArrayLiteral("--"));
    for (int i = 1; i < arguments.size(); ++i) {
        g_argStorage.push_back(arguments.at(i).toUtf8());
    }
    g_crashArgv.clear();
    g_crashArgv.reserve(g_argStorage.size() + 1);
    for (QByteArray &argument : g_argStorage) {
        g_crashArgv.push_back(argument.data());
    }
    g_crashArgv.push_back(nullptr);
}

#ifdef Q_OS_WIN
QString quoteWindowsArgument(const QString &argument) {
    QString out = QStringLiteral("\"");
    int backslashes = 0;
    for (const QChar character : argument) {
        if (character == QLatin1Char('\\')) {
            ++backslashes;
            continue;
        }
        if (character == QLatin1Char('"')) {
            out += QString(backslashes * 2 + 1, QLatin1Char('\\'));
            out += QLatin1Char('"');
            backslashes = 0;
            continue;
        }
        out += QString(backslashes, QLatin1Char('\\'));
        backslashes = 0;
        out += character;
    }
    out += QString(backslashes * 2, QLatin1Char('\\'));
    out += QLatin1Char('"');
    return out;
}

void buildWindowsCommandLine() {
    QString commandLine = quoteWindowsArgument(QString::fromUtf8(g_exePathC));
    for (int i = 1; i < static_cast<int>(g_argStorage.size()); ++i) {
        commandLine += QLatin1Char(' ');
        commandLine += quoteWindowsArgument(QString::fromUtf8(g_argStorage.at(i)));
    }
    const std::wstring wide = commandLine.toStdWString();
    g_winCommandLine.assign(wide.begin(), wide.end());
    g_winCommandLine.push_back(L'\0');
}
#endif

void launchCrashDialog() {
    if (!g_showDialog || g_crashArgv.empty()) {
        return;
    }
#ifdef Q_OS_UNIX
    // Only async-signal-safe calls between fork() and exec(): the crashing
    // process can hold any mutex at this point. The fork also inherits the
    // handler's full mask from sa_mask; exec keeps the mask, so reset it here.
    // Otherwise the dialog and every app it restarts run with fatal signals
    // blocked and later crashes produce neither a report nor a dialog.
    const pid_t pid = fork();
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, nullptr);
        execv(g_exePathC, g_crashArgv.data());
        _exit(127);
    }
#elif defined(Q_OS_WIN)
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, g_winCommandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup,
                       &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
#endif
}

#ifdef Q_OS_UNIX
const char *signalName(int number) {
    switch (number) {
#ifdef SIGSEGV
    case SIGSEGV:
        return "SIGSEGV";
#endif
#ifdef SIGABRT
    case SIGABRT:
        return "SIGABRT";
#endif
#ifdef SIGFPE
    case SIGFPE:
        return "SIGFPE";
#endif
#ifdef SIGILL
    case SIGILL:
        return "SIGILL";
#endif
#ifdef SIGBUS
    case SIGBUS:
        return "SIGBUS";
#endif
    default:
        return "signal";
    }
}

void writeAll(int fd, const char *data, size_t size) {
    while (size > 0) {
        const ssize_t written = ::write(fd, data, size);
        if (written <= 0) {
            return;
        }
        data += written;
        size -= static_cast<size_t>(written);
    }
}

void writeLine(int fd, const char *label, const char *value) {
    writeAll(fd, label, std::strlen(label));
    writeAll(fd, value, std::strlen(value));
    writeAll(fd, "\n", 1);
}

void writeCrashReport(const char *kind, unsigned long code, const void *faultAddress, const char *error) {
    const int fd = ::open(g_reportPathC, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return;
    }
    writeAll(fd, g_preambleC, std::strlen(g_preambleC));
    writeLine(fd, "Kind: ", kind);

    if (code > 0) {
        std::array<char, 128> line{};
        const int length =
            std::snprintf(line.data(), line.size(), "Signal: %s (%lu)\n", signalName(static_cast<int>(code)), code);
        if (length > 0) {
            writeAll(fd, line.data(), std::min<size_t>(static_cast<size_t>(length), line.size() - 1));
        }
    }
    if (faultAddress != nullptr) {
        std::array<char, 64> line{};
        const int length = std::snprintf(line.data(), line.size(), "Fault address: %p\n", faultAddress);
        if (length > 0) {
            writeAll(fd, line.data(), std::min<size_t>(static_cast<size_t>(length), line.size() - 1));
        }
    }
    if (error != nullptr && *error != '\0') {
        writeLine(fd, "Error: ", error);
    }
    const int messageLength = g_lastMessageLength.load();
    if (messageLength > 0 && !g_lastMessageFatal.load()) {
        writeAll(fd, "Last Qt message: ", sizeof("Last Qt message: ") - 1);
        writeAll(fd, g_lastMessage.data(), static_cast<size_t>(messageLength));
        writeAll(fd, "\n", 1);
    }

    writeAll(fd, "\nBacktrace:\n", 12);
    std::array<void *, kMaxFrames> frames{};
    const int count = backtrace(frames.data(), static_cast<int>(frames.size()));
    backtrace_symbols_fd(frames.data(), count, fd);
    ::close(fd);
}

// The signature is fixed by the C API; the context argument is unused.
// NOLINTNEXTLINE(readability-named-parameter)
extern "C" void crashSignalHandler(int number, siginfo_t *info, void * /*unused*/) {
    if (!g_handling.exchange(true)) {
        const void *address = nullptr;
        if (info != nullptr) {
            switch (number) {
#ifdef SIGSEGV
            case SIGSEGV:
#endif
#ifdef SIGBUS
            case SIGBUS:
#endif
#ifdef SIGILL
            case SIGILL:
#endif
#ifdef SIGFPE
            case SIGFPE:
#endif
                address = info->si_addr;
                break;
            default:
                break;
            }
        }
        const bool fatalMessage = g_lastMessageFatal.load();
        const char *error = fatalMessage && g_lastMessageLength.load() > 0 ? g_lastMessage.data() : nullptr;
        writeCrashReport("Fatal signal", static_cast<unsigned long>(number), address, error);
        launchCrashDialog();
    }

    // Re-raise with the default action: the process keeps the usual 128+N exit
    // status and a core dump is still produced.
    signal(number, SIG_DFL);
    raise(number);
    _exit(128 + number);
}
#endif // Q_OS_UNIX

#ifdef Q_OS_WIN
void writeCrashReport(const char *kind, unsigned long code, const void *faultAddress, const char *error) {
    QByteArray out(g_preambleC);
    out += "Kind: ";
    out += kind;
    out += '\n';

    char section[256];
    if (code > 0) {
        const int length = std::snprintf(section, sizeof section, "Exception code: 0x%08lX\n", code);
        if (length > 0) {
            out.append(section, std::min<int>(length, sizeof section - 1));
        }
    }
    if (faultAddress != nullptr) {
        const int length = std::snprintf(section, sizeof section, "Fault address: %p\n", faultAddress);
        if (length > 0) {
            out.append(section, std::min<int>(length, sizeof section - 1));
        }
    }
    if (error != nullptr && *error != '\0') {
        out += "Error: ";
        out += error;
        out += '\n';
    }
    const int messageLength = g_lastMessageLength.load();
    if (messageLength > 0 && !g_lastMessageFatal.load()) {
        out += "Last Qt message: ";
        out.append(g_lastMessage.data(), messageLength);
        out += '\n';
    }

    out += "\nBacktrace:\n";
    std::array<void *, kMaxFrames> frames{};
    const USHORT count = CaptureStackBackTrace(0, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
    for (USHORT i = 0; i < count; ++i) {
        const int length = std::snprintf(section, sizeof section, "#%02u %p\n", unsigned(i), frames[i]);
        if (length > 0) {
            out.append(section, std::min<int>(length, sizeof section - 1));
        }
    }

    QFile report(QString::fromUtf8(g_reportPathBytes));
    if (report.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        report.write(out);
    }
}

LONG WINAPI crashExceptionFilter(EXCEPTION_POINTERS *info) {
    if (!g_handling.exchange(true)) {
        DWORD code = 0;
        const void *address = nullptr;
        if (info != nullptr && info->ExceptionRecord != nullptr) {
            code = info->ExceptionRecord->ExceptionCode;
            address = info->ExceptionRecord->ExceptionAddress;
        }
        char error[128];
        std::snprintf(error, sizeof error, "Unhandled exception 0x%08lX", static_cast<unsigned long>(code));
        writeCrashReport("Unhandled exception", static_cast<unsigned long>(code), address, error);
        launchCrashDialog();
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void crashPureCallHandler() {
    if (!g_handling.exchange(true)) {
        writeCrashReport("Pure virtual call", 0, nullptr, "Pure virtual call");
        launchCrashDialog();
    }
    std::_Exit(EXIT_FAILURE);
}

void crashInvalidParameterHandler(const wchar_t *, const wchar_t *, const wchar_t *, unsigned int, uintptr_t) {
    if (!g_handling.exchange(true)) {
        writeCrashReport("Invalid parameter", 0, nullptr, "Invalid CRT parameter");
        launchCrashDialog();
    }
    std::_Exit(EXIT_FAILURE);
}
#endif // Q_OS_WIN

void crashTerminateHandler() {
    if (g_handling.exchange(true)) {
        std::_Exit(EXIT_FAILURE);
    }
    std::array<char, kMessageLimit> error{};
    std::strncpy(error.data(), "Uncaught exception", error.size() - 1);
    if (const std::exception_ptr current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception &exception) {
            std::snprintf(error.data(), error.size(), "%s", exception.what());
        } catch (...) {
            std::snprintf(error.data(), error.size(), "Uncaught exception of unknown type");
        }
    }
    writeCrashReport("Uncaught exception", 0, nullptr, error.data());
    launchCrashDialog();
    std::_Exit(EXIT_FAILURE);
}

void crashMessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    if (g_previousHandler != nullptr) {
        g_previousHandler(type, context, message);
    } else {
        // Preserve the default console formatting (including QT_MESSAGE_PATTERN).
        const QByteArray line = qFormatLogMessage(type, context, message).toLocal8Bit();
        std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stderr);
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }

    const QByteArray utf8 = message.toUtf8();
    const int length = std::min<int>(utf8.size(), kMessageLimit - 1);
    std::memcpy(g_lastMessage.data(), utf8.constData(), static_cast<size_t>(length));
    g_lastMessage[length] = '\0';
    g_lastMessageFatal.store(type == QtFatalMsg);
    g_lastMessageLength.store(length);

    if (type == QtFatalMsg) {
        std::abort();
    }
}

} // namespace

QString crashReportDirectory() {
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath();
    }
#ifdef Q_OS_WIN
    return QDir(base).filePath(QStringLiteral("Scampi/crashes"));
#else
    return QDir(base).filePath(QStringLiteral("scampi/crashes"));
#endif
}

void setCrashReporterTheme(UiTheme theme) { qputenv("SCAMPI_CRASH_THEME", themeId(theme).toUtf8()); }

QString relaunchExecutable() {
    const QString path = QCoreApplication::applicationFilePath();
    // APPIMAGE alone can be inherited from an unrelated AppImage (a terminal
    // started from one); only this executable living under APPDIR proves it is ours.
    const QString appDir = qEnvironmentVariable("APPDIR");
    QString appImage = qEnvironmentVariable("APPIMAGE");
    if (!appDir.isEmpty() && !appImage.isEmpty() && path.startsWith(appDir + QLatin1Char('/'))) {
        return appImage;
    }
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? path : canonical;
}

void installCrashReporter() {
    if (g_installed) {
        return;
    }
    g_installed = true;
    g_showDialog = qEnvironmentVariableIntValue("SCAMPI_NO_CRASH_DIALOG") == 0 && !runningUnderDebugger();

    const QString executable = relaunchExecutable();
    assignBuffer(g_exePathBytes, g_exePathC, executable.toUtf8());

    const QString directory = crashReportDirectory();
    QDir().mkpath(directory);
    pruneOldReports(directory);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss"));
    const QString reportPath =
        QDir(directory).filePath(QStringLiteral("scampi-%1-%2.log").arg(stamp).arg(QCoreApplication::applicationPid()));
    assignBuffer(g_reportPathBytes, g_reportPathC, reportPath.toUtf8());
    assignBuffer(g_preambleBytes, g_preambleC, buildPreamble(executable));

    buildCrashArgv(QCoreApplication::arguments());
#ifdef Q_OS_WIN
    buildWindowsCommandLine();
#endif

    g_previousHandler = qInstallMessageHandler(crashMessageHandler);
    std::set_terminate(crashTerminateHandler);

#ifdef Q_OS_UNIX
    struct sigaction action{};
    action.sa_sigaction = &crashSignalHandler;
    sigemptyset(&action.sa_mask);
    sigfillset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_RESETHAND;
    const std::array fatalSignals = {
#ifdef SIGSEGV
        SIGSEGV,
#endif
#ifdef SIGABRT
        SIGABRT,
#endif
#ifdef SIGFPE
        SIGFPE,
#endif
#ifdef SIGILL
        SIGILL,
#endif
#ifdef SIGBUS
        SIGBUS,
#endif
    };
    for (const int number : fatalSignals) {
        sigaction(number, &action, nullptr);
    }
    // A launcher (or an older crash-dialog child) may have left these blocked;
    // blocked fatal signals would bypass both the handler and the report.
    sigset_t unblocked;
    sigemptyset(&unblocked);
    for (const int number : fatalSignals) {
        sigaddset(&unblocked, number);
    }
    sigprocmask(SIG_UNBLOCK, &unblocked, nullptr);
#elif defined(Q_OS_WIN)
    SetUnhandledExceptionFilter(&crashExceptionFilter);
    _set_purecall_handler(&crashPureCallHandler);
    _set_invalid_parameter_handler(&crashInvalidParameterHandler);
#endif
}

CrashDialogInvocation parseCrashDialogInvocation(int argc, char **argv) {
    CrashDialogInvocation invocation;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--crash-dialog") != 0) {
            continue;
        }
        if (i + 1 >= argc) {
            return invocation;
        }
        invocation.valid = true;
        invocation.reportPath = QString::fromLocal8Bit(argv[i + 1]);
        int next = i + 2;
        if (next < argc && std::strcmp(argv[next], "--") == 0) {
            ++next;
        }
        for (; next < argc; ++next) {
            invocation.restartArgs.append(QString::fromLocal8Bit(argv[next]));
        }
        break;
    }
    return invocation;
}

int runCrashDialog(const CrashDialogInvocation &invocation) {
    const UiTheme theme = themeFromId(qEnvironmentVariable("SCAMPI_CRASH_THEME"));
    const Palette &palette = paletteForTheme(theme);
    qApp->setStyleSheet(themeStylesheet(palette));
    CrashDialog dialog(invocation.reportPath, invocation.restartArgs, palette);
    dialog.exec();
    return 0;
}
