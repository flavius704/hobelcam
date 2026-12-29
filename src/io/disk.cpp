// SPDX-License-Identifier: EUPL-1.2
#include "io/disk.h"

#include "doc/system_path.h"

#include <QFile>
#include <QFileInfo>

#include <cerrno>
#include <filesystem>
#include <string>
#include <system_error>

#ifdef Q_OS_WIN
#include <io.h>
#include <qt_windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace hobel::io {

namespace {

#ifdef Q_OS_WIN
// Until it works, or is refused for another reason than that somebody has the file open. The system
// says "access denied" for that too, so a file without rights takes as long. Asks the system
// itself, as the functions of the standard library do not always tell which error it was.
template <typename Attempt> std::error_code whileInUse(const Attempt& attempt) {
    constexpr int kTries = 100;
    constexpr DWORD kPause = 20; // ms
    for (int i = 0;; ++i) {
        if (attempt() != 0)
            return {};
        const DWORD why = ::GetLastError();
        const bool isInUse = why == ERROR_ACCESS_DENIED || why == ERROR_SHARING_VIOLATION ||
                             why == ERROR_LOCK_VIOLATION;
        if (!isInUse || i == kTries)
            return {static_cast<int>(why), std::system_category()};
        ::Sleep(kPause);
    }
}

std::error_code move(const QString& from, const QString& to, DWORD how) {
    const std::filesystem::path old = doc::systemPath(from);
    const std::filesystem::path place = doc::systemPath(to);
    return whileInUse([&] { return ::MoveFileExW(old.c_str(), place.c_str(), how); });
}
#endif

} // namespace

bool syncToDisk(int descriptor) {
#if defined(Q_OS_WIN)
    return _commit(descriptor) == 0;
#else
#if defined(Q_OS_MACOS)
    // fsync() leaves the bytes in the cache of the drive there.
    if (fcntl(descriptor, F_FULLFSYNC) == 0)
        return true;
#endif
    return fsync(descriptor) == 0 || errno == EINVAL || errno == ENOTSUP;
#endif
}

void syncFolder(const QString& folder) {
#ifdef Q_OS_WIN
    Q_UNUSED(folder); // folders cannot be flushed there
#else
    const int descriptor =
        open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0)
        return;
    (void)syncToDisk(descriptor);
    ::close(descriptor);
#endif
}

qsizetype longestName(const QString& folder) {
    constexpr qsizetype kUsual = 255;
#ifdef Q_OS_WIN
    Q_UNUSED(folder); // all the usual ones there are alike
    return kUsual;
#else
    const long most = pathconf(QFile::encodeName(folder).constData(), _PC_NAME_MAX);
    return most > 0 ? qsizetype(most) : kUsual;
#endif
}

qsizetype nameLength(const QString& name) {
#ifdef Q_OS_WIN
    // Not in UTF-16 units, as a disk there may be a folder of a system that counts bytes.
    return name.toUtf8().size();
#else
    return QFile::encodeName(name).size();
#endif
}

std::optional<QString> replaceFile(const QString& from, const QString& to) {
    std::error_code failed;
#ifdef Q_OS_WIN
    failed = move(from, to, MOVEFILE_REPLACE_EXISTING);
#else
    std::filesystem::rename(doc::systemPath(from), doc::systemPath(to), failed);
#endif
    if (failed)
        return QString::fromLocal8Bit(failed.message());
    return std::nullopt;
}

bool moveToFreeName(const QString& from, const QString& to) {
#ifdef Q_OS_WIN
    return !move(from, to, 0);
#else
    if (QFileInfo::exists(to) || QFileInfo(to).isSymLink())
        return false;
    return !replaceFile(from, to);
#endif
}

bool removeFile(const QString& path) {
#ifdef Q_OS_WIN
    const std::filesystem::path file = doc::systemPath(path);
    const std::error_code failed = whileInUse([&] { return ::DeleteFileW(file.c_str()); });
    return !failed || failed.value() == ERROR_FILE_NOT_FOUND ||
           failed.value() == ERROR_PATH_NOT_FOUND;
#else
    return ::unlink(QFile::encodeName(path).constData()) == 0 || errno == ENOENT;
#endif
}

} // namespace hobel::io
