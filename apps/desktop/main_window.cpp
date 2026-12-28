#include "main_window.hpp"

#include "connection_list.hpp"
#include "connection_dialog.hpp"
#include "command_palette.hpp"
#include "bitwarden_dialog.hpp"
#include "crash_reporter.hpp"
#include "dashboard.hpp"
#include "key_manager_dialog.hpp"
#include "passphrase_dialog.hpp"
#include "rdp_widget.hpp"
#include "explorer_widget.hpp"
#include "terminal_scheme_dialog.hpp"
#include "terminal_schemes.hpp"
#include "terminal_tab.hpp"
#include "tunnel_dialog.hpp"
#include "xpipe_import_dialog.hpp"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCursor>
#include <QDialog>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFontDialog>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QProcess>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QStringList>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace {

class ScampiTabBar : public QTabBar {
public:
    explicit ScampiTabBar(QWidget *parent = nullptr)
        : QTabBar(parent) {
        setDrawBase(false);
        setExpanding(false);
        setElideMode(Qt::ElideRight);
        setUsesScrollButtons(true);
        setTabsClosable(false);
    }

    void setColors(const Palette &palette) {
        m_palette = palette;
        update();
    }

protected:
    [[nodiscard]] QSize tabSizeHint(const int index) const override {
        QSize size = QTabBar::tabSizeHint(index);
        const QFontMetrics metrics(font());
        const int text = metrics.horizontalAdvance(tabText(index)) + 28;
        size.setWidth(std::clamp(text + 12 + (index > 0 ? 22 : 8), 120, 280));
        return size;
    }

    // The event is unused; naming it would trip -Wunused-parameter.
    // NOLINTNEXTLINE(readability-named-parameter)
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        for (int index = 0; index < count(); ++index) {
            const QRect tab = tabRect(index);
            if (!tab.isValid()) {
                continue;
            }
            const bool selected = index == currentIndex();
            const bool hovered = index == m_hoverTab && !selected;
            QColor background = m_palette.mantle;
            if (selected) {
                background = m_palette.base;
            } else if (hovered) {
                background = m_palette.hoverRow;
            }

            QPainterPath path;
            path.moveTo(tab.left(), tab.bottom());
            path.lineTo(tab.left(), tab.top() + 7);
            path.quadTo(tab.left(), tab.top(), tab.left() + 7, tab.top());
            path.lineTo(tab.right() - 6, tab.top());
            path.quadTo(tab.right(), tab.top(), tab.right(), tab.top() + 7);
            path.lineTo(tab.right(), tab.bottom());
            path.closeSubpath();
            painter.fillPath(path, background);
            painter.setPen(QColor(m_palette.surface0));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);
            if (selected) {
                painter.fillRect(QRect(tab.left() + 1, tab.bottom() - 2, tab.width() - 2, 2), QColor(m_palette.blue));
            }

            int textLeft = tab.left() + 10;
            if (tabData(index).toBool()) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(m_palette.green));
                painter.drawEllipse(QRectF(textLeft, tab.center().y() - 3.0, 6.0, 6.0));
                textLeft += 12;
            }

            const int closeLeft = index > 0 ? closeRect(index).left() : tab.right();
            const QRect textRect(textLeft, tab.top(), std::max(0, closeLeft - textLeft - 6), tab.height());
            painter.setPen(QColor(selected ? m_palette.text : m_palette.subtext0));
            painter.setFont(font());
            const QString label = fontMetrics().elidedText(tabText(index), Qt::ElideRight, textRect.width());
            painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, label);

            if (index > 0) {
                const QRect close = closeRect(index);
                if (index == m_hoverClose) {
                    QColor hover(m_palette.red);
                    hover.setAlphaF(0.18);
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(hover);
                    painter.drawRoundedRect(close, 4.0, 4.0);
                }
                const QColor color = index == m_hoverClose ? QColor(m_palette.red) : QColor(m_palette.overlay0);
                painter.setPen(QPen(color, 1.4));
                // QRect::center() truncates on even sizes, leaving the glyph
                // one pixel up/left of the 14×14 hover box; use the continuous
                // center instead.
                const QPointF center = QRectF(close).center();
                painter.drawLine(QPointF(center.x() - 3.5, center.y() - 3.5),
                                 QPointF(center.x() + 3.5, center.y() + 3.5));
                painter.drawLine(QPointF(center.x() + 3.5, center.y() - 3.5),
                                 QPointF(center.x() - 3.5, center.y() + 3.5));
            }
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        const int tab = tabAt(event->position().toPoint());
        if (const int close = tab > 0 && closeRect(tab).contains(event->position().toPoint()) ? tab : -1;
            tab != m_hoverTab || close != m_hoverClose) {
            m_hoverTab = tab;
            m_hoverClose = close;
            update();
        }
        QTabBar::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent *event) override {
        if (m_hoverTab != -1 || m_hoverClose != -1) {
            m_hoverTab = -1;
            m_hoverClose = -1;
            update();
        }
        QTabBar::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton) {
            if (const int tab = tabAt(event->position().toPoint());
                tab > 0 && closeRect(tab).contains(event->position().toPoint())) {
                emit tabCloseRequested(tab);
                event->accept();
                return;
            }
        }
        QTabBar::mousePressEvent(event);
    }

private:
    [[nodiscard]] QRect closeRect(const int index) const {
        const QRect tab = tabRect(index);
        return {tab.right() - 19, tab.center().y() - 7, 14, 14};
    }

    Palette m_palette;
    int m_hoverTab = -1;
    int m_hoverClose = -1;
};

class ScampiTabWidget : public QTabWidget {
public:
    explicit ScampiTabWidget(QWidget *parent = nullptr)
        : QTabWidget(parent) {
        setTabBar(new ScampiTabBar(this));
    }
};

TerminalOptions terminalOptions(const SettingsRecord &settings) {
    TerminalOptions options;
    options.font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (!settings.terminalFont.isEmpty()) {
        options.font.setFamily(settings.terminalFont);
    }
    options.font.setPointSize(settings.terminalFontSize > 0 ? settings.terminalFontSize : 11);
    options.font.setStyleHint(QFont::Monospace);
    if (settings.terminalColors.compare(QStringLiteral("theme"), Qt::CaseInsensitive) == 0) {
        options.colors = TerminalColorSource::Theme;
    } else if (settings.terminalColors.compare(QStringLiteral("scheme"), Qt::CaseInsensitive) == 0 &&
               findTerminalScheme(settings.terminalScheme) != nullptr) {
        options.colors = TerminalColorSource::Scheme;
        options.scheme = settings.terminalScheme;
    } else {
        options.colors = TerminalColorSource::Standard;
    }
    return options;
}

// Disables the action that started a coroutine until the coroutine ends, so a
// double trigger cannot start a second one. QPointer: a suspended coroutine
// can outlive the window.
class BusyAction {
public:
    explicit BusyAction(QAction *action)
        : m_action(action) {
        if (m_action != nullptr) {
            m_action->setEnabled(false);
        }
    }
    ~BusyAction() {
        if (m_action != nullptr) {
            m_action->setEnabled(true);
        }
    }
    Q_DISABLE_COPY_MOVE(BusyAction)

private:
    QPointer<QAction> m_action;
};

// Marks a connection/group row busy in its owner's set until the coroutine
// ends; the set lives as long as `owner`.
class BusyRow {
public:
    BusyRow(QObject *owner, QSet<qint64> &rows, const qint64 id)
        : m_owner(owner)
        , m_rows(&rows)
        , m_id(id) {
        rows.insert(id);
    }
    ~BusyRow() {
        if (m_owner != nullptr) {
            m_rows->remove(m_id);
        }
    }
    Q_DISABLE_COPY_MOVE(BusyRow)

private:
    QPointer<QObject> m_owner;
    QSet<qint64> *m_rows;
    qint64 m_id;
};

// What the connection dialog collected. The dialog is a child of the window,
// so it never lives across a co_await: its values are copied out first.
struct ConnectionForm {
    QJsonObject data;
    QString password; // empty: nothing to store
    bool savePassphrase = false;
    QString passphrase;
};

