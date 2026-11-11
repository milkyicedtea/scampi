#pragma once

#include <QPoint>
#include <QString>
#include <QWidget>

class QLabel;

// One themed tooltip window. `install()` replaces native QToolTip rendering:
// any widget `setToolTip()` and any item view `Qt::ToolTipRole` keeps working,
// but the text is drawn by this widget.
class Tooltip : public QWidget {
public:
    // Installs the application-wide hover tracker. Safe to call repeatedly.
    static void install();

    // `anchor` becomes the tooltip's parent, like QToolTip does, so window
    // managers (notably Wayland) can place it relative to the right surface.
    explicit Tooltip(QWidget *anchor = nullptr);

    void showText(const QString &text, const QPoint &globalPosition);

private:
    QLabel *m_label = nullptr;
};
