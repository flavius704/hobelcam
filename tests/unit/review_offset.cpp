// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for offset and stroke, from the definition: every point of the
// result's outline lies the given distance from the source's outline, and the area is
// the one worked out by hand. Distances to lines and arcs are measured here, not with
// the library.
#include "geom/offset.h"
#include "geom/shapes.h"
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

constexpr double kPi = std::numbers::pi;
int failures = 0;

void expect(bool good, const char* name, const char* what, double got, double wanted) {
    if (good)
        return;
    ++failures;
    std::printf("FAIL %s: %s %.9g, expected %.9g\n", name, what, got, wanted);
}

double toLine(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 along = b - a;
    const double t = std::clamp(dot(p - a, along) / dot(along, along), 0.0, 1.0);
    return distance(p, a + along * t);
}

// From the end points and the bulge: a point sees the chord of an arc of sweep s
// under s/2 from the far side, so a ray from the centre hits the arc if the point
// where it leaves the circle lies on the arc's side of the chord.
double toArc(Vec2 p, Vec2 a, Vec2 b, double bulge) {
    const Vec2 chord = b - a;
    const Vec2 left = perpendicular(chord);
    const Vec2 centre = (a + b) * 0.5 + left * ((1.0 - bulge * bulge) / (4.0 * bulge));
    const double r = distance(centre, a);
    const double ends = std::min(distance(p, a), distance(p, b));
    const double away = distance(p, centre);
    if (away == 0.0)
        return r;
    const Vec2 hit = centre + (p - centre) * (r / away);
    // A positive bulge lies to the right of the chord.
    const bool on = dot(hit - a, left) * bulge <= 0.0;
    return on ? std::min(ends, std::abs(away - r)) : ends;
}

double toOutline(Vec2 p, const std::vector<Contour>& contours) {
    double best = std::numeric_limits<double>::infinity();
    for (const Contour& contour : contours)
        for (const Segment& s : contour.segments())
            best = std::min(best, s.kind() == Segment::Kind::Line
                                      ? toLine(p, s.start(), s.end())
                                      : toArc(p, s.start(), s.end(), s.bulge()));
    return best;
}

void check(const char* name, const std::vector<Contour>& source, double d,
           const std::optional<std::vector<Contour>>& result, double area) {
    if (!result) {
        ++failures;
        std::printf("FAIL %s: refused\n", name);
        return;
    }
    double got = 0.0;
    double off = 0.0;
    for (const Contour& contour : *result) {
        got += contour.signedArea();
        for (const Segment& s : contour.segments())
            for (int i = 0; i <= 16; ++i)
                off = std::max(off, std::abs(toOutline(s.pointAt(i / 16.0), source) - std::abs(d)));
    }
    // An outline off by kSamePoint everywhere changes the area by that times its length.
    const double slack = 10.0 * tol::kSamePoint * (1.0 + std::sqrt(area));
    expect(std::abs(got - area) <= slack, name, "area", got, area);
    expect(off <= 10.0 * tol::kSamePoint, name, "outline off its distance by", off, 0.0);
}

Contour placed(const Contour& contour, double angle, Vec2 by) {
    ContourBuilder b(rotated(contour.start(), angle) + by);
    for (const Segment& s : contour.segments()) {
        if (s.kind() == Segment::Kind::Line)
            b.lineTo(rotated(s.end(), angle) + by);
        else
            b.arcTo(rotated(s.end(), angle) + by, s.bulge());
    }
    return *b.close();
}

void simpleShapes() {
    for (const double angle : {0.0, 0.3, 1.1, 2.7}) {
        const Vec2 by{120.0 * angle, -35.0 * angle};
        const Contour plate = placed(*rectangleOutline(Vec2{0, 0}, 60, 40, 5), angle, by);
        const auto plateArea = [](double d) {
            const double r = 5.0 + d;
            return (60.0 + 2 * d) * (40.0 + 2 * d) - (r > 0.0 ? (4.0 - kPi) * r * r : 0.0);
        };
        for (const double d : {3.0, 25.0, -3.0, -5.0, -12.0})
            check("rounded plate", {plate}, d, offset({{plate}, {}}, d), plateArea(d));

        // A hole that touches the outline: shrinking leaves a crescent cut open.
        const Contour outer = placed(*ellipseOutline(Vec2{0, 0}, 50, 50), angle, by);
        const Contour hole = placed(*ellipseOutline(Vec2{20, 0}, 30, 30), angle, by);
        check("touching hole grown", {outer, hole}, 4.0, offset({{outer, hole}, {}}, 4.0),
              kPi * (54.0 * 54.0 - 26.0 * 26.0));

        // Pocketing: steps on the previous result give the same as one step.
        std::vector<Contour> stepped{plate};
        for (int i = 0; i < 6; ++i) {
            const auto next = offset({stepped, FillRule::NonZero}, -3.0);
            if (!next)
                break;
            stepped = *next;
        }
        check("six steps inward", {plate}, -18.0, stepped, plateArea(-18.0));
    }
}

