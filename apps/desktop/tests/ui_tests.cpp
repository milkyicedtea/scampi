#include <QtTest>

#include <QAbstractSpinBox>
#include <QAction>
#include <QCheckBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QIODevice>
#include <QMimeData>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QCoroTask>
#include <QCoroTest>
#include <QEvent>
#include <QFile>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGraphicsEffect>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPromise>
#include <QScreen>
#include <QPushButton>
#include <QRawFont>
#include <QSet>
#include <QSignalSpy>
#include <QSplitter>
#include <QStatusBar>
#include <QTableWidget>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTreeWidget>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

#include "bitwarden_dialog.hpp"
#include "connection_dialog.hpp"
#include "crash_dialog.hpp"
#include "main_window.hpp"
#include "passphrase_dialog.hpp"
#include "connection_list.hpp"
#include "dashboard.hpp"
#include "explorer_format.hpp"
#include "explorer_rsync.hpp"
#include "explorer_widget.hpp"
#include "sftp_dav_server.hpp"
#include "terminal_scheme_dialog.hpp"
#include "terminal_schemes.hpp"
#include "terminal_tab.hpp"
#include "terminal_widget.hpp"
#include "theme.hpp"
#include "toast.hpp"

namespace {

class ScopedEnv {
public:
    ScopedEnv(const char *name, const QByteArray &value)
        : m_name(name), m_old(qgetenv(name)), m_hadValue(!m_old.isNull()) {
        qputenv(name, value);
    }
    ~ScopedEnv() {
        if (m_hadValue) {
            qputenv(m_name.constData(), m_old);
        } else {
            qunsetenv(m_name.constData());
        }
    }

private:
    QByteArray m_name;
    QByteArray m_old;
    bool m_hadValue = false;
};

ConnectionRecord makeConnection(qint64 id, const QString &name, const QString &type,
                                qint64 group = 1) {
    ConnectionRecord connection;
    connection.id = id;
    connection.name = name;
    connection.host = QStringLiteral("10.0.0.%1").arg(id);
    connection.username = QStringLiteral("user%1").arg(id);
    connection.connectionType = type;
    connection.group = group;
    return connection;
}

QLabel *findSection(DashboardWidget &dashboard, const QString &title) {
    for (QLabel *label : dashboard.findChildren<QLabel *>(
             QStringLiteral("sectionLabel"))) {
        if (label->text().startsWith(title)) {
            return label;
        }
    }
    return nullptr;
}

bool hasGroup(const Snapshot &snapshot, const QString &name) {
    return std::any_of(snapshot.groups.cbegin(), snapshot.groups.cend(),
                       [&name](const GroupRecord &group) { return group.name == name; });
}

// Group CRUD through the async bridge; leaves a group named "Server prod".
// QCORO_* checks co_return on failure (QTest records it).
QCoro::Task<> exerciseGroupMutations(const QString databasePath) {
    const Result<Snapshot> before = co_await bridge::snapshot();
    QCORO_VERIFY2(before.ok, qPrintable(before.error));
    QCORO_COMPARE(before.value.database, databasePath);

    const Result<Mutation<qint64>> created = co_await bridge::createGroup(QStringLiteral("Server"));
    QCORO_VERIFY2(created.ok, qPrintable(created.error));
    QCORO_VERIFY(created.value.result > 0);
    // The mutation answers with the snapshot read after the write.
    QCORO_VERIFY(created.value.snapshot.generation > before.value.generation);
    QCORO_COMPARE(created.value.snapshot.groups.size(), before.value.groups.size() + 1);
    QCORO_VERIFY(hasGroup(created.value.snapshot, QStringLiteral("Server")));

    const Result<Mutation<bool>> renamed =
        co_await bridge::renameGroup(created.value.result, QStringLiteral("Server prod"));
    QCORO_VERIFY2(renamed.ok, qPrintable(renamed.error));
    QCORO_VERIFY(renamed.value.result);
    QCORO_VERIFY(renamed.value.snapshot.generation > created.value.snapshot.generation);
    QCORO_VERIFY(hasGroup(renamed.value.snapshot, QStringLiteral("Server prod")));

    const Result<Mutation<qint64>> extra = co_await bridge::createGroup(QStringLiteral("Temporaneo"));
    QCORO_VERIFY2(extra.ok, qPrintable(extra.error));
    const Result<Mutation<bool>> deleted = co_await bridge::deleteGroup(extra.value.result);
    QCORO_VERIFY2(deleted.ok, qPrintable(deleted.error));
    QCORO_VERIFY(deleted.value.result);
    QCORO_VERIFY(!hasGroup(deleted.value.snapshot, QStringLiteral("Temporaneo")));

    // A missing row is a value result, not an error.
    const Result<Mutation<bool>> missing = co_await bridge::deleteGroup(extra.value.result);
    QCORO_VERIFY2(missing.ok, qPrintable(missing.error));
    QCORO_VERIFY(!missing.value.result);
}

BridgeRequest<SftpListing> readyListing(const Result<SftpListing> &result) {
    QPromise<Result<SftpListing>> promise;
    promise.start();
    promise.addResult(result);
    promise.finish();
    return BridgeRequest<SftpListing>(promise.future());
}

// Everything a client reads from `socket` so far, accumulated into `received`.
const QByteArray &readInto(QTcpSocket &socket, QByteArray &received) {
    received += socket.readAll();
    return received;
}

// One request on a fresh connection; the answer up to the server's close.
QByteArray davExchange(const quint16 port, const QByteArray &request) {
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, port);
    if (!socket.waitForConnected(3000)) {
        return {};
    }
    socket.write(request);
    QByteArray response;
    QElapsedTimer timer;
    timer.start();
    while (socket.state() != QAbstractSocket::UnconnectedState && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        readInto(socket, response);
    }
    return readInto(socket, response);
}

void appendFile(const QString &path, const QByteArray &data) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
    file.write(data);
}

} // namespace

class UiTests : public QObject {
    Q_OBJECT

private slots:
    void dialogRoundTripsSshData();
    void dialogRoundTripsRdpDataAndDefaults();
    void dialogShowsRdpPasswordAndFitsScreen();
    void dialogShowsReviewMarks();
    void dialogTracksPassphraseSaveChoice();
    void passphraseDialogReturnsEnteredSecret();
    void sideBarGroupsAndFilters();
    void sideBarCollapseAndSelection();
    void dashboardDeduplicatesCardsAndWiresActions();
    void dashboardClickSurvivesRebuild();
    void dashboardErrorCardShowsWholeMessage();
    void dashboardDoesNotRebuildOnSessionRefresh();
    void dashboardShowsNetworkChipsAndTailscaleAction();
    void sftpBrowserSupportsDragAndDrop();
    void sftpBrowserPanesFilterAndKeyboard();
    void sftpTransferPanelResizableAndColumns();
    void sftpTransferColumnsFillWidth();
    void explorerProtocolOptionsAndRsyncArgs();
    void explorerRsyncProgressFormats_data();
    void explorerRsyncProgressFormats();
    void explorerRsyncProgressStream();
    void explorerCacheDirectoryIsLowercase();
    void sftpDavServerStreamsAndCancels();
    void bitwardenDialogLoadsSavedSettings();
    void bitwardenDialogSyncDoesNotBlock();
    void menuAndStatusIconsLoad();
    void bridgeMutationsUseInitialisedDatabase();
    void mainWindowLoadsSnapshotAsynchronously();
    void mainWindowMenuActionsHaveIcons();
    void mainWindowNetworkRefreshDoesNotBlock();
    void terminalStartsDisconnected();
    void terminalReportsUnreachableTransport();
    void terminalFailureHintRetriesAndCloses();
    void terminalKeepsTabForTheShell();
    void toastSitsAboveStatusBarOnOneLine();
    void crashDialogShowsReportAndCopies();
    void themePalettesAreDistinct();
    void bundledNerdFontCoversIcons();
    void terminalSchemeRegistryLoads();
    void terminalSchemeDialogSelectsCurrent();
};

void UiTests::dialogRoundTripsSshData() {
    QVector<GroupRecord> groups;
    GroupRecord group;
    group.id = 7;
    group.name = QStringLiteral("Ops");
    groups.append(group);

    ConnectionRecord jump = makeConnection(3, QStringLiteral("bastion"),
                                           QStringLiteral("ssh"));
    QVector<ConnectionRecord> connections{jump};

    QJsonObject data;
    data.insert(QStringLiteral("connection_type"), QStringLiteral("ssh"));
    data.insert(QStringLiteral("name"), QStringLiteral("web"));
    data.insert(QStringLiteral("host"), QStringLiteral("10.0.0.1"));
    data.insert(QStringLiteral("port"), 2222);
    data.insert(QStringLiteral("username"), QStringLiteral("admin"));
    data.insert(QStringLiteral("auth_type"), QStringLiteral("key"));
    data.insert(QStringLiteral("key_path"), QStringLiteral("/home/u/.ssh/id_ed25519"));
    data.insert(QStringLiteral("description"), QStringLiteral(" primary web "));
    data.insert(QStringLiteral("color"), QStringLiteral("#89b4fa"));
    data.insert(QStringLiteral("group"), 7);
    data.insert(QStringLiteral("jump_host_id"), 3);
    data.insert(QStringLiteral("pinned"), true);

    ConnectionDialog dialog(groups, connections, data, QStringLiteral("pw"),
                            QStringLiteral("pp"), 5);
    const QJsonObject output = dialog.data();
    QCOMPARE(output.value(QStringLiteral("connection_type")).toString(),
             QStringLiteral("ssh"));
    QCOMPARE(output.value(QStringLiteral("name")).toString(), QStringLiteral("web"));
    QCOMPARE(output.value(QStringLiteral("host")).toString(), QStringLiteral("10.0.0.1"));
    QCOMPARE(output.value(QStringLiteral("port")).toInt(), 2222);
    QCOMPARE(output.value(QStringLiteral("username")).toString(),
             QStringLiteral("admin"));
    QCOMPARE(output.value(QStringLiteral("auth_type")).toString(),
             QStringLiteral("key"));
    QCOMPARE(output.value(QStringLiteral("key_path")).toString(),
             QStringLiteral("/home/u/.ssh/id_ed25519"));
    QCOMPARE(output.value(QStringLiteral("description")).toString(),
             QStringLiteral("primary web"));
    QCOMPARE(output.value(QStringLiteral("group")).toInt(), 7);
    QCOMPARE(output.value(QStringLiteral("jump_host_id")).toInt(), 3);
    QVERIFY(output.value(QStringLiteral("pinned")).toBool());
    QCOMPARE(dialog.password(), QStringLiteral("pw"));
    QCOMPARE(dialog.passphrase(), QStringLiteral("pp"));
    QVERIFY(dialog.savePassword());
}

