#include "passphrase_dialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>

PassphraseDialog::PassphraseDialog(const QString &keyPath, const QString &title,
                                   const QString &prompt, bool saveByDefault,
                                   QWidget *parent)
    : QDialog(parent) {
    setWindowTitle(title);
    setModal(true);
    setMinimumWidth(460);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 18, 18, 14);
    layout->setSpacing(10);

    auto *promptLabel = new QLabel(prompt, this);
    promptLabel->setWordWrap(true);
    layout->addWidget(promptLabel);

    m_passphrase = new QLineEdit(this);
    m_passphrase->setObjectName(QStringLiteral("passphraseEdit"));
    m_passphrase->setEchoMode(QLineEdit::Password);
    m_passphrase->setPlaceholderText(QStringLiteral("Passphrase"));
    layout->addWidget(m_passphrase);

    auto *pathLabel = new QLabel(keyPath, this);
    pathLabel->setWordWrap(true);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(pathLabel);

    m_save = new QCheckBox(QStringLiteral("Salva nel keyring"), this);
    m_save->setObjectName(QStringLiteral("passphraseSaveCheck"));
    m_save->setChecked(saveByDefault);
    m_save->setToolTip(
        QStringLiteral("Se disattivato la passphrase non viene salvata. Una "
                       "passphrase vuota salvata indica che la chiave non è "
                       "cifrata."));
    layout->addWidget(m_save);

    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    m_passphrase->setFocus();
}

QString PassphraseDialog::passphrase() const {
    return m_passphrase->text();
}

bool PassphraseDialog::saveToKeyring() const {
    return m_save->isChecked();
}
