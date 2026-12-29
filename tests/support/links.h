// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <filesystem>
#include <system_error>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace hobel::test {

// What `ln -s to at` makes. QFile::link() makes a shortcut on Windows, which is a file like others.
[[nodiscard]] inline bool makeLink(const QString& to, const QString& at) {
#ifdef Q_OS_WIN
    // Newer than the headers of some compilers. With it a user needs no rights of an administrator
    // once the system is set to the mode for developers.
    constexpr DWORD kWithoutRights = 0x2;
    const bool isFolder = QFileInfo(QFileInfo(at).dir(), to).isDir();
    return CreateSymbolicLinkW(QDir::toNativeSeparators(at).toStdWString().c_str(),
                               QDir::toNativeSeparators(to).toStdWString().c_str(),
                               kWithoutRights | (isFolder ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0)) != 0;
#else
    return QFile::link(to, at);
#endif
}

// Windows lets only some users make links.
[[nodiscard]] inline bool canMakeLinks() {
    const QTemporaryDir dir;
    return dir.isValid() && makeLink(dir.path(), dir.filePath(QStringLiteral("link")));
}

// What `ln file name` makes: a second name of the same file.
[[nodiscard]] inline bool addName(const QString& file, const QString& name) {
    std::error_code failed;
    std::filesystem::create_hard_link(file.toStdU16String(), name.toStdU16String(), failed);
    return !failed;
}

} // namespace hobel::test
