#pragma once

#include <QDialog>
#include <QString>

#include "theme.hpp"

class QLabel;
class QLineEdit;
class QListWidget;
class SchemePreview;

// Picker for the terminal color schemes bundled with the application. The
// dialog does not apply anything itself: the caller reads selectedScheme().
class TerminalSchemeDialog : public QDialog {
    Q_OBJECT

public:
    TerminalSchemeDialog(const Palette &palette, const QString &current, QWidget *parent = nullptr);

    [[nodiscard]] QString selectedScheme() const;

private:
    void applyFilter(const QString &text) const;
    void updatePreview() const;

    Palette m_palette;
    QLineEdit *m_filter = nullptr;
    QListWidget *m_list = nullptr;
    QLabel *m_schemeLabel = nullptr;
    SchemePreview *m_preview = nullptr;
};
