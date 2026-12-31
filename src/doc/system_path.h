// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QUtf8StringView>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <system_error>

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

#ifdef Q_OS_WIN
// Whether Windows would store a file under this very name. It leaves out dots and blanks at the
// end, takes what follows a colon for a part of the file, and has names that are devices in every
// folder. Several names for one file would let two hosts open it, and other
// programs cannot reach a file that has such a name all the same.
inline bool isPlainName(const QString& name) {
    if (name == u"." || name == u"..")
        return true; // folders, which are refused as such
    if (name.endsWith(u'.') || name.endsWith(u' '))
        return false;
    if (std::ranges::any_of(
            name, [](QChar c) { return c < u' ' || QStringLiteral("<>:\"|?*\\").contains(c); }))
        return false;
    QString stem = name.section(u'.', 0, 0).toUpper();
    while (stem.endsWith(u' '))
        stem.chop(1);
    static const QStringList devices{QStringLiteral("CON"),    QStringLiteral("PRN"),
                                     QStringLiteral("AUX"),    QStringLiteral("NUL"),
                                     QStringLiteral("CONIN$"), QStringLiteral("CONOUT$")};
    if (devices.contains(stem))
        return false;
    // The small raised 1, 2 and 3 count as digits there.
    return stem.size() != 4 ||
           !(stem.startsWith(QLatin1StringView("COM")) ||
             stem.startsWith(QLatin1StringView("LPT"))) ||
           !QStringLiteral("123456789\u00b9\u00b2\u00b3").contains(stem.back());
}

// Whether Windows, and Qt there, take this path for the file that it names. The folders on the way
// exist already, so only what leads to another one matters: another system can have made one whose
// name ends with a dot, and next to it can be one without.
inline bool namesOneFile(const QString& path) {
    const QStringList names = QDir::fromNativeSeparators(path).split(u'/', Qt::SkipEmptyParts);
    return names.isEmpty() || (isPlainName(names.last()) &&
                               std::all_of(names.begin(), names.end() - 1, [](const QString& name) {
                                   return name == u"." || name == u".." ||
                                          !(name.endsWith(u'.') || name.endsWith(u' '));
                               }));
}
#endif

inline QString shownPath(const std::filesystem::path& path) {
#ifdef Q_OS_WIN
    return QString::fromStdWString(path.wstring());
#else
    return QFile::decodeName(path.c_str());
#endif
}

// On Unix the name of a file can be bytes that are no text. Qt puts another sign in their place,
// and that would be the name of another file.
inline bool isText([[maybe_unused]] const char* name) {
#ifdef Q_OS_WIN
    return true; // names are words there, and Qt keeps them as they are
#else
    return QUtf8StringView(name).isValidUtf8();
#endif
}

// For a path that comes from Qt, such as from a file dialog: whether it can stand for a file or
// folder whose name is no text. Another file can have the very name that is shown then.
inline bool isMistakable([[maybe_unused]] const QString& path) {
#ifndef Q_OS_WIN
    const std::filesystem::path whole = systemPath(path);
    for (std::filesystem::path at = whole; at.has_relative_path(); at = at.parent_path()) {
        const QString name = shownPath(at.filename());
        if (!name.contains(QChar::ReplacementCharacter))
            continue;
        std::error_code failed;
        const std::filesystem::path in = at.has_parent_path() ? at.parent_path() : ".";
        std::filesystem::directory_iterator entry(in, failed);
        for (; !failed && entry != std::filesystem::directory_iterator(); entry.increment(failed)) {
            const std::filesystem::path other = entry->path().filename();
            if (!isText(other.c_str()) && shownPath(other) == name)
                return true;
        }
    }
#endif
    return false;
}

// Whether the path means the same in every program. Qt takes "/a" and "C:a" for absolute on Windows
// too, but these depend on the drive, or the folder on it, that a program is working in.
inline bool isWholePath(const QString& path) {
#ifdef Q_OS_WIN
    const QString plain = QDir::fromNativeSeparators(path);
    return plain.startsWith(QLatin1StringView("//")) ||
           (plain.size() >= 3 && plain.at(0).isLetter() && plain.at(1) == u':' &&
            plain.at(2) == u'/');
#else
    return QDir::isAbsolutePath(path);
#endif
}

// Nothing if the folder is gone or its name cannot be told.
inline std::optional<QString> currentFolder() {
#ifdef Q_OS_WIN
    return QDir::currentPath();
#else
    std::error_code failed;
    const std::filesystem::path folder = std::filesystem::current_path(failed);
    if (failed || !isText(folder.c_str()))
        return std::nullopt;
    return shownPath(folder);
#endif
}

// Where a path leads after all links. Empty if nothing is there, nothing at all if the name of that
// place cannot be told.
inline std::optional<QString> behindLinks(const QString& path) {
#ifndef Q_OS_WIN
    std::error_code failed;
    const std::filesystem::path end = std::filesystem::canonical(systemPath(path), failed);
    if (!failed && !isText(end.c_str()))
        return std::nullopt;
#endif
    return QFileInfo(path).canonicalFilePath();
}

} // namespace hobel::doc
