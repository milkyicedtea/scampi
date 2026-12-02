#include "dashboard.hpp"

#include "flow_layout.hpp"

#include <QApplication>
#include <QColor>
#include <QDateTime>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QTextLayout>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <functional>

namespace {

QString rgba(const QString &hex, double alpha) {
    const QColor color(hex);
    if (!color.isValid()) {
        return QStringLiteral("transparent");
    }
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(alpha, 0, 'f', 3);
}

// Rotate in raw device pixels, then restore the DPR, so the icon keeps its
// logical size on HiDPI screens and its ink never gets scaled down.
QPixmap rotatedPixmap(const QPixmap &source, qreal degrees) {
    if (source.isNull()) {
        return source;
    }
    const qreal dpr = source.devicePixelRatio();
    QImage image = source.toImage();
    image.setDevicePixelRatio(1.0);
    QImage rotated(image.size(), QImage::Format_ARGB32_Premultiplied);
    rotated.fill(Qt::transparent);
    {
        QPainter painter(&rotated);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const qreal cx = image.width() / 2.0;
        const qreal cy = image.height() / 2.0;
        painter.translate(cx, cy);
        painter.rotate(degrees);
        painter.translate(-cx, -cy);
        painter.drawImage(0, 0, image);
    }
    QPixmap pixmap = QPixmap::fromImage(rotated);
    pixmap.setDevicePixelRatio(dpr);
    return pixmap;
}

// `last_error_at` is local time ("yyyy-MM-dd HH:mm:ss[.ffffff]"), written by
// Scampi and by Remmona alike.
QString formatTimestamp(const QString &value) {
    if (value.isEmpty()) {
        return {};
    }
    const QDateTime timestamp = QDateTime::fromString(value, Qt::ISODate);
    if (!timestamp.isValid()) {
        return value;
    }
    return timestamp.toString(QStringLiteral("dd/MM HH:mm"));
}

QPixmap cardAvatarPixmap(const QString &iconName, const QString &accent, const QString &dotColor,
                         const Palette &palette) {
    constexpr int size = 38;
    qreal dpr = 1.0;
    if (QGuiApplication::primaryScreen() != nullptr) {
        dpr = QGuiApplication::primaryScreen()->devicePixelRatio();
    }
    QPixmap pixmap(qRound(size * dpr), qRound(size * dpr));
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QColor background(accent);
    background.setAlphaF(0.15);
    painter.setPen(Qt::NoPen);
    painter.setBrush(background);
    painter.drawRoundedRect(QRectF(0, 0, size, size), 10.0, 10.0);
    const QPixmap icon = themedPixmap(iconName, accent, 18);
    painter.drawPixmap(qRound((size - 18) / 2.0), qRound((size - 18) / 2.0), icon);
    if (!dotColor.isEmpty()) {
        constexpr qreal center = size - 3.5;
        painter.setBrush(QColor(palette.mantle));
        painter.drawEllipse(QPointF(center, center), 6.0, 6.0);
        painter.setBrush(QColor(dotColor));
        painter.drawEllipse(QPointF(center, center), 3.8, 3.8);
    }
    painter.end();
    return pixmap;
}

QString formatDuration(qint64 milliseconds) {
    qint64 seconds = qMax<qint64>(0, milliseconds / 1000);
    if (seconds < 60) {
        return QStringLiteral("< 1 min");
    }
    const qint64 minutes = (seconds / 60) % 60;
    const qint64 hours = (seconds / 3600) % 24;
    const qint64 days = seconds / 86400;
    if (days > 0) {
        return QStringLiteral("%1 g %2 h").arg(days).arg(hours);
    }
    if (hours > 0) {
        return QStringLiteral("%1 h %2 min").arg(hours).arg(minutes, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1 min").arg(minutes);
}

// Wraps `text` into at most `maxLines` lines of `width` px and elides the last
// one; a plain QLabel inside a fixed-size card clips instead.
QString elideToLines(const QString &text, const QFont &font, int width, int maxLines) {
    QTextLayout layout(text, font);
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(option);
    QStringList lines;
    int lastStart = 0;
    int consumed = 0;
    layout.beginLayout();
    while (lines.size() < maxLines) {
        QTextLine line = layout.createLine();
        if (!line.isValid()) {
            break;
        }
        line.setLineWidth(width);
        lastStart = line.textStart();
        consumed = lastStart + line.textLength();
        lines.append(text.mid(lastStart, line.textLength()).trimmed());
    }
    layout.endLayout();
    if (consumed < text.size() && !lines.isEmpty()) {
        lines.last() = QFontMetrics(font).elidedText(text.mid(lastStart).trimmed(), Qt::ElideRight, width);
    }
    return lines.join(QLatin1Char('\n'));
}

// Chip of the "Stato rete" strip (Remmona `_make_chip`): single line, never
// wraps, keeps its size hint so the strip can't be squeezed or clipped.
class NetworkChip : public QFrame {
public:
    NetworkChip(const QString &iconName, const QString &text, const QString &foreground, const QString &tooltip,
                std::function<void()> onClick = {}, QWidget *parent = nullptr)
        : QFrame(parent)
        , m_onClick(std::move(onClick)) {
        setObjectName(QStringLiteral("netChip"));
        setStyleSheet(QStringLiteral("QFrame#netChip { background-color: %1; "
                                     "border: 1px solid %2; border-radius: 12px; } "
                                     "QLabel { color: %3; background: transparent; "
                                     "border: none; font-family: 'JetBrains Mono'; "
                                     "font-size: 11px; }")
                          .arg(rgba(foreground, 0.10), rgba(foreground, 0.25), foreground));
        setToolTip(tooltip);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(10, 4, 12, 4);
        layout->setSpacing(6);
        layout->setSizeConstraint(QLayout::SetFixedSize);
        auto *icon = new QLabel(this);
        icon->setPixmap(themedPixmap(iconName, foreground, 13));
        icon->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto *label = new QLabel(text, this);
        label->setWordWrap(false);
        label->setTextFormat(Qt::PlainText);
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_label = label;
        layout->addWidget(icon, 0, Qt::AlignVCenter);
        layout->addWidget(label, 0, Qt::AlignVCenter);
        if (m_onClick) {
            setCursor(Qt::PointingHandCursor);
        }
    }

    [[nodiscard]] QString text() const { return m_label != nullptr ? m_label->text() : QString(); }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool activated =
            event->button() == Qt::LeftButton && rect().contains(event->position().toPoint()) && m_onClick;
        QFrame::mouseReleaseEvent(event);
        if (!activated) {
            return;
        }
        // Same as ConnectionCard: never run app actions inside the widget's
        // own event dispatch, because they may rebuild this chip away.
        auto callback = m_onClick;
        QTimer::singleShot(0, [callback = std::move(callback)] { callback(); }); // clazy:exclude=connect-3arg-lambda
    }

private:
    QLabel *m_label = nullptr;
    std::function<void()> m_onClick;
};

class ConnectionCard : public QFrame {
public:
    ConnectionCard(const ConnectionRecord &connection, const QString &groupName, const QString &groupColor,
                   const Palette &palette, const QString &subtitle, const QString &subtitleColor, const QString &badge,
                   const QString &badgeColor, const QString &dotColor, bool danger, std::function<void(qint64)> onClick,
                   const std::function<void()> &onDismiss = {}, QWidget *parent = nullptr)
        : QFrame(parent)
        , m_id(connection.id)
        , m_onClick(std::move(onClick)) {
        setObjectName(QStringLiteral("connCard"));
        setProperty("connectionId", connection.id);
        setFixedSize(252, 112);
        setCursor(Qt::PointingHandCursor);
        setToolTip(QStringLiteral("Seleziona %1").arg(connection.name));

        const QString border = danger ? rgba(palette.red, 0.4) : palette.surface0;
        const QString hoverBorder = danger ? rgba(palette.red, 0.6) : palette.surface1;
        setStyleSheet(QStringLiteral("QFrame#connCard { background-color: %1; "
                                     "border: 1px solid %2; border-radius: 12px; } "
                                     "QFrame#connCard:hover { background-color: %3; "
                                     "border: 1px solid %4; } "
                                     "QLabel { border: none; background: transparent; }")
                          .arg(palette.mantle, border, palette.hoverRow, hoverBorder));

        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(14, 11, 12, 10);
        outer->setSpacing(4);

        auto *top = new QHBoxLayout();
        top->setSpacing(12);

        const QString proto =
            connection.connectionType.isEmpty() ? QStringLiteral("SSH") : connection.connectionType.toUpper();
        const QString protoColor = proto == QStringLiteral("RDP") ? palette.mauve : palette.blue;
        QString accent = danger ? palette.red : connection.color;
        if (accent.isEmpty()) {
            accent = protoColor;
        }

        auto *avatar = new QLabel(this);
        avatar->setFixedSize(38, 38);
        avatar->setAlignment(Qt::AlignCenter);
        QString iconName = QStringLiteral("terminal");
        if (danger) {
            iconName = QStringLiteral("alert-triangle");
        } else if (proto == QStringLiteral("RDP")) {
            iconName = QStringLiteral("monitor");
        }
        avatar->setPixmap(cardAvatarPixmap(iconName, accent, dotColor, palette));
        avatar->setStyleSheet(QStringLiteral("background: transparent;"));
        top->addWidget(avatar, 0, Qt::AlignTop);

        auto *textColumn = new QVBoxLayout();
        textColumn->setSpacing(1);
        auto *name = new QLabel(connection.name, this);
        name->setWordWrap(true);
        name->setMaximumHeight(38);
        name->setStyleSheet(QStringLiteral("color: %1; font-size: 14px; font-weight: 600;").arg(palette.text));
        textColumn->addWidget(name);

        auto *host = new QLabel(connection.host, this);
        host->setStyleSheet(QStringLiteral("color: %1; font-family: 'JetBrains Mono'; "
                                           "font-size: 11px;")
                                .arg(palette.overlay0));
        textColumn->addWidget(host);

        if (!subtitle.isEmpty() && !danger) {
            auto *sub = new QLabel(subtitle, this);
            m_subtitle = sub;
            sub->setStyleSheet(QStringLiteral("color: %1; font-family: 'JetBrains Mono'; "
                                              "font-size: 10px;")
                                   .arg(subtitleColor));
            textColumn->addWidget(sub);
        } else if (subtitle.isEmpty() && !connection.username.isEmpty()) {
            auto *user = new QLabel(connection.username, this);
            user->setStyleSheet(QStringLiteral("color: %1; font-family: 'JetBrains Mono'; "
                                               "font-size: 10px;")
                                    .arg(palette.surface2));
            textColumn->addWidget(user);
        }
        textColumn->addStretch();
        top->addLayout(textColumn, 1);

        auto *right = new QVBoxLayout();
        right->setSpacing(4);
        auto *rightTop = new QHBoxLayout();
        rightTop->setSpacing(4);
        rightTop->addStretch();
        if (connection.pinned) {
            auto *star = new QLabel(this);
            star->setPixmap(themedPixmap(QStringLiteral("star"), palette.yellow, 11));
            star->setToolTip(QStringLiteral("Preferito"));
            rightTop->addWidget(star);
        }
        auto *chip = new QLabel(proto, this);
        chip->setAlignment(Qt::AlignCenter);
        chip->setStyleSheet(QStringLiteral("color: %1; background-color: %2; border-radius: 6px; "
                                           "padding: 2px 6px; font-family: 'JetBrains Mono'; "
                                           "font-size: 9px; font-weight: 600;")
                                .arg(protoColor, rgba(protoColor, 0.12)));
        rightTop->addWidget(chip);
        if (onDismiss) {
            auto *dismiss = new QToolButton(this);
            dismiss->setText(QStringLiteral("✕"));
            dismiss->setObjectName(QStringLiteral("dismissButton"));
            dismiss->setFixedSize(18, 18);
            dismiss->setStyleSheet(QStringLiteral("QToolButton { border: none; background: transparent; "
                                                  "color: %1; } QToolButton:hover { color: %2; }")
                                       .arg(palette.overlay0, palette.text));
            connect(dismiss, &QToolButton::clicked, this, [callback = onDismiss] { callback(); });
            rightTop->addWidget(dismiss);
        }
        right->addLayout(rightTop);
        if (!badge.isEmpty()) {
            auto *badgeLabel = new QLabel(badge, this);
            badgeLabel->setAlignment(Qt::AlignCenter);
            badgeLabel->setStyleSheet(QStringLiteral("color: %1; background-color: %2; border-radius: 6px; "
                                                     "padding: 1px 6px; font-family: 'JetBrains Mono'; "
                                                     "font-size: 9px; font-weight: 600;")
                                          .arg(badgeColor, rgba(badgeColor, 0.12)));
            right->addWidget(badgeLabel, 0, Qt::AlignRight);
        }
        right->addStretch();
        top->addLayout(right);
        outer->addLayout(top, 1);

        // Errors get the full card width: the text column beside the avatar
        // and chips fits only ~17 characters.
        if (danger && !subtitle.isEmpty()) {
            QFont errorFont(QStringLiteral("JetBrains Mono"));
            errorFont.setPixelSize(10);
            const QMargins margins = outer->contentsMargins();
            const int errorWidth = width() - margins.left() - margins.right();
            auto *error = new QLabel(elideToLines(subtitle.simplified(), errorFont, errorWidth, 2), this);
            error->setObjectName(QStringLiteral("cardError"));
            error->setTextFormat(Qt::PlainText);
            error->setToolTip(subtitle);
            error->setStyleSheet(QStringLiteral("color: %1; font-family: 'JetBrains Mono'; "
                                                "font-size: 10px;")
                                     .arg(subtitleColor));
            outer->addWidget(error);
        }

        if (!groupName.isEmpty()) {
            QFont groupFont(QStringLiteral("JetBrains Mono"));
            groupFont.setPixelSize(13);
            groupFont.setWeight(QFont::Bold);
            const QString elided = QFontMetrics(groupFont).elidedText(groupName.toUpper(), Qt::ElideRight, 216);
            auto *group = new QLabel(elided, this);
            group->setToolTip(groupName);
            group->setStyleSheet(QStringLiteral("color: %1; font-family: 'JetBrains Mono'; "
                                                "font-size: 13px; font-weight: 700; "
                                                "letter-spacing: 0.5px;")
                                     .arg(groupColor));
            outer->addWidget(group);
        }
    }

    [[nodiscard]] QLabel *subtitleLabel() const { return m_subtitle; }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool activated = event->button() == Qt::LeftButton && rect().contains(event->position().toPoint());
        QFrame::mouseReleaseEvent(event);
        if (!activated || !m_onClick) {
            return;
        }
        // The callback opens modal dialogs. Timers (reachability, sessions)
        // rebuild the dashboard while a modal event loop runs, and the rebuild
        // deletes this card. Defer the callback so Qt finishes dispatching the
        // event first; capturing it by value keeps it alive if the card dies.
        auto callback = m_onClick;
        const qint64 id = m_id;
        QTimer::singleShot(0, // clazy:exclude=connect-3arg-lambda
                           [callback = std::move(callback), id] { callback(id); });
    }

private:
    qint64 m_id;
    QLabel *m_subtitle = nullptr;
    std::function<void(qint64)> m_onClick;
};

void clearLayout(QLayout *layout) {
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            // Hidden at once: with deleteLater only, the old widget would stay
            // painted (overlapping the new ones) until the event loop runs.
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
}

} // namespace