std::optional<ConnectionForm> askConnection(QWidget *parent, const Snapshot &snapshot, const QJsonObject &data,
                                            const qint64 id, const QString &password,
                                            const StoredPassphrase &passphrase) {
    ConnectionDialog dialog(snapshot.groups, snapshot.connections, data, password, passphrase.value, id, parent,
                            passphrase.present);
    if (dialog.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    return ConnectionForm{
        .data = dialog.data(),
        .password = dialog.savePassword() ? dialog.password() : QString(),
        .savePassphrase = dialog.savePassphrase(),
        .passphrase = dialog.passphrase(),
    };
}

// Keyring side of a saved connection dialog. Runs no window code, so it needs
// no guard; the value is the message to show, empty when all went well.
QCoro::Task<QString> storeConnectionSecrets(const qint64 id, const ConnectionForm form) {
    QString error;
    if (!form.password.isEmpty()) {
        if (const Result<bool> stored = co_await bridge::storePassword(id, form.password); !stored.ok) {
            error = QStringLiteral("Impossibile salvare la password nel keyring.");
        }
    }
    const QString keyPath = form.data.value(QStringLiteral("key_path")).toString();
    if (keyPath.isEmpty() || form.data.value(QStringLiteral("auth_type")).toString() != QStringLiteral("key")) {
        co_return error;
    }
    if (!form.savePassphrase) {
        co_await bridge::deleteStoredPassphrase(keyPath);
        co_return error;
    }
    if (const Result<bool> stored = co_await bridge::storePassphrase(keyPath, form.passphrase);
        !stored.ok && error.isEmpty()) {
        error = QStringLiteral("Impossibile salvare la passphrase nel keyring.");
    }
    co_return error;
}

// Busy cursor while a dialog's data loads; app-wide, so it is safe to outlive
// the window.
class BusyCursor {
public:
    BusyCursor() { QGuiApplication::setOverrideCursor(QCursor(Qt::BusyCursor)); }
    ~BusyCursor() { QGuiApplication::restoreOverrideCursor(); }
    Q_DISABLE_COPY_MOVE(BusyCursor)
};

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_palette(mochaPalette()) {
    m_settings = loadSettings();
    m_theme = themeFromId(m_settings.theme);
    setWindowTitle(QStringLiteral("Scampi"));
    setMinimumSize(900, 600);
    resize(m_settings.windowWidth, m_settings.windowHeight);
    setupUi();
    setupMenus();
    setupStatusBar();
    applyTheme();
    // Rust posts a wake-up from a runtime thread; hand it to the GUI thread
    // and drain there. Freeing the handle in ~MainWindow is a barrier: no
    // wake-up can touch `this` after it returns.
    m_reachability = newReachability(
        [](void *ctx) {
            auto *window = static_cast<MainWindow *>(ctx);
            QTimer::singleShot(0, window, [window] { window->pollReachability(); });
        },
        this);
    m_networkTimer = new QTimer(this);
    m_networkTimer->setInterval(10000);
    connect(m_networkTimer, &QTimer::timeout, this, [this] { refreshNetwork(); });
    m_networkTimer->start();
#ifdef Q_OS_LINUX
    m_networkDebounce = new QTimer(this);
    m_networkDebounce->setSingleShot(true);
    m_networkDebounce->setInterval(250);
    connect(m_networkDebounce, &QTimer::timeout, this, [this] { refreshNetwork(); });
    m_networkMonitor = new QProcess(this);
    connect(m_networkMonitor, &QProcess::readyReadStandardOutput, this, [this] { m_networkDebounce->start(); });
    m_networkMonitor->start(
        QStringLiteral("ip"),
        {QStringLiteral("monitor"), QStringLiteral("link"), QStringLiteral("route"), QStringLiteral("address")});
#endif
    m_sessionTimer = new QTimer(this);
    m_sessionTimer->setInterval(1000);
    connect(m_sessionTimer, &QTimer::timeout, this, &MainWindow::refreshDashboardSessions);
    m_sessionTimer->start();
    refreshNetwork();
    QTimer::singleShot(400, this, &MainWindow::restoreLastSession);
}

MainWindow::~MainWindow() {
    freeReachability(m_reachability);
    m_reachability = nullptr;
}

void MainWindow::setupUi() {
    auto *central = new QWidget(this);
    setCentralWidget(central);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *splitter = new QSplitter(Qt::Horizontal, central);
    m_splitter = splitter;
    m_sidebar = new ConnectionListWidget(splitter);
    m_sidebar->setMinimumWidth(180);
    m_sidebar->setMaximumWidth(400);
    m_sidebar->setTmuxDefault(m_settings.sshTmux);
    splitter->addWidget(m_sidebar);

    m_tabs = new ScampiTabWidget(splitter);
    m_tabs->setMovable(true);
    m_tabs->setTabsClosable(false);
    m_dashboard = new DashboardWidget(m_tabs);
    m_tabs->addTab(m_dashboard, QStringLiteral("Dashboard"));
    m_tabs->tabBar()->setTabData(0, false);
    splitter->addWidget(m_tabs);
    QList<int> splitterSizes;
    for (const int size : std::as_const(m_settings.splitterSizes)) {
        splitterSizes.append(size);
    }
    splitter->setSizes(splitterSizes);

    layout->addWidget(splitter);

    connect(m_sidebar, &ConnectionListWidget::connectionSelected, this, &MainWindow::selectConnection);
    connect(m_sidebar, &ConnectionListWidget::connectionActivated, this,
            [this](const qint64 id) { openConnection(id); });
    connect(m_sidebar, &ConnectionListWidget::connectionActivatedWithTmux, this,
            [this](const qint64 id, const bool tmux) { openConnection(id, false, tmux); });
    connect(m_sidebar, &ConnectionListWidget::sftpRequested, this, &MainWindow::openSftp);
    connect(m_dashboard, &DashboardWidget::connectionActivated, this, [this](const qint64 id) { openConnection(id); });
    connect(m_sidebar, &ConnectionListWidget::newConnectionRequested, this, &MainWindow::newConnection);
    connect(m_sidebar, &ConnectionListWidget::newGroupRequested, this, &MainWindow::newGroup);
    connect(m_sidebar, &ConnectionListWidget::editRequested, this, &MainWindow::editConnection);
    connect(m_sidebar, &ConnectionListWidget::deleteRequested, this, &MainWindow::deleteConnection);
    connect(m_sidebar, &ConnectionListWidget::duplicateRequested, this, &MainWindow::duplicateConnection);
    connect(m_sidebar, &ConnectionListWidget::pinToggled, this, &MainWindow::setConnectionPinned);
    connect(m_sidebar, &ConnectionListWidget::moveToGroupRequested, this, &MainWindow::moveConnectionToGroup);
    connect(m_sidebar, &ConnectionListWidget::renameGroupRequested, this, &MainWindow::renameGroup);
    connect(m_sidebar, &ConnectionListWidget::deleteGroupRequested, this, &MainWindow::deleteGroup);
    connect(m_sidebar, &ConnectionListWidget::openAllRequested, this, &MainWindow::openAllReachable);
    connect(m_sidebar, &ConnectionListWidget::groupCollapsedChanged, this,
            [this](const qint64 id, const bool collapsed) {
                m_settings.collapsedGroups.removeAll(id);
                if (collapsed) {
                    m_settings.collapsedGroups.append(id);
                }
                QJsonArray collapsedGroups;
                for (const qint64 group : std::as_const(m_settings.collapsedGroups)) {
                    collapsedGroups.append(static_cast<double>(group));
                }
                persistSettings(QJsonObject{{QStringLiteral("sidebar_collapsed_groups"), collapsedGroups}});
            });
    connect(m_dashboard, &DashboardWidget::dismissErrorRequested, this, &MainWindow::dismissError);
    connect(m_dashboard, &DashboardWidget::tailscaleToggleRequested, this, &MainWindow::toggleTailscale);
    connect(m_dashboard, &DashboardWidget::newConnectionRequested, this, &MainWindow::newConnection);
    connect(m_dashboard, &DashboardWidget::shortcutsRequested, this, [this] {
        QMessageBox::information(this, QStringLiteral("Scorciatoie"),
                                 QStringLiteral("Ctrl+K — Cerca connessioni\n"
                                                "Ctrl+Return — Connetti\n"
                                                "Ctrl+D — Disconnetti\n"
                                                "Ctrl+F — Explorer\n"
                                                "Ctrl+B — Barra laterale\n"
                                                "Ctrl+N — Nuova connessione\n"
                                                "Ctrl+Shift+N — Nuovo gruppo\n"
                                                "F5 — Aggiorna\n"
                                                "Ctrl+Shift+T — Nuovo tunnel\n"
                                                "Ctrl+Shift+B — Sincronizza Bitwarden"));
    });
    connect(m_dashboard, &DashboardWidget::refreshRequested, this, [this] {
        refreshNetwork();
        loadSnapshot();
    });
    connect(m_tabs->tabBar(), &QTabBar::tabCloseRequested, this, &MainWindow::closeTab);
}

void MainWindow::setupMenus() {
    QMenu *fileMenu = menuBar()->addMenu(QStringLiteral("&File"));
    QAction *newConnection = fileMenu->addAction(QStringLiteral("&Nuova connessione"));
    newConnection->setShortcut(QKeySequence::New);
    connect(newConnection, &QAction::triggered, this, &MainWindow::newConnection);
    m_newConnectionAction = newConnection;
    QAction *newGroup = fileMenu->addAction(QStringLiteral("Nuovo &gruppo"));
    newGroup->setShortcut(QStringLiteral("Ctrl+Shift+N"));
    connect(newGroup, &QAction::triggered, this, &MainWindow::newGroup);
    m_newGroupAction = newGroup;
    fileMenu->addSeparator();
    QAction *refresh = fileMenu->addAction(QStringLiteral("&Aggiorna"));
    refresh->setShortcut(QKeySequence::Refresh);
    connect(refresh, &QAction::triggered, this, &MainWindow::loadSnapshot);
    m_refreshAction = refresh;
    fileMenu->addSeparator();
    QAction *importJson = fileMenu->addAction(QStringLiteral("&Importa JSON…"));
    m_importJsonAction = importJson;
    connect(importJson, &QAction::triggered, this, &MainWindow::importJsonFile);
    QAction *importXpipe = fileMenu->addAction(QStringLiteral("Importa da &XPipe…"));
    m_importXpipeAction = importXpipe;
    connect(importXpipe, &QAction::triggered, this, &MainWindow::importXpipe);
    QAction *exportJson = fileMenu->addAction(QStringLiteral("&Esporta JSON…"));
    m_exportJsonAction = exportJson;
    connect(exportJson, &QAction::triggered, this, &MainWindow::exportJsonFile);
    fileMenu->addSeparator();
    QAction *quit = fileMenu->addAction(QStringLiteral("&Esci"));
    quit->setShortcut(QKeySequence::Quit);
    connect(quit, &QAction::triggered, this, &MainWindow::close);

    QMenu *connectionMenu = menuBar()->addMenu(QStringLiteral("&Connessioni"));
    QAction *search = connectionMenu->addAction(QStringLiteral("&Cerca"));
    search->setShortcut(QStringLiteral("Ctrl+Shift+F"));
    connect(search, &QAction::triggered, m_sidebar, &ConnectionListWidget::focusSearch);
    QAction *palette = connectionMenu->addAction(QStringLiteral("Comando rapido"));
    palette->setShortcut(QStringLiteral("Ctrl+K"));
    palette->setShortcutContext(Qt::ApplicationShortcut);
    connect(palette, &QAction::triggered, this, &MainWindow::openCommandPalette);
    QAction *connectAction = connectionMenu->addAction(QStringLiteral("&Connetti"));
    connectAction->setShortcut(QStringLiteral("Ctrl+Return"));
    connect(connectAction, &QAction::triggered, this, &MainWindow::connectSelected);
    QAction *disconnectAction = connectionMenu->addAction(QStringLiteral("&Disconnetti"));
    disconnectAction->setShortcut(QStringLiteral("Ctrl+D"));
    connect(disconnectAction, &QAction::triggered, this, &MainWindow::disconnectCurrent);
    connectionMenu->addSeparator();
    QAction *sftp = connectionMenu->addAction(QStringLiteral("Apri &Explorer"));
    sftp->setShortcut(QStringLiteral("Ctrl+F"));
    connect(sftp, &QAction::triggered, this, [this] {
        const qint64 id = m_sidebar->selectedConnectionId();
        if (id < 0) {
            showToast(QStringLiteral("Seleziona una connessione per aprire Explorer."), ToastKind::Error);
            return;
        }
        openSftp(id);
    });
    QAction *tunnels = connectionMenu->addAction(QStringLiteral("Gestione &tunnel"));
    tunnels->setShortcut(QStringLiteral("Ctrl+T"));
    connect(tunnels, &QAction::triggered, this, &MainWindow::openTunnelDialog);
    connectionMenu->addSeparator();
    QAction *keys = connectionMenu->addAction(QStringLiteral("Chiavi &SSH…"));
    keys->setShortcut(QStringLiteral("Ctrl+Shift+K"));
    connect(keys, &QAction::triggered, this, &MainWindow::openKeyManager);
    const QAction *openAll = connectionMenu->addAction(QStringLiteral("Apri tutte le raggiungibili"));
    connect(openAll, &QAction::triggered, this, &MainWindow::openAllReachable);

    QMenu *syncMenu = menuBar()->addMenu(QStringLiteral("&Sincronizzazione"));
    QAction *bitwarden = syncMenu->addAction(QStringLiteral("Sincronizza &Bitwarden…"));
    connect(bitwarden, &QAction::triggered, this, &MainWindow::openBitwardenDialog);

    QMenu *viewMenu = menuBar()->addMenu(QStringLiteral("&Vista"));
    QMenu *themeMenu = viewMenu->addMenu(QStringLiteral("&Tema"));
    m_themeActions = new QActionGroup(this);
    struct ThemeChoice {
        UiTheme theme;
        QString label;
    };
    const std::array themeChoices = {
        ThemeChoice{.theme = UiTheme::Dark, .label = QStringLiteral("Scuro")},
        ThemeChoice{.theme = UiTheme::Light, .label = QStringLiteral("Chiaro")},
        ThemeChoice{.theme = UiTheme::CatppuccinMocha, .label = QStringLiteral("Catppuccin Mocha")},
        ThemeChoice{.theme = UiTheme::CatppuccinLatte, .label = QStringLiteral("Catppuccin Latte")},
    };
    for (const auto &[theme, label] : themeChoices) {
        QAction *action = themeMenu->addAction(label);
        action->setCheckable(true);
        action->setActionGroup(m_themeActions);
        action->setData(themeId(theme));
        action->setChecked(theme == m_theme);
        connect(action, &QAction::triggered, this, [this, theme = theme] { setThemeId(theme); });
    }

    QMenu *terminalMenu = viewMenu->addMenu(QStringLiteral("&Terminale"));
    const QAction *fontAction = terminalMenu->addAction(QStringLiteral("&Carattere..."));
    connect(fontAction, &QAction::triggered, this, &MainWindow::chooseTerminalFont);

    QMenu *colorMenu = terminalMenu->addMenu(QStringLiteral("&Colori"));
    auto *colorGroup = new QActionGroup(this);
    const auto addColorChoice = [&](const QString &label, TerminalColorSource source) {
        QAction *action = colorMenu->addAction(label);
        action->setCheckable(true);
        action->setActionGroup(colorGroup);
        connect(action, &QAction::triggered, this, [this, source] {
            m_settings.terminalColors =
                source == TerminalColorSource::Theme ? QStringLiteral("theme") : QStringLiteral("standard");
            persistSettings(QJsonObject{{QStringLiteral("terminal_colors"), m_settings.terminalColors}});
            applyTerminalColors();
        });
        return action;
    };
    m_standardColorsAction = addColorChoice(QStringLiteral("Standard (remoto)"), TerminalColorSource::Standard);
    m_themeColorsAction = addColorChoice(QStringLiteral("Segui il tema"), TerminalColorSource::Theme);
    colorMenu->addSeparator();
    m_schemeColorsAction = colorMenu->addAction(QString());
    m_schemeColorsAction->setCheckable(true);
    m_schemeColorsAction->setActionGroup(colorGroup);
    connect(m_schemeColorsAction, &QAction::triggered, this, &MainWindow::chooseTerminalScheme);
    syncColorActions();
    QAction *toggleSidebarAction = viewMenu->addAction(QStringLiteral("Mostra/nascondi &barra laterale"));
    toggleSidebarAction->setCheckable(true);
    toggleSidebarAction->setChecked(true);
    toggleSidebarAction->setShortcut(QStringLiteral("Ctrl+B"));
    connect(toggleSidebarAction, &QAction::toggled, this, &MainWindow::toggleSidebar);
    viewMenu->addSeparator();
    const QAction *keepalive = viewMenu->addAction(QStringLiteral("Keepalive SSH…"));
    connect(keepalive, &QAction::triggered, this, [this] {
        bool accepted = false;
        const int seconds = QInputDialog::getInt(this, QStringLiteral("Keepalive SSH"),
                                                 QStringLiteral("Intervallo keepalive in secondi (0 = disattivato):"),
                                                 m_settings.sshKeepaliveSeconds, 0, 600, 5, &accepted);
        if (!accepted) {
            return;
        }
        m_settings.sshKeepaliveSeconds = seconds;
        persistSettings(QJsonObject{{QStringLiteral("ssh_keepalive_seconds"), seconds}});
    });
    QAction *legacyAlgorithms = viewMenu->addAction(QStringLiteral("Algoritmi SSH legacy"));
    legacyAlgorithms->setCheckable(true);
    legacyAlgorithms->setChecked(m_settings.sshLegacyAlgorithms);
    connect(legacyAlgorithms, &QAction::toggled, this, [this](bool checked) {
        m_settings.sshLegacyAlgorithms = checked;
        persistSettings(QJsonObject{{QStringLiteral("ssh_legacy_algorithms"), checked}});
    });
    QAction *useTmux = viewMenu->addAction(QStringLiteral("Usa tmux per le sessioni SSH"));
    useTmux->setCheckable(true);
    useTmux->setChecked(m_settings.sshTmux);
    connect(useTmux, &QAction::toggled, this, [this](bool checked) {
        m_settings.sshTmux = checked;
        m_sidebar->setTmuxDefault(checked);
        persistSettings(QJsonObject{{QStringLiteral("ssh_tmux"), checked}});
    });
    QAction *legacyTmux = viewMenu->addAction(QStringLiteral("Riusa sessioni tmux remmona"));
    legacyTmux->setCheckable(true);
    legacyTmux->setChecked(m_settings.sshLegacyTmux);
    connect(legacyTmux, &QAction::toggled, this, [this](bool checked) {
        m_settings.sshLegacyTmux = checked;
        persistSettings(QJsonObject{{QStringLiteral("ssh_legacy_tmux"), checked}});
    });

    QMenu *helpMenu = menuBar()->addMenu(QStringLiteral("&Aiuto"));
    QAction *about = helpMenu->addAction(QStringLiteral("&Informazioni su Scampi"));
    connect(about, &QAction::triggered, this, [this] {
        QMessageBox::about(this, QStringLiteral("Informazioni su Scampi"),
                           QStringLiteral("<h2>Scampi</h2><p>Versione %1</p>"
                                          "<p>Qt Widgets + Rust core.</p>"
                                          "<p>Licenza GPL-3.0-or-later</p>")
                               .arg(bridgeVersion()));
    });

    m_menuIcons.insert(newConnection, QStringLiteral("plus"));
    m_menuIcons.insert(newGroup, QStringLiteral("folder-plus"));
    m_menuIcons.insert(refresh, QStringLiteral("refresh"));
    m_menuIcons.insert(importJson, QStringLiteral("download"));
    m_menuIcons.insert(importXpipe, QStringLiteral("download"));
    m_menuIcons.insert(exportJson, QStringLiteral("upload"));
    m_menuIcons.insert(search, QStringLiteral("search"));
    m_menuIcons.insert(palette, QStringLiteral("search"));
    m_menuIcons.insert(connectAction, QStringLiteral("play"));
    m_menuIcons.insert(disconnectAction, QStringLiteral("power"));
    m_menuIcons.insert(sftp, QStringLiteral("folder"));
    m_menuIcons.insert(tunnels, QStringLiteral("tunnel"));
    m_menuIcons.insert(keys, QStringLiteral("key"));
    m_menuIcons.insert(toggleSidebarAction, QStringLiteral("panel-left"));
    m_menuIcons.insert(themeMenu->menuAction(), QStringLiteral("sun"));
    m_menuIcons.insert(terminalMenu->menuAction(), QStringLiteral("terminal"));
    m_menuIcons.insert(bitwarden, QStringLiteral("refresh"));
    m_menuIcons.insert(about, QStringLiteral("info"));

    // Remmona: "● tailscale" button in the menu bar's right corner. Wrapped in
    // a transparent holder so it gets a right margin and stays vertically
    // centred whatever the menu bar height (never clipped at the bottom).
    auto *tailscaleCorner = new QWidget(menuBar());
    tailscaleCorner->setObjectName(QStringLiteral("tailscaleCorner"));
    tailscaleCorner->setStyleSheet(QStringLiteral("QWidget#tailscaleCorner { background: transparent; }"));
    auto *cornerLayout = new QHBoxLayout(tailscaleCorner);
    cornerLayout->setContentsMargins(0, 2, 6, 2);
    cornerLayout->setSpacing(0);
    m_tailscaleButton = new QPushButton(QStringLiteral("● tailscale"), tailscaleCorner);
    m_tailscaleButton->setObjectName(QStringLiteral("tailscaleMenuButton"));
    m_tailscaleButton->setCursor(Qt::PointingHandCursor);
    m_tailscaleButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    // Pill: radius is half the fixed height (see updateTailscaleButton).
    m_tailscaleButton->setFixedHeight(22);
    connect(m_tailscaleButton, &QPushButton::clicked, this, &MainWindow::toggleTailscale);
    cornerLayout->addWidget(m_tailscaleButton, 0, Qt::AlignVCenter);
    tailscaleCorner->hide();
    menuBar()->setCornerWidget(tailscaleCorner, Qt::TopRightCorner);
    applyMenuIcons();
}

void MainWindow::setupStatusBar() {
    m_statusLabel = new QLabel(QStringLiteral("Pronto"), this);
    statusBar()->addWidget(m_statusLabel);
    m_sessionLabel = new QLabel(this);
    statusBar()->addPermanentWidget(m_sessionLabel);
    m_themeButton = new QPushButton(this);
    m_themeButton->setObjectName(QStringLiteral("themeButton"));
    m_themeButton->setFlat(true);
    m_themeButton->setCursor(Qt::PointingHandCursor);
    m_themeButton->setFixedWidth(36);
    m_themeButton->setToolTip(QStringLiteral("Passa al tema chiaro/scuro"));
    m_themeButton->setIconSize(QSize(16, 16));
    connect(m_themeButton, &QPushButton::clicked, this, &MainWindow::toggleLightDark);
    statusBar()->addPermanentWidget(m_themeButton);
    auto *version = new QLabel(QStringLiteral("v%1").arg(bridgeVersion()), this);
    statusBar()->addPermanentWidget(version);
}

QCoro::Task<> MainWindow::loadSnapshot() {
    const QPointer<MainWindow> self(this);
    ++m_snapshotLoads;
    m_refreshAction->setEnabled(false);
    Result<Snapshot> response = co_await bridge::snapshot();
    if (self.isNull()) {
        co_return;
    }
    if (--m_snapshotLoads == 0) {
        m_refreshAction->setEnabled(true);
    }
    if (!response.ok) {
        m_statusLabel->setText(QStringLiteral("Errore: %1").arg(response.error));
        co_return;
    }
    applySnapshot(std::move(response.value));
}

void MainWindow::applySnapshot(Snapshot snapshot) {
    // Reads and mutations finish in any order: an older read must not
    // overwrite what a newer one already showed.
    if (m_snapshotLoaded && snapshot.generation < m_snapshot.generation) {
        return;
    }
    m_snapshot = std::move(snapshot);
    m_snapshotLoaded = true;
    m_databasePath = m_snapshot.database;
    QSet<qint64> collapsed;
    for (qint64 group : std::as_const(m_settings.collapsedGroups)) {
        collapsed.insert(group);
    }
    m_sidebar->setCollapsedGroups(collapsed);
    m_sidebar->setSnapshot(m_snapshot);
    m_dashboard->setSnapshot(m_snapshot);
    refreshReachability();
    syncDashboardReachability();
    refreshDashboardSessions();
    if (!m_snapshot.exists) {
        m_statusLabel->setText(QStringLiteral("Database non trovato: %1").arg(m_snapshot.database));
    } else {
        m_statusLabel->setText(QStringLiteral("Pronto · %1").arg(m_snapshot.database));
    }
}

int MainWindow::connectionCount() const { return m_snapshot.connections.size(); }

QString MainWindow::databasePath() const { return m_databasePath; }

bool MainWindow::isLightTheme() const { return themeIsLight(m_theme); }

QCoro::Task<std::optional<MainWindow::Credentials>>
MainWindow::connectionCredentials(const ConnectionRecord connection) {
    // Copied before the first co_await: a snapshot can land while a prompt or
    // a keyring lookup is pending.
    std::optional<ConnectionRecord> jumpConnection;
    if (const ConnectionRecord *jumpRecord =
            connection.jumpHostId >= 0 ? findConnection(connection.jumpHostId) : nullptr;
        jumpRecord != nullptr && jumpRecord->connectionType.compare(QStringLiteral("ssh"), Qt::CaseInsensitive) == 0) {
        jumpConnection = *jumpRecord;
    }
    const QPointer<MainWindow> self(this);
    Credentials credentials;

    switch (connection.authType) {
    case AuthType::Password:
    case AuthType::KeyboardInteractive: {
        std::optional<QString> password =
            co_await askPassword(connection.id, QStringLiteral("Password SSH"),
                                 QStringLiteral("Password per %1@%2:").arg(connection.username, connection.host));
        if (self.isNull() || !password) {
            co_return std::nullopt;
        }
        credentials.password = std::move(*password);
        break;
    }
    case AuthType::Key:
    case AuthType::Agent:
        break;
    }

    if (jumpConnection) {
        credentials.jump.present = true;
        credentials.jump.connection = *jumpConnection;
        switch (jumpConnection->authType) {
        case AuthType::Password:
        case AuthType::KeyboardInteractive: {
            std::optional<QString> password = co_await askPassword(
                jumpConnection->id, QStringLiteral("Password jump host"),
                QStringLiteral("Password per %1@%2 (jump host):").arg(jumpConnection->username, jumpConnection->host));
            if (self.isNull() || !password) {
                co_return std::nullopt;
            }
            credentials.jump.password = std::move(*password);
            break;
        }
        case AuthType::Key:
            if (!jumpConnection->keyPath.isEmpty()) {
                credentials.jump.passphrase = co_await storedPassphraseValue(jumpConnection->keyPath);
                if (self.isNull()) {
                    co_return std::nullopt;
                }
            }
            break;
        case AuthType::Agent:
            break;
        }
    }

    if (connection.authType == AuthType::Key && !connection.keyPath.isEmpty()) {
        // Prompting happens on demand: the SSH layer reports a typed
        // passphrase error only for encrypted keys. This avoids asking for
        // unencrypted keys on every connection.
        credentials.passphrase = co_await storedPassphraseValue(connection.keyPath);
        if (self.isNull()) {
            co_return std::nullopt;
        }
    }
    co_return credentials;
}

QCoro::Task<std::optional<QString>> MainWindow::askPassword(const qint64 id, const QString title, const QString label) {
    const QPointer<MainWindow> self(this);
    const Result<QString> stored = co_await bridge::storedPassword(id);
    if (self.isNull()) {
        co_return std::nullopt;
    }
    if (!stored.ok) {
        showToast(QStringLiteral("Keyring: %1").arg(stored.error), ToastKind::Error);
    } else if (!stored.value.isEmpty()) {
        co_return stored.value;
    }
    bool accepted = false;
    const QString value = QInputDialog::getText(this, title, label, QLineEdit::Password, QString(), &accepted);
    if (self.isNull() || !accepted || value.isEmpty()) {
        co_return std::nullopt;
    }
    rememberPassword(id, value);
    co_return value;
}

QCoro::Task<QString> MainWindow::storedPassphraseValue(const QString keyPath) {
    const QPointer<MainWindow> self(this);
    const Result<StoredPassphrase> stored = co_await bridge::storedPassphrase(keyPath);
    if (self.isNull()) {
        co_return QString();
    }
    if (!stored.ok) {
        // The SSH layer asks for the passphrase if the key needs one.
        showToast(QStringLiteral("Keyring: %1").arg(stored.error), ToastKind::Error);
    }
    co_return stored.value.value;
}

QCoro::Task<> MainWindow::rememberPassword(const qint64 id, const QString password) {
    const QPointer<MainWindow> self(this);
    const Result<bool> stored = co_await bridge::storePassword(id, password);
    if (self.isNull() || stored.ok) {
        co_return;
    }
    showToast(QStringLiteral("Impossibile salvare la password nel keyring."), ToastKind::Error);
}

void MainWindow::attachTerminalHandlers(TerminalTab *terminal, qint64 id) {
    connect(terminal, &TerminalTab::sessionEnded, this,
            [this](const QString &reason) { m_statusLabel->setText(reason); });
    connect(terminal, &TerminalTab::closeRequested, this, [this, terminal] {
        const int index = m_tabs->indexOf(terminal);
        if (index >= 0) {
            closeTab(index);
        }
    });
    connect(terminal, &TerminalTab::connectionFailed, this,
            [this](const qint64 failedId, const QString &message) { recordLastError(failedId, message); });
    connect(terminal, &TerminalTab::connectionUnreachable, this,
            [this](const qint64 failedId) { markConnectionReachability(failedId, Reachability::Unreachable); });
    connect(terminal, &TerminalTab::notification, this, [this](const QString &message, const bool error) {
        showToast(message, error ? ToastKind::Error : ToastKind::Info);
    });
    connect(terminal, &TerminalTab::passphraseRequired, this,
            [this, terminal](qint64, const QString &keyPath, const bool jumpHost) {
                promptForPassphrase(terminal, keyPath, jumpHost);
            });
    connect(terminal, &TerminalTab::connectionStateChanged, this, [this, id, terminal](const bool connected) {
        if (const int tabIndex = m_tabs->indexOf(terminal); tabIndex >= 0) {
            m_tabs->tabBar()->setTabData(tabIndex, connected);
            m_tabs->tabBar()->update();
        }
        if (connected) {
            // Like Remmona: the verified host key becomes the
            // fingerprint reachability compares against (green badge).
            storeHostFingerprint(terminal->sshHandle(), id);
            recordLastError(id, QString());
            markConnectionReachability(id, Reachability::Reachable);
        }
        m_sidebar->setConnectionStatus(id, connected);
        syncDashboardReachability();
        refreshDashboardSessions();
    });
}

void MainWindow::attachChildTerminalHandlers(TerminalTab *terminal, const qint64 id) {
    connect(terminal, &TerminalTab::notification, this, [this](const QString &message, const bool error) {
        showToast(message, error ? ToastKind::Error : ToastKind::Info);
    });
    connect(terminal, &TerminalTab::closeRequested, this, [this, terminal] {
        const int index = m_tabs->indexOf(terminal);
        if (index >= 0) {
            closeTab(index);
        }
    });
    // A child shell failing says nothing about the connection: no last-error
    // badge, no host-key or passphrase flow.
    connect(terminal, &TerminalTab::connectionFailed, this,
            [this](qint64, const QString &message) { showToast(message, ToastKind::Error); });
    connect(terminal, &TerminalTab::sessionEnded, this, [this, terminal](const QString &reason) {
        m_statusLabel->setText(reason);
        // An ended child no longer keeps a hidden owner alive.
        ScampiSsh *parent = terminal->parentSession();
        terminal->detachParentSession();
        closeUnusedSftpOwner(parent);
    });
    connect(terminal, &TerminalTab::connectionStateChanged, this, [this, id, terminal](const bool connected) {
        if (const int tabIndex = m_tabs->indexOf(terminal); tabIndex >= 0) {
            m_tabs->tabBar()->setTabData(tabIndex, connected);
            m_tabs->tabBar()->update();
        }
        m_sidebar->setConnectionStatus(id, connected || hasConnectedSession(id));
    });
}

void MainWindow::addTerminalTab(TerminalTab *terminal, const ConnectionRecord &connection, const QString &directory) {
    QString title = connection.name;
    for (const GroupRecord &group : std::as_const(m_snapshot.groups)) {
        if (group.id == connection.group) {
            title = QStringLiteral("%1 / %2").arg(group.name, connection.name);
            terminal->setConnectionGroup(group.name);
            break;
        }
    }
    if (!directory.isEmpty()) {
        title = QStringLiteral("%1 — %2").arg(title, directory);
    }
    const bool connected = terminal->isConnected();
    const int index = m_tabs->addTab(terminal, title);
    m_tabs->tabBar()->setTabData(index, connected);
    m_tabs->setCurrentIndex(index);
    terminal->setTerminalOptions(terminalOptions(m_settings));
    terminal->applyPalette(m_palette);
}

bool MainWindow::promoteSftpOnlySession(const qint64 id, const bool tmux) {
    TerminalTab *promoted = nullptr;
    ScampiSsh *handle = nullptr;
    for (auto it = m_sftpOnlySessions.begin(); it != m_sftpOnlySessions.end(); ++it) {
        if (TerminalTab *terminal = it.value(); terminal->connectionId() == id && terminal->isConnected() &&
            terminal->sshHandle() != nullptr && terminal->tmuxRequested() == tmux) {
            promoted = terminal;
            handle = it.key();
            break;
        }
    }
    if (promoted == nullptr) {
        return false;
    }
    const ConnectionRecord *connection = findConnection(id);
    if (connection == nullptr) {
        return false;
    }
    // The SFTP-only handlers close the session with its last browser; the tab
    // now owns it instead.
    m_sftpOnlySessions.remove(handle);
    QObject::disconnect(promoted, nullptr, this, nullptr);
    attachTerminalHandlers(promoted, id);
    addTerminalTab(promoted, *connection);
    return true;
}

QCoro::Task<> MainWindow::openConnection(const qint64 id, const bool restoring, const std::optional<bool> tmux) {
    const ConnectionRecord *found = findConnection(id);
    if (found == nullptr || m_openingConnections.contains(id)) {
        co_return;
    }
    // Copied: a snapshot can land while a credential prompt is open.
    const ConnectionRecord connection = *found;
    if (restoring) {
        for (int i = 1; i < m_tabs->count(); ++i) {
            if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
                terminal != nullptr && terminal->connectionId() == id) {
                co_return;
            }
        }
    }
    if (connection.connectionType.compare(QStringLiteral("rdp"), Qt::CaseInsensitive) == 0) {
        co_await openRdpConnection(id);
        co_return;
    }

    const bool useTmux = tmux.value_or(m_settings.sshTmux);
    // An SFTP-only session already owns a shell: promote it instead of opening
    // a second connection.
    if (promoteSftpOnlySession(id, useTmux)) {
        co_return;
    }

    const BusyRow opening(this, m_openingConnections, id);
    const QPointer<MainWindow> self(this);
    const std::optional<Credentials> credentials = co_await connectionCredentials(connection);
    if (self.isNull() || !credentials) {
        co_return;
    }

    auto *terminal = new TerminalTab(connection, credentials->password, credentials->passphrase, credentials->jump,
                                     m_palette, m_tabs);
    terminal->setTmuxRequested(useTmux);
    attachTerminalHandlers(terminal, id);
    addTerminalTab(terminal, connection);
    terminal->start();
    m_statusLabel->setText(QStringLiteral("Connessione a %1…").arg(connection.host));
}

