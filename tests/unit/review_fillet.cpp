// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for fillet and chamfer, against areas worked out by hand. Every
// shape is tried at several angles, because rounding must not decide what a corner is.
#include "geom/corner.h"
#include "geom/shapes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <numbers>
#include <vector>

using namespace hobel::geom;

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kAngles[] = {0.0, 0.1, 0.3, 0.7, 1.0, 1.3, 2.0, 2.9, 4.0, 5.0};
int failures = 0;

Contour placed(const Contour& contour, double angle) {
    const Vec2 by = angle == 0.0 ? Vec2{0, 0} : Vec2{101.3, 57.7};
    ContourBuilder b(rotated(contour.start(), angle) + by);
    for (const Segment& s : contour.segments()) {
        if (s.kind() == Segment::Kind::Line)
            b.lineTo(rotated(s.end(), angle) + by);
        else
            b.arcTo(rotated(s.end(), angle) + by, s.bulge());
    }
    return *b.close();
}

std::size_t count(const CornerOutcome& outcome, CornerResult result) {
    std::size_t n = 0;
    for (const CornerReport& report : outcome.corners)
        n += report.result == result ? 1 : 0;
    return n;
}

// All reported corners must be treated, `treated` of them, leaving `area`.
void expect(const char* name, const CornerOutcome& outcome, std::size_t treated, double area) {
    const double got = outcome.contour.signedArea();
    if (outcome.corners.size() == treated && count(outcome, CornerResult::Treated) == treated &&
        std::abs(got - area) < 1e-4)
        return;
    ++failures;
    std::printf("FAIL %s: %zu reported, %zu treated, area %.9g; expected %zu treated, area %.9g\n",
                name, outcome.corners.size(), count(outcome, CornerResult::Treated), got, treated,
                area);
}

void plainCorners(double angle) {
    const Contour plate = placed(*rectangleOutline(Vec2{0, 0}, 40, 10, 0), angle);
    expect("plate, fillet 3", fillet(plate, 3, {}), 4, 400 - (4 - kPi) * 9);
    expect("plate, chamfer 3", chamfer(plate, 3, {}), 4, 400 - 4 * 4.5);
    const Contour ell = placed(*ContourBuilder({0, 0})
                                    .lineTo({40, 0})
                                    .lineTo({40, 20})
                                    .lineTo({20, 20})
                                    .lineTo({20, 40})
                                    .lineTo({0, 40})
                                    .close(),
                               angle);
    expect("L, fillet 6", fillet(ell, 6, {}), 6, 1200 - 4 * (1 - kPi / 4) * 36);
}

// Finding 1. The touching points of neighbouring corners fall together; none lies
// past the other's cut. Round ends of a slat, a square made into a disc.
void edgeUsedUpExactly(double angle) {
    const Contour plate = placed(*rectangleOutline(Vec2{0, 0}, 40, 10, 0), angle);
    expect("plate with round ends", fillet(plate, 5, {}), 4, 400 - (4 - kPi) * 25);
    expect("one corner over the whole edge", fillet(plate, 10, {1}), 1, 400 - (1 - kPi / 4) * 100);
    expect("plate with pointed ends", chamfer(plate, 5, {}), 4, 400 - 4 * 12.5);
}

// Findings 2 and 3. Where edges join smoothly there is no corner to cut or to report.
void smoothJoins(double angle) {
    const Contour circle = placed(*ellipseOutline(Vec2{0, 0}, 20, 20), angle);
    expect("circle, chamfer", chamfer(circle, 2, {}), 0, 400 * kPi);
    expect("circle, fillet", fillet(circle, 2, {}), 0, 400 * kPi);
    const Contour rounded = placed(*rectangleOutline(Vec2{0, 0}, 40, 30, 5), angle);
    const double area = 1200 - (4 - kPi) * 25;
    expect("rounded plate, chamfer", chamfer(rounded, 2, {}), 0, area);
    expect("rounded plate, fillet 2", fillet(rounded, 2, {}), 0, area);
    expect("rounded plate, fillet 8", fillet(rounded, 8, {}), 0, area);
}

