#include "tooltip.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QLabel>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>

namespace {

constexpr int kShowDelayMs = 650;
constexpr int kMaxTextWidth = 480;

// The view whose viewport is `widget` or one of its ancestors. Headers and
// other view children are intentionally excluded.
QAbstractItemView *itemViewFor(QWidget *widget) {
    for (QWidget *candidate = widget; candidate != nullptr;
         candidate = candidate->parentWidget()) {
        auto *view = qobject_cast<QAbstractItemView *>(candidate->parentWidget());
        if (view != nullptr && view->viewport() == candidate) {
            return view;
        }
    }
    return nullptr;
}

// The widget that actually owns the tooltip under `widget`, plus the item
// index when the tooltip comes from Qt::ToolTipRole.
struct HoverTip {
    QWidget *owner = nullptr;
    QPersistentModelIndex index;
};

HoverTip hoverTipFor(QWidget *widget) {
    HoverTip tip;
    for (QWidget *candidate = widget; candidate != nullptr;
         candidate = candidate->parentWidget()) {
        if (!candidate->toolTip().isEmpty()) {
            tip.owner = candidate;
            return tip;
        }
    }
    QAbstractItemView *view = itemViewFor(widget);
    if (view == nullptr) {
        return tip;
    }
    view->viewport()->setMouseTracking(true);
    tip.index = QPersistentModelIndex(
        view->indexAt(view->viewport()->mapFromGlobal(QCursor::pos())));
    if (tip.index.isValid() &&
        !tip.index.data(Qt::ToolTipRole).toString().isEmpty()) {
        tip.owner = view;
    } else {
        tip.index = QModelIndex();
    }
    return tip;
}

QPoint tooltipPosition(const QSize &size, const QPoint &globalPosition) {
    QScreen *screen = QGuiApplication::screenAt(globalPosition);
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr) {
        return globalPosition + QPoint(12, 20);
    }
    const QRect area = screen->availableGeometry();
    int x = globalPosition.x() + 12;
    int y = globalPosition.y() + 20;
    if (x + size.width() > area.right() + 1) {
        x = globalPosition.x() - size.width() - 12;
    }
    if (y + size.height() > area.bottom() + 1) {
        y = globalPosition.y() - size.height() - 12;
    }
    x = qMax(area.left(), qMin(x, area.right() - size.width() + 1));
    y = qMax(area.top(), qMin(y, area.bottom() - size.height() + 1));
    return QPoint(x, y);
}

// Tracks the widget that owns the tooltip under the cursor and resets the
// delay only when that owner (or item) changes. Moving between children of the
// same card must not hide and restart the tooltip.
class TooltipFilter : public QObject {
public:
    explicit TooltipFilter(QObject *parent) : QObject(parent) {
        m_delay.setSingleShot(true);
        m_delay.setInterval(kShowDelayMs);
        connect(&m_delay, &QTimer::timeout, this, [this]() {
            if (m_hoverOwner.isNull()) {
                return;
            }
            const QString text =
                m_hoverIndex.isValid()
                    ? m_hoverIndex.data(Qt::ToolTipRole).toString()
                    : m_hoverOwner->toolTip();
            if (text.isEmpty()) {
                return;
            }
            QWidget *anchor = m_hoverOwner->window();
            m_tooltip =
                new Tooltip(anchor != nullptr ? anchor : m_hoverOwner.data());
            m_tooltip->showText(text, QCursor::pos());
        });
    }

    bool eventFilter(QObject *watched, QEvent *event) override {
        auto *widget = qobject_cast<QWidget *>(watched);
        switch (event->type()) {
        case QEvent::ToolTip:
            // Native QToolTip is replaced by Tooltip everywhere.
            event->accept();
            return true;
        case QEvent::Enter:
            if (widget != nullptr) {
                hover(widget);
            }
            break;
        case QEvent::MouseMove:
            // Item views report the hovered cell through mouse moves.
            if (widget != nullptr && itemViewFor(widget) != nullptr) {
                hover(widget);
            }
            break;
        case QEvent::Leave:
            // Leaving a child is normal while hovering a card; only leaving
            // the owner's window (or the app) dismisses the tooltip.
            if (widget != nullptr && widget->isWindow() &&
                relatesToOwner(widget)) {
                reset();
            }
            break;
        case QEvent::Hide:
            if (widget != nullptr && relatesToOwner(widget)) {
                reset();
            }
            break;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::KeyPress:
        case QEvent::WindowDeactivate:
        case QEvent::ApplicationDeactivate:
            reset();
            break;
        default:
            break;
        }
        return false;
    }

private:
    void hover(QWidget *widget) {
        const HoverTip tip = hoverTipFor(widget);
        if (tip.owner == nullptr && m_hoverOwner == nullptr) {
            return;
        }
        if (tip.owner == m_hoverOwner && tip.index == m_hoverIndex) {
            return;
        }
        reset();
        if (tip.owner == nullptr) {
            return;
        }
        m_hoverOwner = tip.owner;
        m_hoverIndex = tip.index;
        m_destroyed = connect(tip.owner, &QObject::destroyed, this,
                              [this]() { reset(); });
        m_delay.start();
    }

    bool relatesToOwner(QWidget *widget) const {
        QWidget *owner = m_hoverOwner;
        return owner != nullptr &&
               (widget == owner || widget->isAncestorOf(owner));
    }

    void reset() {
        m_delay.stop();
        m_hoverOwner = nullptr;
        m_hoverIndex = QModelIndex();
        if (m_destroyed) {
            disconnect(m_destroyed);
            m_destroyed = {};
        }
        if (m_tooltip != nullptr) {
            m_tooltip->hide();
            m_tooltip->deleteLater();
            m_tooltip = nullptr;
        }
    }

    QPointer<QWidget> m_hoverOwner;
    QPersistentModelIndex m_hoverIndex;
    QPointer<Tooltip> m_tooltip;
    QTimer m_delay;
    QMetaObject::Connection m_destroyed;
};

} // namespace

Tooltip::Tooltip(QWidget *anchor)
    : QWidget(anchor, Qt::ToolTip | Qt::FramelessWindowHint |
                           Qt::WindowTransparentForInput) {
    setObjectName(QStringLiteral("scampiTooltip"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    m_label = new QLabel(this);
    m_label->setObjectName(QStringLiteral("scampiTooltipLabel"));
    m_label->setTextFormat(Qt::PlainText);
    m_label->setWordWrap(true);
    m_label->setMaximumWidth(kMaxTextWidth);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 5, 8, 5);
    layout->setSizeConstraint(QLayout::SetFixedSize);
    layout->addWidget(m_label);
}

void Tooltip::install() {
    static bool installed = false;
    if (installed || qApp == nullptr) {
        return;
    }
    installed = true;
    qApp->installEventFilter(new TooltipFilter(qApp));
}

void Tooltip::showText(const QString &text, const QPoint &globalPosition) {
    if (text.isEmpty()) {
        hide();
        return;
    }
    m_label->setText(text);
    adjustSize();
    move(tooltipPosition(size(), globalPosition));
    show();
    raise();
}
