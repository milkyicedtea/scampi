#pragma once

#include <QCoroTask>
#include <QMainWindow>
#include <QSet>
#include <QString>

#include <memory>
#include <optional>

#include "rust_bridge.hpp"
#include "theme.hpp"
#include "toast.hpp"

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
    // Opens a terminal (or the RDP session) after the keyring lookups and any
    // credential prompt; a second request for the same connection is ignored
    // while one is in flight. `tmux` overrides the tmux setting for this
    // terminal only.
    QCoro::Task<> openConnection(qint64 id, bool restoring = false, std::optional<bool> tmux = std::nullopt);
    // The SSH layer asked for a key passphrase: prompts, retries, then stores
    // (or forgets) it in the keyring in the background.
    void promptForPassphrase(TerminalTab *terminal, const QString &keyPath, bool jumpHost);
    QCoro::Task<> rememberPassphrase(QString keyPath, QString passphrase, bool save);
    void connectSelected();
    void disconnectCurrent();
    void closeTab(int index);
    void toggleSidebar(bool visible) const;
    QCoro::Task<> openRdpConnection(qint64 id);
    void selectConnection(qint64 id);
    void updateStatusFor(qint64 id);
    void updateSessionStatus() const;
    void updateTailscaleButton();
    void applyMenuIcons() const;
    [[nodiscard]] const ConnectionRecord *findConnection(qint64 id) const;
    QCoro::Task<> newConnection();
    QCoro::Task<> editConnection(qint64 id);
    QCoro::Task<> openSftp(qint64 id);
    struct Credentials {
        QString password;
        JumpHostRecord jump;
        QString passphrase;
    };
    // Keyring → password prompt (stored in the background) → jump host
    // credentials → stored key passphrases. nullopt: the user cancelled or the
    // window went away.
    QCoro::Task<std::optional<Credentials>> connectionCredentials(ConnectionRecord connection);
    // Stored password, else a prompt; nullopt when cancelled or empty.
    QCoro::Task<std::optional<QString>> askPassword(qint64 id, QString title, QString label);
    // Stored passphrase of `keyPath`, empty when none (or unreadable).
    QCoro::Task<QString> storedPassphraseValue(QString keyPath);
    // Stores a prompted password in the background; toast on failure.
    QCoro::Task<> rememberPassword(qint64 id, QString password);
    // Only a hidden session started with the same tmux choice is promoted.
    bool promoteSftpOnlySession(qint64 id, bool tmux);
    // `directory` marks a child shell: its title gets the remote path.
    void addTerminalTab(TerminalTab *terminal, const ConnectionRecord &connection, const QString &directory = {});
    void attachTerminalHandlers(TerminalTab *terminal, qint64 id);
    void attachChildTerminalHandlers(TerminalTab *terminal, qint64 id);
    void attachSftpSessionHandlers(TerminalTab *terminal, qint64 id, const QString &name, bool openBrowserOnConnect);
    // SFTP browsers and live child terminals keep a session's owner alive.
    bool hasSessionDependents(const ScampiSsh *session) const;
    bool demoteTerminalToSftp(TerminalTab *terminal);
    void showSftpTab(ScampiSsh *session, const QString &name, const TerminalTab *owner);
    void openRemoteTerminal(ScampiSsh *session, const QString &remotePath);
    void closeSftpOnlySession(TerminalTab *terminal);
    void closeUnusedSftpOwner(ScampiSsh *session);
    [[nodiscard]] bool hasConnectedSession(qint64 id) const;
    void openTunnelDialog();
    void openBitwardenDialog();
    // Single flight: a request while a sync runs queues one more round.
    QCoro::Task<> syncBitwardenInBackground();
    void openKeyManager();
    void openCommandPalette();
    QCoro::Task<> openAllReachable();
    QCoro::Task<> importXpipe();
    // Saves the connected session's host key as the reachability fingerprint.
    QCoro::Task<> storeHostFingerprint(const ScampiSsh *session, qint64 id);
    // Queues a settings patch: patches are written one at a time, in order,
    // merged while one is in flight; a failure shows a toast.
    void persistSettings(const QJsonObject &patch);
    QCoro::Task<> flushSettings();
    void showToast(const QString &message, ToastKind kind = ToastKind::Info);
    QCoro::Task<> dismissError(qint64 id);
    // Stores (or clears, when empty) the connection's last error and shows
    // the snapshot that comes back; true when the row was updated.
    QCoro::Task<bool> recordLastError(qint64 id, QString message);
    QCoro::Task<> toggleTailscale();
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
    // Feeds the sidebar's reachability map directly: a failed attempt is
    // fresher information than the last background round.
    void markConnectionReachability(qint64 id, Reachability status);
    // Runs networkInfo() on the shared runtime; while one runs, at most one
    // more is queued. `ip`/`tailscale` can stall for seconds.
    QCoro::Task<> refreshNetwork();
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
    QAction *m_importXpipeAction = nullptr;
    // Connections and groups with a mutation in flight: a second request for
    // the same row is ignored until the first one lands.
    QSet<qint64> m_busyConnections;
    QSet<qint64> m_busyGroups;
    // Connections whose credentials are being collected (connect, SFTP, RDP).
    QSet<qint64> m_openingConnections;
    // Settings patches waiting for the one in flight; see persistSettings.
    QJsonObject m_settingsPatch;
    // The write in flight, shared with flushSettings' frame so closeEvent can
    // wait for it; null when none runs.
    std::shared_ptr<BridgeRequest<bool>> m_settingsWrite;
    bool m_settingsSaving = false;
    Palette m_palette;
    ScampiReachability *m_reachability = nullptr;
    QTimer *m_networkTimer = nullptr;
    QTimer *m_networkDebounce = nullptr;
    QProcess *m_networkMonitor = nullptr;
    QSet<qint64> m_pendingReachability;
    QTimer *m_sessionTimer = nullptr;
    bool m_tailscaleBusy = false;
    bool m_bitwardenSyncRunning = false;
    bool m_bitwardenSyncPending = false;
    NetworkInfoRecord m_network;
    bool m_networkFetching = false;
    bool m_networkRefreshQueued = false;
    bool m_networkInitialized = false;
    QHash<QAction *, QString> m_menuIcons;
};
