#pragma once

#include <QPointer>
#include <QSet>
#include <QVector>
#include <QWidget>

#include "rust_bridge.h"
#include "theme.h"

class QHBoxLayout;
class QLabel;
class QProgressBar;
class QScrollArea;
class QToolButton;
class FlowLayout;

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
    void setReachability(const QSet<qint64> &online, const QSet<qint64> &unverified,
                         const QSet<qint64> &mismatch);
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

private:
    void rebuild();
    void updateMetaLabel();
    QString groupName(qint64 groupId) const;
    QString groupColor(qint64 groupId, int index) const;
    void setSection(int index, const QString &title, int count, bool visible);
    // Card dot: green when verified or in session, orange when unverified.
    QString onlineDot(qint64 id) const;

    Snapshot m_snapshot;
    Palette m_palette;
    QSet<qint64> m_online;
    QSet<qint64> m_unverified;
    QSet<qint64> m_mismatch;
    QVector<SessionInfo> m_sessions;
    NetworkInfoRecord m_network;
    QHBoxLayout *m_chipLayout = nullptr;
    QProgressBar *m_checkingBar = nullptr;
    QLabel *m_metaLabel = nullptr;
    bool m_checking = false;
    QVector<QPointer<QLabel>> m_sessionDurationLabels;
    QVector<qint64> m_sessionStarts;
    QVector<QLabel *> m_sectionLabels;
    QVector<QWidget *> m_sectionHosts;
    QVector<FlowLayout *> m_flows;
    QScrollArea *m_scroll = nullptr;
};
