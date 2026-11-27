#include "key_manager_dialog.hpp"

#include <QClipboard>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

KeyManagerDialog::KeyManagerDialog(QWidget *parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Chiavi SSH"));
    setMinimumSize(760, 420);
    setModal(true);
    setupUi();
    refresh();
}

void KeyManagerDialog::setupUi() {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(5);
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("Nome"),
        QStringLiteral("Algoritmo"),
        QStringLiteral("Fingerprint SHA256"),
        QStringLiteral("Fingerprint MD5"),
        QStringLiteral("Percorso"),
    });
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(m_table, 1);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("keyManagerStatus"));
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    layout->addWidget(m_status);

    auto *buttons = new QHBoxLayout();
    m_generate = new QPushButton(QStringLiteral("Genera…"), this);
    m_import = new QPushButton(QStringLiteral("Importa…"), this);
    m_export = new QPushButton(QStringLiteral("Esporta pubblica…"), this);
    m_copy = new QPushButton(QStringLiteral("Copia fingerprint"), this);
    m_delete = new QPushButton(QStringLiteral("Elimina"), this);
    buttons->addWidget(m_generate);
    buttons->addWidget(m_import);
    buttons->addWidget(m_export);
    buttons->addWidget(m_copy);
    buttons->addWidget(m_delete);
    buttons->addStretch();
    layout->addLayout(buttons);

    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, this);
    close->button(QDialogButtonBox::Close)->setText(QStringLiteral("Chiudi"));
    layout->addWidget(close);

    connect(close, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(m_generate, &QPushButton::clicked, this, &KeyManagerDialog::generateKey);
    connect(m_import, &QPushButton::clicked, this, &KeyManagerDialog::importKey);
    connect(m_export, &QPushButton::clicked, this, &KeyManagerDialog::exportPublicKey);
    connect(m_delete, &QPushButton::clicked, this, &KeyManagerDialog::deleteKey);
    connect(m_copy, &QPushButton::clicked, this, &KeyManagerDialog::copyFingerprint);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &KeyManagerDialog::updateActions);
    updateActions();
}

void KeyManagerDialog::setBusy(const bool busy, const QString &message) {
    m_busy = busy;
    m_status->setText(message);
    if (busy) {
        setCursor(Qt::BusyCursor);
    } else {
        unsetCursor();
    }
    updateActions();
}

void KeyManagerDialog::updateActions() {
    const bool hasSelection = !selectedPath().isEmpty();
    m_generate->setEnabled(!m_busy);
    m_import->setEnabled(!m_busy);
    m_export->setEnabled(!m_busy && hasSelection);
    m_delete->setEnabled(!m_busy && hasSelection);
    m_copy->setEnabled(hasSelection);
}

QCoro::Task<> KeyManagerDialog::refresh() {
    setBusy(true, QStringLiteral("Caricamento chiavi…"));
    const QPointer<KeyManagerDialog> self(this);
    const Result<QVector<ManagedKeyRecord>> keys = co_await bridge::listManagedKeys();
    if (self.isNull()) {
        co_return;
    }
    setBusy(false, keys.ok ? QString() : QStringLiteral("Impossibile leggere le chiavi: %1").arg(keys.error));
    showKeys(keys.value);
}

void KeyManagerDialog::showKeys(const QVector<ManagedKeyRecord> &keys) {
    m_table->setRowCount(0);
    for (const ManagedKeyRecord &key : keys) {
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        m_table->setItem(row, 0, new QTableWidgetItem(key.name));
        m_table->setItem(row, 1, new QTableWidgetItem(key.algorithm));
        m_table->setItem(row, 2, new QTableWidgetItem(key.fingerprintSha256));
        m_table->setItem(row, 3, new QTableWidgetItem(key.fingerprintMd5));
        m_table->setItem(row, 4, new QTableWidgetItem(key.path));
        m_table->item(row, 0)->setData(Qt::UserRole, key.path);
        if (key.encrypted) {
            m_table->item(row, 0)->setToolTip(QStringLiteral("Chiave cifrata"));
        }
    }
    if (m_table->rowCount() > 0) {
        m_table->selectRow(0);
    }
    updateActions();
}

QString KeyManagerDialog::defaultKeyDirectory() { return QDir::home().filePath(QStringLiteral(".ssh")); }

QString KeyManagerDialog::selectedPath() const {
    const int row = m_table->currentRow();
    if (row < 0) {
        return {};
    }
    const QTableWidgetItem *item = m_table->item(row, 0);
    return item != nullptr ? item->data(Qt::UserRole).toString() : QString();
}