void UiTests::dialogRoundTripsRdpDataAndDefaults() {
    QJsonObject data;
    data.insert(QStringLiteral("connection_type"), QStringLiteral("rdp"));
    data.insert(QStringLiteral("name"), QStringLiteral("windows"));
    data.insert(QStringLiteral("host"), QStringLiteral("win.example"));
    data.insert(QStringLiteral("port"), 3389);
    data.insert(QStringLiteral("rdp_fullscreen"), true);
    data.insert(QStringLiteral("rdp_width"), 1280);
    data.insert(QStringLiteral("rdp_height"), 720);
    data.insert(QStringLiteral("rdp_network"), QStringLiteral("wan"));
    data.insert(QStringLiteral("rdp_cert_ignore"), true);
    data.insert(QStringLiteral("rdp_security"), QStringLiteral("tls"));

    ConnectionDialog rdp({}, {}, data, {}, {}, 0);
    const QJsonObject output = rdp.data();
    QCOMPARE(output.value(QStringLiteral("connection_type")).toString(),
             QStringLiteral("rdp"));
    QCOMPARE(output.value(QStringLiteral("auth_type")).toString(),
             QStringLiteral("password"));
    QCOMPARE(output.value(QStringLiteral("port")).toInt(), 3389);
    QVERIFY(output.value(QStringLiteral("rdp_fullscreen")).toBool());
    QVERIFY(output.value(QStringLiteral("rdp_width")).isNull());
    QVERIFY(output.value(QStringLiteral("rdp_height")).isNull());
    QCOMPARE(output.value(QStringLiteral("rdp_network")).toString(),
             QStringLiteral("wan"));
    QCOMPARE(output.value(QStringLiteral("rdp_security")).toString(),
             QStringLiteral("tls"));
    QVERIFY(output.value(QStringLiteral("rdp_cert_ignore")).toBool());
    QVERIFY(!rdp.savePassword());

    ConnectionDialog defaults({}, {}, {}, {}, {}, 0);
    const QJsonObject defaultOutput = defaults.data();
    QCOMPARE(defaultOutput.value(QStringLiteral("connection_type")).toString(),
             QStringLiteral("ssh"));
    QCOMPARE(defaultOutput.value(QStringLiteral("port")).toInt(), 22);
    QCOMPARE(defaultOutput.value(QStringLiteral("auth_type")).toString(),
             QStringLiteral("password"));
    QVERIFY(defaultOutput.value(QStringLiteral("group")).isNull());
    QVERIFY(defaultOutput.value(QStringLiteral("jump_host_id")).isNull());
}

void UiTests::dialogShowsRdpPasswordAndFitsScreen() {
    QJsonObject data;
    data.insert(QStringLiteral("connection_type"), QStringLiteral("rdp"));
    data.insert(QStringLiteral("name"), QStringLiteral("windows"));
    data.insert(QStringLiteral("host"), QStringLiteral("win.example"));

    ConnectionDialog dialog({}, {}, data, QStringLiteral("pw"), {}, 0);
    auto *password = dialog.findChild<QLineEdit *>(QStringLiteral("passwordEdit"));
    QVERIFY(password != nullptr);
    QVERIFY(password->isVisibleTo(&dialog));
    QCOMPARE(dialog.password(), QStringLiteral("pw"));
    QVERIFY(dialog.savePassword());

    // The RDP form is the tallest one: on a small screen it must scroll
    // rather than squeeze the fields below their size hint.
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QVERIFY(dialog.height() <= dialog.screen()->availableGeometry().height());
    for (QLineEdit *edit : dialog.findChildren<QLineEdit *>()) {
        // Spin boxes size their inner editor themselves.
        if (edit->isVisible() && qobject_cast<QAbstractSpinBox *>(edit->parentWidget()) == nullptr) {
            QVERIFY2(edit->height() >= edit->sizeHint().height(), qPrintable(edit->placeholderText()));
        }
    }
}

void UiTests::dialogTracksPassphraseSaveChoice() {
    QJsonObject data;
    data.insert(QStringLiteral("connection_type"), QStringLiteral("ssh"));
    data.insert(QStringLiteral("name"), QStringLiteral("Key host"));
    data.insert(QStringLiteral("host"), QStringLiteral("example"));
    data.insert(QStringLiteral("username"), QStringLiteral("u"));
    data.insert(QStringLiteral("auth_type"), QStringLiteral("key"));
    data.insert(QStringLiteral("key_path"),
                QStringLiteral("/home/u/.ssh/id_ed25519"));

    ConnectionDialog stored({}, {}, data, {}, {}, 1, nullptr, true);
    QVERIFY(stored.savePassphrase());
    QCOMPARE(stored.passphrase(), QString());

    ConnectionDialog typed({}, {}, data, {}, QStringLiteral("secret"), 1, nullptr,
                           false);
    QVERIFY(typed.savePassphrase());
    QCOMPARE(typed.passphrase(), QStringLiteral("secret"));

    ConnectionDialog fresh({}, {}, data, {}, {}, 1, nullptr, false);
    QVERIFY(!fresh.savePassphrase());
}

void UiTests::passphraseDialogReturnsEnteredSecret() {
    PassphraseDialog dialog(QStringLiteral("/home/u/.ssh/id_ed25519"),
                            QStringLiteral("Passphrase SSH"),
                            QStringLiteral("Prompt"), true);
    auto *edit = dialog.findChild<QLineEdit *>(QStringLiteral("passphraseEdit"));
    auto *save =
        dialog.findChild<QCheckBox *>(QStringLiteral("passphraseSaveCheck"));
    QVERIFY(edit != nullptr);
    QVERIFY(save != nullptr);
    QVERIFY(save->isChecked());
    edit->setText(QStringLiteral("secret"));
    QCOMPARE(dialog.passphrase(), QStringLiteral("secret"));
    save->setChecked(false);
    QVERIFY(!dialog.saveToKeyring());
}

void UiTests::dialogShowsReviewMarks() {
    ConnectionDialog plain({}, {}, {}, {}, {}, 0);
    auto *plainBanner = plain.findChild<QLabel *>(QStringLiteral("reviewBanner"));
    QVERIFY(plainBanner != nullptr);
    QVERIFY(!plainBanner->isVisibleTo(&plain));

    QJsonObject data;
    data.insert(QStringLiteral("connection_type"), QStringLiteral("rdp"));
    data.insert(QStringLiteral("name"), QStringLiteral("imported"));
    data.insert(QStringLiteral("host"), QStringLiteral("win.example"));
    data.insert(QStringLiteral("review_marks"),
                QJsonArray{QJsonObject{{QStringLiteral("field"), QStringLiteral("host")},
                                       {QStringLiteral("reason"), QStringLiteral("gateway RD")}},
                           QJsonObject{{QStringLiteral("field"), QStringLiteral("password")},
                                       {QStringLiteral("reason"), QStringLiteral("mstsc")}}});
    ConnectionDialog dialog({}, {}, data, {}, {}, 9);

    auto *banner = dialog.findChild<QLabel *>(QStringLiteral("reviewBanner"));
    QVERIFY(banner->isVisibleTo(&dialog));
    QVERIFY(banner->text().contains(QStringLiteral("• Host: gateway RD")));
    QVERIFY(banner->text().contains(QStringLiteral("• Password: mstsc")));
    QLineEdit *host = nullptr;
    for (QLineEdit *edit : dialog.findChildren<QLineEdit *>()) {
        if (edit->text() == QStringLiteral("win.example")) {
            host = edit;
        }
    }
    QVERIFY(host != nullptr);
    QCOMPARE(host->toolTip(), QStringLiteral("gateway RD"));
    QVERIFY(!host->styleSheet().isEmpty());
}

void UiTests::sideBarGroupsAndFilters() {
    Snapshot snapshot;
    GroupRecord group;
    group.id = 1;
    group.name = QStringLiteral("Prod");
    group.color = QStringLiteral("#ff0000");
    snapshot.groups.append(group);
    snapshot.connections = {makeConnection(10, QStringLiteral("web-1"),
                                           QStringLiteral("ssh")),
                            makeConnection(11, QStringLiteral("rdp-1"),
                                           QStringLiteral("rdp")),
                            makeConnection(12, QStringLiteral("db"),
                                           QStringLiteral("ssh"))};

    ConnectionListWidget list;
    list.setSnapshot(snapshot);
    auto *tree = list.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
    QVERIFY(tree != nullptr);
    QCOMPARE(tree->topLevelItemCount(), 1);
    QTreeWidgetItem *groupItem = tree->topLevelItem(0);
    QCOMPARE(groupItem->data(0, IdRole).toLongLong(), 1);
    QCOMPARE(groupItem->childCount(), 3);

    auto *search = list.findChild<QLineEdit *>(QStringLiteral("searchInput"));
    QVERIFY(search != nullptr);
    search->setText(QStringLiteral("db"));
    QVERIFY(groupItem->child(0)->isHidden());
    QVERIFY(groupItem->child(1)->isHidden());
    QVERIFY(!groupItem->child(2)->isHidden());
    QVERIFY(!groupItem->isHidden());

    search->setText(QStringLiteral("missing"));
    QVERIFY(groupItem->isHidden());
    search->clear();

    list.setReachability({
        {.id = 10, .status = Reachability::Reachable},
        {.id = 11, .status = Reachability::Mismatch},
        {.id = 12, .status = Reachability::Unverified},
    });
    QCOMPARE(list.onlineConnectionIds(), QSet<qint64>({10, 12}));
    QCOMPARE(list.unverifiedConnectionIds(), QSet<qint64>({12}));
    QCOMPARE(list.mismatchConnectionIds(), QSet<qint64>({11}));
    QCOMPARE(groupItem->data(0, CountRole).toInt(), 3);
    QCOMPARE(groupItem->data(0, OnlineCountRole).toInt(), 2);
    QVERIFY(groupItem->child(2)->toolTip(0).contains(QStringLiteral("non verificata")));
    QVERIFY(groupItem->data(0, ExpandedRole).toBool());

    QPushButton *online = nullptr;
    QPushButton *ssh = nullptr;
    for (QPushButton *button :
         list.findChildren<QPushButton *>(QStringLiteral("filterButton"))) {
        if (button->text() == QStringLiteral("Online")) {
            online = button;
        } else if (button->text() == QStringLiteral("SSH")) {
            ssh = button;
        }
    }
    QVERIFY(online != nullptr);
    QVERIFY(ssh != nullptr);
    QVERIFY(!online->icon().isNull());
    QVERIFY(!search->actions().isEmpty());
    QVERIFY(!search->actions().first()->icon().isNull());
    auto *addButton =
        list.findChild<QPushButton *>(QStringLiteral("addButton"));
    QVERIFY(addButton != nullptr);
    QVERIFY(!addButton->icon().isNull());
    auto *openAll =
        list.findChild<QPushButton *>(QStringLiteral("openAllButton"));
    QVERIFY(openAll != nullptr);
    QVERIFY(!openAll->icon().isNull());
    QSignalSpy openAllSpy(&list, &ConnectionListWidget::openAllRequested);
    openAll->click();
    QCOMPARE(openAllSpy.count(), 1);

    online->click();
    QVERIFY(!groupItem->child(0)->isHidden());
    QVERIFY(groupItem->child(1)->isHidden());
    QVERIFY(!groupItem->child(2)->isHidden());
    online->click();

    ssh->click();
    QVERIFY(!groupItem->child(0)->isHidden());
    QVERIFY(groupItem->child(1)->isHidden());
    QVERIFY(!groupItem->child(2)->isHidden());
    ssh->click();

    // The next round repeats unchanged statuses next to the one that changed;
    // badges and the online filter follow the change.
    online->click();
    list.setReachability({
        {.id = 10, .status = Reachability::Unreachable},
        {.id = 11, .status = Reachability::Mismatch},
        {.id = 12, .status = Reachability::Unverified},
    });
    QCOMPARE(list.onlineConnectionIds(), QSet<qint64>({12}));
    QCOMPARE(groupItem->data(0, OnlineCountRole).toInt(), 1);
    QCOMPARE(groupItem->child(0)->data(0, ReachabilityRole).toInt(), static_cast<int>(Reachability::Unreachable));
    QVERIFY(groupItem->child(0)->isHidden());
    QVERIFY(!groupItem->child(2)->isHidden());
    online->click();

    list.setConnectionStatus(12, true);
    QVERIFY(list.onlineConnectionIds().contains(12));
    QVERIFY(list.unverifiedConnectionIds().isEmpty());
}