QString tailscaleTooltip(TailscaleState state) {
    switch (state) {
    case TailscaleState::Running:
        return QStringLiteral("Tailscale connesso — clic per disattivare (tailscale down)");
    case TailscaleState::Stopped:
        return QStringLiteral("Tailscale fermo — clic per attivare (tailscale up)");
    case TailscaleState::NeedsLogin:
        return QStringLiteral("Tailscale richiede login: esegui 'sudo tailscale up' da terminale");
    case TailscaleState::Unknown:
        break;
    }
    return QStringLiteral("Stato Tailscale sconosciuto");
}

DashboardWidget::DashboardWidget(QWidget *parent)
    : QWidget(parent)
    , m_palette(mochaPalette()) {
    setObjectName(QStringLiteral("dashboard"));
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(22, 16, 22, 12);
    outer->setSpacing(10);

    // ── Riga azioni in alto ──
    auto *actions = new QHBoxLayout();
    actions->setSpacing(10);
    actions->addStretch();
    m_newButton = new QPushButton(QStringLiteral("Nuova connessione"), this);
    m_newButton->setCursor(Qt::PointingHandCursor);
    connect(m_newButton, &QPushButton::clicked, this, &DashboardWidget::newConnectionRequested);
    m_shortcutsButton = new QPushButton(QStringLiteral("Scorciatoie"), this);
    m_shortcutsButton->setCursor(Qt::PointingHandCursor);
    connect(m_shortcutsButton, &QPushButton::clicked, this, &DashboardWidget::shortcutsRequested);
    actions->addWidget(m_newButton);
    actions->addWidget(m_shortcutsButton);
    outer->addLayout(actions);

    // ── Striscia stato rete: chip LAN / VPN / Tailscale, una sola riga ──
    auto *networkRow = new QHBoxLayout();
    networkRow->setSpacing(8);
    m_chipLayout = new QHBoxLayout();
    m_chipLayout->setContentsMargins(0, 0, 0, 0);
    m_chipLayout->setSpacing(8);
    networkRow->addLayout(m_chipLayout);
    m_refreshButton = new QToolButton(this);
    m_refreshButton->setObjectName(QStringLiteral("refreshButton"));
    m_refreshButton->setCursor(Qt::PointingHandCursor);
    m_refreshButton->setFixedSize(24, 24);
    m_refreshButton->setIconSize(QSize(14, 14));
    m_refreshButton->setToolTip(QStringLiteral("Aggiorna"));
    connect(m_refreshButton, &QToolButton::clicked, this, &DashboardWidget::refreshRequested);
    networkRow->addWidget(m_refreshButton, 0, Qt::AlignVCenter);

    m_spinTimer = new QTimer(this);
    m_spinTimer->setInterval(30);
    connect(m_spinTimer, &QTimer::timeout, this, [this] {
        if (m_refreshIcon.isNull() || m_refreshButton == nullptr) {
            return;
        }
        m_refreshAngle += 12.0;
        if (m_refreshAngle >= 360.0) {
            m_refreshAngle -= 360.0;
        }
        m_refreshButton->setIcon(QIcon(rotatedPixmap(m_refreshIcon, m_refreshAngle)));
    });
    networkRow->addStretch();
    outer->addLayout(networkRow);

    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; }"));
    m_scroll->viewport()->setStyleSheet(QStringLiteral("background: transparent;"));

    auto *container = new QWidget(m_scroll);
    container->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *body = new QVBoxLayout(container);
    body->setContentsMargins(0, 4, 6, 4);
    body->setSpacing(8);

    const std::array titles = {
        QStringLiteral("SESSIONI APERTE"),
        QStringLiteral("PREFERITI"),
        QStringLiteral("RAGGIUNGIBILI"),
        QStringLiteral("DA CONTROLLARE"),
    };
    for (const QString &sectionTitle : titles) {
        auto *label = new QLabel(sectionTitle, container);
        label->setObjectName(QStringLiteral("sectionLabel"));
        auto *host = new QWidget(container);
        host->setStyleSheet(QStringLiteral("background: transparent;"));
        auto *flow = new FlowLayout(host, 0, 12, 12);
        body->addWidget(label);
        body->addWidget(host);
        m_sectionLabels.append(label);
        m_sectionHosts.append(host);
        m_flows.append(flow);
    }
    body->addStretch();
    m_scroll->setWidget(container);
    outer->addWidget(m_scroll, 1);

    // ── Footer: identità app ──
    auto *footer = new QHBoxLayout();
    footer->setSpacing(8);
    auto *appIcon = new QLabel(this);
    appIcon->setPixmap(QIcon(QStringLiteral(":/resources/scampi.svg")).pixmap(QSize(18, 18), devicePixelRatioF()));
    footer->addWidget(appIcon);
    m_appNameLabel = new QLabel(QStringLiteral("Scampi"), this);
    footer->addWidget(m_appNameLabel);
    m_taglineLabel = new QLabel(QStringLiteral("·  Gestore connessioni SSH e RDP"), this);
    footer->addWidget(m_taglineLabel);
    footer->addStretch();
    m_metaLabel = new QLabel(this);
    footer->addWidget(m_metaLabel);
    outer->addLayout(footer);

    applyStaticStyles();
    updateMetaLabel();
}

