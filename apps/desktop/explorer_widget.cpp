#include "explorer_widget.hpp"

#include "explorer_format.hpp"

#include <QAction>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDrag>
#include <QDragMoveEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFont>
#include <QFormLayout>
#include <QGraphicsOpacityEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QIODevice>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QProcess>
#include <QPushButton>
#include <QSet>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <exception>
#include <functional>
#include <iterator>
#include <tuple>
#include <utility>

#include "sftp_dav_server.hpp"

namespace {

constexpr int kPathRole = Qt::UserRole;
constexpr int kDirRole = Qt::UserRole + 1;
constexpr int kSymlinkRole = Qt::UserRole + 2;
constexpr int kNameRole = Qt::UserRole + 3;
constexpr int kSizeRole = Qt::UserRole + 4;
constexpr int kModifiedRole = Qt::UserRole + 5;

constexpr int kSftpItemPadding = 7;
constexpr int kSftpDragLabelMaxWidth = 320;
constexpr int kSftpDragPaddingX = 10;
constexpr int kSftpDragPaddingY = 5;
constexpr qreal kInactivePaneOpacity = 0.55;
constexpr int kOpenCacheDays = 7;
constexpr int kDragCacheMinutes = 30;
constexpr int kDragCacheCleanupDays = 1;

// Owner, group, other read/write/execute, in `ls -l` order; bit i is octal 0400 >> i.
constexpr std::array<QFileDevice::Permission, 9> kPermissionBits{
    QFileDevice::ReadOwner, QFileDevice::WriteOwner, QFileDevice::ExeOwner,
    QFileDevice::ReadGroup, QFileDevice::WriteGroup, QFileDevice::ExeGroup,
    QFileDevice::ReadOther, QFileDevice::WriteOther, QFileDevice::ExeOther,
};

QString joinRemotePath(const QString &directory, const QString &name) {
    return directory.endsWith(QLatin1Char('/')) ? directory + name : directory + QLatin1Char('/') + name;
}

// Parent of a canonical absolute remote path; "/" is its own parent.
QString remoteParent(const QString &path) {
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    return slash <= 0 ? QStringLiteral("/") : path.left(slash);
}

bool validEntryName(const QString &name) {
    return !name.isEmpty() && name != QStringLiteral(".") && name != QStringLiteral("..") &&
        !name.contains(QLatin1Char('/')) && !name.contains(QChar(u'\0'));
}

QString localPermissionString(const QFileInfo &info) {
    QString text;
    text.reserve(10);
    if (info.isSymLink()) {
        text.append(QLatin1Char('l'));
    } else {
        text.append(info.isDir() ? QLatin1Char('d') : QLatin1Char('-'));
    }
    const QFileDevice::Permissions permissions = info.permissions();
    constexpr std::array<char, 3> kLetters{'r', 'w', 'x'};
    for (std::size_t i = 0; i < kPermissionBits.size(); ++i) {
        text.append(permissions.testFlag(kPermissionBits.at(i)) ? QLatin1Char(kLetters.at(i % 3)) : QLatin1Char('-'));
    }
    return text;
}

// Octal mode from an `ls -l` style string such as "drwxr-xr-x"; -1 when it can't be parsed.
int modeFromPermissionString(const QString &text) {
    if (text.size() < 10) {
        return -1;
    }
    int mode = 0;
    for (int i = 0; i < 9; ++i) {
        if (text.at(i + 1) != QLatin1Char('-')) {
            mode |= 0400 >> i;
        }
    }
    return mode;
}

QFileDevice::Permissions permissionsFromMode(const int mode) {
    QFileDevice::Permissions permissions;
    for (std::size_t i = 0; i < kPermissionBits.size(); ++i) {
        if ((mode & (0400 >> i)) != 0) {
            permissions |= kPermissionBits.at(i);
        }
    }
    return permissions;
}

QTreeWidgetItem *makeItem(QTreeWidget *tree, const QString &name, const QString &path, const qint64 size,
                          const bool isDir, const QString &permissions, const qint64 modified,
                          const bool isSymlink = false) {
    auto *item = new QTreeWidgetItem(tree);
    auto icon = QStringLiteral("📄 ");
    if (isSymlink) {
        icon = QStringLiteral("🔗 ");
    } else if (isDir) {
        icon = QStringLiteral("📁 ");
    }
    item->setText(0, icon + name);
    item->setText(1, isDir ? QString() : explorerFormatSize(size));
    item->setText(2, permissions);
    item->setText(3,
                  modified > 0 ? QDateTime::fromSecsSinceEpoch(modified).toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                               : QString());
    item->setData(0, kPathRole, path);
    item->setData(0, kDirRole, isDir);
    item->setData(0, kSymlinkRole, isSymlink);
    item->setData(0, kNameRole, name);
    item->setData(0, kSizeRole, size);
    item->setData(0, kModifiedRole, modified);
    return item;
}

enum class SftpDragSource : quint8 {
    Local = 1,
    Remote = 2,
};

SftpDropEntry dropEntryForItem(const QTreeWidgetItem *item) {
    SftpDropEntry entry;
    if (item == nullptr) {
        return entry;
    }
    entry.path = item->data(0, kPathRole).toString();
    entry.isDir = item->data(0, kDirRole).toBool();
    entry.isSymlink = item->data(0, kSymlinkRole).toBool();
    entry.size = item->data(0, kSizeRole).toLongLong();
    entry.modified = item->data(0, kModifiedRole).toLongLong();
    entry.permissions = item->text(2);
    return entry;
}

QList<QTreeWidgetItem *> selectedEntryItems(const QTreeWidget *tree) {
    QList<QTreeWidgetItem *> items;
    for (const QList<QTreeWidgetItem *> selected = tree->selectedItems(); QTreeWidgetItem *item : selected) {
        if (!item->data(0, kPathRole).toString().isEmpty()) {
            items.append(item);
        }
    }
    return items;
}

QVector<SftpDropEntry> selectedDropEntries(const QTreeWidget *tree) {
    QVector<SftpDropEntry> entries;
    for (const QList<QTreeWidgetItem *> items = selectedEntryItems(tree); const QTreeWidgetItem *item : items) {
        entries.append(dropEntryForItem(item));
    }
    return entries;
}

// A file-promise-like payload: the drag starts immediately with a URI-list
// format, and the export runs only when the target asks for the file paths.
class SftpDragMimeData : public QMimeData {
public:
    using PrepareHandler = std::function<QStringList()>;

    explicit SftpDragMimeData(PrepareHandler prepare)
        : m_prepare(std::move(prepare)) { }

    [[nodiscard]] QStringList formats() const override {
        return {QStringLiteral("text/uri-list"), QStringLiteral("text/plain")};
    }

    [[nodiscard]] bool hasFormat(const QString &mimeType) const override {
        return mimeType == QStringLiteral("text/uri-list") || mimeType == QStringLiteral("text/plain");
    }

protected:
    [[nodiscard]] QVariant retrieveData(const QString &mimeType, QMetaType preferredType) const override {
        if (mimeType != QStringLiteral("text/uri-list") && mimeType != QStringLiteral("text/plain")) {
            return QMimeData::retrieveData(mimeType, preferredType);
        }
        if (!m_ready) {
            m_paths = m_prepare != nullptr ? m_prepare() : QStringList{};
            m_ready = true;
        }
        if (mimeType == QStringLiteral("text/plain")) {
            return {m_paths.join(QLatin1Char('\n')).toUtf8()};
        }
        QMimeData urlsMime;
        QList<QUrl> urls;
        urls.reserve(m_paths.size());
        for (const QString &path : std::as_const(m_paths)) {
            urls.append(QUrl::fromLocalFile(path));
        }
        urlsMime.setUrls(urls);
        return urlsMime.data(QStringLiteral("text/uri-list"));
    }

private:
    PrepareHandler m_prepare;
    mutable bool m_ready = false;
    mutable QStringList m_paths;
};

void styleSftpTree(QTreeWidget *tree) {
    QFont font = tree->font();
    if (font.pointSizeF() > 0.0) {
        font.setPointSizeF(font.pointSizeF() + 1.0);
    } else if (font.pixelSize() > 0) {
        font.setPixelSize(font.pixelSize() + 2);
    }
    tree->setFont(font);
    tree->setUniformRowHeights(true);
    tree->setAlternatingRowColors(true);
    tree->setAllColumnsShowFocus(true);
    tree->setStyleSheet(QStringLiteral("QTreeWidget::item { padding: %1px 4px; }").arg(kSftpItemPadding));
}

QString dragCacheRoot() { return explorerCacheDirectory(QStringLiteral("sftp-drag")); }

// Local copy ready for an OS file manager; the OS copies from here after the drop.
QString dragCachePath(const ScampiSsh *session, const QString &remotePath) {
    const QByteArray key = QByteArray::number(reinterpret_cast<quintptr>(session), 16) + '\n' + remotePath.toUtf8();
    const QString folder =
        QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex().left(16));
    return QDir(dragCacheRoot()).filePath(folder + QLatin1Char('/') + QFileInfo(remotePath).fileName());
}