// Finding 1. A full circle whose ends are closer than kSamePoint is still an arc of
// more than 180 degrees; decision 001 promises a right shape for those.
void almostClosedCircle() {
    const double gap = 0.5 * tol::kSamePoint;
    const Contour circle = *ContourBuilder({10, 0}).arcTo({10, gap}, 4.0 * 10.0 / gap).close();
    const std::vector<Contour> plain{*ellipseOutline(circle.segments().front().centre(), 10, 10)};
    check("stroke of a circle stored as one arc", plain, 2.0, stroke(circle, 2.0),
          kPi * (12.0 * 12.0 - 8.0 * 8.0));
}

// Finding 2. A side that is an arc in name only: sagitta 3.6e-9 over 2400 mm. As a
// line it is off by less than kSamePoint, so the area is that of the rectangle.
void nearlyFlatArc() {
    const Vec2 a{10.1, 0.3};
    const Contour sheet = *ContourBuilder(a)
                               .arcTo({a.x + 2400.0, a.y}, 3e-12)
                               .lineTo({a.x + 2400.0, a.y + 1200.0})
                               .lineTo({a.x, a.y + 1200.0})
                               .close();
    const Contour flat = *rectangleOutline(a, 2400, 1200, 0);
    check("nearly flat arc shrunk", {flat}, -3.0, offset({{sheet}, {}}, -3.0), 2394.0 * 1194.0);
    check("nearly flat arc grown", {flat}, 3.0, offset({{sheet}, {}}, 3.0),
          2406.0 * 1206.0 - (4.0 - kPi) * 9.0);
}

// Finding 3. A plain rounded rectangle, far from the coordinate limit.
void largeDistance() {
    const Contour plate = placed(*rectangleOutline(Vec2{0, 0}, 60, 80, 4), 6.2085328821826478,
                                 {124.86762121736314, 99.112566334988628});
    check("rounded plate grown by 200", {plate}, 200.0, offset({{plate}, {}}, 200.0),
          460.0 * 480.0 - (4.0 - kPi) * 204.0 * 204.0);
}

// The borders between the ways an arc is swept: half a circle, almost a full one, and a
// cutter about as large as the arc.
void arcBorders() {
    const auto stroked = [](const char* name, double r, double sweep, double d, double area) {
        for (const Vec2 centre : {Vec2{0, 0}, Vec2{812.7, -1433.1}}) {
            for (const double turn : {0.0, 0.7, 4.1}) {
                // The chord from its own length and direction, which keeps the digits of
                // a small gap.
                const Vec2 start = centre + Vec2{std::cos(turn), std::sin(turn)} * r;
                const double middle = turn + 0.5 * sweep;
                const Vec2 end = start + Vec2{-std::sin(middle), std::cos(middle)} *
                                             (2.0 * r * std::sin(0.5 * sweep));
                const double bulge = std::tan(0.25 * sweep);
                const Contour one = *ContourBuilder(start).arcTo(end, bulge).open();
                const Contour other = *ContourBuilder(end).arcTo(start, -bulge).open();
                check(name, {one}, d, stroke(one, d), area);
                check(name, {other}, d, stroke(other, d), area);
            }
        }
    };
    for (const double off : {0.0, 1e-15, -1e-15, 1e-9, -1e-9, 1e-6, -1e-6, 1e-3, -1e-3})
        stroked("about half a circle", 10, kPi + off, 2, 2.0 * 10 * 2 * (kPi + off) + kPi * 4.0);
    for (const double off : {1.1e-7, 1e-6, 1e-5})
        stroked("almost a full circle", 10, 2.0 * kPi - off, 2, 4.0 * kPi * 10 * 2);
    for (const double off : {0.0, 1e-9, -1e-9, 9e-7, 1.1e-6, -1.1e-6, 1e-5, 1e-3, -1e-3}) {
        const double r = 3.0 + off;
        const double sweep = 0.5 * kPi;
        // Beyond the centre a smaller arc adds nothing that its ends do not cover.
        const double band = r >= 3.0 ? 2.0 * r * 3.0 * sweep : 0.5 * (r + 3.0) * (r + 3.0) * sweep;
        stroked("cutter as large as the arc", r, sweep, 3, band + kPi * 9.0);
    }
}

} // namespace

int main() {
    simpleShapes();
    almostClosedCircle();
    nearlyFlatArc();
    largeDistance();
    arcBorders();
    if (failures == 0)
        std::puts("review_offset: all passed");
    return failures == 0 ? 0 : 1;
}
