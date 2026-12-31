// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QEvent>
#include <QTimer>

namespace hobel::test {

// Whether it became true in time. QTest::qWaitFor() sleeps between two looks, so what goes back
// and forth, or comes in pieces of the size of the system's buffer, gets on by one step in ten
// milliseconds. Those buffers are 8 KiB on macOS.
template <typename Condition> bool waitUntil(Condition condition, int ms) {
    QTimer look;
    look.start(10);
    const QDeadlineTimer end(ms);
    while (!condition()) {
        if (end.hasExpired())
            return false;
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return true;
}

} // namespace hobel::test
