// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/compare.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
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

// The sign of a polynomial at t, or 0 if the value is within the rounding error of
// evaluate(). That error is at most 2n·u·Σ|c_i|·t^i for degree n and unit roundoff u
// (Higham, Accuracy and Stability of Numerical Algorithms, section 5.1). A value
// inside it may have either sign, so it says nothing.
template <std::size_t N> int roundedSign(const std::array<double, N>& polynomial, double t) {
    double value = 0.0;
    double size = 0.0;
    for (std::size_t i = N; i-- > 0;) {
        value = value * t + polynomial[i];
        size = size * std::abs(t) + std::abs(polynomial[i]);
    }
    const double unit = 0.5 * std::numeric_limits<double>::epsilon();
    const double error = 2.0 * static_cast<double>(N) * unit * size;
    return isNothing(std::abs(value), error) ? 0 : (value > 0.0 ? 1 : -1);
}

// Where a polynomial changes sign inside 0 to 1, in rising order. It reports only sign
// changes, so callers may count them as crossings.
//
// Between two neighbouring sign changes of its derivative it only rises or only
// falls, so halving the range finds the one sign change there may be. Where the
// value at such a stop is within the rounding error, the sign on both sides
// decides: the same sign is a touch and gives nothing, opposite signs one crossing
// near the stop. So two roots closer together than about the square root of the
// rounding error read as a touch, and three as one crossing, as they would from the
// coefficients alone. A root within the
// rounding error of 0 or 1 is not inside, and is left to the caller.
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
    // The last stop with a sign, and its sign.
    std::size_t last = 0;
    int lastSign = roundedSign(polynomial, stops[0]);
    for (std::size_t i = 1; i < stops.size(); ++i) {
        const int sign = roundedSign(polynomial, stops[i]);
        if (sign == 0)
            continue;
        // The stops between, if any, are within the rounding error, and the polynomial
        // is monotone on each step, so halving ends up among them.
        if (lastSign != 0 && sign != lastSign) {
            double low = stops[last];
            double high = stops[i];
            const bool rises = sign > 0;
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
        last = i;
        lastSign = sign;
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
            if (isExactly(value, 0.0))
                continue;
            count += !isExactly(last, 0.0) && (value > 0.0) != (last > 0.0);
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
        if (isExactly(right.values.front(), 0.0) && changes(left) + changes(right) < count)
            found.push_back(left.to);
        open.push_back(right);
        open.push_back(left);
    }
    // A root in the middle of a range is found before those in its left half.
    std::sort(found.begin(), found.end());
    return found;
}

} // namespace hobel::geom