void DashboardWidget::applyStaticStyles() {
    const Palette &p = m_palette;
    m_newButton->setIcon(themedIcon(QStringLiteral("plus"), p.blue, 14));
    m_newButton->setStyleSheet(QStringLiteral("QPushButton { background-color: %1; color: %2; "
                                              "border: none; border-radius: 15px; padding: 7px 18px; "
                                              "font-size: 12px; font-weight: 600; } "
                                              "QPushButton:hover { background-color: %3; }")
                                   .arg(rgba(p.blue, 0.16), p.blue, rgba(p.blue, 0.28)));
    m_shortcutsButton->setIcon(themedIcon(QStringLiteral("keyboard"), p.subtext0, 15));
    m_shortcutsButton->setStyleSheet(QStringLiteral("QPushButton { background-color: transparent; color: %1; "
                                                    "border: 1px solid %2; border-radius: 15px; padding: 7px 16px; "
                                                    "font-size: 12px; font-weight: 600; } "
                                                    "QPushButton:hover { border-color: %3; color: %4; }")
                                         .arg(p.subtext0, p.surface1, p.surface2, p.text));
    m_refreshIcon = themedPixmap(QStringLiteral("refresh"), p.subtext0, 14);
    m_refreshButton->setIcon(QIcon(rotatedPixmap(m_refreshIcon, m_refreshAngle)));
    m_refreshButton->setStyleSheet(QStringLiteral("QToolButton { background-color: transparent; "
                                                  "border: 1px solid %1; border-radius: 12px; } "
                                                  "QToolButton:hover { background-color: %2; "
                                                  "border-color: %3; } "
                                                  "QToolButton:pressed { background-color: %1; }")
                                       .arg(p.surface1, p.surface0, p.surface2));
    for (QLabel *label : std::as_const(m_sectionLabels)) {
        label->setStyleSheet(QStringLiteral("color: %1; font-size: 10px; font-weight: 700; "
                                            "letter-spacing: 1px; background: transparent;")
                                 .arg(p.overlay0));
    }
    m_appNameLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 12px; font-weight: 600;").arg(p.subtext0));
    m_taglineLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px;").arg(p.overlay0));
}

