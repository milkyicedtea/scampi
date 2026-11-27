#pragma once

#include <QHash>
#include <QPoint>
#include <QSet>
#include <QWidget>
#include <Qt>

#include "rust_bridge.hpp"
#include "theme.hpp"

class QAction;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class ConnectionItemDelegate;

enum ConnectionItemRole {
    IdRole = Qt::UserRole + 1,
    KindRole,
    HostRole,
    UserRole,
    ProtoRole,
    ColorRole,
    PinnedRole,
    GroupNameRole,
    GroupColorRole,
    CountRole,
    OnlineCountRole,
    ExpandedRole,
    ReachabilityRole,
    ActiveRole,
    ReviewRole,
    BaseTooltipRole,
};

enum ConnectionItemKind {
    GroupKind = 1,
    ConnectionKind = 2,
};

class ConnectionListWidget : public QWidget {
    Q_OBJECT

public:
    explicit ConnectionListWidget(QWidget *parent = nullptr);

    void setSnapshot(const Snapshot &snapshot);
    void applyPalette(const Palette &palette);
    void selectConnection(qint64 id);
    [[nodiscard]] qint64 selectedConnectionId() const;
    void focusSearch();
    // One poll's events: unchanged statuses are skipped, badges/filters run once.
    void setReachability(const QVector<ReachabilityEvent> &events);
    void setConnectionStatus(qint64 id, bool active);
    void setCollapsedGroups(const QSet<qint64> &collapsed);
    // Drives the SSH context-menu entry that opens a connection the other way
    // ("Apri senza tmux" when tmux is the default, "Apri con tmux" otherwise).
    void setTmuxDefault(bool enabled);
    // Reachable (verified or not) plus open sessions.
    [[nodiscard]] QSet<qint64> onlineConnectionIds() const;
    // Reachable SSH hosts without a saved host key, no open session.
    [[nodiscard]] QSet<qint64> unverifiedConnectionIds() const;
    [[nodiscard]] QSet<qint64> mismatchConnectionIds() const;

signals:
    void connectionSelected(qint64 id);
    void connectionActivated(qint64 id);
    // Opens the connection overriding the tmux setting for this terminal only.
    void connectionActivatedWithTmux(qint64 id, bool tmux);
    void sftpRequested(qint64 id);
    void newConnectionRequested();
    void newGroupRequested();
    void editRequested(qint64 id);
    void deleteRequested(qint64 id);
    void duplicateRequested(qint64 id);
    void pinToggled(qint64 id, bool pinned);
    void moveToGroupRequested(qint64 id, qint64 groupId);
    void renameGroupRequested(qint64 id);
    void deleteGroupRequested(qint64 id);
    void groupCollapsedChanged(qint64 id, bool collapsed);
    void openAllRequested();

private:
    void rebuild();
    void updateGroupBadges();
    static void updateTooltip(QTreeWidgetItem *item);
    void applyFilters();
    void onItemClicked(QTreeWidgetItem *item, int column);
    void onItemDoubleClicked(QTreeWidgetItem *item, int column);
    void showContextMenu(const QPoint &position);
    static bool connectionMatches(const QTreeWidgetItem *item, const QString &query);
    [[nodiscard]] QString groupColor(const GroupRecord &group, int index) const;
    void applyChromeStyles();

    QWidget *m_header = nullptr;
    QLabel *m_title = nullptr;
    QWidget *m_toolbar = nullptr;
    QWidget *m_segProto = nullptr;
    QWidget *m_searchWrap = nullptr;
    QLineEdit *m_search = nullptr;
    QAction *m_searchIconAction = nullptr;
    QPushButton *m_addButton = nullptr;
    QPushButton *m_sshFilter = nullptr;
    QPushButton *m_rdpFilter = nullptr;
    QPushButton *m_openAllButton = nullptr;
    QPushButton *m_onlineFilter = nullptr;
    QTreeWidget *m_tree = nullptr;
    ConnectionItemDelegate *m_delegate = nullptr;
    Snapshot m_snapshot;
    Palette m_palette;
    QHash<qint64, QTreeWidgetItem *> m_items;
    QHash<qint64, Reachability> m_reachability;
    QSet<qint64> m_active;
    QSet<qint64> m_collapsed;
    bool m_tmuxDefault = true;
    bool m_rebuilding = false;
};
