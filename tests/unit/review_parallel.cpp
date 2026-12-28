// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for lines beside open contours. What is expected is worked out by hand: beside
// a corner the inner line loses distance / tan(half the opening) on each leg, and the outer one
// gains the corner.
#include "geom/intersect.h"
#include "geom/offset.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "geom/transform.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace hobel::geom;

namespace {

constexpr double kPi = std::numbers::pi;
int failures = 0;

void expect(const char* name, double at, double got, double wanted, double within) {
    if (std::abs(got - wanted) <= within)
        return;
    ++failures;
    std::printf("FAIL %s %g: %.9g, expected %.9g\n", name, at, got, wanted);
}

const char* nameOf(OffsetCorners corners) {
    switch (corners) {
    case OffsetCorners::Round:
        return "round";
    case OffsetCorners::Sharp:
        return "sharp";
    case OffsetCorners::Bevel:
        return "bevel";
    }
    return "";
}

constexpr OffsetCorners kAll[] = {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel};

// One part of the wanted length, or nothing if none is wanted.
void expectOne(const char* name, double at, const std::optional<std::vector<Contour>>& got,
               double length, double within) {
    if (!got || got->size() != 1) {
        ++failures;
        std::printf("FAIL %s %g: %zu parts, expected 1\n", name, at, got ? got->size() : 0);
        return;
    }
    expect(name, at, got->front().length(), length, within);
}

// Two legs of 60 that turn left by the angle, near and far from the origin and drawn either way.
void corners(Vec2 from) {
    constexpr double kLeg = 60.0;
    constexpr double kDistance = 3.0;
    for (const double degrees : {30.0, 90.0, 134.0, 136.0, 150.0, 165.0, 170.0}) {
        const double turn = degrees * kPi / 180.0;
        const Vec2 tip = from + Vec2{kLeg, 0.0};
        const Vec2 end = tip + Vec2{std::cos(turn), std::sin(turn)} * kLeg;
        const Contour line = *ContourBuilder(from).lineTo(tip).lineTo(end).open();
        const double inner = 2.0 * (kLeg - kDistance / std::tan((kPi - turn) / 2.0));
        for (const OffsetCorners kind : kAll) {
            expectOne(nameOf(kind), degrees, parallel(line, kDistance, LineSide::Left, kind), inner,
                      1e-3);
            expectOne(nameOf(kind), -degrees,
                      parallel(line.reversed(), kDistance, LineSide::Right, kind), inner, 1e-3);
        }
        expectOne("round outside", degrees, parallel(line, kDistance, LineSide::Right),
                  2.0 * kLeg + kDistance * turn, 1e-3);
        expectOne("bevel outside", degrees,
                  parallel(line, kDistance, LineSide::Right, OffsetCorners::Bevel),
                  2.0 * kLeg + 2.0 * kDistance * std::sin(turn / 2.0), 1e-3);
        if (degrees < 165.0) // farther out the tip is cut off
            expectOne("sharp outside", degrees,
                      parallel(line, kDistance, LineSide::Right, OffsetCorners::Sharp),
                      2.0 * (kLeg + kDistance * std::tan(turn / 2.0)), 1e-3);
    }
}

// An arc that nearly meets itself. Outside, the line stops where the two ends are equally near.
void nearlyCircles() {
    constexpr double kRadius = 20.0;
    for (const double gap : {30.0, 3.0, 0.3}) { // degrees
        const Contour arc = *arcPath({0, 0}, kRadius, 0.0, 360.0 - gap);
        const double sweep = (360.0 - gap) * kPi / 180.0;
        for (const OffsetCorners kind : kAll) {
            expectOne("arc outside", gap, parallel(arc, 2.0, LineSide::Right, kind),
                      (kRadius + 2.0) * sweep, 1e-2);
            // The ends come nearer than the distance inside, by at most a distance each.
            const auto inside = parallel(arc, 2.0, LineSide::Left, kind);
            if (!inside || inside->size() != 1) {
                ++failures;
                std::printf("FAIL arc inside %g\n", gap);
            }
        }
    }
}

double areaOf(const std::vector<Contour>& contours) {
    double sum = 0.0;
    for (const Contour& contour : contours)
        sum += contour.signedArea();
    return sum;
}

// A straight line with a piece in it that is too short to see is still a straight line.
void shortPieces() {
    for (const double piece : {1e-3, 1e-4, 1e-5, 1e-6, 1e-7}) {
        const Contour line =
            *ContourBuilder({0, 0}).lineTo({30, 0}).lineTo({30, piece}).lineTo({60, piece}).open();
        for (const OffsetCorners kind : kAll) {
            for (const LineSide side : {LineSide::Left, LineSide::Right})
                expectOne(nameOf(kind), piece, parallel(line, 2.0, side, kind), 60.0, 0.05);
            const auto flat = outlineOf({line}, 2.0, kind, LineEnds::Flat);
            const auto round = outlineOf({line}, 2.0, kind, LineEnds::Round);
            expect("flat outline", piece, flat ? areaOf(*flat) : 0.0, 240.0, 0.1);
            expect("round outline", piece, round ? areaOf(*round) : 0.0, 240.0 + 4.0 * kPi, 0.1);
        }
    }
}

// A straight line and an arc that runs back from its end, with the same tangent there: the arc is
// always above the line, so the way round the tip is below, for each kind of corner. The end of the
// line is off by as much as files round it, and the loop that this makes is far too thin to see.
void backAlongAnArc() {
    constexpr double kRadius = 40.0;
    constexpr double kDistance = 3.0;
    constexpr double kLeg = 50.0;
    constexpr double kSweep = kPi / 3.0;
    const Vec2 end{-kRadius * std::sin(kSweep), kRadius * (1.0 - std::cos(kSweep))};
    // Between the two, the line at kDistance above the first meets the arc at kDistance inside.
    const double meets = std::sqrt((kRadius + kDistance) * (kRadius + kDistance) -
                                   (kRadius - kDistance) * (kRadius - kDistance));
    const double between =
        kLeg - meets + (kRadius + kDistance) * (kSweep - std::asin(meets / (kRadius + kDistance)));
    const double legs = kLeg + (kRadius - kDistance) * kSweep;
    for (const double off : {0.0, 1e-8, -1e-8, 1e-6, -1e-6, 1e-5, -1e-5, 1e-4, -1e-4}) {
        const Contour line =
            *ContourBuilder({-kLeg, off}).lineTo({0, 0}).arcTo(end, -std::tan(kSweep / 4.0)).open();
        for (const double degrees : {0.0, 33.0, 200.0}) {
            const Contour turned = line.transformed(Transform::rotationDegrees(degrees));
            for (const OffsetCorners kind : kAll) {
                const double tip = kind == OffsetCorners::Round ? kPi * kDistance
                                   : kind == OffsetCorners::Bevel
                                       ? 2.0 * kDistance
                                       : 2.0 * kDistance * (1.0 + kSharpReach);
                expectOne(nameOf(kind), off, parallel(turned, kDistance, LineSide::Left, kind),
                          between, 0.01);
                expectOne(nameOf(kind), off, parallel(turned, kDistance, LineSide::Right, kind),
                          legs + tip, 0.01);
                expectOne(nameOf(kind), off,
                          parallel(turned.reversed(), kDistance, LineSide::Right, kind), between,
                          0.01);
                expectOne(nameOf(kind), off,
                          parallel(turned.reversed(), kDistance, LineSide::Left, kind), legs + tip,
                          0.01);
            }
        }
    }
}

// Out to a tip, back over exactly the same way, and there a corner. Both sides go round the tip in
// an arc, with all corners, whatever the line does after it has gone back.
void backThenACorner() {
    constexpr double kDistance = 3.0;
    const Vec2 tip{50, 0};
    const Segment ways[] = {
        Segment::line({20, 0}, tip),
        Segment::arc({20, -10}, tip, 0.2),
        Segment::cubic({20, 10}, {30, 20}, {40, 5}, tip),
    };
    for (std::size_t i = 0; i < std::size(ways); ++i) {
        const Segment& out = ways[i];
        const Vec2 ahead = tip + out.endDirection() * kDistance;
        for (const Vec2 leaves : {Vec2{0, -40}, Vec2{0, 40}, Vec2{-25, 40}}) {
            const Contour line = *Contour::fromSegments(
                {Segment::line(out.start() + Vec2{-30, 0}, out.start()), out, out.reversed(),
                 Segment::line(out.start(), out.start() + leaves)},
                false);
            for (const double degrees : {0.0, 33.0, 200.0}) {
                const Transform turned = Transform::rotationDegrees(degrees);
                for (const OffsetCorners kind : kAll) {
                    for (const LineSide side : {LineSide::Left, LineSide::Right}) {
                        const auto got = parallel(line.transformed(turned), kDistance, side, kind);
                        const Vec2 end = turned(tip);
                        const Vec2 wanted = turned(ahead);
                        const Vec2 along = (wanted - end) / kDistance;
                        double nearest = 1e9;
                        double farthest = 0.0; // within the band of the way out
                        for (const Contour& part : got.value_or(std::vector<Contour>{})) {
                            for (const Segment& s : part.segments()) {
                                const Vec2 near = s.pointAt(nearestParameter(s, wanted));
                                nearest = std::min(nearest, distance(near, wanted));
                                for (const Vec2 at : {s.start(), s.end()})
                                    if (std::abs(cross(along, at - end)) < 1.01 * kDistance)
                                        farthest = std::max(farthest, dot(along, at - end));
                            }
                        }
                        expect(nameOf(kind), double(i), nearest, 0.0, 0.01);
                        expect(nameOf(kind), double(i), std::max(farthest, kDistance), kDistance,
                               0.01);
                    }
                }
            }
        }
    }
}

// A line that goes on past a place, comes back exactly and leaves in an arc that begins smoothly:
// nothing parts suddenly there. The arc round the tip is wanted all the same, on both sides.
void backThenSmoothlyOn() {
    constexpr double kDistance = 2.0;
    for (const double past : {0.25, 0.5, 1.0, 2.0, 3.0, 4.0, 5.0, 8.0, 10.0, 16.0}) {
        for (const double radius : {5.0, 20.0, 50.0, 200.0}) {
            const double angle = std::min(1.0, 20.0 / radius);
            const Vec2 end{-radius * std::sin(angle), radius * (1.0 - std::cos(angle))};
            const Contour line = *Contour::fromSegments(
                {Segment::line({-40, 0}, {0, 0}), Segment::line({0, 0}, {past, 0}),
                 Segment::line({past, 0}, {0, 0}),
                 Segment::arc({0, 0}, end, -std::tan(angle / 4.0))},
                false);
            const Vec2 wanted{past + kDistance, 0};
            for (const OffsetCorners kind : kAll) {
                for (const LineSide side : {LineSide::Left, LineSide::Right}) {
                    const auto got = parallel(line, kDistance, side, kind);
                    double nearest = 1e9;
                    double farthest = 0.0;
                    for (const Contour& part : got.value_or(std::vector<Contour>{})) {
                        for (const Segment& s : part.segments()) {
                            const Vec2 near = s.pointAt(nearestParameter(s, wanted));
                            nearest = std::min(nearest, distance(near, wanted));
                            farthest = std::max({farthest, s.start().x, s.end().x});
                        }
                    }
                    expect(nameOf(kind), past, nearest, 0.0, 0.01);
                    expect(nameOf(kind), past, std::max(farthest, wanted.x), wanted.x, 0.01);
                }
            }
        }
    }
}

} // namespace

int main() {
    corners({0, 0});
    corners({20000, -30000});
    nearlyCircles();
    shortPieces();
    backAlongAnArc();
    backThenACorner();
    backThenSmoothlyOn();
    if (failures == 0)
        std::puts("ok");
    return failures == 0 ? 0 : 1;
}