QVector<SftpDropEntry> externalDropEntries(const QMimeData *mime) {
    QVector<SftpDropEntry> entries;
    if (mime == nullptr || !mime->hasUrls()) {
        return entries;
    }
    const QList<QUrl> urls = mime->urls();
    for (const QUrl &url : urls) {
        if (!url.isLocalFile()) {
            continue;
        }
        const QFileInfo info(url.toLocalFile());
        if (!info.exists()) {
            continue;
        }
        SftpDropEntry entry;
        entry.path = info.absoluteFilePath();
        entry.isDir = info.isDir();
        entry.isSymlink = info.isSymLink();
        entries.append(entry);
    }
    return entries;
}

// File-manager paste payload: real paths, correct names, complete content.
void copyPathsToClipboard(const QStringList &paths) {
    if (paths.isEmpty()) {
        return;
    }
    auto *mime = new QMimeData;
    QList<QUrl> urls;
    urls.reserve(paths.size());
    for (const QString &path : paths) {
        urls.append(QUrl::fromLocalFile(path));
    }
    mime->setUrls(urls);
    mime->setText(paths.join(QLatin1Char('\n')));
    QGuiApplication::clipboard()->setMimeData(mime);
}

// Local copy for "open": per session and remote path, so two servers never share a file.
QString openCachePath(const ScampiSsh *session, const QString &remotePath) {
    const QDir root(explorerCacheDirectory(QStringLiteral("sftp-open")));
    const QDateTime cutoff = QDateTime::currentDateTime().addDays(-kOpenCacheDays);
    for (const QFileInfoList entries = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
         const QFileInfo &entry : entries) {
        if (entry.lastModified() < cutoff) {
            QDir(entry.absoluteFilePath()).removeRecursively();
        }
    }
    const QByteArray key = QByteArray::number(reinterpret_cast<quintptr>(session), 16) + '\n' + remotePath.toUtf8();
    const QString folder =
        QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex().left(16));
    return root.filePath(folder + QLatin1Char('/') + QFileInfo(remotePath).fileName());
}

// Start the user's terminal emulator in `directory`: $TERMINAL first, then common emulators.
bool launchLocalTerminal(const QString &directory) {
    using Candidate = std::pair<QString, QStringList>;
    QVector<Candidate> candidates;
    if (const QStringList configured = QProcess::splitCommand(qEnvironmentVariable("TERMINAL"));
        !configured.isEmpty()) {
        candidates.append({configured.first(), configured.mid(1)});
    }
    const Candidate konsole{QStringLiteral("konsole"), {QStringLiteral("--workdir"), directory}};
    if (qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QStringLiteral("KDE"), Qt::CaseInsensitive)) {
        candidates.append(konsole);
    }
    candidates.append({QStringLiteral("x-terminal-emulator"), {}});
    candidates.append({QStringLiteral("kgx"), {QStringLiteral("--working-directory"), directory}});
    candidates.append({QStringLiteral("gnome-terminal"), {QStringLiteral("--working-directory=") + directory}});
    candidates.append(konsole);
    candidates.append({QStringLiteral("xfce4-terminal"), {QStringLiteral("--working-directory=") + directory}});
    candidates.append({QStringLiteral("kitty"), {QStringLiteral("--directory"), directory}});
    candidates.append({QStringLiteral("alacritty"), {QStringLiteral("--working-directory"), directory}});
    candidates.append({QStringLiteral("wezterm"), {QStringLiteral("start"), QStringLiteral("--cwd"), directory}});
    candidates.append({QStringLiteral("foot"), {QStringLiteral("--working-directory=") + directory}});
    candidates.append({QStringLiteral("ghostty"), {QStringLiteral("--working-directory=") + directory}});
    candidates.append({QStringLiteral("xterm"), {}});
    return std::ranges::any_of(candidates, [&directory](const Candidate &candidate) {
        const QString executable = QStandardPaths::findExecutable(candidate.first);
        return !executable.isEmpty() && QProcess::startDetached(executable, candidate.second, directory);
    });
}

bool askSymlink(QWidget *parent, QString *name, QString *target) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("Nuovo collegamento simbolico"));
    auto *layout = new QFormLayout(&dialog);
    auto *nameEdit = new QLineEdit(&dialog);
    auto *targetEdit = new QLineEdit(&dialog);
    targetEdit->setPlaceholderText(QStringLiteral("percorso a cui punta il collegamento"));
    layout->addRow(QStringLiteral("Nome:"), nameEdit);
    layout->addRow(QStringLiteral("Destinazione:"), targetEdit);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    *name = nameEdit->text().trimmed();
    *target = targetEdit->text().trimmed();
    return !name->isEmpty() && !target->isEmpty();
}

class SftpTreeWidget : public QTreeWidget {
public:
    using DropHandler = std::function<void(const QVector<SftpDropEntry> &, const QString &)>;
    using DirectoryProvider = std::function<QString()>;
    using KeyHandler = std::function<bool(const QKeyEvent *)>;
    using FocusHandler = std::function<void()>;
    using CacheProvider = std::function<bool(const QVector<SftpDropEntry> &, QStringList *)>;
    using ExportHandler = std::function<void(const QVector<SftpDropEntry> &, std::function<bool(const QStringList &)>)>;
    using BlockingExportProvider = std::function<QStringList(const QVector<SftpDropEntry> &)>;
    using DavUrlProvider = std::function<QList<QUrl>(const QVector<SftpDropEntry> &)>;

    SftpTreeWidget(const SftpDragSource source, QWidget *parent)
        : QTreeWidget(parent)
        , m_source(source) {
        setDragEnabled(true);
        setAcceptDrops(true);
        setDragDropMode(QAbstractItemView::DragDrop);
        setDefaultDropAction(Qt::CopyAction);
        setDropIndicatorShown(false);
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setContextMenuPolicy(Qt::CustomContextMenu);
    }

    void setDropHandler(DropHandler handler) { m_dropHandler = std::move(handler); }

    void setDirectoryProvider(DirectoryProvider provider) { m_directoryProvider = std::move(provider); }

    void setKeyHandler(KeyHandler handler) { m_keyHandler = std::move(handler); }

    void setFocusHandler(FocusHandler handler) { m_focusHandler = std::move(handler); }

    void setCacheProvider(CacheProvider provider) { m_cacheProvider = std::move(provider); }

    void setExportHandler(ExportHandler handler) { m_exportHandler = std::move(handler); }

    void setBlockingExportProvider(BlockingExportProvider provider) { m_blockingExport = std::move(provider); }

    void setDavUrlProvider(DavUrlProvider provider) { m_davUrls = std::move(provider); }

protected:
    void keyPressEvent(QKeyEvent *event) override {
        if (m_keyHandler != nullptr && m_keyHandler(event)) {
            event->accept();
            return;
        }
        QTreeWidget::keyPressEvent(event);
    }

    void focusInEvent(QFocusEvent *event) override {
        QTreeWidget::focusInEvent(event);
        if (m_focusHandler != nullptr) {
            m_focusHandler();
        }
    }