void MainWindow::promptForPassphrase(TerminalTab *terminal, const QString &keyPath, const bool jumpHost) {
    if (terminal == nullptr) {
        return;
    }
    const QPointer<TerminalTab> target(terminal);
    PassphraseDialog dialog(keyPath,
                            jumpHost ? QStringLiteral("Passphrase jump host") : QStringLiteral("Passphrase SSH"),
                            jumpHost ? QStringLiteral("Passphrase per la chiave del jump host %1:").arg(keyPath)
                                     : QStringLiteral("Passphrase per la chiave %1:").arg(keyPath),
                            true, this);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    // The session can end while the prompt is open.
    if (target.isNull()) {
        return;
    }
    if (!accepted) {
        target->cancelPassphrasePrompt();
        return;
    }
    target->retryWithPassphrase(dialog.passphrase(), jumpHost);
    rememberPassphrase(keyPath, dialog.passphrase(), dialog.saveToKeyring());
}

QCoro::Task<> MainWindow::rememberPassphrase(const QString keyPath, const QString passphrase, const bool save) {
    if (!save) {
        co_await bridge::deleteStoredPassphrase(keyPath);
        co_return;
    }
    const QPointer<MainWindow> self(this);
    const Result<bool> stored = co_await bridge::storePassphrase(keyPath, passphrase);
    if (self.isNull() || stored.ok) {
        co_return;
    }
    showToast(QStringLiteral("Impossibile salvare la passphrase nel keyring."), ToastKind::Error);
}