// Finding 4. The tip between a circle and its tangent: the edges turn by 180 degrees
// there, and rounding says to which side. The answer must not depend on it.
void tangentTip() {
    const double r = 50.0;
    const Vec2 end{r * std::sin(0.6), r - r * std::cos(0.6)};
    const Contour tip = *ContourBuilder({0, 0})
                             .lineTo({end.x, 0})
                             .lineTo(end)
                             .arcTo({0, 0}, -std::tan(0.15))
                             .close();
    std::size_t treated = 0;
    for (const double angle : kAngles)
        treated += count(fillet(placed(tip, angle), 0.5, {0}), CornerResult::Treated);
    if (treated == 0 || treated == std::size(kAngles))
        return;
    ++failures;
    std::printf("FAIL tangent tip: treated at %zu of %zu angles\n", treated, std::size(kAngles));
}

// A shape whose third side already is the arc the fillet would make, as a gusset cut
// to the same radius. Nothing would be left, as with cutsThatWouldLeaveNothing.
void gussetOfTheSameRadius(double angle) {
    const double quarter = std::tan(kPi / 8);
    const Contour gusset =
        placed(*ContourBuilder({0, 0}).lineTo({10, 0}).arcTo({0, 10}, -quarter).close(), angle);
    const double area = 100 - 25 * kPi;
    for (const CornerOutcome& outcome : {fillet(gusset, 10, {0}), fillet(gusset, 10, {})}) {
        const double got = outcome.contour.signedArea();
        if (std::abs(got - area) < 1e-4)
            continue;
        ++failures;
        std::printf("FAIL gusset, fillet 10: area %.9g, %zu treated; expected untouched, %.9g\n",
                    got, count(outcome, CornerResult::Treated), area);
    }
}

// The largest circle in a half disc and in a lens uses up both edges, half from
// either end. The edges moved by the radius only just touch there.
void largestCircle(double angle) {
    const Contour half =
        placed(*ContourBuilder({-10, 0}).lineTo({10, 0}).arcTo({-10, 0}, 1).close(), angle);
    expect("circle in a half disc", fillet(half, 5, {}), 2, 25 * kPi);
    const Contour lens =
        placed(*ContourBuilder({-10, 0}).arcTo({10, 0}, 0.2).arcTo({-10, 0}, 0.2).close(), angle);
    expect("circle in a lens", fillet(lens, 2, {}), 2, 4 * kPi);
}

// The end lines of a curved slot are used up by both of their corners.
void curvedSlot(double angle) {
    const double b = std::tan(0.25);
    const Vec2 way{std::cos(1.0), std::sin(1.0)};
    const Contour slot = placed(*ContourBuilder({20, 0})
                                     .lineTo({30, 0})
                                     .arcTo(way * 30, b)
                                     .lineTo(way * 20)
                                     .arcTo({20, 0}, -b)
                                     .close(),
                                angle);
    // Round ends about points 25 from the centre, each asin(5 / 25) inside the end.
    const double sweep = 1.0 - 2.0 * std::asin(0.2);
    expect("curved slot", fillet(slot, 5, {}), 4, 250 * sweep + 25 * kPi);
}

