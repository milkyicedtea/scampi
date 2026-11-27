#include "main_window.hpp"
#include "crash_reporter.hpp"
#include "rust_api.h"
#include "rust_bridge.hpp"
#include "tooltip.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoroTask>
#include <QFontDatabase>
#include <QIcon>
#include <QJsonArray>
#include <QJsonObject>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QTextStream>

#include <cstdio>

#ifndef SCAMPI_VERSION
#define SCAMPI_VERSION "0.1.0"
#endif

namespace {

// Closes the database on every exit path once main() leaves the scope that
// opened it: after the event loop (and the window's last-session save) or a
// smoke test, so SQLite checkpoints the WAL.
class BridgeShutdown {
public:
    BridgeShutdown() = default;
    ~BridgeShutdown() { shutdownBridge(); }
    Q_DISABLE_COPY_MOVE(BridgeShutdown)
};

} // namespace

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Scampi"));
    QApplication::setApplicationDisplayName(QStringLiteral("Scampi"));
    QApplication::setApplicationVersion(QStringLiteral(SCAMPI_VERSION));
    QApplication::setOrganizationName(QStringLiteral("Scampi"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/resources/scampi.svg")));
    QGuiApplication::setDesktopFileName(QStringLiteral("scampi"));
    QFontDatabase::addApplicationFont(QStringLiteral(":/resources/fonts/Inter-Variable.ttf"));
    QFontDatabase::addApplicationFont(QStringLiteral(":/resources/fonts/JetBrainsMono-Variable.ttf"));
    QFontDatabase::addApplicationFont(QStringLiteral(":/resources/fonts/JetBrainsMonoNerdFontMono-Regular.ttf"));
    QApplication::setStyle(QStringLiteral("Fusion"));

    // A crashed process re-executes Scampi with `--crash-dialog <report> -- …`
    // and the fresh process shows the dialog instead of starting the app.
    const CrashDialogInvocation crashInvocation = parseCrashDialogInvocation(argc, argv);
    if (crashInvocation.valid) {
        return runCrashDialog(crashInvocation);
    }
    installCrashReporter();

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Scampi SSH/RDP connection manager"));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption smokeOption(QStringLiteral("smoke-test"),
                                   QStringLiteral("Load the database, print counts, and exit."));
    parser.addOption(smokeOption);

    QCommandLineOption databaseOption(QStringLiteral("db"), QStringLiteral("Use a specific scampi.db file."),
                                      QStringLiteral("path"));
    parser.addOption(databaseOption);

    QCommandLineOption terminalSmokeOption(QStringLiteral("terminal-smoke-test"),
                                           QStringLiteral("Exercise the terminal C ABI and exit."));
    parser.addOption(terminalSmokeOption);

    QCommandLineOption settingsSmokeOption(QStringLiteral("settings-smoke-test"),
                                           QStringLiteral("Exercise settings load/save and exit."));
    parser.addOption(settingsSmokeOption);

    QCommandLineOption crudSmokeOption(QStringLiteral("crud-smoke-test"),
                                       QStringLiteral("Exercise connection/group CRUD and exit."));
    parser.addOption(crudSmokeOption);

    QCommandLineOption jsonSmokeOption(QStringLiteral("json-smoke-test"),
                                       QStringLiteral("Exercise JSON import/export and exit."));
    parser.addOption(jsonSmokeOption);

    QCommandLineOption keySmokeOption(QStringLiteral("key-smoke-test"),
                                      QStringLiteral("Exercise managed SSH keys and exit."));
    parser.addOption(keySmokeOption);

    QCommandLineOption tailscaleSmokeOption(QStringLiteral("tailscale-smoke-test"),
                                            QStringLiteral("Print Tailscale status and exit."));
    parser.addOption(tailscaleSmokeOption);

    parser.process(app);

    if (parser.isSet(tailscaleSmokeOption)) {
        QTextStream out(stdout);
        const NetworkInfoRecord info = QCoro::waitFor(networkInfo());
        out << "available: " << (info.tailscaleAvailable ? "yes" : "no") << "\n";
        out << "state: " << tailscaleStateName(info.tailscaleState) << "\n";
        out << "ip: " << info.tailscaleIp << "\n";
        return info.tailscaleAvailable ? 0 : 1;
    }

    if (parser.isSet(jsonSmokeOption) || parser.isSet(keySmokeOption)) {
        QTemporaryDir directory;
        if (!directory.isValid()) {
            return 1;
        }
        qputenv("XDG_DATA_HOME", directory.filePath(QStringLiteral("data")).toUtf8());
        qputenv("XDG_CONFIG_HOME", directory.filePath(QStringLiteral("config")).toUtf8());
        QTextStream out(stdout);
        const BridgeShutdown shutdown;
        if (parser.isSet(keySmokeOption)) {
            const QString path = directory.filePath(QStringLiteral("test_key"));
            const Result<bool> generated =
                QCoro::waitFor(bridge::generateManagedKey(path, QStringLiteral("ed25519"), QString()));
            out << "generated: " << (generated.ok ? QStringLiteral("yes") : generated.error) << "\n";
            out << "listed: " << QCoro::waitFor(bridge::listManagedKeys()).value.size() << "\n";
            const Result<QString> publicKey = QCoro::waitFor(bridge::exportManagedPublicKey(path));
            out << "public: " << publicKey.value.left(11) << "\n";
            const Result<bool> deleted = QCoro::waitFor(bridge::deleteManagedKey(path));
            out << "deleted: " << (deleted.ok ? QStringLiteral("yes") : deleted.error) << "\n";
            return generated.ok && deleted.ok ? 0 : 1;
        }
        QJsonObject input{
            {QStringLiteral("name"), QStringLiteral("JSON Test")},
            {QStringLiteral("host"), QStringLiteral("json.example")},
            {QStringLiteral("port"), 22},
            {QStringLiteral("username"), QStringLiteral("tester")},
            {QStringLiteral("auth_type"), QStringLiteral("password")},
            {QStringLiteral("connection_type"), QStringLiteral("ssh")},
            {QStringLiteral("rdp_network"), QStringLiteral("auto")},
            {QStringLiteral("rdp_security"), QStringLiteral("nla")},
            {QStringLiteral("pinned"), false},
        };
        if (const Result<QString> init = initBridge(QString()); !init.ok) {
            out << "init: " << init.error << "\n";
            return 1;
        }
        const qint64 id = QCoro::waitFor(bridge::saveConnection(input)).value.result;
        const QString json = QCoro::waitFor(bridge::exportConnectionsJson()).value;
        QCoro::waitFor(bridge::deleteConnection(id));
        const Result<Mutation<QJsonObject>> imported = QCoro::waitFor(bridge::importConnectionsJson(json));
        if (!imported.ok) {
            out << "error: " << imported.error << "\n";
        }
        const int count = imported.value.result.value(QStringLiteral("connections")).toInt();
        out << "imported: " << count << "\n";
        out << "after: " << QCoro::waitFor(bridge::snapshot()).value.connections.size() << "\n";
        return count == 1 ? 0 : 1;
    }

    if (parser.isSet(crudSmokeOption)) {
        QTextStream out(stdout);
        const BridgeShutdown shutdown;
        if (const Result<QString> init = initBridge(parser.value(databaseOption)); !init.ok) {
            out << "init: " << init.error << "\n";
            return 1;
        }
        QJsonObject input{
            {QStringLiteral("name"), QStringLiteral("Test")},
            {QStringLiteral("host"), QStringLiteral("127.0.0.1")},
            {QStringLiteral("port"), 22},
            {QStringLiteral("username"), QStringLiteral("tester")},
            {QStringLiteral("auth_type"), QStringLiteral("password")},
            {QStringLiteral("connection_type"), QStringLiteral("ssh")},
            {QStringLiteral("rdp_network"), QStringLiteral("auto")},
            {QStringLiteral("rdp_security"), QStringLiteral("nla")},
            {QStringLiteral("pinned"), false},
        };
        const qint64 id = QCoro::waitFor(bridge::saveConnection(input)).value.result;
        out << "created: " << id << "\n";
        const QJsonObject fetched = QCoro::waitFor(bridge::getConnection(id)).value;
        out << "name: " << fetched.value(QStringLiteral("name")).toString() << "\n";
        input.insert(QStringLiteral("name"), QStringLiteral("Test Updated"));
        QCoro::waitFor(bridge::saveConnection(input, id));
        out << "updated: " << QCoro::waitFor(bridge::getConnection(id)).value.value(QStringLiteral("name")).toString()
            << "\n";
        const qint64 copy = QCoro::waitFor(bridge::duplicateConnection(id)).value.result;
        out << "duplicated: " << copy << "\n";
        const qint64 group = QCoro::waitFor(bridge::createGroup(QStringLiteral("Test Group"))).value.result;
        out << "group: " << group << "\n";
        QCoro::waitFor(bridge::setConnectionGroup(id, group));
        QCoro::waitFor(bridge::setConnectionPinned(id, true));
        const QJsonObject pinned = QCoro::waitFor(bridge::getConnection(id)).value;
        out << "pinned/group: " << static_cast<int>(pinned.value(QStringLiteral("pinned")).toBool()) << "/"
            << pinned.value(QStringLiteral("group")).toInt() << "\n";
        QCoro::waitFor(bridge::saveLastSession({id}));
        out << "last session: " << QCoro::waitFor(bridge::lastSession()).value.size() << "\n";
        QCoro::waitFor(bridge::deleteConnection(copy));
        QCoro::waitFor(bridge::deleteConnection(id));
        QCoro::waitFor(bridge::deleteGroup(group));
        out << "remaining: " << QCoro::waitFor(bridge::snapshot()).value.connections.size() << "\n";
        return 0;
    }

    if (parser.isSet(settingsSmokeOption)) {
        QTextStream out(stdout);
        const BridgeShutdown shutdown;
        const SettingsRecord before = loadSettings();
        out << "theme: " << before.theme << "\n";
        out << "width: " << before.windowWidth << "\n";
        const Result<bool> saved = QCoro::waitFor(bridge::saveSettings(QJsonObject{
            {QStringLiteral("window_width"), 1234},
            {QStringLiteral("splitter_sizes"), QJsonArray{300, 800}},
        }));
        const SettingsRecord after = loadSettings();
        out << "saved: " << (saved.ok ? QStringLiteral("yes") : QStringLiteral("no: %1").arg(saved.error)) << "\n";
        out << "width after: " << after.windowWidth << "\n";
        out << "splitter after: " << after.splitterSizes.value(0) << "," << after.splitterSizes.value(1) << "\n";
        const Result<QString> stored = QCoro::waitFor(bridge::storedPassword(999999999));
        QString keyring = QStringLiteral("error: %1").arg(stored.error);
        if (stored.ok) {
            keyring = stored.value.isEmpty() ? QStringLiteral("empty") : QStringLiteral("non-empty");
        }
        out << "keyring read: " << keyring << "\n";
        return saved.ok ? 0 : 1;
    }

    if (parser.isSet(terminalSmokeOption)) {
        ScampiTerminal *terminal = scampi_terminal_new(20, 4);
        const QByteArray sample("hello");
        scampi_terminal_feed(terminal, reinterpret_cast<const uint8_t *>(sample.constData()),
                             static_cast<size_t>(sample.size()));
        ScampiFrame *frame = scampi_terminal_frame(terminal);
        QTextStream out(stdout);
        out << "terminal cells: " << frame->cell_count << "\n";
        out << "first: " << QChar(frame->cells[0].ch) << "\n";
        scampi_terminal_frame_free(frame);
        scampi_terminal_free(terminal);
        return 0;
    }

    // Every DB call below runs on the pool opened here, so --db holds for
    // writes too.
    const BridgeShutdown shutdown;
    if (const Result<QString> init = initBridge(parser.value(databaseOption)); !init.ok) {
        if (parser.isSet(smokeOption)) {
            QTextStream(stderr) << "init: " << init.error << "\n";
        } else {
            QMessageBox::critical(nullptr, QStringLiteral("Scampi"),
                                  QStringLiteral("Impossibile aprire il database: %1").arg(init.error));
        }
        return 1;
    }
    Tooltip::install();
    MainWindow window;

    if (parser.isSet(smokeOption)) {
        QCoro::waitFor(window.loadSnapshot());
        QTextStream out(stdout);
        out << "connections: " << window.connectionCount() << "\n";
        out << "database: " << window.databasePath() << "\n";
        out << "theme: " << (window.isLightTheme() ? "light" : "dark") << "\n";
        out << "size: " << window.width() << "x" << window.height() << "\n";
        return 0;
    }

    window.loadSnapshot();
    window.show();
    // The window saves the last session and the settings while it closes;
    // `shutdown` then closes the database (it outlives `window`).
    return QApplication::exec();
}
