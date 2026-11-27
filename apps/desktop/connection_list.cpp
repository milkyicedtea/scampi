#include "connection_list.hpp"

#include <QDragMoveEvent>
#include <QDropEvent>
#include <QAction>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QPolygonF>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QTreeWidget>

#include <algorithm>
#include <array>
#include <functional>

namespace {

constexpr int ConnectionRowHeight = 46;
constexpr int GroupRowHeight = 28;
constexpr int AvatarSize = 30;

QPixmap dotPixmap(const QString &color) {
    qreal dpr = 1.0;
    if (QGuiApplication::primaryScreen() != nullptr) {
        dpr = QGuiApplication::primaryScreen()->devicePixelRatio();
    }
    QPixmap pixmap(qRound(10 * dpr), qRound(10 * dpr));
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(color));
    painter.drawEllipse(QRectF(1, 1, 8, 8));
    painter.end();
    return pixmap;
}

Reachability reachabilityOf(const QVariant &value) { return static_cast<Reachability>(value.toInt()); }

// Unverified SSH hosts answer but have no saved host key yet: they are online.
bool isOnlineStatus(Reachability status) {
    switch (status) {
    case Reachability::Reachable:
    case Reachability::Unverified:
        return true;
    case Reachability::Unknown:
    case Reachability::Unreachable:
    case Reachability::Mismatch:
        return false;
    }
    return false;
}

QString statusText(Reachability status) {
    switch (status) {
    case Reachability::Reachable:
        return QStringLiteral("● Raggiungibile");
    case Reachability::Unverified:
        return QStringLiteral("● Raggiungibile, host key non verificata: connettiti una "
                              "volta per salvarla");
    case Reachability::Mismatch:
        return QStringLiteral("⚠ Host key diversa da quella salvata: server reinstallato "
                              "o possibile MITM");
    case Reachability::Unreachable:
        return QStringLiteral("● Non raggiungibile");
    case Reachability::Unknown:
        break;
    }
    return {};
}

} // namespace

class ConnectionTree : public QTreeWidget {
public:
    explicit ConnectionTree(QWidget *parent = nullptr)
        : QTreeWidget(parent) { }

    std::function<void(qint64, qint64)> connectionDropped;

protected:
    void dragMoveEvent(QDragMoveEvent *event) override {
        QTreeWidgetItem *target = itemAt(event->position().toPoint());
        bool hasConnection = false;
        const QList<QTreeWidgetItem *> selected = selectedItems();
        for (QTreeWidgetItem *item : selected) {
            if (item->data(0, KindRole).toInt() == ConnectionKind) {
                hasConnection = true;
                break;
            }
        }
        if (target == nullptr || !hasConnection) {
            event->ignore();
            return;
        }
        const int targetKind = target->data(0, KindRole).toInt();
        if (targetKind == GroupKind || targetKind == ConnectionKind) {
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
    }

    void dropEvent(QDropEvent *event) override {
        QTreeWidgetItem *target = itemAt(event->position().toPoint());
        QList<QTreeWidgetItem *> sources = selectedItems();
        if (target == nullptr || sources.isEmpty()) {
            event->ignore();
            return;
        }
        qint64 groupId = -1;
        if (target->data(0, KindRole).toInt() == GroupKind) {
            groupId = target->data(0, IdRole).toLongLong();
        } else if (target->parent() != nullptr) {
            groupId = target->parent()->data(0, IdRole).toLongLong();
        }
        if (connectionDropped) {
            for (QTreeWidgetItem *item : std::as_const(sources)) {
                if (item->data(0, KindRole).toInt() == ConnectionKind) {
                    connectionDropped(item->data(0, IdRole).toLongLong(), groupId);
                }
            }
        }
        event->acceptProposedAction();
    }
};

class ConnectionItemDelegate : public QStyledItemDelegate {
public:
    explicit ConnectionItemDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent) { }

    void setPalette(const Palette &palette) {
        m_palette = palette;
        const QColor base(palette.base);
        m_light = base.lightnessF() > 0.5;
    }

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QSize hint = QStyledItemDelegate::sizeHint(option, index);
        const int kind = index.data(KindRole).toInt();
        hint.setHeight(kind == GroupKind ? GroupRowHeight : ConnectionRowHeight);
        return hint;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        switch (index.data(KindRole).toInt()) {
        case GroupKind:
            paintGroup(painter, option, index);
            break;
        case ConnectionKind:
            paintConnection(painter, option, index);
            break;
        default:
            QStyledItemDelegate::paint(painter, option, index);
            break;
        }
        painter->restore();
    }

