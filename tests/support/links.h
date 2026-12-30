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
#include <winioctl.h>

#include <string>
#include <vector>
#endif

namespace hobel::test {

// What `ln -s to at` makes. QFile::link() makes a shortcut on Windows, which is a file like others.
[[nodiscard]] inline bool makeLink(const QString& to, const QString& at) {
#ifdef Q_OS_WIN
    // Newer than the headers of some compilers. With it a user needs no rights of an administrator
    // once the system is set to the mode for developers.
    constexpr DWORD kWithoutRights = 0x2;
    const bool isFolder = QFileInfo(QFileInfo(at).dir(), to).isDir();
    QString target = QDir::toNativeSeparators(to);
    // Longer ones are only taken this way.
    if (target.size() >= MAX_PATH && QDir::isAbsolutePath(to))
        target.prepend(QStringLiteral("\\\\?\\"));
    return CreateSymbolicLinkW(QDir::toNativeSeparators(at).toStdWString().c_str(),
                               target.toStdWString().c_str(),
                               kWithoutRights | (isFolder ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0)) != 0;
#else
    return QFile::link(to, at);
#endif
}

// Windows lets only some users make links. Elsewhere a test has to fail if it cannot make one.
[[nodiscard]] inline bool canMakeLinks() {
#ifdef Q_OS_WIN
    const QTemporaryDir dir;
    return dir.isValid() && makeLink(dir.path(), dir.filePath(QStringLiteral("link")));
#else
    return true;
#endif
}

// What `ln file name` makes: a second name of the same file.
[[nodiscard]] inline bool addName(const QString& file, const QString& name) {
    std::error_code failed;
    std::filesystem::create_hard_link(file.toStdU16String(), name.toStdU16String(), failed);
    return !failed;
}

#ifdef Q_OS_WIN
// A folder on Windows that stands for another one. Unlike a link anybody may make it.
[[nodiscard]] inline bool makeJunction(const QString& to, const QString& at) {
    const std::wstring shown = QDir::toNativeSeparators(to).toStdWString();
    const std::wstring real = L"\\??\\" + shown;
    const std::wstring name = QDir::toNativeSeparators(at).toStdWString();
    // Tag, length and nothing. Then where the two names begin and how long they are, in bytes.
    const std::size_t realSize = real.size() * sizeof(wchar_t);
    const std::size_t shownSize = shown.size() * sizeof(wchar_t);
    std::vector<WORD> data{WORD(IO_REPARSE_TAG_MOUNT_POINT & 0xffff),
                           WORD(IO_REPARSE_TAG_MOUNT_POINT >> 16),
                           WORD(realSize + shownSize + 12),
                           0,
                           0,
                           WORD(realSize),
                           WORD(realSize + 2),
                           WORD(shownSize)};
    for (const std::wstring& each : {real, shown}) {
        data.insert(data.end(), each.begin(), each.end());
        data.push_back(0);
    }
    if (!::CreateDirectoryW(name.c_str(), nullptr))
        return false;
    HANDLE folder =
        ::CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (folder == INVALID_HANDLE_VALUE)
        return false;
    DWORD size = 0;
    const bool isDone =
        ::DeviceIoControl(folder, FSCTL_SET_REPARSE_POINT, data.data(),
                          DWORD(data.size() * sizeof(WORD)), nullptr, 0, &size, nullptr) != 0;
    ::CloseHandle(folder);
    return isDone;
}
#endif

} // namespace hobel::test