    // Standard URLs only. In-process drops are routed via QDropEvent::source(),
    // never via a private binary MIME that KIO would save as file content.
    void startDrag(const Qt::DropActions supportedActions) override {
        const QVector<SftpDropEntry> entries = selectedDropEntries(this);
        if (entries.isEmpty()) {
            return;
        }
        QStringList cached;
        const bool remote = m_source == SftpDragSource::Remote;
        const bool cacheHit = remote && m_cacheProvider != nullptr && m_cacheProvider(entries, &cached);

        auto lazyPaths = std::make_shared<QStringList>();
        bool usedDav = false;
        QMimeData *mime = nullptr;
        if (remote && !cacheHit && m_davUrls != nullptr) {
            const QList<QUrl> dav = m_davUrls(entries);
            if (!dav.isEmpty()) {
                auto *plain = new QMimeData;
                plain->setUrls(dav);
                mime = plain;
                usedDav = true;
            }
        }
        if (mime == nullptr && remote && !cacheHit) {
            const QPointer<SftpTreeWidget> self(this);
            mime = new SftpDragMimeData([self, entries, lazyPaths]() -> QStringList {
                if (self.isNull() || self->m_blockingExport == nullptr) {
                    return {};
                }
                *lazyPaths = self->m_blockingExport(entries);
                return *lazyPaths;
            });
        } else if (mime == nullptr) {
            QList<QUrl> urls;
            urls.reserve(entries.size());
            if (!remote) {
                for (const SftpDropEntry &entry : entries) {
                    urls.append(QUrl::fromLocalFile(entry.path));
                }
            } else {
                for (const QString &path : std::as_const(cached)) {
                    urls.append(QUrl::fromLocalFile(path));
                }
            }
            auto *plain = new QMimeData;
            plain->setUrls(urls);
            mime = plain;
        }

        m_currentDragEntries = entries;
        auto *drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->setPixmap(dragPixmapForEntries(entries));
        drag->setHotSpot(QPoint(-12, -12));
        auto lastTarget = std::make_shared<QObject *>(nullptr);
        QObject::connect(drag, &QDrag::targetChanged, this, [lastTarget](QObject *target) { *lastTarget = target; });
        const Qt::DropAction action = drag->exec(supportedActions & Qt::CopyAction, Qt::CopyAction);
        m_currentDragEntries.clear();

        if (!remote || *lastTarget != nullptr) {
            return;
        }
        if (!cacheHit) {
            // The WebDAV server owns this drag; each GET from the target starts
            // its own transfer. Only the lazy-promise fallback needs a
            // post-drag cache warmup.
            if (!usedDav && lazyPaths->isEmpty() && m_exportHandler != nullptr) {
                m_exportHandler(entries, [](const QStringList &) { return false; });
            }
        } else if (action == Qt::IgnoreAction && !cached.isEmpty()) {
            copyPathsToClipboard(cached);
        }
    }

    [[nodiscard]] Qt::DropActions supportedDropActions() const override { return Qt::CopyAction; }

    void dragEnterEvent(QDragEnterEvent *event) override {
        if (acceptsDrop(event->mimeData(), event->source())) {
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
    }

    void dragMoveEvent(QDragMoveEvent *event) override {
        if (acceptsDrop(event->mimeData(), event->source())) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
        } else {
            event->ignore();
        }
    }

    void dropEvent(QDropEvent *event) override {
        QVector<SftpDropEntry> entries;
        if (const auto *sourceTree = dynamic_cast<const SftpTreeWidget *>(event->source())) {
            if (sourceTree->m_source == m_source) {
                event->ignore();
                return;
            }
            entries = sourceTree->m_currentDragEntries;
        } else if (m_source == SftpDragSource::Remote) {
            entries = externalDropEntries(event->mimeData());
        } else {
            event->ignore();
            return;
        }
        if (entries.isEmpty()) {
            event->ignore();
            return;
        }
        QString destination = m_directoryProvider != nullptr ? m_directoryProvider() : QString();
        const QTreeWidgetItem *item = itemAt(event->position().toPoint());
        if (item != nullptr && item->data(0, kDirRole).toBool()) {
            if (const QString path = item->data(0, kPathRole).toString(); !path.isEmpty()) {
                destination = path;
            }
        }
        if (m_dropHandler != nullptr) {
            m_dropHandler(entries, destination);
        }
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }

private:
    [[nodiscard]] QPixmap dragPixmapForEntries(const QVector<SftpDropEntry> &entries) const {
        QString label;
        if (entries.size() == 1) {
            const SftpDropEntry &entry = entries.first();
            label = (entry.isDir ? QStringLiteral("📁 ") : QStringLiteral("📄 ")) + QFileInfo(entry.path).fileName();
        } else {
            int directories = 0;
            int files = 0;
            for (const SftpDropEntry &entry : entries) {
                if (entry.isDir) {
                    ++directories;
                } else {
                    ++files;
                }
            }
            QStringList parts;
            if (directories > 0) {
                parts.append(directories == 1 ? QStringLiteral("📁 1 cartella")
                                              : QStringLiteral("📁 %1 cartelle").arg(directories));
            }
            if (files > 0) {
                parts.append(QStringLiteral("📄 %1 file").arg(files));
            }
            label = parts.join(QStringLiteral("  ·  "));
        }
        return paintDragLabel(label);
    }

    [[nodiscard]] QPixmap paintDragLabel(QString label) const {
        const QFontMetrics metrics(font());
        label = metrics.elidedText(label, Qt::ElideMiddle, kSftpDragLabelMaxWidth);
        const QSize size(metrics.horizontalAdvance(label) + (2 * kSftpDragPaddingX),
                         metrics.height() + (2 * kSftpDragPaddingY));
        const qreal ratio = devicePixelRatioF();
        QPixmap pixmap(size * ratio);
        pixmap.setDevicePixelRatio(ratio);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(palette().color(QPalette::Highlight));
        painter.setBrush(palette().color(QPalette::Base));
        painter.drawRoundedRect(QRectF(0.5, 0.5, size.width() - 1.0, size.height() - 1.0), 6.0, 6.0);
        painter.setPen(palette().color(QPalette::Text));
        painter.setFont(font());
        painter.drawText(QRect(QPoint(0, 0), size), Qt::AlignCenter, label);
        return pixmap;
    }

    bool acceptsDrop(const QMimeData *mime, const QObject *source) const {
        if (const auto *sourceTree = dynamic_cast<const SftpTreeWidget *>(source)) {
            return sourceTree->m_source != m_source && !sourceTree->m_currentDragEntries.isEmpty();
        }
        const QList<QUrl> urls = mime != nullptr ? mime->urls() : QList<QUrl>{};
        if (m_source == SftpDragSource::Remote) {
            return std::ranges::any_of(urls, [](const QUrl &url) { return url.isLocalFile(); });
        }
        return false;
    }

    SftpDragSource m_source;
    DropHandler m_dropHandler;
    DirectoryProvider m_directoryProvider;
    KeyHandler m_keyHandler;
    FocusHandler m_focusHandler;
    CacheProvider m_cacheProvider;
    ExportHandler m_exportHandler;
    BlockingExportProvider m_blockingExport;
    DavUrlProvider m_davUrls;
    QVector<SftpDropEntry> m_currentDragEntries;
};

SftpPane otherPane(const SftpPane pane) { return pane == SftpPane::Local ? SftpPane::Remote : SftpPane::Local; }

} // namespace

struct ExplorerWidget::DragExport {
    bool building = true;
    bool clipboardFallback = true;
    int jobs = 0;
    int listings = 0;
    bool failed = false;
    QStringList ready;
    QVector<QPair<QString, QString>> directoryRenames;
    QStringList cleanup;
    std::function<bool(const QStringList &)> done;
};

namespace {

// Only desktops whose file manager copies WebDAV URLs get them: KIO speaks
// `webdav://`, GVfs `dav://`. Elsewhere remote drags use the URI-list promise.
QString davScheme() {
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    return qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QStringLiteral("KDE"), Qt::CaseInsensitive)
        ? QStringLiteral("webdav")
        : QStringLiteral("dav");
#else
    return {};
#endif
}

} // namespace

QString explorerCacheDirectory(const QString &name) {
#ifdef Q_OS_WIN
    const QDir root(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
#else
    // Lowercase like the config and data directories; CacheLocation would
    // append the organization and application names («Scampi/Scampi»).
    const QDir root(QDir(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation))
                        .filePath(QStringLiteral("scampi")));
#endif
    return root.filePath(name);
}

ExplorerWidget::ExplorerWidget(ScampiSsh *session, const QString &title, QWidget *parent, ExplorerConnection connection)
    : QWidget(parent)
    , m_session(session)
    , m_connection(std::move(connection)) {
    setupUi(title);
    m_davServer = new SftpDavServer([this](const QString &remotePath) { return sftpList(m_session, remotePath); },
                                    [this](const QString &remotePath) { return startDavDownload(remotePath); }, this);
    setActivePane(SftpPane::Remote);
    loadLocal(QDir::homePath());
    loadRemote(QStringLiteral("."));
}

