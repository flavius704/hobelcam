// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QDir>
#include <QFile>
#include <QString>

#include <filesystem>

// Paths for private_dir.h, which knows no Qt, in the encoding Qt itself uses for file names.
namespace hobel::proto {

inline std::filesystem::path systemPath(const QString& path) {
#ifdef Q_OS_WIN
    // With this prefix Windows takes more than 260 characters, and every name as it is written.
    // It has to be a complete path then.
    const QString whole = QDir::toNativeSeparators(path);
    if (whole.startsWith(QLatin1StringView("\\\\?\\")) || !QDir::isAbsolutePath(path))
        return whole.toStdWString();
    if (whole.startsWith(QLatin1StringView("\\\\")))
        return (QStringLiteral("\\\\?\\UNC") + whole.sliced(1)).toStdWString();
    return (QStringLiteral("\\\\?\\") + whole).toStdWString();
#else
    return QFile::encodeName(path).toStdString();
#endif
}

inline QString shownPath(const std::filesystem::path& path) {
#ifdef Q_OS_WIN
    return QString::fromStdWString(path.wstring());
#else
    return QFile::decodeName(path.c_str());
#endif
}

} // namespace hobel::proto
