#pragma once

#include <QCoroTask>
#include <QDialog>

#include "rust_bridge.hpp"

class QLabel;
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
    // Each flow is a coroutine that holds the busy state while the bridge
    // works, so a double click cannot start a second one.
    QCoro::Task<> refresh();
    QCoro::Task<> generateKey();
    QCoro::Task<> importKey();
    QCoro::Task<> exportPublicKey();
    QCoro::Task<> deleteKey();
    void copyFingerprint();
    void setBusy(bool busy, const QString &message = {});
    void updateActions();
    void showKeys(const QVector<ManagedKeyRecord> &keys);
    [[nodiscard]] QString selectedPath() const;
    [[nodiscard]] static QString defaultKeyDirectory();

    QTableWidget *m_table = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_generate = nullptr;
    QPushButton *m_import = nullptr;
    QPushButton *m_export = nullptr;
    QPushButton *m_delete = nullptr;
    QPushButton *m_copy = nullptr;
    bool m_busy = false;
};
