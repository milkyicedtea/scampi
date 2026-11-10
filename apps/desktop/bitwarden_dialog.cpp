#include "bitwarden_dialog.h"

#include "rust_bridge.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QTextEdit>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {
struct BitwardenResult {
    QJsonObject data;
    QString error;
};
} // namespace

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
    connect(m_cloud, &QRadioButton::toggled, this, [this](bool cloud) {
        m_url->setEnabled(!cloud);
    });
    mode->addWidget(m_cloud);
    mode->addWidget(m_selfHosted);
    mode->addStretch();
    form->addRow(QStringLiteral("Modalità:"), mode);

    m_url = new QLineEdit(QStringLiteral("https://"), this);
    form->addRow(QStringLiteral("URL server:"), m_url);
    m_email = new QLineEdit(this);
    m_email->setPlaceholderText(QStringLiteral("utente@example.com"));
    form->addRow(QStringLiteral("Email:"), m_email);
    m_password = new QLineEdit(this);
    m_password->setEchoMode(QLineEdit::Password);
    m_password->setPlaceholderText(QStringLiteral("Master password (non salvata)"));
    form->addRow(QStringLiteral("Master password:"), m_password);
    m_method = new QComboBox(this);
    m_method->addItem(QStringLiteral("Automatico"), QStringLiteral(""));
    m_method->addItem(QStringLiteral("App authenticator"), QStringLiteral("0"));
    m_method->addItem(QStringLiteral("Email"), QStringLiteral("1"));
    m_method->addItem(QStringLiteral("YubiKey"), QStringLiteral("3"));
    form->addRow(QStringLiteral("Metodo 2FA:"), m_method);
    m_twoFactorCode = new QLineEdit(this);
    m_twoFactorCode->setPlaceholderText(QStringLiteral("Solo se richiesto dal login"));
    form->addRow(QStringLiteral("Codice 2FA:"), m_twoFactorCode);
    layout->addLayout(form);

    m_log = new QTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setPlaceholderText(QStringLiteral("Log sincronizzazione…"));
    layout->addWidget(m_log, 1);

    auto *buttons = new QHBoxLayout();
    auto *close = new QPushButton(QStringLiteral("Chiudi"), this);
    m_sync = new QPushButton(QStringLiteral("Sincronizza ora"), this);
    m_sync->setDefault(true);
    buttons->addWidget(close);
    buttons->addStretch();
    buttons->addWidget(m_sync);
    layout->addLayout(buttons);

    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_sync, &QPushButton::clicked, this, &BitwardenDialog::runSync);

    if (!bitwardenAvailable()) {
        m_log->append(QStringLiteral(
            "Bitwarden CLI non installato. Installa `bw` e riapri questo dialog."));
        m_sync->setEnabled(false);
    }
}

void BitwardenDialog::runSync() {
    if (m_busy) {
        return;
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
        return;
    }
    if (email.isEmpty() || password.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Bitwarden"),
                             QStringLiteral("Email e master password sono obbligatori."));
        return;
    }

    setBusy(true, QStringLiteral("Sincronizzazione…"));
    auto *watcher = new QFutureWatcher<BitwardenResult>(this);
    connect(watcher, &QFutureWatcher<BitwardenResult>::finished, this,
            [this, watcher]() {
                const BitwardenResult result = watcher->result();
                watcher->deleteLater();
                setBusy(false, QStringLiteral("Pronto"));
                if (!result.error.isEmpty()) {
                    if (result.error.startsWith(QStringLiteral("2FA_RICHIESTA:"))) {
                        const QString detail = result.error.section(QLatin1Char(':'), 1).trimmed();
                        m_log->append(QStringLiteral(
                            "Verifica in due passaggi richiesta: %1").arg(detail));
                        m_twoFactorCode->setFocus();
                        QMessageBox::information(
                            this, QStringLiteral("Bitwarden"),
                            QStringLiteral("Inserisci il codice 2FA e riprova."));
                        return;
                    }
                    m_log->append(QStringLiteral("Errore: %1").arg(result.error));
                    emit syncFinished(false,
                                      QStringLiteral("Bitwarden: %1").arg(result.error));
                    return;
                }
                const int pushed = result.data.value(QStringLiteral("pushed")).toInt();
                const int pulled = result.data.value(QStringLiteral("pulled")).toInt();
                m_log->append(QStringLiteral("Invio: %1  Ricezione: %2")
                                  .arg(pushed)
                                  .arg(pulled));
                for (const QJsonValue &error :
                     result.data.value(QStringLiteral("errors")).toArray()) {
                    m_log->append(QStringLiteral("Attenzione: %1").arg(error.toString()));
                }
                m_password->clear();
                m_twoFactorCode->clear();
                emit syncCompleted();
                emit syncFinished(
                    true, QStringLiteral("Bitwarden sincronizzato: %1 inviati, %2 ricevuti.")
                              .arg(pushed)
                              .arg(pulled));
            });
    watcher->setFuture(QtConcurrent::run([cloud, url, email, password, method, code]() {
        BitwardenResult result;
        try {
            result.data = bitwardenSync(url, email, password, cloud, method, code,
                                        &result.error);
        } catch (const std::exception &error) {
            result.error = QString::fromUtf8(error.what());
        }
        return result;
    }));
}

void BitwardenDialog::setBusy(bool busy, const QString &message) {
    m_busy = busy;
    m_sync->setEnabled(!busy);
    if (!message.isEmpty()) {
        m_log->append(message);
    }
}

bool BitwardenDialog::cloud() const {
    return m_cloud->isChecked();
}

QString BitwardenDialog::serverUrl() const {
    return m_url->text().trimmed();
}

QString BitwardenDialog::email() const {
    return m_email->text().trimmed();
}
