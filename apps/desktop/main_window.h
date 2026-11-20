#pragma once

#include <QCoroTask>
#include <QMainWindow>
#include <QSet>
#include <QString>

#include "rust_bridge.h"
#include "theme.h"
#include "toast.h"

class QAction;
class QActionGroup;
class QLabel;
class QProcess;
class QPushButton;
class QSplitter;
class QTabWidget;
class QTimer;
class ConnectionListWidget;
class DashboardWidget;
class TerminalTab;
template <typename T> class QFutureWatcher;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    // Reads the snapshot on the Rust runtime and shows it unless a newer one
    // is already shown.
    QCoro::Task<> loadSnapshot();
    [[nodiscard]] int connectionCount() const;
    [[nodiscard]] QString databasePath() const;
    [[nodiscard]] bool isLightTheme() const;

private:
    void setupUi();
    // Shows `snapshot` unless its generation is older than the shown one.
    void applySnapshot(Snapshot snapshot);
    void setupMenus();
    void setupStatusBar();
    void applyTheme();
    void setThemeId(UiTheme theme);
    void toggleLightDark();
    void chooseTerminalFont();
    void chooseTerminalScheme();
    void applyTerminalColors() const;
    void syncColorActions() const;
    void openConnection(qint64 id, bool restoring = false);
    void promptForPassphrase(const TerminalTab *terminal, const QString &keyPath, bool jumpHost);
    void connectSelected();
    void disconnectCurrent();
    void closeTab(int index);
    void toggleSidebar(bool visible) const;
    void openRdpConnection(qint64 id);
    void selectConnection(qint64 id);
    void updateStatusFor(qint64 id);
    void updateSessionStatus() const;
    void updateTailscaleButton();
    void applyMenuIcons() const;
    [[nodiscard]] const ConnectionRecord *findConnection(qint64 id) const;
    QCoro::Task<> newConnection();
    QCoro::Task<> editConnection(qint64 id);
    void openSftp(qint64 id);
    bool connectionCredentials(const ConnectionRecord &connection, QString *password, JumpHostRecord *jump,
                               QString *passphrase);
    bool promoteSftpOnlySession(qint64 id);
    // `directory` marks a child shell: its title gets the remote path.
    void addTerminalTab(TerminalTab *terminal, const ConnectionRecord &connection, const QString &directory = {});
    void attachTerminalHandlers(TerminalTab *terminal, qint64 id);
    void attachChildTerminalHandlers(TerminalTab *terminal, qint64 id);
    void attachSftpSessionHandlers(TerminalTab *terminal, qint64 id, const QString &name, bool openBrowserOnConnect);
    // SFTP browsers and live child terminals keep a session's owner alive.
    bool hasSessionDependents(const ScampiSsh *session) const;
    bool demoteTerminalToSftp(TerminalTab *terminal);
    void showSftpTab(ScampiSsh *session, const QString &name);
    void openRemoteTerminal(ScampiSsh *session, const QString &remotePath);
    void closeSftpOnlySession(TerminalTab *terminal);
    void closeUnusedSftpOwner(ScampiSsh *session);
    [[nodiscard]] bool hasConnectedSession(qint64 id) const;
    void openTunnelDialog();
    void openBitwardenDialog();
    void syncBitwardenInBackground();
    void openKeyManager();
    void openCommandPalette();
    void openAllReachable();
    void showToast(const QString &message, ToastKind kind = ToastKind::Info);
    QCoro::Task<> dismissError(qint64 id);
    // Stores (or clears, when empty) the connection's last error and shows
    // the snapshot that comes back; true when the row was updated.
    QCoro::Task<bool> recordLastError(qint64 id, QString message);
    void toggleTailscale();
    // The session's owner is going away: close its SFTP browsers and detach
    // its child terminals (their shells end with the connection).
    void endSessionDependents(const ScampiSsh *session) const;
    QCoro::Task<> deleteConnection(qint64 id);
    QCoro::Task<> duplicateConnection(qint64 id);
    QCoro::Task<> setConnectionPinned(qint64 id, bool pinned);
    QCoro::Task<> moveConnectionToGroup(qint64 id, qint64 groupId);
    QCoro::Task<> newGroup();
    QCoro::Task<> renameGroup(qint64 id);
    QCoro::Task<> deleteGroup(qint64 id);
    QCoro::Task<> importJsonFile();
    QCoro::Task<> exportJsonFile();
    void closeTabsForConnection(qint64 id);
    QCoro::Task<> restoreLastSession();
    // Waits for the write: called while the window closes.
    void saveLastSession() const;
    [[nodiscard]] int activeSessionCount() const;
    void pollReachability();
    void refreshReachability();
    void syncDashboardReachability() const;
    // Starts a networkInfo() fetch on a worker thread; while one runs, at most one
    // more is queued. `ip`/`tailscale` can stall for seconds: never on the UI thread.
    void refreshNetwork();
    void applyNetworkInfo(const NetworkInfoRecord &info);
    void refreshDashboardSessions() const;

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    ConnectionListWidget *m_sidebar = nullptr;
    QTabWidget *m_tabs = nullptr;
    // SFTP-only connections have no terminal tab: the hidden TerminalTab keeps
    // the SSH session alive and is owned by its SFTP browser tabs and the child
    // terminals (TerminalTab::startShell) running on its connection.
    QHash<qint64, TerminalTab *> m_sftpConnecting;
    QHash<ScampiSsh *, TerminalTab *> m_sftpOnlySessions;
    QSplitter *m_splitter = nullptr;
    DashboardWidget *m_dashboard = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_sessionLabel = nullptr;
    QPushButton *m_themeButton = nullptr;
    QPushButton *m_tailscaleButton = nullptr;
    UiTheme m_theme = UiTheme::Dark;
    QActionGroup *m_themeActions = nullptr;
    QAction *m_standardColorsAction = nullptr;
    QAction *m_themeColorsAction = nullptr;
    QAction *m_schemeColorsAction = nullptr;
    Snapshot m_snapshot;
    bool m_snapshotLoaded = false;
    int m_snapshotLoads = 0;
    SettingsRecord m_settings;
    QString m_databasePath;
    QAction *m_refreshAction = nullptr;
    QAction *m_newConnectionAction = nullptr;
    QAction *m_newGroupAction = nullptr;
    QAction *m_importJsonAction = nullptr;
    QAction *m_exportJsonAction = nullptr;
    // Connections and groups with a mutation in flight: a second request for
    // the same row is ignored until the first one lands.
    QSet<qint64> m_busyConnections;
    QSet<qint64> m_busyGroups;
    Palette m_palette;
    ScampiReachability *m_reachability = nullptr;
    QTimer *m_reachabilityTimer = nullptr;
    QTimer *m_networkTimer = nullptr;
    QTimer *m_networkDebounce = nullptr;
    QProcess *m_networkMonitor = nullptr;
    QSet<qint64> m_pendingReachability;
    QTimer *m_sessionTimer = nullptr;
    bool m_tailscaleBusy = false;
    bool m_bitwardenSyncRunning = false;
    bool m_bitwardenSyncPending = false;
    NetworkInfoRecord m_network;
    QFutureWatcher<NetworkInfoRecord> *m_networkWatcher = nullptr;
    bool m_networkFetching = false;
    bool m_networkRefreshQueued = false;
    bool m_networkInitialized = false;
    QHash<QAction *, QString> m_menuIcons;
};