ExplorerWidget::~ExplorerWidget() {
    // First, while the widget is whole: closing its responses cancels their
    // transfers through this widget.
    delete m_davServer;
    m_davServer = nullptr;
    for (const SftpTransferJob *job : std::as_const(m_jobs)) {
        if (job->transfer != nullptr) {
            cancelSftpTransfer(job->transfer);
        }
        if (job->rsyncProcess != nullptr) {
            job->rsyncProcess->disconnect(this);
            job->rsyncProcess->kill();
            job->rsyncProcess->waitForFinished(1000);
        }
    }
    // Freeing each transfer closes its progress callback before the jobs go.
    for (SftpTransferJob *job : std::as_const(m_jobs)) {
        if (job->transfer != nullptr) {
            freeSftpTransfer(job->transfer);
            job->transfer = nullptr;
        }
        if (job->rsyncProcess != nullptr) {
            delete job->rsyncProcess;
            job->rsyncProcess = nullptr;
        }
        delete job;
    }
    m_jobs.clear();
    m_pending.clear();
    m_active.clear();
    if (!m_rsyncAskpassPath.isEmpty()) {
        QFile::remove(m_rsyncAskpassPath);
    }
    if (!m_davStaging.isEmpty()) {
        QDir(m_davStaging).removeRecursively();
    }
}

ScampiSsh *ExplorerWidget::sshHandle() const { return m_session; }

QString ExplorerWidget::currentRemotePath() const { return m_remote.directory; }

void ExplorerWidget::applyPalette(const Palette &palette) {
    m_palette = palette;
    applyIcons();
}

void ExplorerWidget::setMirrorSearch(const bool enabled) { m_mirrorSearch->setChecked(enabled); }

QIcon ExplorerWidget::icon(const QString &name) const { return themedIcon(name, m_palette.subtext0, 16); }

ExplorerWidget::PaneUi &ExplorerWidget::paneUi(const SftpPane pane) {
    return pane == SftpPane::Local ? m_local : m_remote;
}

const ExplorerWidget::PaneUi &ExplorerWidget::paneUi(const SftpPane pane) const {
    return pane == SftpPane::Local ? m_local : m_remote;
}

ExplorerRsyncOptions ExplorerWidget::rsyncOptions() const {
    return ExplorerRsyncOptions{
        .archive = m_rsyncArchive == nullptr || m_rsyncArchive->isChecked(),
        .compress = m_rsyncCompress != nullptr && m_rsyncCompress->isChecked(),
        .deleteExtras = m_rsyncDelete != nullptr && m_rsyncDelete->isChecked(),
    };
}

ExplorerTransferProtocol ExplorerWidget::transferProtocol() const { return m_protocol; }

void ExplorerWidget::setTransferProtocol(const ExplorerTransferProtocol protocol) {
    if (m_protocolCombo == nullptr) {
        m_protocol = protocol;
        return;
    }
    const int index = m_protocolCombo->findData(static_cast<int>(protocol));
    if (index >= 0 && index != m_protocolCombo->currentIndex()) {
        m_protocolCombo->setCurrentIndex(index);
    } else {
        m_protocol = protocol;
        updateProtocolOptions();
    }
}

void ExplorerWidget::updateProtocolOptions() {
    const bool sftp = m_protocol == ExplorerTransferProtocol::Sftp;
    if (m_sftpOptions != nullptr) {
        m_sftpOptions->setVisible(sftp);
    }
    if (m_rsyncOptions != nullptr) {
        m_rsyncOptions->setVisible(!sftp);
    }
    if (m_upload != nullptr) {
        m_upload->setToolTip(sftp ? QStringLiteral("Carica la selezione locale nella cartella remota")
                                  : QStringLiteral("Carica la selezione locale nella cartella remota con rsync"));
    }
    if (m_download != nullptr) {
        m_download->setToolTip(sftp ? QStringLiteral("Scarica la selezione remota nella cartella locale")
                                    : QStringLiteral("Scarica la selezione remota nella cartella locale con rsync"));
    }
}

