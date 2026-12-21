// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/vec2.h"

#include <algorithm>
#include <limits>

namespace hobel::geom {

// Axis-aligned box. A new one is empty and grows with include().
struct Bounds {
    Vec2 min{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
    Vec2 max{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};

    friend constexpr bool operator==(const Bounds&, const Bounds&) = default;

    constexpr bool empty() const { return min.x > max.x; }
    // Zero for an empty box.
    constexpr double width() const { return empty() ? 0.0 : max.x - min.x; }
    constexpr double height() const { return empty() ? 0.0 : max.y - min.y; }

    constexpr void include(Vec2 p) {
        min = {std::min(min.x, p.x), std::min(min.y, p.y)};
        max = {std::max(max.x, p.x), std::max(max.y, p.y)};
    }
    constexpr void include(const Bounds& other) {
        if (!other.empty()) {
            include(other.min);
            include(other.max);
        }
    }
};

} // namespace hobel::geom
