// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for corners that are not round beside curves that bend tightly. What is
// expected is worked out by hand from the definition: a cubic covers what a line at right angles
// to it passes over, and a bevel ends between the moved edges.
#include "geom/offset.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <optional>
#include <vector>

using namespace hobel::geom;

namespace {

int failures = 0;

void expect(const char* name, double at, double got, double wanted, double within) {
    if (std::abs(got - wanted) <= within)
        return;
    ++failures;
    std::printf("FAIL %s %g: %.6g, expected %.6g\n", name, at, got, wanted);
}

double areaOf(const std::vector<Contour>& contours) {
    double sum = 0.0;
    for (const Contour& contour : contours)
        sum += contour.signedArea();
    return sum;
}

Vec2 highest(const std::vector<Contour>& contours) {
    constexpr double kLowest = -std::numeric_limits<double>::infinity();
    Vec2 most{kLowest, kLowest};
    for (const Contour& contour : contours) {
        most.x = std::max(most.x, contour.bounds().max.x);
        most.y = std::max(most.y, contour.bounds().max.y);
    }
    return most;
}

// A cubic that turns nearly back within a few thousandths of a millimetre has no corner there. The
// line at right angles to it passes over the same sector as with round corners.
void nearCusps() {
    const double height = 7.5; // of the bend, three quarters of the height of the handles
    for (const double open : {0.1, 0.03, 0.01}) {
        const Contour thorn = *ContourBuilder({0, 0})
                                   .lineTo({10, 0})
                                   .cubicTo({open, 10}, {10 - open, 10}, {0, 0})
                                   .close();
        // From the line to the cubic, at both ends of the line.
        const double turn = std::numbers::pi - std::atan2(10.0, 10.0 - open);
        for (const double distance : {0.5, 2.0, 5.0}) {
            const auto round = offset({{thorn}}, distance);
            const auto sharp = offset({{thorn}}, distance, OffsetCorners::Sharp);
            const auto bevel = offset({{thorn}}, distance, OffsetCorners::Bevel);
            if (!round || !sharp || !bevel) {
                expect("near cusp refused at", open, 1.0, 0.0, 0.0);
                continue;
            }
            // Within the tolerance all along the outline.
            const double within = 60.0 * tol::kCurve;
            const double square = distance * distance;
            expect("near cusp, sharp area", open, areaOf(*sharp) - areaOf(*round),
                   square * (2.0 * std::tan(turn / 2.0) - turn), within);
            expect("near cusp, bevel area", open, areaOf(*bevel) - areaOf(*round),
                   square * (std::sin(turn) - turn), within);
            for (const auto* made : {&*round, &*sharp, &*bevel})
                expect("near cusp, height", open, highest(*made).y, height + distance,
                       2.0 * tol::kCurve);
        }
    }
}

// A thin spike. One of its sides ends in a straight cubic of a few thousandths of a millimetre, as
// a cut leaves it. Beyond the tip a bevel reaches no farther than the ends of the moved sides.
void bevelledSpikes() {
    const double length = 10.0;
    const double half = 0.01;
    const double side = std::hypot(length, half);
    for (const double last : {0.002, 0.004, 0.007}) {
        const Vec2 along{length / side, half / side};
        const Vec2 tip{length, 0};
        const Contour spike =
            *ContourBuilder({0, -half})
                 .lineTo(tip - along * last)
                 .cubicTo(tip - along * (last * 2.0 / 3.0), tip - along * (last / 3.0), tip)
                 .lineTo({0, half})
                 .close();
        for (const double distance : {0.1, 1.0}) {
            const auto made = offset({{spike}}, distance, OffsetCorners::Bevel);
            expect("spike, reach", last, made ? highest(*made).x : 0.0, length + distance * along.y,
                   2.0 * tol::kCurve);
        }
    }
}

} // namespace

int main() {
    nearCusps();
    bevelledSpikes();
    if (failures == 0)
        std::puts("review_offset_tight_bends: all passed");
    return failures == 0 ? 0 : 1;
}