QWidget *ExplorerWidget::buildPane(const SftpPane pane, QWidget *parent) {
    const bool remote = pane == SftpPane::Remote;
    const QString prefix = remote ? QStringLiteral("sftpRemote") : QStringLiteral("sftpLocal");
    PaneUi &ui = paneUi(pane);

    ui.container = new QWidget(parent);
    ui.container->setObjectName(prefix + QStringLiteral("Pane"));
    // The pane without focus is dimmed so it is always clear which one Enter/F2/Delete act on.
    ui.dim = new QGraphicsOpacityEffect(ui.container);
    ui.dim->setOpacity(kInactivePaneOpacity);
    ui.dim->setEnabled(false);
    ui.container->setGraphicsEffect(ui.dim);
    auto *paneLayout = new QVBoxLayout(ui.container);
    paneLayout->setContentsMargins(0, 0, 0, 0);
    paneLayout->setSpacing(4);

    auto *nav = new QHBoxLayout();
    nav->setContentsMargins(6, 4, 6, 0);
    nav->setSpacing(4);
    auto iconButton = [&ui, &prefix](const QString &name, const QString &toolTip) {
        auto *button = new QToolButton(ui.container);
        button->setObjectName(prefix + name);
        button->setToolTip(toolTip);
        button->setCursor(Qt::PointingHandCursor);
        button->setIconSize(QSize(16, 16));
        button->setFixedSize(32, 32);
        return button;
    };
    ui.up = iconButton(QStringLiteral("Up"), QStringLiteral("Cartella superiore"));
    ui.up->setEnabled(false);
    nav->addWidget(ui.up);
    ui.path = new QLineEdit(ui.container);
    ui.path->setObjectName(prefix + QStringLiteral("Path"));
    ui.path->installEventFilter(this);
    nav->addWidget(ui.path, 1);
    ui.refresh = iconButton(QStringLiteral("Refresh"), QStringLiteral("Aggiorna"));
    nav->addWidget(ui.refresh);
    ui.create =
        iconButton(QStringLiteral("New"), QStringLiteral("Nuovo: nella cartella selezionata o in quella corrente"));
    ui.create->setPopupMode(QToolButton::InstantPopup);
    auto *createMenu = new QMenu(ui.create);
    ui.create->setMenu(createMenu);
    nav->addWidget(ui.create);
    ui.search = iconButton(QStringLiteral("Search"), QStringLiteral("Filtra per nome (freccia: ricerca speculare)"));
    ui.search->setCheckable(true);
    ui.search->setPopupMode(QToolButton::MenuButtonPopup);
    ui.search->setFixedSize(44, 32);
    auto *searchMenu = new QMenu(ui.search);
    searchMenu->addAction(m_mirrorSearch);
    ui.search->setMenu(searchMenu);
    nav->addWidget(ui.search);
    ui.terminal = iconButton(QStringLiteral("Terminal"), QStringLiteral("Apri nel terminale"));
    nav->addWidget(ui.terminal);
    paneLayout->addLayout(nav);

    ui.filter = new QLineEdit(ui.container);
    ui.filter->setObjectName(prefix + QStringLiteral("Filter"));
    ui.filter->setPlaceholderText(QStringLiteral("Filtra per nome…"));
    ui.filter->setClearButtonEnabled(true);
    ui.filter->installEventFilter(this);
    ui.filter->hide();
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(6, 0, 6, 0);
    filterRow->addWidget(ui.filter);
    paneLayout->addLayout(filterRow);

    auto *tree = new SftpTreeWidget(remote ? SftpDragSource::Remote : SftpDragSource::Local, ui.container);
    ui.tree = tree;
    tree->setObjectName(prefix + QStringLiteral("Tree"));
    tree->setHeaderLabels({
        QStringLiteral("Nome"),
        QStringLiteral("Dimensione"),
        QStringLiteral("Permessi"),
        QStringLiteral("Modificato"),
    });
    tree->setRootIsDecorated(false);
    tree->setColumnWidth(0, 200);
    styleSftpTree(tree);
    tree->setDirectoryProvider([this, pane] { return paneUi(pane).directory; });
    tree->setCacheProvider(
        [this](const QVector<SftpDropEntry> &entries, QStringList *paths) { return lookupDragCache(entries, paths); });
    tree->setExportHandler(
        [this](const QVector<SftpDropEntry> &entries, std::function<bool(const QStringList &)> done) {
            beginDragExport(entries, std::move(done));
        });
    tree->setBlockingExportProvider(
        [this](const QVector<SftpDropEntry> &entries) { return exportForDragBlocking(entries); });
    tree->setDavUrlProvider([this](const QVector<SftpDropEntry> &entries) { return davUrls(entries); });
    tree->setDropHandler([this, remote](const QVector<SftpDropEntry> &entries, const QString &directory) {
        if (remote) {
            uploadEntries(entries, directory);
        } else {
            downloadEntries(entries, directory);
        }
    });
    tree->setFocusHandler([this, pane] { setActivePane(pane); });
    tree->setKeyHandler([this, pane](const QKeyEvent *event) {
        if ((event->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier) {
            return false;
        }
        switch (event->key()) {
        case Qt::Key_Return:
        case Qt::Key_Enter:
            openSelection(pane);
            return true;
        case Qt::Key_Delete:
            deleteSelection(pane);
            return true;
        case Qt::Key_F2:
            renameSelection(pane);
            return true;
        default:
            return false;
        }
    });
    paneLayout->addWidget(tree, 1);

    if (remote) {
        connect(ui.path, &QLineEdit::returnPressed, this, [this] {
            const QString typed = m_remote.path->text().trimmed();
            loadRemote(typed.startsWith(QLatin1Char('/')) || m_remote.directory.isEmpty()
                           ? typed
                           : joinRemotePath(m_remote.directory, typed));
        });
    } else {
        connect(ui.path, &QLineEdit::returnPressed, this, [this] { loadLocal(m_local.path->text()); });
    }
    connect(ui.up, &QToolButton::clicked, this, [this, pane] { goUp(pane); });
    connect(ui.refresh, &QToolButton::clicked, this, [this, pane] { reload(pane); });
    connect(createMenu, &QMenu::aboutToShow, this, [this, pane, createMenu] {
        createMenu->clear();
        populateNewMenu(createMenu, pane, targetDirectory(pane, singleSelectedFolder(pane)));
    });
    connect(ui.search, &QToolButton::toggled, this,
            [this, pane](const bool visible) { setSearchVisible(pane, visible); });
    connect(ui.filter, &QLineEdit::textChanged, this, [this, pane] { applyFilter(pane); });
    connect(ui.filter, &QLineEdit::textEdited, this, [this, pane](const QString &text) {
        if (m_mirrorSearch->isChecked()) {
            PaneUi &other = paneUi(otherPane(pane));
            other.search->setChecked(true);
            other.filter->setText(text);
        }
    });
    connect(ui.terminal, &QToolButton::clicked, this,
            [this, pane] { openTerminal(pane, targetDirectory(pane, singleSelectedFolder(pane))); });
    connect(tree, &QTreeWidget::itemDoubleClicked, this, [this, pane] { openSelection(pane); });
    connect(tree, &QWidget::customContextMenuRequested, this,
            [this, pane](const QPoint &position) { showContextMenu(pane, position); });
    return ui.container;
}

bool ExplorerWidget::eventFilter(QObject *watched, QEvent *event) {
    if (m_transferTable != nullptr && watched == m_transferTable->viewport()) {
        if (event->type() == QEvent::Resize) {
            layoutTransferColumns(0, transferColumnsWidth());
        }
        return QWidget::eventFilter(watched, event);
    }
    for (const SftpPane pane : {SftpPane::Local, SftpPane::Remote}) {
        const PaneUi &ui = paneUi(pane);
        if (watched != ui.path && watched != ui.filter) {
            continue;
        }
        if (event->type() == QEvent::FocusIn) {
            setActivePane(pane);
        } else if (watched == ui.filter && event->type() == QEvent::KeyPress &&
                   static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            ui.search->setChecked(false);
            ui.tree->setFocus();
            return true;
        }
        break;
    }
    return QWidget::eventFilter(watched, event);
}

void ExplorerWidget::setActivePane(const SftpPane pane) {
    m_activePane = pane;
    m_local.dim->setEnabled(pane != SftpPane::Local);
    m_remote.dim->setEnabled(pane != SftpPane::Remote);
}

void ExplorerWidget::loadLocal(const QString &path) {
    const QDir directory(path);
    if (!directory.exists()) {
        m_local.path->setText(m_local.directory);
        showError(QStringLiteral("Directory locale non trovata: %1").arg(path));
        return;
    }
    m_local.directory = directory.absolutePath();
    m_local.path->setText(m_local.directory);
    m_local.up->setEnabled(!directory.isRoot());
    m_local.tree->clear();
    const QFileInfoList entries = directory.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                                                          QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &entry : entries) {
        makeItem(m_local.tree, entry.fileName(), entry.absoluteFilePath(), entry.size(), entry.isDir(),
                 localPermissionString(entry), entry.lastModified().toSecsSinceEpoch(), entry.isSymLink());
    }
    applyFilter(SftpPane::Local);
}

void ExplorerWidget::reload(const SftpPane pane) {
    if (pane == SftpPane::Local) {
        loadLocal(m_local.directory);
    } else {
        loadRemote(m_remote.directory.isEmpty() ? QStringLiteral(".") : m_remote.directory);
    }
}

void ExplorerWidget::goUp(const SftpPane pane) {
    if (pane == SftpPane::Local) {
        if (QDir directory(m_local.directory); directory.cdUp()) {
            loadLocal(directory.absolutePath());
        }
    } else if (!m_remote.directory.isEmpty() && m_remote.directory != QStringLiteral("/")) {
        loadRemote(remoteParent(m_remote.directory));
    }
}

void ExplorerWidget::populateRemote(const QVector<SftpEntryRecord> &entries) const {
    m_remote.tree->clear();
    for (const auto &[name, path, size, isDir, isSymlink, permissions, modified] : entries) {
        makeItem(m_remote.tree, name, path, size, isDir, permissions, modified, isSymlink);
    }
    applyFilter(SftpPane::Remote);
}

void ExplorerWidget::applyFilter(const SftpPane pane) const {
    const PaneUi &ui = paneUi(pane);
    const QString text = ui.filter->text().trimmed();
    for (int i = 0; i < ui.tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = ui.tree->topLevelItem(i);
        const bool hidden = !text.isEmpty() && !item->data(0, kNameRole).toString().contains(text, Qt::CaseInsensitive);
        item->setHidden(hidden);
        if (hidden) {
            // Keyboard actions work on the selection: never act on rows the filter hides.
            item->setSelected(false);
        }
    }
}

void ExplorerWidget::setSearchVisible(const SftpPane pane, const bool visible) {
    PaneUi &ui = paneUi(pane);
    ui.search->setChecked(visible);
    ui.filter->setVisible(visible);
    if (visible) {
        if (m_activePane == pane) {
            ui.filter->setFocus();
        }
    } else {
        ui.filter->clear();
    }
    if (m_mirrorSearch->isChecked()) {
        paneUi(otherPane(pane)).search->setChecked(visible);
    }
}

QTreeWidgetItem *ExplorerWidget::singleSelectedFolder(const SftpPane pane) const {
    const QList<QTreeWidgetItem *> selected = selectedEntryItems(paneUi(pane).tree);
    return selected.size() == 1 && selected.first()->data(0, kDirRole).toBool() ? selected.first() : nullptr;
}

QString ExplorerWidget::targetDirectory(const SftpPane pane, const QTreeWidgetItem *item) const {
    if (item != nullptr && item->data(0, kDirRole).toBool()) {
        return item->data(0, kPathRole).toString();
    }
    return paneUi(pane).directory;
}

bool ExplorerWidget::remoteReady() const { return !m_busy && m_session != nullptr && !m_remote.directory.isEmpty(); }

