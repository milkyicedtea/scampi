#include "main_window.h"

#include "connection_list.h"
#include "connection_dialog.h"
#include "command_palette.h"
#include "bitwarden_dialog.h"
#include "crash_reporter.h"
#include "dashboard.h"
#include "key_manager_dialog.h"
#include "passphrase_dialog.h"
#include "rdp_widget.h"
#include "sftp_browser.h"
#include "terminal_scheme_dialog.h"
#include "terminal_schemes.h"
#include "terminal_tab.h"
#include "tunnel_dialog.h"
#include "xpipe_import_dialog.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFontDialog>
#include <QFutureWatcher>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProcess>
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
#include <QtConcurrent/QtConcurrentRun>

#include <exception>

namespace {

class ScampiTabBar : public QTabBar {
public:
    explicit ScampiTabBar(QWidget *parent = nullptr) : QTabBar(parent) {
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
    QSize tabSizeHint(int index) const override {
        QSize size = QTabBar::tabSizeHint(index);
        const QFontMetrics metrics(font());
        const int text = metrics.horizontalAdvance(tabText(index)) + 28;
        size.setWidth(std::clamp(text + 12 + (index > 0 ? 22 : 8), 120, 280));
        return size;
    }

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
                painter.fillRect(QRect(tab.left() + 1, tab.bottom() - 2,
                                       tab.width() - 2, 2),
                                 QColor(m_palette.blue));
            }

            int textLeft = tab.left() + 10;
            if (tabData(index).toBool()) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(m_palette.green));
                painter.drawEllipse(QRectF(textLeft, tab.center().y() - 3.0,
                                           6.0, 6.0));
                textLeft += 12;
            }

            const int closeLeft = index > 0 ? closeRect(index).left() : tab.right();
            const QRect textRect(textLeft, tab.top(),
                                 std::max(0, closeLeft - textLeft - 6),
                                 tab.height());
            painter.setPen(QColor(selected ? m_palette.text : m_palette.subtext0));
            painter.setFont(font());
            const QString label = fontMetrics().elidedText(
                tabText(index), Qt::ElideRight, textRect.width());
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
                const QColor color = index == m_hoverClose
                                         ? QColor(m_palette.red)
                                         : QColor(m_palette.overlay0);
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
        const int close = tab > 0 && closeRect(tab).contains(event->position().toPoint())
                              ? tab
                              : -1;
        if (tab != m_hoverTab || close != m_hoverClose) {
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
        if (event->button() == Qt::LeftButton ||
            event->button() == Qt::MiddleButton) {
            const int tab = tabAt(event->position().toPoint());
            if (tab > 0 && closeRect(tab).contains(event->position().toPoint())) {
                emit tabCloseRequested(tab);
                event->accept();
                return;
            }
        }
        QTabBar::mousePressEvent(event);
    }

private:
    QRect closeRect(int index) const {
        const QRect tab = tabRect(index);
        return QRect(tab.right() - 19, tab.center().y() - 7, 14, 14);
    }

    Palette m_palette;
    int m_hoverTab = -1;
    int m_hoverClose = -1;
};

class ScampiTabWidget : public QTabWidget {
public:
    explicit ScampiTabWidget(QWidget *parent = nullptr) : QTabWidget(parent) {
        setTabBar(new ScampiTabBar(this));
    }
};

TerminalOptions terminalOptions(const SettingsRecord &settings) {
    TerminalOptions options;
    options.font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (!settings.terminalFont.isEmpty()) {
        options.font.setFamily(settings.terminalFont);
    }
    options.font.setPointSize(settings.terminalFontSize > 0
                                  ? settings.terminalFontSize
                                  : 11);
    options.font.setStyleHint(QFont::Monospace);
    if (settings.terminalColors.compare(QStringLiteral("theme"),
                                        Qt::CaseInsensitive) == 0) {
        options.colors = TerminalColorSource::Theme;
    } else if (settings.terminalColors.compare(QStringLiteral("scheme"),
                                               Qt::CaseInsensitive) == 0 &&
               findTerminalScheme(settings.terminalScheme) != nullptr) {
        options.colors = TerminalColorSource::Scheme;
        options.scheme = settings.terminalScheme;
    } else {
        options.colors = TerminalColorSource::Standard;
    }
    return options;
}

} // namespace

MainWindow::MainWindow(const QString &databasePath, QWidget *parent)
    : QMainWindow(parent),
      m_databasePath(databasePath),
      m_palette(mochaPalette()) {
    m_settings = loadSettings();
    m_theme = themeFromId(m_settings.theme);
    setWindowTitle(QStringLiteral("Scampi"));
    setMinimumSize(900, 600);
    resize(m_settings.windowWidth, m_settings.windowHeight);
    setupUi();
    setupMenus();
    setupStatusBar();
    applyTheme();
    m_reachability = newReachability();
    m_reachabilityTimer = new QTimer(this);
    m_reachabilityTimer->setInterval(1000);
    connect(m_reachabilityTimer, &QTimer::timeout, this,
            &MainWindow::pollReachability);
    m_reachabilityTimer->start();
    m_networkTimer = new QTimer(this);
    m_networkTimer->setInterval(10000);
    connect(m_networkTimer, &QTimer::timeout, this,
            &MainWindow::refreshNetwork);
    m_networkTimer->start();
#ifdef Q_OS_LINUX
    m_networkDebounce = new QTimer(this);
    m_networkDebounce->setSingleShot(true);
    m_networkDebounce->setInterval(250);
    connect(m_networkDebounce, &QTimer::timeout, this,
            &MainWindow::refreshNetwork);
    m_networkMonitor = new QProcess(this);
    connect(m_networkMonitor, &QProcess::readyReadStandardOutput, this,
            [this]() { m_networkDebounce->start(); });
    m_networkMonitor->start(QStringLiteral("ip"),
                            {QStringLiteral("monitor"), QStringLiteral("link"),
                             QStringLiteral("route"), QStringLiteral("address")});
#endif
    m_sessionTimer = new QTimer(this);
    m_sessionTimer->setInterval(1000);
    connect(m_sessionTimer, &QTimer::timeout, this,
            &MainWindow::refreshDashboardSessions);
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
    splitter->addWidget(m_sidebar);

    m_tabs = new ScampiTabWidget(splitter);
    m_tabs->setMovable(true);
    m_tabs->setTabsClosable(false);
    m_dashboard = new DashboardWidget(m_tabs);
    m_tabs->addTab(m_dashboard, QStringLiteral("Dashboard"));
    m_tabs->tabBar()->setTabData(0, false);
    splitter->addWidget(m_tabs);
    QList<int> splitterSizes;
    for (int size : m_settings.splitterSizes) {
        splitterSizes.append(size);
    }
    splitter->setSizes(splitterSizes);

    layout->addWidget(splitter);

    connect(m_sidebar, &ConnectionListWidget::connectionSelected, this,
            &MainWindow::selectConnection);
    connect(m_sidebar, &ConnectionListWidget::connectionActivated, this,
            [this](qint64 id) { openConnection(id); });
    connect(m_sidebar, &ConnectionListWidget::sftpRequested, this,
            &MainWindow::openSftp);
    connect(m_dashboard, &DashboardWidget::connectionActivated, this,
            [this](qint64 id) { openConnection(id); });
    connect(m_sidebar, &ConnectionListWidget::newConnectionRequested, this,
            &MainWindow::newConnection);
    connect(m_sidebar, &ConnectionListWidget::newGroupRequested, this,
            &MainWindow::newGroup);
    connect(m_sidebar, &ConnectionListWidget::editRequested, this,
            &MainWindow::editConnection);
    connect(m_sidebar, &ConnectionListWidget::deleteRequested, this,
            &MainWindow::deleteConnection);
    connect(m_sidebar, &ConnectionListWidget::duplicateRequested, this,
            &MainWindow::duplicateConnection);
    connect(m_sidebar, &ConnectionListWidget::pinToggled, this,
            &MainWindow::setConnectionPinned);
    connect(m_sidebar, &ConnectionListWidget::moveToGroupRequested, this,
            &MainWindow::moveConnectionToGroup);
    connect(m_sidebar, &ConnectionListWidget::renameGroupRequested, this,
            &MainWindow::renameGroup);
    connect(m_sidebar, &ConnectionListWidget::deleteGroupRequested, this,
            &MainWindow::deleteGroup);
    connect(m_sidebar, &ConnectionListWidget::openAllRequested, this,
            &MainWindow::openAllReachable);
    connect(m_sidebar, &ConnectionListWidget::groupCollapsedChanged, this,
            [this](qint64 id, bool collapsed) {
                m_settings.collapsedGroups.removeAll(id);
                if (collapsed) {
                    m_settings.collapsedGroups.append(id);
                }
                QJsonArray collapsedGroups;
                for (qint64 group : m_settings.collapsedGroups) {
                    collapsedGroups.append(static_cast<double>(group));
                }
                saveSettings(QJsonObject{
                    {QStringLiteral("sidebar_collapsed_groups"), collapsedGroups}});
            });
    connect(m_dashboard, &DashboardWidget::dismissErrorRequested, this,
            &MainWindow::dismissError);
    connect(m_dashboard, &DashboardWidget::tailscaleToggleRequested, this,
            &MainWindow::toggleTailscale);
    connect(m_dashboard, &DashboardWidget::newConnectionRequested, this,
            &MainWindow::newConnection);
    connect(m_dashboard, &DashboardWidget::shortcutsRequested, this, [this]() {
        QMessageBox::information(
            this, QStringLiteral("Scorciatoie"),
            QStringLiteral("Ctrl+K — Cerca connessioni\n"
                           "Ctrl+Return — Connetti\n"
                           "Ctrl+D — Disconnetti\n"
                           "Ctrl+F — Browser SFTP\n"
                           "Ctrl+B — Barra laterale\n"
                           "Ctrl+N — Nuova connessione\n"
                           "Ctrl+Shift+N — Nuovo gruppo\n"
                           "F5 — Aggiorna\n"
                           "Ctrl+Shift+T — Nuovo tunnel\n"
                           "Ctrl+Shift+B — Sincronizza Bitwarden"));
    });
    connect(m_dashboard, &DashboardWidget::refreshRequested, this, [this]() {
        refreshNetwork();
        loadSnapshot();
    });
    connect(m_tabs->tabBar(), &QTabBar::tabCloseRequested, this,
            &MainWindow::closeTab);
}