private:
    void paintConnection(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
        const QRect rect = option.rect;
        const QRectF pill(rect.adjusted(2, 2, -8, -2));
        const bool selected = (option.state & QStyle::State_Selected) != 0U;
        const bool hovered = (option.state & QStyle::State_MouseOver) != 0U;

        QColor rowBackground(m_palette.mantle);
        if (selected) {
            rowBackground = QColor(m_palette.surface0);
            painter->setPen(Qt::NoPen);
            painter->setBrush(rowBackground);
            painter->drawRoundedRect(pill, 8.0, 8.0);
            const QRectF accent(pill.left() + 1.0, pill.top() + 7.0, 3.0, pill.height() - 14.0);
            painter->setBrush(QColor(m_palette.blue));
            painter->drawRoundedRect(accent, 1.5, 1.5);
        } else if (hovered) {
            rowBackground = QColor(m_palette.hoverRow);
            painter->setPen(Qt::NoPen);
            painter->setBrush(rowBackground);
            painter->drawRoundedRect(pill, 8.0, 8.0);
        }

        const QString proto = index.data(ProtoRole).toString().toUpper();
        QString colorName = index.data(ColorRole).toString();
        QColor connectionColor(colorName);
        if (!connectionColor.isValid()) {
            connectionColor = QColor(proto == QStringLiteral("RDP") ? m_palette.mauve : m_palette.blue);
        }

        const QRectF avatar(pill.left() + 8.0, rect.top() + ((rect.height() - AvatarSize) / 2.0), AvatarSize,
                            AvatarSize);
        QColor avatarBackground(connectionColor);
        avatarBackground.setAlphaF(m_light ? 0.22 : 0.15);
        painter->setPen(Qt::NoPen);
        painter->setBrush(avatarBackground);
        painter->drawRoundedRect(avatar, 8.0, 8.0);

        if (proto == QStringLiteral("RDP")) {
            QPen pen(connectionColor, 1.4);
            pen.setCapStyle(Qt::RoundCap);
            painter->setPen(pen);
            painter->setBrush(Qt::NoBrush);
            const QRectF monitor(avatar.left() + 8.0, avatar.top() + 8.5, avatar.width() - 16.0,
                                 avatar.height() - 20.0);
            painter->drawRoundedRect(monitor, 1.5, 1.5);
            const qreal baseY = monitor.bottom() + 3.5;
            painter->drawLine(QPointF(monitor.center().x(), monitor.bottom()), QPointF(monitor.center().x(), baseY));
            painter->drawLine(QPointF(monitor.center().x() - 3.5, baseY), QPointF(monitor.center().x() + 3.5, baseY));
        } else {
            QFont glyphFont(QStringLiteral("JetBrains Mono"));
            glyphFont.setStyleHint(QFont::Monospace);
            glyphFont.setPointSizeF(8.5);
            glyphFont.setWeight(QFont::DemiBold);
            painter->setFont(glyphFont);
            painter->setPen(connectionColor);
            painter->drawText(avatar, Qt::AlignCenter, QStringLiteral(">_"));
        }

        const Reachability reach = reachabilityOf(index.data(ReachabilityRole));
        const bool active = index.data(ActiveRole).toBool();
        QColor badgeColor;
        if (active) {
            badgeColor = QColor(m_palette.green);
        } else {
            switch (reach) {
            case Reachability::Reachable:
                badgeColor = QColor(m_palette.green);
                break;
            case Reachability::Unverified:
                badgeColor = QColor(m_palette.peach);
                break;
            case Reachability::Unreachable:
                badgeColor = QColor(m_palette.red);
                break;
            case Reachability::Mismatch:
                badgeColor = QColor(m_palette.mauve);
                break;
            case Reachability::Unknown:
                // Invalid colour: no badge until the first check.
                break;
            }
        }
        if (badgeColor.isValid()) {
            const qreal cx = avatar.right() - 1.5;
            const qreal cy = avatar.bottom() - 1.5;
            painter->setPen(Qt::NoPen);
            painter->setBrush(rowBackground);
            painter->drawEllipse(QPointF(cx, cy), 6.0, 6.0);
            painter->setBrush(badgeColor);
            painter->drawEllipse(QPointF(cx, cy), 3.8, 3.8);
        }

        QFont nameFont = option.font;
        if (nameFont.pointSizeF() > 0) {
            nameFont.setPointSizeF(nameFont.pointSizeF() + 0.5);
        }
        nameFont.setWeight(QFont::DemiBold);
        const QFontMetrics nameMetrics(nameFont);

        QFont metaFont(QStringLiteral("JetBrains Mono"));
        metaFont.setStyleHint(QFont::Monospace);
        metaFont.setPointSizeF(qMax(7.0, nameFont.pointSizeF() - 3.0));
        const QFontMetrics metaMetrics(metaFont);

        QFont chipFont(QStringLiteral("JetBrains Mono"));
        chipFont.setStyleHint(QFont::Monospace);
        chipFont.setPointSizeF(7.5);
        chipFont.setWeight(QFont::DemiBold);
        const QFontMetrics chipMetrics(chipFont);

        const qreal rightLimit = pill.right() - 8.0;
        const QString chipText = proto.isEmpty() ? QStringLiteral("SSH") : proto;
        const QRectF chip(rightLimit - chipMetrics.horizontalAdvance(chipText) - 12.0, rect.top() + 8.0,
                          chipMetrics.horizontalAdvance(chipText) + 12.0, chipMetrics.height() + 3.0);
        QColor chipBackground(proto == QStringLiteral("RDP") ? m_palette.mauve : m_palette.blue);
        painter->setPen(Qt::NoPen);
        QColor chipFill = chipBackground;
        chipFill.setAlphaF(0.12);
        painter->setBrush(chipFill);
        painter->drawRoundedRect(chip, 6.0, 6.0);
        painter->setFont(chipFont);
        painter->setPen(chipBackground);
        painter->drawText(chip, Qt::AlignCenter, chipText);

        const bool pinned = index.data(PinnedRole).toBool();
        const bool review = index.data(ReviewRole).toInt() > 0;
        const qreal textX = avatar.right() + 10.0;
        qreal nameLimit = chip.left() - 8.0;
        if (pinned) {
            nameLimit -= 16.0;
        }
        if (review) {
            nameLimit -= 16.0;
        }
        if (active) {
            nameLimit -= 14.0;
        }

        const qreal contentHeight = nameMetrics.height() + 1.0 + metaMetrics.height();
        const qreal top = rect.top() + ((rect.height() - contentHeight) / 2.0);
        const qreal nameBaseline = top + nameMetrics.ascent();
        const qreal metaBaseline = top + nameMetrics.height() + 1.0 + metaMetrics.ascent();

        const QString name = index.data(Qt::DisplayRole).toString();
        const QString elidedName =
            nameMetrics.elidedText(name, Qt::ElideRight, qMax(20, static_cast<int>(nameLimit - textX)));
        const bool offline = (reach == Reachability::Unreachable || reach == Reachability::Mismatch) && !active;
        painter->setFont(nameFont);
        painter->setPen(QColor(offline ? m_palette.subtext0 : m_palette.text));
        painter->drawText(QPointF(textX, nameBaseline), elidedName);

        qreal cursorX = textX + nameMetrics.horizontalAdvance(elidedName);
        if (pinned) {
            const QPixmap star = themedPixmap(QStringLiteral("star"), m_palette.yellow, 11);
            const qreal starY = nameBaseline - (nameMetrics.ascent() / 2.0) - 5.0;
            painter->drawPixmap(QPointF(cursorX + 5.0, starY), star);
            cursorX += 16.0;
        }
        if (review) {
            const QPixmap alert = themedPixmap(QStringLiteral("alert-triangle"), m_palette.peach, 11);
            const qreal alertY = nameBaseline - (nameMetrics.ascent() / 2.0) - 5.0;
            painter->drawPixmap(QPointF(cursorX + 5.0, alertY), alert);
            cursorX += 16.0;
        }
        if (active) {
            const qreal dotX = cursorX + 8.0;
            const qreal dotY = nameBaseline - (nameMetrics.ascent() / 2.0) + 1.0;
            QColor glow(m_palette.green);
            glow.setAlphaF(0.35);
            painter->setPen(Qt::NoPen);
            painter->setBrush(glow);
            painter->drawEllipse(QPointF(dotX, dotY), 4.5, 4.5);
            painter->setBrush(QColor(m_palette.green));
            painter->drawEllipse(QPointF(dotX, dotY), 2.8, 2.8);
        }

        const QString host = index.data(HostRole).toString();
        const QString user = index.data(UserRole).toString();
        const QString meta = user.isEmpty() ? host : QStringLiteral("%1 · %2").arg(host, user);
        const QString elidedMeta =
            metaMetrics.elidedText(meta, Qt::ElideRight, qMax(20, static_cast<int>(rightLimit - textX)));
        painter->setFont(metaFont);
        painter->setPen(QColor(m_palette.overlay0));
        painter->drawText(QPointF(textX, metaBaseline), elidedMeta);
    }

    void paintGroup(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
        const QRect rect = option.rect;
        const QRectF pill(rect.adjusted(2, 1, -8, -1));
        const bool hovered = (option.state & (QStyle::State_Selected | QStyle::State_MouseOver)) != 0U;
        if (hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(m_palette.hoverRow));
            painter->drawRoundedRect(pill, 6.0, 6.0);
        }

        const qreal centerY = rect.top() + (rect.height() / 2.0);
        QColor chevron(m_palette.subtext0);
        chevron.setAlphaF(0.7);
        painter->setPen(Qt::NoPen);
        painter->setBrush(chevron);
        const qreal cx = pill.left() + 12.0;
        const qreal s = 3.5;
        const bool expanded = index.data(ExpandedRole).toBool();
        QPolygonF triangle;
        if (expanded) {
            triangle << QPointF(cx - s, centerY - (s / 1.5)) << QPointF(cx + s, centerY - (s / 1.5))
                     << QPointF(cx, centerY + s);
        } else {
            triangle << QPointF(cx - (s / 1.5), centerY - s) << QPointF(cx + s, centerY)
                     << QPointF(cx - (s / 1.5), centerY + s);
        }
        painter->drawPolygon(triangle);

        QFont nameFont = option.font;
        nameFont.setPointSizeF(qMax(8.0, nameFont.pointSizeF() - 1.0));
        nameFont.setWeight(QFont::DemiBold);
        nameFont.setLetterSpacing(QFont::AbsoluteSpacing, 1.0);
        const QFontMetrics nameMetrics(nameFont);
        const QString name = index.data(GroupNameRole).toString().toUpper();
        QColor groupColor(index.data(GroupColorRole).toString());
        if (!groupColor.isValid()) {
            groupColor = QColor(m_palette.subtext0);
        }
        painter->setFont(nameFont);
        painter->setPen(groupColor);
        painter->drawText(QPointF(cx + 10.0, centerY + (nameMetrics.ascent() / 2.0) - 1.0), name);

        const int count = index.data(CountRole).toInt();
        if (count > 0) {
            QFont chipFont(QStringLiteral("JetBrains Mono"));
            chipFont.setStyleHint(QFont::Monospace);
            chipFont.setPointSizeF(7.0);
            const QFontMetrics chipMetrics(chipFont);
            const int online = index.data(OnlineCountRole).toInt();
            const QString label = QStringLiteral("%1/%2").arg(online).arg(count);
            const qreal textWidth = chipMetrics.horizontalAdvance(label);
            const qreal chipHeight = chipMetrics.height() + 3.0;
            const QRectF chip(pill.right() - textWidth - 18.0, centerY - (chipHeight / 2.0), textWidth + 14.0,
                              chipHeight);
            const QColor accent(online > 0 ? m_palette.green : m_palette.overlay0);
            QColor chipFill = accent;
            chipFill.setAlphaF(0.13);
            painter->setPen(Qt::NoPen);
            painter->setBrush(chipFill);
            painter->drawRoundedRect(chip, chipHeight / 2.0, chipHeight / 2.0);
            painter->setFont(chipFont);
            painter->setPen(accent);
            painter->drawText(chip, Qt::AlignCenter, label);
        }
    }

    Palette m_palette;
    bool m_light = false;
};