void UiTests::sideBarCollapseAndSelection() {
    Snapshot snapshot;
    GroupRecord group;
    group.id = 1;
    group.name = QStringLiteral("Prod");
    snapshot.groups.append(group);
    snapshot.connections = {makeConnection(10, QStringLiteral("web-1"),
                                           QStringLiteral("ssh"))};

    ConnectionListWidget list;
    list.setSnapshot(snapshot);
    auto *tree = list.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
    QVERIFY(tree != nullptr);
    list.setCollapsedGroups(QSet<qint64>({1}));
    list.setSnapshot(snapshot);
    QTreeWidgetItem *groupItem = tree->topLevelItem(0);
    QVERIFY(!groupItem->isExpanded());
    QVERIFY(!groupItem->data(0, ExpandedRole).toBool());
    list.selectConnection(10);
    QCOMPARE(tree->currentItem()->data(0, IdRole).toLongLong(), 10);
    QCOMPARE(list.selectedConnectionId(), 10);
}

void UiTests::dashboardDeduplicatesCardsAndWiresActions() {
    Snapshot snapshot;
    GroupRecord group;
    group.id = 1;
    group.name = QStringLiteral("Prod");
    snapshot.groups.append(group);
    ConnectionRecord pinned = makeConnection(1, QStringLiteral("Alpha"),
                                             QStringLiteral("ssh"));
    pinned.pinned = true;
    ConnectionRecord session = makeConnection(2, QStringLiteral("Beta"),
                                              QStringLiteral("ssh"));
    ConnectionRecord online = makeConnection(3, QStringLiteral("Gamma"),
                                             QStringLiteral("rdp"));
    ConnectionRecord failed = makeConnection(4, QStringLiteral("Delta"),
                                             QStringLiteral("ssh"));
    failed.lastError = QStringLiteral("boom");
    failed.lastErrorAt = QStringLiteral("2026-01-02 03:04:05");
    ConnectionRecord mismatch = makeConnection(5, QStringLiteral("Epsilon"),
                                               QStringLiteral("ssh"));
    mismatch.lastError = QStringLiteral("changed");
    snapshot.connections = {pinned, session, online, failed, mismatch};

    DashboardWidget dashboard;
    dashboard.setSnapshot(snapshot);
    dashboard.setReachability(QSet<qint64>({2, 3}), QSet<qint64>({3}), QSet<qint64>({5}));
    dashboard.setSessions({{2, QDateTime::currentMSecsSinceEpoch() - 120000, true}});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    QCOMPARE(dashboard.findChildren<QFrame *>(QStringLiteral("connCard")).size(), 5);
    bool sawTmuxBadge = false;
    for (QLabel *label : dashboard.findChildren<QLabel *>()) {
        if (label->text() == QStringLiteral("tmux")) {
            sawTmuxBadge = true;
            break;
        }
    }
    QVERIFY(sawTmuxBadge);
    QLabel *sessions = findSection(dashboard, QStringLiteral("SESSIONI APERTE"));
    QLabel *pinnedSection = findSection(dashboard, QStringLiteral("PREFERITI"));
    QLabel *onlineSection = findSection(dashboard, QStringLiteral("RAGGIUNGIBILI"));
    QLabel *errorSection = findSection(dashboard, QStringLiteral("DA CONTROLLARE"));
    QVERIFY(sessions != nullptr);
    QVERIFY(pinnedSection != nullptr);
    QVERIFY(onlineSection != nullptr);
    QVERIFY(errorSection != nullptr);
    QCOMPARE(sessions->text(), QStringLiteral("SESSIONI APERTE  ·  1"));
    QCOMPARE(pinnedSection->text(), QStringLiteral("PREFERITI  ·  1"));
    QCOMPARE(onlineSection->text(), QStringLiteral("RAGGIUNGIBILI  ·  1"));
    QCOMPARE(errorSection->text(), QStringLiteral("DA CONTROLLARE  ·  2"));

    QToolButton *dismiss =
        dashboard.findChild<QToolButton *>(QStringLiteral("dismissButton"));
    QVERIFY(dismiss != nullptr);
    QSignalSpy dismissed(&dashboard, &DashboardWidget::dismissErrorRequested);
    dismiss->click();
    QCOMPARE(dismissed.count(), 1);
    QCOMPARE(dismissed.at(0).at(0).toLongLong(), 4);
}

void UiTests::dashboardClickSurvivesRebuild() {
    Snapshot snapshot;
    ConnectionRecord pinned = makeConnection(1, QStringLiteral("Alpha"),
                                             QStringLiteral("ssh"));
    pinned.pinned = true;
    snapshot.connections = {pinned, makeConnection(2, QStringLiteral("Beta"),
                                                   QStringLiteral("ssh"))};
    DashboardWidget dashboard;
    dashboard.setSnapshot(snapshot);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    QSignalSpy activated(&dashboard, &DashboardWidget::connectionActivated);
    QFrame *alpha = nullptr;
    for (QFrame *card : dashboard.findChildren<QFrame *>(QStringLiteral("connCard"))) {
        if (card->property("connectionId").toLongLong() == 1) {
            alpha = card;
        }
    }
    QVERIFY(alpha != nullptr);
    QPointer<QFrame> guard(alpha);

    QTest::mouseClick(alpha, Qt::LeftButton);
    // Activation is deferred so a nested modal loop cannot leave the event
    // dispatcher on a deleted card.
    QCOMPARE(activated.count(), 0);

    dashboard.setReachability({1}, {}, {});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(guard.isNull());

    QTRY_COMPARE(activated.count(), 1);
    QCOMPARE(activated.at(0).at(0).toLongLong(), 1);
}

void UiTests::dashboardErrorCardShowsWholeMessage() {
    Snapshot snapshot;
    ConnectionRecord shortError = makeConnection(1, QStringLiteral("Desk"),
                                                 QStringLiteral("rdp"));
    shortError.lastError = QStringLiteral("xfreerdp: errore sconosciuto");
    ConnectionRecord longError = makeConnection(2, QStringLiteral("Box"),
                                                QStringLiteral("ssh"));
    longError.lastError = QStringLiteral("connessione rifiutata ").repeated(8).trimmed();
    snapshot.connections = {shortError, longError};

    DashboardWidget dashboard;
    dashboard.setSnapshot(snapshot);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    QHash<qint64, QLabel *> errors;
    for (QFrame *card : dashboard.findChildren<QFrame *>(QStringLiteral("connCard"))) {
        errors.insert(card->property("connectionId").toLongLong(),
                      card->findChild<QLabel *>(QStringLiteral("cardError")));
    }
    QVERIFY(errors.value(1) != nullptr);
    QVERIFY(errors.value(2) != nullptr);

    QLabel *shortLabel = errors.value(1);
    QCOMPARE(shortLabel->text().replace(QLatin1Char('\n'), QLatin1Char(' ')),
             shortError.lastError);
    QCOMPARE(shortLabel->toolTip(), shortError.lastError);

    QLabel *longLabel = errors.value(2);
    QVERIFY(longLabel->text().count(QLatin1Char('\n')) <= 1);
    QVERIFY(longLabel->text().endsWith(QChar(0x2026)));
    QCOMPARE(longLabel->toolTip(), longError.lastError);
}

void UiTests::dashboardDoesNotRebuildOnSessionRefresh() {
    Snapshot snapshot;
    ConnectionRecord pinned =
        makeConnection(1, QStringLiteral("Alpha"), QStringLiteral("ssh"));
    pinned.pinned = true;
    snapshot.connections = {pinned};
    DashboardWidget dashboard;
    dashboard.setSnapshot(snapshot);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    QPointer<QFrame> card =
        dashboard.findChild<QFrame *>(QStringLiteral("connCard"));
    QVERIFY(!card.isNull());

    dashboard.setSessions({});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY2(!card.isNull(),
             "unchanged sessions must not recreate the dashboard cards");
}

