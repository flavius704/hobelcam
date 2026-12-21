// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/vec2.h"

#include <optional>

namespace hobel::geom {

// Maps p to (a x + c y + e, b x + d y + f), the same order as SVG's matrix().
struct Transform {
    double a = 1.0, b = 0.0, c = 0.0, d = 1.0, e = 0.0, f = 0.0;

    friend constexpr bool operator==(const Transform&, const Transform&) = default;

    static constexpr Transform translation(Vec2 by) { return {1, 0, 0, 1, by.x, by.y}; }
    // Quarter turns are exact, so a rectangle turned by 90 degrees stays a rectangle.
    static Transform rotationDegrees(double degrees, Vec2 about = {});
    static constexpr Transform scaling(double sx, double sy, Vec2 about = {}) {
        return {sx, 0, 0, sy, about.x - sx * about.x, about.y - sy * about.y};
    }

    constexpr Vec2 operator()(Vec2 p) const {
        return {a * p.x + c * p.y + e, b * p.x + d * p.y + f};
    }
    // Without the translation.
    constexpr Vec2 applyToVector(Vec2 v) const { return {a * v.x + c * v.y, b * v.x + d * v.y}; }

    // Negative when the transform mirrors.
    constexpr double determinant() const { return a * d - b * c; }
    // The most that any length grows.
    double largestScale() const;
    // True when circles stay circles: moving, rotating, mirroring and uniform scaling.
    bool keepsCircles() const;
    // Nothing when the transform flattens everything to a line or a point.
    std::optional<Transform> inverse() const;
};

// The transform that applies `first` and then `second`.
constexpr Transform compose(const Transform& second, const Transform& first) {
    const Vec2 x = second.applyToVector({first.a, first.b});
    const Vec2 y = second.applyToVector({first.c, first.d});
    const Vec2 o = second({first.e, first.f});
    return {x.x, x.y, y.x, y.y, o.x, o.y};
}

} // namespace hobel::geom
