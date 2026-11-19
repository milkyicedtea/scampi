#pragma once

#include <QDialog>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

// Picks an XPipe storage directory and the RDP client XPipe used.
//
// The client is detected from XPipe's preferences (or the OS) and can be
// overridden: RDP entries launched through mstsc get "must edit" marks.
class XpipeImportDialog : public QDialog {
    Q_OBJECT

public:
    explicit XpipeImportDialog(QWidget *parent = nullptr);

    [[nodiscard]] QString storageDir() const;
    // "mstsc" or "remmina".
    [[nodiscard]] QString rdpClient() const;

private:
    void browse();
    void inspect() const;

    QLineEdit *m_path = nullptr;
    QLabel *m_summary = nullptr;
    QComboBox *m_client = nullptr;
    QLabel *m_clientSource = nullptr;
    QPushButton *m_import = nullptr;
};
