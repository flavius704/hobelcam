// SPDX-License-Identifier: EUPL-1.2
#include "geom/transform.h"

#include "geom/compare.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace hobel::geom {

Transform Transform::rotationDegrees(double degrees, Vec2 about) {
    // The remainder is exact, so 90, 450 and -270 all take the same branch.
    const double turn = std::remainder(degrees, 360.0);
    double cosine = 0.0;
    double sine = 0.0;
    if (isExactly(turn, 0.0)) {
        cosine = 1.0;
    } else if (isExactly(std::abs(turn), 90.0)) {
        sine = turn > 0.0 ? 1.0 : -1.0;
    } else if (isExactly(std::abs(turn), 180.0)) {
        cosine = -1.0;
    } else {
        cosine = std::cos(turn * std::numbers::pi / 180.0);
        sine = std::sin(turn * std::numbers::pi / 180.0);
    }
    return {cosine,
            sine,
            -sine,
            cosine,
            about.x - (cosine * about.x - sine * about.y),
            about.y - (sine * about.x + cosine * about.y)};
}

double Transform::largestScale() const {
    // Largest singular value, written as the sum of the uniform and the
    // stretching part of the matrix.
    const double uniform = std::hypot(a + d, b - c);
    const double stretch = std::hypot(a - d, b + c);
    return 0.5 * (uniform + stretch);
}

bool Transform::keepsCircles() const {
    const double uniform = std::hypot(a + d, b - c);
    const double stretch = std::hypot(a - d, b + c);
    // One of the two vanishes: stretch without mirroring, uniform with it.
    return isNothing(std::min(uniform, stretch),
                     tol::kCircleDistortion * std::max(uniform, stretch));
}

std::optional<Transform> Transform::inverse() const {
    const double det = determinant();
    const double scale = largestScale();
    if (!isSomething(std::abs(det), tol::kFlattened * scale * scale))
        return std::nullopt;
    Transform result{d / det, -b / det, -c / det, a / det, 0.0, 0.0};
    const Vec2 origin = result.applyToVector({e, f});
    result.e = -origin.x;
    result.f = -origin.y;
    return result;
}

} // namespace hobel::geom
