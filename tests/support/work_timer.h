// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <ctime>

namespace hobel::test {

// With the sanitizers the same work takes ten to twenty times as long. Where that is too long for a
// test, it takes fewer samples then. The normal build takes them all.
#if defined(__SANITIZE_ADDRESS__)
inline constexpr bool kIsSanitized = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
inline constexpr bool kIsSanitized = true;
#else
inline constexpr bool kIsSanitized = false;
#endif
#else
inline constexpr bool kIsSanitized = false;
#endif

// The time this program itself has computed, in milliseconds. For limits on how much work something
// may be: by the clock on the wall they fail when other programs keep the computer busy. Not for
// anything that waits, for another program or for a timer, because waiting does not count here.
// The limits are those of the normal build. With the sanitizers they say little about the work, and
// are ten times as long.
// On Windows std::clock() is the clock on the wall, so there it is no better than QElapsedTimer.
class WorkTimer {
public:
    long long elapsed() const { // qint64, also for tests without Qt
        return static_cast<long long>(double(std::clock() - m_start) * 1000.0 / CLOCKS_PER_SEC);
    }

    bool isWithin(long long limit) const { return elapsed() < (kIsSanitized ? 10 : 1) * limit; }

private:
    const std::clock_t m_start = std::clock();
};

} // namespace hobel::test
