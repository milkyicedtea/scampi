#include "terminal_schemes.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace {

constexpr auto SchemeDirectory = ":/resources/color-schemes";

// "#rrggbb" or "#rgb"; anything else becomes black.
uint32_t parseColor(const QString &value) {
    const QColor color(value);
    return color.isValid() ? (color.rgb() & 0xffffffu) : 0u;
}

void warnInvalid(const QString &path, const QString &reason) {
    qWarning("terminal color schemes: %s: %s", qPrintable(path),
             qPrintable(reason));
}

QVector<TerminalScheme> loadSchemes() {
    QVector<TerminalScheme> schemes;
    const QDir directory(QString::fromLatin1(SchemeDirectory));
    if (!directory.exists()) {
        qWarning("terminal color schemes: cannot open %s", SchemeDirectory);
        return schemes;
    }
    const QFileInfoList files = directory.entryInfoList(
        QStringList{QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    schemes.reserve(files.size());
    for (const QFileInfo &info : files) {
        const QString path = info.filePath();
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            warnInvalid(path, QStringLiteral("cannot open file"));
            continue;
        }
        QJsonParseError error{};
        const QJsonDocument document =
            QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError) {
            warnInvalid(path, error.errorString());
            continue;
        }
        if (!document.isObject()) {
            warnInvalid(path, QStringLiteral("expected a JSON object"));
            continue;
        }
        const QJsonObject object = document.object();
        const QJsonArray ansi = object.value(QStringLiteral("ansi")).toArray();
        if (ansi.size() != 16) {
            warnInvalid(path, QStringLiteral("expected 16 ANSI colors"));
            continue;
        }
        TerminalScheme scheme;
        scheme.name = object.value(QStringLiteral("name")).toString();
        scheme.author = object.value(QStringLiteral("author")).toString();
        if (scheme.name.isEmpty()) {
            warnInvalid(path, QStringLiteral("missing name"));
            continue;
        }
        for (int i = 0; i < 16; ++i) {
            scheme.ansi[static_cast<size_t>(i)] =
                parseColor(ansi.at(i).toString());
        }
        scheme.foreground =
            parseColor(object.value(QStringLiteral("foreground")).toString());
        scheme.background =
            parseColor(object.value(QStringLiteral("background")).toString());
        scheme.cursor =
            parseColor(object.value(QStringLiteral("cursor")).toString());
        schemes.append(scheme);
    }
    std::sort(schemes.begin(), schemes.end(),
              [](const TerminalScheme &a, const TerminalScheme &b) {
                  const int order =
                      QString::compare(a.name, b.name, Qt::CaseInsensitive);
                  return order != 0 ? order < 0 : a.name < b.name;
              });
    return schemes;
}

} // namespace

const QVector<TerminalScheme> &terminalSchemes() {
    static const QVector<TerminalScheme> schemes = loadSchemes();
    return schemes;
}

const TerminalScheme *findTerminalScheme(const QString &name) {
    if (name.isEmpty()) {
        return nullptr;
    }
    for (const TerminalScheme &scheme : terminalSchemes()) {
        if (scheme.name == name) {
            return &scheme;
        }
    }
    return nullptr;
}
