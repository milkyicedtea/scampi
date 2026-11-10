#include "xpipe_import_dialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>

#include "rust_bridge.h"

XpipeImportDialog::XpipeImportDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("Importa da XPipe"));
    setMinimumWidth(560);
    setModal(true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);

    auto *intro = new QLabel(
        QStringLiteral("Importa le connessioni SSH e RDP dal vault di XPipe. "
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

    auto *clientHelp = new QLabel(
        QStringLiteral("Con mstsc le connessioni RDP vengono segnate da verificare: "
                       "la password poteva stare solo nelle credenziali di Windows e la "
                       "sicurezza veniva negoziata da mstsc. Remmina usa FreeRDP come Scampi."),
        this);
    clientHelp->setWordWrap(true);
    layout->addWidget(clientHelp);

    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    m_summary->setTextFormat(Qt::PlainText);
    layout->addWidget(m_summary);

    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_import = buttons->button(QDialogButtonBox::Ok);
    m_import->setText(QStringLiteral("Importa"));
    m_import->setEnabled(false);
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Annulla"));
    layout->addWidget(buttons);

    connect(browseButton, &QPushButton::clicked, this, &XpipeImportDialog::browse);
    connect(m_path, &QLineEdit::editingFinished, this, &XpipeImportDialog::inspect);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    const QString defaultDir = QDir::home().filePath(QStringLiteral(".xpipe/storage"));
    if (QDir(defaultDir).exists()) {
        m_path->setText(QDir::toNativeSeparators(defaultDir));
        inspect();
    } else {
        m_summary->setText(QStringLiteral("Seleziona la cartella storage di XPipe."));
    }
}

QString XpipeImportDialog::storageDir() const {
    return QDir::fromNativeSeparators(m_path->text().trimmed());
}

QString XpipeImportDialog::rdpClient() const {
    return m_client->currentData().toString();
}

void XpipeImportDialog::browse() {
    const QString start = storageDir().isEmpty() ? QDir::homePath() : storageDir();
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Cartella storage di XPipe"), start);
    if (dir.isEmpty()) {
        return;
    }
    m_path->setText(QDir::toNativeSeparators(dir));
    inspect();
}

void XpipeImportDialog::inspect() {
    m_import->setEnabled(false);
    if (storageDir().isEmpty()) {
        m_summary->setText(QStringLiteral("Seleziona la cartella storage di XPipe."));
        m_clientSource->clear();
        return;
    }
    QString error;
    const XpipeInspection inspection = inspectXpipeVault(storageDir(), &error);
    if (!error.isEmpty()) {
        m_summary->setText(error);
        m_clientSource->clear();
        return;
    }

    m_client->setCurrentIndex(
        qMax(0, m_client->findData(inspection.client)));
    m_clientSource->setText(
        inspection.xpipeType.isEmpty()
            ? QStringLiteral("Preferenze di XPipe non trovate: client dedotto dal sistema "
                             "operativo. Correggilo se XPipe usava l'altro.")
            : QStringLiteral("Rilevato dalle preferenze di XPipe (rdpClientType: %1).")
                  .arg(inspection.xpipeType));

    QString summary = QStringLiteral("Trovate %1 connessioni SSH e %2 RDP.")
                          .arg(inspection.ssh)
                          .arg(inspection.rdp);
    if (!inspection.unsupported.isEmpty()) {
        QStringList parts;
        for (const auto &[kind, count] : inspection.unsupported) {
            parts << QStringLiteral("%1 %2").arg(kind).arg(count);
        }
        summary += QStringLiteral("\nNon importabili: %1.").arg(parts.join(QStringLiteral(", ")));
    }
    m_summary->setText(summary);
    m_import->setEnabled(inspection.ssh + inspection.rdp > 0);
}