void MainWindow::setupMenus() {
    QMenu *fileMenu = menuBar()->addMenu(QStringLiteral("&File"));
    QAction *newConnection = fileMenu->addAction(QStringLiteral("&Nuova connessione"));
    newConnection->setShortcut(QKeySequence::New);
    connect(newConnection, &QAction::triggered, this, &MainWindow::newConnection);
    QAction *newGroup = fileMenu->addAction(QStringLiteral("Nuovo &gruppo"));
    newGroup->setShortcut(QStringLiteral("Ctrl+Shift+N"));
    connect(newGroup, &QAction::triggered, this, &MainWindow::newGroup);
    fileMenu->addSeparator();
    QAction *refresh = fileMenu->addAction(QStringLiteral("&Aggiorna"));
    refresh->setShortcut(QKeySequence::Refresh);
    connect(refresh, &QAction::triggered, this, &MainWindow::loadSnapshot);
    fileMenu->addSeparator();
    QAction *importJson = fileMenu->addAction(QStringLiteral("&Importa JSON…"));
    connect(importJson, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("Importa connessioni"),
            QDir::homePath(), QStringLiteral("JSON (*.json);;Tutti i file (*)"));
        if (path.isEmpty()) {
            return;
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            QMessageBox::warning(this, QStringLiteral("Importa"),
                                 QStringLiteral("Impossibile leggere %1.").arg(path));
            return;
        }
        try {
            QString error;
            const QJsonObject result =
                importConnectionsJson(QString::fromUtf8(file.readAll()), &error);
            if (!error.isEmpty()) {
                QMessageBox::warning(this, QStringLiteral("Importa"), error);
                return;
            }
            loadSnapshot();
            showToast(QStringLiteral("Importate %1 connessioni, %2 gruppi (%3 saltate).")
                          .arg(result.value(QStringLiteral("connections")).toInt())
                          .arg(result.value(QStringLiteral("groups")).toInt())
                          .arg(result.value(QStringLiteral("skipped")).toInt()));
        } catch (const std::exception &error) {
            QMessageBox::warning(this, QStringLiteral("Importa"),
                                 QString::fromUtf8(error.what()));
        }
    });
    QAction *importXpipe = fileMenu->addAction(QStringLiteral("Importa da &XPipe…"));
    connect(importXpipe, &QAction::triggered, this, [this]() {
        XpipeImportDialog dialog(this);
        if (dialog.exec() != QDialog::Accepted) {
            return;
        }
        QString error;
        const QJsonObject result =
            importXpipeVault(dialog.storageDir(), dialog.rdpClient(), &error);
        if (!error.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("Importa da XPipe"), error);
            return;
        }
        loadSnapshot();
        QString message =
            QStringLiteral("XPipe: importate %1 connessioni, %2 gruppi "
                           "(%3 già presenti, %4 voci non supportate).")
                .arg(result.value(QStringLiteral("connections")).toInt())
                .arg(result.value(QStringLiteral("groups")).toInt())
                .arg(result.value(QStringLiteral("skipped")).toInt())
                .arg(result.value(QStringLiteral("unsupported")).toInt());
        const int review = result.value(QStringLiteral("review")).toInt();
        if (review > 0) {
            message += QStringLiteral(" %1 da verificare (icona ⚠ nell'elenco).").arg(review);
        }
        const int failed = result.value(QStringLiteral("credentials_failed")).toInt();
        if (failed > 0) {
            message +=
                QStringLiteral(" %1 credenziali non salvate nel keyring.").arg(failed);
        }
        showToast(message, failed > 0 ? ToastKind::Error : ToastKind::Success);
    });
    QAction *exportJson = fileMenu->addAction(QStringLiteral("&Esporta JSON…"));
    connect(exportJson, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("Esporta connessioni"),
            QDir::home().filePath(QStringLiteral("scampi-export.json")),
            QStringLiteral("JSON (*.json)"));
        if (path.isEmpty()) {
            return;
        }
        try {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                QMessageBox::warning(
                    this, QStringLiteral("Esporta"),
                    QStringLiteral("Impossibile scrivere %1.").arg(path));
                return;
            }
            file.write(exportConnectionsJson().toUtf8());
            showToast(QStringLiteral("Esportato in %1.").arg(path));
        } catch (const std::exception &error) {
            QMessageBox::warning(this, QStringLiteral("Esporta"),
                                 QString::fromUtf8(error.what()));
        }
    });
    fileMenu->addSeparator();
    QAction *quit = fileMenu->addAction(QStringLiteral("&Esci"));
    quit->setShortcut(QKeySequence::Quit);
    connect(quit, &QAction::triggered, this, &MainWindow::close);

    QMenu *connectionMenu = menuBar()->addMenu(QStringLiteral("&Connessioni"));
    QAction *search = connectionMenu->addAction(QStringLiteral("&Cerca"));
    search->setShortcut(QStringLiteral("Ctrl+Shift+F"));
    connect(search, &QAction::triggered, m_sidebar,
            &ConnectionListWidget::focusSearch);
    QAction *palette = connectionMenu->addAction(QStringLiteral("Comando rapido"));
    palette->setShortcut(QStringLiteral("Ctrl+K"));
    palette->setShortcutContext(Qt::ApplicationShortcut);
    connect(palette, &QAction::triggered, this, &MainWindow::openCommandPalette);
    QAction *connectAction = connectionMenu->addAction(QStringLiteral("&Connetti"));
    connectAction->setShortcut(QStringLiteral("Ctrl+Return"));
    connect(connectAction, &QAction::triggered, this,
            &MainWindow::connectSelected);
    QAction *disconnectAction =
        connectionMenu->addAction(QStringLiteral("&Disconnetti"));
    disconnectAction->setShortcut(QStringLiteral("Ctrl+D"));
    connect(disconnectAction, &QAction::triggered, this,
            &MainWindow::disconnectCurrent);
    connectionMenu->addSeparator();
    QAction *sftp = connectionMenu->addAction(QStringLiteral("Apri browser &SFTP"));
    sftp->setShortcut(QStringLiteral("Ctrl+F"));
    connect(sftp, &QAction::triggered, this, [this]() {
        const qint64 id = m_sidebar->selectedConnectionId();
        if (id < 0) {
            showToast(QStringLiteral("Seleziona una connessione per aprire SFTP."),
                      ToastKind::Error);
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
    QAction *openAll =
        connectionMenu->addAction(QStringLiteral("Apri tutte le raggiungibili"));
    connect(openAll, &QAction::triggered, this, &MainWindow::openAllReachable);

    QMenu *syncMenu = menuBar()->addMenu(QStringLiteral("&Sincronizzazione"));
    QAction *bitwarden = syncMenu->addAction(QStringLiteral("Sincronizza &Bitwarden…"));
    connect(bitwarden, &QAction::triggered, this,
            &MainWindow::openBitwardenDialog);

    QMenu *viewMenu = menuBar()->addMenu(QStringLiteral("&Vista"));
    QMenu *themeMenu = viewMenu->addMenu(QStringLiteral("&Tema"));
    m_themeActions = new QActionGroup(this);
    const struct {
        UiTheme theme;
        QString label;
    } themeChoices[] = {
        {UiTheme::Dark, QStringLiteral("Scuro")},
        {UiTheme::Light, QStringLiteral("Chiaro")},
        {UiTheme::CatppuccinMocha, QStringLiteral("Catppuccin Mocha")},
        {UiTheme::CatppuccinLatte, QStringLiteral("Catppuccin Latte")},
    };
    for (const auto &choice : themeChoices) {
        QAction *action = themeMenu->addAction(choice.label);
        action->setCheckable(true);
        action->setActionGroup(m_themeActions);
        action->setData(themeId(choice.theme));
        action->setChecked(choice.theme == m_theme);
        connect(action, &QAction::triggered, this,
                [this, theme = choice.theme]() { setThemeId(theme); });
    }

    QMenu *terminalMenu = viewMenu->addMenu(QStringLiteral("&Terminale"));
    QAction *fontAction = terminalMenu->addAction(QStringLiteral("&Carattere..."));
    connect(fontAction, &QAction::triggered, this, &MainWindow::chooseTerminalFont);

    QMenu *colorMenu = terminalMenu->addMenu(QStringLiteral("&Colori"));
    auto *colorGroup = new QActionGroup(this);
    const auto addColorChoice = [&](const QString &label,
                                    TerminalColorSource source) {
        QAction *action = colorMenu->addAction(label);
        action->setCheckable(true);
        action->setActionGroup(colorGroup);
        connect(action, &QAction::triggered, this, [this, source]() {
            m_settings.terminalColors =
                source == TerminalColorSource::Theme
                    ? QStringLiteral("theme")
                    : QStringLiteral("standard");
            saveSettings(QJsonObject{{QStringLiteral("terminal_colors"),
                                      m_settings.terminalColors}});
            applyTerminalColors();
        });
        return action;
    };
    m_standardColorsAction = addColorChoice(
        QStringLiteral("Standard (remoto)"), TerminalColorSource::Standard);
    m_themeColorsAction =
        addColorChoice(QStringLiteral("Segui il tema"), TerminalColorSource::Theme);
    colorMenu->addSeparator();
    m_schemeColorsAction = colorMenu->addAction(QString());
    m_schemeColorsAction->setCheckable(true);
    m_schemeColorsAction->setActionGroup(colorGroup);
    connect(m_schemeColorsAction, &QAction::triggered, this,
            &MainWindow::chooseTerminalScheme);
    syncColorActions();
    QAction *toggleSidebarAction =
        viewMenu->addAction(QStringLiteral("Mostra/nascondi &barra laterale"));
    toggleSidebarAction->setCheckable(true);
    toggleSidebarAction->setChecked(true);
    toggleSidebarAction->setShortcut(QStringLiteral("Ctrl+B"));
    connect(toggleSidebarAction, &QAction::toggled, this,
            &MainWindow::toggleSidebar);
    viewMenu->addSeparator();
    QAction *keepalive =
        viewMenu->addAction(QStringLiteral("Keepalive SSH…"));
    connect(keepalive, &QAction::triggered, this, [this]() {
        bool accepted = false;
        const int seconds = QInputDialog::getInt(
            this, QStringLiteral("Keepalive SSH"),
            QStringLiteral("Intervallo keepalive in secondi (0 = disattivato):"),
            m_settings.sshKeepaliveSeconds, 0, 600, 5, &accepted);
        if (!accepted) {
            return;
        }
        m_settings.sshKeepaliveSeconds = seconds;
        saveSettings(QJsonObject{
            {QStringLiteral("ssh_keepalive_seconds"), seconds}});
    });
    QAction *legacyAlgorithms =
        viewMenu->addAction(QStringLiteral("Algoritmi SSH legacy"));
    legacyAlgorithms->setCheckable(true);
    legacyAlgorithms->setChecked(m_settings.sshLegacyAlgorithms);
    connect(legacyAlgorithms, &QAction::toggled, this, [this](bool checked) {
        m_settings.sshLegacyAlgorithms = checked;
        saveSettings(QJsonObject{
            {QStringLiteral("ssh_legacy_algorithms"), checked}});
    });
    QAction *legacyTmux =
        viewMenu->addAction(QStringLiteral("Riusa sessioni tmux remmona"));
    legacyTmux->setCheckable(true);
    legacyTmux->setChecked(m_settings.sshLegacyTmux);
    connect(legacyTmux, &QAction::toggled, this, [this](bool checked) {
        m_settings.sshLegacyTmux = checked;
        saveSettings(QJsonObject{{QStringLiteral("ssh_legacy_tmux"), checked}});
    });

    QMenu *helpMenu = menuBar()->addMenu(QStringLiteral("&Aiuto"));
    QAction *about = helpMenu->addAction(QStringLiteral("&Informazioni su Scampi"));
    connect(about, &QAction::triggered, this, [this]() {
        QMessageBox::about(
            this, QStringLiteral("Informazioni su Scampi"),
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
    tailscaleCorner->setStyleSheet(
        QStringLiteral("QWidget#tailscaleCorner { background: transparent; }"));
    auto *cornerLayout = new QHBoxLayout(tailscaleCorner);
    cornerLayout->setContentsMargins(0, 2, 6, 2);
    cornerLayout->setSpacing(0);
    m_tailscaleButton =
        new QPushButton(QStringLiteral("● tailscale"), tailscaleCorner);
    m_tailscaleButton->setObjectName(QStringLiteral("tailscaleMenuButton"));
    m_tailscaleButton->setCursor(Qt::PointingHandCursor);
    m_tailscaleButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    // Pill: radius is half the fixed height (see updateTailscaleButton).
    m_tailscaleButton->setFixedHeight(22);
    connect(m_tailscaleButton, &QPushButton::clicked, this,
            &MainWindow::toggleTailscale);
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

void MainWindow::loadSnapshot() {
    try {
        m_snapshot = ::loadSnapshot(m_databasePath);
        m_databasePath = m_snapshot.database;
        QSet<qint64> collapsed;
        for (qint64 group : m_settings.collapsedGroups) {
            collapsed.insert(group);
        }
        m_sidebar->setCollapsedGroups(collapsed);
        m_sidebar->setSnapshot(m_snapshot);
        m_dashboard->setSnapshot(m_snapshot);
        refreshReachability();
        syncDashboardReachability();
        refreshDashboardSessions();
        if (!m_snapshot.exists) {
            m_statusLabel->setText(
                QStringLiteral("Database non trovato: %1").arg(m_snapshot.database));
        } else {
            m_statusLabel->setText(
                QStringLiteral("Pronto · %1").arg(m_snapshot.database));
        }
    } catch (const std::exception &error) {
        m_statusLabel->setText(
            QStringLiteral("Errore: %1").arg(QString::fromUtf8(error.what())));
    }
}

int MainWindow::connectionCount() const {
    return m_snapshot.connections.size();
}

QString MainWindow::databasePath() const {
    return m_databasePath;
}

bool MainWindow::isLightTheme() const {
    return themeIsLight(m_theme);
}

bool MainWindow::connectionCredentials(const ConnectionRecord &connection,
                                       QString *password, JumpHostRecord *jump,
                                       QString *passphrase) {
    const auto promptPassword = [this](const QString &title, const QString &label,
                                       const QString &stored) {
        if (!stored.isEmpty()) {
            return stored;
        }
        bool accepted = false;
        const QString value = QInputDialog::getText(
            this, title, label, QLineEdit::Password, QString(), &accepted);
        return accepted ? value : QString();
    };

    switch (connection.authType) {
    case AuthType::Password:
    case AuthType::KeyboardInteractive:
        *password = promptPassword(
            QStringLiteral("Password SSH"),
            QStringLiteral("Password per %1@%2:")
                .arg(connection.username, connection.host),
            storedPassword(connection.id));
        if (password->isEmpty()) {
            return false;
        }
        storePassword(connection.id, *password);
        break;
    case AuthType::Key:
    case AuthType::Agent:
        break;
    }

    if (connection.jumpHostId >= 0) {
        const ConnectionRecord *jumpConnection =
            findConnection(connection.jumpHostId);
        if (jumpConnection != nullptr &&
            jumpConnection->connectionType.compare(QStringLiteral("ssh"),
                                                   Qt::CaseInsensitive) == 0) {
            jump->present = true;
            jump->connection = *jumpConnection;
            switch (jumpConnection->authType) {
            case AuthType::Password:
            case AuthType::KeyboardInteractive:
                jump->password = promptPassword(
                    QStringLiteral("Password jump host"),
                    QStringLiteral("Password per %1@%2 (jump host):")
                        .arg(jumpConnection->username, jumpConnection->host),
                    storedPassword(jumpConnection->id));
                if (jump->password.isEmpty()) {
                    return false;
                }
                storePassword(jumpConnection->id, jump->password);
                break;
            case AuthType::Key:
                if (!jumpConnection->keyPath.isEmpty()) {
                    jump->passphrase =
                        storedPassphraseInfo(jumpConnection->keyPath).value;
                }
                break;
            case AuthType::Agent:
                break;
            }
        }
    }

    if (connection.authType == AuthType::Key && !connection.keyPath.isEmpty()) {
        // Prompting happens on demand: the SSH layer reports a typed
        // passphrase error only for encrypted keys. This avoids asking for
        // unencrypted keys on every connection.
        *passphrase = storedPassphraseInfo(connection.keyPath).value;
    }
    return true;
}

void MainWindow::attachTerminalHandlers(TerminalTab *terminal, qint64 id) {
    connect(terminal, &TerminalTab::sessionEnded, this,
            [this](const QString &reason) { m_statusLabel->setText(reason); });
    connect(terminal, &TerminalTab::connectionFailed, this,
            [this](qint64 failedId, const QString &message) {
                setConnectionLastError(failedId, message);
                loadSnapshot();
            });
    connect(terminal, &TerminalTab::notification, this,
            [this](const QString &message, bool error) {
                showToast(message, error ? ToastKind::Error : ToastKind::Info);
            });
    connect(terminal, &TerminalTab::passphraseRequired, this,
            [this, terminal](qint64, const QString &keyPath, bool jumpHost) {
                promptForPassphrase(terminal, keyPath, jumpHost);
            });
    connect(terminal, &TerminalTab::connectionStateChanged, this,
            [this, id, terminal](bool connected) {
                const int tabIndex = m_tabs->indexOf(terminal);
                if (tabIndex >= 0) {
                    m_tabs->tabBar()->setTabData(tabIndex, connected);
                    m_tabs->tabBar()->update();
                }
                if (connected) {
                    // Like Remmona: the verified host key becomes the
                    // fingerprint reachability compares against (green badge).
                    recordHostFingerprint(terminal->sshHandle(), id);
                    setConnectionLastError(id, QString());
                    loadSnapshot();
                }
                m_sidebar->setConnectionStatus(id, connected);
                syncDashboardReachability();
                refreshDashboardSessions();
            });
}

void MainWindow::addTerminalTab(TerminalTab *terminal,
                                const ConnectionRecord &connection) {
    QString title = connection.name;
    for (const GroupRecord &group : m_snapshot.groups) {
        if (group.id == connection.group) {
            title = QStringLiteral("%1 / %2").arg(group.name, connection.name);
            terminal->setConnectionGroup(group.name);
            break;
        }
    }
    const bool connected = terminal->isConnected();
    const int index = m_tabs->addTab(terminal, title);
    m_tabs->tabBar()->setTabData(index, connected);
    m_tabs->setCurrentIndex(index);
    terminal->setTerminalOptions(terminalOptions(m_settings));
    terminal->applyPalette(m_palette);
}

bool MainWindow::promoteSftpOnlySession(qint64 id) {
    TerminalTab *promoted = nullptr;
    ScampiSsh *handle = nullptr;
    for (auto it = m_sftpOnlySessions.begin(); it != m_sftpOnlySessions.end();
         ++it) {
        TerminalTab *terminal = it.value();
        if (terminal->connectionId() == id && terminal->isConnected() &&
            terminal->sshHandle() != nullptr) {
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

void MainWindow::openConnection(qint64 id, bool restoring) {
    const ConnectionRecord *connection = findConnection(id);
    if (connection == nullptr) {
        return;
    }
    if (restoring) {
        for (int i = 1; i < m_tabs->count(); ++i) {
            auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
            if (terminal != nullptr && terminal->connectionId() == id) {
                return;
            }
        }
    }
    if (connection->connectionType.compare(QStringLiteral("rdp"),
                                           Qt::CaseInsensitive) == 0) {
        openRdpConnection(id);
        return;
    }

    // An SFTP-only session already owns a shell: promote it instead of opening
    // a second connection.
    if (promoteSftpOnlySession(id)) {
        return;
    }

    QString password;
    JumpHostRecord jump;
    QString passphrase;
    if (!connectionCredentials(*connection, &password, &jump, &passphrase)) {
        return;
    }

    auto *terminal = new TerminalTab(*connection, password, passphrase,
                                        jump, m_palette, m_tabs);
    attachTerminalHandlers(terminal, id);
    addTerminalTab(terminal, *connection);
    terminal->start();
    m_statusLabel->setText(
        QStringLiteral("Connessione a %1…").arg(connection->host));
}

void MainWindow::promptForPassphrase(TerminalTab *terminal, const QString &keyPath,
                                     bool jumpHost) {
    if (terminal == nullptr) {
        return;
    }
    PassphraseDialog dialog(
        keyPath,
        jumpHost ? QStringLiteral("Passphrase jump host")
                 : QStringLiteral("Passphrase SSH"),
        jumpHost ? QStringLiteral("Passphrase per la chiave del jump host %1:")
                       .arg(keyPath)
                 : QStringLiteral("Passphrase per la chiave %1:").arg(keyPath),
        true, this);
    if (dialog.exec() != QDialog::Accepted) {
        terminal->cancelPassphrasePrompt();
        return;
    }
    if (dialog.saveToKeyring()) {
        if (!storePassphrase(keyPath, dialog.passphrase())) {
            showToast(QStringLiteral("Impossibile salvare la passphrase nel keyring."),
                      ToastKind::Error);
        }
    } else {
        deleteStoredPassphrase(keyPath);
    }
    terminal->retryWithPassphrase(dialog.passphrase(), jumpHost);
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
    closeSftpForSession(terminal->sshHandle());
    m_tabs->removeTab(index);
    terminal->deleteLater();
    refreshDashboardSessions();
}

void MainWindow::closeTab(int index) {
    if (index <= 0 || index >= m_tabs->count()) {
        return;
    }
    QWidget *widget = m_tabs->widget(index);
    ScampiSsh *sftpOnlySession = nullptr;
    TerminalTab *sftpOwner = nullptr;
    if (auto *terminal = qobject_cast<TerminalTab *>(widget)) {
        if (demoteTerminalToSftp(terminal)) {
            return;
        }
        closeSftpForSession(terminal->sshHandle());
    } else if (auto *browser = qobject_cast<SftpBrowserWidget *>(widget)) {
        sftpOnlySession = browser->sshHandle();
        sftpOwner = m_sftpOnlySessions.value(sftpOnlySession, nullptr);
    } else if (auto *rdp = qobject_cast<RDPWidget *>(widget)) {
        QObject::disconnect(rdp, nullptr, this, nullptr);
        rdp->disconnectSession();
        m_sidebar->setConnectionStatus(rdp->connectionId(), false);
    }
    m_tabs->removeTab(index);
    widget->deleteLater();
    if (sftpOwner != nullptr) {
        // The hidden session ends with its last SFTP browser.
        bool otherBrowser = false;
        for (int i = 1; i < m_tabs->count(); ++i) {
            auto *browser = qobject_cast<SftpBrowserWidget *>(m_tabs->widget(i));
            if (browser != nullptr && browser->sshHandle() == sftpOnlySession) {
                otherBrowser = true;
                break;
            }
        }
        if (!otherBrowser) {
            closeSftpOnlySession(sftpOwner);
        }
    }
    refreshDashboardSessions();
}

void MainWindow::toggleSidebar(bool visible) {
    m_sidebar->setVisible(visible);
}

void MainWindow::openRdpConnection(qint64 id) {
    const ConnectionRecord *connection = findConnection(id);
    if (connection == nullptr) {
        return;
    }
    QString password = storedPassword(id);
    if (password.isEmpty()) {
        bool accepted = false;
        password = QInputDialog::getText(
            this, QStringLiteral("Password RDP"),
            QStringLiteral("Password per %1@%2:")
                .arg(connection->username, connection->host),
            QLineEdit::Password, QString(), &accepted);
        if (!accepted) {
            return;
        }
        if (!password.isEmpty()) {
            storePassword(id, password);
        }
    }
    ScampiRdp *rdp = startRdp(*connection, password);
    if (rdp == nullptr) {
        QMessageBox::critical(
            this, QStringLiteral("RDP"),
            QStringLiteral("Impossibile avviare il client RDP. Verifica che "
                           "xfreerdp/wfreerdp o mstsc sia disponibile."));
        return;
    }
    auto *widget = new RDPWidget(*connection, rdp, m_tabs);
    QString title = connection->name;
    for (const GroupRecord &group : m_snapshot.groups) {
        if (group.id == connection->group) {
            title = QStringLiteral("%1 / %2").arg(group.name, connection->name);
            break;
        }
    }
    const int index = m_tabs->addTab(widget, QStringLiteral("[RDP] %1").arg(title));
    m_tabs->tabBar()->setTabData(index, true);
    m_tabs->tabBar()->update();
    m_tabs->setCurrentIndex(index);
    m_sidebar->setConnectionStatus(id, true);
    refreshDashboardSessions();
    connect(widget, &RDPWidget::sessionFailed, this,
            [this](qint64 failedId, const QString &message) {
                setConnectionLastError(failedId, message);
                loadSnapshot();
            });
    connect(widget, &RDPWidget::sessionEnded, this, [this, widget, id]() {
        const int tabIndex = m_tabs->indexOf(widget);
        if (tabIndex >= 0) {
            m_tabs->removeTab(tabIndex);
        }
        m_sidebar->setConnectionStatus(id, false);
        refreshDashboardSessions();
        widget->deleteLater();
    });
    m_statusLabel->setText(
        QStringLiteral("RDP connesso a %1:%2").arg(connection->host).arg(connection->port));
}

void MainWindow::newConnection() {
    ConnectionDialog dialog(m_snapshot.groups, m_snapshot.connections,
                            QJsonObject(), QString(), QString(), 0, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const QJsonObject data = dialog.data();
    const qint64 id = saveConnection(data);
    if (id <= 0) {
        QMessageBox::critical(this, QStringLiteral("Errore"),
                              QStringLiteral("Impossibile creare la connessione."));
        return;
    }
    if (dialog.savePassword() && !dialog.password().isEmpty()) {
        storePassword(id, dialog.password());
    }
    const QString keyPath = data.value(QStringLiteral("key_path")).toString();
    if (!keyPath.isEmpty() &&
        data.value(QStringLiteral("auth_type")).toString() ==
            QStringLiteral("key")) {
        if (dialog.savePassphrase()) {
            if (!storePassphrase(keyPath, dialog.passphrase())) {
                showToast(
                    QStringLiteral("Impossibile salvare la passphrase nel keyring."),
                    ToastKind::Error);
            }
        } else {
            deleteStoredPassphrase(keyPath);
        }
    }
    loadSnapshot();
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione creata."));
}

void MainWindow::editConnection(qint64 id) {
    const QJsonObject data = getConnection(id);
    if (data.isEmpty()) {
        return;
    }
    const QString keyPath = data.value(QStringLiteral("key_path")).toString();
    const StoredPassphrase stored = storedPassphraseInfo(keyPath);
    ConnectionDialog dialog(m_snapshot.groups, m_snapshot.connections, data,
                            storedPassword(id), stored.value, id, this,
                            stored.present);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const QJsonObject updated = dialog.data();
    if (!saveConnection(updated, id)) {
        QMessageBox::critical(this, QStringLiteral("Errore"),
                              QStringLiteral("Impossibile aggiornare la connessione."));
        return;
    }
    if (dialog.savePassword() && !dialog.password().isEmpty()) {
        storePassword(id, dialog.password());
    }
    const QString updatedKeyPath = updated.value(QStringLiteral("key_path")).toString();
    if (!updatedKeyPath.isEmpty() &&
        updated.value(QStringLiteral("auth_type")).toString() ==
            QStringLiteral("key")) {
        if (dialog.savePassphrase()) {
            if (!storePassphrase(updatedKeyPath, dialog.passphrase())) {
                showToast(
                    QStringLiteral("Impossibile salvare la passphrase nel keyring."),
                    ToastKind::Error);
            }
        } else {
            deleteStoredPassphrase(updatedKeyPath);
        }
    }
    loadSnapshot();
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione aggiornata."));
}

void MainWindow::deleteConnection(qint64 id) {
    const ConnectionRecord *connection = findConnection(id);
    if (connection == nullptr) {
        return;
    }
    if (m_settings.confirmDelete) {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            this, QStringLiteral("Elimina connessione"),
            QStringLiteral("Eliminare '%1'?").arg(connection->name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            return;
        }
    }
    closeTabsForConnection(id);
    if (!connection->bitwardenId.isEmpty()) {
        QString remoteError;
        if (!bitwardenDeleteConnection(id, &remoteError) && !remoteError.isEmpty()) {
            showToast(QStringLiteral("Bitwarden: %1").arg(remoteError), ToastKind::Error);
        }
    }
    if (!::deleteConnection(id)) {
        QMessageBox::critical(this, QStringLiteral("Errore"),
                              QStringLiteral("Impossibile eliminare la connessione."));
        return;
    }
    storePassword(id, QString());
    loadSnapshot();
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione eliminata."));
}

void MainWindow::duplicateConnection(qint64 id) {
    const qint64 newId = ::duplicateConnection(id);
    if (newId <= 0) {
        QMessageBox::critical(this, QStringLiteral("Errore"),
                              QStringLiteral("Impossibile duplicare la connessione."));
        return;
    }
    loadSnapshot();
    syncBitwardenInBackground();
    m_statusLabel->setText(QStringLiteral("Connessione duplicata."));
}

void MainWindow::setConnectionPinned(qint64 id, bool pinned) {
    if (!::setConnectionPinned(id, pinned)) {
        m_statusLabel->setText(QStringLiteral("Impossibile aggiornare i preferiti."));
        return;
    }
    loadSnapshot();
    syncBitwardenInBackground();
}

void MainWindow::moveConnectionToGroup(qint64 id, qint64 groupId) {
    if (!::setConnectionGroup(id, groupId)) {
        m_statusLabel->setText(QStringLiteral("Impossibile spostare la connessione."));
        return;
    }
    loadSnapshot();
    syncBitwardenInBackground();
}

void MainWindow::newGroup() {
    bool accepted = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("Nuovo gruppo"), QStringLiteral("Nome gruppo:"),
        QLineEdit::Normal, QString(), &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        return;
    }
    if (::createGroup(name.trimmed()) <= 0) {
        QMessageBox::critical(this, QStringLiteral("Errore"),
                              QStringLiteral("Impossibile creare il gruppo."));
        return;
    }
    loadSnapshot();
}

void MainWindow::renameGroup(qint64 id) {
    QString current;
    for (const GroupRecord &group : m_snapshot.groups) {
        if (group.id == id) {
            current = group.name;
            break;
        }
    }
    bool accepted = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("Rinomina gruppo"), QStringLiteral("Nuovo nome:"),
        QLineEdit::Normal, current, &accepted);
    if (!accepted || name.trimmed().isEmpty()) {
        return;
    }
    if (!::renameGroup(id, name.trimmed())) {
        QMessageBox::critical(this, QStringLiteral("Errore"),
                              QStringLiteral("Impossibile rinominare il gruppo."));
        return;
    }
    loadSnapshot();
}

void MainWindow::deleteGroup(qint64 id) {
    QString name = QString::number(id);
    for (const GroupRecord &group : m_snapshot.groups) {
        if (group.id == id) {
            name = group.name;
            break;
        }
    }
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this, QStringLiteral("Elimina gruppo"),
        QStringLiteral("Eliminare il gruppo '%1'? Le connessioni resteranno senza "
                       "gruppo.")
            .arg(name),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }
    if (!::deleteGroup(id)) {
        QMessageBox::critical(this, QStringLiteral("Errore"),
                              QStringLiteral("Impossibile eliminare il gruppo."));
        return;
    }
    loadSnapshot();
}

void MainWindow::showSftpTab(ScampiSsh *session, const QString &name) {
    if (session == nullptr) {
        return;
    }
    const QString title = QStringLiteral("SFTP: %1").arg(name);
    auto *browser = new SftpBrowserWidget(session, title, m_tabs);
    connect(browser, &SftpBrowserWidget::statusMessage, this,
            [this](const QString &message, bool error) {
                showToast(message, error ? ToastKind::Error : ToastKind::Info);
            });
    const int index = m_tabs->addTab(browser, title);
    m_tabs->setCurrentIndex(index);
}

bool MainWindow::hasConnectedSession(qint64 id) const {
    for (int i = 1; i < m_tabs->count(); ++i) {
        auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
        if (terminal != nullptr && terminal->connectionId() == id &&
            terminal->isConnected()) {
            return true;
        }
    }
    for (TerminalTab *terminal : m_sftpOnlySessions) {
        if (terminal->connectionId() == id && terminal->isConnected()) {
            return true;
        }
    }
    return false;
}

void MainWindow::closeSftpOnlySession(TerminalTab *terminal) {
    if (terminal == nullptr) {
        return;
    }
    const qint64 id = terminal->connectionId();
    ScampiSsh *session = terminal->sshHandle();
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
        closeSftpForSession(session);
    }
    terminal->deleteLater();
    if (!hasConnectedSession(id)) {
        m_sidebar->setConnectionStatus(id, false);
        refreshDashboardSessions();
    }
}

bool MainWindow::hasSftpBrowser(ScampiSsh *session) const {
    if (session == nullptr) {
        return false;
    }
    for (int i = 1; i < m_tabs->count(); ++i) {
        auto *browser = qobject_cast<SftpBrowserWidget *>(m_tabs->widget(i));
        if (browser != nullptr && browser->sshHandle() == session) {
            return true;
        }
    }
    return false;
}

bool MainWindow::demoteTerminalToSftp(TerminalTab *terminal) {
    ScampiSsh *session = terminal != nullptr ? terminal->sshHandle() : nullptr;
    if (session == nullptr || !terminal->isConnected() ||
        !hasSftpBrowser(session)) {
        return false;
    }
    const int index = m_tabs->indexOf(terminal);
    if (index < 0) {
        return false;
    }
    // Closing the terminal tab must not kill the session its SFTP tabs use:
    // keep it as a hidden SFTP-only owner until the last browser closes.
    QObject::disconnect(terminal, nullptr, this, nullptr);
    m_tabs->removeTab(index);
    terminal->hide();
    m_sftpOnlySessions.insert(session, terminal);
    attachSftpSessionHandlers(terminal, terminal->connectionId(), QString(),
                              false);
    refreshDashboardSessions();
    return true;
}

void MainWindow::attachSftpSessionHandlers(TerminalTab *terminal, qint64 id,
                                           const QString &name,
                                           bool openBrowserOnConnect) {
    connect(terminal, &TerminalTab::passphraseRequired, this,
            [this, terminal](qint64, const QString &keyPath, bool jumpHost) {
                promptForPassphrase(terminal, keyPath, jumpHost);
            });
    connect(terminal, &TerminalTab::notification, this,
            [this](const QString &message, bool error) {
                showToast(message, error ? ToastKind::Error : ToastKind::Info);
            });
    connect(terminal, &TerminalTab::connectionStateChanged, this,
            [this, id, name, terminal, openBrowserOnConnect](bool connected) {
                if (!connected || terminal->sshHandle() == nullptr) {
                    return;
                }
                m_sftpConnecting.remove(id);
                for (auto it = m_sftpOnlySessions.begin();
                     it != m_sftpOnlySessions.end();) {
                    if (it.value() == terminal) {
                        it = m_sftpOnlySessions.erase(it);
                    } else {
                        ++it;
                    }
                }
                m_sftpOnlySessions.insert(terminal->sshHandle(), terminal);
                recordHostFingerprint(terminal->sshHandle(), id);
                setConnectionLastError(id, QString());
                m_sidebar->setConnectionStatus(id, true);
                if (openBrowserOnConnect) {
                    showSftpTab(terminal->sshHandle(), name);
                }
                syncDashboardReachability();
                refreshDashboardSessions();
            });
    connect(terminal, &TerminalTab::connectionFailed, this,
            [this, terminal](qint64 failedId, const QString &message) {
                setConnectionLastError(failedId, message);
                showToast(message, ToastKind::Error);
                closeSftpOnlySession(terminal);
                loadSnapshot();
            });
    connect(terminal, &TerminalTab::sessionEnded, this,
            [this, terminal](const QString &reason) {
                m_statusLabel->setText(reason);
                closeSftpOnlySession(terminal);
            });
}

void MainWindow::openSftp(qint64 id) {
    const ConnectionRecord *connection = findConnection(id);
    if (connection == nullptr) {
        return;
    }
    const QString name = connection->name;
    if (connection->connectionType.compare(QStringLiteral("rdp"),
                                           Qt::CaseInsensitive) == 0) {
        showToast(QStringLiteral("SFTP non è disponibile per le connessioni RDP."),
                  ToastKind::Error);
        return;
    }

    // Reuse a terminal that is already connected, as before.
    for (int i = 1; i < m_tabs->count(); ++i) {
        auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
        if (terminal != nullptr && terminal->connectionId() == id &&
            terminal->sshHandle() != nullptr && terminal->isConnected()) {
            showSftpTab(terminal->sshHandle(), name);
            return;
        }
    }
    for (TerminalTab *terminal : m_sftpOnlySessions) {
        if (terminal->connectionId() == id && terminal->sshHandle() != nullptr &&
            terminal->isConnected()) {
            showSftpTab(terminal->sshHandle(), name);
            return;
        }
    }
    if (m_sftpConnecting.contains(id)) {
        showToast(QStringLiteral("Connessione SFTP a '%1' in corso…").arg(name),
                  ToastKind::Info);
        return;
    }

    QString password;
    JumpHostRecord jump;
    QString passphrase;
    if (!connectionCredentials(*connection, &password, &jump, &passphrase)) {
        return;
    }

    // No terminal tab exists: a hidden TerminalTab owns the SSH session until
    // the last SFTP browser attached to it is closed.
    auto *terminal = new TerminalTab(*connection, password, passphrase, jump,
                                     m_palette, m_tabs);
    m_sftpConnecting.insert(id, terminal);
    terminal->setTerminalOptions(terminalOptions(m_settings));
    attachSftpSessionHandlers(terminal, id, name, true);
    m_statusLabel->setText(
        QStringLiteral("Connessione SFTP a %1…").arg(connection->host));
    terminal->start();
}

void MainWindow::openBitwardenDialog() {
    BitwardenDialog dialog(m_settings, this);
    connect(&dialog, &BitwardenDialog::syncCompleted, this,
            &MainWindow::loadSnapshot);
    connect(&dialog, &BitwardenDialog::syncFinished, this,
            [this](bool ok, const QString &message) {
                showToast(message, ok ? ToastKind::Success : ToastKind::Error);
            });
    dialog.exec();
    m_settings.bitwardenCloud = dialog.cloud();
    m_settings.bitwardenUrl = dialog.serverUrl();
    m_settings.bitwardenEmail = dialog.email();
    saveSettings(QJsonObject{
        {QStringLiteral("bitwarden_cloud"), m_settings.bitwardenCloud},
        {QStringLiteral("bitwarden_url"), m_settings.bitwardenUrl},
        {QStringLiteral("bitwarden_email"), m_settings.bitwardenEmail},
    });
}

void MainWindow::syncBitwardenInBackground() {
    if (m_bitwardenSyncRunning) {
        m_bitwardenSyncPending = true;
        return;
    }
    m_bitwardenSyncRunning = true;
    auto *watcher = new QFutureWatcher<QJsonObject>(this);
    connect(watcher, &QFutureWatcher<QJsonObject>::finished, this,
            [this, watcher]() {
                m_bitwardenSyncRunning = false;
                const QJsonObject result = watcher->result();
                watcher->deleteLater();
                const QString error = result.value(QStringLiteral("_error")).toString();
                const bool synced = result.value(QStringLiteral("synced")).toBool();
                if (!error.isEmpty()) {
                    showToast(QStringLiteral("Bitwarden: %1").arg(error), ToastKind::Error);
                } else if (synced) {
                    const int pushed =
                        result.value(QStringLiteral("pushed")).toInt();
                    const int pulled =
                        result.value(QStringLiteral("pulled")).toInt();
                    const int conflicts =
                        result.value(QStringLiteral("conflicts")).toInt();
                    const QJsonArray errors =
                        result.value(QStringLiteral("errors")).toArray();
                    if (pushed > 0 || pulled > 0) {
                        loadSnapshot();
                    }
                    if (!errors.isEmpty() || conflicts > 0) {
                        showToast(
                            QStringLiteral("Bitwarden: %1 inviati, %2 ricevuti, %3 conflitti, %4 errori.")
                                .arg(pushed)
                                .arg(pulled)
                                .arg(conflicts)
                                .arg(errors.size()),
                            ToastKind::Error);
                    }
                }
                if (m_bitwardenSyncPending) {
                    m_bitwardenSyncPending = false;
                    syncBitwardenInBackground();
                }
            });
    watcher->setFuture(QtConcurrent::run([]() {
        QString error;
        QJsonObject result = bitwardenAutoSync(&error);
        result.insert(QStringLiteral("_error"), error);
        return result;
    }));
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
    const qint64 id = dialog.selectedConnectionId();
    if (id > 0) {
        openConnection(id);
    }
}

void MainWindow::openAllReachable() {
    const QSet<qint64> online = m_sidebar->onlineConnectionIds();
    int opened = 0;
    for (const ConnectionRecord &connection : m_snapshot.connections) {
        if (!online.contains(connection.id)) {
            continue;
        }
        openConnection(connection.id, true);
        opened++;
    }
    showToast(opened == 0 ? QStringLiteral("Nessuna connessione raggiungibile.")
                          : QStringLiteral("Aperte %1 connessioni.").arg(opened));
}

void MainWindow::showToast(const QString &message, ToastKind kind) {
    Toast::showOn(this, message, kind, m_palette);
}

void MainWindow::dismissError(qint64 id) {
    if (!setConnectionLastError(id, QString())) {
        showToast(QStringLiteral("Impossibile rimuovere l'errore."), ToastKind::Error);
        return;
    }
    loadSnapshot();
}

// Remmona `_on_tailscale_clicked` / `_on_tailscale_finished`.
void MainWindow::toggleTailscale() {
    if (m_tailscaleBusy || !m_network.tailscaleAvailable) {
        return;
    }
    if (m_network.tailscaleState == TailscaleState::NeedsLogin) {
        m_statusLabel->setText(QStringLiteral(
            "Tailscale non è autenticato: esegui 'sudo tailscale up' da terminale."));
        return;
    }
    const bool up = m_network.tailscaleState != TailscaleState::Running;
    m_tailscaleBusy = true;
    m_statusLabel->setText(up ? QStringLiteral("Attivazione Tailscale...")
                              : QStringLiteral("Disattivazione Tailscale..."));
    updateTailscaleButton();
    auto *watcher = new QFutureWatcher<TailscaleCommandResult>(this);
    connect(watcher, &QFutureWatcher<TailscaleCommandResult>::finished, this,
            [this, watcher, up]() {
                const TailscaleCommandResult result = watcher->result();
                watcher->deleteLater();
                m_tailscaleBusy = false;
                const QString message =
                    result.ok ? (up ? QStringLiteral("Tailscale attivato.")
                                    : QStringLiteral("Tailscale disattivato."))
                              : QStringLiteral("Comando Tailscale fallito: %1")
                                    .arg(result.message);
                m_statusLabel->setText(message);
                const ToastKind kind = !result.ok ? ToastKind::Error
                                       : up       ? ToastKind::Success
                                                  : ToastKind::Inactive;
                showToast(message, kind);
                refreshNetwork();
            });
    watcher->setFuture(QtConcurrent::run([up]() { return setTailscale(up); }));
}

void MainWindow::openTunnelDialog() {
    QVector<TunnelTarget> targets;
    for (int i = 1; i < m_tabs->count(); ++i) {
        auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
        if (terminal != nullptr && terminal->isConnected() &&
            terminal->sshHandle() != nullptr) {
            targets.append(TunnelTarget{
                m_tabs->tabText(i), terminal->sshHandle()});
        }
    }
    TunnelDialog dialog(targets, this);
    dialog.exec();
}

void MainWindow::closeSftpForSession(ScampiSsh *session) {
    if (session == nullptr) {
        return;
    }
    for (int i = m_tabs->count() - 1; i >= 1; --i) {
        auto *browser = qobject_cast<SftpBrowserWidget *>(m_tabs->widget(i));
        if (browser != nullptr && browser->sshHandle() == session) {
            m_tabs->removeTab(i);
            delete browser;
        }
    }
}

void MainWindow::closeTabsForConnection(qint64 id) {
    for (int i = m_tabs->count() - 1; i >= 1; --i) {
        auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
        if (terminal != nullptr && terminal->connectionId() == id) {
            closeSftpForSession(terminal->sshHandle());
            m_tabs->removeTab(i);
            delete terminal;
            continue;
        }
        auto *rdp = qobject_cast<RDPWidget *>(m_tabs->widget(i));
        if (rdp != nullptr && rdp->connectionId() == id) {
            QObject::disconnect(rdp, nullptr, this, nullptr);
            rdp->disconnectSession();
            m_tabs->removeTab(i);
            delete rdp;
        }
    }
    QVector<TerminalTab *> hidden;
    for (TerminalTab *terminal : m_sftpConnecting) {
        if (terminal->connectionId() == id) {
            hidden.append(terminal);
        }
    }
    for (TerminalTab *terminal : m_sftpOnlySessions) {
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
        if (auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            if (terminal->isConnected()) {
                count++;
            }
        } else if (auto *rdp = qobject_cast<RDPWidget *>(m_tabs->widget(i))) {
            if (rdp->isRunning()) {
                count++;
            }
        }
    }
    for (TerminalTab *terminal : m_sftpOnlySessions) {
        if (terminal->isConnected()) {
            count++;
        }
    }
    return count;
}

void MainWindow::saveLastSession() {
    QJsonArray ids;
    for (int i = 1; i < m_tabs->count(); ++i) {
        auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i));
        if (terminal != nullptr && terminal->isConnected()) {
            ids.append(static_cast<double>(terminal->connectionId()));
        }
    }
    ::saveLastSession(ids);
}

void MainWindow::restoreLastSession() {
    const QJsonArray ids = ::lastSession();
    for (const QJsonValue &value : ids) {
        const qint64 id = static_cast<qint64>(value.toDouble());
        if (findConnection(id) != nullptr) {
            openConnection(id, true);
        }
    }
}

const ConnectionRecord *MainWindow::findConnection(qint64 id) const {
    for (const ConnectionRecord &connection : m_snapshot.connections) {
        if (connection.id == id) {
            return &connection;
        }
    }
    return nullptr;
}

void MainWindow::selectConnection(qint64 id) {
    m_sidebar->selectConnection(id);
    updateStatusFor(id);
}

void MainWindow::updateStatusFor(qint64 id) {
    for (const ConnectionRecord &connection : m_snapshot.connections) {
        if (connection.id == id) {
            m_statusLabel->setText(
                QStringLiteral("%1@%2:%3 — %4")
                    .arg(connection.username, connection.host)
                    .arg(connection.port)
                    .arg(connection.name));
            return;
        }
    }
}

void MainWindow::applyMenuIcons() {
    for (auto it = m_menuIcons.cbegin(); it != m_menuIcons.cend(); ++it) {
        it.key()->setIcon(themedIcon(it.value(), m_palette.subtext0, 16));
    }
    if (m_themeButton != nullptr) {
        m_themeButton->setIcon(
            themedIcon(themeIsLight(m_theme) ? QStringLiteral("moon")
                                             : QStringLiteral("sun"),
                       m_palette.subtext0, 16));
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
        }
    }
    applyMenuIcons();
    updateTailscaleButton();
}

void MainWindow::setThemeId(UiTheme theme) {
    if (m_theme == theme) {
        return;
    }
    m_theme = theme;
    if (m_themeActions != nullptr) {
        for (QAction *action : m_themeActions->actions()) {
            if (action->data().toString() == themeId(theme)) {
                action->setChecked(true);
                break;
            }
        }
    }
    applyTheme();
    saveSettings(QJsonObject{{QStringLiteral("theme"), themeId(theme)}});
}

void MainWindow::toggleLightDark() {
    setThemeId(themeIsLight(m_theme) ? UiTheme::Dark : UiTheme::Light);
}

void MainWindow::applyTerminalColors() {
    const TerminalOptions options = terminalOptions(m_settings);
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (auto *tab = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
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
    saveSettings(QJsonObject{
        {QStringLiteral("terminal_colors"), m_settings.terminalColors},
        {QStringLiteral("terminal_scheme"), m_settings.terminalScheme},
    });
    applyTerminalColors();
    syncColorActions();
    showToast(QStringLiteral("Schema terminale: %1").arg(name));
}

void MainWindow::syncColorActions() {
    const bool scheme =
        m_settings.terminalColors.compare(QStringLiteral("scheme"),
                                          Qt::CaseInsensitive) == 0;
    const bool theme =
        m_settings.terminalColors.compare(QStringLiteral("theme"),
                                          Qt::CaseInsensitive) == 0;
    if (m_standardColorsAction != nullptr) {
        m_standardColorsAction->setChecked(!scheme && !theme);
    }
    if (m_themeColorsAction != nullptr) {
        m_themeColorsAction->setChecked(theme);
    }
    if (m_schemeColorsAction != nullptr) {
        m_schemeColorsAction->setChecked(scheme);
        m_schemeColorsAction->setText(
            m_settings.terminalScheme.isEmpty()
                ? QStringLiteral("Schema colori…")
                : QStringLiteral("Schema: %1…").arg(m_settings.terminalScheme));
    }
}

void MainWindow::chooseTerminalFont() {
    bool accepted = false;
    const QFont chosen = QFontDialog::getFont(
        &accepted, terminalOptions(m_settings).font, this,
        QStringLiteral("Carattere del terminale"), QFontDialog::MonospacedFonts);
    if (!accepted) {
        return;
    }
    m_settings.terminalFont = chosen.family();
    m_settings.terminalFontSize = chosen.pointSize() > 0 ? chosen.pointSize() : 11;
    saveSettings(QJsonObject{
        {QStringLiteral("terminal_font"), m_settings.terminalFont},
        {QStringLiteral("terminal_font_size"), m_settings.terminalFontSize},
    });
    const QFont font = terminalOptions(m_settings).font;
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (auto *tab = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            tab->setTerminalFont(font);
        }
    }
    showToast(QStringLiteral("Carattere terminale: %1 %2pt")
                  .arg(font.family())
                  .arg(font.pointSize()));
}

void MainWindow::pollReachability() {
    for (const ReachabilityEvent &event : ::pollReachability(m_reachability)) {
        m_sidebar->setReachability(event.id, event.status);
        m_pendingReachability.remove(event.id);
    }
    syncDashboardReachability();
    if (m_pendingReachability.isEmpty()) {
        m_dashboard->setChecking(false);
    }
}

void MainWindow::syncDashboardReachability() {
    m_dashboard->setReachability(m_sidebar->onlineConnectionIds(),
                                 m_sidebar->unverifiedConnectionIds(),
                                 m_sidebar->mismatchConnectionIds());
}

void MainWindow::refreshReachability() {
    m_pendingReachability.clear();
    for (const ConnectionRecord &connection : m_snapshot.connections) {
        m_pendingReachability.insert(connection.id);
    }
    m_dashboard->setChecking(!m_pendingReachability.isEmpty());
    updateReachability(m_reachability, m_snapshot.connections);
}

void MainWindow::refreshNetwork() {
    const NetworkInfoRecord previous = m_network;
    m_network = networkInfo();
    if (m_dashboard != nullptr) {
        m_dashboard->setNetworkInfo(m_network);
    }
    const bool changed =
        previous.detailed != m_network.detailed ||
        previous.hasLan != m_network.hasLan ||
        previous.lanName != m_network.lanName ||
        previous.lanIp != m_network.lanIp ||
        previous.hasVpn != m_network.hasVpn ||
        previous.vpnName != m_network.vpnName ||
        previous.vpnIp != m_network.vpnIp;
    if (changed && (previous.hasLan || previous.hasVpn)) {
        showToast(m_network.hasLan
                      ? QStringLiteral("Rete: %1 · %2").arg(m_network.lanName,
                                                          m_network.lanIp)
                      : QStringLiteral("Rete assente"));
    }
    updateTailscaleButton();
    if (changed) {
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
            .arg(color, m_palette.surface0, m_palette.surface1, m_palette.surface1,
                 m_palette.surface2));
    m_tailscaleButton->setToolTip(tailscaleTooltip(state));
    // Fixed width from the label at the stylesheet's 13 px: re-polishing on a
    // theme switch otherwise lets the size hint change while the menu bar keeps
    // the corner's old geometry, clipping the dot and the text.
    m_tailscaleButton->ensurePolished();
    QFont font = m_tailscaleButton->font();
    font.setPixelSize(13);
    const int width = QFontMetrics(font).horizontalAdvance(m_tailscaleButton->text()) +
                      2 * 12 /* padding */ + 2 /* border */ + 8 /* slack */;
    m_tailscaleButton->setFixedSize(width, 22);
    const QMargins margins = corner->layout()->contentsMargins();
    corner->setFixedSize(width + margins.left() + margins.right(),
                         22 + margins.top() + margins.bottom());
    corner->show();
}

void MainWindow::refreshDashboardSessions() {
    QVector<SessionInfo> sessions;
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            if (terminal->isConnected()) {
                sessions.append(SessionInfo{terminal->connectionId(),
                                            terminal->sessionStartedAt(), true});
            }
        } else if (auto *rdp = qobject_cast<RDPWidget *>(m_tabs->widget(i))) {
            if (rdp->isRunning()) {
                sessions.append(SessionInfo{rdp->connectionId(),
                                            rdp->sessionStartedAt(), false});
            }
        }
    }
    m_dashboard->setSessions(sessions);
    updateSessionStatus();
}

void MainWindow::updateSessionStatus() {
    int ssh = 0;
    int rdp = 0;
    for (int i = 1; i < m_tabs->count(); ++i) {
        if (auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            if (terminal->isConnected()) {
                ++ssh;
            }
        } else if (auto *widget = qobject_cast<RDPWidget *>(m_tabs->widget(i))) {
            if (widget->isRunning()) {
                ++rdp;
            }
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
    const int active = activeSessionCount();
    if (active > 0) {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            this, QStringLiteral("Sessioni attive"),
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
        if (auto *terminal = qobject_cast<TerminalTab *>(m_tabs->widget(i))) {
            closeSftpForSession(terminal->sshHandle());
        }
    }
    m_sftpConnecting.clear();
    m_sftpOnlySessions.clear();
    for (int i = m_tabs->count() - 1; i >= 1; --i) {
        QWidget *widget = m_tabs->widget(i);
        m_tabs->removeTab(i);
        delete widget;
    }

    QJsonObject patch;
    patch.insert(QStringLiteral("window_width"), width());
    patch.insert(QStringLiteral("window_height"), height());
    QJsonArray splitterSizes;
    for (int size : m_splitter->sizes()) {
        splitterSizes.append(size);
    }
    patch.insert(QStringLiteral("splitter_sizes"), splitterSizes);
    saveSettings(patch);
    if (m_networkMonitor != nullptr) {
        m_networkMonitor->terminate();
        m_networkMonitor->waitForFinished(500);
    }
    if (m_network.tailscaleState == TailscaleState::Running) {
        tailscaleDownSync();
    }
    QMainWindow::closeEvent(event);
}
