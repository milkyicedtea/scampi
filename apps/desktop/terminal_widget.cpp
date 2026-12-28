#include "terminal_widget.hpp"

#include "terminal_schemes.hpp"

#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QRandomGenerator>
#include <QRawFont>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <utility>

namespace {

constexpr uint16_t FlagInverse = 0x0001;
constexpr uint16_t FlagBold = 0x0002;
constexpr uint16_t FlagItalic = 0x0004;
constexpr uint16_t FlagUnderline = 0x0008;
constexpr uint16_t FlagDim = 0x0080;
constexpr uint16_t FlagStrikeout = 0x0200;
constexpr uint16_t FlagHidden = 0x0100;
constexpr uint16_t FlagWideSpacer = 0x0040;
constexpr uint16_t FlagLeadingWideSpacer = 0x0400;
constexpr uint16_t FlagDoubleUnderline = 0x0800;
constexpr uint16_t FlagUndercurl = 0x1000;
constexpr uint16_t FlagDottedUnderline = 0x2000;
constexpr uint16_t FlagDashedUnderline = 0x4000;
constexpr uint16_t FlagAllUnderlines =
    FlagUnderline | FlagDoubleUnderline | FlagUndercurl | FlagDottedUnderline | FlagDashedUnderline;
constexpr uint32_t ModeAppCursor = 1U << 1;
constexpr uint32_t ModeMouseClick = 1U << 3;
constexpr uint32_t ModeBracketedPaste = 1U << 4;
constexpr uint32_t ModeSgrMouse = 1U << 5;
constexpr uint32_t ModeMouseMotion = 1U << 6;
constexpr uint32_t ModeMouseDrag = 1U << 13;
constexpr qint64 MaxPasteBytes = 32LL * 1024 * 1024;
constexpr int MaxPasteFiles = 10;

constexpr auto NerdFontFamily = QLatin1String("JetBrainsMono Nerd Font Mono");

// Nerd Fonts, Powerline and Material Design icons live in the Private Use
// Areas: E000-F8FF in the BMP, F0000-FFFFD in planes 15 and 16.
bool isNerdFontCodepoint(const uint32_t codepoint) {
    return (codepoint >= 0xe000 && codepoint <= 0xf8ff) || codepoint >= 0xf0000;
}

// Font for one cell. Private-use icons missing from the terminal font are drawn
// with the bundled Nerd Font Mono: it advances 0.6 em, matching a mono text
// font, so icons fill the cell. A symbols-only font advances 1 em and its
// glyphs would be clipped by the cell.
QFont glyphFont(const QFont &terminalFont, const uint32_t codepoint, const quint16 flags) {
    QFont font = terminalFont;
    if (isNerdFontCodepoint(codepoint) && !QRawFont::fromFont(terminalFont).supportsCharacter(codepoint)) {
        QFont nerd(NerdFontFamily);
        const qreal pointSize = terminalFont.pointSizeF() > 0 ? terminalFont.pointSizeF() : 11.0;
        nerd.setPointSizeF(pointSize);
        nerd.setStyleHint(QFont::Monospace);
        if (QRawFont::fromFont(nerd).supportsCharacter(codepoint)) {
            font = std::move(nerd);
        }
    }
    font.setBold((flags & FlagBold) != 0);
    font.setItalic((flags & FlagItalic) != 0);
    return font;
}

QFont normalizedTerminalFont(QFont font) {
    font.setStyleHint(QFont::Monospace);
    return font;
}

struct TerminalPaletteSpec {
    std::array<uint32_t, 16> ansi{};
    uint32_t foreground = 0;
    uint32_t background = 0;
    uint32_t cursor = 0;
};

TerminalPaletteSpec terminalPaletteSpec(const TerminalColorSource source, const QString &schemeName,
                                        const Palette &palette) {
    switch (source) {
    case TerminalColorSource::Theme:
        return TerminalPaletteSpec{
            .ansi = palette.ansi,
            .foreground = palette.terminalForeground,
            .background = palette.terminalBackground,
            .cursor = palette.terminalCursor,
        };
    case TerminalColorSource::Scheme:
        if (const TerminalScheme *scheme = findTerminalScheme(schemeName)) {
            return TerminalPaletteSpec{
                .ansi = scheme->ansi,
                .foreground = scheme->foreground,
                .background = scheme->background,
                .cursor = scheme->cursor,
            };
        }
        break;
    case TerminalColorSource::Standard:
        break;
    }
    return TerminalPaletteSpec{
        .ansi = StandardAnsiColors,
        .foreground = 0xe5e5e5,
        .background = 0x000000,
        .cursor = 0xffffff,
    };
}

QString sanitizePasteName(const QString &name) {
    QString base = name;
    base.replace(QLatin1Char('\\'), QLatin1Char('/'));
    base = QFileInfo(base).fileName();
    static const QRegularExpression invalidChars(QStringLiteral("[^A-Za-z0-9._-]+"));
    base.replace(invalidChars, QStringLiteral("_"));
    while (base.startsWith(QLatin1Char('.')) || base.startsWith(QLatin1Char('-')) ||
           base.startsWith(QLatin1Char('_'))) {
        base.remove(0, 1);
    }
    if (constexpr int maxLength = 80; base.size() > maxLength) {
        const int dot = base.lastIndexOf(QLatin1Char('.'));
        QString extension = dot > 0 ? base.mid(dot) : QString();
        if (extension.size() > 16) {
            extension.clear();
        }
        base = base.left(maxLength - extension.size()) + extension;
    }
    return base.isEmpty() ? QStringLiteral("file") : base;
}

QString pasteTimestamp() { return QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")); }

QString pasteToken() {
    return QStringLiteral("%1").arg(QRandomGenerator::global()->bounded(0x10000), 4, 16, QLatin1Char('0'));
}

QString uniquePasteName(const QString &candidate, QSet<QString> &used) {
    if (!used.contains(candidate)) {
        used.insert(candidate);
        return candidate;
    }
    const int dot = candidate.lastIndexOf(QLatin1Char('.'));
    const QString stem = dot > 0 ? candidate.left(dot) : candidate;
    const QString extension = dot > 0 ? candidate.mid(dot) : QString();
    int index = 2;
    QString name;
    do {
        name = QStringLiteral("%1-%2%3").arg(stem).arg(index).arg(extension);
        index++;
    } while (used.contains(name));
    used.insert(name);
    return name;
}

QByteArray clipboardImagePng(const QMimeData *mime) {
    if (mime == nullptr) {
        return {};
    }
    if (mime->hasFormat(QStringLiteral("image/png"))) {
        if (const QByteArray png = mime->data(QStringLiteral("image/png")); !png.isEmpty()) {
            return png;
        }
    }
    if (!mime->hasImage()) {
        return {};
    }
    auto image = qvariant_cast<QImage>(mime->imageData());
    if (image.isNull()) {
        const auto pixmap = qvariant_cast<QPixmap>(mime->imageData());
        image = pixmap.toImage();
    }
    if (image.isNull()) {
        return {};
    }
    QBuffer buffer;
    if (!buffer.open(QIODevice::WriteOnly)) {
        return {};
    }
    return image.save(&buffer, "PNG") ? buffer.data() : QByteArray();
}

bool clipboardHasImageOrFiles(const QMimeData *mime) {
    if (mime == nullptr) {
        return false;
    }
    if (mime->hasImage() || mime->hasFormat(QStringLiteral("image/png"))) {
        return true;
    }
    return std::ranges::any_of(
        mime->urls(), [](const QUrl &url) { return url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile(); });
}

QString shellQuote(const QString &value) {
    QString quoted = value;
    quoted.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
}

QVector<PasteUploadItem> pasteItemsFromMime(const QMimeData *mime, QString *label, QString *error) {
    QVector<PasteUploadItem> items;
    if (label != nullptr) {
        label->clear();
    }
    if (error != nullptr) {
        error->clear();
    }
    if (mime == nullptr) {
        return items;
    }

    if (const QByteArray png = clipboardImagePng(mime); !png.isEmpty()) {
        if (png.size() > MaxPasteBytes) {
            if (error != nullptr) {
                *error = QStringLiteral("Immagine troppo grande (%1 MB, max 32 MB).")
                             .arg(png.size() / 1024.0 / 1024.0, 0, 'f', 1);
            }
            return {};
        }
        PasteUploadItem item;
        item.name = QStringLiteral("img-%1-%2.png").arg(pasteTimestamp(), pasteToken());
        item.data = png;
        items.append(item);
        if (label != nullptr) {
            *label = QStringLiteral("immagine");
        }
        return items;
    }

    if (mime->hasUrls()) {
        QStringList files;
        for (const QList<QUrl> urls = mime->urls(); const QUrl &url : urls) {
            if (!url.isLocalFile()) {
                continue;
            }
            if (const QString path = url.toLocalFile(); QFileInfo(path).isFile()) {
                files.append(path);
            }
        }
        if (files.size() > MaxPasteFiles) {
            files = files.mid(0, MaxPasteFiles);
        }
        const QString timestamp = pasteTimestamp();
        QSet<QString> used;
        for (const QString &path : std::as_const(files)) {
            const QFileInfo info(path);
            if (info.size() > MaxPasteBytes) {
                if (error != nullptr) {
                    *error = QStringLiteral("%1: troppo grande (%2 MB, max 32 MB).")
                                 .arg(info.fileName())
                                 .arg(info.size() / 1024.0 / 1024.0, 0, 'f', 1);
                }
                return {};
            }
            PasteUploadItem item;
            const QString base = sanitizePasteName(info.fileName());
            item.name = uniquePasteName(QStringLiteral("%1-%2").arg(timestamp, base), used);
            item.localPath = path;
            items.append(item);
        }
        if (!items.isEmpty() && label != nullptr) {
            *label =
                files.size() == 1 ? QFileInfo(files.first()).fileName() : QStringLiteral("%1 file").arg(files.size());
        }
        return items;
    }
    return items;
}

QColor colorFromRgb(const uint32_t value) {
    return {static_cast<int>((value >> 16) & 0xff), static_cast<int>((value >> 8) & 0xff),
            static_cast<int>(value & 0xff)};
}

QString cellText(const uint32_t codepoint) {
    if (codepoint == 0) {
        return {};
    }
    if (codepoint <= 0xffff) {
        return {static_cast<QChar>(codepoint)};
    }
    return QString::fromUcs4(reinterpret_cast<const char32_t *>(&codepoint), 1);
}

QByteArray keySequence(const char *normal, const char *application, const bool appCursor) {
    return {appCursor ? application : normal};
}

// Button number of the xterm mouse protocol, -1 for buttons never forwarded
// (the right button keeps Scampi's context menu).
int remoteButton(const Qt::MouseButton button) {
    switch (button) {
    case Qt::LeftButton:
        return 0;
    case Qt::MiddleButton:
        return 1;
    default:
        return -1;
    }
}

} // namespace

TerminalWidget::TerminalWidget(ConnectionRecord connection, QString password, QString passphrase, JumpHostRecord jump,
                               Palette palette, QWidget *parent)
    : QWidget(parent)
    , m_connection(std::move(connection))
    , m_password(std::move(password))
    , m_passphrase(std::move(passphrase))
    , m_jump(std::move(jump))
    , m_palette(std::move(palette)) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAttribute(Qt::WA_InputMethodEnabled);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAcceptDrops(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    m_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    m_font.setPointSize(11);
    m_font = normalizedTerminalFont(m_font);

    const auto [ansi, foreground, background, cursor] =
        terminalPaletteSpec(TerminalColorSource::Standard, QString(), m_palette);
    m_terminalBackground = background;
    m_terminalCursor = cursor;
    m_terminal = scampi_terminal_new_with_palette(80, 24, ansi.data(), foreground, background, cursor);
    m_terminalSize = QSize(80, 24);

    m_cursorBlinkTimer = new QTimer(this);
    m_cursorBlinkTimer->setInterval(530);
    connect(m_cursorBlinkTimer, &QTimer::timeout, this, [this] {
        m_cursorBlinkVisible = !m_cursorBlinkVisible;
        if (m_frame != nullptr && m_frame->cursor_row >= 0) {
            const QFontMetrics metrics(m_font);
            const int cellWidth = std::max(1, metrics.horizontalAdvance(QChar('M')));
            const int cellHeight = std::max(1, metrics.height());
            update(QRect(m_frame->cursor_col * cellWidth, m_frame->cursor_row * cellHeight, cellWidth, cellHeight));
        }
    });
    m_cursorBlinkTimer->start();
}

TerminalWidget::~TerminalWidget() {
    if (m_cursorBlinkTimer != nullptr) {
        m_cursorBlinkTimer->stop();
    }
    if (m_frame != nullptr) {
        scampi_terminal_frame_free(m_frame);
        m_frame = nullptr;
    }
    if (m_ssh != nullptr) {
        scampi_ssh_free(m_ssh);
        m_ssh = nullptr;
    }
    if (m_terminal != nullptr) {
        scampi_terminal_free(m_terminal);
        m_terminal = nullptr;
    }
}

qint64 TerminalWidget::connectionId() const { return m_connection.id; }

bool TerminalWidget::isConnected() const { return m_connected; }

ScampiSsh *TerminalWidget::sshHandle() const { return m_ssh; }

const ConnectionRecord &TerminalWidget::connectionRecord() const { return m_connection; }

const QString &TerminalWidget::password() const { return m_password; }

const QString &TerminalWidget::passphrase() const { return m_passphrase; }

const JumpHostRecord &TerminalWidget::jumpHost() const { return m_jump; }

qint64 TerminalWidget::sessionStartedAt() const { return m_sessionStartedAt; }

bool TerminalWidget::usesTmux() const { return m_ssh != nullptr && scampi_ssh_uses_tmux(m_ssh) != 0; }

void TerminalWidget::setTmuxRequested(const bool requested) { m_tmuxRequested = requested; }

bool TerminalWidget::tmuxRequested() const { return m_tmuxRequested; }

void TerminalWidget::start() {
    if (m_connected) {
        m_connected = false;
        m_sessionStartedAt = 0;
        emit connectionStateChanged(false);
    }
    resizeTerminal();
    m_status = QStringLiteral("Connessione a %1…").arg(m_connection.host);
    m_lastError.clear();
    m_failed = false;
    const SettingsRecord settings = loadSettings();

    const auto authJson = [](const ConnectionRecord &connection, const QString &password, const QString &passphrase) {
        QJsonObject auth{
            {QStringLiteral("auth_type"), authTypeName(connection.authType)},
        };
        if (!password.isEmpty()) {
            auth.insert(QStringLiteral("password"), password);
        }
        if (!connection.keyPath.isEmpty()) {
            auth.insert(QStringLiteral("key_path"), connection.keyPath);
        }
        if (!passphrase.isEmpty()) {
            auth.insert(QStringLiteral("passphrase"), passphrase);
        }
        return auth;
    };

    QJsonObject config{
        {QStringLiteral("host"), m_connection.host},
        {QStringLiteral("port"), m_connection.port},
        {QStringLiteral("username"), m_connection.username},
        {QStringLiteral("cols"), m_terminalSize.width()},
        {QStringLiteral("rows"), m_terminalSize.height()},
        {QStringLiteral("connection_id"), static_cast<double>(m_connection.id)},
        {QStringLiteral("keepalive_seconds"), settings.sshKeepaliveSeconds},
        {QStringLiteral("legacy_algorithms"), settings.sshLegacyAlgorithms},
        {QStringLiteral("tmux"), m_tmuxRequested},
        {QStringLiteral("legacy_tmux"), settings.sshLegacyTmux},
    };
    config.insert(QStringLiteral("auth_type"), authTypeName(m_connection.authType));
    const QJsonObject auth = authJson(m_connection, m_password, m_passphrase);
    for (auto it = auth.constBegin(); it != auth.constEnd(); ++it) {
        config.insert(it.key(), it.value());
    }
    if (m_jump.present) {
        QJsonObject jump{
            {QStringLiteral("host"), m_jump.connection.host},
            {QStringLiteral("port"), m_jump.connection.port},
            {QStringLiteral("username"), m_jump.connection.username},
        };
        const QJsonObject jumpAuth = authJson(m_jump.connection, m_jump.password, m_jump.passphrase);
        for (auto it = jumpAuth.constBegin(); it != jumpAuth.constEnd(); ++it) {
            jump.insert(it.key(), it.value());
        }
        config.insert(QStringLiteral("jump"), jump);
    }

    if (m_ssh != nullptr) {
        scampi_ssh_free(m_ssh);
        m_ssh = nullptr;
    }
    m_ssh = sshConnect(config, &TerminalWidget::notifySession, this);
    if (m_ssh == nullptr) {
        m_running = false;
        markConnectionFailed(QStringLiteral("Impossibile avviare la sessione SSH."));
        return;
    }
    m_running = true;
    update();
}

void TerminalWidget::startShell(ScampiSsh *parent, const QString &directory) {
    m_childShell = true;
    resizeTerminal();
    m_status = QStringLiteral("Apertura terminale su %1…").arg(m_connection.host);
    m_lastError.clear();
    m_failed = false;
    m_unreachableReported = false;
    if (m_ssh != nullptr) {
        scampi_ssh_free(m_ssh);
        m_ssh = nullptr;
    }
    m_ssh = sshOpenShell(parent, m_terminalSize.width(), m_terminalSize.height(), directory,
                         &TerminalWidget::notifySession, this);
    if (m_ssh == nullptr) {
        m_running = false;
        markConnectionFailed(QStringLiteral("Impossibile aprire il terminale sulla sessione SSH."));
        return;
    }
    m_running = true;
    update();
}

void TerminalWidget::notifySession(void *ctx) {
    auto *widget = static_cast<TerminalWidget *>(ctx);
    // Runtime thread: never touch the widget here, and never call
    // scampi_ssh_read (it would race the GUI drain).
    QTimer::singleShot(0, widget, [widget] { widget->drainSession(); });
}

void TerminalWidget::drainSession() {
    if (!m_running || m_ssh == nullptr) {
        return;
    }

    switch (static_cast<ScampiSshStatus>(scampi_ssh_status(m_ssh))) {
    case ScampiSshConnected: {
        m_failed = false;
        if (!m_connected) {
            m_connected = true;
            m_sessionStartedAt = QDateTime::currentMSecsSinceEpoch();
            emit connectionStateChanged(true);
        }
        std::array<uint8_t, 8192> buffer{};
        while (true) {
            const intptr_t count = scampi_ssh_read(m_ssh, buffer.data(), buffer.size());
            if (count <= 0) {
                break;
            }
            scampi_terminal_feed(m_terminal, buffer.data(), static_cast<size_t>(count));
        }
        deliverTerminalEvents();
        m_status.clear();
        break;
    }
    case ScampiSshError: {
        char *raw = scampi_ssh_error(m_ssh);
        const QString error = raw != nullptr ? QString::fromUtf8(raw) : QStringLiteral("Errore SSH");
        if (raw != nullptr) {
            scampi_string_free(raw);
        }
        m_status = error;
        m_lastError = error;
        m_running = false;
        if (m_connected) {
            m_connected = false;
            m_sessionStartedAt = 0;
            emit connectionStateChanged(false);
        }
        // Transport failures turn the sidebar badge red at once; auth and
        // host-key failures must not (the host answered).
        if (!m_childShell && !m_unreachableReported && sshErrorKind(m_ssh) == SCAMPI_SSH_ERROR_UNREACHABLE) {
            m_unreachableReported = true;
            emit connectionUnreachable(m_connection.id);
        }
        // A child shell reuses an authenticated connection: host-key and
        // passphrase recovery belong to the parent.
        if (!m_childShell && maybeTrustHostKey(error)) {
            return;
        }
        if (!m_childShell && sshErrorKind(m_ssh) == SCAMPI_SSH_ERROR_PASSPHRASE) {
            bool jumpHost = false;
            if (const QString keyPath = failedPassphraseKeyPath(error, &jumpHost); !keyPath.isEmpty()) {
                m_status = QStringLiteral("Passphrase richiesta per %1…").arg(QFileInfo(keyPath).fileName());
                update();
                // Leave the polling callback before opening a modal prompt.
                QTimer::singleShot(0, this, [this, id = m_connection.id, keyPath, jumpHost] {
                    emit passphraseRequired(id, keyPath, jumpHost);
                });
                return;
            }
        }
        markConnectionFailed(error);
        emit connectionFailed(m_connection.id, error);
        emit sessionEnded(error);
        break;
    }
    case ScampiSshDisconnected:
        m_status = QStringLiteral("Sessione terminata.");
        m_running = false;
        if (m_connected) {
            m_connected = false;
            m_sessionStartedAt = 0;
            emit connectionStateChanged(false);
        }
        emit sessionEnded(m_status);
        break;
    case ScampiSshConnecting:
    default:
        // Values outside the Rust constants are treated as still connecting.
        m_status = QStringLiteral("Connessione a %1…").arg(m_connection.host);
        break;
    }

    refreshFrame();
}

void TerminalWidget::setTerminalOptions(const TerminalOptions &options) {
    if (!options.font.family().isEmpty()) {
        setTerminalFont(options.font);
    }
    setColorSource(options.colors, options.scheme);
}

void TerminalWidget::setTerminalFont(const QFont &font) {
    m_font = normalizedTerminalFont(font);
    m_glyphCache.clear();
    // Cell metrics changed: resizeTerminal() reflows the grid only when the
    // column/row count actually changes, so no spurious PTY resize.
    resizeTerminal();
    update();
}

void TerminalWidget::setColorSource(const TerminalColorSource source, const QString &scheme) {
    m_colorSource = source;
    m_scheme = source == TerminalColorSource::Scheme ? scheme : QString();
    const auto [ansi, foreground, background, cursor] = terminalPaletteSpec(m_colorSource, m_scheme, m_palette);
    m_terminalBackground = background;
    m_terminalCursor = cursor;
    if (m_terminal != nullptr) {
        scampi_terminal_set_palette(m_terminal, ansi.data(), foreground, background, cursor);
        refreshFrame();
    }
    update();
}

void TerminalWidget::applyPalette(const Palette &palette) {
    m_palette = palette;
    if (m_colorSource == TerminalColorSource::Theme) {
        setColorSource(m_colorSource, m_scheme);
    } else {
        update();
    }
}

void TerminalWidget::refreshFrame() {
    if (m_terminal == nullptr) {
        return;
    }
    ScampiFrame *next = scampi_terminal_frame(m_terminal);
    QRect dirty = frameDamage(m_frame, next);
    const bool statusChanged = m_status != m_lastStatus;
    m_lastStatus = m_status;
    if (m_frame != nullptr) {
        scampi_terminal_frame_free(m_frame);
    }
    m_frame = next;
    if (statusChanged) {
        dirty = rect();
    }
    if (!dirty.isEmpty()) {
        update(dirty.adjusted(-1, -1, 1, 1));
    }
}

QRect TerminalWidget::frameDamage(const ScampiFrame *previous, const ScampiFrame *current) const {
    if (previous == nullptr || current == nullptr) {
        return rect();
    }
    if (previous->cols != current->cols || previous->rows != current->rows ||
        previous->history_size != current->history_size || previous->display_offset != current->display_offset ||
        previous->cell_count != current->cell_count) {
        return rect();
    }
    const QFontMetrics metrics(m_font);
    const int cellWidth = std::max(1, metrics.horizontalAdvance(QChar('M')));
    const int cellHeight = std::max(1, metrics.height());
    int minRow = static_cast<int>(current->rows);
    int maxRow = -1;
    int minColumn = static_cast<int>(current->cols);
    int maxColumn = -1;
    for (size_t row = 0; row < current->rows; ++row) {
        for (size_t column = 0; column < current->cols; ++column) {
            const size_t index = (row * current->cols) + column;
            if (index >= current->cell_count || index >= previous->cell_count) {
                continue;
            }
            const ScampiCell &a = previous->cells[index];
            if (const ScampiCell &b = current->cells[index];
                a.ch == b.ch && a.fg == b.fg && a.bg == b.bg && a.flags == b.flags && a.wide == b.wide) {
                continue;
            }
            minRow = std::min(minRow, static_cast<int>(row));
            maxRow = std::max(maxRow, static_cast<int>(row));
            minColumn = std::min(minColumn, static_cast<int>(column));
            maxColumn = std::max(maxColumn, static_cast<int>(column));
        }
    }
    const bool cursorChanged = previous->cursor_row != current->cursor_row ||
        previous->cursor_col != current->cursor_col || previous->cursor_visible != current->cursor_visible ||
        previous->cursor_shape != current->cursor_shape;
    const auto includeCursor = [&](const ScampiFrame *frame) {
        if (frame->cursor_visible && frame->cursor_row >= 0 && std::cmp_less(frame->cursor_row, frame->rows) &&
            frame->cursor_col < frame->cols) {
            minRow = std::min(minRow, frame->cursor_row);
            maxRow = std::max(maxRow, frame->cursor_row);
            minColumn = std::min(minColumn, static_cast<int>(frame->cursor_col));
            maxColumn = std::max(maxColumn, static_cast<int>(frame->cursor_col));
        }
    };
    if (cursorChanged) {
        includeCursor(previous);
        includeCursor(current);
    }
    if (maxRow < 0) {
        return {};
    }
    return {minColumn * cellWidth, minRow * cellHeight, (maxColumn - minColumn + 1) * cellWidth,
            (maxRow - minRow + 1) * cellHeight};
}

void TerminalWidget::retryWithPassphrase(const QString &passphrase, const bool jumpHost) {
    if (jumpHost) {
        m_jump.passphrase = passphrase;
        if (!m_connection.keyPath.isEmpty() && m_connection.keyPath == m_jump.connection.keyPath) {
            m_passphrase = passphrase;
        }
    } else {
        m_passphrase = passphrase;
    }
    m_status = QStringLiteral("Connessione a %1…").arg(m_connection.host);
    start();
}

void TerminalWidget::cancelPassphrasePrompt() {
    const QString error = m_lastError.isEmpty() ? m_status : m_lastError;
    markConnectionFailed(error);
    emit connectionFailed(m_connection.id, error);
    emit sessionEnded(error);
}

void TerminalWidget::markConnectionFailed(const QString &error) {
    m_lastError = error.isEmpty() ? QStringLiteral("Errore SSH") : error;
    m_failed = true;
    const QString prompt = m_childShell ? QStringLiteral("Premi Invio per chiudere")
                                        : QStringLiteral("Premi R per riprovare o Invio per chiudere");
    m_status = QStringLiteral("%1\n%2").arg(m_lastError, prompt);
    update();
}

QString TerminalWidget::failedPassphraseKeyPath(const QString &error, bool *jumpHost) const {
    QString jumpPath = m_jump.present ? m_jump.connection.keyPath : QString();
    if (!jumpPath.isEmpty() && error.contains(jumpPath)) {
        *jumpHost = true;
        return jumpPath;
    }
    if (!m_connection.keyPath.isEmpty()) {
        *jumpHost = false;
        return m_connection.keyPath;
    }
    if (!jumpPath.isEmpty()) {
        *jumpHost = true;
        return jumpPath;
    }
    return {};
}

bool TerminalWidget::maybeTrustHostKey(const QString &error) {
    if (m_ssh == nullptr) {
        return false;
    }
    char *raw = scampi_ssh_host_key_info(m_ssh);
    const QString json = raw != nullptr ? QString::fromUtf8(raw) : QString();
    if (raw != nullptr) {
        scampi_string_free(raw);
    }
    const QJsonObject response = QJsonDocument::fromJson(json.toUtf8()).object();
    const QJsonObject data = response.value(QStringLiteral("data")).toObject();
    if (!data.value(QStringLiteral("present")).toBool()) {
        return false;
    }

    const QString host = data.value(QStringLiteral("host")).toString();
    const int port = data.value(QStringLiteral("port")).toInt();
    const QString fingerprint = data.value(QStringLiteral("fingerprint")).toString();

    if (data.value(QStringLiteral("changed")).toBool()) {
        QMessageBox::critical(this, QStringLiteral("Host key cambiata"),
                              QStringLiteral("La chiave host di %1:%2 è cambiata.\n\n"
                                             "Fingerprint: %3\n\n"
                                             "Connessione bloccata: possibile MITM o chiave rigenerata.")
                                  .arg(host)
                                  .arg(port)
                                  .arg(fingerprint));
        return false;
    }

    const QMessageBox::StandardButton answer =
        QMessageBox::question(this, QStringLiteral("Host SSH sconosciuto"),
                              QStringLiteral("L'host %1:%2 non è in known_hosts.\n\n"
                                             "Fingerprint SHA256: %3\n\n"
                                             "Verifica il fingerprint e aggiungi l'host a known_hosts?")
                                  .arg(host)
                                  .arg(port)
                                  .arg(fingerprint),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        m_status = error;
        return false;
    }

    // The request copies the pending key before it returns; the session can be
    // freed or replaced while the file write runs.
    trustPendingHostKey();
    m_status = QStringLiteral("Salvataggio host key…");
    update();
    return true;
}

QCoro::Task<> TerminalWidget::trustPendingHostKey() {
    const QPointer<TerminalWidget> self(this);
    ScampiSsh *const session = m_ssh;
    const std::shared_ptr<BridgeRequest<bool>> request = std::make_shared<BridgeRequest<bool>>(trustHostKey(session));
    const Result<bool> trusted = co_await *request;
    if (self.isNull()) {
        co_return;
    }
    if (!trusted.ok || !trusted.value) {
        markConnectionFailed(QStringLiteral("Impossibile salvare la host key in known_hosts."));
        co_return;
    }
    if (m_ssh == session) {
        scampi_ssh_free(m_ssh);
        m_ssh = nullptr;
    }
    m_status = QStringLiteral("Host key salvata. Riconnessione…");
    start();
}

QSize TerminalWidget::terminalSize() const {
    const QFontMetrics metrics(m_font);
    const int cellWidth = std::max(1, metrics.horizontalAdvance(QChar('M')));
    const int cellHeight = std::max(1, metrics.height());
    return {std::max(2, width() / cellWidth), std::max(1, height() / cellHeight)};
}

void TerminalWidget::resizeTerminal() {
    const QSize size = terminalSize();
    if (size == m_terminalSize) {
        return;
    }
    m_terminalSize = size;
    scampi_terminal_resize(m_terminal, static_cast<uint32_t>(size.width()), static_cast<uint32_t>(size.height()));
    clearSelection();
    if (m_ssh != nullptr) {
        scampi_ssh_resize(m_ssh, static_cast<uint32_t>(size.width()), static_cast<uint32_t>(size.height()));
    }
    refreshFrame();
}

void TerminalWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    resizeTerminal();
}

