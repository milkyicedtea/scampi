#pragma once

#include <QDialog>

#include "rust_bridge.h"

class QPushButton;
class QTableWidget;

class KeyManagerDialog : public QDialog {
    Q_OBJECT

public:
    explicit KeyManagerDialog(QWidget *parent = nullptr);

signals:
    void keysChanged();

private:
    void setupUi();
    void refresh();
    void generateKey();
    void importKey();
    void exportPublicKey();
    void deleteKey();
    void copyFingerprint();
    [[nodiscard]] QString selectedPath() const;
    [[nodiscard]] static QString defaultKeyDirectory();

    QTableWidget *m_table = nullptr;
    QPushButton *m_generate = nullptr;
    QPushButton *m_import = nullptr;
    QPushButton *m_export = nullptr;
    QPushButton *m_delete = nullptr;
    QPushButton *m_copy = nullptr;
};
