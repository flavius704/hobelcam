// SPDX-License-Identifier: EUPL-1.2
#include "oracle.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

namespace {
using namespace oracle;
using enum Verdict;
using enum Operation;
int failures = 0;
int cases = 0;
void check(const char* label, Report report, Verdict wanted, std::string_view reason = {}) {
    ++cases;
    if (report.verdict != wanted || (!reason.empty() && reason != report.reason)) {
        ++failures;
        std::fprintf(stderr, "%s: %s at (%g, %g)\n", label, report.reason, report.witness.x,
                     report.witness.y);
    }
}
Segment line(Point p) {
    return {Segment::Kind::line, p};
}
Segment arc(Point p, double b) {
    return {Segment::Kind::arc, p, b};
}

Contour rect(double x, double y, double w, double h) {
    return {{x, y}, {line({x + w, y}), line({x + w, y + h}), line({x, y + h}), line({x, y})}};
}
Contour circle(double x, double r, double sign = 1) {
    return {{x + r, 0}, {arc({x - r, 0}, sign), arc({x + r, 0}, sign)}};
}

void offsets() {
    // Concentric disks change radius by the signed amount. A hole
    // moves in the opposite direction, whatever its winding.
    const Region disk{circle(0, 2)};
    check("grow", offset(disk, 1, {circle(0, 3, -1)}), pass);
    check("erode", offset(disk, -1, {circle(0, 1)}), pass);
    check("wrong by .01", offset(disk, 1, {circle(0, 3.01)}), mismatch, "wrong boundary distance");
    check("wrong sign", offset(disk, -1, {circle(0, 3)}), mismatch);
    check("lost disk", offset(disk, 1, {}), mismatch);
    check("vanished", offset(disk, -2.5, {}), pass);
    check("spurious remnant", offset(disk, -2.5, {circle(0, 0.5)}), mismatch);
    check("annulus",
          offset({circle(0, 3), circle(0, 1)}, 0.5, {circle(0, 0.5, -1), circle(0, 3.5)}), pass);
    check("filled hole", offset({circle(0, 3), circle(0, 1)}, 1.5, {circle(0, 4.5)}), pass);
    check("inset square", offset({rect(-2, -2, 4, 4)}, -1, {rect(-1, -1, 2, 2)}), pass);
    check("thin survivor", offset({rect(0, 0, 6, 2.008)}, -1, {}), mismatch, "missing material");
    check("thin survivor retained", offset({rect(0, 0, 6, 2.008)}, -1, {rect(1, 1, 4, 0.008)}),
          pass);
    // A diameter in place of one semicircle leaves the other arc intact.
    Contour half = circle(0, 3);
    half.segments[0] = line({-3, 0});
    check("chord", offset(disk, 1, {half}), mismatch);
    check("lost island at correct distance",
          offset({circle(0, 2), circle(6, 1)}, 0.5, {circle(0, 2.5)}), mismatch,
          "missing material");
}

void booleans() {
    const Region a{rect(0, 0, 4, 2)}, b{rect(2, 0, 4, 2)};
    check("coincident union", booleanOp(a, b, unite, {rect(0, 0, 6, 2)}), pass);
    check("coincident subtraction", booleanOp(a, b, subtract, {rect(0, 0, 2, 2)}), pass);
    check("intersection", booleanOp(a, b, intersect, {rect(2, 0, 2, 2)}), pass);
    // A diagonal joining points sqrt(2)/100 mm from the corner
    // removes 0.01 mm along the bisector. Both endpoints still fit.
    const double cut = std::sqrt(2.) / 100;
    const Region clipped{
        {{2 + cut, 0},
         {line({4, 0}), line({4, 2}), line({2, 2}), line({2, cut}), line({2 + cut, 0})}}};
    check("missing 0.01 mm corner", booleanOp(a, b, intersect, clipped), mismatch);
    check("self union", booleanOp(a, a, unite, a), pass);
    check("self difference", booleanOp(a, a, subtract, {}), pass);
    check("touching", booleanOp(a, {rect(4, 0, 2, 2)}, intersect, {}), pass);
    check("tangent", booleanOp({circle(0, 1)}, {circle(2, 1)}, intersect, {}), pass);
    check("tangent union",
          booleanOp({circle(0, 1)}, {circle(2, 1)}, unite, {circle(0, 1, -1), circle(2, 1)}), pass);
    const Region strip{rect(5, 0.037, 1, 0.008)};
    check("missing subgrid strip", booleanOp(a, strip, unite, a), mismatch, "missing material");
    check("extra island", booleanOp(a, b, intersect, {rect(2, 0, 2, 2), rect(9, 9, 1, 1)}),
          mismatch);
    check("filled void", booleanOp(a, {rect(1, 0.5, 1, 1)}, subtract, a), mismatch,
          "extra material");
    check("nested island",
          booleanOp({rect(0, 0, 6, 6), rect(1, 1, 4, 4)}, {rect(2, 2, 2, 2)}, unite,
                    {rect(2, 2, 2, 2), rect(0, 0, 6, 6), rect(1, 1, 4, 4)}),
          pass);
    // De Casteljau at t=1/2 for (0,0),(0,4),(4,4),(4,0) gives (2,3).
    const Region arch{{{0, 0}, {{Segment::Kind::cubic, {4, 0}, 0, {0, 4}, {4, 4}}, line({0, 0})}}};
    const Region split{{{0, 0},
                        {{Segment::Kind::cubic, {2, 3}, 0, {0, 2}, {1, 3}},
                         {Segment::Kind::cubic, {4, 0}, 0, {3, 3}, {4, 2}},
                         line({0, 0})}}};
    check("split cubic", booleanOp(arch, {}, unite, split), pass);
    check("box for cubic", booleanOp(arch, {}, unite, {rect(0, 0, 4, 3)}), mismatch);
    check("malformed", booleanOp({{{0, 0}, {line({1, 1})}}}, {}, unite, {}), inconclusive);
    check("out of budget", booleanOp({rect(0, 0, 100, 1)}, {}, unite, {}), inconclusive);
    check("nonfinite", offset(a, std::numeric_limits<double>::quiet_NaN(), a), inconclusive);
}

void reliefs() {
    // y = ±x/sqrt(3). At r=3 the cutter starts at (6,0). The swept
    // straight sides y=±3 meet the wedge at x=3 sqrt(3).
    const double root = std::sqrt(3.);
    const Point bottom{12, -4 * root}, top{12, 4 * root}, tip{0, 0};
    const Region wedge{{tip, {line(bottom), line(top), line(tip)}}};
    const double x = 3 * root;
    const Region slot{
        {{3, -3},
         {line({x, -3}), line(bottom), line(top), line({x, 3}), line({3, 3}), arc({3, -3}, 1)}}};
    const auto test = [&](const Region& shape) {
        return dogbone(wedge, top, tip, bottom, 3, shape);
    };
    check("60 degree sweep", test(slot), pass);
    check("unchanged", test(wedge), mismatch);
    // (x-3)^2+x^2/3=9 gives x=4.5. Each half of the exposed
    // 240 degree arc has bulge tan(30 degrees).
    const Point join{4.5, -1.5 * root};
    const Region plain{{join,
                        {line(bottom), line(top), line({4.5, 1.5 * root}), arc(tip, 1 / root),
                         arc(join, 1 / root)}}};
    check("60 degree disc", test(plain), mismatch, "cutter blocked on approach");
    check("oversized cut", test({rect(-5, -10, 20, 20)}), mismatch);
    // At 90 degrees the wedge meets the disc on its diameter.
    const Point lo{10, -10}, hi{10, 10};
    const Region right{{tip, {line(lo), line(hi), line(tip)}}};
    const Region relieved{{{3, -3}, {line(lo), line(hi), line({3, 3}), arc({3, -3}, 1)}}};
    check("90 degree disc", dogbone(right, lo, tip, hi, 3, relieved), pass);
}
} // namespace

int main() {
    offsets();
    booleans();
    reliefs();
    std::printf("%d cases, %d failures\n", cases, failures);
    return failures == 0 ? 0 : 1;
}
