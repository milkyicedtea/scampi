#pragma once

#include <QColor>
#include <QString>
#include <QWidget>

#include "theme.h"

class QGraphicsOpacityEffect;
class QPropertyAnimation;
class QTimer;

enum class ToastKind {
    Info,
    Success,
    // Something was switched off on purpose (e.g. Tailscale down): grey dot,
    // the color of the stopped Tailscale pill.
    Inactive,
    Error,
};

// Remmona `ui/widgets/toast.py`: floating notification in the window's
// bottom-right corner, above the status bar. Fixed size from the text (one
// line up to 420 px, else two), fade in/out, click to dismiss, follows the
// parent's resizes. A new toast replaces the visible one.
class Toast : public QWidget {
    Q_OBJECT

public:
    static Toast *showOn(QWidget *window, const QString &text, ToastKind kind, const Palette &palette);

    void dismiss();
    [[nodiscard]] QString text() const { return m_text; }
    [[nodiscard]] QColor accent() const { return m_accent; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    Toast(QWidget *parent, const QString &text, ToastKind kind, const Palette &palette);
    void reposition();
    void onFadeFinished();

    QString m_text;
    QColor m_background;
    QColor m_border;
    QColor m_foreground;
    QColor m_accent;
    QGraphicsOpacityEffect *m_effect = nullptr;
    QPropertyAnimation *m_fade = nullptr;
    QTimer *m_dismissTimer = nullptr;
    bool m_dismissing = false;
};
