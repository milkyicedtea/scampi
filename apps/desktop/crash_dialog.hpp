#pragma once

#include <QDialog>
#include <QString>
#include <QStringList>

#include "theme.hpp"

class QLabel;
class QPlainTextEdit;
class QPushButton;

// Error window shown by a fresh Scampi process after the main process crashed.
// It shows the persisted report and offers copy / restart / close actions. It
// deliberately has no dependency on the Rust bridge or the database so it
// stays usable when the rest of the application failed.
class CrashDialog : public QDialog {
    Q_OBJECT

public:
    CrashDialog(QString reportPath, QStringList restartArgs, Palette palette, QWidget *parent = nullptr);

    [[nodiscard]] QString reportText() const { return m_report; }
    [[nodiscard]] bool restartRequested() const { return m_restartRequested; }

private:
    void copyReport();
    void restartApplication();
    void openReportFolder();
    [[nodiscard]] QString summarizeReport() const;

    QString m_reportPath;
    QStringList m_restartArgs;
    QString m_report;
    Palette m_palette;
    QLabel *m_status = nullptr;
    QPlainTextEdit *m_details = nullptr;
    QPushButton *m_copyButton = nullptr;
    QPushButton *m_restartButton = nullptr;
    bool m_restartRequested = false;
};