// The chamfer is as long as the shape. One edge is used up; what is left of the other,
// and whether that counts as something, depends on rounding, because the arc meets the
// far end so steeply. Two lines there and back are not a shape, however short they are,
// and a corner this sharp is not "no corner".
void chamferAsLongAsTheShape() {
    for (const double bulge : {0.8, 1.0})
        for (const double less : {0.0, 1e-9, 1e-7, 3e-7, 9e-7}) {
            std::size_t changed = 0;
            std::size_t noCorner = 0;
            double largest = 0.0;
            for (int i = 0; i < 40; ++i) {
                const Vec2 at{100.0 * i, 57.0 * i}; // up to 4 m out
                const Contour contour = placed(*ContourBuilder(at - Vec2{10, 0})
                                                    .lineTo(at + Vec2{10, 0})
                                                    .arcTo(at - Vec2{10, 0}, bulge)
                                                    .close(),
                                               0.157 * i);
                const CornerOutcome outcome = chamfer(contour, 20 - less, {0});
                noCorner += count(outcome, CornerResult::NoCorner);
                if (outcome.contour == contour)
                    continue;
                ++changed;
                largest = std::max(largest, std::abs(outcome.contour.signedArea()));
            }
            if (changed == 0 && noCorner == 0)
                continue;
            ++failures;
            std::printf("FAIL chamfer 20 - %g, bulge %g: in 40 poses %zu treated, leaving an area "
                        "of at most %.3g, %zu called no corner; expected untouched and refused\n",
                        less, bulge, changed, largest, noCorner);
        }
}

// A plate whose corner arcs bend 0.0013 rad too far, their bulge rounded to three
// decimals. The arcs rise less than kSamePoint above the sides, so the fillet's circle
// touches both without moving anything. Nothing is too short there.
void roundedJoins(double angle) {
    const Contour plate = placed(*ContourBuilder({1, 0})
                                      .lineTo({99, 0})
                                      .arcTo({100, 1}, 0.415)
                                      .lineTo({100, 79})
                                      .arcTo({99, 80}, 0.415)
                                      .lineTo({1, 80})
                                      .arcTo({0, 79}, 0.415)
                                      .lineTo({0, 1})
                                      .arcTo({1, 0}, 0.415)
                                      .close(),
                                 angle);
    const std::size_t tooShort = count(fillet(plate, 6, {}), CornerResult::EdgeTooShort);
    if (tooShort == 0)
        return;
    ++failures;
    std::printf("FAIL rounded joins, fillet 6: %zu of 8 edges too short\n", tooShort);
}

// A figure eight, 10 high. Its upright edges are used up exactly by the two cuts on
// them. The edges cross further from the corners than the cuts reach, so every corner is
// an ordinary one. The two loops have opposite signs and lose the same area.
void crossingLoops(double angle) {
    for (const double width : {10.0, 30.0}) {
        const Contour eight = placed(
            *ContourBuilder({0, 0}).lineTo({width, 10}).lineTo({width, 0}).lineTo({0, 10}).close(),
            angle);
        expect("figure eight, upright edges used up", chamfer(eight, 5, {}), 4, 0.0);
    }
}

// An edge that runs straight back over the one before it. The cut has no length, but
// the vertex is as sharp as can be: refused, not passed over, and nothing is moved.
void straightBack(double angle) {
    const Contour spike = placed(*ContourBuilder({0, 0})
                                      .lineTo({20, 0})
                                      .lineTo({10, 0})
                                      .lineTo({10, 10})
                                      .lineTo({0, 10})
                                      .close(),
                                 angle);
    const Contour arcs =
        placed(*ContourBuilder({-10, 0}).arcTo({10, 0}, 0.5).arcTo({-10, 0}, -0.5).close(), angle);
    for (const Contour& contour : {spike, arcs}) {
        const CornerOutcome outcome = chamfer(contour, 5, {1});
        if (outcome.contour == contour && count(outcome, CornerResult::CutsContour) == 1)
            continue;
        ++failures;
        std::printf("FAIL edge straight back, chamfer 5: changed or not refused\n");
    }
}