ConnectionListWidget::ConnectionListWidget(QWidget *parent)
    : QWidget(parent)
    , m_palette(mochaPalette()) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_header = new QWidget(this);
    auto *header = m_header;
    header->setObjectName(QStringLiteral("sidebarHeader"));
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(10, 8, 10, 8);
    m_title = new QLabel(QStringLiteral("Connessioni"), header);
    m_title->setObjectName(QStringLiteral("sidebarTitle"));
    QFont titleFont;
    titleFont.setBold(true);
    m_title->setFont(titleFont);
    headerLayout->addWidget(m_title);
    headerLayout->addStretch();
    m_addButton = new QPushButton(header);
    m_addButton->setObjectName(QStringLiteral("addButton"));
    m_addButton->setFixedSize(26, 26);
    m_addButton->setCursor(Qt::PointingHandCursor);
    m_addButton->setToolTip(QStringLiteral("Nuova connessione (Ctrl+N)"));
    m_addButton->setIcon(themedIcon(QStringLiteral("plus"), m_palette.blue, 14));
    m_addButton->setIconSize(QSize(14, 14));
    headerLayout->addWidget(m_addButton);
    layout->addWidget(header);

    m_toolbar = new QWidget(this);
    auto *toolbar = m_toolbar;
    toolbar->setObjectName(QStringLiteral("sidebarToolbar"));
    auto *toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(10, 4, 10, 8);
    toolbarLayout->setSpacing(6);
    // Segmented control SSH/RDP (independent, combinable toggles).
    m_segProto = new QWidget(toolbar);
    m_segProto->setObjectName(QStringLiteral("segProto"));
    m_segProto->setAttribute(Qt::WA_StyledBackground, true);
    m_segProto->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *segLayout = new QHBoxLayout(m_segProto);
    segLayout->setContentsMargins(2, 2, 2, 2);
    segLayout->setSpacing(2);
    m_sshFilter = new QPushButton(QStringLiteral("SSH"), m_segProto);
    m_sshFilter->setObjectName(QStringLiteral("filterButton"));
    m_sshFilter->setCheckable(true);
    m_sshFilter->setFixedHeight(20);
    m_sshFilter->setCursor(Qt::PointingHandCursor);
    m_sshFilter->setToolTip(QStringLiteral("Mostra solo SSH"));
    m_rdpFilter = new QPushButton(QStringLiteral("RDP"), m_segProto);
    m_rdpFilter->setObjectName(QStringLiteral("filterButton"));
    m_rdpFilter->setCheckable(true);
    m_rdpFilter->setFixedHeight(20);
    m_rdpFilter->setCursor(Qt::PointingHandCursor);
    m_rdpFilter->setToolTip(QStringLiteral("Mostra solo RDP"));
    segLayout->addWidget(m_sshFilter);
    segLayout->addWidget(m_rdpFilter);
    m_onlineFilter = new QPushButton(QStringLiteral("Online"), toolbar);
    m_onlineFilter->setObjectName(QStringLiteral("filterButton"));
    m_onlineFilter->setCheckable(true);
    m_onlineFilter->setFixedHeight(24);
    m_onlineFilter->setCursor(Qt::PointingHandCursor);
    m_onlineFilter->setToolTip(QStringLiteral("Mostra solo connessioni raggiungibili"));
    m_openAllButton = new QPushButton(toolbar);
    m_openAllButton->setObjectName(QStringLiteral("openAllButton"));
    m_openAllButton->setFixedHeight(24);
    m_openAllButton->setCursor(Qt::PointingHandCursor);
    m_openAllButton->setToolTip(QStringLiteral("Apri shell per tutte le connessioni SSH raggiungibili"));
    m_openAllButton->setIcon(themedIcon(QStringLiteral("play"), m_palette.green, 11));
    m_openAllButton->setIconSize(QSize(11, 11));
    m_onlineFilter->setIcon(QIcon(dotPixmap(m_palette.green)));
    m_onlineFilter->setIconSize(QSize(10, 10));
    for (QPushButton *button : {m_sshFilter, m_rdpFilter, m_onlineFilter, m_openAllButton}) {
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }
    toolbarLayout->addWidget(m_segProto);
    toolbarLayout->addStretch();
    toolbarLayout->addWidget(m_openAllButton);
    toolbarLayout->addWidget(m_onlineFilter);
    layout->addWidget(toolbar);

    m_searchWrap = new QWidget(this);
    auto *searchWrap = m_searchWrap;
    auto *searchLayout = new QHBoxLayout(searchWrap);
    searchLayout->setContentsMargins(10, 0, 10, 10);
    m_search = new QLineEdit(searchWrap);
    m_search->setObjectName(QStringLiteral("searchInput"));
    m_search->setPlaceholderText(QStringLiteral("Cerca connessioni…"));
    m_search->setClearButtonEnabled(true);
    m_searchIconAction =
        m_search->addAction(themedIcon(QStringLiteral("search"), m_palette.overlay0, 13), QLineEdit::LeadingPosition);
    searchLayout->addWidget(m_search);
    layout->addWidget(searchWrap);

    auto *tree = new ConnectionTree(this);
    m_tree = tree;
    m_tree->setObjectName(QStringLiteral("connectionTree"));
    m_tree->setHeaderHidden(true);
    m_tree->setRootIsDecorated(false);
    m_tree->setAlternatingRowColors(false);
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tree->setExpandsOnDoubleClick(false);
    m_tree->setIndentation(10);
    m_tree->setMouseTracking(true);
    m_tree->setUniformRowHeights(false);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->setDragEnabled(true);
    m_tree->setAcceptDrops(true);
    m_tree->viewport()->setAcceptDrops(true);
    m_tree->setDragDropMode(QAbstractItemView::DragDrop);
    m_tree->setDefaultDropAction(Qt::MoveAction);
    tree->connectionDropped = [this](qint64 id, qint64 groupId) {
        if (m_snapshot.groups.isEmpty() && groupId < 0) {
            return;
        }
        emit moveToGroupRequested(id, groupId);
    };
    m_tree->viewport()->setAttribute(Qt::WA_Hover, true);
    m_delegate = new ConnectionItemDelegate(m_tree);
    m_delegate->setPalette(m_palette);
    m_tree->setItemDelegate(m_delegate);
    QPalette treePalette = m_tree->palette();
    treePalette.setColor(QPalette::Highlight, Qt::transparent);
    m_tree->setPalette(treePalette);
    layout->addWidget(m_tree, 1);

    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &) { applyFilters(); });
    connect(m_sshFilter, &QPushButton::toggled, this, [this](bool) { applyFilters(); });
    connect(m_rdpFilter, &QPushButton::toggled, this, [this](bool) { applyFilters(); });
    connect(m_onlineFilter, &QPushButton::toggled, this, [this](bool) { applyFilters(); });
    connect(m_tree, &QTreeWidget::itemClicked, this, &ConnectionListWidget::onItemClicked);
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, &ConnectionListWidget::onItemDoubleClicked);
    connect(m_tree, &QTreeWidget::customContextMenuRequested, this, &ConnectionListWidget::showContextMenu);
    connect(m_tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *item) {
        if (m_rebuilding || item == nullptr || item->data(0, KindRole).toInt() != GroupKind) {
            return;
        }
        const qint64 id = item->data(0, IdRole).toLongLong();
        m_collapsed.remove(id);
        item->setData(0, ExpandedRole, true);
        emit groupCollapsedChanged(id, false);
    });
    connect(m_tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem *item) {
        if (m_rebuilding || item == nullptr || item->data(0, KindRole).toInt() != GroupKind) {
            return;
        }
        const qint64 id = item->data(0, IdRole).toLongLong();
        m_collapsed.insert(id);
        item->setData(0, ExpandedRole, false);
        emit groupCollapsedChanged(id, true);
    });
    connect(m_addButton, &QPushButton::clicked, this, &ConnectionListWidget::newConnectionRequested);
    connect(m_openAllButton, &QPushButton::clicked, this, &ConnectionListWidget::openAllRequested);
    applyChromeStyles();
}

