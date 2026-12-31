// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <cmath>
#include <cstddef>
#include <functional>

namespace hobel::geom {

// Long work asks this now and then, with the part of it that is done, from 0 to 1. If the answer
// is false, the work stops soon and has no result. An empty one is never asked.
using GoesOn = std::function<bool(double)>;

namespace detail {

// How far the whole is when `part` of one stretch of it is done. The end of a stretch is exactly
// where the next one begins: from + (to - from) can be a digit more, and the part would go back.
inline double partOfAll(double from, double to, double part) {
    return std::lerp(from, to, part);
}

// For work that is one stretch of a longer one. The original has to live as long as this.
inline GoesOn stretch(const GoesOn& goesOn, double from, double to) {
    if (!goesOn)
        return {};
    return [&goesOn, from, to](double part) { return goesOn(partOfAll(from, to, part)); };
}

// Asks after about as much work each time, as asking costs time too.
class Asking {
public:
    explicit Asking(const GoesOn& goesOn) : m_goesOn(goesOn) {}
    // It would keep a reference to something that is gone.
    explicit Asking(GoesOn&&) = delete;

    // From here on the parts are those of one stretch of the work.
    void begin(double from, double to) {
        m_from = from;
        m_to = to;
    }
    // `work` is the number of simple steps since the last call. One takes some nanoseconds.
    bool mayGoOn(double part, std::size_t work = 1) {
        m_work += work;
        if (m_work >= kAtOnce && m_goesOn && !m_isStopped) {
            m_work = 0;
            m_isStopped = !m_goesOn(partOfAll(m_from, m_to, part));
        }
        return !m_isStopped;
    }
    // For work that turns out to be too much.
    void stop() { m_isStopped = true; }
    bool isStopped() const { return m_isStopped; }

private:
    static constexpr std::size_t kAtOnce = 1'000'000;

    const GoesOn& m_goesOn;
    double m_from = 0.0;
    double m_to = 1.0;
    std::size_t m_work = 0;
    bool m_isStopped = false;
};

} // namespace detail

} // namespace hobel::geom
