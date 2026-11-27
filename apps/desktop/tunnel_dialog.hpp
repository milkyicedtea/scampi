#pragma once

#include <QCoroTask>
#include <QDialog>

#include "rust_bridge.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;
class QTableWidget;
class QTimer;

struct TunnelTarget {
    QString name;
    ScampiSsh *session = nullptr;
};

struct TunnelEntry {
    ScampiSsh *session = nullptr;
    QString targetName;
    int localPort = 0;
    QString remoteHost;
    int remotePort = 0;
    QString description;
    quint64 bytesIn = 0;
    quint64 bytesOut = 0;
};

class TunnelDialog : public QDialog {
    Q_OBJECT

public:
    explicit TunnelDialog(const QVector<TunnelTarget> &targets, QWidget *parent = nullptr);

private:
    void setupUi();
    QCoro::Task<> addTunnel();
    QCoro::Task<> removeTunnel();
    void refreshTable() const;
    void refreshTraffic();
    void copyPort() const;
    QCoro::Task<> restoreTunnels();
    // Fire-and-forget: a failure shows in the status line.
    QCoro::Task<> persistTunnels();

    QVector<TunnelTarget> m_targets;
    QVector<TunnelEntry> m_entries;
    QComboBox *m_target = nullptr;
    QSpinBox *m_localPort = nullptr;
    QLineEdit *m_remoteHost = nullptr;
    QSpinBox *m_remotePort = nullptr;
    QLineEdit *m_description = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_statsTimer = nullptr;
    bool m_busy = false;
};
