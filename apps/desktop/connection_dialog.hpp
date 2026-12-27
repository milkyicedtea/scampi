#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QVector>

#include "rust_bridge.hpp"

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QFormLayout;
class QGroupBox;
class QLineEdit;
class QScrollArea;
class QSpinBox;
class QJsonArray;
class QLabel;
class QTextEdit;

class ConnectionDialog : public QDialog {
    Q_OBJECT

public:
    ConnectionDialog(const QVector<GroupRecord> &groups, const QVector<ConnectionRecord> &connections,
                     const QJsonObject &data, const QString &password, const QString &passphrase, qint64 editingId = 0,
                     QWidget *parent = nullptr, bool passphraseStored = false);

    [[nodiscard]] QJsonObject data() const;
    [[nodiscard]] QString password() const;
    [[nodiscard]] QString passphrase() const;
    [[nodiscard]] bool savePassword() const;
    [[nodiscard]] bool savePassphrase() const;

private:
    void setupUi(const QVector<GroupRecord> &groups, const QVector<ConnectionRecord> &connections, qint64 editingId);
    void populate(const QJsonObject &data);
    void updateVisibility();
    void validateAndAccept();
    void browseKey();
    void showReviewMarks(const QJsonArray &marks);
    void fitToScreen();

    QScrollArea *m_scroll = nullptr;
    QDialogButtonBox *m_buttons = nullptr;
    QFormLayout *m_destForm = nullptr;
    QFormLayout *m_credForm = nullptr;

    QComboBox *m_type = nullptr;
    QLineEdit *m_name = nullptr;
    QComboBox *m_group = nullptr;
    QComboBox *m_jumpHost = nullptr;
    QLineEdit *m_host = nullptr;
    QSpinBox *m_port = nullptr;
    QLineEdit *m_username = nullptr;
    QComboBox *m_auth = nullptr;
    QLineEdit *m_password = nullptr;
    QCheckBox *m_savePassword = nullptr;
    QLineEdit *m_keyPath = nullptr;
    QLineEdit *m_passphrase = nullptr;
    QCheckBox *m_savePassphrase = nullptr;
    QGroupBox *m_passwordGroup = nullptr;
    QGroupBox *m_keyGroup = nullptr;
    QGroupBox *m_agentGroup = nullptr;
    QGroupBox *m_rdpGroup = nullptr;
    QLineEdit *m_domain = nullptr;
    QComboBox *m_rdpNetwork = nullptr;
    QComboBox *m_rdpSecurity = nullptr;
    QCheckBox *m_rdpFullscreen = nullptr;
    QSpinBox *m_rdpWidth = nullptr;
    QSpinBox *m_rdpHeight = nullptr;
    QCheckBox *m_rdpCertIgnore = nullptr;
    QCheckBox *m_pinned = nullptr;
    QLineEdit *m_color = nullptr;
    QTextEdit *m_description = nullptr;
    QLabel *m_review = nullptr;
};
