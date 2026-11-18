#pragma once

#include <array>
#include <cstdint>

#include <QString>
#include <QVector>

// One terminal color scheme, independent of the UI theme. The data comes from
// WezTerm's color scheme collection (iTerm2-Color-Schemes, Gogh, base16).
struct TerminalScheme {
    QString name;
    QString author;
    // Normal colors 0-7 followed by bright colors 8-15.
    std::array<uint32_t, 16> ansi;
    uint32_t foreground;
    uint32_t background;
    uint32_t cursor;
};

// All bundled schemes, sorted by name. Parsed once from the resource.
const QVector<TerminalScheme> &terminalSchemes();

// Case-sensitive lookup by the name stored in the settings, nullptr when the
// scheme is unknown.
const TerminalScheme *findTerminalScheme(const QString &name);
