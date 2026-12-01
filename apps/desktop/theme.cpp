#include "theme.hpp"

#include <QColor>
#include <QFile>
#include <QGuiApplication>
#include <QPainter>
#include <QPixmapCache>
#include <QScreen>
#include <QSvgRenderer>

namespace {

Palette makeDark() {
    return Palette{
        .name = QStringLiteral("Scuro"),
        .base = QStringLiteral("#121212"),
        .mantle = QStringLiteral("#1a1a1a"),
        .crust = QStringLiteral("#0d0d0d"),
        .text = QStringLiteral("#e8e8e8"),
        .subtext0 = QStringLiteral("#a8a8a8"),
        .overlay0 = QStringLiteral("#757575"),
        .surface0 = QStringLiteral("#262626"),
        .surface1 = QStringLiteral("#333333"),
        .surface2 = QStringLiteral("#454545"),
        .blue = QStringLiteral("#f0f0f0"),
        .green = QStringLiteral("#6cc070"),
        .red = QStringLiteral("#e05c5c"),
        .yellow = QStringLiteral("#d0a840"),
        .peach = QStringLiteral("#d08a50"),
        .mauve = QStringLiteral("#a8a8a8"),
        .lavender = QStringLiteral("#c0c0c0"),
        .sky = QStringLiteral("#a0a0a0"),
        .sapphire = QStringLiteral("#909090"),
        .rosewater = QStringLiteral("#d8d8d8"),
        .successBg = QStringLiteral("#1d2b1d"),
        .hoverRow = QStringLiteral("#202020"),
        .ansi = StandardAnsiColors,
        .terminalForeground = 0xe8e8e8,
        .terminalBackground = 0x121212,
        .terminalCursor = 0xffffff,
    };
}

Palette makeLight() {
    return Palette{
        .name = QStringLiteral("Chiaro"),
        .base = QStringLiteral("#ffffff"),
        .mantle = QStringLiteral("#f7f7f7"),
        .crust = QStringLiteral("#ececec"),
        .text = QStringLiteral("#1a1a1a"),
        .subtext0 = QStringLiteral("#4a4a4a"),
        .overlay0 = QStringLiteral("#808080"),
        .surface0 = QStringLiteral("#e4e4e4"),
        .surface1 = QStringLiteral("#d0d0d0"),
        .surface2 = QStringLiteral("#bcbcbc"),
        .blue = QStringLiteral("#111111"),
        .green = QStringLiteral("#1a7f37"),
        .red = QStringLiteral("#c62828"),
        .yellow = QStringLiteral("#9a6700"),
        .peach = QStringLiteral("#b35c00"),
        .mauve = QStringLiteral("#444444"),
        .lavender = QStringLiteral("#555555"),
        .sky = QStringLiteral("#666666"),
        .sapphire = QStringLiteral("#555555"),
        .rosewater = QStringLiteral("#333333"),
        .successBg = QStringLiteral("#e3f2e3"),
        .hoverRow = QStringLiteral("#efefef"),
        .ansi = StandardAnsiColors,
        .terminalForeground = 0x1a1a1a,
        .terminalBackground = 0xffffff,
        .terminalCursor = 0x111111,
    };
}

Palette makeMocha() {
    return Palette{
        .name = QStringLiteral("Catppuccin Mocha"),
        .base = QStringLiteral("#1e1e2e"),
        .mantle = QStringLiteral("#181825"),
        .crust = QStringLiteral("#11111b"),
        .text = QStringLiteral("#cdd6f4"),
        .subtext0 = QStringLiteral("#a6adc8"),
        .overlay0 = QStringLiteral("#6c7086"),
        .surface0 = QStringLiteral("#313244"),
        .surface1 = QStringLiteral("#45475a"),
        .surface2 = QStringLiteral("#585b70"),
        .blue = QStringLiteral("#89b4fa"),
        .green = QStringLiteral("#a6e3a1"),
        .red = QStringLiteral("#f38ba8"),
        .yellow = QStringLiteral("#f9e2af"),
        .peach = QStringLiteral("#fab387"),
        .mauve = QStringLiteral("#cba6f7"),
        .lavender = QStringLiteral("#b4befe"),
        .sky = QStringLiteral("#89dceb"),
        .sapphire = QStringLiteral("#74c7ec"),
        .rosewater = QStringLiteral("#f5e0dc"),
        .successBg = QStringLiteral("#1e3a2f"),
        .hoverRow = QStringLiteral("#2a2a3e"),
        .ansi =
            {
                0x45475a,
                0xf38ba8,
                0xa6e3a1,
                0xf9e2af,
                0x89b4fa,
                0xcba6f7,
                0x89dceb,
                0xcdd6f4,
                0x585b70,
                0xf38ba8,
                0xa6e3a1,
                0xf9e2af,
                0x89b4fa,
                0xcba6f7,
                0x89dceb,
                0xcdd6f4,
            },
        .terminalForeground = 0xcdd6f4,
        .terminalBackground = 0x11111b,
        .terminalCursor = 0xf5e0dc,
    };
}

Palette makeLatte() {
    return Palette{
        .name = QStringLiteral("Catppuccin Latte"),
        .base = QStringLiteral("#eff1f5"),
        .mantle = QStringLiteral("#e6e9ef"),
        .crust = QStringLiteral("#dce0e8"),
        .text = QStringLiteral("#4c4f69"),
        .subtext0 = QStringLiteral("#6c6f85"),
        .overlay0 = QStringLiteral("#9ca0b0"),
        .surface0 = QStringLiteral("#ccd0da"),
        .surface1 = QStringLiteral("#bcc0cc"),
        .surface2 = QStringLiteral("#acb0be"),
        .blue = QStringLiteral("#1e66f5"),
        .green = QStringLiteral("#40a02b"),
        .red = QStringLiteral("#d20f39"),
        .yellow = QStringLiteral("#df8e1d"),
        .peach = QStringLiteral("#fe640b"),
        .mauve = QStringLiteral("#8839ef"),
        .lavender = QStringLiteral("#7287fd"),
        .sky = QStringLiteral("#04a5e5"),
        .sapphire = QStringLiteral("#209fb5"),
        .rosewater = QStringLiteral("#dc8a78"),
        .successBg = QStringLiteral("#d5eadc"),
        .hoverRow = QStringLiteral("#e4e6ec"),
        .ansi =
            {
                0x5c5f77,
                0xd20f39,
                0x40a02b,
                0xdf8e1d,
                0x1e66f5,
                0x8839ef,
                0x179299,
                0xacb0be,
                0x6c6f85,
                0xd20f39,
                0x40a02b,
                0xdf8e1d,
                0x1e66f5,
                0x8839ef,
                0x179299,
                0xbcc0cc,
            },
        .terminalForeground = 0x4c4f69,
        .terminalBackground = 0xeff1f5,
        .terminalCursor = 0xdc8a78,
    };
}

QString cssTemplate() {
    return QStringLiteral(R"CSS(
QMainWindow, QDialog {
    background-color: @base;
    color: @text;
}
QWidget {
    background-color: @base;
    color: @text;
    font-family: "Inter", "Segoe UI", "Noto Sans", sans-serif;
    font-size: 13px;
}
QMenuBar {
    background-color: @mantle;
    color: @text;
    border-bottom: 1px solid @surface0;
}
QMenuBar::item:selected {
    background-color: @surface0;
}
QMenu {
    background-color: @mantle;
    color: @text;
    border: 1px solid @surface0;
}
QMenu::item:selected {
    background-color: @surface1;
}
QStatusBar {
    background-color: @mantle;
    color: @subtext0;
    border-top: 1px solid @surface0;
}
QStatusBar QLabel {
    color: @subtext0;
    background: transparent;
    padding: 0 6px;
}
QSplitter::handle {
    background-color: @surface0;
}
QTreeWidget {
    background-color: @mantle;
    alternate-background-color: @base;
    color: @text;
    border: none;
    outline: none;
}
QTreeWidget::item {
    background-color: transparent;
}
QTreeWidget::item:hover:!selected {
    background-color: @hoverRow;
}
QTreeWidget::item:selected {
    background-color: @blue;
    color: @base;
}
QListWidget {
    background-color: @mantle;
    color: @text;
    border: 1px solid @surface1;
    border-radius: 6px;
    outline: none;
}
QListWidget::item {
    padding: 3px 8px;
}
QListWidget::item:hover:!selected {
    background-color: @hoverRow;
}
QListWidget::item:selected {
    background-color: @blue;
    color: @base;
}
QScrollBar:vertical {
    background: transparent;
    width: 10px;
    margin: 0;
}
QScrollBar::handle:vertical {
    background-color: @surface2;
    border-radius: 5px;
    min-height: 24px;
}
QScrollBar::handle:vertical:hover {
    background-color: @overlay0;
}
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {
    height: 0;
}
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
    background: transparent;
}
QScrollBar:horizontal {
    background: transparent;
    height: 10px;
    margin: 0;
}
QScrollBar::handle:horizontal {
    background-color: @surface2;
    border-radius: 5px;
    min-width: 24px;
}
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal {
    width: 0;
}
QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
    background: transparent;
}
QLineEdit {
    background-color: @surface0;
    color: @text;
    border: 1px solid @surface1;
    border-radius: 8px;
    padding: 6px 10px;
}
QLineEdit:focus {
    border-color: @blue;
}
QPushButton {
    background-color: @surface0;
    color: @text;
    border: 1px solid @surface1;
    border-radius: 6px;
    padding: 5px 14px;
}
QPushButton:hover {
    background-color: @surface1;
}
QPushButton:disabled {
    color: @overlay0;
    background-color: @mantle;
}
QTabWidget::pane {
    border: 1px solid @surface0;
    background-color: @base;
}
QTabBar::tab {
    background-color: @mantle;
    color: @subtext0;
    padding: 6px 0;
    min-width: 160px;
    max-width: 160px;
    border: 1px solid @surface0;
    border-bottom: 2px solid transparent;
    border-top-left-radius: 7px;
    border-top-right-radius: 7px;
    margin-right: 2px;
    margin-top: 3px;
}
QTabBar::tab:selected {
    background-color: @base;
    color: @text;
    border-bottom: 2px solid @blue;
}
QTabBar::tab:hover:!selected {
    background-color: @hoverRow;
}
QScrollArea {
    border: none;
    background: transparent;
}
QScrollArea > QWidget > QWidget {
    background: transparent;
}
QLabel {
    background: transparent;
}
QFrame#connCard {
    background-color: @mantle;
    border: 1px solid @surface0;
    border-radius: 12px;
}
QFrame#connCard:hover {
    background-color: @hoverRow;
    border-color: @surface1;
}
QToolTip {
    background-color: @base;
    color: @text;
    border: 1px solid @surface0;
    padding: 4px 8px;
}
QWidget#scampiTooltip {
    background-color: @base;
    color: @text;
    border: 1px solid @surface0;
}
QLabel#scampiTooltipLabel {
    background: transparent;
    color: @text;
}
QMessageBox {
    background-color: @base;
}
)CSS");
}

