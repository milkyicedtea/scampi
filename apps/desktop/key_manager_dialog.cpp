#include "key_manager_dialog.h"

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
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <exception>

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
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] {
        const bool hasSelection = !selectedPath().isEmpty();
        m_export->setEnabled(hasSelection);
        m_delete->setEnabled(hasSelection);
        m_copy->setEnabled(hasSelection);
    });
    m_export->setEnabled(false);
    m_delete->setEnabled(false);
    m_copy->setEnabled(false);
}

void KeyManagerDialog::refresh() {
    m_table->setRowCount(0);
    const QVector<ManagedKeyRecord> keys = listManagedKeys();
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
    } else {
        m_export->setEnabled(false);
        m_delete->setEnabled(false);
        m_copy->setEnabled(false);
    }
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

void KeyManagerDialog::generateKey() {
    bool accepted = false;
    const QString algorithm = QInputDialog::getItem(
        this, QStringLiteral("Genera chiave SSH"), QStringLiteral("Algoritmo:"),
        {QStringLiteral("ed25519"), QStringLiteral("rsa"), QStringLiteral("ecdsa")}, 0, false, &accepted);
    if (!accepted) {
        return;
    }
    QString name =
        QInputDialog::getText(this, QStringLiteral("Genera chiave SSH"), QStringLiteral("Nome file (in ~/.ssh):"),
                              QLineEdit::Normal, QStringLiteral("scampi_%1").arg(algorithm), &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        return;
    }
    name = name.trimmed();
    if (!name.startsWith(QLatin1Char('/'))) {
        name = QDir(defaultKeyDirectory()).filePath(name);
    }
    const QString passphrase = QInputDialog::getText(this, QStringLiteral("Genera chiave SSH"),
                                                     QStringLiteral("Passphrase (vuota = nessuna cifratura):"),
                                                     QLineEdit::Password, QString(), &accepted);
    if (!accepted) {
        return;
    }
    QString error;
    if (!generateManagedKey(name, algorithm, passphrase, &error)) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), error);
        return;
    }
    if (!passphrase.isEmpty()) {
        storePassphrase(name, passphrase);
    }
    refresh();
    emit keysChanged();
}

void KeyManagerDialog::importKey() {
    const QString source = QFileDialog::getOpenFileName(this, QStringLiteral("Importa chiave privata"),
                                                        QDir::homePath(), QStringLiteral("Tutti i file (*)"));
    if (source.isEmpty()) {
        return;
    }
    bool accepted = false;
    QString name =
        QInputDialog::getText(this, QStringLiteral("Importa chiave SSH"), QStringLiteral("Nome file (in ~/.ssh):"),
                              QLineEdit::Normal, QFileInfo(source).fileName(), &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        return;
    }
    name = name.trimmed();
    if (!name.startsWith(QLatin1Char('/'))) {
        name = QDir(defaultKeyDirectory()).filePath(name);
    }
    const QString passphrase = QInputDialog::getText(this, QStringLiteral("Importa chiave SSH"),
                                                     QStringLiteral("Passphrase (se la chiave è cifrata):"),
                                                     QLineEdit::Password, QString(), &accepted);
    if (!accepted) {
        return;
    }
    QString error;
    if (!importManagedKey(source, name, passphrase, &error)) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), error);
        return;
    }
    if (!passphrase.isEmpty()) {
        storePassphrase(name, passphrase);
    }
    refresh();
    emit keysChanged();
}

void KeyManagerDialog::exportPublicKey() {
    const QString path = selectedPath();
    if (path.isEmpty()) {
        return;
    }
    QString error;
    const QString publicKey = exportManagedPublicKey(path, &error);
    if (publicKey.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), error);
        return;
    }
    const QString destination =
        QFileDialog::getSaveFileName(this, QStringLiteral("Esporta chiave pubblica"),
                                     QDir::home().filePath(QFileInfo(path).fileName() + QStringLiteral(".pub")),
                                     QStringLiteral("Chiavi pubbliche (*.pub);;Tutti i file (*)"));
    if (destination.isEmpty()) {
        return;
    }
    QFile file(destination);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"),
                             QStringLiteral("Impossibile scrivere %1.").arg(destination));
        return;
    }
    file.write(publicKey.toUtf8());
    file.write("\n");
}

void KeyManagerDialog::deleteKey() {
    const QString path = selectedPath();
    if (path.isEmpty()) {
        return;
    }
    if (QMessageBox::question(
            this, QStringLiteral("Elimina chiave"),
            QStringLiteral("Eliminare la chiave gestita '%1' e il relativo file .pub?").arg(QFileInfo(path).fileName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (!deleteManagedKey(path, &error)) {
        QMessageBox::warning(this, QStringLiteral("Chiavi SSH"), error);
        return;
    }
    refresh();
    emit keysChanged();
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
