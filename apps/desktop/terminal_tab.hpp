#pragma once

#include <QCoro/QCoroTask>

#include "rust_bridge.hpp"
#include "terminal_widget.hpp"
#include "theme.hpp"

class QTimer;
class TerminalInfoBar;
class TerminalStatsBar;

struct RemoteResult {
    QString output;
    QString error;
};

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
    // See TerminalWidget::setTmuxRequested.
    void setTmuxRequested(bool requested) const;
    [[nodiscard]] bool tmuxRequested() const;
    [[nodiscard]] ScampiSsh *sshHandle() const;
    [[nodiscard]] ConnectionRecord connectionRecord() const;
    [[nodiscard]] QString password() const;
    [[nodiscard]] QString passphrase() const;
    [[nodiscard]] JumpHostRecord jumpHost() const;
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
    void closeRequested();
    void connectionStateChanged(bool connected);
    void connectionFailed(qint64 id, const QString &message);
    void connectionUnreachable(qint64 id);
    void notification(const QString &message, bool error);
    void passphraseRequired(qint64 id, const QString &keyPath, bool jumpHost);

private:
    void startPolling();
    void stopPolling() const;
    QCoro::Task<> fetchStats();
    QCoro::Task<> fetchUsers();
    QCoro::Task<> fetchOs();
    // Runs `command` through the async bridge; error is empty on success.
    QCoro::Task<RemoteResult> runRemote(QString command);

    TerminalWidget *m_terminal = nullptr;
    TerminalInfoBar *m_infoBar = nullptr;
    TerminalStatsBar *m_statsBar = nullptr;
    QTimer *m_statsTimer = nullptr;
    QTimer *m_usersTimer = nullptr;
    Palette m_palette;
    bool m_statsFetching = false;
    ScampiSsh *m_parentSession = nullptr;
    bool m_childShell = false;
    qint64 m_netPrevRx = -1;
    qint64 m_netPrevTx = -1;
};