void UiTests::dashboardShowsNetworkChipsAndTailscaleAction() {
    DashboardWidget dashboard;
    NetworkInfoRecord network;
    network.detailed = true;
    network.hasLan = true;
    network.lanName = QStringLiteral("eth0");
    network.lanIp = QStringLiteral("192.168.1.10");
    network.lanGateway = QStringLiteral("192.168.1.1");
    network.tailscaleAvailable = true;
    network.tailscaleState = TailscaleState::Running;
    network.tailscaleIp = QStringLiteral("100.64.0.5");
    dashboard.setNetworkInfo(network);

    bool foundLan = false;
    for (QLabel *label : dashboard.findChildren<QLabel *>()) {
        if (label->text().contains(QStringLiteral("LAN eth0"))) {
            foundLan = true;
        }
    }
    QVERIFY(foundLan);

    QFrame *tailscale = nullptr;
    const auto chips = dashboard.findChildren<QFrame *>(
        QStringLiteral("netChip"));
    QVERIFY(!chips.isEmpty());
    for (QFrame *chip : chips) {
        bool hasIcon = false;
        for (QLabel *label : chip->findChildren<QLabel *>()) {
            if (label->text().startsWith(
                    QStringLiteral("Tailscale connesso"))) {
                tailscale = chip;
            }
            if (label->text().isEmpty() &&
                !label->pixmap(Qt::ReturnByValue).isNull()) {
                hasIcon = true;
            }
        }
        QVERIFY2(hasIcon, "network chip icon missing");
    }
    QVERIFY(tailscale != nullptr);
    QSignalSpy toggled(&dashboard, &DashboardWidget::tailscaleToggleRequested);
    QTest::mouseClick(tailscale, Qt::LeftButton);
    QTRY_COMPARE(toggled.count(), 1);
}

void UiTests::sftpBrowserSupportsDragAndDrop() {
    QTemporaryDir home;
    QVERIFY(home.isValid());
    ScopedEnv homeEnv("HOME", home.path().toUtf8());
    QFile localFile(home.filePath(QStringLiteral("local.txt")));
    QVERIFY(localFile.open(QIODevice::WriteOnly));
    localFile.write("x");
    localFile.close();

    ExplorerWidget browser(nullptr, QStringLiteral("Test"));
    browser.resize(1000, 700);
    browser.show();
    QCoreApplication::processEvents();

    auto *local = browser.findChild<QTreeWidget *>(QStringLiteral("sftpLocalTree"));
    auto *remote = browser.findChild<QTreeWidget *>(QStringLiteral("sftpRemoteTree"));
    QVERIFY(local != nullptr);
    QVERIFY(remote != nullptr);
    QVERIFY(local->dragEnabled());
    QVERIFY(remote->dragEnabled());
    QVERIFY(local->acceptDrops());
    QVERIFY(remote->acceptDrops());
    QCOMPARE(local->selectionMode(), QAbstractItemView::ExtendedSelection);
    QCOMPARE(remote->selectionMode(), QAbstractItemView::ExtendedSelection);

    auto *localPath = browser.findChild<QLineEdit *>(QStringLiteral("sftpLocalPath"));
    auto *localUp = browser.findChild<QToolButton *>(QStringLiteral("sftpLocalUp"));
    auto *remoteUp = browser.findChild<QToolButton *>(QStringLiteral("sftpRemoteUp"));
    QVERIFY(localPath != nullptr);
    QVERIFY(localUp != nullptr);
    QVERIFY(remoteUp != nullptr);
    QVERIFY2(!remoteUp->isEnabled(), "remote parent button enabled before any listing");
    QCOMPARE(localPath->text(), QDir(home.path()).absolutePath());
    QTest::mouseClick(localUp, Qt::LeftButton);
    QDir parent(home.path());
    QVERIFY(parent.cdUp());
    QCOMPARE(localPath->text(), parent.absolutePath());

    auto *item = new QTreeWidgetItem(local);
    item->setText(0, QStringLiteral("row"));
    QCoreApplication::processEvents();
    QVERIFY2(local->visualItemRect(item).height() >=
                 local->fontMetrics().height() + 8,
             "SFTP rows should be taller than the plain font height");

    auto sendDrop = [](QTreeWidget *target, const QList<QUrl> &urls) {
        QMimeData mime;
        mime.setUrls(urls);
        const QPointF pos = target->viewport()->rect().center();
        QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target->viewport(), &enter);
        QDragMoveEvent move(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target->viewport(), &move);
        QDropEvent drop(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target->viewport(), &drop);
        return drop.isAccepted();
    };

    QVERIFY2(sendDrop(remote, {QUrl::fromLocalFile(localFile.fileName())}),
             "OS/local file dropped on the remote pane starts an upload");
    QVERIFY2(!sendDrop(local, {QUrl::fromLocalFile(localFile.fileName())}),
             "OS file dropped on the local pane is not an upload");
}

