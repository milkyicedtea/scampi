#include "rdp_widget.h"

#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

RDPWidget::RDPWidget(const ConnectionRecord &connection, ScampiRdp *rdp,
                     QWidget *parent)
    : QWidget(parent), m_connection(connection), m_rdp(rdp) {
    m_startedAt = QDateTime::currentMSecsSinceEpoch();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(12);
    layout->setAlignment(Qt::AlignCenter);

    auto *title = new QLabel(QStringLiteral("RDP — %1").arg(connection.name), this);
    title->setAlignment(Qt::AlignCenter);
    title->setStyleSheet(QStringLiteral("font-size: 18px; font-weight: 700;"));
    layout->addWidget(title);

    auto *info = new QLabel(
        QStringLiteral("%1@%2:%3").arg(connection.username, connection.host)
            .arg(connection.port),
        this);
    info->setAlignment(Qt::AlignCenter);
    layout->addWidget(info);

    m_status = new QLabel(QStringLiteral("● Connesso — sessione nella finestra RDP"), this);
    m_status->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_status);

    m_fullscreen = new QPushButton(QStringLiteral("Schermo intero"), this);
    m_fullscreen->setFixedWidth(160);
    m_disconnect = new QPushButton(QStringLiteral("Disconnetti"), this);
    m_disconnect->setFixedWidth(160);
    auto *buttonRow = new QHBoxLayout();
    buttonRow->addStretch();
    buttonRow->addWidget(m_fullscreen);
    buttonRow->addWidget(m_disconnect);
    buttonRow->addStretch();
    layout->addLayout(buttonRow);

#ifdef Q_OS_WIN
    m_fullscreen->hide();
#endif

    connect(m_disconnect, &QPushButton::clicked, this,
            &RDPWidget::disconnectSession);
    connect(m_fullscreen, &QPushButton::clicked, this, [this]() {
        if (m_rdp != nullptr && toggleRdpFullscreen(m_rdp)) {
            setStatus(QStringLiteral("● Schermo intero commutato"));
        } else {
            setStatus(QStringLiteral("● Toggle schermo intero non disponibile"), true);
        }
    });

    m_timer = new QTimer(this);
    m_timer->setInterval(2000);
    connect(m_timer, &QTimer::timeout, this, &RDPWidget::poll);
    m_timer->start();
    QTimer::singleShot(1000, this, &RDPWidget::poll);
}

RDPWidget::~RDPWidget() {
    if (m_timer != nullptr) {
        m_timer->stop();
    }
    if (m_rdp != nullptr) {
        freeRdp(m_rdp);
        m_rdp = nullptr;
    }
}

qint64 RDPWidget::connectionId() const {
    return m_connection.id;
}

bool RDPWidget::isRunning() const {
    return m_rdp != nullptr && rdpRunning(m_rdp);
}

qint64 RDPWidget::sessionStartedAt() const {
    return m_startedAt;
}

void RDPWidget::poll() {
    if (m_finished || m_rdp == nullptr) {
        return;
    }
    if (rdpRunning(m_rdp)) {
        return;
    }
    m_finished = true;
    m_timer->stop();
    const int exitCode = rdpExitCode(m_rdp);
    const QString failure = rdpFailure(m_rdp);
    if (failure.isEmpty()) {
        setStatus(QStringLiteral("● Sessione terminata (exit %1)").arg(exitCode));
    } else {
        setStatus(QStringLiteral("● %1 (exit %2)").arg(failure).arg(exitCode), true);
        emit sessionFailed(m_connection.id, failure);
    }
    m_disconnect->setText(QStringLiteral("Chiudi tab"));
    if (m_fullscreen != nullptr) {
        m_fullscreen->setEnabled(false);
    }
    disconnect(m_disconnect, &QPushButton::clicked, this,
               &RDPWidget::disconnectSession);
    connect(m_disconnect, &QPushButton::clicked, this, &RDPWidget::sessionEnded);
    emit sessionEnded();
}

void RDPWidget::disconnectSession() {
    if (m_finished) {
        emit sessionEnded();
        return;
    }
    m_finished = true;
    if (m_timer != nullptr) {
        m_timer->stop();
    }
    if (m_rdp != nullptr) {
        stopRdp(m_rdp);
    }
    if (m_fullscreen != nullptr) {
        m_fullscreen->setEnabled(false);
    }
    setStatus(QStringLiteral("● Disconnesso"));
    emit sessionEnded();
}

void RDPWidget::setStatus(const QString &text, bool error) {
    m_status->setText(text);
    m_status->setStyleSheet(
        QStringLiteral("color: %1; font-weight: 600;")
            .arg(error ? QStringLiteral("#f38ba8") : QStringLiteral("#a6e3a1")));
}