void ConnectionListWidget::setSnapshot(const Snapshot &snapshot) {
    m_snapshot = snapshot;
    rebuild();
}

void ConnectionListWidget::applyPalette(const Palette &palette) {
    m_palette = palette;
    if (m_delegate != nullptr) {
        m_delegate->setPalette(palette);
    }
    if (m_addButton != nullptr) {
        m_addButton->setIcon(themedIcon(QStringLiteral("plus"), palette.blue, 14));
    }
    if (m_searchIconAction != nullptr) {
        m_searchIconAction->setIcon(themedIcon(QStringLiteral("search"), palette.overlay0, 13));
    }
    if (m_openAllButton != nullptr) {
        m_openAllButton->setIcon(themedIcon(QStringLiteral("play"), palette.green, 11));
    }
    if (m_onlineFilter != nullptr) {
        m_onlineFilter->setIcon(QIcon(dotPixmap(palette.green)));
    }
    applyChromeStyles();
    m_tree->viewport()->update();
}

void ConnectionListWidget::applyChromeStyles() {
    const Palette &p = m_palette;
    const auto rgba = [](const QString &hex, double alpha) {
        const QColor c(hex);
        return QStringLiteral("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(alpha);
    };
    const QString mantleBg = QStringLiteral("background-color: %1;").arg(p.mantle);
    m_header->setStyleSheet(mantleBg);
    m_toolbar->setStyleSheet(mantleBg);
    m_searchWrap->setStyleSheet(mantleBg);
    m_title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(p.text));
    m_addButton->setStyleSheet(QStringLiteral("QPushButton { background-color: %1; color: %2; border: none;"
                                              " border-radius: 7px; font-size: 16px; font-weight: 600;"
                                              " padding: 0px; margin: 0px; }"
                                              " QPushButton:hover { background-color: %3; }")
                                   .arg(rgba(p.blue, 0.14), p.blue, rgba(p.blue, 0.28)));
    m_segProto->setStyleSheet(QStringLiteral("QWidget#segProto { background-color: %1; border: 1px solid %2;"
                                             " border-radius: 12px; }")
                                  .arg(p.base, p.surface0));
    const auto segCss = [&](const QString &color) {
        return QStringLiteral("QPushButton { background-color: transparent; color: %1; border: none;"
                              " border-radius: 10px; padding: 0px 10px; min-width: 26px;"
                              " font-size: 11px; font-weight: 600; letter-spacing: 0.5px; }"
                              " QPushButton:hover { color: %2; }"
                              " QPushButton:checked { background-color: %3; color: %4; }")
            .arg(p.overlay0, p.subtext0, rgba(color, 0.20), color);
    };
    m_sshFilter->setStyleSheet(segCss(p.blue));
    m_rdpFilter->setStyleSheet(segCss(p.mauve));
    m_onlineFilter->setStyleSheet(
        QStringLiteral("QPushButton { background-color: transparent; color: %1;"
                       " border: 1px solid %2; border-radius: 12px; padding: 0px 10px;"
                       " min-width: 48px; font-size: 11px; font-weight: 600; }"
                       " QPushButton:hover { border-color: %3; }"
                       " QPushButton:checked { background-color: %4;"
                       " border: 1px solid %5; color: %6; }")
            .arg(p.subtext0, p.surface1, p.surface2, rgba(p.green, 0.12), rgba(p.green, 0.40), p.green));
    m_openAllButton->setStyleSheet(QStringLiteral("QPushButton { background-color: transparent; color: %1;"
                                                  " border: 1px solid %2; border-radius: 12px; padding: 0px 10px;"
                                                  " min-width: 14px; font-size: 11px; font-weight: 600; }"
                                                  " QPushButton:hover { background-color: %3; border-color: %4; }")
                                       .arg(p.green, p.surface1, rgba(p.green, 0.12), rgba(p.green, 0.40)));
    m_search->setStyleSheet(QStringLiteral("QLineEdit { background-color: %1; border: 1px solid %2;"
                                           " border-radius: 8px; padding: 6px 8px; color: %3; }"
                                           " QLineEdit:hover { border-color: %4; }"
                                           " QLineEdit:focus { border-color: %5; }")
                                .arg(p.base, p.surface0, p.text, p.surface1, p.blue));

    // Remmona: setMinimumWidth(180) (main_window.py:183). Also never below what
    // the header/toolbar rows need, so the buttons cannot overlap. Polish first:
    // the stylesheets above change the buttons' size hints.
    for (QWidget *row : {m_header, m_toolbar}) {
        row->ensurePolished();
        const QList<QWidget *> children = row->findChildren<QWidget *>();
        for (QWidget *child : children) {
            child->ensurePolished();
        }
        row->layout()->invalidate();
    }
    const int needed = qMax(m_header->layout()->minimumSize().width(), m_toolbar->layout()->minimumSize().width());
    setMinimumWidth(qMax(180, needed));
}

