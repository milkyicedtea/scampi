#include "connection_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTextEdit>
#include <QVBoxLayout>

#include "theme.hpp"

namespace {

QJsonValue optionalText(const QString &value) {
    return value.trimmed().isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(value.trimmed());
}

QJsonValue optionalNumber(int value, bool enabled = true) {
    return enabled ? QJsonValue(value) : QJsonValue(QJsonValue::Null);
}

} // namespace

ConnectionDialog::ConnectionDialog(const QVector<GroupRecord> &groups, const QVector<ConnectionRecord> &connections,
                                   const QJsonObject &data, const QString &password, const QString &passphrase,
                                   qint64 editingId, QWidget *parent, bool passphraseStored)
    : QDialog(parent) {
    setWindowTitle(data.isEmpty() ? QStringLiteral("Nuova connessione") : QStringLiteral("Modifica connessione"));
    setMinimumWidth(540);
    setModal(true);
    setupUi(groups, connections, editingId);
    populate(data);
    m_password->setText(password);
    m_passphrase->setText(passphrase);
    m_savePassword->setChecked(!password.isEmpty());
    m_savePassphrase->setChecked(passphraseStored || !passphrase.isEmpty());
    updateVisibility();
    fitToScreen();
}

void ConnectionDialog::setupUi(const QVector<GroupRecord> &groups, const QVector<ConnectionRecord> &connections,
                               qint64 editingId) {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 16, 16, 16);
    outer->setSpacing(10);

    // The form is taller than small screens: it scrolls instead of letting
    // the layout squeeze every field below its size hint.
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *content = new QWidget(m_scroll);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 4, 0);
    layout->setSpacing(10);
    m_scroll->setWidget(content);
    outer->addWidget(m_scroll, 1);

    m_review = new QLabel(this);
    m_review->setObjectName(QStringLiteral("reviewBanner"));
    m_review->setWordWrap(true);
    m_review->setTextFormat(Qt::PlainText);
    m_review->setStyleSheet(QStringLiteral("QLabel#reviewBanner { border: 1px solid %1; border-radius: 6px; "
                                           "padding: 8px; }")
                                .arg(mochaPalette().peach));
    m_review->hide();
    layout->addWidget(m_review);

    auto *destination = new QGroupBox(QStringLiteral("Destinazione"), this);
    m_destForm = new QFormLayout(destination);
    auto *destForm = m_destForm;
    m_type = new QComboBox(destination);
    m_type->addItem(QStringLiteral("SSH"), QStringLiteral("ssh"));
    m_type->addItem(QStringLiteral("RDP"), QStringLiteral("rdp"));
    destForm->addRow(QStringLiteral("Tipo:"), m_type);

    m_name = new QLineEdit(destination);
    m_name->setPlaceholderText(QStringLiteral("Il mio server"));
    destForm->addRow(QStringLiteral("Nome *:"), m_name);

    m_group = new QComboBox(destination);
    m_group->addItem(QStringLiteral("(Nessun gruppo)"), static_cast<qint64>(-1));
    for (const GroupRecord &group : groups) {
        m_group->addItem(group.name, group.id);
    }
    destForm->addRow(QStringLiteral("Gruppo:"), m_group);

    m_jumpHost = new QComboBox(destination);
    m_jumpHost->addItem(QStringLiteral("(Nessun jump host)"), static_cast<qint64>(-1));
    for (const ConnectionRecord &connection : connections) {
        if (connection.id == editingId ||
            connection.connectionType.compare(QStringLiteral("ssh"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        m_jumpHost->addItem(QStringLiteral("%1 (%2@%3)").arg(connection.name, connection.username, connection.host),
                            connection.id);
    }
    m_jumpHost->setToolTip(QStringLiteral("La connessione viene aperta attraverso questo host. "
                                          "Le credenziali sono quelle salvate nella connessione "
                                          "selezionata."));
    destForm->addRow(QStringLiteral("Jump host:"), m_jumpHost);

    auto *hostRow = new QHBoxLayout();
    m_host = new QLineEdit(destination);
    m_host->setPlaceholderText(QStringLiteral("hostname o IP"));
    hostRow->addWidget(m_host, 1);
    hostRow->addWidget(new QLabel(QStringLiteral("Porta:"), destination));
    m_port = new QSpinBox(destination);
    m_port->setRange(1, 65535);
    m_port->setValue(22);
    m_port->setFixedWidth(80);
    hostRow->addWidget(m_port);
    destForm->addRow(QStringLiteral("Host *:"), hostRow);

    m_pinned = new QCheckBox(QStringLiteral("Preferita (card fissa in dashboard)"), destination);
    destForm->addRow(QString(), m_pinned);
    layout->addWidget(destination);

    auto *credentials = new QGroupBox(QStringLiteral("Credenziali"), this);
    m_credForm = new QFormLayout(credentials);
    auto *credForm = m_credForm;
    m_username = new QLineEdit(credentials);
    m_username->setPlaceholderText(QStringLiteral("utente"));
    credForm->addRow(QStringLiteral("Utente *:"), m_username);

    m_auth = new QComboBox(credentials);
    m_auth->addItem(QStringLiteral("Password"), QStringLiteral("password"));
    m_auth->addItem(QStringLiteral("Chiave SSH"), QStringLiteral("key"));
    m_auth->addItem(QStringLiteral("Agente SSH"), QStringLiteral("agent"));
    m_auth->addItem(QStringLiteral("Keyboard-interactive"), QStringLiteral("keyboard-interactive"));
    credForm->addRow(QStringLiteral("Autenticazione:"), m_auth);
    layout->addWidget(credentials);

    m_passwordGroup = new QGroupBox(QStringLiteral("Password"), this);
    auto *passwordForm = new QFormLayout(m_passwordGroup);
    m_password = new QLineEdit(m_passwordGroup);
    m_password->setObjectName(QStringLiteral("passwordEdit"));
    m_password->setEchoMode(QLineEdit::Password);
    m_password->setPlaceholderText(QStringLiteral("(vuota = chiedi alla connessione)"));
    passwordForm->addRow(QStringLiteral("Password:"), m_password);
    m_savePassword = new QCheckBox(QStringLiteral("Salva nel keyring"), m_passwordGroup);
    passwordForm->addRow(QString(), m_savePassword);
    layout->addWidget(m_passwordGroup);

    m_keyGroup = new QGroupBox(QStringLiteral("Chiave SSH"), this);
    auto *keyForm = new QFormLayout(m_keyGroup);
    auto *keyRow = new QHBoxLayout();
    m_keyPath = new QLineEdit(m_keyGroup);
    m_keyPath->setPlaceholderText(QStringLiteral("~/.ssh/id_ed25519"));
    keyRow->addWidget(m_keyPath, 1);
    auto *browse = new QPushButton(QStringLiteral("Sfoglia…"), m_keyGroup);
    browse->setFixedWidth(90);
    keyRow->addWidget(browse);
    keyForm->addRow(QStringLiteral("Chiave privata:"), keyRow);
    m_passphrase = new QLineEdit(m_keyGroup);
    m_passphrase->setEchoMode(QLineEdit::Password);
    m_passphrase->setPlaceholderText(QStringLiteral("(vuota se non cifrata)"));
    keyForm->addRow(QStringLiteral("Passphrase:"), m_passphrase);
    m_savePassphrase = new QCheckBox(QStringLiteral("Salva nel keyring"), m_keyGroup);
    m_savePassphrase->setToolTip(QStringLiteral("Se disattivato la passphrase non viene salvata. Vuota e "
                                                "salvata = la chiave non è cifrata."));
    keyForm->addRow(QString(), m_savePassphrase);
    connect(m_passphrase, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (!text.isEmpty()) {
            m_savePassphrase->setChecked(true);
        }
    });
    layout->addWidget(m_keyGroup);

    m_agentGroup = new QGroupBox(QStringLiteral("Agente SSH"), this);
    auto *agentLayout = new QFormLayout(m_agentGroup);
    agentLayout->addRow(
        new QLabel(QStringLiteral("Scampi userà l'agente SSH attivo nella sessione corrente."), m_agentGroup));
    layout->addWidget(m_agentGroup);

    m_rdpGroup = new QGroupBox(QStringLiteral("Opzioni RDP"), this);
    auto *rdpForm = new QFormLayout(m_rdpGroup);
    m_domain = new QLineEdit(m_rdpGroup);
    m_domain->setPlaceholderText(QStringLiteral("WORKGROUP"));
    rdpForm->addRow(QStringLiteral("Dominio:"), m_domain);
    m_rdpNetwork = new QComboBox(m_rdpGroup);
    m_rdpNetwork->addItem(QStringLiteral("Auto"), QStringLiteral("auto"));
    m_rdpNetwork->addItem(QStringLiteral("LAN"), QStringLiteral("lan"));
    m_rdpNetwork->addItem(QStringLiteral("WAN / VPN"), QStringLiteral("wan"));
    m_rdpNetwork->addItem(QStringLiteral("Modem"), QStringLiteral("modem"));
    rdpForm->addRow(QStringLiteral("Rete:"), m_rdpNetwork);
    m_rdpSecurity = new QComboBox(m_rdpGroup);
    m_rdpSecurity->addItem(QStringLiteral("NLA"), QStringLiteral("nla"));
    m_rdpSecurity->addItem(QStringLiteral("TLS"), QStringLiteral("tls"));
    m_rdpSecurity->addItem(QStringLiteral("RDP classico"), QStringLiteral("rdp"));
    m_rdpSecurity->addItem(QStringLiteral("Auto"), QStringLiteral("any"));
    rdpForm->addRow(QStringLiteral("Sicurezza:"), m_rdpSecurity);
    m_rdpFullscreen = new QCheckBox(QStringLiteral("Schermo intero"), m_rdpGroup);
    rdpForm->addRow(QString(), m_rdpFullscreen);
    auto *resolution = new QHBoxLayout();
    m_rdpWidth = new QSpinBox(m_rdpGroup);
    m_rdpWidth->setRange(640, 7680);
    m_rdpWidth->setValue(1280);
    m_rdpHeight = new QSpinBox(m_rdpGroup);
    m_rdpHeight->setRange(480, 4320);
    m_rdpHeight->setValue(720);
    resolution->addWidget(m_rdpWidth);
    resolution->addWidget(new QLabel(QStringLiteral("×"), m_rdpGroup));
    resolution->addWidget(m_rdpHeight);
    resolution->addStretch();
    rdpForm->addRow(QStringLiteral("Risoluzione:"), resolution);
    m_rdpCertIgnore = new QCheckBox(QStringLiteral("Ignora verifica certificato"), m_rdpGroup);
    rdpForm->addRow(QString(), m_rdpCertIgnore);
    layout->addWidget(m_rdpGroup);

    auto *appearance = new QGroupBox(QStringLiteral("Aspetto"), this);
    auto *appearanceForm = new QFormLayout(appearance);
    m_color = new QLineEdit(appearance);
    m_color->setPlaceholderText(QStringLiteral("#89b4fa"));
    appearanceForm->addRow(QStringLiteral("Colore:"), m_color);
    layout->addWidget(appearance);

    m_description = new QTextEdit(this);
    m_description->setPlaceholderText(QStringLiteral("Note opzionali…"));
    m_description->setMaximumHeight(80);
    layout->addWidget(new QLabel(QStringLiteral("Descrizione:"), this));
    layout->addWidget(m_description);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    m_buttons->button(QDialogButtonBox::Save)->setText(QStringLiteral("Salva"));
    m_buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Annulla"));
    outer->addWidget(m_buttons);

    connect(m_type, &QComboBox::currentIndexChanged, this, [this](int) { updateVisibility(); });
    connect(m_auth, &QComboBox::currentIndexChanged, this, [this](int) { updateVisibility(); });
    connect(browse, &QPushButton::clicked, this, &ConnectionDialog::browseKey);
    connect(m_rdpFullscreen, &QCheckBox::toggled, this, [this](bool checked) {
        m_rdpWidth->setEnabled(!checked);
        m_rdpHeight->setEnabled(!checked);
    });
    connect(m_buttons, &QDialogButtonBox::accepted, this, &ConnectionDialog::validateAndAccept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void ConnectionDialog::populate(const QJsonObject &data) {
    if (data.isEmpty()) {
        return;
    }
    const QString type = data.value(QStringLiteral("connection_type")).toString();
    m_type->setCurrentIndex(qMax(0, m_type->findData(type)));
    m_name->setText(data.value(QStringLiteral("name")).toString());
    m_host->setText(data.value(QStringLiteral("host")).toString());
    const int port = data.value(QStringLiteral("port")).toInt(22);
    if (port > 0) {
        m_port->setValue(port);
    }
    m_username->setText(data.value(QStringLiteral("username")).toString());
    m_pinned->setChecked(data.value(QStringLiteral("pinned")).toBool());
    m_color->setText(data.value(QStringLiteral("color")).toString());
    m_description->setPlainText(data.value(QStringLiteral("description")).toString());

    const qint64 groupId = static_cast<qint64>(data.value(QStringLiteral("group")).toDouble(-1));
    for (int i = 0; i < m_group->count(); ++i) {
        if (m_group->itemData(i).toLongLong() == groupId) {
            m_group->setCurrentIndex(i);
            break;
        }
    }

    const QJsonValue jump = data.value(QStringLiteral("jump_host_id"));
    if (jump.isDouble()) {
        for (int i = 0; i < m_jumpHost->count(); ++i) {
            if (m_jumpHost->itemData(i).toLongLong() == static_cast<qint64>(jump.toDouble())) {
                m_jumpHost->setCurrentIndex(i);
                break;
            }
        }
    }

    const QString auth = data.value(QStringLiteral("auth_type")).toString();
    m_auth->setCurrentIndex(qMax(0, m_auth->findData(auth)));
    m_keyPath->setText(data.value(QStringLiteral("key_path")).toString());
    m_domain->setText(data.value(QStringLiteral("domain")).toString());

    const QString network = data.value(QStringLiteral("rdp_network")).toString();
    for (int i = 0; i < m_rdpNetwork->count(); ++i) {
        if (m_rdpNetwork->itemData(i).toString() == network) {
            m_rdpNetwork->setCurrentIndex(i);
            break;
        }
    }
    const QString security = data.value(QStringLiteral("rdp_security")).toString();
    for (int i = 0; i < m_rdpSecurity->count(); ++i) {
        if (m_rdpSecurity->itemData(i).toString() == security) {
            m_rdpSecurity->setCurrentIndex(i);
            break;
        }
    }
    m_rdpFullscreen->setChecked(data.value(QStringLiteral("rdp_fullscreen")).toBool());
    const int width = data.value(QStringLiteral("rdp_width")).toInt(1280);
    const int height = data.value(QStringLiteral("rdp_height")).toInt(720);
    if (width > 0) {
        m_rdpWidth->setValue(width);
    }
    if (height > 0) {
        m_rdpHeight->setValue(height);
    }
    m_rdpCertIgnore->setChecked(data.value(QStringLiteral("rdp_cert_ignore")).toBool());
    showReviewMarks(data.value(QStringLiteral("review_marks")).toArray());
}

void ConnectionDialog::showReviewMarks(const QJsonArray &marks) {
    QVector<ReviewMarkRecord> records;
    for (const auto &value : marks) {
        const QJsonObject mark = value.toObject();
        records.append({
            .field = mark.value(QStringLiteral("field")).toString(),
            .reason = mark.value(QStringLiteral("reason")).toString(),
        });
    }
    if (records.isEmpty()) {
        return;
    }
    m_review->setText(QStringLiteral("Da verificare dopo l'importazione:\n%1\n"
                                     "Salvando, gli avvisi vengono rimossi.")
                          .arg(reviewSummary(records)));
    m_review->show();

    const QHash<QString, QWidget *> widgets{
        {QStringLiteral("name"), m_name},
        {QStringLiteral("host"), m_host},
        {QStringLiteral("port"), m_port},
        {QStringLiteral("username"), m_username},
        {QStringLiteral("password"), m_password},
        {QStringLiteral("auth_type"), m_auth},
        {QStringLiteral("key_path"), m_keyPath},
        {QStringLiteral("jump_host_id"), m_jumpHost},
        {QStringLiteral("domain"), m_domain},
        {QStringLiteral("rdp_security"), m_rdpSecurity},
        {QStringLiteral("rdp_cert_ignore"), m_rdpCertIgnore},
        {QStringLiteral("description"), m_description},
    };
    const QString style = QStringLiteral("border: 1px solid %1; border-radius: 4px;").arg(mochaPalette().peach);
    for (const ReviewMarkRecord &record : std::as_const(records)) {
        QWidget *widget = widgets.value(record.field, nullptr);
        if (widget == nullptr) {
            continue;
        }
        widget->setStyleSheet(style);
        const QString existing = widget->toolTip();
        widget->setToolTip(existing.isEmpty() ? record.reason : QStringLiteral("%1\n%2").arg(existing, record.reason));
    }
}

void ConnectionDialog::updateVisibility() {
    const bool rdp = m_type->currentData().toString() == QStringLiteral("rdp");
    if (rdp && m_port->value() == 22) {
        m_port->setValue(3389);
    } else if (!rdp && m_port->value() == 3389) {
        m_port->setValue(22);
    }
    m_rdpGroup->setVisible(rdp);
    m_credForm->setRowVisible(m_auth, !rdp);
    m_destForm->setRowVisible(m_jumpHost, !rdp);
    bool password = false;
    bool key = false;
    bool agent = false;
    switch (parseAuthType(m_auth->currentData().toString())) {
    case AuthType::Password:
    case AuthType::KeyboardInteractive:
        password = true;
        break;
    case AuthType::Key:
        key = true;
        break;
    case AuthType::Agent:
        agent = true;
        break;
    }
    // RDP always authenticates with a password (auth_type is forced in data()).
    m_passwordGroup->setVisible(rdp || password);
    m_keyGroup->setVisible(!rdp && key);
    m_agentGroup->setVisible(!rdp && agent);
}

void ConnectionDialog::fitToScreen() {
    // QScrollArea caps its size hint at 24 text lines, so the height comes
    // from the content itself, capped to the screen the dialog opens on.
    const QWidget *anchor = parentWidget() != nullptr ? parentWidget() : this;
    const int available = anchor->screen()->availableGeometry().height() * 9 / 10;
    const QMargins margins = layout()->contentsMargins();
    const int wanted = margins.top() + m_scroll->widget()->sizeHint().height() + layout()->spacing() +
        m_buttons->sizeHint().height() + margins.bottom();
    const int fitted = qMin(wanted, available);
    const int scrollBar = wanted > fitted ? m_scroll->verticalScrollBar()->sizeHint().width() : 0;
    resize(qMax(minimumWidth(), sizeHint().width() + scrollBar), fitted);
}

void ConnectionDialog::browseKey() {
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Seleziona chiave SSH privata"),
                                                      QDir::homePath(), QStringLiteral("Tutti i file (*)"));
    if (!path.isEmpty()) {
        m_keyPath->setText(path);
    }
}

void ConnectionDialog::validateAndAccept() {
    QStringList errors;
    if (m_name->text().trimmed().isEmpty()) {
        errors << QStringLiteral("Il nome è obbligatorio.");
    }
    if (m_host->text().trimmed().isEmpty()) {
        errors << QStringLiteral("L'host è obbligatorio.");
    }
    const bool rdp = m_type->currentData().toString() == QStringLiteral("rdp");
    if (!rdp && m_username->text().trimmed().isEmpty()) {
        errors << QStringLiteral("L'utente è obbligatorio.");
    }
    if (!rdp && parseAuthType(m_auth->currentData().toString()) == AuthType::Key &&
        m_keyPath->text().trimmed().isEmpty()) {
        errors << QStringLiteral("Seleziona una chiave SSH.");
    }
    if (!errors.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Errore di validazione"), errors.join(QLatin1Char('\n')));
        return;
    }
    accept();
}

QJsonObject ConnectionDialog::data() const {
    const bool rdp = m_type->currentData().toString() == QStringLiteral("rdp");
    const qint64 groupId = m_group->currentData().toLongLong();
    QJsonObject result;
    result.insert(QStringLiteral("connection_type"), rdp ? QStringLiteral("rdp") : QStringLiteral("ssh"));
    result.insert(QStringLiteral("name"), m_name->text().trimmed());
    result.insert(QStringLiteral("group"), groupId < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(groupId));
    result.insert(QStringLiteral("host"), m_host->text().trimmed());
    result.insert(QStringLiteral("port"), m_port->value());
    result.insert(QStringLiteral("username"), m_username->text().trimmed());
    result.insert(QStringLiteral("auth_type"), rdp ? QStringLiteral("password") : m_auth->currentData().toString());
    result.insert(QStringLiteral("key_path"), rdp ? QJsonValue(QJsonValue::Null) : optionalText(m_keyPath->text()));
    result.insert(QStringLiteral("description"), optionalText(m_description->toPlainText()));
    result.insert(QStringLiteral("color"), optionalText(m_color->text()));
    const qint64 jumpId = m_jumpHost->currentData().toLongLong();
    result.insert(QStringLiteral("jump_host_id"),
                  rdp || jumpId < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(jumpId));
    result.insert(QStringLiteral("domain"), optionalText(m_domain->text()));
    result.insert(QStringLiteral("rdp_width"), optionalNumber(m_rdpWidth->value(), !m_rdpFullscreen->isChecked()));
    result.insert(QStringLiteral("rdp_height"), optionalNumber(m_rdpHeight->value(), !m_rdpFullscreen->isChecked()));
    result.insert(QStringLiteral("rdp_fullscreen"), m_rdpFullscreen->isChecked());
    result.insert(QStringLiteral("rdp_network"), m_rdpNetwork->currentData().toString());
    result.insert(QStringLiteral("rdp_cert_ignore"), m_rdpCertIgnore->isChecked());
    result.insert(QStringLiteral("rdp_security"), m_rdpSecurity->currentData().toString());
    result.insert(QStringLiteral("pinned"), m_pinned->isChecked());
    return result;
}

QString ConnectionDialog::password() const { return m_password->text(); }

QString ConnectionDialog::passphrase() const { return m_passphrase->text(); }

bool ConnectionDialog::savePassword() const { return m_savePassword->isChecked(); }

bool ConnectionDialog::savePassphrase() const { return m_savePassphrase->isChecked(); }
