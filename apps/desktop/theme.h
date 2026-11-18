#pragma once

#include <array>
#include <cstdint>

#include <QIcon>
#include <QPixmap>
#include <QString>

enum class UiTheme {
    Dark,
    Light,
    CatppuccinMocha,
    CatppuccinLatte,
};

inline constexpr std::array<uint32_t, 16> StandardAnsiColors{
    0x000000, 0xcd0000, 0x00cd00, 0xcdcd00, 0x0000ee, 0xcd00cd,
    0x00cdcd, 0xe5e5e5, 0x7f7f7f, 0xff0000, 0x00ff00, 0xffff00,
    0x5c5cff, 0xff00ff, 0x00ffff, 0xffffff,
};

struct Palette {
    QString name;
    QString base;
    QString mantle;
    QString crust;
    QString text;
    QString subtext0;
    QString overlay0;
    QString surface0;
    QString surface1;
    QString surface2;
    QString blue;
    QString green;
    QString red;
    QString yellow;
    QString peach;
    QString mauve;
    QString lavender;
    QString sky;
    QString sapphire;
    QString rosewater;
    QString successBg;
    QString hoverRow;
    std::array<uint32_t, 16> ansi;
    uint32_t terminalForeground;
    uint32_t terminalBackground;
    uint32_t terminalCursor;
};

const Palette &darkPalette();
const Palette &lightPalette();
const Palette &mochaPalette();
const Palette &lattePalette();
const Palette &paletteForTheme(UiTheme theme);
UiTheme themeFromId(const QString &id);
QString themeId(UiTheme theme);
bool themeIsLight(UiTheme theme);

QString themeStylesheet(const Palette &palette);
QPixmap themedPixmap(const QString &name, const QString &color, int size);
QIcon themedIcon(const QString &name, const QString &color, int size);
