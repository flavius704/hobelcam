// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QFile>
#include <QString>

#include <filesystem>

// Paths for private_dir.h, which knows no Qt, in the encoding Qt itself uses for file names.
namespace hobel::proto {

inline std::filesystem::path systemPath(const QString& path) {
#ifdef Q_OS_WIN
    return path.toStdWString();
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
