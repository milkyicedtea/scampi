#pragma once

#include <QCoroTask>
#include <QDialog>
#include <QJsonObject>
#include <QString>

#include "rust_bridge.hpp"

class QCheckBox;
class QComboBox;
class QLineEdit;
class QRadioButton;
class QTextEdit;
class QPushButton;

class BitwardenDialog : public QDialog {
    Q_OBJECT

public:
    explicit BitwardenDialog(const SettingsRecord &settings, QWidget *parent = nullptr);

    [[nodiscard]] bool cloud() const;
    [[nodiscard]] QString serverUrl() const;
    [[nodiscard]] QString email() const;

signals:
    // Emitted on success with the snapshot read after the sync.
    void syncCompleted(const Snapshot &snapshot);
    void syncFinished(bool ok, const QString &message);

private:
    void setupUi();
    QCoro::Task<> runSync();
    void setBusy(bool busy, const QString &message = {});

    QRadioButton *m_cloud = nullptr;
    QRadioButton *m_selfHosted = nullptr;
    QLineEdit *m_url = nullptr;
    QLineEdit *m_email = nullptr;
    QLineEdit *m_password = nullptr;
    QComboBox *m_method = nullptr;
    QLineEdit *m_twoFactorCode = nullptr;
    QPushButton *m_sync = nullptr;
    QTextEdit *m_log = nullptr;
    bool m_busy = false;
};