void MainWindow::connectSelected() {
    const qint64 id = m_sidebar->selectedConnectionId();
    if (id < 0) {
        showToast(QStringLiteral("Seleziona una connessione da aprire."), ToastKind::Error);
        return;
    }
    openConnection(id);
}

void MainWindow::disconnectCurrent() {
    const int index = m_tabs->currentIndex();
    if (index <= 0 || index >= m_tabs->count()) {
        return;
    }
    // Disconnect means end the session, including the SFTP tabs that share it;
    // closing a tab with its X only detaches the terminal and keeps SFTP alive.
    auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(index));
    if (terminal == nullptr) {
        closeTab(index);
        return;
    }
    const qint64 id = terminal->connectionId();
    endSessionDependents(terminal->sshHandle());
    ScampiSsh *parent = terminal->parentSession();
    m_tabs->removeTab(index);
    terminal->deleteLater();
    if (!hasConnectedSession(id)) {
        m_sidebar->setConnectionStatus(id, false);
    }
    closeUnusedSftpOwner(parent);
    refreshDashboardSessions();
}

void MainWindow::closeTab(const int index) {
    if (index <= 0 || index >= m_tabs->count()) {
        return;
    }
    QWidget *widget = m_tabs->widget(index);
    ScampiSsh *ownerSession = nullptr;
    qint64 closedConnection = -1;
    if (auto *terminal = qobject_cast<TerminalTab *>(widget)) {
        if (demoteTerminalToSftp(terminal)) {
            return;
        }
        closedConnection = terminal->connectionId();
        ownerSession = terminal->parentSession();
        endSessionDependents(terminal->sshHandle());
    } else if (const auto *browser = qobject_cast<ExplorerWidget *>(widget)) {
        ownerSession = browser->sshHandle();
    } else if (auto *rdp = qobject_cast<RDPWidget *>(widget)) {
        QObject::disconnect(rdp, nullptr, this, nullptr);
        rdp->disconnectSession();
        m_sidebar->setConnectionStatus(rdp->connectionId(), false);
    }
    m_tabs->removeTab(index);
    widget->deleteLater();
    if (closedConnection > 0 && !hasConnectedSession(closedConnection)) {
        m_sidebar->setConnectionStatus(closedConnection, false);
    }
    closeUnusedSftpOwner(ownerSession);
    refreshDashboardSessions();
}

void MainWindow::toggleSidebar(const bool visible) const { m_sidebar->setVisible(visible); }

QCoro::Task<> MainWindow::openRdpConnection(const qint64 id) {
    const ConnectionRecord *found = findConnection(id);
    if (found == nullptr || m_openingConnections.contains(id)) {
        co_return;
    }
    // Copied: a snapshot can land while the password prompt is open.
    const ConnectionRecord connection = *found;
    const BusyRow opening(this, m_openingConnections, id);
    const QPointer<MainWindow> self(this);
    const Result<QString> stored = co_await bridge::storedPassword(id);
    if (self.isNull()) {
        co_return;
    }
    if (!stored.ok) {
        showToast(QStringLiteral("Keyring: %1").arg(stored.error), ToastKind::Error);
    }
    QString password = stored.value;
    if (password.isEmpty()) {
        bool accepted = false;
        password =
            QInputDialog::getText(this, QStringLiteral("Password RDP"),
                                  QStringLiteral("Password per %1@%2:").arg(connection.username, connection.host),
                                  QLineEdit::Password, QString(), &accepted);
        if (self.isNull() || !accepted) {
            co_return;
        }
        if (!password.isEmpty()) {
            rememberPassword(id, password);
        }
    }
    ScampiRdp *rdp = startRdp(connection, password);
    if (rdp == nullptr) {
        QMessageBox::critical(this, QStringLiteral("RDP"),
                              QStringLiteral("Impossibile avviare il client RDP. Verifica che "
                                             "xfreerdp/wfreerdp o mstsc sia disponibile."));
        co_return;
    }
    auto *widget = new RDPWidget(connection, rdp, m_tabs);
    QString title = connection.name;
    for (const GroupRecord &group : std::as_const(m_snapshot.groups)) {
        if (group.id == connection.group) {
            title = QStringLiteral("%1 / %2").arg(group.name, connection.name);
            break;
        }
    }
    const int index = m_tabs->addTab(widget, QStringLiteral("[RDP] %1").arg(title));
    m_tabs->tabBar()->setTabData(index, true);
    m_tabs->tabBar()->update();
    m_tabs->setCurrentIndex(index);
    m_sidebar->setConnectionStatus(id, true);
    refreshDashboardSessions();
    connect(widget, &RDPWidget::sessionFailed, this, [this](const qint64 failedId, const QString &message) {
        recordLastError(failedId, message);
        // RDP already marked the row active; the failed attempt is fresher
        // than the last background round.
        markConnectionReachability(failedId, Reachability::Unreachable);
    });
    connect(widget, &RDPWidget::sessionEnded, this, [this, widget, id] {
        if (const int tabIndex = m_tabs->indexOf(widget); tabIndex >= 0) {
            m_tabs->removeTab(tabIndex);
        }
        m_sidebar->setConnectionStatus(id, false);
        refreshDashboardSessions();
        widget->deleteLater();
    });
    m_statusLabel->setText(QStringLiteral("RDP connesso a %1:%2").arg(connection.host).arg(connection.port));
}