void ConnectionListWidget::focusSearch() {
    m_search->setFocus(Qt::ShortcutFocusReason);
    m_search->selectAll();
}

qint64 ConnectionListWidget::selectedConnectionId() const {
    const QTreeWidgetItem *item = m_tree->currentItem();
    if (item == nullptr || item->data(0, KindRole).toInt() != ConnectionKind) {
        return -1;
    }
    return item->data(0, IdRole).toLongLong();
}

void ConnectionListWidget::selectConnection(qint64 id) {
    QTreeWidgetItem *item = m_items.value(id, nullptr);
    if (item == nullptr) {
        return;
    }
    m_tree->setCurrentItem(item);
    m_tree->scrollToItem(item);
}

void ConnectionListWidget::updateGroupBadges() {
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *group = m_tree->topLevelItem(i);
        if (group->data(0, KindRole).toInt() != GroupKind) {
            continue;
        }
        int online = 0;
        int total = 0;
        for (int j = 0; j < group->childCount(); ++j) {
            QTreeWidgetItem *child = group->child(j);
            if (child->data(0, KindRole).toInt() != ConnectionKind) {
                continue;
            }
            ++total;
            if (child->data(0, ActiveRole).toBool() ||
                isOnlineStatus(reachabilityOf(child->data(0, ReachabilityRole)))) {
                ++online;
            }
        }
        group->setData(0, CountRole, total);
        group->setData(0, OnlineCountRole, online);
    }
}