void DashboardWidget::setSnapshot(const Snapshot &snapshot) {
    m_snapshot = snapshot;
    rebuild();
}

void DashboardWidget::setReachability(const QSet<qint64> &online, const QSet<qint64> &unverified,
                                      const QSet<qint64> &mismatch) {
    // Called once per second by the poller; rebuilding recreates every card and
    // would destroy widgets that are inside a nested modal event loop.
    if (m_online == online && m_unverified == unverified && m_mismatch == mismatch) {
        return;
    }
    m_online = online;
    m_unverified = unverified;
    m_mismatch = mismatch;
    rebuild();
}

QString DashboardWidget::onlineDot(qint64 id) const {
    if (!m_online.contains(id)) {
        return {};
    }
    return m_unverified.contains(id) ? m_palette.peach : m_palette.green;
}

void DashboardWidget::setSessions(const QVector<SessionInfo> &sessions) {
    bool same = sessions.size() == m_sessions.size();
    if (same) {
        for (int i = 0; i < sessions.size(); ++i) {
            if (sessions[i].connectionId != m_sessions[i].connectionId ||
                sessions[i].startedAt != m_sessions[i].startedAt || sessions[i].tmux != m_sessions[i].tmux) {
                same = false;
                break;
            }
        }
    }
    m_sessions = sessions;
    if (same) {
        if (!m_sessionDurationLabels.isEmpty()) {
            refreshSessionDurations();
        }
        // Nothing changed: rebuilding here would destroy and recreate every
        // card once per second, taking the hovered card (and its tooltip)
        // away from under the cursor.
        return;
    }
    rebuild();
}