void UiTests::sftpBrowserPanesFilterAndKeyboard() {
    QTemporaryDir home;
    QVERIFY(home.isValid());
    ScopedEnv homeEnv("HOME", home.path().toUtf8());
    QVERIFY(QDir(home.path()).mkdir(QStringLiteral("alpha")));
    for (const QString &name : {QStringLiteral("beta.txt"), QStringLiteral("gamma.txt")}) {
        QFile file(home.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
    }

    ExplorerWidget browser(nullptr, QStringLiteral("Test"));
    browser.resize(1000, 700);
    browser.show();
    QCoreApplication::processEvents();

    auto *localPane = browser.findChild<QWidget *>(QStringLiteral("sftpLocalPane"));
    auto *remotePane = browser.findChild<QWidget *>(QStringLiteral("sftpRemotePane"));
    auto *local = browser.findChild<QTreeWidget *>(QStringLiteral("sftpLocalTree"));
    auto *localPath = browser.findChild<QLineEdit *>(QStringLiteral("sftpLocalPath"));
    auto *localSearch = browser.findChild<QToolButton *>(QStringLiteral("sftpLocalSearch"));
    auto *localFilter = browser.findChild<QLineEdit *>(QStringLiteral("sftpLocalFilter"));
    auto *remoteFilter = browser.findChild<QLineEdit *>(QStringLiteral("sftpRemoteFilter"));
    auto *mirror = browser.findChild<QAction *>(QStringLiteral("sftpMirrorSearch"));
    QVERIFY(localPane != nullptr && remotePane != nullptr && local != nullptr && localPath != nullptr);
    QVERIFY(localSearch != nullptr && localFilter != nullptr && remoteFilter != nullptr && mirror != nullptr);
    QCOMPARE(local->topLevelItemCount(), 3);

    // The pane with focus is the one keyboard actions use; the other one is dimmed.
    QFocusEvent focusIn(QEvent::FocusIn, Qt::MouseFocusReason);
    QCoreApplication::sendEvent(local, &focusIn);
    QVERIFY(!localPane->graphicsEffect()->isEnabled());
    QVERIFY(remotePane->graphicsEffect()->isEnabled());

    auto visibleNames = [local] {
        QStringList names;
        for (int i = 0; i < local->topLevelItemCount(); ++i) {
            if (!local->topLevelItem(i)->isHidden()) {
                names.append(local->topLevelItem(i)->data(0, Qt::UserRole + 3).toString());
            }
        }
        return names;
    };

    // Searching filters only the pane it was typed in, and never leaves hidden rows selected.
    local->topLevelItem(1)->setSelected(true);
    localSearch->setChecked(true);
    QVERIFY(localFilter->isVisibleTo(&browser));
    QTest::keyClicks(localFilter, QStringLiteral("GAM"));
    QCOMPARE(visibleNames(), QStringList{QStringLiteral("gamma.txt")});
    QVERIFY(local->selectedItems().isEmpty());
    QVERIFY(!remoteFilter->isVisibleTo(&browser));

    // Mirror search copies the query to the other pane and keeps them in sync.
    mirror->setChecked(true);
    QVERIFY(remoteFilter->isVisibleTo(&browser));
    QCOMPARE(remoteFilter->text(), QStringLiteral("GAM"));
    QTest::keyClicks(localFilter, QStringLiteral("m"));
    QCOMPARE(remoteFilter->text(), QStringLiteral("GAMm"));

    // Escape closes the search on both mirrored panes and shows every row again.
    QTest::keyClick(localFilter, Qt::Key_Escape);
    QVERIFY(!localFilter->isVisibleTo(&browser));
    QVERIFY(!remoteFilter->isVisibleTo(&browser));
    QVERIFY(localFilter->text().isEmpty());
    QCOMPARE(visibleNames().size(), 3);

    // Enter on a single selected folder opens it.
    QTreeWidgetItem *alpha = local->topLevelItem(0);
    QCOMPARE(alpha->data(0, Qt::UserRole + 3).toString(), QStringLiteral("alpha"));
    local->clearSelection();
    local->setCurrentItem(alpha);
    alpha->setSelected(true);
    QTest::keyClick(local, Qt::Key_Return);
    QCOMPARE(localPath->text(), QDir(home.filePath(QStringLiteral("alpha"))).absolutePath());
}

void UiTests::sftpTransferPanelResizableAndColumns() {
    ExplorerWidget browser(nullptr, QStringLiteral("Test"));
    browser.resize(1000, 700);
    browser.show();
    QCoreApplication::processEvents();

    auto *table = browser.findChild<QTableWidget *>(QStringLiteral("sftpTransferTable"));
    QVERIFY(table != nullptr);
    QCOMPARE(table->columnCount(), 7);
    QCOMPARE(table->horizontalHeaderItem(3)->text(), QStringLiteral("Velocità"));
    QHeaderView *header = table->horizontalHeader();
    for (int column = 0; column < table->columnCount(); ++column) {
        QCOMPARE(header->sectionResizeMode(column), QHeaderView::Interactive);
    }
    QVERIFY(table->maximumHeight() > 128);

    auto *splitter = browser.findChild<QSplitter *>(QStringLiteral("sftpTransferSplitter"));
    auto *panel = browser.findChild<QWidget *>(QStringLiteral("sftpTransferPanel"));
    QVERIFY(splitter != nullptr);
    QVERIFY(panel != nullptr);
    QCOMPARE(splitter->orientation(), Qt::Vertical);
    QCOMPARE(splitter->widget(1), panel);
    panel->show();
    QCoreApplication::processEvents();
    splitter->setSizes({400, 220});
    QCoreApplication::processEvents();
    QVERIFY(panel->height() > 128);
}

void UiTests::sftpTransferColumnsFillWidth() {
    ExplorerWidget browser(nullptr, QStringLiteral("Test"));
    browser.resize(1000, 700);
    browser.show();
    auto *table = browser.findChild<QTableWidget *>(QStringLiteral("sftpTransferTable"));
    auto *panel = browser.findChild<QWidget *>(QStringLiteral("sftpTransferPanel"));
    QVERIFY(table != nullptr);
    QVERIFY(panel != nullptr);
    panel->show();
    QCoreApplication::processEvents();
    QHeaderView *header = table->horizontalHeader();
    const int last = table->columnCount() - 1;

    for (const int width : {1000, 1920, 777, 2560, 1000}) {
        browser.resize(width, 700);
        QCoreApplication::processEvents();
        QCOMPARE(header->length(), table->viewport()->width());
        QVERIFY(qAbs(header->sectionSize(TransferFile) - table->viewport()->width() * 0.25) <= 2);
    }

    // The vertical scroll bar takes its width from the columns.
    const int withoutScrollBar = table->viewport()->width();
    table->setRowCount(50);
    QTRY_VERIFY(table->viewport()->width() < withoutScrollBar);
    QCOMPARE(header->length(), table->viewport()->width());
    table->setRowCount(0);
    QTRY_COMPARE(table->viewport()->width(), withoutScrollBar);
    QCOMPARE(header->length(), withoutScrollBar);

    // Columns to the right absorb a resize; the ones to the left stay put.
    const int direction = header->sectionSize(TransferDirection);
    header->resizeSection(TransferFile, 333);
    QCOMPARE(header->sectionSize(TransferFile), 333);
    QCOMPARE(header->sectionSize(TransferDirection), direction);
    QCOMPARE(header->length(), table->viewport()->width());

    // The chosen proportion survives a window resize and back.
    browser.resize(1920, 700);
    QCoreApplication::processEvents();
    QVERIFY(header->sectionSize(TransferFile) > 600);
    QCOMPARE(header->length(), table->viewport()->width());
    browser.resize(1000, 700);
    QCoreApplication::processEvents();
    QVERIFY(qAbs(header->sectionSize(TransferFile) - 333) <= 1);

    // An oversized drag stops at the others' minimum, and undoing it restores them.
    const int state = header->sectionSize(TransferState);
    header->resizeSection(TransferFile, 5000);
    QCOMPARE(header->length(), table->viewport()->width());
    QCOMPARE(header->sectionSize(last), header->minimumSectionSize());
    header->resizeSection(TransferFile, 333);
    QVERIFY(qAbs(header->sectionSize(TransferState) - state) <= 2);

    // The last column has nothing to its right, so it keeps filling the edge.
    header->resizeSection(last, 400);
    QCOMPARE(header->length(), table->viewport()->width());

    // Too narrow for the minimum widths: scroll sideways instead of squashing.
    table->setMinimumWidth(0);
    table->setParent(nullptr);
    table->resize(300, 200);
    table->show();
    QCoreApplication::processEvents();
    for (int column = 0; column <= last; ++column) {
        QCOMPARE(header->sectionSize(column), header->minimumSectionSize());
    }
    table->setParent(panel);
}

void UiTests::explorerProtocolOptionsAndRsyncArgs() {
    ExplorerWidget browser(nullptr, QStringLiteral("Test"));
    browser.resize(1000, 700);
    browser.show();
    QCoreApplication::processEvents();

    auto *protocol = browser.findChild<QComboBox *>(QStringLiteral("explorerProtocol"));
    auto *sftpOptions = browser.findChild<QWidget *>(QStringLiteral("explorerSftpOptions"));
    auto *rsyncOptions = browser.findChild<QToolButton *>(QStringLiteral("explorerRsyncOptions"));
    QVERIFY(protocol != nullptr);
    QVERIFY(sftpOptions != nullptr);
    QVERIFY(rsyncOptions != nullptr);
    QVERIFY(rsyncOptions->menu() != nullptr);
    QCOMPARE(rsyncOptions->menu()->actions().size(), 3);
    QCOMPARE(protocol->currentText(), QStringLiteral("SFTP"));
    QVERIFY(!sftpOptions->isHidden());
    QVERIFY(rsyncOptions->isHidden());

    protocol->setCurrentIndex(1);
    QCOMPARE(protocol->currentData().toInt(), static_cast<int>(ExplorerTransferProtocol::Rsync));
    QVERIFY(sftpOptions->isHidden());
    QVERIFY(!rsyncOptions->isHidden());

    auto *archive = browser.findChild<QAction *>(QStringLiteral("explorerRsyncArchive"));
    auto *compress = browser.findChild<QAction *>(QStringLiteral("explorerRsyncCompress"));
    auto *removeExtras = browser.findChild<QAction *>(QStringLiteral("explorerRsyncDelete"));
    QVERIFY(archive != nullptr);
    QVERIFY(compress != nullptr);
    QVERIFY(removeExtras != nullptr);
    QVERIFY(archive->isCheckable());
    QVERIFY(compress->isCheckable());
    QVERIFY(removeExtras->isCheckable());
    QVERIFY(archive->isChecked());
    archive->setChecked(false);
    compress->setChecked(true);
    removeExtras->setChecked(true);
    QVERIFY(!archive->isChecked());
    QVERIFY(compress->isChecked());
    QVERIFY(removeExtras->isChecked());

    protocol->setCurrentIndex(0);
    QVERIFY(!sftpOptions->isHidden());
    QVERIFY(rsyncOptions->isHidden());

    ExplorerConnection connection;
    connection.connection.host = QStringLiteral("example.org");
    connection.connection.port = 2222;
    connection.connection.username = QStringLiteral("alice");
    connection.connection.authType = AuthType::Password;
    connection.password = QStringLiteral("secret");
    const QString ssh = explorerRsyncSshCommand(connection, QStringLiteral("askpass"));
    QVERIFY(ssh.contains(QStringLiteral("-p 2222")));
    QVERIFY(ssh.contains(QStringLiteral("-l 'alice'")));
    QVERIFY(ssh.contains(QStringLiteral("StrictHostKeyChecking=accept-new")));
    QVERIFY(!ssh.contains(QStringLiteral("BatchMode=yes")));

    ExplorerRsyncOptions rsync;
    rsync.archive = true;
    rsync.compress = true;
    rsync.deleteExtras = true;
    const QStringList dirArgs =
        explorerRsyncArguments(connection, true, true, QStringLiteral("/tmp/source"), QStringLiteral("/remote/dest"),
                               rsync, false, ssh);
    QVERIFY(dirArgs.contains(QStringLiteral("--archive")));
    QVERIFY(dirArgs.contains(QStringLiteral("--compress")));
    QVERIFY(dirArgs.contains(QStringLiteral("--delete")));
    QVERIFY(dirArgs.contains(QStringLiteral("--links")));
    QVERIFY(dirArgs.contains(QStringLiteral("--no-human-readable")));
    QCOMPARE(dirArgs.at(dirArgs.size() - 2), QStringLiteral("/tmp/source/"));
    QCOMPARE(dirArgs.last(), QStringLiteral("example.org:/remote/dest/"));

    const QStringList fileArgs =
        explorerRsyncArguments(connection, false, false, QStringLiteral("/tmp/dest"), QStringLiteral("/remote/file"),
                               rsync, true, ssh);
    QVERIFY(!fileArgs.contains(QStringLiteral("--delete")));
    QVERIFY(fileArgs.contains(QStringLiteral("--copy-links")));
    QCOMPARE(fileArgs.at(fileArgs.size() - 2), QStringLiteral("example.org:/remote/file"));
    QCOMPARE(fileArgs.last(), QStringLiteral("/tmp/dest"));
    QVERIFY(explorerRsyncAskpassScript().contains(QStringLiteral("SCAMPI_EXPLORER_PASSWORD")));
}

void UiTests::explorerRsyncProgressFormats_data() {
    QTest::addColumn<QByteArray>("line");
    QTest::addColumn<qint64>("bytes");
    QTest::addColumn<int>("percent");
    QTest::addColumn<QString>("speed");

    const auto row = [](const char *line, const qint64 bytes, const int percent, const char *speed) {
        QTest::newRow(line) << QByteArray(line) << bytes << percent << QString::fromUtf8(speed);
    };
    // Released rsync, with and without digit grouping, in both locale styles.
    row("     12,345,678  45%  512.00kB/s    0:00:10  ", 12345678, 45, "512.0 KB/s");
    row("     12.345.678  45%  512,00kB/s    0:00:10  ", 12345678, 45, "512.0 KB/s");
    row("       12345678  45%   11,20MB/s    0:00:10  ", 12345678, 45, "11.2 MB/s");
    row("         12,345   3%    1.50GB/s    0:00:10  ", 12345, 3, "1.5 GB/s");
    row("         12.345   3%    1,50GB/s    0:00:10  ", 12345, 3, "1.5 GB/s");
    row("      4,732,294 100%    4.41GB/s    0:00:00 (xfr#1062, to-chk=0/1068)", 4732294, 100, "4.4 GB/s");
    row("              0   0%    0.00kB/s    0:00:00  ", 0, 0, "—");
    // Unit letters in any case and size.
    row("  100  1%  2.00KB/s  0:00:01", 100, 1, "2.0 KB/s");
    row("  100  1%  2.00mB/s  0:00:01", 100, 1, "2.0 MB/s");
    row("  100  1%  2.00gb/s  0:00:01", 100, 1, "2.0 GB/s");
    row("  100  1%  2.00TB/s  0:00:01", 100, 1, "2.0 TB/s");
    row("  100  1%  2.00PB/s  0:00:01", 100, 1, "2048.0 TB/s");
    row("  100  1%  2.00MiB/s  0:00:01", 100, 1, "2.0 MB/s");
    row("  100  1%  1.234MB/s  0:00:01", 100, 1, "1.2 MB/s");
    row("  100  1%  1,234.56kB/s  0:00:01", 100, 1, "1.2 MB/s");
    row("  100  1%  1.234,56kB/s  0:00:01", 100, 1, "1.2 MB/s");
    // rsync's development branch: `B` after the count, plain bytes per second.
    row("       12345678B  45%  524288B/s     0:00:10  ", 12345678, 45, "512.0 KB/s");
    // Scaled counts, and a rate that is not a number.
    row("  1.50M  45%  1.00MB/s  0:00:10", 1572864, 45, "1.0 MB/s");
    row("  100  45%  >MAX B/s  0:00:10", 100, 45, "");
}

void UiTests::explorerRsyncProgressFormats() {
    QFETCH(QByteArray, line);
    QFETCH(qint64, bytes);
    QFETCH(int, percent);
    QFETCH(QString, speed);
    const auto progress = explorerTakeRsyncProgress(line);
    QVERIFY(progress.has_value());
    QCOMPARE(progress->bytes, bytes);
    QCOMPARE(progress->percent, percent);
    QCOMPARE(progress->speed.has_value() ? explorerFormatSpeed(*progress->speed) : QString(), speed);
}

void UiTests::explorerRsyncProgressStream() {
    // The first update is readable before the next '\r' arrives.
    QByteArray buffer("\r      1000  10%  100.00kB/s    0:00:09  ");
    auto progress = explorerTakeRsyncProgress(buffer);
    QVERIFY(progress.has_value());
    QCOMPARE(progress->percent, 10);

    // An update split across reads is completed by the next one.
    buffer.append("\r      20");
    progress = explorerTakeRsyncProgress(buffer);
    QVERIFY(progress.has_value());
    QCOMPARE(progress->percent, 10);
    QCOMPARE(buffer, QByteArray("      20"));
    buffer.append("00  20%  200.");
    progress = explorerTakeRsyncProgress(buffer);
    QVERIFY(progress.has_value());
    QCOMPARE(progress->bytes, 2000);
    QVERIFY(!progress->speed.has_value());
    buffer.append("00kB/s    0:00:08  \r      3000  30%  300.00kB/s    0:00:07  \n");
    progress = explorerTakeRsyncProgress(buffer);
    QVERIFY(progress.has_value());
    QCOMPARE(progress->percent, 30);
    QCOMPARE(progress->speed.value_or(0), 300 * 1024);
    QVERIFY(buffer.isEmpty());

    buffer = "skipping non-regular file \"socket\"\n";
    QVERIFY(!explorerTakeRsyncProgress(buffer).has_value());
    QVERIFY(buffer.isEmpty());
}

void UiTests::explorerCacheDirectoryIsLowercase() {
#ifdef Q_OS_WIN
    QSKIP("Windows keeps its own cache layout");
#endif
    const QTemporaryDir cache;
    const ScopedEnv env("XDG_CACHE_HOME", cache.path().toUtf8());
    QCOMPARE(explorerCacheDirectory(QStringLiteral("sftp-open")),
             cache.filePath(QStringLiteral("scampi/sftp-open")));
}

void UiTests::sftpDavServerStreamsAndCancels() {
    QTemporaryDir staging;
    QVERIFY(staging.isValid());
    const auto record = [](const QString &name, const bool isDir, const bool isSymlink) {
        SftpEntryRecord entry;
        entry.name = name;
        entry.path = QStringLiteral("/r/docs/") + name;
        entry.size = isDir ? 0 : 5;
        entry.isDir = isDir;
        entry.isSymlink = isSymlink;
        entry.permissions = isDir ? QStringLiteral("drwxr-xr-x") : QStringLiteral("-rwxr--r--");
        entry.modified = 1700000000;
        return entry;
    };
    // /r/docs holds a file, an empty folder and a link back to itself.
    const SftpDavServer::Lister lister = [record](const QString &path) {
        Result<SftpListing> result;
        result.ok = true;
        if (path == QStringLiteral("/r/docs") || path == QStringLiteral("/r/docs/loop")) {
            result.value.path = QStringLiteral("/r/docs");
            result.value.entries = {record(QStringLiteral("a b.txt"), false, false),
                                    record(QStringLiteral("sub"), true, false),
                                    record(QStringLiteral("loop"), false, true)};
        } else if (path == QStringLiteral("/r/docs/sub")) {
            result.value.path = path;
        } else {
            result.ok = false;
            result.error = QStringLiteral("not a directory");
        }
        return readyListing(result);
    };
    std::shared_ptr<SftpDavDownload> current;
    int downloads = 0;
    int releases = 0;
    const SftpDavServer::Downloader downloader = [&](const QString &remotePath) {
        current = std::make_shared<SftpDavDownload>();
        current->localPath = staging.filePath(QString::number(++downloads) + QFileInfo(remotePath).fileName());
        current->release = [&releases] { ++releases; };
        return current;
    };

    SftpDavServer server(lister, downloader);
    QVERIFY(server.isListening());
    SftpDavEntry docsRoot;
    docsRoot.name = QStringLiteral("docs");
    docsRoot.remotePath = QStringLiteral("/r/docs");
    docsRoot.isDir = true;
    SftpDavEntry fileRoot;
    fileRoot.name = QStringLiteral("f.bin");
    fileRoot.remotePath = QStringLiteral("/r/f.bin");
    fileRoot.size = 10;
    const QList<QUrl> urls = server.registerDrag({docsRoot, fileRoot}, true, QStringLiteral("webdav"));
    QCOMPARE(urls.size(), 2);
    QCOMPARE(urls.at(0).scheme(), QStringLiteral("webdav"));
    QCOMPARE(urls.at(0).host(), QStringLiteral("127.0.0.1"));
    const QByteArray docs = urls.at(0).path(QUrl::FullyEncoded).toLatin1();
    const QByteArray file = urls.at(1).path(QUrl::FullyEncoded).toLatin1();
    QVERIFY(docs.endsWith("/docs/"));
    const quint16 port = server.port();

    const QByteArray options = davExchange(port, "OPTIONS " + docs + " HTTP/1.1\r\nHost: x\r\n\r\n");
    QVERIFY2(options.startsWith("HTTP/1.1 200") && options.contains("DAV: 1"), options.constData());

    const QByteArray listing =
        davExchange(port, "PROPFIND " + docs + " HTTP/1.1\r\nHost: x\r\nDepth: 1\r\nContent-Length: 0\r\n\r\n");
    QVERIFY2(listing.startsWith("HTTP/1.1 207"), listing.constData());
    QVERIFY2(listing.contains("<href>" + docs + "a%20b.txt</href>"), listing.constData());
    QVERIFY(listing.contains("<href>" + docs + "sub/</href>"));
    QVERIFY2(listing.contains("<href>" + docs + "loop/</href>"), "a followed link to a folder is a collection");
    QVERIFY(listing.contains("<getcontentlength>5</getcontentlength>"));
    QVERIFY(listing.contains("<executable>T</executable>"));

    const QByteArray loop = davExchange(
        port, "PROPFIND " + docs + "loop/ HTTP/1.1\r\nHost: x\r\nDepth: 1\r\nContent-Length: 0\r\n\r\n");
    QVERIFY2(loop.startsWith("HTTP/1.1 207"), loop.constData());
    QVERIFY2(loop.count("<response>") == 1, "a symlink cycle lists as an empty folder");

    QVERIFY(davExchange(port, "DELETE " + file + " HTTP/1.1\r\nHost: x\r\n\r\n").startsWith("HTTP/1.1 405"));
    QVERIFY(davExchange(port, "GET /nope/f.bin HTTP/1.1\r\nHost: x\r\n\r\n").startsWith("HTTP/1.1 404"));

    const QByteArray get = "GET " + file + " HTTP/1.1\r\nHost: x\r\n\r\n";
    const auto startGet = [&](QTcpSocket &client) {
        current.reset();
        client.connectToHost(QHostAddress::LocalHost, port);
        if (!client.waitForConnected(3000)) {
            return false;
        }
        client.write(get);
        QElapsedTimer timer;
        timer.start();
        while (current == nullptr && timer.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        return current != nullptr;
    };

    // The file manager gives up mid-body: the transfer is released unfinished.
    {
        QTcpSocket client;
        QVERIFY(startGet(client));
        appendFile(current->localPath, "abcd");
        current->total = 10;
        current->notify();
        QByteArray received;
        QTRY_VERIFY(readInto(client, received).endsWith("\r\n\r\nabcd"));
        QVERIFY2(received.contains("Content-Length: 10"), received.constData());
        client.abort();
        QTRY_COMPARE(releases, 1);
        QVERIFY(!current->finished);
    }

    // Streamed while it grows, complete once the transfer ends.
    {
        QTcpSocket client;
        QVERIFY(startGet(client));
        appendFile(current->localPath, "01234");
        current->total = 10;
        current->notify();
        QByteArray received;
        QTRY_VERIFY(readInto(client, received).endsWith("01234"));
        appendFile(current->localPath, "56789");
        current->finished = true;
        current->ok = true;
        current->notify();
        QTRY_COMPARE(client.state(), QAbstractSocket::UnconnectedState);
        QVERIFY2(readInto(client, received).endsWith("\r\n\r\n0123456789"), received.constData());
        QCOMPARE(releases, 2);
    }

    // A file shorter than announced never ends like a complete body.
    {
        QTcpSocket client;
        QVERIFY(startGet(client));
        appendFile(current->localPath, "0123");
        current->total = 10;
        current->finished = true;
        current->ok = true;
        current->notify();
        QByteArray received;
        QTRY_COMPARE(client.state(), QAbstractSocket::UnconnectedState);
        readInto(client, received);
        QVERIFY2(received.size() - received.indexOf("\r\n\r\n") - 4 < 10, received.constData());
        QCOMPARE(releases, 3);
    }

    // Cancelled in Scampi: this response fails and the whole drag is gone.
    {
        QTcpSocket client;
        QVERIFY(startGet(client));
        current->finished = true;
        current->userCancelled = true;
        current->notify();
        QByteArray received;
        QTRY_COMPARE(client.state(), QAbstractSocket::UnconnectedState);
        QVERIFY2(readInto(client, received).startsWith("HTTP/1.1 410"), received.constData());
    }
    QVERIFY(davExchange(port, "PROPFIND " + docs + " HTTP/1.1\r\nHost: x\r\nDepth: 0\r\nContent-Length: 0\r\n\r\n")
                .startsWith("HTTP/1.1 410"));
}

void UiTests::bitwardenDialogLoadsSavedSettings() {
    SettingsRecord settings;
    settings.bitwardenCloud = false;
    settings.bitwardenUrl = QStringLiteral("https://bw.example.com");
    settings.bitwardenEmail = QStringLiteral("user@example.com");
    BitwardenDialog selfHosted(settings);
    QVERIFY(!selfHosted.cloud());
    QCOMPARE(selfHosted.serverUrl(), QStringLiteral("https://bw.example.com"));
    QCOMPARE(selfHosted.email(), QStringLiteral("user@example.com"));

    settings.bitwardenCloud = true;
    BitwardenDialog cloud(settings);
    QVERIFY(cloud.cloud());
    QCOMPARE(cloud.serverUrl(), QStringLiteral("https://bw.example.com"));
}

void UiTests::bitwardenDialogSyncDoesNotBlock() {
#ifndef Q_OS_UNIX
    QSKIP("the `bw` stub is a shell script");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ScopedEnv dataHome("XDG_DATA_HOME", dir.path().toUtf8());
    ScopedEnv configHome("XDG_CONFIG_HOME", dir.path().toUtf8());
    // A slow `bw` (1.5 s) that then fails. It never prints a session, so the
    // sync stops before anything is written to the keyring.
    const QString bin = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(bin));
    QFile stub(QDir(bin).filePath(QStringLiteral("bw")));
    QVERIFY(stub.open(QIODevice::WriteOnly));
    stub.write("#!/bin/sh\nsleep 1.5\necho 'bw stub fallito' >&2\nexit 1\n");
    stub.close();
    QVERIFY(stub.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    ScopedEnv path("PATH", (bin + QLatin1Char(':') + qEnvironmentVariable("PATH")).toUtf8());

    const Result<QString> init = initBridge(dir.filePath(QStringLiteral("scampi.db")));
    QVERIFY2(init.ok, qPrintable(init.error));

    SettingsRecord settings;
    settings.bitwardenCloud = false;
    settings.bitwardenUrl = QStringLiteral("https://bw.example.invalid");
    settings.bitwardenEmail = QStringLiteral("user@example.com");
    BitwardenDialog dialog(settings);
    auto *password = dialog.findChild<QLineEdit *>(QStringLiteral("bitwardenPassword"));
    auto *sync = dialog.findChild<QPushButton *>(QStringLiteral("bitwardenSyncButton"));
    auto *log = dialog.findChild<QTextEdit *>(QStringLiteral("bitwardenLog"));
    QVERIFY(password != nullptr);
    QVERIFY(sync != nullptr);
    QVERIFY(log != nullptr);
    // The stub on PATH counts as an installed CLI.
    QVERIFY(sync->isEnabled());
    password->setText(QStringLiteral("not-a-secret"));
    QSignalSpy finished(&dialog, &BitwardenDialog::syncFinished);
    QSignalSpy completed(&dialog, &BitwardenDialog::syncCompleted);

    QElapsedTimer timer;
    timer.start();
    sync->click();
    const qint64 click = timer.elapsed();
    QVERIFY2(click < 500, qPrintable(QStringLiteral("sync click took %1 ms").arg(click)));
    // Busy while `bw` runs: a second click cannot start another sync.
    QVERIFY(!sync->isEnabled());
    QVERIFY(log->toPlainText().contains(QStringLiteral("Sincronizzazione…")));
    QVERIFY(finished.isEmpty());

    QTRY_VERIFY_WITH_TIMEOUT(sync->isEnabled(), 10000);
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).toBool(), false);
    QVERIFY(completed.isEmpty());
    QVERIFY2(log->toPlainText().contains(QStringLiteral("Errore: bw stub fallito")),
             qPrintable(log->toPlainText()));
}

