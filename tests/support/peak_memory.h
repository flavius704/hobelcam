// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QFile>
#include <QTest>

#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace hobel::test {

// The most this program has had at once, in MiB. 0 where it is not known.
inline qint64 peakMemory() {
    QFile status(QStringLiteral("/proc/self/status"));
    if (status.open(QIODevice::ReadOnly))
        for (const QByteArray& line : status.readAll().split('\n'))
            if (line.startsWith("VmHWM:"))
                return line.sliced(6).simplified().split(' ').front().toLongLong() / 1024;
    return 0;
}

// Forgets what the tests before this one have taken, and says what is in use now. Otherwise the
// highest of them would hide what comes next, and it would depend on the part which they are.
// Where that cannot be done, the test counts as skipped: it goes on, and too much is still a fault,
// but that it passes would say little.
inline qint64 peakFromNow() {
#ifdef __GLIBC__
    ::malloc_trim(0); // what is free but kept would hide as much of what comes next
#endif
#ifdef Q_OS_LINUX
    QFile clear(QStringLiteral("/proc/self/clear_refs"));
    if (!clear.open(QIODevice::WriteOnly | QIODevice::Unbuffered) || clear.write("5") != 1)
        QTest::qSkip("The highest use of memory cannot be reset.", __FILE__, __LINE__);
#endif
    return peakMemory();
}

} // namespace hobel::test
