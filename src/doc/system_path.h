// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <filesystem>

// Paths for std::filesystem and the system, in the encoding Qt itself uses for file names. Here
// because it is the one place that files, the protocol and the host all may use.
namespace hobel::doc {

inline std::filesystem::path systemPath(const QString& path) {
#ifdef Q_OS_WIN
    // With this prefix Windows takes more than 260 characters, and every name as it is written.
    // Nothing in it is interpreted then, so it has to be complete and without "..".
    if (path.isEmpty())
        return {};
    QString whole = QDir::toNativeSeparators(path);
    if (whole.startsWith(QLatin1StringView("\\\\?\\")))
        return whole.toStdWString();
    // Completing a path can change the names in it, so only where something is missing.
    const bool isComplete = whole.startsWith(QLatin1StringView("\\\\")) ||
                            whole.sliced(1).startsWith(QLatin1StringView(":\\"));
    whole = QDir::toNativeSeparators(
        QDir::cleanPath(isComplete ? path : QFileInfo(path).absoluteFilePath()));
    // Above the root is the root.
    while (whole.sliced(1).startsWith(QLatin1StringView(":\\..\\")))
        whole.remove(2, 3);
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

} // namespace hobel::doc
