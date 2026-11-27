#include "bitwarden_dialog.hpp"

#include "rust_bridge.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QTextEdit>
#include <QVBoxLayout>

BitwardenDialog::BitwardenDialog(const SettingsRecord &settings, QWidget *parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Sincronizzazione Bitwarden"));
    setMinimumSize(560, 520);
    setModal(true);
    setupUi();
    m_cloud->setChecked(settings.bitwardenCloud);
    m_selfHosted->setChecked(!settings.bitwardenCloud);
    if (!settings.bitwardenUrl.isEmpty()) {
        m_url->setText(settings.bitwardenUrl);
    }
    m_email->setText(settings.bitwardenEmail);
    m_url->setEnabled(!settings.bitwardenCloud);
}

void BitwardenDialog::setupUi() {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);

    auto *form = new QFormLayout();
    auto *mode = new QHBoxLayout();
    m_cloud = new QRadioButton(QStringLiteral("Bitwarden cloud"), this);
    m_selfHosted = new QRadioButton(QStringLiteral("Self-hosted (Vaultwarden)"), this);
    m_selfHosted->setChecked(true);
    connect(m_cloud, &QRadioButton::toggled, this, [this](bool cloud) { m_url->setEnabled(!cloud); });
    mode->addWidget(m_cloud);
    mode->addWidget(m_selfHosted);
    mode->addStretch();
    form->addRow(QStringLiteral("Modalità:"), mode);

    m_url = new QLineEdit(QStringLiteral("https://"), this);
    m_url->setObjectName(QStringLiteral("bitwardenUrl"));
    form->addRow(QStringLiteral("URL server:"), m_url);
    m_email = new QLineEdit(this);
    m_email->setObjectName(QStringLiteral("bitwardenEmail"));
    m_email->setPlaceholderText(QStringLiteral("utente@example.com"));
    form->addRow(QStringLiteral("Email:"), m_email);
    m_password = new QLineEdit(this);
    m_password->setObjectName(QStringLiteral("bitwardenPassword"));
    m_password->setEchoMode(QLineEdit::Password);
    m_password->setPlaceholderText(QStringLiteral("Master password (non salvata)"));
    form->addRow(QStringLiteral("Master password:"), m_password);
    m_method = new QComboBox(this);
    m_method->addItem(QStringLiteral("Automatico"), QString());
    m_method->addItem(QStringLiteral("App authenticator"), QStringLiteral("0"));
    m_method->addItem(QStringLiteral("Email"), QStringLiteral("1"));
    m_method->addItem(QStringLiteral("YubiKey"), QStringLiteral("3"));
    form->addRow(QStringLiteral("Metodo 2FA:"), m_method);
    m_twoFactorCode = new QLineEdit(this);
    m_twoFactorCode->setPlaceholderText(QStringLiteral("Solo se richiesto dal login"));
    form->addRow(QStringLiteral("Codice 2FA:"), m_twoFactorCode);
    layout->addLayout(form);

    m_log = new QTextEdit(this);
    m_log->setObjectName(QStringLiteral("bitwardenLog"));
    m_log->setReadOnly(true);
    m_log->setPlaceholderText(QStringLiteral("Log sincronizzazione…"));
    layout->addWidget(m_log, 1);

    auto *buttons = new QHBoxLayout();
    auto *close = new QPushButton(QStringLiteral("Chiudi"), this);
    m_sync = new QPushButton(QStringLiteral("Sincronizza ora"), this);
    m_sync->setObjectName(QStringLiteral("bitwardenSyncButton"));
    m_sync->setDefault(true);
    buttons->addWidget(close);
    buttons->addStretch();
    buttons->addWidget(m_sync);
    layout->addLayout(buttons);

    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_sync, &QPushButton::clicked, this, &BitwardenDialog::runSync);

    if (!bitwardenAvailable()) {
        m_log->append(QStringLiteral("Bitwarden CLI non installato. Installa `bw` e riapri questo dialog."));
        m_sync->setEnabled(false);
    }
}

QCoro::Task<> BitwardenDialog::runSync() {
    if (m_busy) {
        co_return;
    }
    const bool cloud = m_cloud->isChecked();
    const QString url = m_url->text().trimmed();
    const QString email = m_email->text().trimmed();
    const QString password = m_password->text();
    const QString method = m_method->currentData().toString();
    const QString code = m_twoFactorCode->text().trimmed();
    if (!cloud && !url.startsWith(QStringLiteral("https://"))) {
        QMessageBox::warning(this, QStringLiteral("Bitwarden"),
                             QStringLiteral("L'URL self-hosted deve iniziare con https://."));
        co_return;
    }
    if (email.isEmpty() || password.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Bitwarden"),
                             QStringLiteral("Email e master password sono obbligatori."));
        co_return;
    }

    setBusy(true, QStringLiteral("Sincronizzazione…"));
    // The dialog can be closed (and destroyed) while `bw` runs: the result is
    // then dropped.
    const QPointer<BitwardenDialog> self(this);
    Result<Mutation<QJsonObject>> response = co_await bridge::bitwardenSync(url, email, password, cloud, method, code);
    if (self.isNull()) {
        co_return;
    }
    setBusy(false, QStringLiteral("Pronto"));
    if (!response.ok) {
        const QString &error = response.error;
        if (error.startsWith(QStringLiteral("2FA_RICHIESTA:"))) {
            const QString detail = error.section(QLatin1Char(':'), 1).trimmed();
            m_log->append(QStringLiteral("Verifica in due passaggi richiesta: %1").arg(detail));
            m_twoFactorCode->setFocus();
            QMessageBox::information(this, QStringLiteral("Bitwarden"),
                                     QStringLiteral("Inserisci il codice 2FA e riprova."));
            co_return;
        }
        m_log->append(QStringLiteral("Errore: %1").arg(error));
        emit syncFinished(false, QStringLiteral("Bitwarden: %1").arg(error));
        co_return;
    }
    const QJsonObject &report = response.value.result;
    const int pushed = report.value(QStringLiteral("pushed")).toInt();
    const int pulled = report.value(QStringLiteral("pulled")).toInt();
    m_log->append(QStringLiteral("Invio: %1  Ricezione: %2").arg(pushed).arg(pulled));
    const QJsonArray errors = report.value(QStringLiteral("errors")).toArray();
    for (const auto &error : errors) {
        m_log->append(QStringLiteral("Attenzione: %1").arg(error.toString()));
    }
    m_password->clear();
    m_twoFactorCode->clear();
    emit syncCompleted(response.value.snapshot);
    emit syncFinished(true,
                      QStringLiteral("Bitwarden sincronizzato: %1 inviati, %2 ricevuti.").arg(pushed).arg(pulled));
}

void BitwardenDialog::setBusy(bool busy, const QString &message) {
    m_busy = busy;
    m_sync->setEnabled(!busy);
    if (!message.isEmpty()) {
        m_log->append(message);
    }
}

bool BitwardenDialog::cloud() const { return m_cloud->isChecked(); }

QString BitwardenDialog::serverUrl() const { return m_url->text().trimmed(); }

QString BitwardenDialog::email() const { return m_email->text().trimmed(); }
