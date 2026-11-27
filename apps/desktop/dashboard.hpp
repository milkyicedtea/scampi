#pragma once

#include <QPointer>
#include <QSet>
#include <QVector>
#include <QWidget>

#include "rust_bridge.hpp"
#include "theme.hpp"

class QHBoxLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QTimer;
class QToolButton;
class FlowLayout;

// Tooltip of the Tailscale control for a state; shared by the menu-bar button
// and the dashboard chip, as in Remmona.
QString tailscaleTooltip(TailscaleState state);

struct SessionInfo {
    qint64 connectionId = 0;
    qint64 startedAt = 0;
    bool tmux = false;
};

class DashboardWidget : public QWidget {
    Q_OBJECT

public:
    explicit DashboardWidget(QWidget *parent = nullptr);

    void setSnapshot(const Snapshot &snapshot);
    // `online` includes `unverified` (reachable, host key not saved yet).
    void setReachability(const QSet<qint64> &online, const QSet<qint64> &unverified, const QSet<qint64> &mismatch);
    void setSessions(const QVector<SessionInfo> &sessions);
    void setNetworkInfo(const NetworkInfoRecord &network);
    void setChecking(bool checking);
    void refreshSessionDurations();
    void applyPalette(const Palette &palette);

signals:
    void connectionActivated(qint64 id);
    void dismissErrorRequested(qint64 id);
    void tailscaleToggleRequested();
    void newConnectionRequested();
    void shortcutsRequested();
    void refreshRequested();

private:
    void rebuild();
    void updateMetaLabel();
    void applyStaticStyles();
    [[nodiscard]] QString groupName(qint64 groupId) const;
    [[nodiscard]] QString groupColor(qint64 groupId, int index) const;
    void setSection(int index, const QString &title, int count, bool visible);
    // Card dot: green when verified or in session, orange when unverified.
    [[nodiscard]] QString onlineDot(qint64 id) const;

    Snapshot m_snapshot;
    Palette m_palette;
    QSet<qint64> m_online;
    QSet<qint64> m_unverified;
    QSet<qint64> m_mismatch;
    QVector<SessionInfo> m_sessions;
    NetworkInfoRecord m_network;
    bool m_hasNetwork = false;
    QHBoxLayout *m_chipLayout = nullptr;
    QToolButton *m_refreshButton = nullptr;
    QPixmap m_refreshIcon;
    QTimer *m_spinTimer = nullptr;
    qreal m_refreshAngle = 0.0;
    QPushButton *m_newButton = nullptr;
    QPushButton *m_shortcutsButton = nullptr;
    QLabel *m_appNameLabel = nullptr;
    QLabel *m_taglineLabel = nullptr;
    QLabel *m_metaLabel = nullptr;
    bool m_checking = false;
    QVector<QPointer<QLabel>> m_sessionDurationLabels;
    QVector<qint64> m_sessionStarts;
    QVector<QLabel *> m_sectionLabels;
    QVector<QWidget *> m_sectionHosts;
    QVector<FlowLayout *> m_flows;
    QScrollArea *m_scroll = nullptr;
};