void ExplorerWidget::showContextMenu(const SftpPane pane, const QPoint &position) {
    const PaneUi &ui = paneUi(pane);
    setActivePane(pane);
    QTreeWidgetItem *item = ui.tree->itemAt(position);
    if (item == nullptr) {
        ui.tree->clearSelection();
    } else if (!item->isSelected()) {
        ui.tree->clearSelection();
        ui.tree->setCurrentItem(item);
        item->setSelected(true);
    }
    const int selected = static_cast<int>(selectedEntryItems(ui.tree).size());
    const bool remote = pane == SftpPane::Remote;
    const bool ready = !remote || remoteReady();
    const QString directory = targetDirectory(pane, item);

    QMenu menu(this);
    auto addAction = [this, &menu](const QString &iconName, const QString &text, const QKeySequence &shortcut,
                                   const bool enabled) {
        QAction *action = menu.addAction(icon(iconName), text);
        if (!shortcut.isEmpty()) {
            action->setShortcut(shortcut);
            action->setShortcutVisibleInContextMenu(true);
        }
        action->setEnabled(enabled);
        return action;
    };
    QAction *open = addAction(QStringLiteral("external-link"), QStringLiteral("Apri"), QKeySequence(Qt::Key_Return),
                              selected > 0 && ready);
    QAction *transfer =
        addAction(remote ? QStringLiteral("download") : QStringLiteral("upload"),
                  remote ? QStringLiteral("Scarica") : QStringLiteral("Carica"), {}, selected > 0 && remoteReady());
    menu.addSeparator();
    QMenu *create = menu.addMenu(icon(QStringLiteral("plus")), QStringLiteral("Nuovo"));
    populateNewMenu(create, pane, directory);
    create->setEnabled(ready && !directory.isEmpty());
    QAction *rename = addAction(QStringLiteral("pencil"), QStringLiteral("Rinomina"), QKeySequence(Qt::Key_F2),
                                selected == 1 && ready);
    QAction *permissions = addAction(QStringLiteral("lock"), QStringLiteral("Permessi…"), {}, selected > 0 && ready);
    QAction *remove =
        addAction(QStringLiteral("trash"), remote ? QStringLiteral("Elimina") : QStringLiteral("Sposta nel cestino"),
                  QKeySequence(Qt::Key_Delete), selected > 0 && ready);
    menu.addSeparator();
    QAction *terminal =
        addAction(QStringLiteral("terminal"), QStringLiteral("Apri nel terminale"), {}, ready && !directory.isEmpty());
    QAction *refresh = addAction(QStringLiteral("refresh"), QStringLiteral("Aggiorna"), {}, true);

    connect(open, &QAction::triggered, this, [this, pane] { openSelection(pane); });
    connect(transfer, &QAction::triggered, this, [this, pane] { transferSelection(pane); });
    connect(rename, &QAction::triggered, this, [this, pane] { renameSelection(pane); });
    connect(permissions, &QAction::triggered, this, [this, pane] { chmodSelection(pane); });
    connect(remove, &QAction::triggered, this, [this, pane] { deleteSelection(pane); });
    connect(terminal, &QAction::triggered, this, [this, pane, directory] { openTerminal(pane, directory); });
    connect(refresh, &QAction::triggered, this, [this, pane] { reload(pane); });
    menu.exec(ui.tree->viewport()->mapToGlobal(position));
}

void ExplorerWidget::populateNewMenu(QMenu *menu, const SftpPane pane, const QString &directory) {
    const bool enabled = (pane == SftpPane::Local || remoteReady()) && !directory.isEmpty();
    const auto kinds = std::to_array<std::tuple<QString, QString, SftpNewKind>>({
        {QStringLiteral("folder-plus"), QStringLiteral("Cartella"), SftpNewKind::Directory},
        {QStringLiteral("file-plus"), QStringLiteral("File"), SftpNewKind::File},
        {QStringLiteral("link"), QStringLiteral("Collegamento simbolico"), SftpNewKind::Symlink},
    });
    for (const auto &[iconName, text, kind] : kinds) {
        QAction *action = menu->addAction(icon(iconName), text);
        action->setEnabled(enabled);
        connect(action, &QAction::triggered, this,
                [this, pane, kind, directory] { createEntry(pane, kind, directory); });
    }
}

void ExplorerWidget::transferSelection(const SftpPane pane) {
    if (!remoteReady()) {
        return;
    }
    const QVector<SftpDropEntry> entries = selectedDropEntries(paneUi(pane).tree);
    if (entries.isEmpty()) {
        showError(pane == SftpPane::Local ? QStringLiteral("Seleziona almeno un file locale.")
                                          : QStringLiteral("Seleziona almeno un file remoto."));
        return;
    }
    if (pane == SftpPane::Local) {
        uploadEntries(entries, m_remote.directory);
    } else {
        downloadEntries(entries, m_local.directory);
    }
}

void ExplorerWidget::openSelection(const SftpPane pane) {
    const QVector<SftpDropEntry> entries = selectedDropEntries(paneUi(pane).tree);
    if (entries.isEmpty()) {
        return;
    }
    const bool remote = pane == SftpPane::Remote;
    if (entries.size() == 1 && entries.first().isDir) {
        if (remote) {
            loadRemote(entries.first().path);
        } else {
            loadLocal(entries.first().path);
        }
        return;
    }
    QVector<SftpDropEntry> files;
    std::ranges::copy_if(entries, std::back_inserter(files), [](const SftpDropEntry &entry) { return !entry.isDir; });
    if (files.isEmpty()) {
        showStatus(QStringLiteral("Le cartelle si aprono una alla volta: selezionane una sola."));
        return;
    }
    if (!remote) {
        for (const SftpDropEntry &file : std::as_const(files)) {
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(file.path))) {
                showError(QStringLiteral("Nessun programma disponibile per aprire %1").arg(file.path));
                return;
            }
        }
        return;
    }
    if (!remoteReady()) {
        return;
    }
    SftpTransferOptions open;
    open.openWhenDone = true;
    for (const SftpDropEntry &file : std::as_const(files)) {
        enqueueTransfer(false, openCachePath(m_session, file.path), file.path, open);
    }
    showStatus(files.size() == 1 ? QStringLiteral("Apertura di %1…").arg(QFileInfo(files.first().path).fileName())
                                 : QStringLiteral("Apertura di %1 file…").arg(files.size()));
}

QCoro::Task<> ExplorerWidget::renameSelection(const SftpPane pane) {
    const bool remote = pane == SftpPane::Remote;
    if (remote && !remoteReady()) {
        co_return;
    }
    const QList<QTreeWidgetItem *> selected = selectedEntryItems(paneUi(pane).tree);
    if (selected.size() != 1) {
        showStatus(selected.isEmpty() ? QStringLiteral("Seleziona l'elemento da rinominare.")
                                      : QStringLiteral("Seleziona un solo elemento da rinominare."));
        co_return;
    }
    const QString oldPath = selected.first()->data(0, kPathRole).toString();
    const QString oldName = selected.first()->data(0, kNameRole).toString();
    bool accepted = false;
    const QString newName = QInputDialog::getText(this, QStringLiteral("Rinomina"), QStringLiteral("Nuovo nome:"),
                                                  QLineEdit::Normal, oldName, &accepted)
                                .trimmed();
    if (!accepted || newName.isEmpty() || newName == oldName) {
        co_return;
    }
    if (!validEntryName(newName)) {
        showError(QStringLiteral("Nome non valido: %1").arg(newName));
        co_return;
    }
    if (remote) {
        const QPointer<ExplorerWidget> self(this);
        const Result<bool> renamed =
            co_await sftpRename(m_session, oldPath, joinRemotePath(remoteParent(oldPath), newName));
        if (self.isNull()) {
            co_return;
        }
        if (!renamed.ok) {
            showError(renamed.error);
            co_return;
        }
    } else {
        const QString newPath = QFileInfo(oldPath).dir().filePath(newName);
        if (QFileInfo::exists(newPath)) {
            showError(QStringLiteral("Esiste già: %1").arg(newPath));
            co_return;
        }
        if (!QDir().rename(oldPath, newPath)) {
            showError(QStringLiteral("Impossibile rinominare %1").arg(oldPath));
            co_return;
        }
    }
    reload(pane);
}