void UiTests::menuAndStatusIconsLoad() {
    const QStringList names = {
        QStringLiteral("plus"),        QStringLiteral("folder-plus"),
        QStringLiteral("download"),    QStringLiteral("upload"),
        QStringLiteral("search"),      QStringLiteral("play"),
        QStringLiteral("power"),       QStringLiteral("folder"),
        QStringLiteral("tunnel"),      QStringLiteral("key"),
        QStringLiteral("panel-left"),  QStringLiteral("sun"),
        QStringLiteral("moon"),        QStringLiteral("refresh"),
        QStringLiteral("info"),        QStringLiteral("terminal"),
        QStringLiteral("monitor"),     QStringLiteral("alert-triangle"),
        QStringLiteral("star"),        QStringLiteral("wifi"),
        QStringLiteral("shield"),      QStringLiteral("keyboard"),
        QStringLiteral("clock"),       QStringLiteral("copy"),
        QStringLiteral("pencil"),      QStringLiteral("trash"),
        QStringLiteral("corner-left-up"), QStringLiteral("file-plus"),
        QStringLiteral("link"),        QStringLiteral("lock"),
        QStringLiteral("external-link"),
    };
    for (const QString &name : names) {
        const QPixmap pixmap =
            themedPixmap(name, QStringLiteral("#ffffff"), 16);
        QVERIFY2(!pixmap.isNull(), qPrintable(name));
        const QImage image = pixmap.toImage();
        bool hasInk = false;
        for (int y = 0; y < image.height() && !hasInk; ++y) {
            for (int x = 0; x < image.width(); ++x) {
                if (qAlpha(image.pixel(x, y)) != 0) {
                    hasInk = true;
                    break;
                }
            }
        }
        QVERIFY2(hasInk, qPrintable(name));
    }
}

