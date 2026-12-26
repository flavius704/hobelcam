// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QtTypes>

#include <ctime>

namespace hobel::test {

// The time this program itself has computed, in milliseconds. For limits on how much work something
// may be: by the clock on the wall they fail when other programs keep the computer busy. Not for
// anything that waits, for another program or for a timer, because waiting does not count here.
// On Windows std::clock() is the clock on the wall, so there it is no better than QElapsedTimer.
class WorkTimer {
public:
    qint64 elapsed() const {
        return qint64(double(std::clock() - m_start) * 1000.0 / CLOCKS_PER_SEC);
    }

private:
    const std::clock_t m_start = std::clock();
};

} // namespace hobel::test
