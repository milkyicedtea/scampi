#pragma once

#include <QElapsedTimer>
#include <QWidget>

#include "rust_bridge.h"
#include "theme.h"

class QFrame;
class QFutureWatcherBase;
class QLabel;
class QTimer;
class QWidget;
class TerminalWidget;

class TerminalTab : public QWidget {
    Q_OBJECT

public:
    TerminalTab(const ConnectionRecord &connection, const QString &password,
                const QString &passphrase, const JumpHostRecord &jump,
                const Palette &palette, QWidget *parent = nullptr);
    ~TerminalTab() override;

    void start();
    qint64 connectionId() const;
    bool isConnected() const;
    qint64 sessionStartedAt() const;
    ScampiSsh *sshHandle() const;

signals:
    void sessionEnded(const QString &reason);
    void connectionStateChanged(bool connected);
    void connectionFailed(qint64 id, const QString &message);
    void notification(const QString &message, bool error);

private:
    void pollStats();
    void resetStats();
    void applyPalette(const Palette &palette);

    TerminalWidget *m_terminal = nullptr;
    QFrame *m_infoBar = nullptr;
    QLabel *m_infoLabel = nullptr;
    QWidget *m_statsBar = nullptr;
    QTimer *m_statsTimer = nullptr;
    QFutureWatcherBase *m_statsWatcher = nullptr;
    Palette m_palette;
    bool m_polling = false;
    qint64 m_previousCpuTotal = -1;
    qint64 m_previousCpuIdle = -1;
    qint64 m_previousRx = -1;
    qint64 m_previousTx = -1;
    QElapsedTimer m_networkClock;
};
