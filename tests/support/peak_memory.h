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

// Forgets what the tests before this one have taken, and is what is in use now, in MiB. Otherwise
// the highest of them would hide what comes next, and it would depend on the part which they are.
// Where that cannot be done, a test that passes would say little, so it counts as skipped. Only at
// its end, as Qt no longer counts what fails after that. So this must live as long as the checks.
class PeakFromNow {
public:
    PeakFromNow() {
#ifdef __GLIBC__
        ::malloc_trim(0); // what is free but kept would hide as much of what comes next
#endif
#ifdef Q_OS_LINUX
        QFile clear(QStringLiteral("/proc/self/clear_refs"));
        m_isReset =
            clear.open(QIODevice::WriteOnly | QIODevice::Unbuffered) && clear.write("5") == 1;
#endif
        m_before = peakMemory();
    }
    ~PeakFromNow() {
        if (!m_isReset && !QTest::currentTestFailed())
            QTest::qSkip("The highest use of memory cannot be reset.", __FILE__, __LINE__);
    }
    Q_DISABLE_COPY_MOVE(PeakFromNow)

    operator qint64() const { return m_before; }

private:
    bool m_isReset = true;
    qint64 m_before = 0;
};

} // namespace hobel::test
