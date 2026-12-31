// SPDX-License-Identifier: EUPL-1.2
#include "geom/shapes.h"

#include "geom/compare.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace hobel::geom {

namespace {

// The .hbl limit on polygon vertices and star tips.
constexpr int kMostCorners = 10000;

bool finite(std::initializer_list<double> values) {
    return std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); });
}

// The bulge of an arc over `degrees`.
double bulgeOf(double degrees) {
    return std::tan(degrees * std::numbers::pi / 720.0);
}

// The points of a polygon or star: `count` of them evenly spaced from `angle`, the
// i-th at radiusOf(i) from the centre.
template <typename RadiusOf>
std::optional<Contour> around(Vec2 centre, int count, double angle, RadiusOf radiusOf) {
    const auto pointAt = [&](int i) {
        return centre + directionDegrees(angle + 360.0 * i / count) * radiusOf(i);
    };
    ContourBuilder builder(pointAt(0));
    for (int i = 1; i < count; ++i)
        builder.lineTo(pointAt(i));
    return builder.close();
}

} // namespace

Vec2 directionDegrees(double degrees) {
    // The remainder is exact, so 90, 450 and -270 all give (0, 1) exactly.
    const double turn = std::remainder(degrees, 360.0);
    if (isExactly(turn, 0.0))
        return {1.0, 0.0};
    if (isExactly(std::abs(turn), 90.0))
        return {0.0, turn > 0.0 ? 1.0 : -1.0};
    if (isExactly(std::abs(turn), 180.0))
        return {-1.0, 0.0};
    const double radians = turn * std::numbers::pi / 180.0;
    return {std::cos(radians), std::sin(radians)};
}

std::optional<Contour> rectangleOutline(Vec2 corner, double width, double height, double radius) {
    if (!finite({corner.x, corner.y, width, height, radius}) || !(width > 0.0) || !(height > 0.0) ||
        !(radius >= 0.0) || isMore(radius, 0.5 * std::min(width, height)))
        return std::nullopt;
    radius = std::min(radius, 0.5 * std::min(width, height));
    const double left = corner.x;
    const double bottom = corner.y;
    const double right = left + width;
    const double top = bottom + height;
    if (isNothing(radius)) {
        return ContourBuilder(corner)
            .lineTo({right, bottom})
            .lineTo({right, top})
            .lineTo({left, top})
            .close();
    }
    const double quarter = bulgeOf(90.0);
    ContourBuilder builder({left + radius, bottom});
    Vec2 at{left + radius, bottom};
    // A side as long as the two radii together has nothing between its arcs.
    const auto side = [&](Vec2 to) {
        if (!isSame(at, to))
            builder.lineTo(to);
        at = to;
    };
    const auto round = [&](Vec2 to) {
        builder.arcTo(to, quarter);
        at = to;
    };
    side({right - radius, bottom});
    round({right, bottom + radius});
    side({right, top - radius});
    round({right - radius, top});
    side({left + radius, top});
    round({left, top - radius});
    side({left, bottom + radius});
    // The last arc must end exactly at the start.
    builder.arcTo({left + radius, bottom}, quarter);
    return builder.close();
}

std::optional<Contour> ellipseOutline(Vec2 centre, double rx, double ry, const Transform& matrix) {
    if (!finite({centre.x, centre.y, rx, ry}) || !(rx > 0.0) || !(ry > 0.0))
        return std::nullopt;
    // As a share, not as a length: `matrix` may enlarge the difference as much as it likes.
    if (isSame(rx, ry, tol::kCircleDistortion * std::max(rx, ry))) {
        const auto circle = ContourBuilder({centre.x + rx, centre.y})
                                .arcTo({centre.x - rx, centre.y}, 1.0)
                                .arcTo({centre.x + rx, centre.y}, 1.0)
                                .close();
        // No contour if it is so small and far away that it rounds to a point.
        return circle ? std::optional(circle->transformed(matrix)) : std::nullopt;
    }
    // The unit circle stretched: Segment::transformed() picks enough cubics for the
    // tolerance at the larger radius.
    static const auto circle = ellipseOutline({}, 1.0, 1.0);
    const Transform stretch = compose(Transform::translation(centre), Transform::scaling(rx, ry));
    return circle->transformed(compose(matrix, stretch));
}

std::optional<Contour> polygonOutline(Vec2 centre, double radius, int vertices, double angle) {
    if (!finite({centre.x, centre.y, radius, angle}) || !(radius > 0.0) || vertices < 3 ||
        vertices > kMostCorners)
        return std::nullopt;
    return around(centre, vertices, angle, [radius](int) { return radius; });
}

std::optional<Contour> starOutline(Vec2 centre, double outer, double inner, int tips,
                                   double angle) {
    if (!finite({centre.x, centre.y, outer, inner, angle}) || !(inner > 0.0) || !(outer > inner) ||
        tips < 3 || tips > kMostCorners)
        return std::nullopt;
    return around(centre, 2 * tips, angle,
                  [outer, inner](int i) { return i % 2 == 0 ? outer : inner; });
}

std::optional<Contour> arcPath(Vec2 centre, double radius, double start, double sweep) {
    if (!finite({centre.x, centre.y, radius, start, sweep}) || !(radius > 0.0) ||
        isExactly(sweep, 0.0) || !isExactlyLess(std::abs(sweep), 360.0))
        return std::nullopt;
    const auto pointAt = [&](double degrees) {
        return centre + directionDegrees(degrees) * radius;
    };
    ContourBuilder builder(pointAt(start));
    // A bulge grows without limit towards a full turn; two halves keep it at most 1. Half a turn
    // whose angle was worked out can be more by its last digit, and stays one arc.
    const double over = (std::abs(sweep) - 180.0) * std::numbers::pi / 180.0;
    if (isSomething(over, tol::kSameWay) || isSomething(over * radius))
        builder.arcTo(pointAt(start + 0.5 * sweep), bulgeOf(0.5 * sweep))
            .arcTo(pointAt(start + sweep), bulgeOf(0.5 * sweep));
    else
        builder.arcTo(pointAt(start + sweep), std::clamp(bulgeOf(sweep), -1.0, 1.0));
    return builder.open();
}

} // namespace hobel::geom