void UiTests::bridgeMutationsUseInitialisedDatabase() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ScopedEnv dataHome("XDG_DATA_HOME", dir.path().toUtf8());
    ScopedEnv configHome("XDG_CONFIG_HOME", dir.path().toUtf8());
    const QString selected = dir.filePath(QStringLiteral("selected.db"));
    const QString other = dir.filePath(QStringLiteral("other.db"));

    const Result<QString> init = initBridge(selected);
    QVERIFY2(init.ok, qPrintable(init.error));
    QCOMPARE(QFileInfo(init.value).canonicalFilePath(), QFileInfo(selected).canonicalFilePath());
    QCoro::waitFor(exerciseGroupMutations(init.value));
    if (QTest::currentTestFailed()) {
        return;
    }

    // Re-init (as --db does at startup) moves every call to the new file.
    const Result<QString> reinit = initBridge(other);
    QVERIFY2(reinit.ok, qPrintable(reinit.error));
    const Result<Snapshot> otherSnapshot = QCoro::waitFor(bridge::snapshot());
    QVERIFY2(otherSnapshot.ok, qPrintable(otherSnapshot.error));
    QVERIFY(!hasGroup(otherSnapshot.value, QStringLiteral("Server prod")));

    QVERIFY(initBridge(selected).ok);
    const Result<Snapshot> selectedSnapshot = QCoro::waitFor(bridge::snapshot());
    QVERIFY2(selectedSnapshot.ok, qPrintable(selectedSnapshot.error));
    QVERIFY(hasGroup(selectedSnapshot.value, QStringLiteral("Server prod")));
    QVERIFY(selectedSnapshot.value.generation > otherSnapshot.value.generation);
}

void UiTests::mainWindowLoadsSnapshotAsynchronously() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ScopedEnv dataHome("XDG_DATA_HOME", dir.path().toUtf8());
    ScopedEnv configHome("XDG_CONFIG_HOME", dir.path().toUtf8());
    const Result<QString> init = initBridge(dir.filePath(QStringLiteral("scampi.db")));
    QVERIFY2(init.ok, qPrintable(init.error));
    QVERIFY(QCoro::waitFor(bridge::createGroup(QStringLiteral("Server"))).ok);

    MainWindow window;
    QVERIFY(window.databasePath().isEmpty());
    QCoro::waitFor(window.loadSnapshot());
    QCOMPARE(window.databasePath(), init.value);
    QCOMPARE(window.connectionCount(), 0);

    // Fire-and-forget from a slot (the dashboard's refresh button): the
    // snapshot lands later through the event loop.
    QVERIFY(QCoro::waitFor(bridge::saveConnection(QJsonObject{
                                {QStringLiteral("name"), QStringLiteral("Async")},
                                {QStringLiteral("host"), QStringLiteral("10.0.0.1")},
                                {QStringLiteral("port"), 22},
                                {QStringLiteral("username"), QStringLiteral("tester")},
                                {QStringLiteral("auth_type"), QStringLiteral("password")},
                                {QStringLiteral("connection_type"), QStringLiteral("ssh")},
                            }))
                .ok);
    auto *refresh = window.findChild<QToolButton *>(QStringLiteral("refreshButton"));
    QVERIFY(refresh != nullptr);
    refresh->click();
    QTRY_COMPARE(window.connectionCount(), 1);
}

void UiTests::mainWindowNetworkRefreshDoesNotBlock() {
#ifndef Q_OS_LINUX
    QSKIP("network info runs `ip` on Linux only");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ScopedEnv dataHome("XDG_DATA_HOME", dir.path().toUtf8());
    ScopedEnv configHome("XDG_CONFIG_HOME", dir.path().toUtf8());
    // A slow `ip` (1.5 s per call, under the bridge's 2 s timeout) used to stall
    // the constructor and every periodic network refresh on the UI thread.
    const QString bin = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(bin));
    QFile stub(QDir(bin).filePath(QStringLiteral("ip")));
    QVERIFY(stub.open(QIODevice::WriteOnly));
    stub.write("#!/bin/sh\nsleep 1.5\n");
    stub.close();
    QVERIFY(stub.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    ScopedEnv path("PATH", (bin + QLatin1Char(':') + qEnvironmentVariable("PATH")).toUtf8());

    const Result<QString> init = initBridge(dir.filePath(QStringLiteral("scampi.db")));
    QVERIFY2(init.ok, qPrintable(init.error));

    QElapsedTimer timer;
    timer.start();
    MainWindow window;
    const qint64 construction = timer.elapsed();
    QVERIFY2(construction < 1000, qPrintable(QStringLiteral("constructor took %1 ms").arg(construction)));

    auto *refresh = window.findChild<QToolButton *>(QStringLiteral("refreshButton"));
    QVERIFY(refresh != nullptr);
    timer.restart();
    refresh->click();
    const qint64 click = timer.elapsed();
    QVERIFY2(click < 500, qPrintable(QStringLiteral("refresh took %1 ms").arg(click)));
}

void UiTests::mainWindowMenuActionsHaveIcons() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ScopedEnv dataHome("XDG_DATA_HOME", dir.path().toUtf8());
    ScopedEnv configHome("XDG_CONFIG_HOME", dir.path().toUtf8());

    QApplication::setStyle(QStringLiteral("Fusion"));
    QVERIFY(initBridge(dir.filePath(QStringLiteral("scampi.db"))).ok);
    MainWindow window;
    const auto actions = window.findChildren<QAction *>();
    const QStringList expected = {
        QStringLiteral("Nuova connessione"),
        QStringLiteral("Nuovo gruppo"),
        QStringLiteral("Connetti"),
        QStringLiteral("Disconnetti"),
        QStringLiteral("Apri Explorer"),
        QStringLiteral("Gestione tunnel"),
        QStringLiteral("Chiavi SSH…"),
        QStringLiteral("Mostra/nascondi barra laterale"),
        QStringLiteral("Tema"),
        QStringLiteral("Terminale"),
        QStringLiteral("Sincronizza Bitwarden…"),
        QStringLiteral("Informazioni su Scampi"),
    };
    for (const QString &text : expected) {
        QAction *found = nullptr;
        for (QAction *action : actions) {
            QString label = action->text();
            label.remove(QLatin1Char('&'));
            if (label == text) {
                found = action;
                break;
            }
        }
        QVERIFY2(found != nullptr, qPrintable(text));
        QVERIFY2(!found->icon().isNull(), qPrintable(text));
    }
    QMenu *fileMenu = nullptr;
    for (QAction *menuAction : window.menuBar()->actions()) {
        QString label = menuAction->text();
        label.remove(QLatin1Char('&'));
        if (label == QStringLiteral("File") && menuAction->menu() != nullptr) {
            fileMenu = menuAction->menu();
            break;
        }
    }
    QVERIFY(fileMenu != nullptr);
    fileMenu->ensurePolished();
    fileMenu->adjustSize();
    const QPixmap withIcons = fileMenu->grab();
    QAction *newConnection = nullptr;
    for (QAction *action : fileMenu->actions()) {
        QString label = action->text();
        label.remove(QLatin1Char('&'));
        if (label == QStringLiteral("Nuova connessione")) {
            newConnection = action;
            break;
        }
    }
    QVERIFY(newConnection != nullptr);
    const QIcon savedIcon = newConnection->icon();
    newConnection->setIcon(QIcon());
    const QPixmap withoutIcon = fileMenu->grab();
    newConnection->setIcon(savedIcon);
    QVERIFY2(withIcons.toImage() != withoutIcon.toImage(),
             "menu icon was not painted");

    QVERIFY(window.findChild<QPushButton *>(QStringLiteral("themeButton")) != nullptr);
    QVERIFY(window.findChild<QPushButton *>(
                QStringLiteral("tailscaleMenuButton")) != nullptr);
}

