// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for curves that bend tightly on purpose: thin ellipses and flat roundings.
// They have no corner anywhere, so sharp corners must give what round ones give. The extent of an
// ellipse is worked out by hand.
#include "geom/offset.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>
#include <vector>

using namespace hobel::geom;

namespace {

constexpr double kQuarter = 0.5522847498307936; // handles of a quarter circle
int failures = 0;

void expect(const char* name, double a, double b, double got, double wanted) {
    if (std::abs(got - wanted) <= 2.0 * tol::kCurve)
        return;
    ++failures;
    std::printf("FAIL %s %g x %g: %.6g, expected %.6g\n", name, a, b, got, wanted);
}

void thinEllipses() {
    const double distance = 3.0;
    const std::vector<std::pair<double, double>> halves{{5, 0.05},  {20, 0.1}, {50, 0.2},
                                                        {100, 0.3}, {1, 0.03}, {1, 0.01}};
    for (const auto& [a, b] : halves) {
        const double p = kQuarter * a;
        const double q = kQuarter * b;
        const Contour ellipse = *ContourBuilder({a, 0})
                                     .cubicTo({a, q}, {p, b}, {0, b})
                                     .cubicTo({-p, b}, {-a, q}, {-a, 0})
                                     .cubicTo({-a, -q}, {-p, -b}, {0, -b})
                                     .cubicTo({p, -b}, {a, -q}, {a, 0})
                                     .close();
        const auto made = offset({{ellipse}}, distance, OffsetCorners::Sharp);
        double right = -std::numeric_limits<double>::infinity();
        if (made)
            for (const Contour& contour : *made)
                right = std::max(right, contour.bounds().max.x);
        expect("ellipse", 2.0 * a, 2.0 * b, right, a + distance);
    }
}

// The corner of a plate, rounded by a quarter of an ellipse that is long and flat. Sharp and round
// differ at the three other corners only.
void flatRoundings() {
    const double distance = 3.0;
    const double a = 10.0;
    for (const double b : {0.03, 0.05, 0.2}) {
        const Contour plate =
            *ContourBuilder({0, 0})
                 .lineTo({40, 0})
                 .lineTo({40, 30 - b})
                 .cubicTo({40, 30 - b + kQuarter * b}, {40 - a + kQuarter * a, 30}, {40 - a, 30})
                 .lineTo({0, 30})
                 .close();
        const auto area = [&](OffsetCorners corners) {
            const auto made = offset({{plate}}, distance, corners);
            double sum = 0.0;
            if (made)
                for (const Contour& contour : *made)
                    sum += contour.signedArea();
            return sum;
        };
        const double threeCorners = 3.0 * (4.0 - std::acos(-1.0)) / 4.0 * distance * distance;
        expect("rounding", a, b, area(OffsetCorners::Sharp) - area(OffsetCorners::Round),
               threeCorners);
    }
}

} // namespace

int main() {
    thinEllipses();
    flatRoundings();
    if (failures == 0)
        std::puts("review_offset_thin_ends: all passed");
    return failures == 0 ? 0 : 1;
}