void TerminalWidget::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    setFocus(Qt::OtherFocusReason);
}

void TerminalWidget::focusInEvent(QFocusEvent *event) {
    QWidget::focusInEvent(event);
    resetCursorBlink();
    update();
}

void TerminalWidget::focusOutEvent(QFocusEvent *event) {
    QWidget::focusOutEvent(event);
    update();
}

void TerminalWidget::resetCursorBlink() {
    m_cursorBlinkVisible = true;
    if (m_cursorBlinkTimer != nullptr) {
        m_cursorBlinkTimer->start();
    }
    update();
}

void TerminalWidget::inputMethodEvent(QInputMethodEvent *event) {
    m_imePreedit = event->preeditString();
    if (const QString commit = event->commitString(); !commit.isEmpty() && m_ssh != nullptr && m_running) {
        const QByteArray bytes = commit.toUtf8();
        scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(bytes.constData()), bytes.size());
    }
    update();
    event->accept();
}

QVariant TerminalWidget::inputMethodQuery(const Qt::InputMethodQuery query) const {
    switch (query) {
    case Qt::ImEnabled:
        return true;
    case Qt::ImCursorRectangle:
        if (m_frame != nullptr && m_frame->cursor_row >= 0) {
            const QFontMetrics metrics(m_font);
            const int cellWidth = std::max(1, metrics.horizontalAdvance(QChar('M')));
            const int cellHeight = std::max(1, metrics.height());
            return QRect(m_frame->cursor_col * cellWidth, m_frame->cursor_row * cellHeight, cellWidth, cellHeight);
        }
        break;
    case Qt::ImSurroundingText:
        return QString();
    default:
        break;
    }
    return QWidget::inputMethodQuery(query);
}

