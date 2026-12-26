// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for offsets beside a cubic with a very short handle, as files with
// rounded coordinates have them. With round corners the outline of the result lies the
// distance from the source, wherever the short handle points. Distances are measured
// here, against short lines along the source.
#include "geom/offset.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace hobel::geom;

namespace {

int failures = 0;

double toLine(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 along = b - a;
    const double square = dot(along, along);
    const double t = square > 0.0 ? std::clamp(dot(p - a, along) / square, 0.0, 1.0) : 0.0;
    return distance(p, a + along * t);
}

// Points along the source, close enough together that the lines between them are off by
// far less than the tolerance.
std::vector<Vec2> pointsAlong(const Contour& contour) {
    std::vector<Vec2> points;
    for (const Segment& s : contour.segments()) {
        const int steps = s.kind() == Segment::Kind::Line ? 1 : 2000;
        for (int i = 0; i < steps; ++i)
            points.push_back(s.pointAt(double(i) / steps));
    }
    points.push_back(contour.end());
    return points;
}

double toOutline(Vec2 p, const std::vector<Vec2>& source) {
    double best = std::numeric_limits<double>::infinity();
    for (std::size_t i = 1; i < source.size(); ++i)
        best = std::min(best, toLine(p, source[i - 1], source[i]));
    return best;
}

// The outlines used here are simple and thick, so every distance gives one contour.
void check(const char* name, const Contour& source, double d, OffsetCorners corners) {
    const auto result = offset({{source}, {}}, d, corners);
    const char* kind = corners == OffsetCorners::Round   ? "round"
                       : corners == OffsetCorners::Sharp ? "sharp"
                                                         : "bevel";
    if (!result) {
        ++failures;
        std::printf("FAIL %s, %s, %g: refused\n", name, kind, d);
        return;
    }
    if (result->size() != 1) {
        ++failures;
        std::printf("FAIL %s, %s, %g: %zu contours\n", name, kind, d, result->size());
    }
    if (corners != OffsetCorners::Round)
        return;
    const std::vector<Vec2> along = pointsAlong(source);
    double worst = 0.0;
    Vec2 where;
    for (const Contour& contour : *result) {
        for (const Segment& s : contour.segments()) {
            for (const double t : {0.0, 0.25, 0.5, 0.75}) {
                const double off = std::abs(toOutline(s.pointAt(t), along) - std::abs(d));
                if (off > worst) {
                    worst = off;
                    where = s.pointAt(t);
                }
            }
        }
    }
    // A tenth more for the short lines of this check and the rounding.
    if (worst > 1.1 * tol::kCurve) {
        ++failures;
        std::printf("FAIL %s, %s, %g: off by %.4g at (%.4f, %.4f)\n", name, kind, d, worst, where.x,
                    where.y);
    }
}

void checkAll(const char* name, const Contour& source, double d) {
    for (const auto corners : {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel})
        check(name, source, d, corners);
}

// A plate with an arched top. The corner at (0, 60) opens by about 146 degrees or 90,
// and the last handle points in every direction.
void plates() {
    const Vec2 corner{0, 60};
    for (const double length : {0.1, 0.01, 0.001}) {
        for (int i = 0; i < 20; ++i) {
            // Four of them straight along the axes, where the directions reported at the corner
            // go on smoothly or turn back exactly.
            const double angle = 0.4 * i;
            const Vec2 straight[] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
            const Vec2 handle =
                (i < 4 ? straight[i] : Vec2{std::cos(angle), std::sin(angle)}) * length;
            const Contour ends = *ContourBuilder({0, 0})
                                      .lineTo({100, 0})
                                      .lineTo({100, 60})
                                      .cubicTo({70, 80}, corner + handle, corner)
                                      .close();
            const Contour starts = *ContourBuilder({0, 0})
                                        .lineTo({100, 0})
                                        .lineTo({100, 60})
                                        .lineTo(corner)
                                        .cubicTo(corner + handle, {-20, 30}, {0, 0})
                                        .close();
            check("plate, handle at the end", ends, 3.0, OffsetCorners::Round);
            check("plate, handle at the start", starts, 3.0, OffsetCorners::Round);
        }
    }
    // The handle to the left, where nothing is unusual at the corner itself.
    for (const Vec2 handle : {Vec2{-0.1, 0}, Vec2{-0.01, 0}, Vec2{-0.001, 0}, Vec2{-0.02, 0.02}}) {
        const Contour plate = *ContourBuilder({0, 0})
                                   .lineTo({100, 0})
                                   .lineTo({100, 60})
                                   .cubicTo({70, 80}, corner + handle, corner)
                                   .close();
        checkAll("plate, handle to the left", plate, 3.0);
        checkAll("plate, handle to the left", plate, -3.0);
    }
}

// The curve arrives at (6.123, 7.654) going up and turns round within its last 0.001.
void hookAtTheEnd() {
    const Contour shape = *ContourBuilder({-0.918, -6.592})
                               .cubicTo({-0.917, -6.592}, {4.471, -1.674}, {2.637, -3.259})
                               .arcTo({6.714, -2.892}, 0.55444650535716178)
                               .cubicTo({3.134, 1.068}, {6.123, 7.655}, {6.123, 7.654})
                               .cubicTo({6.124, 7.653}, {3.368, 8.959}, {-0.575, 6.765})
                               .lineTo({-7.49, 6.354})
                               .cubicTo({-7.489, 6.353}, {-7.847, 3.953}, {-7.803, -3.494})
                               .arcTo({-0.918, -6.592}, -0.34204694643733635)
                               .close();
    check("hook at the end", shape, 0.298304, OffsetCorners::Round);
}

// Coordinates rounded to 0.001, so that some handles are about that long.
void roundedCoordinates() {
    const Contour shape = *ContourBuilder({-5.068, -6.408})
                               .cubicTo({-5.069, -6.409}, {-4.754, -1.72}, {-4.755, -1.721})
                               .cubicTo({-4.754, -1.722}, {-3.326, 2.052}, {-7.813, 5.464})
                               .cubicTo({-7.812, 5.464}, {0.406, 9.871}, {0.69, 6.199})
                               .lineTo({6.706, 3.596})
                               .cubicTo({6.706, 3.597}, {7.536, 1.807}, {7.368, -0.596})
                               .arcTo({1.447, -3.881}, -0.040917652689220541)
                               .close();
    for (const auto corners : {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel}) {
        if (!offset({{shape}, {}}, -1.1065255999402248, corners)) {
            ++failures;
            std::printf("FAIL rounded coordinates: refused\n");
        }
    }
}

} // namespace

int main() {
    plates();
    hookAtTheEnd();
    roundedCoordinates();
    if (failures == 0)
        std::puts("review_offset_handles: all passed");
    return failures == 0 ? 0 : 1;
}
