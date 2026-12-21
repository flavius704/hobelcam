// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <array>
#include <cstddef>
#include <vector>

namespace hobel::geom {

// Coefficients with the lowest power first.
template <std::size_t N> double evaluate(const std::array<double, N>& polynomial, double t) {
    double value = 0.0;
    for (std::size_t i = N; i-- > 0;)
        value = value * t + polynomial[i];
    return value;
}

// Where a polynomial changes sign between 0 and 1, in rising order. Between two
// neighbouring roots of its derivative it only rises or only falls, so halving the
// range finds every sign change. Touching zero without crossing it is not reported.
template <std::size_t N> std::vector<double> signChanges(const std::array<double, N>& polynomial) {
    std::vector<double> stops{0.0};
    if constexpr (N > 2) {
        std::array<double, N - 1> derivative{};
        for (std::size_t i = 1; i < N; ++i)
            derivative[i - 1] = polynomial[i] * static_cast<double>(i);
        for (double t : signChanges(derivative))
            stops.push_back(t);
    }
    stops.push_back(1.0);
    std::vector<double> found;
    for (std::size_t i = 1; i < stops.size(); ++i) {
        double low = stops[i - 1];
        double high = stops[i];
        const bool rises = evaluate(polynomial, high) > 0.0;
        if ((evaluate(polynomial, low) > 0.0) == rises)
            continue;
        while (true) {
            const double mid = 0.5 * (low + high);
            // Neighbouring numbers, or so close to zero that it no longer matters.
            constexpr double kClosest = 1e-18;
            if (mid <= low || mid >= high || high - low < kClosest)
                break;
            ((evaluate(polynomial, mid) > 0.0) == rises ? high : low) = mid;
        }
        found.push_back(0.5 * (low + high));
    }
    return found;
}

} // namespace hobel::geom