void TerminalWidget::paintEvent(QPaintEvent *event) {
    QPainter painter(this);
    const QRect dirty = event->rect().intersected(rect());
    painter.fillRect(dirty, colorFromRgb(m_terminalBackground));

    if (m_frame == nullptr || m_frame->cols == 0 || m_frame->rows == 0) {
        if (!m_status.isEmpty()) {
            painter.setPen(QColor(m_palette.overlay0));
            painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignLeft | Qt::AlignTop, m_status);
        }
        return;
    }

    const QFontMetrics metrics(m_font);
    const int cellWidth = std::max(1, metrics.horizontalAdvance(QChar('M')));
    const int cellHeight = std::max(1, metrics.height());
    const int firstRow = std::clamp(dirty.top() / cellHeight, 0, static_cast<int>(m_frame->rows) - 1);
    const int lastRow = std::clamp(dirty.bottom() / cellHeight, 0, static_cast<int>(m_frame->rows) - 1);
    const int firstColumn = std::clamp(dirty.left() / cellWidth, 0, static_cast<int>(m_frame->cols) - 1);
    const int lastColumn = std::clamp(dirty.right() / cellWidth, 0, static_cast<int>(m_frame->cols) - 1);

    for (int row = firstRow; row <= lastRow; ++row) {
        for (int column = firstColumn; column <= lastColumn; ++column) {
            const size_t index = (static_cast<size_t>(row) * m_frame->cols) + static_cast<size_t>(column);
            if (index >= m_frame->cell_count) {
                break;
            }
            const ScampiCell &cell = m_frame->cells[index];
            if ((cell.flags & (FlagWideSpacer | FlagLeadingWideSpacer)) != 0) {
                continue;
            }

            QColor foreground = colorFromRgb(cell.fg);
            QColor background = colorFromRgb(cell.bg);
            if ((cell.flags & FlagInverse) != 0) {
                std::swap(foreground, background);
            }
            if ((cell.flags & FlagDim) != 0) {
                foreground.setAlphaF(0.62);
            }
            const QRectF cellRect(column * cellWidth, row * cellHeight, cellWidth, cellHeight);
            if (cellSelected(column, row)) {
                QColor selection(m_palette.blue);
                selection.setAlphaF(0.30);
                painter.fillRect(cellRect, selection);
            } else if (background.rgb() != m_terminalBackground) {
                painter.fillRect(cellRect, background);
            }
            if (cell.ch > 32 && (cell.flags & FlagHidden) == 0) {
                painter.drawPixmap(cellRect.topLeft(), glyphPixmap(cell.ch, foreground, cell.flags));
            }
        }
    }

    if (const bool cursorVisible = (m_frame->cursor_visible != 0U) && (!hasFocus() || m_cursorBlinkVisible);
        cursorVisible && m_frame->cursor_row >= 0 && std::cmp_less(m_frame->cursor_row, m_frame->rows) &&
        m_frame->cursor_col < m_frame->cols) {
        const QRectF cursorRect(m_frame->cursor_col * cellWidth, m_frame->cursor_row * cellHeight, cellWidth,
                                cellHeight);
        const QColor cursorColor = colorFromRgb(m_terminalCursor);
        const size_t index = (static_cast<size_t>(m_frame->cursor_row) * m_frame->cols) + m_frame->cursor_col;
        const bool hasCell = index < m_frame->cell_count && m_frame->cells[index].ch > 32;
        switch (m_frame->cursor_shape) {
        case 1: // underline
            painter.fillRect(QRectF(cursorRect.left(), cursorRect.bottom() - 2, cursorRect.width(), 2), cursorColor);
            break;
        case 2: // beam
            painter.fillRect(QRectF(cursorRect.left(), cursorRect.top(), 2, cursorRect.height()), cursorColor);
            break;
        case 3: // hollow block
            painter.setPen(QPen(cursorColor, 1));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(cursorRect.adjusted(0.5, 0.5, -0.5, -0.5));
            painter.setPen(QColor(m_palette.text));
            break;
        default: // block
            painter.fillRect(cursorRect, cursorColor);
            if (hasCell) {
                painter.setFont(m_font);
                painter.setPen(colorFromRgb(m_terminalBackground));
                painter.drawText(cursorRect, Qt::AlignLeft | Qt::AlignVCenter, cellText(m_frame->cells[index].ch));
            }
            break;
        }
        if (m_frame->cursor_shape != 0 && hasCell) {
            painter.setFont(m_font);
            painter.setPen(colorFromRgb(m_frame->cells[index].fg));
            painter.drawText(cursorRect, Qt::AlignLeft | Qt::AlignVCenter, cellText(m_frame->cells[index].ch));
        }
    }

    if (!m_imePreedit.isEmpty() && m_frame->cursor_row >= 0) {
        const QRectF cursorRect(m_frame->cursor_col * cellWidth, m_frame->cursor_row * cellHeight,
                                cellWidth * m_imePreedit.size(), cellHeight);
        painter.setFont(m_font);
        painter.setPen(QColor(m_palette.text));
        painter.drawText(cursorRect, Qt::AlignLeft | Qt::AlignVCenter, m_imePreedit);
        painter.drawLine(cursorRect.bottomLeft(), cursorRect.bottomRight());
    }

    if (!m_status.isEmpty()) {
        painter.setPen(QColor(m_palette.overlay0));
        painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignLeft | Qt::AlignBottom, m_status);
    }
}