QCoro::Task<> MainWindow::newConnection() {
    // Also reached from the sidebar and the dashboard: the action is the busy flag.
    if (!m_newConnectionAction->isEnabled()) {
        co_return;
    }
    const BusyAction busy(m_newConnectionAction);
    const std::optional<ConnectionForm> form =
        askConnection(this, m_snapshot, QJsonObject(), 0, QString(), StoredPassphrase());
    if (!form) {
        co_return;
    }
    const QPointer<MainWindow> self(this);
    Result<Mutation<qint64>> response = co_await bridge::saveConnection(form->data);
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    const qint64 id = response.value.result;
    if (!response.ok || id <= 0) {
        QMessageBox::critical(this, QStringLiteral("Errore"), QStringLiteral("Impossibile creare la connessione."));
        co_return;
    }
    const QString secretsError = co_await storeConnectionSecrets(id, *form);
    if (self.isNull()) {
        co_return;
    }
    if (!secretsError.isEmpty()) {
        showToast(secretsError, ToastKind::Error);
    }
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione creata."));
}

QCoro::Task<> MainWindow::editConnection(const qint64 id) {
    if (m_busyConnections.contains(id)) {
        co_return;
    }
    const BusyRow busy(this, m_busyConnections, id);
    // Connection, password and passphrase load together; the key path comes
    // from the shown snapshot and is re-read below in the rare case the stored
    // row says otherwise.
    const ConnectionRecord *known = findConnection(id);
    const QString knownKeyPath = known != nullptr ? known->keyPath : QString();
    const QPointer<MainWindow> self(this);
    std::optional<BusyCursor> loading(std::in_place);
    const QString status = m_statusLabel->text();
    m_statusLabel->setText(QStringLiteral("Caricamento connessione…"));
    BridgeRequest<QJsonObject> connectionRequest = bridge::getConnection(id);
    BridgeRequest<QString> passwordRequest = bridge::storedPassword(id);
    std::optional<BridgeRequest<StoredPassphrase>> passphraseRequest;
    if (!knownKeyPath.isEmpty()) {
        passphraseRequest.emplace(bridge::storedPassphrase(knownKeyPath));
    }
    const Result<QJsonObject> loaded = co_await connectionRequest;
    if (self.isNull()) {
        co_return;
    }
    const Result<QString> password = co_await passwordRequest;
    if (self.isNull()) {
        co_return;
    }
    // No key path: nothing stored to load.
    Result<StoredPassphrase> passphrase;
    passphrase.ok = true;
    if (passphraseRequest) {
        passphrase = co_await *passphraseRequest;
        if (self.isNull()) {
            co_return;
        }
    }
    const QString keyPath = loaded.value.value(QStringLiteral("key_path")).toString();
    if (loaded.ok && keyPath != knownKeyPath) {
        passphrase = Result<StoredPassphrase>();
        passphrase.ok = true;
        if (!keyPath.isEmpty()) {
            passphrase = co_await bridge::storedPassphrase(keyPath);
            if (self.isNull()) {
                co_return;
            }
        }
    }
    loading.reset();
    m_statusLabel->setText(status);
    if (!loaded.ok) {
        m_statusLabel->setText(QStringLiteral("Errore: %1").arg(loaded.error));
        co_return;
    }
    if (loaded.value.isEmpty()) {
        co_return;
    }
    // Opening the dialog without what is stored would let a save wipe it.
    if (!password.ok || !passphrase.ok) {
        QMessageBox::warning(
            this, QStringLiteral("Modifica connessione"),
            QStringLiteral("Impossibile leggere il keyring: %1").arg(password.ok ? passphrase.error : password.error));
        co_return;
    }
    const std::optional<ConnectionForm> form =
        askConnection(this, m_snapshot, loaded.value, id, password.value, passphrase.value);
    if (!form) {
        co_return;
    }
    Result<Mutation<qint64>> response = co_await bridge::saveConnection(form->data, id);
    if (self.isNull()) {
        co_return;
    }
    if (!response.ok) {
        QMessageBox::critical(this, QStringLiteral("Errore"), QStringLiteral("Impossibile aggiornare la connessione."));
        co_return;
    }
    applySnapshot(std::move(response.value.snapshot));
    const QString secretsError = co_await storeConnectionSecrets(id, *form);
    if (self.isNull()) {
        co_return;
    }
    if (!secretsError.isEmpty()) {
        showToast(secretsError, ToastKind::Error);
    }
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione aggiornata."));
}

QCoro::Task<> MainWindow::deleteConnection(const qint64 id) {
    const ConnectionRecord *connection = findConnection(id);
    if (connection == nullptr || m_busyConnections.contains(id)) {
        co_return;
    }
    // Copied: a snapshot can land while the question is open.
    const QString name = connection->name;
    const bool inBitwarden = !connection->bitwardenId.isEmpty();
    const BusyRow busy(this, m_busyConnections, id);
    if (m_settings.confirmDelete) {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            this, QStringLiteral("Elimina connessione"), QStringLiteral("Eliminare '%1'?").arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            co_return;
        }
    }
    closeTabsForConnection(id);
    const QPointer<MainWindow> self(this);
    if (inBitwarden) {
        const Result<bool> remote = co_await bridge::bitwardenDeleteConnection(id);
        if (self.isNull()) {
            co_return;
        }
        if (!remote.ok) {
            showToast(QStringLiteral("Bitwarden: %1").arg(remote.error), ToastKind::Error);
        }
    }
    Result<Mutation<bool>> response = co_await bridge::deleteConnection(id);
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    if (!response.ok || !response.value.result) {
        QMessageBox::critical(this, QStringLiteral("Errore"), QStringLiteral("Impossibile eliminare la connessione."));
        co_return;
    }
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione eliminata."));
    if (const Result<bool> forgotten = co_await bridge::storePassword(id, QString()); !forgotten.ok && !self.isNull()) {
        showToast(QStringLiteral("Impossibile rimuovere la password dal keyring."), ToastKind::Error);
    }
}

QCoro::Task<> MainWindow::duplicateConnection(const qint64 id) {
    if (m_busyConnections.contains(id)) {
        co_return;
    }
    const BusyRow busy(this, m_busyConnections, id);
    const QPointer<MainWindow> self(this);
    Result<Mutation<qint64>> response = co_await bridge::duplicateConnection(id);
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    if (!response.ok || response.value.result <= 0) {
        QMessageBox::critical(this, QStringLiteral("Errore"), QStringLiteral("Impossibile duplicare la connessione."));
        co_return;
    }
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione duplicata."));
}

QCoro::Task<> MainWindow::setConnectionPinned(const qint64 id, const bool pinned) {
    if (m_busyConnections.contains(id)) {
        co_return;
    }
    const BusyRow busy(this, m_busyConnections, id);
    const QPointer<MainWindow> self(this);
    Result<Mutation<bool>> response = co_await bridge::setConnectionPinned(id, pinned);
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    if (!response.ok || !response.value.result) {
        m_statusLabel->setText(QStringLiteral("Impossibile aggiornare i preferiti."));
        co_return;
    }
    syncBitwardenInBackground();
}

QCoro::Task<> MainWindow::moveConnectionToGroup(const qint64 id, const qint64 groupId) {
    if (m_busyConnections.contains(id)) {
        co_return;
    }
    const BusyRow busy(this, m_busyConnections, id);
    const QPointer<MainWindow> self(this);
    Result<Mutation<bool>> response = co_await bridge::setConnectionGroup(id, groupId);
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    if (!response.ok || !response.value.result) {
        m_statusLabel->setText(QStringLiteral("Impossibile spostare la connessione."));
        co_return;
    }
    syncBitwardenInBackground();
}

QCoro::Task<> MainWindow::newGroup() {
    // Also reached from the sidebar: the action is the busy flag.
    if (!m_newGroupAction->isEnabled()) {
        co_return;
    }
    const BusyAction busy(m_newGroupAction);
    bool accepted = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Nuovo gruppo"), QStringLiteral("Nome gruppo:"),
                                               QLineEdit::Normal, QString(), &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        co_return;
    }
    const QPointer<MainWindow> self(this);
    Result<Mutation<qint64>> response = co_await bridge::createGroup(name.trimmed());
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    if (!response.ok || response.value.result <= 0) {
        QMessageBox::critical(this, QStringLiteral("Errore"), QStringLiteral("Impossibile creare il gruppo."));
    }
}

QCoro::Task<> MainWindow::renameGroup(const qint64 id) {
    if (m_busyGroups.contains(id)) {
        co_return;
    }
    const BusyRow busy(this, m_busyGroups, id);
    QString current;
    for (const GroupRecord &group : std::as_const(m_snapshot.groups)) {
        if (group.id == id) {
            current = group.name;
            break;
        }
    }
    bool accepted = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Rinomina gruppo"), QStringLiteral("Nuovo nome:"),
                                               QLineEdit::Normal, current, &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        co_return;
    }
    const QPointer<MainWindow> self(this);
    Result<Mutation<bool>> response = co_await bridge::renameGroup(id, name.trimmed());
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    if (!response.ok || !response.value.result) {
        QMessageBox::critical(this, QStringLiteral("Errore"), QStringLiteral("Impossibile rinominare il gruppo."));
    }
}

QCoro::Task<> MainWindow::deleteGroup(const qint64 id) {
    if (m_busyGroups.contains(id)) {
        co_return;
    }
    const BusyRow busy(this, m_busyGroups, id);
    QString name = QString::number(id);
    for (const GroupRecord &group : std::as_const(m_snapshot.groups)) {
        if (group.id == id) {
            name = group.name;
            break;
        }
    }
    const QMessageBox::StandardButton answer =
        QMessageBox::question(this, QStringLiteral("Elimina gruppo"),
                              QStringLiteral("Eliminare il gruppo '%1'? Le connessioni resteranno senza "
                                             "gruppo.")
                                  .arg(name),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        co_return;
    }
    const QPointer<MainWindow> self(this);
    Result<Mutation<bool>> response = co_await bridge::deleteGroup(id);
    if (self.isNull()) {
        co_return;
    }
    if (response.ok) {
        applySnapshot(std::move(response.value.snapshot));
    }
    if (!response.ok || !response.value.result) {
        QMessageBox::critical(this, QStringLiteral("Errore"), QStringLiteral("Impossibile eliminare il gruppo."));
    }
}

QCoro::Task<> MainWindow::importJsonFile() {
    const BusyAction busy(m_importJsonAction);
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Importa connessioni"), QDir::homePath(),
                                                      QStringLiteral("JSON (*.json);;Tutti i file (*)"));
    if (path.isEmpty()) {
        co_return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, QStringLiteral("Importa"), QStringLiteral("Impossibile leggere %1.").arg(path));
        co_return;
    }
    const QString json = QString::fromUtf8(file.readAll());
    file.close();
    const QPointer<MainWindow> self(this);
    Result<Mutation<QJsonObject>> response = co_await bridge::importConnectionsJson(json);
    if (self.isNull()) {
        co_return;
    }
    if (!response.ok) {
        QMessageBox::warning(this, QStringLiteral("Importa"), response.error);
        co_return;
    }
    applySnapshot(std::move(response.value.snapshot));
    const QJsonObject &result = response.value.result;
    showToast(QStringLiteral("Importate %1 connessioni, %2 gruppi (%3 saltate).")
                  .arg(result.value(QStringLiteral("connections")).toInt())
                  .arg(result.value(QStringLiteral("groups")).toInt())
                  .arg(result.value(QStringLiteral("skipped")).toInt()));
}

QCoro::Task<> MainWindow::exportJsonFile() {
    const BusyAction busy(m_exportJsonAction);
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Esporta connessioni"),
                                                      QDir::home().filePath(QStringLiteral("scampi-export.json")),
                                                      QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) {
        co_return;
    }
    const QPointer<MainWindow> self(this);
    const Result<QString> response = co_await bridge::exportConnectionsJson();
    if (self.isNull()) {
        co_return;
    }
    if (!response.ok) {
        QMessageBox::warning(this, QStringLiteral("Esporta"), response.error);
        co_return;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, QStringLiteral("Esporta"), QStringLiteral("Impossibile scrivere %1.").arg(path));
        co_return;
    }
    file.write(response.value.toUtf8());
    showToast(QStringLiteral("Esportato in %1.").arg(path));
}

