#pragma once

#include <QString>

inline QString explorerFormatSize(const qint64 size) {
    if (size < 1024) {
        return QStringLiteral("%1 B").arg(size);
    }
    if (size < 1024LL * 1024) {
        return QStringLiteral("%1 KB").arg(size / 1024.0, 0, 'f', 1);
    }
    if (size < 1024LL * 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(size / 1024.0 / 1024.0, 0, 'f', 1);
    }
    if (size < 1024LL * 1024 * 1024 * 1024) {
        return QStringLiteral("%1 GB").arg(size / 1024.0 / 1024.0 / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1 TB").arg(size / 1024.0 / 1024.0 / 1024.0 / 1024.0, 0, 'f', 1);
}

inline QString explorerFormatSpeed(const qint64 bytesPerSecond) {
    if (bytesPerSecond <= 0) {
        return QStringLiteral("—");
    }
    return explorerFormatSize(bytesPerSecond) + QStringLiteral("/s");
}
