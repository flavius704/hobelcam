// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>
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

// The same for a polynomial given by its Bernstein coefficients, which keep all digits
// near both 0 and 1. A place where it touches zero can be reported too.
template <std::size_t N>
std::vector<double> bernsteinSignChanges(const std::array<double, N>& polynomial) {
    struct Range {
        std::array<double, N> values;
        double from, to;
        int depth;
    };
    const auto halve = [](const Range& r) {
        Range left = r;
        Range right = r;
        left.to = right.from = 0.5 * (r.from + r.to);
        left.depth = right.depth = r.depth + 1;
        for (std::size_t i = 1; i < N; ++i) {
            for (std::size_t k = 0; k + i < N; ++k)
                right.values[k] = 0.5 * (right.values[k] + right.values[k + 1]);
            left.values[i] = right.values[0];
        }
        return std::pair{left, right};
    };
    // There are at most as many roots as changes of sign between the coefficients, and
    // exactly one if there is one such change.
    const auto changes = [](const Range& r) {
        int count = 0;
        double last = 0.0;
        for (double value : r.values) {
            if (value == 0.0)
                continue;
            count += last != 0.0 && (value > 0.0) != (last > 0.0);
            last = value;
        }
        return count;
    };

    constexpr int kDeepest = 52; // digits of a double
    std::vector<double> found;
    std::vector<Range> open{{polynomial, 0.0, 1.0, 0}};
    while (!open.empty()) {
        const Range range = open.back();
        open.pop_back();
        const int count = changes(range);
        if (count == 0)
            continue;
        if (range.depth >= kDeepest) {
            found.push_back(0.5 * (range.from + range.to));
            continue;
        }
        const auto [left, right] = halve(range);
        // A root exactly in the middle changes the sign in neither half.
        if (right.values.front() == 0.0 && changes(left) + changes(right) < count)
            found.push_back(left.to);
        open.push_back(right);
        open.push_back(left);
    }
    // A root in the middle of a range is found before those in its left half.
    std::sort(found.begin(), found.end());
    return found;
}

} // namespace hobel::geom