void MainWindow::showSftpTab(ScampiSsh *session, const QString &name, const TerminalTab *owner) {
    if (session == nullptr) {
        return;
    }
    ExplorerConnection connection;
    if (owner != nullptr) {
        connection.connection = owner->connectionRecord();
        connection.password = owner->password();
        connection.passphrase = owner->passphrase();
        connection.jump = owner->jumpHost();
    }
    const QString title = QStringLiteral("Explorer: %1").arg(name);
    auto *browser = new ExplorerWidget(session, title, m_tabs, connection);
    browser->applyPalette(m_palette);
    browser->setMirrorSearch(m_settings.sftpMirrorSearch);
    connect(browser, &ExplorerWidget::statusMessage, this, [this](const QString &message, const bool error) {
        showToast(message, error ? ToastKind::Error : ToastKind::Info);
    });
    connect(browser, &ExplorerWidget::remoteTerminalRequested, this,
            [this, browser](const QString &remotePath) { openRemoteTerminal(browser->sshHandle(), remotePath); });
    connect(browser, &ExplorerWidget::mirrorSearchChanged, this, [this, browser](const bool enabled) {
        m_settings.sftpMirrorSearch = enabled;
        persistSettings(QJsonObject{{QStringLiteral("sftp_mirror_search"), enabled}});
        // A setting, not per-tab state: keep every open browser in sync.
        for (int i = 1; i < m_tabs->count(); ++i) {
            if (auto *other = qobject_cast<ExplorerWidget *>(m_tabs->widget(i)); other != nullptr && other != browser) {
                other->setMirrorSearch(enabled);
            }
        }
    });
    const int index = m_tabs->addTab(browser, title);
    m_tabs->setCurrentIndex(index);
}

void MainWindow::openRemoteTerminal(ScampiSsh *session, const QString &remotePath) {
    // The owner is the connection's root shell: a visible terminal tab or the
    // hidden SFTP-only owner. The new shell reuses its authenticated session.
    const TerminalTab *owner = m_sftpOnlySessions.value(session, nullptr);
    for (int i = 1; owner == nullptr && i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
            terminal != nullptr && !terminal->isChildShell() && terminal->sshHandle() == session) {
            owner = terminal;
        }
    }
    const ConnectionRecord *connection =
        session != nullptr && owner != nullptr ? findConnection(owner->connectionId()) : nullptr;
    if (connection == nullptr) {
        showToast(QStringLiteral("Nessuna sessione SSH attiva per aprire il terminale."), ToastKind::Error);
        return;
    }
    auto *terminal = new TerminalTab(*connection, QString(), QString(), JumpHostRecord(), m_palette, m_tabs);
    attachChildTerminalHandlers(terminal, connection->id);
    addTerminalTab(terminal, *connection, remotePath);
    terminal->startShell(session, remotePath);
    m_statusLabel->setText(QStringLiteral("Apertura terminale su %1…").arg(connection->host));
}

bool MainWindow::hasConnectedSession(qint64 id) const {
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
            terminal != nullptr && terminal->connectionId() == id && terminal->isConnected()) {
            return true;
        }
    }
    return std::ranges::any_of(m_sftpOnlySessions, [id](const TerminalTab *terminal) {
        return terminal->connectionId() == id && terminal->isConnected();
    });
}

void MainWindow::closeSftpOnlySession(TerminalTab *terminal) {
    if (terminal == nullptr) {
        return;
    }
    const qint64 id = terminal->connectionId();
    const ScampiSsh *session = terminal->sshHandle();
    for (auto it = m_sftpConnecting.begin(); it != m_sftpConnecting.end();) {
        if (it.value() == terminal) {
            it = m_sftpConnecting.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_sftpOnlySessions.begin(); it != m_sftpOnlySessions.end();) {
        if (it.value() == terminal) {
            it = m_sftpOnlySessions.erase(it);
        } else {
            ++it;
        }
    }
    if (session != nullptr) {
        endSessionDependents(session);
    }
    terminal->deleteLater();
    if (!hasConnectedSession(id)) {
        m_sidebar->setConnectionStatus(id, false);
        refreshDashboardSessions();
    }
}

bool MainWindow::hasSessionDependents(const ScampiSsh *session) const {
    if (session == nullptr) {
        return false;
    }
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *browser = qobject_cast<ExplorerWidget *>(m_tabs->widget(i));
            browser != nullptr && browser->sshHandle() == session) {
            return true;
        }
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
            terminal != nullptr && terminal->parentSession() == session) {
            return true;
        }
    }
    return false;
}

void MainWindow::closeUnusedSftpOwner(ScampiSsh *session) {
    // A hidden owner ends with its last SFTP browser or child terminal.
    if (TerminalTab *owner = m_sftpOnlySessions.value(session, nullptr);
        owner != nullptr && !hasSessionDependents(session)) {
        closeSftpOnlySession(owner);
    }
}

bool MainWindow::demoteTerminalToSftp(TerminalTab *terminal) {
    ScampiSsh *session = terminal != nullptr ? terminal->sshHandle() : nullptr;
    // Child shells never become hidden owners: nothing can depend on them.
    if (session == nullptr || terminal->isChildShell() || !terminal->isConnected() || !hasSessionDependents(session)) {
        return false;
    }
    const int index = m_tabs->indexOf(terminal);
    if (index < 0) {
        return false;
    }
    // Closing the terminal tab must not kill the session its SFTP tabs and
    // child terminals use: keep it as a hidden owner until the last one closes.
    QObject::disconnect(terminal, nullptr, this, nullptr);
    m_tabs->removeTab(index);
    terminal->hide();
    m_sftpOnlySessions.insert(session, terminal);
    attachSftpSessionHandlers(terminal, terminal->connectionId(), QString(), false);
    refreshDashboardSessions();
    return true;
}

void MainWindow::attachSftpSessionHandlers(TerminalTab *terminal, qint64 id, const QString &name,
                                           bool openBrowserOnConnect) {
    connect(terminal, &TerminalTab::passphraseRequired, this,
            [this, terminal](qint64, const QString &keyPath, const bool jumpHost) {
                promptForPassphrase(terminal, keyPath, jumpHost);
            });
    connect(terminal, &TerminalTab::notification, this, [this](const QString &message, const bool error) {
        showToast(message, error ? ToastKind::Error : ToastKind::Info);
    });
    connect(terminal, &TerminalTab::connectionStateChanged, this,
            [this, id, name, terminal, openBrowserOnConnect](const bool connected) {
                if (!connected || terminal->sshHandle() == nullptr) {
                    return;
                }
                m_sftpConnecting.remove(id);
                for (auto it = m_sftpOnlySessions.begin(); it != m_sftpOnlySessions.end();) {
                    if (it.value() == terminal) {
                        it = m_sftpOnlySessions.erase(it);
                    } else {
                        ++it;
                    }
                }
                m_sftpOnlySessions.insert(terminal->sshHandle(), terminal);
                storeHostFingerprint(terminal->sshHandle(), id);
                recordLastError(id, QString());
                markConnectionReachability(id, Reachability::Reachable);
                m_sidebar->setConnectionStatus(id, true);
                if (openBrowserOnConnect) {
                    showSftpTab(terminal->sshHandle(), name, terminal);
                }
                syncDashboardReachability();
                refreshDashboardSessions();
            });
    connect(terminal, &TerminalTab::connectionFailed, this,
            [this, terminal](const qint64 failedId, const QString &message) {
                recordLastError(failedId, message);
                showToast(message, ToastKind::Error);
                closeSftpOnlySession(terminal);
            });
    connect(terminal, &TerminalTab::connectionUnreachable, this,
            [this](const qint64 failedId) { markConnectionReachability(failedId, Reachability::Unreachable); });
    connect(terminal, &TerminalTab::sessionEnded, this, [this, terminal](const QString &reason) {
        m_statusLabel->setText(reason);
        closeSftpOnlySession(terminal);
    });
}

QCoro::Task<> MainWindow::openSftp(const qint64 id) {
    const ConnectionRecord *found = findConnection(id);
    if (found == nullptr) {
        co_return;
    }
    // Copied: a snapshot can land while a credential prompt is open.
    const ConnectionRecord connection = *found;
    const QString name = connection.name;
    if (connection.connectionType.compare(QStringLiteral("rdp"), Qt::CaseInsensitive) == 0) {
        showToast(QStringLiteral("Explorer non è disponibile per le connessioni RDP."), ToastKind::Error);
        co_return;
    }

    // Reuse a root terminal that is already connected, as before; child shells
    // share their parent's connection, which owns the browser instead.
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i)); terminal != nullptr &&
            !terminal->isChildShell() && terminal->connectionId() == id && terminal->sshHandle() != nullptr &&
            terminal->isConnected()) {
            showSftpTab(terminal->sshHandle(), name, terminal);
            co_return;
        }
    }
    for (const TerminalTab *terminal : std::as_const(m_sftpOnlySessions)) {
        if (terminal->connectionId() == id && terminal->sshHandle() != nullptr && terminal->isConnected()) {
            showSftpTab(terminal->sshHandle(), name, terminal);
            co_return;
        }
    }
    if (m_sftpConnecting.contains(id) || m_openingConnections.contains(id)) {
        showToast(QStringLiteral("Connessione Explorer a '%1' in corso…").arg(name), ToastKind::Info);
        co_return;
    }

    const BusyRow opening(this, m_openingConnections, id);
    const QPointer<MainWindow> self(this);
    const std::optional<Credentials> credentials = co_await connectionCredentials(connection);
    if (self.isNull() || !credentials) {
        co_return;
    }

    // No terminal tab exists: a hidden TerminalTab owns the SSH session until
    // the last SFTP browser attached to it is closed.
    auto *terminal = new TerminalTab(connection, credentials->password, credentials->passphrase, credentials->jump,
                                     m_palette, m_tabs);
    terminal->setTmuxRequested(m_settings.sshTmux);
    m_sftpConnecting.insert(id, terminal);
    terminal->setTerminalOptions(terminalOptions(m_settings));
    attachSftpSessionHandlers(terminal, id, name, true);
    m_statusLabel->setText(QStringLiteral("Connessione Explorer a %1…").arg(connection.host));
    terminal->start();
}

void MainWindow::openBitwardenDialog() {
    BitwardenDialog dialog(m_settings, this);
    connect(&dialog, &BitwardenDialog::syncCompleted, this, &MainWindow::applySnapshot);
    connect(&dialog, &BitwardenDialog::syncFinished, this, [this](const bool ok, const QString &message) {
        showToast(message, ok ? ToastKind::Success : ToastKind::Error);
    });
    dialog.exec();
    m_settings.bitwardenCloud = dialog.cloud();
    m_settings.bitwardenUrl = dialog.serverUrl();
    m_settings.bitwardenEmail = dialog.email();
    persistSettings(QJsonObject{
        {QStringLiteral("bitwarden_cloud"), m_settings.bitwardenCloud},
        {QStringLiteral("bitwarden_url"), m_settings.bitwardenUrl},
        {QStringLiteral("bitwarden_email"), m_settings.bitwardenEmail},
    });
}

QCoro::Task<> MainWindow::syncBitwardenInBackground() {
    if (m_bitwardenSyncRunning) {
        m_bitwardenSyncPending = true;
        co_return;
    }
    m_bitwardenSyncRunning = true;
    const QPointer<MainWindow> self(this);
    do {
        m_bitwardenSyncPending = false;
        Result<Mutation<QJsonObject>> response = co_await bridge::bitwardenAutoSync();
        if (self.isNull()) {
            co_return;
        }
        if (!response.ok) {
            showToast(QStringLiteral("Bitwarden: %1").arg(response.error), ToastKind::Error);
            continue;
        }
        const QJsonObject &result = response.value.result;
        if (!result.value(QStringLiteral("synced")).toBool()) {
            continue;
        }
        const int pushed = result.value(QStringLiteral("pushed")).toInt();
        const int pulled = result.value(QStringLiteral("pulled")).toInt();
        const int conflicts = result.value(QStringLiteral("conflicts")).toInt();
        const QJsonArray errors = result.value(QStringLiteral("errors")).toArray();
        if (pushed > 0 || pulled > 0) {
            applySnapshot(std::move(response.value.snapshot));
        }
        if (!errors.isEmpty() || conflicts > 0) {
            showToast(QStringLiteral("Bitwarden: %1 inviati, %2 ricevuti, %3 conflitti, %4 errori.")
                          .arg(pushed)
                          .arg(pulled)
                          .arg(conflicts)
                          .arg(errors.size()),
                      ToastKind::Error);
        }
    } while (m_bitwardenSyncPending);
    m_bitwardenSyncRunning = false;
}

