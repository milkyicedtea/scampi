#include "toast.h"

#include <QEasingCurve>
#include <QEvent>
#include <QFontMetrics>
#include <QGraphicsOpacityEffect>
#include <QMainWindow>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QStatusBar>
#include <QTimer>

namespace {

constexpr int Margin = 16;
constexpr int DurationMs = 3500;
constexpr int FadeInMs = 160;
constexpr int FadeOutMs = 280;
constexpr int MaxWidth = 420;

QString accentColor(ToastKind kind, const Palette &palette) {
    switch (kind) {
    case ToastKind::Success:
        return palette.green;
    case ToastKind::Error:
        return palette.red;
    case ToastKind::Inactive:
        return palette.overlay0;
    case ToastKind::Info:
        break;
    }
    return palette.blue;
}

} // namespace

Toast *Toast::showOn(QWidget *window, const QString &text, ToastKind kind,
                     const Palette &palette) {
    for (Toast *old : window->findChildren<Toast *>(Qt::FindDirectChildrenOnly)) {
        old->dismiss();
    }
    return new Toast(window, text, kind, palette);
}

Toast::Toast(QWidget *parent, const QString &text, ToastKind kind, const Palette &palette)
    : QWidget(parent),
      m_text(text),
      m_background(palette.mantle),
      m_border(palette.surface1),
      m_foreground(palette.text),
      m_accent(accentColor(kind, palette)) {
    setCursor(Qt::PointingHandCursor);

    // Same sizing as Remmona: room for dot + padding, one line or two. Polish
    // first so the app stylesheet's font size is the one measured.
    ensurePolished();
    const QFontMetrics metrics(font());
    const int needed = metrics.horizontalAdvance(text) + 54;
    const int lines = needed <= MaxWidth ? 1 : 2;
    setFixedSize(qMin(MaxWidth, needed), 20 + metrics.height() * lines);

    m_effect = new QGraphicsOpacityEffect(this);
    m_effect->setOpacity(0.0);
    setGraphicsEffect(m_effect);

    m_fade = new QPropertyAnimation(m_effect, "opacity", this);
    m_fade->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_fade, &QPropertyAnimation::finished, this, &Toast::onFadeFinished);

    m_dismissTimer = new QTimer(this);
    m_dismissTimer->setSingleShot(true);
    connect(m_dismissTimer, &QTimer::timeout, this, &Toast::dismiss);

    parent->installEventFilter(this);
    reposition();
    QWidget::show();
    raise();

    m_fade->setDuration(FadeInMs);
    m_fade->setStartValue(0.0);
    m_fade->setEndValue(1.0);
    m_fade->start();
    m_dismissTimer->start(DurationMs);
}

void Toast::dismiss() {
    if (m_dismissing) {
        return;
    }
    m_dismissing = true;
    m_dismissTimer->stop();
    m_fade->stop();
    m_fade->setDuration(FadeOutMs);
    m_fade->setStartValue(m_effect->opacity());
    m_fade->setEndValue(0.0);
    m_fade->start();
}

void Toast::onFadeFinished() {
    if (!m_dismissing) {
        return;
    }
    if (QWidget *parent = parentWidget()) {
        parent->removeEventFilter(this);
    }
    deleteLater();
}

void Toast::mousePressEvent(QMouseEvent * /*event*/) {
    dismiss();
}

bool Toast::eventFilter(QObject *watched, QEvent *event) {
    if (watched == parent() &&
        (event->type() == QEvent::Resize || event->type() == QEvent::Move)) {
        reposition();
    }
    return false;
}

void Toast::reposition() {
    QWidget *parent = parentWidget();
    if (parent == nullptr) {
        return;
    }
    // Above the status bar: its real height, not a guess, so it never covers
    // or clips the toast.
    int bottom = 24;
    if (auto *window = qobject_cast<QMainWindow *>(parent)) {
        QStatusBar *bar = window->statusBar();
        bottom = bar != nullptr && bar->isVisible() ? bar->height() : 0;
    }
    const int x = parent->width() - width() - Margin;
    const int y = parent->height() - height() - Margin - bottom;
    move(qMax(0, x), qMax(0, y));
    raise();
}

void Toast::paintEvent(QPaintEvent * /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);

    QPainterPath path;
    path.addRoundedRect(r, 9.0, 9.0);
    painter.fillPath(path, m_background);
    painter.setPen(m_border);
    painter.drawPath(path);

    const qreal cy = r.center().y() + 1;
    painter.setPen(Qt::NoPen);
    QColor glow(m_accent);
    glow.setAlphaF(0.3);
    painter.setBrush(glow);
    painter.drawEllipse(QPointF(18.0, cy), 6.0, 6.0);
    painter.setBrush(m_accent);
    painter.drawEllipse(QPointF(18.0, cy), 3.2, 3.2);

    painter.setPen(m_foreground);
    painter.drawText(r.adjusted(32, 4, -12, -4),
                     Qt::AlignVCenter | Qt::AlignLeft | Qt::TextWordWrap, m_text);
}