void ConnectionListWidget::setReachability(const QVector<ReachabilityEvent> &events) {
    // The checker re-reports every target each round; most events change nothing.
    bool changed = false;
    for (const auto &[id, status] : events) {
        if (m_reachability.value(id, Reachability::Unknown) == status) {
            continue;
        }
        changed = true;
        m_reachability[id] = status;
        if (QTreeWidgetItem *item = m_items.value(id, nullptr)) {
            item->setData(0, ReachabilityRole, static_cast<int>(status));
            updateTooltip(item);
        }
    }
    if (!changed) {
        return;
    }
    updateGroupBadges();
    m_tree->viewport()->update();
    if (m_onlineFilter->isChecked()) {
        applyFilters();
    }
}

void ConnectionListWidget::setCollapsedGroups(const QSet<qint64> &collapsed) { m_collapsed = collapsed; }

void ConnectionListWidget::setTmuxDefault(const bool enabled) { m_tmuxDefault = enabled; }

void ConnectionListWidget::setConnectionStatus(qint64 id, bool active) {
    if (active) {
        m_active.insert(id);
    } else {
        m_active.remove(id);
    }
    if (QTreeWidgetItem *item = m_items.value(id, nullptr)) {
        item->setData(0, ActiveRole, active);
    }
    updateGroupBadges();
    m_tree->viewport()->update();
    if (m_onlineFilter->isChecked()) {
        applyFilters();
    }
}

QSet<qint64> ConnectionListWidget::onlineConnectionIds() const {
    QSet<qint64> ids;
    for (auto it = m_reachability.constBegin(); it != m_reachability.constEnd(); ++it) {
        if (isOnlineStatus(it.value())) {
            ids.insert(it.key());
        }
    }
    ids.unite(m_active);
    return ids;
}

QSet<qint64> ConnectionListWidget::unverifiedConnectionIds() const {
    QSet<qint64> ids;
    for (auto it = m_reachability.constBegin(); it != m_reachability.constEnd(); ++it) {
        if (it.value() == Reachability::Unverified && !m_active.contains(it.key())) {
            ids.insert(it.key());
        }
    }
    return ids;
}

QSet<qint64> ConnectionListWidget::mismatchConnectionIds() const {
    QSet<qint64> ids;
    for (auto it = m_reachability.constBegin(); it != m_reachability.constEnd(); ++it) {
        if (it.value() == Reachability::Mismatch) {
            ids.insert(it.key());
        }
    }
    return ids;
}

QString ConnectionListWidget::groupColor(const GroupRecord &group, int index) const {
    if (!group.color.isEmpty() && group.color != QStringLiteral("#89b4fa")) {
        return group.color;
    }
    const std::array colors = {
        m_palette.lavender, m_palette.sky, m_palette.green,    m_palette.peach,
        m_palette.mauve,    m_palette.red, m_palette.sapphire, m_palette.yellow,
    };
    return colors[static_cast<size_t>(index) % colors.size()];
}

