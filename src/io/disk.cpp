// SPDX-License-Identifier: EUPL-1.2
#include "io/disk.h"

#include "doc/system_path.h"

#include <QFile>

#include <cerrno>
#include <filesystem>
#include <string>
#include <system_error>

#ifdef Q_OS_WIN
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace hobel::io {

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
    std::filesystem::rename(doc::systemPath(from), doc::systemPath(to), failed);
    if (failed)
        return QString::fromLocal8Bit(failed.message());
    return std::nullopt;
}

} // namespace hobel::io
