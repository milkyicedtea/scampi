#include "xpipe_import_dialog.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QStringList>

#include "rust_bridge.hpp"

XpipeImportDialog::XpipeImportDialog(QWidget *parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Importa da XPipe"));
    setMinimumWidth(560);
    setModal(true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);

    auto *intro = new QLabel(QStringLiteral("Importa le connessioni SSH e RDP dal vault di XPipe. "
                                            "Le password vengono salvate nel keyring; i campi che "
                                            "Scampi non può riprodurre vengono segnati come da verificare."),
                             this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto *form = new QFormLayout();
    auto *pathRow = new QHBoxLayout();
    m_path = new QLineEdit(this);
    m_path->setPlaceholderText(QStringLiteral("~/.xpipe/storage"));
    pathRow->addWidget(m_path, 1);
    auto *browseButton = new QPushButton(QStringLiteral("Sfoglia…"), this);
    browseButton->setFixedWidth(90);
    pathRow->addWidget(browseButton);
    form->addRow(QStringLiteral("Cartella storage:"), pathRow);

    m_client = new QComboBox(this);
    m_client->addItem(QStringLiteral("mstsc / client Microsoft"), QStringLiteral("mstsc"));
    m_client->addItem(QStringLiteral("Remmina / FreeRDP"), QStringLiteral("remmina"));
    form->addRow(QStringLiteral("Client RDP di XPipe:"), m_client);
    layout->addLayout(form);

    m_clientSource = new QLabel(this);
    m_clientSource->setWordWrap(true);
    layout->addWidget(m_clientSource);

    auto *clientHelp =
        new QLabel(QStringLiteral("Con mstsc le connessioni RDP vengono segnate da verificare: "
                                  "la password poteva stare solo nelle credenziali di Windows e la "
                                  "sicurezza veniva negoziata da mstsc. Remmina usa FreeRDP come Scampi."),
                   this);
    clientHelp->setWordWrap(true);
    layout->addWidget(clientHelp);

    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    m_summary->setTextFormat(Qt::PlainText);
    layout->addWidget(m_summary);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_import = buttons->button(QDialogButtonBox::Ok);
    m_import->setText(QStringLiteral("Importa"));
    m_import->setEnabled(false);
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Annulla"));
    layout->addWidget(buttons);

    connect(browseButton, &QPushButton::clicked, this, &XpipeImportDialog::browse);
    connect(m_path, &QLineEdit::editingFinished, this, &XpipeImportDialog::inspect);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    if (const QString defaultDir = QDir::home().filePath(QStringLiteral(".xpipe/storage")); QDir(defaultDir).exists()) {
        m_path->setText(QDir::toNativeSeparators(defaultDir));
        inspect();
    } else {
        m_summary->setText(QStringLiteral("Seleziona la cartella storage di XPipe."));
    }
}

QString XpipeImportDialog::storageDir() const { return QDir::fromNativeSeparators(m_path->text().trimmed()); }

QString XpipeImportDialog::rdpClient() const { return m_client->currentData().toString(); }

void XpipeImportDialog::browse() {
    const QString start = storageDir().isEmpty() ? QDir::homePath() : storageDir();
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Cartella storage di XPipe"), start);
    if (dir.isEmpty()) {
        return;
    }
    m_path->setText(QDir::toNativeSeparators(dir));
    inspect();
}

QCoro::Task<> XpipeImportDialog::inspect() {
    const quint64 inspection = ++m_inspection;
    m_import->setEnabled(false);
    m_clientSource->clear();
    const QString dir = storageDir();
    if (dir.isEmpty()) {
        m_summary->setText(QStringLiteral("Seleziona la cartella storage di XPipe."));
        co_return;
    }
    m_summary->setText(QStringLiteral("Analisi del vault di XPipe…"));
    const QPointer<XpipeImportDialog> self(this);
    const Result<XpipeInspection> response = co_await bridge::inspectXpipeVault(dir);
    if (self.isNull() || inspection != m_inspection) {
        co_return;
    }
    if (!response.ok) {
        m_summary->setText(response.error);
        co_return;
    }
    const auto &[client, xpipeType, ssh, rdp, unsupported] = response.value;

    m_client->setCurrentIndex(qMax(0, m_client->findData(client)));
    m_clientSource->setText(
        xpipeType.isEmpty() ? QStringLiteral("Preferenze di XPipe non trovate: client dedotto dal sistema "
                                             "operativo. Correggilo se XPipe usava l'altro.")
                            : QStringLiteral("Rilevato dalle preferenze di XPipe (rdpClientType: %1).").arg(xpipeType));

    QString summary = QStringLiteral("Trovate %1 connessioni SSH e %2 RDP.").arg(ssh).arg(rdp);
    if (!unsupported.isEmpty()) {
        QStringList parts;
        for (const auto &[kind, count] : unsupported) {
            parts << QStringLiteral("%1 %2").arg(kind).arg(count);
        }
        summary += QStringLiteral("\nNon importabili: %1.").arg(parts.join(QStringLiteral(", ")));
    }
    m_summary->setText(summary);
    m_import->setEnabled(ssh + rdp > 0);
}