void ConnectionListWidget::rebuild() {
    m_rebuilding = true;
    m_tree->clear();
    m_items.clear();

    QHash<qint64, GroupRecord> groups;
    for (const GroupRecord &group : std::as_const(m_snapshot.groups)) {
        groups.insert(group.id, group);
    }

    QHash<qint64, QTreeWidgetItem *> groupItems;
    int groupIndex = 0;
    for (const GroupRecord &group : std::as_const(m_snapshot.groups)) {
        auto *item = new QTreeWidgetItem(m_tree);
        item->setData(0, KindRole, GroupKind);
        item->setData(0, IdRole, group.id);
        item->setData(0, GroupNameRole, group.name);
        item->setData(0, GroupColorRole, groupColor(group, groupIndex));
        item->setFlags(Qt::ItemIsEnabled);
        groupItems.insert(group.id, item);
        groupIndex++;
    }

    bool hasUngrouped = false;
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        if (!groups.contains(connection.group)) {
            hasUngrouped = true;
            break;
        }
    }
    if (hasUngrouped || m_snapshot.groups.isEmpty()) {
        auto *item = new QTreeWidgetItem(m_tree);
        item->setData(0, KindRole, GroupKind);
        item->setData(0, IdRole, static_cast<qint64>(-1));
        item->setData(0, GroupNameRole, QStringLiteral("Senza gruppo"));
        item->setData(0, GroupColorRole, m_palette.subtext0);
        item->setFlags(Qt::ItemIsEnabled);
        groupItems.insert(-1, item);
    }

    QHash<qint64, int> groupCounts;
    QHash<qint64, int> groupOnlineCounts;
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        const qint64 groupId = groups.contains(connection.group) ? connection.group : -1;
        QTreeWidgetItem *parent = groupItems.value(groupId, nullptr);
        if (parent == nullptr) {
            continue;
        }
        auto *item = new QTreeWidgetItem(parent);
        item->setText(0, connection.name);
        item->setData(0, KindRole, ConnectionKind);
        item->setData(0, IdRole, connection.id);
        item->setData(0, HostRole, connection.host);
        item->setData(0, UserRole, connection.username);
        item->setData(0, ProtoRole, connection.connectionType.toUpper());
        item->setData(0, ColorRole, connection.color);
        item->setData(0, PinnedRole, connection.pinned);
        item->setData(0, GroupNameRole, groups.value(groupId).name);
        // Unknown until the first check: no badge.
        item->setData(0, ReachabilityRole, static_cast<int>(m_reachability.value(connection.id)));
        item->setData(0, ActiveRole, m_active.contains(connection.id));
        item->setData(0, ReviewRole, static_cast<int>(connection.reviewMarks.size()));
        QString tooltip = QStringLiteral("%1  %2@%3:%4")
                              .arg(connection.connectionType.toUpper(), connection.username, connection.host)
                              .arg(connection.port);
        if (!connection.reviewMarks.isEmpty()) {
            tooltip +=
                QStringLiteral("\n\nDa verificare (apri Modifica):\n%1").arg(reviewSummary(connection.reviewMarks));
        }
        item->setData(0, BaseTooltipRole, tooltip);
        updateTooltip(item);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        m_items.insert(connection.id, item);
        groupCounts[groupId] += 1;
        if (m_active.contains(connection.id) || isOnlineStatus(m_reachability.value(connection.id))) {
            groupOnlineCounts[groupId] += 1;
        }
    }

    for (auto it = groupItems.constBegin(); it != groupItems.constEnd(); ++it) {
        it.value()->setData(0, CountRole, groupCounts.value(it.key(), 0));
        it.value()->setData(0, OnlineCountRole, groupOnlineCounts.value(it.key(), 0));
        const bool expanded = !m_collapsed.contains(it.key());
        it.value()->setData(0, ExpandedRole, expanded);
        it.value()->setExpanded(expanded);
    }
    m_rebuilding = false;
    applyFilters();
}

void ConnectionListWidget::updateTooltip(QTreeWidgetItem *item) {
    const QString status = statusText(reachabilityOf(item->data(0, ReachabilityRole)));
    const QString base = item->data(0, BaseTooltipRole).toString();
    item->setToolTip(0, status.isEmpty() ? base : QStringLiteral("%1\n%2").arg(base, status));
}

bool ConnectionListWidget::connectionMatches(const QTreeWidgetItem *item, const QString &query) {
    if (query.isEmpty()) {
        return true;
    }
    const QString haystack = QStringLiteral("%1 %2 %3 %4")
                                 .arg(item->text(0), item->data(0, HostRole).toString(),
                                      item->data(0, UserRole).toString(), item->data(0, GroupNameRole).toString())
                                 .toLower();
    return std::ranges::all_of(query.split(QLatin1Char(' '), Qt::SkipEmptyParts),
                               [&haystack](const QString &token) { return haystack.contains(token); });
}

void ConnectionListWidget::applyFilters() {
    const QString query = m_search->text().trimmed().toLower();
    const bool ssh = m_sshFilter->isChecked();
    const bool rdp = m_rdpFilter->isChecked();
    const bool onlineOnly = m_onlineFilter->isChecked();
    const bool filteringProtocol = ssh || rdp;

    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *group = m_tree->topLevelItem(i);
        int visible = 0;
        for (int j = 0; j < group->childCount(); ++j) {
            QTreeWidgetItem *connection = group->child(j);
            const QString proto = connection->data(0, ProtoRole).toString();
            const Reachability reach = reachabilityOf(connection->data(0, ReachabilityRole));
            const bool active = connection->data(0, ActiveRole).toBool();
            const bool protoMatches = !filteringProtocol || (ssh && proto == QStringLiteral("SSH")) ||
                (rdp && proto == QStringLiteral("RDP"));
            const bool onlineMatches = !onlineOnly || active || isOnlineStatus(reach);
            const bool match = protoMatches && onlineMatches && connectionMatches(connection, query);
            connection->setHidden(!match);
            if (match) {
                visible++;
            }
        }
        group->setHidden(visible == 0);
        if (visible > 0 && !m_collapsed.contains(group->data(0, IdRole).toLongLong())) {
            group->setExpanded(true);
        }
    }
}

void ConnectionListWidget::onItemClicked(QTreeWidgetItem *item, int /*unused*/) {
    if (item != nullptr && item->data(0, KindRole).toInt() == ConnectionKind) {
        emit connectionSelected(item->data(0, IdRole).toLongLong());
    }
}

