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

QString hoverTextFor(QWidget *widget, const QModelIndex &index,
                     QAbstractItemView *view) {
    for (QWidget *candidate = widget; candidate != nullptr;
         candidate = candidate->parentWidget()) {
        if (!candidate->toolTip().isEmpty()) {
            return candidate->toolTip();
        }
    }
    if (view != nullptr && index.isValid()) {
        return index.data(Qt::ToolTipRole).toString();
    }
    return {};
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

// Tracks the widget/item under the cursor and resets the delay whenever it
// changes, so moving quickly between widgets never carries the previous
// tooltip timer over.
class TooltipFilter : public QObject {
public:
    explicit TooltipFilter(QObject *parent) : QObject(parent) {
        m_delay.setSingleShot(true);
        m_delay.setInterval(kShowDelayMs);
        connect(&m_delay, &QTimer::timeout, this, [this]() {
            if (m_hoverWidget.isNull()) {
                return;
            }
            QAbstractItemView *view = itemViewFor(m_hoverWidget);
            const QString text = hoverTextFor(m_hoverWidget, m_hoverIndex, view);
            if (text.isEmpty()) {
                return;
            }
            m_tooltip = new Tooltip(m_hoverWidget);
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
        case QEvent::Hide:
            if (widget != nullptr && relatesToHover(widget)) {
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
        QAbstractItemView *view = itemViewFor(widget);
        QPersistentModelIndex index;
        if (view != nullptr) {
            view->viewport()->setMouseTracking(true);
            index = QPersistentModelIndex(
                view->indexAt(view->viewport()->mapFromGlobal(QCursor::pos())));
        }
        if (widget == m_hoverWidget && index == m_hoverIndex &&
            !m_hoverWidget.isNull()) {
            return;
        }
        reset();
        m_hoverWidget = widget;
        m_hoverIndex = index;
        m_destroyed = connect(widget, &QObject::destroyed, this,
                              [this]() { reset(); });
        if (!hoverTextFor(widget, index, view).isEmpty()) {
            m_delay.start();
        }
    }

    bool relatesToHover(QWidget *widget) const {
        QWidget *hover = m_hoverWidget;
        return hover != nullptr &&
               (widget == hover || widget->isAncestorOf(hover) ||
                hover->isAncestorOf(widget));
    }

    void reset() {
        m_delay.stop();
        m_hoverWidget = nullptr;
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

    QPointer<QWidget> m_hoverWidget;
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