void DashboardWidget::refreshSessionDurations() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const int count = qMin(m_sessionDurationLabels.size(), m_sessionStarts.size());
    for (int i = 0; i < count; ++i) {
        if (m_sessionDurationLabels[i] != nullptr) {
            m_sessionDurationLabels[i]->setText(
                QStringLiteral("attiva da %1").arg(formatDuration(now - m_sessionStarts[i])));
        }
    }
}

void DashboardWidget::setChecking(bool checking) {
    if (m_checking == checking) {
        return;
    }
    m_checking = checking;
    if (m_spinTimer != nullptr) {
        if (checking) {
            m_refreshAngle = 0.0;
            m_refreshButton->setIcon(QIcon(m_refreshIcon));
            m_spinTimer->start();
        } else {
            m_spinTimer->stop();
            m_refreshAngle = 0.0;
            m_refreshButton->setIcon(QIcon(m_refreshIcon));
        }
    }
    rebuild();
}

// Remmona `_update_net_strip`: LAN / VPN / Tailscale chips, one line.
void DashboardWidget::setNetworkInfo(const NetworkInfoRecord &network) {
    m_network = network;
    m_hasNetwork = true;
    clearLayout(m_chipLayout);

    if (network.hasLan && network.detailed) {
        QString label = QStringLiteral("LAN %1 · %2").arg(network.lanName, network.lanIp);
        if (!network.lanGateway.isEmpty()) {
            label += QStringLiteral(" → %1").arg(network.lanGateway);
        }
        m_chipLayout->addWidget(new NetworkChip(QStringLiteral("wifi"), label, m_palette.blue,
                                                QStringLiteral("Interfaccia locale · IP → gateway"), {}, this));
    } else if (network.hasLan) {
        m_chipLayout->addWidget(new NetworkChip(QStringLiteral("wifi"), QStringLiteral("IP %1").arg(network.lanIp),
                                                m_palette.blue, QStringLiteral("IP locale di default"), {}, this));
    } else {
        m_chipLayout->addWidget(new NetworkChip(QStringLiteral("wifi"), QStringLiteral("Rete assente"),
                                                m_palette.overlay0, QString(), {}, this));
    }

    if (network.detailed) {
        if (network.hasVpn) {
            QString label = QStringLiteral("VPN %1 · %2").arg(network.vpnName, network.vpnIp);
            if (network.viaVpn) {
                label += QStringLiteral("  (default)");
            }
            m_chipLayout->addWidget(new NetworkChip(
                QStringLiteral("shield"), label, m_palette.green,
                network.viaVpn ? QStringLiteral("Interfaccia VPN attiva — tutto il traffico passa da qui")
                               : QStringLiteral("Interfaccia VPN attiva"),
                {}, this));
        } else {
            m_chipLayout->addWidget(new NetworkChip(QStringLiteral("shield"), QStringLiteral("VPN assente"),
                                                    m_palette.overlay0,
                                                    QStringLiteral("Nessuna interfaccia tun/wg/ppp attiva"), {}, this));
        }
    }

    if (!network.tailscaleAvailable) {
        return;
    }
    QString label;
    QString color;
    switch (network.tailscaleState) {
    case TailscaleState::Running:
        label = QStringLiteral("Tailscale connesso");
        if (!network.tailscaleIp.isEmpty()) {
            label += QStringLiteral(" · %1").arg(network.tailscaleIp);
        }
        color = m_palette.green;
        break;
    case TailscaleState::NeedsLogin:
        label = QStringLiteral("Tailscale: login richiesto");
        color = m_palette.yellow;
        break;
    case TailscaleState::Stopped:
    case TailscaleState::Unknown:
        label = QStringLiteral("Tailscale fermo");
        color = m_palette.overlay0;
        break;
    }
    m_chipLayout->addWidget(new NetworkChip(
        QStringLiteral("shield"), label, color, tailscaleTooltip(network.tailscaleState),
        [this] { emit tailscaleToggleRequested(); }, this));
}