QCoro::Task<> MainWindow::importXpipe() {
    const BusyAction busy(m_importXpipeAction);
    QString storageDir;
    QString rdpClient;
    {
        // The dialog is a child of the window: never alive across a co_await.
        XpipeImportDialog dialog(this);
        if (dialog.exec() != QDialog::Accepted) {
            co_return;
        }
        storageDir = dialog.storageDir();
        rdpClient = dialog.rdpClient();
    }
    const QPointer<MainWindow> self(this);
    Result<Mutation<QJsonObject>> response = co_await bridge::importXpipeVault(storageDir, rdpClient);
    if (self.isNull()) {
        co_return;
    }
    if (!response.ok) {
        QMessageBox::warning(this, QStringLiteral("Importa da XPipe"), response.error);
        co_return;
    }
    applySnapshot(std::move(response.value.snapshot));
    const QJsonObject &result = response.value.result;
    QString message = QStringLiteral("XPipe: importate %1 connessioni, %2 gruppi "
                                     "(%3 già presenti, %4 voci non supportate).")
                          .arg(result.value(QStringLiteral("connections")).toInt())
                          .arg(result.value(QStringLiteral("groups")).toInt())
                          .arg(result.value(QStringLiteral("skipped")).toInt())
                          .arg(result.value(QStringLiteral("unsupported")).toInt());
    if (const int review = result.value(QStringLiteral("review")).toInt(); review > 0) {
        message += QStringLiteral(" %1 da verificare (icona ⚠ nell'elenco).").arg(review);
    }
    const int failed = result.value(QStringLiteral("credentials_failed")).toInt();
    if (failed > 0) {
        message += QStringLiteral(" %1 credenziali non salvate nel keyring.").arg(failed);
    }
    showToast(message, failed > 0 ? ToastKind::Error : ToastKind::Success);
}

QCoro::Task<> MainWindow::storeHostFingerprint(const ScampiSsh *session, const qint64 id) {
    if (session == nullptr) {
        co_return;
    }
    // The request reads the host key before returning: the session may close
    // while it runs.
    const QPointer<MainWindow> self(this);
    Result<Mutation<bool>> response = co_await bridge::recordHostFingerprint(session, id);
    if (self.isNull() || !response.ok || !response.value.result) {
        co_return;
    }
    applySnapshot(std::move(response.value.snapshot));
}

void MainWindow::persistSettings(const QJsonObject &patch) {
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        m_settingsPatch.insert(it.key(), it.value());
    }
    if (!m_settingsSaving) {
        flushSettings();
    }
}

QCoro::Task<> MainWindow::flushSettings() {
    m_settingsSaving = true;
    const QPointer<MainWindow> self(this);
    while (!m_settingsPatch.isEmpty()) {
        // The frame keeps its own reference: the request is awaited even if
        // the window is destroyed meanwhile.
        const std::shared_ptr<BridgeRequest<bool>> write =
            std::make_shared<BridgeRequest<bool>>(bridge::saveSettings(std::exchange(m_settingsPatch, QJsonObject())));
        m_settingsWrite = write;
        const Result<bool> saved = co_await *write;
        if (self.isNull()) {
            co_return;
        }
        m_settingsWrite.reset();
        if (!saved.ok) {
            showToast(QStringLiteral("Impossibile salvare le impostazioni: %1").arg(saved.error), ToastKind::Error);
        }
    }
    m_settingsSaving = false;
}

void MainWindow::openKeyManager() {
    KeyManagerDialog dialog(this);
    dialog.exec();
}

void MainWindow::openCommandPalette() {
    CommandPaletteDialog dialog(m_snapshot, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    if (const qint64 id = dialog.selectedConnectionId(); id > 0) {
        openConnection(id);
    }
}

QCoro::Task<> MainWindow::openAllReachable() {
    const QSet<qint64> online = m_sidebar->onlineConnectionIds();
    QVector<qint64> ids;
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        if (online.contains(connection.id)) {
            ids.append(connection.id);
        }
    }
    // One at a time: each may prompt for credentials.
    const QPointer<MainWindow> self(this);
    for (const qint64 id : std::as_const(ids)) {
        co_await openConnection(id, true);
        if (self.isNull()) {
            co_return;
        }
    }
    showToast(ids.isEmpty() ? QStringLiteral("Nessuna connessione raggiungibile.")
                            : QStringLiteral("Aperte %1 connessioni.").arg(ids.size()));
}

void MainWindow::showToast(const QString &message, const ToastKind kind) {
    Toast::showOn(this, message, kind, m_palette);
}

QCoro::Task<> MainWindow::dismissError(const qint64 id) {
    if (m_busyConnections.contains(id)) {
        co_return;
    }
    const BusyRow busy(this, m_busyConnections, id);
    const QPointer<MainWindow> self(this);
    const bool cleared = co_await recordLastError(id, QString());
    if (self.isNull()) {
        co_return;
    }
    if (!cleared) {
        showToast(QStringLiteral("Impossibile rimuovere l'errore."), ToastKind::Error);
    }
}

QCoro::Task<bool> MainWindow::recordLastError(const qint64 id, const QString message) {
    const QPointer<MainWindow> self(this);
    Result<Mutation<bool>> response = co_await bridge::setConnectionLastError(id, message);
    if (self.isNull() || !response.ok) {
        co_return false;
    }
    applySnapshot(std::move(response.value.snapshot));
    co_return response.value.result;
}

// Remmona `_on_tailscale_clicked` / `_on_tailscale_finished`.
QCoro::Task<> MainWindow::toggleTailscale() {
    if (m_tailscaleBusy || !m_network.tailscaleAvailable) {
        co_return;
    }
    if (m_network.tailscaleState == TailscaleState::NeedsLogin) {
        m_statusLabel->setText(QStringLiteral("Tailscale non è autenticato: esegui 'sudo tailscale up' da terminale."));
        co_return;
    }
    const bool up = m_network.tailscaleState != TailscaleState::Running;
    m_tailscaleBusy = true;
    m_statusLabel->setText(up ? QStringLiteral("Attivazione Tailscale...")
                              : QStringLiteral("Disattivazione Tailscale..."));
    updateTailscaleButton();
    const QPointer<MainWindow> self(this);
    const Result<TailscaleCommandResult> response = co_await setTailscale(up);
    if (self.isNull()) {
        co_return;
    }
    m_tailscaleBusy = false;
    const TailscaleCommandResult result =
        response.ok ? response.value : TailscaleCommandResult{.ok = false, .message = response.error};
    QString message;
    auto kind = ToastKind::Inactive;
    if (!result.ok) {
        message = QStringLiteral("Comando Tailscale fallito: %1").arg(result.message);
        kind = ToastKind::Error;
    } else if (up) {
        message = QStringLiteral("Tailscale attivato.");
        kind = ToastKind::Success;
    } else {
        message = QStringLiteral("Tailscale disattivato.");
    }
    m_statusLabel->setText(message);
    showToast(message, kind);
    refreshNetwork();
}

void MainWindow::openTunnelDialog() {
    QVector<TunnelTarget> targets;
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
            terminal != nullptr && terminal->isConnected() && terminal->sshHandle() != nullptr) {
            targets.append(TunnelTarget{.name = m_tabs->tabText(i), .session = terminal->sshHandle()});
        }
    }
    TunnelDialog dialog(targets, this);
    dialog.exec();
}

void MainWindow::endSessionDependents(const ScampiSsh *session) const {
    if (session == nullptr) {
        return;
    }
    for (int i = m_tabs->count() - 1; i >= 1; --i) {
        QWidget *widget = m_tabs->widget(i);
        if (auto *terminal = qobject_cast<TerminalTab *>(widget);
            terminal != nullptr && terminal->parentSession() == session) {
            // The child's shell ends with the connection; its tab stays like
            // any ended session, but must not keep the freed handle.
            terminal->detachParentSession();
        } else if (const auto *browser = qobject_cast<ExplorerWidget *>(widget);
                   browser != nullptr && browser->sshHandle() == session) {
            m_tabs->removeTab(i);
            delete browser;
        }
    }
}

void MainWindow::closeTabsForConnection(const qint64 id) {
    for (int i = m_tabs->count() - 1; i >= 1; --i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
            terminal != nullptr && terminal->connectionId() == id) {
            endSessionDependents(terminal->sshHandle());
            m_tabs->removeTab(i);
            delete terminal;
            continue;
        }
        if (auto *rdp = qobject_cast<RDPWidget *>(m_tabs->widget(i)); rdp != nullptr && rdp->connectionId() == id) {
            QObject::disconnect(rdp, nullptr, this, nullptr);
            rdp->disconnectSession();
            m_tabs->removeTab(i);
            delete rdp;
        }
    }
    QVector<TerminalTab *> hidden;
    for (TerminalTab *terminal : std::as_const(m_sftpConnecting)) {
        if (terminal->connectionId() == id) {
            hidden.append(terminal);
        }
    }
    for (TerminalTab *terminal : std::as_const(m_sftpOnlySessions)) {
        if (terminal->connectionId() == id && !hidden.contains(terminal)) {
            hidden.append(terminal);
        }
    }
    for (TerminalTab *terminal : hidden) {
        closeSftpOnlySession(terminal);
    }
}

int MainWindow::activeSessionCount() const {
    int count = 0;
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            // Child shells share their parent's connection: not a new session.
            if (terminal->isConnected() && !terminal->isChildShell()) {
                count++;
            }
        } else if (const auto *rdp = qobject_cast<RDPWidget *>(m_tabs->widget(i)); rdp != nullptr && rdp->isRunning()) {
            count++;
        }
    }
    for (const TerminalTab *terminal : m_sftpOnlySessions) {
        if (terminal->isConnected()) {
            count++;
        }
    }
    return count;
}

void MainWindow::saveLastSession() const {
    QVector<qint64> ids;
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
            terminal != nullptr && terminal->isConnected()) {
            ids.append(terminal->connectionId());
        }
    }
    // The window is closing and the process may exit right after: wait for
    // the write without spinning an event loop (no re-entrancy while tabs
    // are torn down). The runtime completes the future, so this cannot
    // deadlock on the GUI thread.
    bridge::saveLastSession(ids).waitForFinished();
}

QCoro::Task<> MainWindow::restoreLastSession() {
    const QPointer<MainWindow> self(this);
    if (!m_snapshotLoaded) {
        co_await loadSnapshot();
        if (self.isNull()) {
            co_return;
        }
    }
    const Result<QVector<qint64>> ids = co_await bridge::lastSession();
    if (self.isNull() || !ids.ok) {
        co_return;
    }
    for (const qint64 id : ids.value) {
        if (findConnection(id) != nullptr) {
            co_await openConnection(id, true);
            // A credential prompt runs a nested event loop: the window may be gone.
            if (self.isNull()) {
                co_return;
            }
        }
    }
}

const ConnectionRecord *MainWindow::findConnection(const qint64 id) const {
    for (const ConnectionRecord &connection : m_snapshot.connections) {
        if (connection.id == id) {
            return &connection;
        }
    }
    return nullptr;
}

void MainWindow::selectConnection(const qint64 id) {
    m_sidebar->selectConnection(id);
    updateStatusFor(id);
}

void MainWindow::updateStatusFor(const qint64 id) {
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        if (connection.id == id) {
            m_statusLabel->setText(QStringLiteral("%1@%2:%3 — %4")
                                       .arg(connection.username, connection.host)
                                       .arg(connection.port)
                                       .arg(connection.name));
            return;
        }
    }
}

void MainWindow::applyMenuIcons() const {
    for (auto it = m_menuIcons.cbegin(); it != m_menuIcons.cend(); ++it) {
        it.key()->setIcon(themedIcon(it.value(), m_palette.subtext0, 16));
    }
    if (m_themeButton != nullptr) {
        m_themeButton->setIcon(
            themedIcon(themeIsLight(m_theme) ? QStringLiteral("moon") : QStringLiteral("sun"), m_palette.subtext0, 16));
    }
}