QString applyPalette(QString css, const Palette &palette) {
    css.replace(QStringLiteral("@base"), palette.base);
    css.replace(QStringLiteral("@mantle"), palette.mantle);
    css.replace(QStringLiteral("@crust"), palette.crust);
    css.replace(QStringLiteral("@text"), palette.text);
    css.replace(QStringLiteral("@subtext0"), palette.subtext0);
    css.replace(QStringLiteral("@overlay0"), palette.overlay0);
    css.replace(QStringLiteral("@surface0"), palette.surface0);
    css.replace(QStringLiteral("@surface1"), palette.surface1);
    css.replace(QStringLiteral("@surface2"), palette.surface2);
    css.replace(QStringLiteral("@blue"), palette.blue);
    css.replace(QStringLiteral("@green"), palette.green);
    css.replace(QStringLiteral("@red"), palette.red);
    css.replace(QStringLiteral("@yellow"), palette.yellow);
    css.replace(QStringLiteral("@peach"), palette.peach);
    css.replace(QStringLiteral("@mauve"), palette.mauve);
    css.replace(QStringLiteral("@lavender"), palette.lavender);
    css.replace(QStringLiteral("@sky"), palette.sky);
    css.replace(QStringLiteral("@sapphire"), palette.sapphire);
    css.replace(QStringLiteral("@rosewater"), palette.rosewater);
    css.replace(QStringLiteral("@successBg"), palette.successBg);
    css.replace(QStringLiteral("@hoverRow"), palette.hoverRow);
    return css;
}

} // namespace