void DashboardWidget::updateMetaLabel() {
    if (m_metaLabel == nullptr) {
        return;
    }
    m_metaLabel->setText(
        QStringLiteral("Versione %1  ·  Tema %2").arg(QApplication::applicationVersion(), m_palette.name));
    m_metaLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px;").arg(m_palette.overlay0));
}

void DashboardWidget::applyPalette(const Palette &palette) {
    m_palette = palette;
    applyStaticStyles();
    updateMetaLabel();
    if (m_hasNetwork) {
        setNetworkInfo(m_network);
    }
    rebuild();
}

QString DashboardWidget::groupName(qint64 groupId) const {
    for (const GroupRecord &group : m_snapshot.groups) {
        if (group.id == groupId) {
            return group.name;
        }
    }
    return {};
}

QString DashboardWidget::groupColor(qint64 groupId, int index) const {
    for (const GroupRecord &group : m_snapshot.groups) {
        if (group.id == groupId) {
            if (!group.color.isEmpty() && group.color != QStringLiteral("#89b4fa")) {
                return group.color;
            }
            break;
        }
    }
    const std::array colors = {
        m_palette.lavender, m_palette.sky, m_palette.green,    m_palette.peach,
        m_palette.mauve,    m_palette.red, m_palette.sapphire, m_palette.yellow,
    };
    return colors[static_cast<size_t>(index) % colors.size()];
}