void MainWindow::applyTheme() {
    m_palette = paletteForTheme(m_theme);
    setCrashReporterTheme(m_theme);
    qApp->setStyleSheet(themeStylesheet(m_palette));
    m_sidebar->applyPalette(m_palette);
    m_dashboard->applyPalette(m_palette);
    if (auto *bar = dynamic_cast<ScampiTabBar *>(m_tabs->tabBar())) {
        bar->setColors(m_palette);
    }
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (auto *tab = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            tab->applyPalette(m_palette);
        } else if (auto *browser = qobject_cast<ExplorerWidget *>(m_tabs->widget(i))) {
            browser->applyPalette(m_palette);
        }
    }
    applyMenuIcons();
    updateTailscaleButton();
}

void MainWindow::setThemeId(const UiTheme theme) {
    if (m_theme == theme) {
        return;
    }
    m_theme = theme;
    if (m_themeActions != nullptr) {
        for (const QList<QAction *> actions = m_themeActions->actions(); QAction *action : actions) {
            if (action->data().toString() == themeId(theme)) {
                action->setChecked(true);
                break;
            }
        }
    }
    applyTheme();
    persistSettings(QJsonObject{{QStringLiteral("theme"), themeId(theme)}});
}

void MainWindow::toggleLightDark() { setThemeId(themeIsLight(m_theme) ? UiTheme::Dark : UiTheme::Light); }

void MainWindow::applyTerminalColors() const {
    const TerminalOptions options = terminalOptions(m_settings);
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (const auto *tab = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            tab->setColorSource(options.colors, options.scheme);
        }
    }
}

void MainWindow::chooseTerminalScheme() {
    TerminalSchemeDialog dialog(m_palette, m_settings.terminalScheme, this);
    if (dialog.exec() != QDialog::Accepted) {
        syncColorActions();
        return;
    }
    const QString name = dialog.selectedScheme();
    if (name.isEmpty()) {
        syncColorActions();
        return;
    }
    m_settings.terminalColors = QStringLiteral("scheme");
    m_settings.terminalScheme = name;
    persistSettings(QJsonObject{
        {QStringLiteral("terminal_colors"), m_settings.terminalColors},
        {QStringLiteral("terminal_scheme"), m_settings.terminalScheme},
    });
    applyTerminalColors();
    syncColorActions();
    showToast(QStringLiteral("Schema terminale: %1").arg(name));
}

void MainWindow::syncColorActions() const {
    const bool scheme = m_settings.terminalColors.compare(QStringLiteral("scheme"), Qt::CaseInsensitive) == 0;
    const bool theme = m_settings.terminalColors.compare(QStringLiteral("theme"), Qt::CaseInsensitive) == 0;
    if (m_standardColorsAction != nullptr) {
        m_standardColorsAction->setChecked(!scheme && !theme);
    }
    if (m_themeColorsAction != nullptr) {
        m_themeColorsAction->setChecked(theme);
    }
    if (m_schemeColorsAction != nullptr) {
        m_schemeColorsAction->setChecked(scheme);
        m_schemeColorsAction->setText(m_settings.terminalScheme.isEmpty()
                                          ? QStringLiteral("Schema colori…")
                                          : QStringLiteral("Schema: %1…").arg(m_settings.terminalScheme));
    }
}

void MainWindow::chooseTerminalFont() {
    bool accepted = false;
    const QFont chosen = QFontDialog::getFont(&accepted, terminalOptions(m_settings).font, this,
                                              QStringLiteral("Carattere del terminale"), QFontDialog::MonospacedFonts);
    if (!accepted) {
        return;
    }
    m_settings.terminalFont = chosen.family();
    m_settings.terminalFontSize = chosen.pointSize() > 0 ? chosen.pointSize() : 11;
    persistSettings(QJsonObject{
        {QStringLiteral("terminal_font"), m_settings.terminalFont},
        {QStringLiteral("terminal_font_size"), m_settings.terminalFontSize},
    });
    const QFont font = terminalOptions(m_settings).font;
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (const auto *tab = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            tab->setTerminalFont(font);
        }
    }
    showToast(QStringLiteral("Carattere terminale: %1 %2pt").arg(font.family()).arg(font.pointSize()));
}

void MainWindow::pollReachability() {
    const QVector<ReachabilityEvent> events = ::pollReachability(m_reachability);
    m_sidebar->setReachability(events);
    for (const ReachabilityEvent &event : events) {
        m_pendingReachability.remove(event.id);
    }
    // Also on empty polls: session changes reach the dashboard through here too.
    syncDashboardReachability();
    if (m_pendingReachability.isEmpty()) {
        m_dashboard->setChecking(false);
    }
}

void MainWindow::syncDashboardReachability() const {
    m_dashboard->setReachability(m_sidebar->onlineConnectionIds(), m_sidebar->unverifiedConnectionIds(),
                                 m_sidebar->mismatchConnectionIds());
}

void MainWindow::markConnectionReachability(const qint64 id, const Reachability status) {
    if (status == Reachability::Unreachable && !hasConnectedSession(id)) {
        // A tab closed while connected used to leave this flag behind. It
        // overrides reachability in the badge and in the dashboard, so the
        // failed attempt must drop it before the red update.
        m_sidebar->setConnectionStatus(id, false);
    }
    m_sidebar->setReachability({ReachabilityEvent{.id = id, .status = status}});
    syncDashboardReachability();
}

void MainWindow::refreshReachability() {
    m_pendingReachability.clear();
    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        m_pendingReachability.insert(connection.id);
    }
    m_dashboard->setChecking(!m_pendingReachability.isEmpty());
    updateReachability(m_reachability, m_snapshot.connections);
}

QCoro::Task<> MainWindow::refreshNetwork() {
    if (m_networkFetching) {
        m_networkRefreshQueued = true;
        co_return;
    }
    m_networkFetching = true;
    const QPointer<MainWindow> self(this);
    do {
        m_networkRefreshQueued = false;
        NetworkInfoRecord info = co_await networkInfo();
        if (self.isNull()) {
            co_return;
        }
        applyNetworkInfo(info);
    } while (m_networkRefreshQueued);
    m_networkFetching = false;
}

void MainWindow::applyNetworkInfo(const NetworkInfoRecord &info) {
    const NetworkInfoRecord previous = m_network;
    const bool initialized = m_networkInitialized;
    m_network = info;
    m_networkInitialized = true;
    m_dashboard->setNetworkInfo(m_network);
    const bool changed = previous.detailed != m_network.detailed || previous.hasLan != m_network.hasLan ||
        previous.lanName != m_network.lanName || previous.lanIp != m_network.lanIp ||
        previous.hasVpn != m_network.hasVpn || previous.vpnName != m_network.vpnName ||
        previous.vpnIp != m_network.vpnIp;
    if (changed && (previous.hasLan || previous.hasVpn)) {
        showToast(m_network.hasLan ? QStringLiteral("Rete: %1 · %2").arg(m_network.lanName, m_network.lanIp)
                                   : QStringLiteral("Rete assente"));
    }
    updateTailscaleButton();
    // The first result lands after loadSnapshot() already queued a round.
    if (changed && initialized) {
        refreshReachability();
    }
}

// Remmona `_style_tailscale_btn`: fixed "● tailscale" label, color and tooltip
// by state, yellow while an up/down command runs; surface0 fill, surface1
// border, hover surface1, pressed surface2. Shaped as a full pill (radius =
// half of the 22 px height) as requested, instead of Remmona's 6 px corners.
void MainWindow::updateTailscaleButton() {
    if (m_tailscaleButton == nullptr) {
        return;
    }
    QWidget *corner = m_tailscaleButton->parentWidget();
    if (!m_network.tailscaleAvailable) {
        corner->hide();
        return;
    }
    const TailscaleState state = m_network.tailscaleState;
    QString color = m_palette.overlay0;
    if (m_tailscaleBusy) {
        color = m_palette.yellow;
    } else {
        switch (state) {
        case TailscaleState::Running:
            color = m_palette.green;
            break;
        case TailscaleState::NeedsLogin:
            color = m_palette.yellow;
            break;
        case TailscaleState::Stopped:
        case TailscaleState::Unknown:
            break;
        }
    }
    m_tailscaleButton->setStyleSheet(
        QStringLiteral("QPushButton#tailscaleMenuButton { color: %1; "
                       "background-color: %2; border: 1px solid %3; "
                       "border-radius: 11px; padding: 0px 12px; font-size: 13px; } "
                       "QPushButton#tailscaleMenuButton:hover { background-color: %4; } "
                       "QPushButton#tailscaleMenuButton:pressed { background-color: %5; }")
            .arg(color, m_palette.surface0, m_palette.surface1, m_palette.surface1, m_palette.surface2));
    m_tailscaleButton->setToolTip(tailscaleTooltip(state));
    // Fixed width from the label at the stylesheet's 13 px: re-polishing on a
    // theme switch otherwise lets the size hint change while the menu bar keeps
    // the corner's old geometry, clipping the dot and the text.
    m_tailscaleButton->ensurePolished();
    QFont font = m_tailscaleButton->font();
    font.setPixelSize(13);
    const int width = QFontMetrics(font).horizontalAdvance(m_tailscaleButton->text()) + (2 * 12) /* padding */ +
        2 /* border */ + 8 /* slack */;
    m_tailscaleButton->setFixedSize(width, 22);
    const QMargins margins = corner->layout()->contentsMargins();
    corner->setFixedSize(width + margins.left() + margins.right(), 22 + margins.top() + margins.bottom());
    corner->show();
}

void MainWindow::refreshDashboardSessions() const {
    QVector<SessionInfo> sessions;
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            if (terminal->isConnected() && !terminal->isChildShell()) {
                sessions.append(SessionInfo{
                    .connectionId = terminal->connectionId(),
                    .startedAt = terminal->sessionStartedAt(),
                    .tmux = terminal->usesTmux(),
                });
            }
        } else if (const auto *rdp = qobject_cast<RDPWidget *>(m_tabs->widget(i)); rdp != nullptr && rdp->isRunning()) {
            sessions.append(
                SessionInfo{.connectionId = rdp->connectionId(), .startedAt = rdp->sessionStartedAt(), .tmux = false});
        }
    }
    m_dashboard->setSessions(sessions);
    updateSessionStatus();
}

void MainWindow::updateSessionStatus() const {
    int ssh = 0;
    int rdp = 0;
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            if (terminal->isConnected() && !terminal->isChildShell()) {
                ++ssh;
            }
        } else if (const auto *widget = qobject_cast<RDPWidget *>(m_tabs->widget(i));
                   widget != nullptr && widget->isRunning()) {
            ++rdp;
        }
    }
    QStringList parts;
    if (ssh > 0) {
        parts.append(QStringLiteral("%1 SSH").arg(ssh));
    }
    if (rdp > 0) {
        parts.append(QStringLiteral("%1 RDP").arg(rdp));
    }
    if (m_sessionLabel != nullptr) {
        m_sessionLabel->setText(parts.join(QStringLiteral(" · ")));
    }
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (const int active = activeSessionCount(); active > 0) {
        const QMessageBox::StandardButton answer =
            QMessageBox::question(this, QStringLiteral("Sessioni attive"),
                                  QStringLiteral("%1 %2 %3.\n"
                                                 "Chiudere e disconnettere tutto?")
                                      .arg(active > 1 ? "Ci sono" : "C\'e")
                                      .arg(active)
                                      .arg(active > 1 ? "sessioni attive" : "sessione attiva"),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            event->ignore();
            return;
        }
    }

    saveLastSession();
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (const auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            endSessionDependents(terminal->sshHandle());
        }
    }
    m_sftpConnecting.clear();
    m_sftpOnlySessions.clear();
    for (int i = m_tabs->count() - 1; i >= 1; --i) {
        const QWidget *widget = m_tabs->widget(i);
        m_tabs->removeTab(i);
        delete widget;
    }

    // Last write before exit: the one in flight lands first (in order), then
    // the queued patches plus the window geometry. Both are waited for
    // without an event loop, like saveLastSession.
    if (m_settingsWrite) {
        m_settingsWrite->waitForFinished();
    }
    QJsonObject patch = std::exchange(m_settingsPatch, QJsonObject());
    patch.insert(QStringLiteral("window_width"), width());
    patch.insert(QStringLiteral("window_height"), height());
    QJsonArray splitterSizes;
    for (const QList<int> sizes = m_splitter->sizes(); const int size : sizes) {
        splitterSizes.append(size);
    }
    patch.insert(QStringLiteral("splitter_sizes"), splitterSizes);
    bridge::saveSettings(patch).waitForFinished();
    if (m_networkMonitor != nullptr) {
        m_networkMonitor->terminate();
        m_networkMonitor->waitForFinished(500);
    }
    if (m_network.tailscaleState == TailscaleState::Running) {
        tailscaleDownSync();
    }
    QMainWindow::closeEvent(event);
}