QPixmap TerminalWidget::glyphPixmap(const uint32_t codepoint, const QColor &foreground, const quint16 flags) {
    auto key = static_cast<quint64>(codepoint);
    key = (key * 0x9e3779b97f4a7c15ULL) ^ static_cast<quint64>(foreground.rgba());
    key = (key * 0x100000001b3ULL) ^ static_cast<quint64>(flags);
    if (const auto found = m_glyphCache.constFind(key); found != m_glyphCache.constEnd()) {
        return found.value();
    }
    const QFontMetrics metrics(m_font);
    const int width = std::max(1, metrics.horizontalAdvance(QChar('M')));
    const int height = std::max(1, metrics.height());
    const qreal ratio = devicePixelRatioF();
    QPixmap pixmap(QSize(static_cast<int>(width * ratio), static_cast<int>(height * ratio)));
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    const QFont font = glyphFont(m_font, codepoint, flags);
    const QString text = cellText(codepoint);
    QPainter painter(&pixmap);
    painter.setFont(font);
    painter.setPen(foreground);
    if (const qreal advance = QFontMetricsF(font).horizontalAdvance(text); advance > width + 0.5) {
        // A fallback glyph wider than the cell is scaled instead of clipped.
        const qreal scale = width / advance;
        painter.save();
        painter.scale(scale, scale);
        painter.drawText(QRectF(0, 0, width / scale, height / scale), Qt::AlignLeft | Qt::AlignVCenter, text);
        painter.restore();
    } else {
        painter.drawText(QRect(0, 0, width, height), Qt::AlignLeft | Qt::AlignVCenter, text);
    }
    if ((flags & FlagAllUnderlines) != 0) {
        const qreal thickness = (flags & FlagDoubleUnderline) != 0 ? 2.0 : 1.0;
        painter.fillRect(QRectF(0, height - thickness, width, thickness), foreground);
    }
    if ((flags & FlagStrikeout) != 0) {
        painter.fillRect(QRectF(0, height / 2.0, width, 1.0), foreground);
    }
    if (m_glyphCache.size() >= 4096) {
        m_glyphCache.clear();
    }
    m_glyphCache.insert(key, pixmap);
    return pixmap;
}

