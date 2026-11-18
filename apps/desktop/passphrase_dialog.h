#pragma once

#include <QDialog>
#include <QString>

class QCheckBox;
class QLineEdit;

// Passphrase prompt used when the SSH layer reports an encrypted key. The
// "save" checkbox controls the keyring entry; an empty saved passphrase means
// the key needs none, while unchecked removes the entry.
class PassphraseDialog : public QDialog {
    Q_OBJECT

public:
    PassphraseDialog(const QString &keyPath, const QString &title, const QString &prompt, bool saveByDefault,
                     QWidget *parent = nullptr);

    [[nodiscard]] QString passphrase() const;
    [[nodiscard]] bool saveToKeyring() const;

private:
    QLineEdit *m_passphrase = nullptr;
    QCheckBox *m_save = nullptr;
};