void UiTests::terminalStartsDisconnected() {
    ConnectionRecord connection = makeConnection(42, QStringLiteral("shell"),
                                                 QStringLiteral("ssh"));
    JumpHostRecord jump;
    TerminalWidget terminal(connection, {}, {}, jump, mochaPalette());
    QCOMPARE(terminal.connectionId(), 42);
    QVERIFY(!terminal.isConnected());
    QCOMPARE(terminal.sessionStartedAt(), 0);
    QVERIFY(terminal.sshHandle() == nullptr);

    TerminalTab tab(connection, {}, {}, jump, mochaPalette());
    QCOMPARE(tab.connectionId(), 42);
    QVERIFY(!tab.isConnected());
    QCOMPARE(tab.sessionStartedAt(), 0);
    QVERIFY(tab.sshHandle() == nullptr);
}

void UiTests::terminalReportsUnreachableTransport() {
    // Nothing listens on port 1: the transport fails and the widget must tell
    // the window to paint the badge red (auth/host-key failures must not).
    ConnectionRecord connection = makeConnection(44, QStringLiteral("refused"),
                                                 QStringLiteral("ssh"));
    connection.host = QStringLiteral("127.0.0.1");
    connection.port = 1;
    TerminalWidget terminal(connection, QStringLiteral("secret"), {}, {}, mochaPalette());
    QSignalSpy unreachable(&terminal, &TerminalWidget::connectionUnreachable);
    QSignalSpy failed(&terminal, &TerminalWidget::connectionFailed);
    terminal.start();
    QTRY_VERIFY_WITH_TIMEOUT(!failed.isEmpty(), 5000);
    QCOMPARE(unreachable.count(), 1);
    QCOMPARE(unreachable.first().first().toLongLong(), 44);
}

void UiTests::terminalFailureHintRetriesAndCloses() {
    ConnectionRecord connection = makeConnection(45, QStringLiteral("refused"), QStringLiteral("ssh"));
    connection.host = QStringLiteral("127.0.0.1");
    connection.port = 1;
    QWidget window;
    auto *layout = new QVBoxLayout(&window);
    auto *terminal = new TerminalWidget(connection, QStringLiteral("secret"), {}, {}, mochaPalette(), &window);
    layout->addWidget(terminal);
    window.resize(400, 300);
    window.show();
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    terminal->setFocus();
    QTRY_VERIFY(terminal->hasFocus());

    QSignalSpy failed(terminal, &TerminalWidget::connectionFailed);
    QSignalSpy closed(terminal, &TerminalWidget::closeRequested);
    terminal->start();
    QTRY_VERIFY_WITH_TIMEOUT(!failed.isEmpty(), 5000);

    QTest::keyClick(terminal, Qt::Key_Return);
    QCOMPARE(closed.count(), 1);

    const int attempts = failed.count();
    QTest::keyClick(terminal, Qt::Key_R);
    QTRY_VERIFY_WITH_TIMEOUT(failed.count() > attempts, 5000);
}

void UiTests::terminalKeepsTabForTheShell() {
    ConnectionRecord connection = makeConnection(43, QStringLiteral("shell"),
                                                 QStringLiteral("ssh"));
    QWidget window;
    auto *layout = new QVBoxLayout(&window);
    auto *terminal = new TerminalWidget(connection, {}, {}, {}, mochaPalette(), &window);
    auto *other = new QLineEdit(&window);
    layout->addWidget(terminal);
    layout->addWidget(other);
    window.show();
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    terminal->setFocus();
    QTRY_VERIFY(terminal->hasFocus());

    QTest::keyClick(terminal, Qt::Key_Tab);
    QVERIFY(terminal->hasFocus());
    QTest::keyClick(terminal, Qt::Key_Backtab, Qt::ShiftModifier);
    QVERIFY(terminal->hasFocus());
}

void UiTests::toastSitsAboveStatusBarOnOneLine() {
    QMainWindow window;
    window.setCentralWidget(new QWidget(&window));
    window.statusBar()->showMessage(QStringLiteral("Pronto"));
    window.resize(900, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    Toast *toast = Toast::showOn(&window, QStringLiteral("Tailscale attivato."),
                                 ToastKind::Success, mochaPalette());
    const int line = QFontMetrics(toast->font()).height();
    QCOMPARE(toast->height(), 20 + line);
    QCOMPARE(toast->accent(), QColor(mochaPalette().green));
    QVERIFY(toast->geometry().bottom() < window.statusBar()->geometry().top());
    QVERIFY(toast->geometry().right() < window.width());

    window.resize(700, 500);
    QTRY_VERIFY(toast->geometry().bottom() < window.statusBar()->geometry().top());
    QVERIFY(toast->geometry().right() < window.width());

    Toast *replacement = Toast::showOn(&window, QString(80, QLatin1Char('x')),
                                       ToastKind::Error, mochaPalette());
    QCOMPARE(replacement->height(), 20 + 2 * line);
    QCOMPARE(replacement->width(), 420);
    QTRY_VERIFY(window.findChildren<Toast *>(Qt::FindDirectChildrenOnly).size() == 1);

    // Tailscale down → grey like the stopped pill, failure → red.
    const Palette &palette = mochaPalette();
    QCOMPARE(replacement->accent(), QColor(palette.red));
    Toast *off = Toast::showOn(&window, QStringLiteral("Tailscale disattivato."),
                               ToastKind::Inactive, palette);
    QCOMPARE(off->accent(), QColor(palette.overlay0));
}

void UiTests::crashDialogShowsReportAndCopies() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("scampi-crash.log"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray report =
        "Scampi crash report\n"
        "Kind: Fatal signal\n"
        "Signal: SIGSEGV (11)\n"
        "\nBacktrace:\n"
        "#0 0x1234\n";
    QCOMPARE(file.write(report), report.size());
    file.close();

    CrashDialog dialog(path, {QStringLiteral("--db"), QStringLiteral("x.db")},
                       mochaPalette());
    auto *details = dialog.findChild<QPlainTextEdit *>(
        QStringLiteral("crashDetails"));
    QVERIFY(details != nullptr);
    QCOMPARE(details->toPlainText(), QString::fromUtf8(report));

    auto *summary =
        dialog.findChild<QLabel *>(QStringLiteral("crashSummary"));
    QVERIFY(summary != nullptr);
    QCOMPARE(summary->text(), QStringLiteral("Segnale: SIGSEGV (11)"));

    auto *copy =
        dialog.findChild<QPushButton *>(QStringLiteral("crashCopyButton"));
    QVERIFY(copy != nullptr);
    QTest::mouseClick(copy, Qt::LeftButton);
    QCOMPARE(QGuiApplication::clipboard()->text(), QString::fromUtf8(report));
    QVERIFY(!dialog.restartRequested());

    // An explicit error (qFatal / uncaught exception) wins over the signal.
    QFile errorFile(dir.filePath(QStringLiteral("error.log")));
    QVERIFY(errorFile.open(QIODevice::WriteOnly));
    errorFile.write("Error: qFatal: impostazioni non valide\n"
                    "Signal: SIGABRT (6)\n");
    errorFile.close();
    CrashDialog errorDialog(errorFile.fileName(), {}, mochaPalette());
    auto *errorSummary =
        errorDialog.findChild<QLabel *>(QStringLiteral("crashSummary"));
    QVERIFY(errorSummary != nullptr);
    QCOMPARE(errorSummary->text(),
             QStringLiteral("qFatal: impostazioni non valide"));
}

void UiTests::themePalettesAreDistinct() {
    QVERIFY(darkPalette().base != lightPalette().base);
    QVERIFY(mochaPalette().base != darkPalette().base);
    QCOMPARE(themeId(themeFromId(QStringLiteral("catppuccin-latte"))),
             QStringLiteral("catppuccin-latte"));
    QVERIFY(themeIsLight(UiTheme::Light));
    QVERIFY(!themeIsLight(UiTheme::CatppuccinMocha));
}

void UiTests::terminalSchemeRegistryLoads() {
    const QVector<TerminalScheme> &schemes = terminalSchemes();
    QVERIFY2(schemes.size() > 500, "bundled color schemes are missing");
    for (int i = 1; i < schemes.size(); ++i) {
        QVERIFY(schemes.at(i - 1).name.compare(schemes.at(i).name,
                                               Qt::CaseInsensitive) <= 0);
    }
    const TerminalScheme *tokyo = findTerminalScheme(QStringLiteral("Tokyo Night"));
    QVERIFY(tokyo != nullptr);
    QVERIFY(tokyo->background != tokyo->foreground);
    QVERIFY(tokyo->ansi[0] != tokyo->ansi[9]);
    QVERIFY(findTerminalScheme(QStringLiteral("no such scheme")) == nullptr);
}

void UiTests::terminalSchemeDialogSelectsCurrent() {
    TerminalSchemeDialog dialog(mochaPalette(), QStringLiteral("Tokyo Night"));
    QCOMPARE(dialog.selectedScheme(), QStringLiteral("Tokyo Night"));
}

void UiTests::bundledNerdFontCoversIcons() {
    const int id = QFontDatabase::addApplicationFont(
        QStringLiteral(":/resources/fonts/JetBrainsMonoNerdFontMono-Regular.ttf"));
    QVERIFY2(id >= 0, "bundled Nerd Font Mono is missing from the resources");
    const QStringList families = QFontDatabase::applicationFontFamilies(id);
    QVERIFY(families.contains(QStringLiteral("JetBrainsMono Nerd Font Mono")));
    QFont font(families.first());
    font.setPointSize(11);
    const QRawFont raw = QRawFont::fromFont(font);
    QVERIFY(raw.supportsCharacter(uint(0xE0B0)));
    QVERIFY(raw.supportsCharacter(uint(0xF015)));
    QVERIFY(raw.supportsCharacter(uint(0xF0001)));
}

QTEST_MAIN(UiTests)
#include "ui_tests.moc"