QByteArray TerminalWidget::encodeKey(const QKeyEvent *event) const {
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const int key = event->key();

    if (((modifiers & Qt::ControlModifier) != 0U) && !(modifiers & Qt::AltModifier)) {
        if (key >= Qt::Key_A && key <= Qt::Key_Z) {
            return {1, static_cast<char>(key - Qt::Key_A + 1)};
        }
        if (key == Qt::Key_Space) {
            return {1, '\0'};
        }
    }

    const bool appCursor = m_frame != nullptr && (m_frame->modes & ModeAppCursor) != 0;
    QByteArray prefix;
    if ((modifiers & Qt::AltModifier) != 0) {
        prefix.append('\x1b');
    }

    switch (key) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return prefix + QByteArray("\r");
    case Qt::Key_Backspace:
        return prefix + QByteArray("\x7f");
    case Qt::Key_Tab:
        return ((modifiers & Qt::ShiftModifier) != 0U) ? QByteArray("\x1b[Z") : QByteArray("\t");
    case Qt::Key_Backtab:
        return {"\x1b[Z"};
    case Qt::Key_Escape:
        return {"\x1b"};
    case Qt::Key_Up:
        return prefix + keySequence("\x1b[A", "\x1bOA", appCursor);
    case Qt::Key_Down:
        return prefix + keySequence("\x1b[B", "\x1bOB", appCursor);
    case Qt::Key_Right:
        return prefix + keySequence("\x1b[C", "\x1bOC", appCursor);
    case Qt::Key_Left:
        return prefix + keySequence("\x1b[D", "\x1bOD", appCursor);
    case Qt::Key_Home:
        return prefix + keySequence("\x1b[H", "\x1bOH", appCursor);
    case Qt::Key_End:
        return prefix + keySequence("\x1b[F", "\x1bOF", appCursor);
    case Qt::Key_Insert:
        return prefix + QByteArray("\x1b[2~");
    case Qt::Key_Delete:
        return prefix + QByteArray("\x1b[3~");
    case Qt::Key_PageUp:
        return prefix + QByteArray("\x1b[5~");
    case Qt::Key_PageDown:
        return prefix + QByteArray("\x1b[6~");
    case Qt::Key_F1:
        return prefix + QByteArray("\x1bOP");
    case Qt::Key_F2:
        return prefix + QByteArray("\x1bOQ");
    case Qt::Key_F3:
        return prefix + QByteArray("\x1bOR");
    case Qt::Key_F4:
        return prefix + QByteArray("\x1bOS");
    case Qt::Key_F5:
        return prefix + QByteArray("\x1b[15~");
    case Qt::Key_F6:
        return prefix + QByteArray("\x1b[17~");
    case Qt::Key_F7:
        return prefix + QByteArray("\x1b[18~");
    case Qt::Key_F8:
        return prefix + QByteArray("\x1b[19~");
    case Qt::Key_F9:
        return prefix + QByteArray("\x1b[20~");
    case Qt::Key_F10:
        return prefix + QByteArray("\x1b[21~");
    case Qt::Key_F11:
        return prefix + QByteArray("\x1b[23~");
    case Qt::Key_F12:
        return prefix + QByteArray("\x1b[24~");
    default:
        break;
    }

    if (!event->text().isEmpty()) {
        return prefix + event->text().toUtf8();
    }
    return {};
}