const Palette &mochaPalette() {
    static const Palette palette = makeMocha();
    return palette;
}

const Palette &lattePalette() {
    static const Palette palette = makeLatte();
    return palette;
}

const Palette &darkPalette() {
    static const Palette palette = makeDark();
    return palette;
}

const Palette &lightPalette() {
    static const Palette palette = makeLight();
    return palette;
}

const Palette &paletteForTheme(const UiTheme theme) {
    switch (theme) {
    case UiTheme::Light:
        return lightPalette();
    case UiTheme::CatppuccinMocha:
        return mochaPalette();
    case UiTheme::CatppuccinLatte:
        return lattePalette();
    case UiTheme::Dark:
        break;
    }
    return darkPalette();
}

QString themeId(const UiTheme theme) {
    switch (theme) {
    case UiTheme::Light:
        return QStringLiteral("light");
    case UiTheme::CatppuccinMocha:
        return QStringLiteral("catppuccin-mocha");
    case UiTheme::CatppuccinLatte:
        return QStringLiteral("catppuccin-latte");
    case UiTheme::Dark:
        break;
    }
    return QStringLiteral("dark");
}

UiTheme themeFromId(const QString &id) {
    if (id.compare(QStringLiteral("light"), Qt::CaseInsensitive) == 0) {
        return UiTheme::Light;
    }
    if (id.compare(QStringLiteral("catppuccin-mocha"), Qt::CaseInsensitive) == 0) {
        return UiTheme::CatppuccinMocha;
    }
    if (id.compare(QStringLiteral("catppuccin-latte"), Qt::CaseInsensitive) == 0) {
        return UiTheme::CatppuccinLatte;
    }
    return UiTheme::Dark;
}

