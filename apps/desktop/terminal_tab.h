#pragma once

#include <functional>

#include "rust_bridge.h"
#include "terminal_widget.h"
#include "theme.h"

class QFutureWatcherBase;
class QTimer;
class TerminalInfoBar;
class TerminalStatsBar;

class TerminalTab : public QWidget {
    Q_OBJECT

public:
    TerminalTab(const ConnectionRecord &connection, const QString &password, const QString &passphrase,
                const JumpHostRecord &jump, const Palette &palette, QWidget *parent = nullptr);
    ~TerminalTab() override;

    void start() const;
    // Starts a child shell on `parent`'s authenticated connection instead of
    // connecting with start(); the tab owns the child handle.
    void startShell(ScampiSsh *parent, const QString &directory);
    void retryWithPassphrase(const QString &passphrase, bool jumpHost) const;
    void cancelPassphrasePrompt() const;
    [[nodiscard]] qint64 connectionId() const;
    [[nodiscard]] bool isConnected() const;
    [[nodiscard]] qint64 sessionStartedAt() const;
    [[nodiscard]] bool usesTmux() const;
    [[nodiscard]] ScampiSsh *sshHandle() const;
    // True for tabs started with startShell().
    [[nodiscard]] bool isChildShell() const;
    // Handle of the connection a child shell runs on; null for regular tabs
    // and once the owner detaches it (the parent handle is about to be freed).
    [[nodiscard]] ScampiSsh *parentSession() const;
    void detachParentSession();
    // Group shown in the info bar as "group  /  name  (host)".
    void setConnectionGroup(const QString &group) const;
    void setTerminalOptions(const TerminalOptions &options) const;
    void setTerminalFont(const QFont &font) const;
    void setColorSource(TerminalColorSource source, const QString &scheme = {}) const;
    void applyPalette(const Palette &palette);

signals:
    void sessionEnded(const QString &reason);
    void connectionStateChanged(bool connected);
    void connectionFailed(qint64 id, const QString &message);
    void notification(const QString &message, bool error);
    void passphraseRequired(qint64 id, const QString &keyPath, bool jumpHost);

private:
    void startPolling();
    void stopPolling() const;
    void fetchStats();
    void fetchUsers();
    void fetchOs();
    // Runs `command` through sshExec off the UI thread; `done` gets the
    // output and whether the call succeeded. False when there is no session.
    bool runRemote(const QString &command, std::function<void(const QString &, bool)> done);

    TerminalWidget *m_terminal = nullptr;
    TerminalInfoBar *m_infoBar = nullptr;
    TerminalStatsBar *m_statsBar = nullptr;
    QTimer *m_statsTimer = nullptr;
    QTimer *m_usersTimer = nullptr;
    QVector<QFutureWatcherBase *> m_watchers;
    Palette m_palette;
    bool m_statsFetching = false;
    ScampiSsh *m_parentSession = nullptr;
    bool m_childShell = false;
    qint64 m_netPrevRx = -1;
    qint64 m_netPrevTx = -1;
};