void ConnectionListWidget::onItemDoubleClicked(QTreeWidgetItem *item, int /*unused*/) {
    if (item != nullptr && item->data(0, KindRole).toInt() == ConnectionKind) {
        const qint64 id = item->data(0, IdRole).toLongLong();
        // Opening a connection can run a modal prompt; rebuilds triggered from
        // nested event loops delete tree items. Defer so Qt finishes handling
        // the double click before the item can disappear.
        QTimer::singleShot(0, this, [this, id] { emit connectionActivated(id); });
    }
}

void ConnectionListWidget::showContextMenu(const QPoint &position) {
    QTreeWidgetItem *item = m_tree->itemAt(position);
    QMenu menu(this);

    const int kind = item != nullptr ? item->data(0, KindRole).toInt() : 0;
    switch (kind) {
    case ConnectionKind: {
        const qint64 id = item->data(0, IdRole).toLongLong();
        const bool pinned = item->data(0, PinnedRole).toBool();

        QAction *connectAction =
            menu.addAction(themedIcon(QStringLiteral("play"), m_palette.green, 15), QStringLiteral("Connetti"));
        connect(connectAction, &QAction::triggered, this, [this, id] { emit connectionActivated(id); });
        if (item->data(0, ProtoRole).toString() != QStringLiteral("RDP")) {
            const bool tmux = !m_tmuxDefault;
            QAction *tmuxAction =
                menu.addAction(themedIcon(QStringLiteral("play"), m_palette.subtext0, 15),
                               tmux ? QStringLiteral("Apri con tmux") : QStringLiteral("Apri senza tmux"));
            connect(tmuxAction, &QAction::triggered, this,
                    [this, id, tmux] { emit connectionActivatedWithTmux(id, tmux); });
        }
        QAction *sftpAction = menu.addAction(themedIcon(QStringLiteral("folder"), m_palette.subtext0, 15),
                                             QStringLiteral("Apri browser SFTP"));
        connect(sftpAction, &QAction::triggered, this, [this, id] { emit sftpRequested(id); });
        QAction *editAction =
            menu.addAction(themedIcon(QStringLiteral("pencil"), m_palette.subtext0, 15), QStringLiteral("Modifica"));
        connect(editAction, &QAction::triggered, this, [this, id] { emit editRequested(id); });
        QAction *duplicateAction =
            menu.addAction(themedIcon(QStringLiteral("copy"), m_palette.subtext0, 15), QStringLiteral("Duplica"));
        connect(duplicateAction, &QAction::triggered, this, [this, id] { emit duplicateRequested(id); });
        QAction *pinAction =
            menu.addAction(themedIcon(QStringLiteral("star"), m_palette.yellow, 15),
                           pinned ? QStringLiteral("Rimuovi dai preferiti") : QStringLiteral("Aggiungi ai preferiti"));
        connect(pinAction, &QAction::triggered, this, [this, id, pinned] { emit pinToggled(id, !pinned); });

        QMenu *moveMenu = menu.addMenu(themedIcon(QStringLiteral("folder-plus"), m_palette.subtext0, 15),
                                       QStringLiteral("Sposta in gruppo"));
        for (const GroupRecord &group : std::as_const(m_snapshot.groups)) {
            QAction *action = moveMenu->addAction(group.name);
            connect(action, &QAction::triggered, this,
                    [this, id, groupId = group.id] { emit moveToGroupRequested(id, groupId); });
        }
        QAction *noneAction = moveMenu->addAction(QStringLiteral("(Nessun gruppo)"));
        connect(noneAction, &QAction::triggered, this, [this, id] { emit moveToGroupRequested(id, -1); });

        menu.addSeparator();
        QAction *deleteAction =
            menu.addAction(themedIcon(QStringLiteral("trash"), m_palette.red, 15), QStringLiteral("Elimina"));
        connect(deleteAction, &QAction::triggered, this, [this, id] { emit deleteRequested(id); });
        break;
    }
    case GroupKind: {
        const qint64 groupId = item->data(0, IdRole).toLongLong();
        QAction *newConnection =
            menu.addAction(themedIcon(QStringLiteral("plus"), m_palette.blue, 15), QStringLiteral("Nuova connessione"));
        connect(newConnection, &QAction::triggered, this, &ConnectionListWidget::newConnectionRequested);
        QAction *newGroup = menu.addAction(themedIcon(QStringLiteral("folder-plus"), m_palette.subtext0, 15),
                                           QStringLiteral("Nuovo gruppo"));
        connect(newGroup, &QAction::triggered, this, &ConnectionListWidget::newGroupRequested);
        if (groupId >= 0) {
            menu.addSeparator();
            QAction *rename = menu.addAction(themedIcon(QStringLiteral("pencil"), m_palette.subtext0, 15),
                                             QStringLiteral("Rinomina gruppo"));
            connect(rename, &QAction::triggered, this, [this, groupId] { emit renameGroupRequested(groupId); });
            QAction *remove = menu.addAction(themedIcon(QStringLiteral("trash"), m_palette.red, 15),
                                             QStringLiteral("Elimina gruppo"));
            connect(remove, &QAction::triggered, this, [this, groupId] { emit deleteGroupRequested(groupId); });
        }
        break;
    }
    default: {
        QAction *newConnection =
            menu.addAction(themedIcon(QStringLiteral("plus"), m_palette.blue, 15), QStringLiteral("Nuova connessione"));
        connect(newConnection, &QAction::triggered, this, &ConnectionListWidget::newConnectionRequested);
        QAction *newGroup = menu.addAction(themedIcon(QStringLiteral("folder-plus"), m_palette.subtext0, 15),
                                           QStringLiteral("Nuovo gruppo"));
        connect(newGroup, &QAction::triggered, this, &ConnectionListWidget::newGroupRequested);
        break;
    }
    }

    menu.exec(m_tree->viewport()->mapToGlobal(position));
}