QCoro::Task<> ExplorerWidget::deleteSelection(const SftpPane pane) {
    const bool remote = pane == SftpPane::Remote;
    if (remote && !remoteReady()) {
        co_return;
    }
    const QList<QTreeWidgetItem *> selected = selectedEntryItems(paneUi(pane).tree);
    if (selected.isEmpty()) {
        co_return;
    }
    const QString subject = selected.size() == 1
        ? QStringLiteral("«%1»").arg(selected.first()->data(0, kNameRole).toString())
        : QStringLiteral("%1 elementi").arg(selected.size());
    const QString question = remote ? QStringLiteral("Eliminare definitivamente %1 dal server?").arg(subject)
                                    : QStringLiteral("Spostare %1 nel cestino?").arg(subject);
    if (QMessageBox::question(this, remote ? QStringLiteral("Elimina") : QStringLiteral("Sposta nel cestino"), question,
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        co_return;
    }
    for (const QTreeWidgetItem *item : selected) {
        const QString path = item->data(0, kPathRole).toString();
        if (remote) {
            setBusy(true, QStringLiteral("Eliminazione…"));
            const QPointer<ExplorerWidget> self(this);
            const Result<bool> deleted = co_await sftpDelete(m_session, path);
            if (self.isNull()) {
                co_return;
            }
            setBusy(false);
            if (!deleted.ok) {
                showError(deleted.error);
                break;
            }
        } else if (!QFile::moveToTrash(path)) {
            showError(QStringLiteral("Impossibile spostare nel cestino: %1").arg(path));
            break;
        }
    }
    reload(pane);
}

QCoro::Task<> ExplorerWidget::chmodSelection(const SftpPane pane) {
    const bool remote = pane == SftpPane::Remote;
    if (remote && !remoteReady()) {
        co_return;
    }
    const QList<QTreeWidgetItem *> selected = selectedEntryItems(paneUi(pane).tree);
    if (selected.isEmpty()) {
        showStatus(QStringLiteral("Seleziona gli elementi di cui cambiare i permessi."));
        co_return;
    }
    const int current = modeFromPermissionString(selected.first()->text(2));
    const QString subject = selected.size() == 1 ? selected.first()->data(0, kNameRole).toString()
                                                 : QStringLiteral("%1 elementi").arg(selected.size());
    bool accepted = false;
    const QString value =
        QInputDialog::getText(this, QStringLiteral("Permessi"),
                              QStringLiteral("Permessi ottali per %1 (es. 644):").arg(subject), QLineEdit::Normal,
                              QString::number(current >= 0 ? current : 0644, 8), &accepted)
            .trimmed();
    if (!accepted || value.isEmpty()) {
        co_return;
    }
    bool ok = false;
    const uint mode = value.toUInt(&ok, 8);
    const uint maximum = remote ? 07777 : 0777;
    if (!ok || mode > maximum) {
        showError(QStringLiteral("Permessi non validi. Usa un valore ottale tra 0 e %1.").arg(maximum, 0, 8));
        co_return;
    }
    for (const QTreeWidgetItem *item : selected) {
        const QString path = item->data(0, kPathRole).toString();
        if (remote) {
            setBusy(true, QStringLiteral("Cambio permessi…"));
            const QPointer<ExplorerWidget> self(this);
            const Result<bool> changed = co_await sftpChmod(m_session, path, mode);
            if (self.isNull()) {
                co_return;
            }
            setBusy(false);
            if (!changed.ok) {
                showError(changed.error);
                break;
            }
        } else if (!QFile::setPermissions(path, permissionsFromMode(static_cast<int>(mode)))) {
            showError(QStringLiteral("Impossibile cambiare i permessi di %1").arg(path));
            break;
        }
    }
    reload(pane);
}

QCoro::Task<> ExplorerWidget::createEntry(const SftpPane pane, const SftpNewKind kind, const QString directory) {
    const bool remote = pane == SftpPane::Remote;
    if ((remote && !remoteReady()) || directory.isEmpty()) {
        co_return;
    }
    QString name;
    QString target;
    if (kind == SftpNewKind::Symlink) {
        if (!askSymlink(this, &name, &target)) {
            co_return;
        }
    } else {
        bool accepted = false;
        name = QInputDialog::getText(this,
                                     kind == SftpNewKind::Directory ? QStringLiteral("Nuova cartella")
                                                                    : QStringLiteral("Nuovo file"),
                                     QStringLiteral("Nome:"), QLineEdit::Normal, QString(), &accepted)
                   .trimmed();
        if (!accepted || name.isEmpty()) {
            co_return;
        }
    }
    if (!validEntryName(name)) {
        showError(QStringLiteral("Nome non valido: %1").arg(name));
        co_return;
    }
    QString error;
    bool created = false;
    if (remote) {
        if (!remoteReady()) {
            co_return;
        }
        setBusy(true, QStringLiteral("Creazione…"));
        const QString path = joinRemotePath(directory, name);
        const QPointer<ExplorerWidget> self(this);
        Result<bool> response;
        switch (kind) {
        case SftpNewKind::Directory:
            response = co_await sftpMkdir(m_session, path);
            break;
        case SftpNewKind::File:
            response = co_await sftpCreateFile(m_session, path);
            break;
        case SftpNewKind::Symlink:
            response = co_await sftpSymlink(m_session, path, target);
            break;
        }
        if (self.isNull()) {
            co_return;
        }
        setBusy(false);
        created = response.ok;
        error = response.error;
    } else {
        const QString path = QDir(directory).filePath(name);
        switch (kind) {
        case SftpNewKind::Directory:
            created = QDir(directory).mkdir(name);
            break;
        case SftpNewKind::File: {
            QFile file(path);
            created = file.open(QIODevice::WriteOnly | QIODevice::NewOnly);
            break;
        }
        case SftpNewKind::Symlink:
            created = QFile::link(target, path);
            break;
        }
        if (!created) {
            error = QStringLiteral("Impossibile creare %1").arg(path);
        }
    }
    if (!created) {
        showError(error);
        co_return;
    }
    reload(pane);
}

void ExplorerWidget::openTerminal(const SftpPane pane, const QString &directory) {
    if (directory.isEmpty()) {
        return;
    }
    if (pane == SftpPane::Remote) {
        if (remoteReady()) {
            emit remoteTerminalRequested(directory);
        }
        return;
    }
    if (!launchLocalTerminal(directory)) {
        showError(QStringLiteral("Nessun emulatore di terminale trovato. Imposta la variabile TERMINAL."));
    }
}

bool ExplorerWidget::lookupDragCache(const QVector<SftpDropEntry> &entries, QStringList *paths) const {
    paths->clear();
    if (m_session == nullptr) {
        return false;
    }
    const QDateTime cutoff = QDateTime::currentDateTime().addSecs(-qint64{kDragCacheMinutes} * 60);
    const bool follow = followSymlinks();
    return std::ranges::all_of(entries, [this, paths, &cutoff, follow](const SftpDropEntry &entry) {
        if (entry.isSymlink && !follow) {
            return true;
        }
        const QFileInfo cached(dragCachePath(m_session, entry.path));
        if (!cached.exists() || cached.lastModified() < cutoff) {
            return false;
        }
        paths->append(cached.absoluteFilePath());
        return true;
    });
}

void ExplorerWidget::beginDragExport(const QVector<SftpDropEntry> &entries,
                                     std::function<bool(const QStringList &)> done, const bool clipboardFallback) {
    if (m_session == nullptr || entries.isEmpty()) {
        done({});
        return;
    }
    if (m_dragExport != nullptr) {
        showStatus(QStringLiteral("Esportazione per il sistema già in corso."));
        done({});
        return;
    }

    const QDir root(dragCacheRoot());
    QDir().mkpath(root.absolutePath());
    const QDateTime cutoff = QDateTime::currentDateTime().addSecs(-qint64{kDragCacheMinutes} * 60);
    const QDateTime cleanupCutoff = QDateTime::currentDateTime().addDays(-kDragCacheCleanupDays);
    for (const QFileInfoList old = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
         const QFileInfo &entry : old) {
        if (entry.lastModified() < cleanupCutoff) {
            QDir(entry.absoluteFilePath()).removeRecursively();
        }
    }

    auto batch = std::make_shared<DragExport>();
    batch->done = std::move(done);
    batch->clipboardFallback = clipboardFallback;
    m_dragExport = batch;
    showStatus(QStringLiteral("Preparazione dell'esportazione per il sistema…"));

    for (const SftpDropEntry &entry : entries) {
        if (entry.isSymlink && !followSymlinks()) {
            continue;
        }
        const QString final = dragCachePath(m_session, entry.path);
        const QFileInfo target(final);
        if (target.exists() && target.lastModified() >= cutoff) {
            batch->ready.append(final);
            continue;
        }
        if (target.exists()) {
            if (target.isDir()) {
                QDir(final).removeRecursively();
            } else {
                QFile::remove(final);
            }
        }
        const QString staging = final + QStringLiteral(".part");
        QDir(staging).removeRecursively();
        QFile::remove(staging);
        batch->cleanup.append(staging);

        if (entry.isDir) {
            batch->directoryRenames.append({staging, final});
            batch->listings++;
            enqueueExportDirectory(entry.path, staging, batch);
        } else {
            const QPointer<ExplorerWidget> self(this);
            SftpTransferOptions options;
            options.publishPath = final;
            options.onFinished = [self, batch, final](const bool ok, bool) {
                if (ok) {
                    batch->ready.append(final);
                } else {
                    batch->failed = true;
                }
                batch->jobs--;
                if (self != nullptr) {
                    self->maybeFinishDragExport(batch);
                }
            };
            SftpTransferJob *job = enqueueTransfer(false, staging, entry.path, std::move(options));
            if (job == nullptr) {
                batch->failed = true;
                continue;
            }
            batch->jobs++;
        }
    }
    batch->building = false;
    maybeFinishDragExport(batch);
}

QStringList ExplorerWidget::exportForDragBlocking(const QVector<SftpDropEntry> &entries) {
    QStringList cached;
    if (lookupDragCache(entries, &cached)) {
        return cached;
    }
    if (m_session == nullptr) {
        return {};
    }

    struct State {
        QStringList paths;
        bool done = false;
        QEventLoop *loop = nullptr;
    };
    auto state = std::make_shared<State>();
    beginDragExport(
        entries,
        [state](const QStringList &paths) {
            state->paths = paths;
            state->done = true;
            if (state->loop != nullptr) {
                state->loop->quit();
            }
            return false;
        },
        false);
    if (state->done) {
        return state->paths;
    }

    QEventLoop loop;
    state->loop = &loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(10 * 60 * 1000);
    QObject::connect(this, &QObject::destroyed, &loop, &QEventLoop::quit);
    loop.exec();
    state->loop = nullptr;
    return state->done ? state->paths : QStringList{};
}

QCoro::Task<> ExplorerWidget::enqueueExportDirectory(const QString remoteDir, const QString staging,
                                                     std::shared_ptr<DragExport> batch) {
    const QPointer<ExplorerWidget> self(this);
    co_await exportDirectoryRecursive(remoteDir, staging, {}, batch);
    if (self.isNull()) {
        co_return;
    }
    batch->listings--;
    maybeFinishDragExport(batch);
}

QCoro::Task<> ExplorerWidget::exportDirectoryRecursive(const QString remoteDir, const QString staging,
                                                       QSet<QString> visited, std::shared_ptr<DragExport> batch) {
    if (visited.contains(remoteDir)) {
        co_return;
    }
    visited.insert(remoteDir);
    const QPointer<ExplorerWidget> self(this);
    const Result<SftpListing> listing = co_await sftpList(m_session, remoteDir);
    if (self.isNull()) {
        co_return;
    }
    if (!listing.ok || !QDir().mkpath(staging)) {
        batch->failed = true;
        co_return;
    }
    for (const SftpEntryRecord &entry : listing.value.entries) {
        if (entry.isSymlink && !followSymlinks()) {
            continue;
        }
        const QString local = QDir(staging).filePath(entry.name);
        if (entry.isDir) {
            co_await exportDirectoryRecursive(entry.path, local, visited, batch);
        } else {
            const QPointer<ExplorerWidget> watcher(this);
            SftpTransferOptions options;
            options.onFinished = [watcher, batch](const bool ok, bool) {
                if (!ok) {
                    batch->failed = true;
                }
                batch->jobs--;
                if (watcher != nullptr) {
                    watcher->maybeFinishDragExport(batch);
                }
            };
            SftpTransferJob *job = enqueueTransfer(false, local, entry.path, std::move(options));
            if (job == nullptr) {
                batch->failed = true;
                continue;
            }
            batch->jobs++;
        }
    }
}

void ExplorerWidget::maybeFinishDragExport(const std::shared_ptr<DragExport> &batch) {
    if (m_dragExport != batch || batch->building || batch->jobs > 0 || batch->listings > 0) {
        return;
    }
    m_dragExport.reset();

    bool ok = !batch->failed;
    if (ok) {
        for (const auto &[staging, final] : std::as_const(batch->directoryRenames)) {
            QDir().mkpath(QFileInfo(final).absolutePath());
            if (!QDir().rename(staging, final)) {
                ok = false;
                break;
            }
        }
    }
    if (!ok) {
        batch->ready.clear();
        for (const QString &path : std::as_const(batch->cleanup)) {
            QDir(path).removeRecursively();
            QFile::remove(path);
        }
        showError(QStringLiteral("Esportazione per il sistema non riuscita."));
    }
    bool dragged = false;
    if (batch->done) {
        auto done = std::move(batch->done);
        dragged = done(batch->ready);
    }
    if (batch->clipboardFallback && ok && !dragged && !batch->ready.isEmpty()) {
        copyPathsToClipboard(batch->ready);
        showStatus(QStringLiteral("Esportazione pronta: premi Ctrl+V nella cartella di destinazione."));
    } else if (ok && !batch->ready.isEmpty()) {
        showStatus(QStringLiteral("Esportazione pronta."));
    }
}

bool ExplorerWidget::followSymlinks() const { return m_symlinks != nullptr && m_symlinks->currentData().toBool(); }

QList<QUrl> ExplorerWidget::davUrls(const QVector<SftpDropEntry> &entries) const {
    const QString scheme = davScheme();
    if (m_davServer == nullptr || m_session == nullptr || scheme.isEmpty()) {
        return {};
    }
    const bool follow = followSymlinks();
    QVector<SftpDavEntry> roots;
    roots.reserve(entries.size());
    for (const SftpDropEntry &entry : entries) {
        if (entry.isSymlink && !follow) {
            continue;
        }
        roots.append(SftpDavEntry{
            .name = QFileInfo(entry.path).fileName(),
            .remotePath = entry.path,
            .size = entry.size,
            .modified = entry.modified,
            .isDir = entry.isDir,
            .isSymlink = entry.isSymlink,
            .permissions = entry.permissions,
        });
    }
    return m_davServer->registerDrag(roots, follow, scheme);
}

QString ExplorerWidget::davStagingRoot() {
    if (m_davStaging.isEmpty()) {
        const QDir parent(explorerCacheDirectory(QStringLiteral("sftp-dav")));
        // Roots left behind by a crash; live ones are touched by every download.
        const QDateTime cutoff = QDateTime::currentDateTime().addDays(-kDragCacheCleanupDays);
        for (const QFileInfoList old = parent.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
             const QFileInfo &entry : old) {
            if (entry.lastModified() < cutoff) {
                QDir(entry.absoluteFilePath()).removeRecursively();
            }
        }
        m_davStaging = parent.filePath(QUuid::createUuid().toString(QUuid::Id128));
    }
    return m_davStaging;
}

std::shared_ptr<SftpDavDownload> ExplorerWidget::startDavDownload(const QString &remotePath) {
    if (m_session == nullptr) {
        return nullptr;
    }
    // One folder per response so the row shows the real file name.
    const QString directory = QDir(davStagingRoot()).filePath(QString::number(m_nextDavFile++));
    if (!QDir().mkpath(directory)) {
        return nullptr;
    }
    auto download = std::make_shared<SftpDavDownload>();
    download->localPath = QDir(directory).filePath(QFileInfo(remotePath).fileName());
    const std::weak_ptr<SftpDavDownload> weak = download;
    SftpTransferOptions options;
    options.label = QStringLiteral("↓ File manager");
    options.destination = QStringLiteral("file manager");
    options.refreshPanes = false;
    options.onProgress = [weak](const TransferStatus &status) {
        const std::shared_ptr<SftpDavDownload> locked = weak.lock();
        if (locked == nullptr) {
            return;
        }
        if (status.total > 0) {
            locked->total = static_cast<qint64>(status.total);
        }
        locked->notify();
    };
    options.onFinished = [weak, directory](const bool ok, const bool cancelled) {
        const std::shared_ptr<SftpDavDownload> locked = weak.lock();
        if (locked == nullptr || locked->released) {
            QDir(directory).removeRecursively();
            return;
        }
        locked->finished = true;
        locked->ok = ok;
        locked->userCancelled = cancelled;
        locked->notify();
    };
    SftpTransferJob *job = enqueueTransfer(false, download->localPath, remotePath, std::move(options));
    if (job == nullptr) {
        QDir(directory).removeRecursively();
        return nullptr;
    }
    const QPointer<ExplorerWidget> self(this);
    download->release = [self, job, weak, directory] {
        const std::shared_ptr<SftpDavDownload> locked = weak.lock();
        if (locked == nullptr || self.isNull()) {
            return;
        }
        locked->released = true;
        if (locked->finished) {
            QDir(directory).removeRecursively();
        } else {
            self->cancelJob(job);
        }
    };
    return download;
}
