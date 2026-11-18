#pragma once

#include <QHash>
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

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const QString &databasePath = {}, QWidget *parent = nullptr);
    ~MainWindow() override;

    void loadSnapshot();
    int connectionCount() const;
    QString databasePath() const;
    bool isLightTheme() const;

private:
    void setupUi();
    void setupMenus();
    void setupStatusBar();
    void applyTheme();
    void setThemeId(UiTheme theme);
    void toggleLightDark();
    void chooseTerminalFont();
    void chooseTerminalScheme();
    void applyTerminalColors();
    void syncColorActions();
    void openConnection(qint64 id, bool restoring = false);
    void promptForPassphrase(TerminalTab *terminal, const QString &keyPath,
                             bool jumpHost);
    void connectSelected();
    void disconnectCurrent();
    void closeTab(int index);
    void toggleSidebar(bool visible);
    void openRdpConnection(qint64 id);
    void selectConnection(qint64 id);
    void updateStatusFor(qint64 id);
    void updateSessionStatus();
    void updateTailscaleButton();
    void applyMenuIcons();
    const ConnectionRecord *findConnection(qint64 id) const;
    void newConnection();
    void editConnection(qint64 id);
    void openSftp(qint64 id);
    bool connectionCredentials(const ConnectionRecord &connection,
                               QString *password, JumpHostRecord *jump,
                               QString *passphrase);
    bool promoteSftpOnlySession(qint64 id);
    void addTerminalTab(TerminalTab *terminal,
                        const ConnectionRecord &connection);
    void attachTerminalHandlers(TerminalTab *terminal, qint64 id);
    void attachSftpSessionHandlers(TerminalTab *terminal, qint64 id,
                                   const QString &name,
                                   bool openBrowserOnConnect);
    bool hasSftpBrowser(ScampiSsh *session) const;
    bool demoteTerminalToSftp(TerminalTab *terminal);
    void showSftpTab(ScampiSsh *session, const QString &name);
    void closeSftpOnlySession(TerminalTab *terminal);
    bool hasConnectedSession(qint64 id) const;
    void openTunnelDialog();
    void openBitwardenDialog();
    void syncBitwardenInBackground();
    void openKeyManager();
    void openCommandPalette();
    void openAllReachable();
    void showToast(const QString &message, ToastKind kind = ToastKind::Info);
    void dismissError(qint64 id);
    void toggleTailscale();
    void closeSftpForSession(ScampiSsh *session);
    void deleteConnection(qint64 id);
    void duplicateConnection(qint64 id);
    void setConnectionPinned(qint64 id, bool pinned);
    void moveConnectionToGroup(qint64 id, qint64 groupId);
    void newGroup();
    void renameGroup(qint64 id);
    void deleteGroup(qint64 id);
    void closeTabsForConnection(qint64 id);
    void restoreLastSession();
    void saveLastSession();
    int activeSessionCount() const;
    void pollReachability();
    void refreshReachability();
    void syncDashboardReachability();
    void refreshNetwork();
    void refreshDashboardSessions();

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    ConnectionListWidget *m_sidebar = nullptr;
    QTabWidget *m_tabs = nullptr;
    // SFTP-only connections have no terminal tab: the hidden TerminalTab keeps
    // the SSH session alive and is owned by its SFTP browser tabs.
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
    SettingsRecord m_settings;
    QString m_databasePath;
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
    QHash<QAction *, QString> m_menuIcons;
};