// Both edges of the corner are used up and the rest of the contour goes on into the
// corner that is cut off, so the cut would turn the shape inside out. A crossing somewhere
// else does not change that: a knot of a micrometre in the opposite edge, or a loop.
void crossingBesideADart(double angle) {
    ContourBuilder knotted({0, 0});
    knotted.lineTo({10, 0});
    const Vec2 along = (Vec2{3, 3} - Vec2{10, 0}) / length(Vec2{3, 3} - Vec2{10, 0});
    const Vec2 aside{-along.y, along.x};
    const Vec2 at = Vec2{10, 0} + along * 3.5;
    knotted.lineTo(at + along * 1e-3)
        .lineTo(at + along * 0.5e-3 + aside * 1e-3)
        .lineTo(at)
        .lineTo(at - aside * 1e-3)
        .lineTo({3, 3})
        .lineTo({0, 10});
    const Contour looped = *ContourBuilder({0, 0})
                                .lineTo({10, 0})
                                .lineTo({2, 4})
                                .lineTo({4, 2})
                                .lineTo({0, 10})
                                .close();
    for (const Contour& plain : {*knotted.close(), looped}) {
        const Contour contour = placed(plain, angle);
        const CornerOutcome outcome = chamfer(contour, 10, {0});
        if (outcome.contour == contour && count(outcome, CornerResult::CutsContour) == 1)
            continue;
        ++failures;
        std::printf("FAIL dart with a crossing elsewhere, chamfer 10: area %.6g became %.6g; "
                    "expected untouched and refused\n",
                    contour.signedArea(), outcome.contour.signedArea());
    }
}

// The four corners of a slat share its short sides, which are used up, and a loop on the long
// side takes away nearly all of the signed area. The loop is far from every corner, so all four
// are treated, whatever the area says.
void slatWithALoop(double angle) {
    const Contour slat = placed(*ContourBuilder({0, 0})
                                     .lineTo({40, 0})
                                     .lineTo({40, 10})
                                     .lineTo({20, 10})
                                     .lineTo({10, 48})
                                     .lineTo({30, 48})
                                     .lineTo({20, 10})
                                     .lineTo({0, 10})
                                     .close(),
                                angle);
    const std::vector<std::size_t> corners{0, 1, 2, 7};
    const auto check = [&](const char* what, const CornerOutcome& outcome, double lost) {
        const double area = outcome.contour.signedArea();
        if (count(outcome, CornerResult::Treated) == 4 && std::abs(area - (20 - lost)) < 1e-6)
            return;
        ++failures;
        std::printf("FAIL slat with a loop, %s 5: %d of 4 corners treated, area %.6g, expected "
                    "%.6g\n",
                    what, int(count(outcome, CornerResult::Treated)), area, 20 - lost);
    };
    check("chamfer", chamfer(slat, 5, corners), 4 * 12.5);
    check("fillet", fillet(slat, 5, corners), 4 * 25 * (1 - kPi / 4));
}

// The dart again. At one end the drawing overshoots a little before it turns back and
// crosses the edge; the other end shows that the rest lies in the corner that is cut off.
void dartWithAnOvershoot(double angle) {
    for (const double over : {1e-3, 1e-2, 0.1, 1.0}) {
        const Contour contour = placed(*ContourBuilder({0, 0})
                                            .lineTo({10, 0})
                                            .lineTo({10, -over})
                                            .lineTo({3, 3})
                                            .lineTo({0, 10})
                                            .close(),
                                       angle);
        const CornerOutcome outcome = chamfer(contour, 10, {0});
        if (outcome.contour == contour && count(outcome, CornerResult::CutsContour) == 1)
            continue;
        ++failures;
        std::printf("FAIL dart with an overshoot of %g, chamfer 10: area %.6g became %.6g; "
                    "expected untouched and refused\n",
                    over, contour.signedArea(), outcome.contour.signedArea());
    }
}

} // namespace

int main() {
    for (const double angle : kAngles) {
        plainCorners(angle);
        edgeUsedUpExactly(angle);
        smoothJoins(angle);
        gussetOfTheSameRadius(angle);
        largestCircle(angle);
        curvedSlot(angle);
        roundedJoins(angle);
        crossingLoops(angle);
        straightBack(angle);
        crossingBesideADart(angle);
        slatWithALoop(angle);
        dartWithAnOvershoot(angle);
    }
    tangentTip();
    chamferAsLongAsTheShape();
    if (failures == 0)
        std::puts("review_fillet: all passed");
    return failures == 0 ? 0 : 1;
}
