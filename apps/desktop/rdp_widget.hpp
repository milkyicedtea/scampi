#pragma once

#include <QWidget>

#include "rust_bridge.hpp"

class QLabel;
class QPushButton;
class QTimer;

class RDPWidget : public QWidget {
    Q_OBJECT

public:
    RDPWidget(const ConnectionRecord &connection, ScampiRdp *rdp, QWidget *parent = nullptr);
    ~RDPWidget() override;

    [[nodiscard]] qint64 connectionId() const;
    [[nodiscard]] bool isRunning() const;
    [[nodiscard]] qint64 sessionStartedAt() const;
    void disconnectSession();

signals:
    void sessionEnded();
    void sessionFailed(qint64 id, const QString &message);

private:
    void poll();
    void setStatus(const QString &text, bool error = false) const;

    ConnectionRecord m_connection;
    ScampiRdp *m_rdp = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_fullscreen = nullptr;
    QPushButton *m_disconnect = nullptr;
    QTimer *m_timer = nullptr;
    qint64 m_startedAt = 0;
    bool m_finished = false;
};