QCoro::Task<> KeyManagerDialog::generateKey() {
    if (m_busy) {
        co_return;
    }
    bool accepted = false;
    const QString algorithm = QInputDialog::getItem(
        this, QStringLiteral("Genera chiave SSH"), QStringLiteral("Algoritmo:"),
        {QStringLiteral("ed25519"), QStringLiteral("rsa"), QStringLiteral("ecdsa")}, 0, false, &accepted);
    if (!accepted) {
        co_return;
    }
    QString name =
        QInputDialog::getText(this, QStringLiteral("Genera chiave SSH"), QStringLiteral("Nome file (in ~/.ssh):"),
                              QLineEdit::Normal, QStringLiteral("scampi_%1").arg(algorithm), &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        co_return;
    }
    name = name.trimmed();
    if (!name.startsWith(QLatin1Char('/'))) {
        name = QDir(defaultKeyDirectory()).filePath(name);
    }
    const QString passphrase = QInputDialog::getText(this, QStringLiteral("Genera chiave SSH"),
                                                     QStringLiteral("Passphrase (vuota = nessuna cifratura):"),
                                                     QLineEdit::Password, QString(), &accepted);
    if (!accepted || m_busy) {
        co_return;
    }
    // RSA generation takes seconds.
    setBusy(true, QStringLiteral("Generazione chiave %1…").arg(algorithm));
    const QPointer<KeyManagerDialog> self(this);
    const Result<bool> generated = co_await bridge::generateManagedKey(name, algorithm, passphrase);
    // The key exists even if the dialog was closed meanwhile: its passphrase
    // still goes to the keyring.
    bool keyringStored = true;
    QString keyringError;
    if (generated.ok && !passphrase.isEmpty()) {
        const Result<bool> stored = co_await bridge::storePassphrase(name, passphrase);
        keyringStored = stored.ok;
        keyringError = stored.error;
    }
    if (self.isNull()) {
        co_return;
    }
    setBusy(false);
    if (!generated.ok) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), generated.error);
        co_return;
    }
    if (!keyringStored) {
        QMessageBox::warning(
            this, QStringLiteral("Chiavi SSH"),
            QStringLiteral("Chiave creata, ma la passphrase non è stata salvata nel keyring: %1").arg(keyringError));
    }
    emit keysChanged();
    co_await refresh();
}

QCoro::Task<> KeyManagerDialog::importKey() {
    if (m_busy) {
        co_return;
    }
    const QString source = QFileDialog::getOpenFileName(this, QStringLiteral("Importa chiave privata"),
                                                        QDir::homePath(), QStringLiteral("Tutti i file (*)"));
    if (source.isEmpty()) {
        co_return;
    }
    bool accepted = false;
    QString name =
        QInputDialog::getText(this, QStringLiteral("Importa chiave SSH"), QStringLiteral("Nome file (in ~/.ssh):"),
                              QLineEdit::Normal, QFileInfo(source).fileName(), &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        co_return;
    }
    name = name.trimmed();
    if (!name.startsWith(QLatin1Char('/'))) {
        name = QDir(defaultKeyDirectory()).filePath(name);
    }
    const QString passphrase = QInputDialog::getText(this, QStringLiteral("Importa chiave SSH"),
                                                     QStringLiteral("Passphrase (se la chiave è cifrata):"),
                                                     QLineEdit::Password, QString(), &accepted);
    if (!accepted || m_busy) {
        co_return;
    }
    setBusy(true, QStringLiteral("Importazione chiave…"));
    const QPointer<KeyManagerDialog> self(this);
    const Result<bool> imported = co_await bridge::importManagedKey(source, name, passphrase);
    // As for generation: the imported key keeps its passphrase even if the
    // dialog was closed meanwhile.
    bool keyringStored = true;
    QString keyringError;
    if (imported.ok && !passphrase.isEmpty()) {
        const Result<bool> stored = co_await bridge::storePassphrase(name, passphrase);
        keyringStored = stored.ok;
        keyringError = stored.error;
    }
    if (self.isNull()) {
        co_return;
    }
    setBusy(false);
    if (!imported.ok) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), imported.error);
        co_return;
    }
    if (!keyringStored) {
        QMessageBox::warning(
            this, QStringLiteral("Chiavi SSH"),
            QStringLiteral("Chiave importata, ma la passphrase non è stata salvata nel keyring: %1").arg(keyringError));
    }
    emit keysChanged();
    co_await refresh();
}

QCoro::Task<> KeyManagerDialog::exportPublicKey() {
    const QString path = selectedPath();
    if (m_busy || path.isEmpty()) {
        co_return;
    }
    setBusy(true, QStringLiteral("Lettura chiave pubblica…"));
    const QPointer<KeyManagerDialog> self(this);
    const Result<QString> publicKey = co_await bridge::exportManagedPublicKey(path);
    if (self.isNull()) {
        co_return;
    }
    setBusy(false);
    if (!publicKey.ok || publicKey.value.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), publicKey.error);
        co_return;
    }
    const QString destination =
        QFileDialog::getSaveFileName(this, QStringLiteral("Esporta chiave pubblica"),
                                     QDir::home().filePath(QFileInfo(path).fileName() + QStringLiteral(".pub")),
                                     QStringLiteral("Chiavi pubbliche (*.pub);;Tutti i file (*)"));
    if (destination.isEmpty()) {
        co_return;
    }
    QFile file(destination);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"),
                             QStringLiteral("Impossibile scrivere %1.").arg(destination));
        co_return;
    }
    file.write(publicKey.value.toUtf8());
    file.write("\n");
}

QCoro::Task<> KeyManagerDialog::deleteKey() {
    const QString path = selectedPath();
    if (m_busy || path.isEmpty()) {
        co_return;
    }
    if (QMessageBox::question(
            this, QStringLiteral("Elimina chiave"),
            QStringLiteral("Eliminare la chiave gestita '%1' e il relativo file .pub?").arg(QFileInfo(path).fileName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes ||
        m_busy) {
        co_return;
    }
    setBusy(true, QStringLiteral("Eliminazione chiave…"));
    const QPointer<KeyManagerDialog> self(this);
    const Result<bool> deleted = co_await bridge::deleteManagedKey(path);
    if (self.isNull()) {
        co_return;
    }
    setBusy(false);
    if (!deleted.ok) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), deleted.error);
        co_return;
    }
    emit keysChanged();
    co_await refresh();
}

void KeyManagerDialog::copyFingerprint() {
    const int row = m_table->currentRow();
    if (row < 0) {
        return;
    }
    const QTableWidgetItem *item = m_table->item(row, 2);
    if (item != nullptr) {
        QGuiApplication::clipboard()->setText(item->text());
    }
}
