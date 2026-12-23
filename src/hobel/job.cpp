// SPDX-License-Identifier: EUPL-1.2
#include "hobel/job.h"

#include <algorithm>
#include <cmath>

namespace hobel::host {

bool Job::cancel(proto::Role by) {
    State state = m_state.load(std::memory_order_acquire);
    if (state != State::Open)
        return state == State::Cancelled; // by whoever came first
    m_by = by;
    return m_state.compare_exchange_strong(state, State::Cancelled, std::memory_order_acq_rel);
}

std::optional<proto::Role> Job::cancelledBy() const {
    if (m_state.load(std::memory_order_acquire) != State::Cancelled)
        return std::nullopt;
    return m_by;
}

bool Job::close() {
    State state = State::Open;
    m_state.compare_exchange_strong(state, State::Closed, std::memory_order_acq_rel);
    return state != State::Cancelled;
}

void Job::report(std::optional<double> fraction, const QString& message) {
    if (fraction)
        fraction = std::isfinite(*fraction) ? std::optional(std::clamp(*fraction, 0.0, 1.0))
                                            : std::nullopt;
    const std::lock_guard lock(m_mutex);
    m_progress = {fraction, message};
}

Job::Progress Job::progress() const {
    const std::lock_guard lock(m_mutex);
    return m_progress;
}

} // namespace hobel::host
