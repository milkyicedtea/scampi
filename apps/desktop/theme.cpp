#include "theme.h"

#include <QColor>
#include <QFile>
#include <QGuiApplication>
#include <QPainter>
#include <QPixmapCache>
#include <QScreen>
#include <QSvgRenderer>

namespace {

Palette makeMocha() {
    return Palette{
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
    };
}

Palette makeLatte() {
    return Palette{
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
QWidget#sidebarHeader, QWidget#sidebarToolbar {
    background-color: @mantle;
}
QLabel#sidebarTitle {
    color: @text;
    font-size: 13px;
    font-weight: 700;
}
QPushButton#addButton {
    background-color: rgba(137, 180, 250, 0.14);
    color: @blue;
    border: none;
    border-radius: 7px;
    font-size: 16px;
    font-weight: 600;
    padding: 0;
}
QPushButton#addButton:hover {
    background-color: rgba(137, 180, 250, 0.28);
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
    color: @text;
    border: none;
    outline: none;
}
QTreeWidget::item,
QTreeWidget::item:selected,
QTreeWidget::item:hover {
    background-color: transparent;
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
QPushButton#filterButton {
    background: transparent;
    border: 1px solid @surface1;
    border-radius: 12px;
    color: @subtext0;
    font-size: 11px;
    font-weight: 600;
    padding: 2px 10px;
    min-width: 28px;
}
QPushButton#filterButton:hover {
    border-color: @surface2;
    color: @text;
}
QPushButton#filterButton:checked {
    background-color: rgba(137, 180, 250, 0.18);
    border-color: rgba(137, 180, 250, 0.42);
    color: @blue;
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
    background-color: @mantle;
    color: @text;
    border: 1px solid @surface0;
    padding: 4px 8px;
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

QString themeStylesheet(const Palette &palette) {
    return applyPalette(cssTemplate(), palette);
}

QPixmap themedPixmap(const QString &name, const QString &color, int size) {
    qreal dpr = 1.0;
    if (QGuiApplication::primaryScreen() != nullptr) {
        dpr = QGuiApplication::primaryScreen()->devicePixelRatio();
    }
    const QString key = QStringLiteral("scampi-icon:%1:%2:%3:%4")
                            .arg(name, color)
                            .arg(size)
                            .arg(qRound(dpr * 100));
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

QIcon themedIcon(const QString &name, const QString &color, int size) {
    return QIcon(themedPixmap(name, color, size));
}
