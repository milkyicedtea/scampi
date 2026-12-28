#pragma once

#include <QCoro/QCoroTask>
#include <QPointer>
#include <QWidget>

#include "rust_api.h"
#include "rust_bridge.hpp"
#include "theme.hpp"

class QInputMethodEvent;
class QTimer;

enum class TerminalColorSource {
    Standard,
    Theme,
    Scheme,
};

struct TerminalOptions {
    QFont font;
    TerminalColorSource colors = TerminalColorSource::Standard;
    QString scheme;
};

class TerminalWidget : public QWidget {
    Q_OBJECT

public:
    TerminalWidget(ConnectionRecord connection, QString password, QString passphrase, JumpHostRecord jump,
                   Palette palette, QWidget *parent = nullptr);
    ~TerminalWidget() override;

    void start();
    // Opens a new shell channel on `parent`'s authenticated connection,
    // starting in `directory` (empty = remote default). Host-key and
    // passphrase prompts do not apply: the parent already authenticated.
    void startShell(ScampiSsh *parent, const QString &directory);
    void retryWithPassphrase(const QString &passphrase, bool jumpHost);
    void cancelPassphrasePrompt();
    [[nodiscard]] qint64 connectionId() const;
    [[nodiscard]] bool isConnected() const;
    [[nodiscard]] qint64 sessionStartedAt() const;
    [[nodiscard]] bool usesTmux() const;
    // Whether start() attaches to the connection's tmux session; set before
    // start(), kept across reconnects.
    void setTmuxRequested(bool requested);
    [[nodiscard]] bool tmuxRequested() const;
    [[nodiscard]] ScampiSsh *sshHandle() const;
    [[nodiscard]] const ConnectionRecord &connectionRecord() const;
    [[nodiscard]] const QString &password() const;
    [[nodiscard]] const QString &passphrase() const;
    [[nodiscard]] const JumpHostRecord &jumpHost() const;
    void setTerminalOptions(const TerminalOptions &options);
    void setTerminalFont(const QFont &font);
    void setColorSource(TerminalColorSource source, const QString &scheme = {});
    void applyPalette(const Palette &palette);
    [[nodiscard]] QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    // C wake-up trampoline: Rust calls it from a runtime thread; it posts
    // `drainSession` to the GUI thread.
    static void notifySession(void *ctx);

signals:
    void sessionEnded(const QString &reason);
    void closeRequested();
    void connectionStateChanged(bool connected);
    void connectionFailed(qint64 id, const QString &message);
    // Transport-level failure: the host did not answer (refused, timeout,
    // DNS, jump host). The sidebar badge should turn red immediately.
    void connectionUnreachable(qint64 id);
    void notification(const QString &message, bool error);
    // Emitted when the SSH layer reports an encrypted key; the owner should
    // prompt and call retryWithPassphrase (or cancelPassphrasePrompt).
    void passphraseRequired(qint64 id, const QString &keyPath, bool jumpHost);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    // Tab/Shift+Tab belong to the remote shell (completion), not to focus
    // navigation: returning false makes QWidget::event deliver them to
    // keyPressEvent.
    bool focusNextPrevChild(bool next) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    // The terminal owns the keyboard while focused: app-wide QAction
    // shortcuts must not fire
    bool event(QEvent *event) override;

private:
    void drainSession();
    QCoro::Task<> trustPendingHostKey();
    QCoro::Task<> uploadPaste(QVector<PasteUploadItem> items);
    void refreshFrame();
    void resizeTerminal();
    bool maybeTrustHostKey(const QString &error);
    void markConnectionFailed(const QString &error);
    QString failedPassphraseKeyPath(const QString &error, bool *jumpHost) const;
    [[nodiscard]] QSize terminalSize() const;
    QByteArray encodeKey(const QKeyEvent *event) const;
    [[nodiscard]] QPoint cellAt(const QPointF &position) const;
    [[nodiscard]] size_t absoluteRow(int visibleRow) const;
    [[nodiscard]] bool cellSelected(int column, int row) const;
    [[nodiscard]] bool hasSelection() const;
    [[nodiscard]] QString selectionText() const;
    void copySelection() const;
    void pasteClipboard();
    void pasteText(const QString &text) const;
    void startPasteUpload(const QVector<PasteUploadItem> &items, const QString &label);
    void clearSelection();
    [[nodiscard]] bool remoteMouseMode() const;
    [[nodiscard]] bool bracketedPasteMode() const;
    void sendMouseEvent(const QMouseEvent *event, int button, bool release) const;
    void sendWheelEvent(int delta, const QPointF &position) const;
    void scrollDisplay(int lines);
    // Forward what the last fed bytes produced: query answers to the remote,
    // OSC 52 copies to the system clipboard.
    void deliverTerminalEvents();
    void resetCursorBlink();
    QRect frameDamage(const ScampiFrame *previous, const ScampiFrame *current) const;
    QPixmap glyphPixmap(uint32_t codepoint, const QColor &foreground, quint16 flags);

    ConnectionRecord m_connection;
    QString m_password;
    QString m_passphrase;
    JumpHostRecord m_jump;
    Palette m_palette;
    QFont m_font;
    TerminalColorSource m_colorSource = TerminalColorSource::Standard;
    QString m_scheme;
    ScampiTerminal *m_terminal = nullptr;
    ScampiSsh *m_ssh = nullptr;
    ScampiFrame *m_frame = nullptr;
    QSize m_terminalSize;
    QString m_status;
    bool m_running = false;
    bool m_connected = false;
    bool m_childShell = false;
    bool m_tmuxRequested = true;
    bool m_unreachableReported = false;
    qint64 m_sessionStartedAt = 0;
    QPoint m_selectionStart{-1, -1};
    QPoint m_selectionEnd{-1, -1};
    bool m_selecting = false;
    bool m_hasSelection = false;
    bool m_uploadBusy = false;
    bool m_cursorBlinkVisible = true;
    uint32_t m_terminalBackground = 0x11111b;
    uint32_t m_terminalCursor = 0xf5e0dc;
    QString m_imePreedit;
    QString m_lastStatus;
    QString m_lastError;
    bool m_failed = false;
    QTimer *m_cursorBlinkTimer = nullptr;
    QHash<quint64, QPixmap> m_glyphCache;
};
