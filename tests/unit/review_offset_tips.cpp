// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for sharp corners: tips and notches that turn back by almost half a turn
// where one side is short, and small fillets drawn as cubics, whose handles are short but mean
// what they say. The size of each result is worked out by hand.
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

void expect(const char* name, double angle, double length, double got, double wanted,
            double within) {
    if (std::abs(got - wanted) <= within)
        return;
    ++failures;
    std::printf("FAIL %s (%g, %g): %.6g, expected %.6g\n", name, angle, length, got, wanted);
}

double rightmost(const std::vector<Contour>& contours) {
    double most = -std::numeric_limits<double>::infinity();
    for (const Contour& contour : contours)
        most = std::max(most, contour.bounds().max.x);
    return most;
}

// A curve arrives at the origin along the x axis and a short line leaves it backwards, turned by
// `angle` from the way it came. The curve bends to the side of the line, but only beyond its end.
void tipsAndNotches() {
    const double distance = 2.0;
    for (const double angle : {1e-4, 3e-4, 6e-4, 9e-4, 2e-3}) {
        for (const double side : {0.3, 1.0}) {
            const Vec2 end = Vec2{-std::cos(angle), std::sin(angle)} * side;
            const Contour tip = *ContourBuilder({-60, 2})
                                     .cubicTo({-40, 0}, {-15, 0}, {0, 0})
                                     .lineTo(end)
                                     .lineTo({end.x - 0.5, 60})
                                     .lineTo({-60, 60})
                                     .close();
            // The same place cut out of a plate, whose right side is 5 beyond it.
            const Contour notch = *ContourBuilder({-60, -60})
                                       .lineTo({5, -60})
                                       .lineTo({5, 60})
                                       .lineTo({-60, 60})
                                       .lineTo({-60, -2})
                                       .cubicTo({-40, 0}, {-15, 0}, {0, 0})
                                       .lineTo({end.x, -end.y})
                                       .lineTo({end.x - 0.5, -40})
                                       .close();
            const auto grown = offset({{tip}, {}}, distance, OffsetCorners::Sharp);
            const auto around = offset({{notch}, {}}, distance, OffsetCorners::Sharp);
            if (!grown || !around) {
                ++failures;
                std::printf("FAIL tip or notch: refused\n");
                continue;
            }
            expect("tip", angle, side, rightmost(*grown), kSharpReach * distance, 0.01);
            expect("plate with a notch", angle, side, rightmost(*around), 5.0 + distance, 0.01);
        }
    }
}

// The offset of a rounded corner is an arc round the same centre, also if the radius is small.
void smallFillets() {
    const double distance = 3.0;
    for (const double r : {0.005, 0.01, 0.014, 0.02, 0.05}) {
        const double handle = 0.5522847498307936 * r;
        const Contour plate =
            *ContourBuilder({0, 0})
                 .lineTo({40, 0})
                 .lineTo({40, 30 - r})
                 .cubicTo({40, 30 - r + handle}, {40 - r + handle, 30}, {40 - r, 30})
                 .lineTo({0, 30})
                 .close();
        const auto made = offset({{plate}, {}}, distance, OffsetCorners::Sharp);
        if (!made) {
            ++failures;
            std::printf("FAIL small fillet: refused\n");
            continue;
        }
        const Vec2 centre{40 - r, 30 - r};
        double farthest = 0.0;
        for (const Contour& contour : *made)
            for (const Segment& s : contour.segments())
                if (s.start().x > centre.x && s.start().y > centre.y)
                    farthest = std::max(farthest, hobel::geom::distance(s.start(), centre));
        expect("small fillet", r, distance, farthest, r + distance, 2.0 * tol::kCurve);
    }
}

} // namespace

int main() {
    tipsAndNotches();
    smallFillets();
    if (failures == 0)
        std::puts("review_offset_tips: all passed");
    return failures == 0 ? 0 : 1;
}
