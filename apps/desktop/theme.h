#pragma once

#include <QIcon>
#include <QPixmap>
#include <QString>

struct Palette {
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
};

const Palette &mochaPalette();
const Palette &lattePalette();
QString themeStylesheet(const Palette &palette);
QPixmap themedPixmap(const QString &name, const QString &color, int size);
QIcon themedIcon(const QString &name, const QString &color, int size);