bool TerminalWidget::focusNextPrevChild(bool /*next*/) { return false; }

void TerminalWidget::keyPressEvent(QKeyEvent *event) {
    resetCursorBlink();
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    if (((modifiers & Qt::ControlModifier) != 0U) && ((modifiers & Qt::ShiftModifier) != 0U)) {
        switch (event->key()) {
        case Qt::Key_C:
            copySelection();
            event->accept();
            return;
        case Qt::Key_V:
            pasteClipboard();
            event->accept();
            return;
        default:
            break;
        }
    }
    if (((modifiers & Qt::ControlModifier) != 0U) && !(modifiers & Qt::ShiftModifier) && event->key() == Qt::Key_V &&
        clipboardHasImageOrFiles(QGuiApplication::clipboard()->mimeData())) {
        // Ctrl+V keeps sending ^V for plain text, but images and local files
        // are uploaded and replaced by their remote path.
        pasteClipboard();
        event->accept();
        return;
    }
    if (m_failed && (modifiers & ~(Qt::ShiftModifier | Qt::KeypadModifier)) == Qt::NoModifier) {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            emit closeRequested();
            event->accept();
            return;
        }
        if (!m_childShell && event->key() == Qt::Key_R) {
            start();
            event->accept();
            return;
        }
    }
    if (m_ssh != nullptr && m_running) {
        if (const QByteArray bytes = encodeKey(event); !bytes.isEmpty()) {
            if (m_frame != nullptr && m_frame->display_offset > 0) {
                scrollDisplay(static_cast<int>(m_frame->display_offset));
            }
            scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(bytes.constData()), bytes.size());
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) {
        // Not forwarded yet (connecting/closed); still never leak to the
        // parent, whose QWidget::event would move focus.
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

bool TerminalWidget::event(QEvent *event) {
    if (event->type() == QEvent::ShortcutOverride && hasFocus()) {
        event->accept();
        return true;
    }
    return QWidget::event(event);
}

void TerminalWidget::mousePressEvent(QMouseEvent *event) {
    setFocus(Qt::MouseFocusReason);
    if (const int button = remoteButton(event->button());
        button >= 0 && remoteMouseMode() && !(event->modifiers() & Qt::ShiftModifier)) {
        sendMouseEvent(event, button, false);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        m_selectionStart = cellAt(event->position());
        m_selectionEnd = m_selectionStart;
        m_selecting = true;
        m_hasSelection = false;
        update();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TerminalWidget::mouseMoveEvent(QMouseEvent *event) {
    if (m_selecting) {
        int lines = 0;
        if (event->position().y() < 0) {
            lines = -1;
        } else if (event->position().y() >= height()) {
            lines = 1;
        }
        if (lines != 0) {
            scrollDisplay(lines);
        }
        const QPointF position(event->position().x(),
                               std::clamp(event->position().y(), 0.0, static_cast<qreal>(height() - 1)));
        m_selectionEnd = cellAt(position);
        m_hasSelection = m_selectionStart != m_selectionEnd;
        update();
        event->accept();
        return;
    }
    if (remoteMouseMode()) {
        const Qt::MouseButtons buttons = event->buttons();
        int button = -1;
        if ((buttons & Qt::LeftButton) != 0U) {
            button = 0;
        } else if ((buttons & Qt::MiddleButton) != 0U) {
            button = 1;
        } else if ((buttons & Qt::RightButton) != 0U) {
            button = 2;
        }
        if (button >= 0) {
            sendMouseEvent(event, button, false);
            event->accept();
            return;
        }
    }
    QWidget::mouseMoveEvent(event);
}

void TerminalWidget::mouseReleaseEvent(QMouseEvent *event) {
    if (const int button = remoteButton(event->button()); button >= 0 && remoteMouseMode() &&
        !(event->modifiers() & Qt::ShiftModifier) && (button != 0 || !m_selecting)) {
        sendMouseEvent(event, button, true);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_selecting) {
        m_selecting = false;
        m_selectionEnd = cellAt(event->position());
        m_hasSelection = m_selectionStart != m_selectionEnd;
        if (m_hasSelection) {
            copySelection();
        }
        update();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void TerminalWidget::contextMenuEvent(QContextMenuEvent *event) {
    QMenu menu(this);
    QAction *copy = menu.addAction(QStringLiteral("Copia"));
    copy->setEnabled(hasSelection());
    QAction *paste = menu.addAction(QStringLiteral("Incolla"));
    paste->setEnabled(QGuiApplication::clipboard()->mimeData() != nullptr);
    if (const QAction *chosen = menu.exec(event->globalPos()); chosen == copy) {
        copySelection();
    } else if (chosen == paste) {
        pasteClipboard();
    }
}

void TerminalWidget::dragEnterEvent(QDragEnterEvent *event) {
    const QMimeData *mime = event->mimeData();
    const bool droppable = mime != nullptr &&
        (mime->hasFormat(QStringLiteral("image/png")) || mime->hasImage() || mime->hasUrls() || mime->hasText());
    if (!droppable) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void TerminalWidget::dragMoveEvent(QDragMoveEvent *event) {
    const QMimeData *mime = event->mimeData();
    const bool droppable = mime != nullptr &&
        (mime->hasFormat(QStringLiteral("image/png")) || mime->hasImage() || mime->hasUrls() || mime->hasText());
    if (!droppable) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void TerminalWidget::dragLeaveEvent(QDragLeaveEvent *event) { event->accept(); }

void TerminalWidget::dropEvent(QDropEvent *event) {
    event->setDropAction(Qt::CopyAction);
    event->accept();
    const QMimeData *mime = event->mimeData();
    if (mime == nullptr) {
        return;
    }
    QString label;
    QString error;
    const QVector<PasteUploadItem> items = pasteItemsFromMime(mime, &label, &error);
    if (!error.isEmpty()) {
        emit notification(error, true);
        return;
    }
    if (!items.isEmpty()) {
        startPasteUpload(items, label);
        return;
    }
    if (mime->hasText() && !mime->text().isEmpty()) {
        pasteText(mime->text());
        return;
    }
    emit notification(QStringLiteral("Formato non supportato: trascina un'immagine o un file."), true);
}

QPoint TerminalWidget::cellAt(const QPointF &position) const {
    if (m_frame == nullptr || m_frame->cols == 0 || m_frame->rows == 0) {
        return {-1, -1};
    }
    const QFontMetrics metrics(m_font);
    const int cellWidth = std::max(1, metrics.horizontalAdvance(QChar('M')));
    const int cellHeight = std::max(1, metrics.height());
    int column = static_cast<int>(std::floor(position.x())) / cellWidth;
    const int visibleRow = static_cast<int>(std::floor(position.y())) / cellHeight;
    column = std::clamp(column, 0, static_cast<int>(m_frame->cols) - 1);
    const qint64 row =
        static_cast<qint64>(m_frame->history_size) + visibleRow - static_cast<qint64>(m_frame->display_offset);
    const qint64 lastRow = static_cast<qint64>(m_frame->history_size) + static_cast<qint64>(m_frame->rows) - 1;
    return {column, static_cast<int>(std::clamp<qint64>(row, 0, lastRow))};
}

size_t TerminalWidget::absoluteRow(const int visibleRow) const {
    if (m_frame == nullptr) {
        return 0;
    }
    const qint64 row =
        static_cast<qint64>(m_frame->history_size) + visibleRow - static_cast<qint64>(m_frame->display_offset);
    const qint64 lastRow = static_cast<qint64>(m_frame->history_size) + static_cast<qint64>(m_frame->rows) - 1;
    return std::clamp<qint64>(row, 0, lastRow);
}

bool TerminalWidget::cellSelected(const int column, const int row) const {
    if (!m_hasSelection) {
        return false;
    }
    QPoint start = m_selectionStart;
    QPoint end = m_selectionEnd;
    if (start.y() > end.y() || (start.y() == end.y() && start.x() > end.x())) {
        std::swap(start, end);
    }
    const int absolute = static_cast<int>(absoluteRow(row));
    if (absolute < start.y() || absolute > end.y()) {
        return false;
    }
    const int selectedRow = absolute;
    if (start.y() == end.y()) {
        return column >= start.x() && column <= end.x();
    }
    if (selectedRow == start.y()) {
        return column >= start.x();
    }
    if (selectedRow == end.y()) {
        return column <= end.x();
    }
    return true;
}

bool TerminalWidget::hasSelection() const { return m_hasSelection; }

QString TerminalWidget::selectionText() const {
    if (!m_hasSelection || m_frame == nullptr || m_terminal == nullptr) {
        return {};
    }
    QPoint start = m_selectionStart;
    QPoint end = m_selectionEnd;
    if (start.y() > end.y() || (start.y() == end.y() && start.x() > end.x())) {
        std::swap(start, end);
    }
    char *raw = scampi_terminal_text_range(m_terminal, static_cast<size_t>(start.y()), static_cast<size_t>(start.x()),
                                           static_cast<size_t>(end.y()), static_cast<size_t>(end.x()));
    const QString text = raw != nullptr ? QString::fromUtf8(raw) : QString();
    if (raw != nullptr) {
        scampi_string_free(raw);
    }
    return text;
}

void TerminalWidget::copySelection() const {
    if (!m_hasSelection) {
        return;
    }
    if (const QString text = selectionText(); !text.isEmpty()) {
        QGuiApplication::clipboard()->setText(text);
    }
}

void TerminalWidget::pasteClipboard() {
    if (m_ssh == nullptr || !m_running) {
        return;
    }
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    QString label;
    QString error;
    const QVector<PasteUploadItem> items = pasteItemsFromMime(mime, &label, &error);
    if (!error.isEmpty()) {
        emit notification(error, true);
        return;
    }
    if (!items.isEmpty()) {
        startPasteUpload(items, label);
        return;
    }
    pasteText(mime != nullptr ? mime->text() : QString());
}

void TerminalWidget::pasteText(const QString &text) const {
    if (m_ssh == nullptr || !m_running || text.isEmpty()) {
        return;
    }
    QByteArray bytes = text.toUtf8();
    if (bracketedPasteMode()) {
        bytes.prepend("\x1b[200~");
        bytes.append("\x1b[201~");
    }
    scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(bytes.constData()), bytes.size());
}

void TerminalWidget::startPasteUpload(const QVector<PasteUploadItem> &items, const QString &label) {
    if (m_ssh == nullptr || !m_running) {
        emit notification(QStringLiteral("Nessuna sessione SSH attiva: impossibile caricare."), true);
        return;
    }
    if (m_uploadBusy) {
        emit notification(QStringLiteral("Upload già in corso, attendi…"), false);
        return;
    }
    m_uploadBusy = true;
    emit notification(QStringLiteral("Carico %1 sulla macchina remota…").arg(label), false);
    uploadPaste(items);
}

QCoro::Task<> TerminalWidget::uploadPaste(const QVector<PasteUploadItem> items) {
    const QPointer<TerminalWidget> self(this);
    ScampiSsh *const session = m_ssh;
    const Result<QVector<QString>> response = co_await pasteUpload(session, items);
    if (self.isNull()) {
        co_return;
    }
    m_uploadBusy = false;
    if (!response.ok) {
        emit notification(response.error, true);
        co_return;
    }
    // A reconnect may have replaced the session while the upload ran.
    if (m_ssh != session) {
        co_return;
    }
    QStringList paths;
    for (const QString &path : response.value) {
        paths.append(shellQuote(path));
    }
    if (!paths.isEmpty()) {
        pasteText(paths.join(QLatin1Char(' ')) + QLatin1Char(' '));
    }
    emit notification(response.value.size() == 1
                          ? QStringLiteral("Caricato: %1").arg(QFileInfo(response.value.first()).fileName())
                          : QStringLiteral("Caricati %1 file").arg(response.value.size()),
                      false);
}

void TerminalWidget::clearSelection() {
    if (!m_hasSelection && !m_selecting && m_selectionStart.x() < 0) {
        return;
    }
    m_selectionStart = {-1, -1};
    m_selectionEnd = {-1, -1};
    m_selecting = false;
    m_hasSelection = false;
    update();
}

bool TerminalWidget::remoteMouseMode() const {
    if (m_frame == nullptr) {
        return false;
    }
    return (m_frame->modes & (ModeMouseClick | ModeMouseDrag | ModeMouseMotion)) != 0;
}

bool TerminalWidget::bracketedPasteMode() const {
    return m_frame != nullptr && (m_frame->modes & ModeBracketedPaste) != 0;
}

void TerminalWidget::sendMouseEvent(const QMouseEvent *event, const int button, const bool release) const {
    if (m_ssh == nullptr || !m_running) {
        return;
    }
    const QPoint cell = cellAt(event->position());
    if (cell.x() < 0) {
        return;
    }
    const int column = cell.x() + 1;
    const int row = cell.y() + 1;
    int modifiers = 0;
    if ((event->modifiers() & Qt::ShiftModifier) != 0U) {
        modifiers |= 4;
    }
    if ((event->modifiers() & Qt::AltModifier) != 0U) {
        modifiers |= 8;
    }
    if ((event->modifiers() & Qt::ControlModifier) != 0U) {
        modifiers |= 16;
    }
    const bool sgr = (m_frame->modes & ModeSgrMouse) != 0;
    const bool motion = event->type() == QEvent::MouseMove;
    if (sgr) {
        const int code = button + modifiers + (motion ? 32 : 0);
        const QByteArray sequence = QStringLiteral("\x1b[<%1;%2;%3%4")
                                        .arg(code)
                                        .arg(column)
                                        .arg(row)
                                        .arg(release ? QStringLiteral("m") : QStringLiteral("M"))
                                        .toUtf8();
        scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(sequence.constData()), sequence.size());
    } else {
        int code = release ? 3 : button;
        code += modifiers;
        if (motion) {
            code += 32;
        }
        QByteArray sequence;
        sequence.append('\x1b');
        sequence.append('[');
        sequence.append('M');
        sequence.append(static_cast<char>(32 + code));
        sequence.append(static_cast<char>(32 + column));
        sequence.append(static_cast<char>(32 + row));
        scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(sequence.constData()), sequence.size());
    }
}

void TerminalWidget::sendWheelEvent(const int delta, const QPointF &position) const {
    if (m_ssh == nullptr || !m_running) {
        return;
    }
    const QPoint cell = cellAt(position);
    if (cell.x() < 0) {
        return;
    }
    const int column = cell.x() + 1;
    const int row = cell.y() + 1;
    const bool sgr = (m_frame->modes & ModeSgrMouse) != 0;
    const int button = delta > 0 ? 64 : 65;
    if (sgr) {
        constexpr int modifiers = 0;
        const QByteArray sequence =
            QStringLiteral("\x1b[<%1;%2;%3M").arg(button + modifiers).arg(column).arg(row).toUtf8();
        scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(sequence.constData()), sequence.size());
    } else {
        QByteArray sequence;
        sequence.append('\x1b');
        sequence.append('[');
        sequence.append('M');
        sequence.append(static_cast<char>(32 + button));
        sequence.append(static_cast<char>(32 + column));
        sequence.append(static_cast<char>(32 + row));
        scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(sequence.constData()), sequence.size());
    }
}

void TerminalWidget::scrollDisplay(const int lines) {
    if (m_terminal == nullptr) {
        return;
    }
    scampi_terminal_scroll(m_terminal, lines);
    refreshFrame();
}

void TerminalWidget::wheelEvent(QWheelEvent *event) {
    const int delta = event->angleDelta().y();
    if (delta == 0) {
        // Horizontal/touchpad-only deltas must not become a scroll-down.
        QWidget::wheelEvent(event);
        return;
    }
    if (remoteMouseMode() && !(event->modifiers() & Qt::ShiftModifier)) {
        sendWheelEvent(delta, event->position());
        event->accept();
        return;
    }
    if (m_terminal != nullptr) {
        const int lines = delta > 0 ? -3 : 3;
        if (!m_hasSelection) {
            clearSelection();
        }
        scampi_terminal_scroll(m_terminal, lines);
        refreshFrame();
        event->accept();
        return;
    }
    QWidget::wheelEvent(event);
}

void TerminalWidget::deliverTerminalEvents() {
    if (char *replies = scampi_terminal_take_replies(m_terminal); replies != nullptr) {
        const QByteArray bytes(replies);
        scampi_string_free(replies);
        if (m_ssh != nullptr) {
            scampi_ssh_write(m_ssh, reinterpret_cast<const uint8_t *>(bytes.constData()), bytes.size());
        }
    }
    int32_t primary = 0;
    if (char *copied = scampi_terminal_take_clipboard(m_terminal, &primary); copied != nullptr) {
        // OSC 52 from the remote, e.g. tmux copying a mouse selection.
        QGuiApplication::clipboard()->setText(QString::fromUtf8(copied),
                                              primary != 0 ? QClipboard::Selection : QClipboard::Clipboard);
        scampi_string_free(copied);
    }
}
