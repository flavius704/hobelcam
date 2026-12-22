// SPDX-License-Identifier: EUPL-1.2
#include "io/disk.h"

#include <QFile>

#include <cerrno>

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

} // namespace hobel::io