void DashboardWidget::setSection(int index, const QString &title, int count, bool visible) {
    if (index < 0 || index >= m_sectionLabels.size()) {
        return;
    }
    m_sectionLabels[index]->setText(count > 0 ? QStringLiteral("%1  ·  %2").arg(title).arg(count) : title);
    m_sectionLabels[index]->setVisible(visible);
    m_sectionHosts[index]->setVisible(visible);
}

void DashboardWidget::rebuild() {
    for (FlowLayout *flow : std::as_const(m_flows)) {
        clearLayout(flow);
    }
    m_sessionDurationLabels.clear();
    m_sessionStarts.clear();

    QSet<qint64> sessionIds;
    for (const SessionInfo &session : std::as_const(m_sessions)) {
        sessionIds.insert(session.connectionId);
    }
    QSet<qint64> pinnedIds;
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        if (connection.pinned && !sessionIds.contains(connection.id)) {
            pinnedIds.insert(connection.id);
        }
    }

    int index = 0;
    for (const SessionInfo &session : std::as_const(m_sessions)) {
        const ConnectionRecord *connection = nullptr;
        for (const ConnectionRecord &candidate : std::as_const(m_snapshot.connections)) {
            if (candidate.id == session.connectionId) {
                connection = &candidate;
                break;
            }
        }
        if (connection == nullptr) {
            continue;
        }
        const QString subtitle =
            QStringLiteral("attiva da %1").arg(formatDuration(QDateTime::currentMSecsSinceEpoch() - session.startedAt));
        auto *card = new ConnectionCard(
            *connection, groupName(connection->group), groupColor(connection->group, index), m_palette, subtitle,
            m_palette.green, session.tmux ? QStringLiteral("tmux") : QString(), m_palette.mauve, m_palette.green, false,
            [this](qint64 id) { emit connectionActivated(id); }, {}, m_sectionHosts[0]);
        m_flows[0]->addWidget(card);
        m_sessionDurationLabels.append(card->subtitleLabel());
        m_sessionStarts.append(session.startedAt);
        index++;
    }

    QVector<const ConnectionRecord *> pinned;
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        if (pinnedIds.contains(connection.id)) {
            pinned.append(&connection);
        }
    }
    std::ranges::sort(pinned,
                      [](const auto *left, const auto *right) { return left->name.toLower() < right->name.toLower(); });
    index = 0;
    for (const ConnectionRecord *connection : std::as_const(pinned)) {
        auto *card = new ConnectionCard(
            *connection, groupName(connection->group), groupColor(connection->group, index), m_palette, QString(),
            m_palette.green, QString(), m_palette.mauve, onlineDot(connection->id), false,
            [this](qint64 id) { emit connectionActivated(id); }, {}, m_sectionHosts[1]);
        m_flows[1]->addWidget(card);
        index++;
    }

    QVector<const ConnectionRecord *> online;
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        if (m_online.contains(connection.id) && !sessionIds.contains(connection.id) &&
            !pinnedIds.contains(connection.id)) {
            online.append(&connection);
        }
    }
    std::ranges::sort(online,
                      [](const auto *left, const auto *right) { return left->name.toLower() < right->name.toLower(); });
    index = 0;
    for (const ConnectionRecord *connection : std::as_const(online)) {
        auto *card = new ConnectionCard(
            *connection, groupName(connection->group), groupColor(connection->group, index), m_palette, QString(),
            m_palette.green, QString(), m_palette.mauve, onlineDot(connection->id), false,
            [this](qint64 id) { emit connectionActivated(id); }, {}, m_sectionHosts[2]);
        m_flows[2]->addWidget(card);
        index++;
    }
    const int onlineCount = index;
    if (onlineCount == 0 && !m_checking) {
        auto *empty = new QLabel(QStringLiteral("Nessun dispositivo raggiungibile al momento"), this);
        empty->setStyleSheet(QStringLiteral("color: %1; font-size: 12px; padding: 6px 2px;").arg(m_palette.overlay0));
        m_flows[2]->addWidget(empty);
    }

    index = 0;
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        const bool mismatch = m_mismatch.contains(connection.id);
        if (!mismatch && connection.lastError.isEmpty()) {
            continue;
        }
        QString message = mismatch ? QStringLiteral("Fingerprint SSH cambiato — verifica la chiave del server")
                                   : connection.lastError;
        const QString timestampText = formatTimestamp(connection.lastErrorAt);
        if (!mismatch && !timestampText.isEmpty()) {
            message += QStringLiteral(" · %1").arg(timestampText);
        }
        std::function<void()> onDismiss;
        if (!mismatch) {
            onDismiss = [this, id = connection.id] { emit dismissErrorRequested(id); };
        }
        auto *card = new ConnectionCard(
            connection, groupName(connection.group), groupColor(connection.group, index), m_palette, message,
            m_palette.red, QString(), m_palette.mauve, QString(), true,
            [this](qint64 id) { emit connectionActivated(id); }, onDismiss, m_sectionHosts[3]);
        m_flows[3]->addWidget(card);
        index++;
    }

    setSection(0, QStringLiteral("SESSIONI APERTE"), m_sessions.size(), !m_sessions.isEmpty());
    setSection(1, QStringLiteral("PREFERITI"), pinnedIds.size(), !pinnedIds.isEmpty());
    setSection(2, QStringLiteral("RAGGIUNGIBILI"), onlineCount, true);
    setSection(3, QStringLiteral("DA CONTROLLARE"), m_flows[3]->count(), m_flows[3]->count() > 0);
}