bool themeIsLight(const UiTheme theme) { return theme == UiTheme::Light || theme == UiTheme::CatppuccinLatte; }

QString themeStylesheet(const Palette &palette) { return applyPalette(cssTemplate(), palette); }

QPixmap themedPixmap(const QString &name, const QString &color, const int size) {
    qreal dpr = 1.0;
    if (QGuiApplication::primaryScreen() != nullptr) {
        dpr = QGuiApplication::primaryScreen()->devicePixelRatio();
    }
    const QString key = QStringLiteral("scampi-icon:%1:%2:%3:%4").arg(name, color).arg(size).arg(qRound(dpr * 100));
    QPixmap cached;
    if (QPixmapCache::find(key, &cached)) {
        return cached;
    }
    QFile file(QStringLiteral(":/icons/%1.svg").arg(name));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QByteArray svg = file.readAll();
    svg.replace("currentColor", color.toUtf8());
    QSvgRenderer renderer(svg);
    const int pixels = qMax(1, qRound(size * dpr));
    QPixmap pixmap(pixels, pixels);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    renderer.render(&painter);
    painter.end();
    pixmap.setDevicePixelRatio(dpr);
    QPixmapCache::insert(key, pixmap);
    return pixmap;
}

QIcon themedIcon(const QString &name, const QString &color, const int size) {
    return {themedPixmap(name, color, size)};
}
