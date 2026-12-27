// SPDX-License-Identifier: EUPL-1.2
#include "io/disk.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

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
namespace {

std::filesystem::path pathOf(const QString& path) {
#ifdef Q_OS_WIN
    // Only this way Windows takes more than 260 characters. Nothing in it is interpreted then, so
    // it has to be complete.
    const QString whole =
        QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    if (whole.startsWith(QLatin1StringView("\\\\?\\")))
        return whole.toStdWString();
    if (whole.startsWith(QLatin1StringView("\\\\")))
        return (QStringLiteral("\\\\?\\UNC") + whole.sliced(1)).toStdWString();
    return (QStringLiteral("\\\\?\\") + whole).toStdWString();
#else
    return QFileInfo(path).filesystemFilePath();
#endif
}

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
    std::filesystem::rename(pathOf(from), pathOf(to), failed);
    if (failed)
        return QString::fromLocal8Bit(failed.message());
    return std::nullopt;
}

} // namespace hobel::io
