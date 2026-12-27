// SPDX-License-Identifier: EUPL-1.2
#include "geom/corner.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "support/test_main.h"

#include <QElapsedTimer>

#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;
using R = CornerResult;

namespace {

// Areas are sums of a few segment areas of coordinates of about 10, exact to rounding.
constexpr double kAreaSlack = 1e-9;
// Directions are unit vectors computed from those coordinates.
constexpr double kDirectionSlack = 1e-9;

Contour rectangle(double width, double height) {
    return *ContourBuilder({0, 0})
                .lineTo({width, 0})
                .lineTo({width, height})
                .lineTo({0, height})
                .close();
}

// An L of area 75 whose vertex 3, at (5, 5), is its only concave corner.
Contour ell() {
    return *ContourBuilder({0, 0})
                .lineTo({10, 0})
                .lineTo({10, 5})
                .lineTo({5, 5})
                .lineTo({5, 10})
                .lineTo({0, 10})
                .close();
}

// A half disc of radius `radius` on a line: corners of 90 degrees between a line
// and an arc at vertex 1, (radius, 0), and vertex 0, (-radius, 0).
Contour dee(double radius) {
    return *ContourBuilder({-radius, 0}).lineTo({radius, 0}).arcTo({-radius, 0}, 1.0).close();
}

// Two arcs of radius 5 about (0, ±3) that cross at (±4, 0): a lens whose corners
// at vertices 0 and 1 are between two arcs.
Contour lens() {
    const double bulge = std::tan(std::atan2(4.0, 3.0) / 2.0);
    return *ContourBuilder({-4, 0}).arcTo({4, 0}, bulge).arcTo({-4, 0}, bulge).close();
}

std::vector<CornerReport> reports(std::initializer_list<std::pair<std::size_t, R>> list) {
    std::vector<CornerReport> result;
    for (const auto& [vertex, r] : list)
        result.push_back({vertex, r});
    return result;
}

int countKind(const Contour& contour, Segment::Kind kind) {
    int n = 0;
    for (const Segment& s : contour.segments())
        n += s.kind() == kind ? 1 : 0;
    return n;
}

// The same line, or an arc to within a few millionths of its radius.
Segment asCubic(const Segment& s) {
    if (s.kind() == Segment::Kind::Line)
        return Segment::cubic(s.start(), s.start() + (s.end() - s.start()) / 3.0,
                              s.end() - (s.end() - s.start()) / 3.0, s.end());
    const double reach = 4.0 / 3.0 * std::tan(std::abs(s.sweep()) / 4.0) * s.radius();
    return Segment::cubic(s.start(), s.start() + s.startDirection() * reach,
                          s.end() - s.endDirection() * reach, s.end());
}

// Every arc of the radius goes on without a kink from what is beside it, all else lies on the
// original, and no edge beside an arc reaches into its disc.
void checkCurved(const Contour& before, const Contour& after, double radius) {
    const auto& s = after.segments();
    int arcs = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i].kind() != Segment::Kind::Arc || std::abs(s[i].radius() - radius) > 1e-5) {
            for (const double t : {0.0, 0.3, 0.7, 1.0}) {
                double off = 1e9;
                for (const Segment& b : before.segments())
                    off = std::min(off, distance(b.pointAt(nearestParameter(b, s[i].pointAt(t))),
                                                 s[i].pointAt(t)));
                QVERIFY(off < 2.0 * tol::kSamePoint);
            }
            continue;
        }
        ++arcs;
        const std::size_t previous = (i + s.size() - 1) % s.size();
        // To a millionth: the ends of the arc are known to kSamePoint, not its direction.
        const auto kink = [&](const Segment& a, const Segment& b) {
            return std::abs(cross(a.endDirection(), b.startDirection())) +
                   (dot(a.endDirection(), b.startDirection()) < 0.0 ? 1.0 : 0.0);
        };
        QVERIFY(kink(s[previous], s[i]) < 3e-5);
        QVERIFY(kink(s[i], s[(i + 1) % s.size()]) < 3e-5);
        for (const std::size_t beside : {previous, (i + 1) % s.size()})
            for (int k = 0; k <= 200; ++k)
                QVERIFY(distance(s[beside].pointAt(k / 200.0), s[i].centre()) > radius - 5e-6);
    }
    QVERIFY(arcs > 0);
}

// Where segment i of the contour ends, the next starts in the same direction.
bool smoothAt(const Contour& contour, std::size_t i) {
    const auto& s = contour.segments();
    const Segment& next = s[(i + 1) % s.size()];
    return dot(s[i].endDirection(), next.startDirection()) > 1.0 - kDirectionSlack;
}

// Every arc of the given radius joins its neighbours without a kink, and its ends
// lie on the original contour.
void checkFillets(const Contour& original, const Contour& filleted, double radius, int expected) {
    int found = 0;
    const auto& s = filleted.segments();
    for (std::size_t i = 0; i < s.size(); ++i) {
        // Tangent points are only placed to within kSamePoint; next to an almost
        // straight arc edge the radius rebuilt from them drifts by about 1e-9.
        if (s[i].kind() != Segment::Kind::Arc || std::abs(s[i].radius() - radius) > tol::kSamePoint)
            continue;
        ++found;
        QVERIFY(smoothAt(filleted, i));
        QVERIFY(smoothAt(filleted, (i + s.size() - 1) % s.size()));
        for (const Vec2 end : {s[i].start(), s[i].end()}) {
            double nearest = INFINITY;
            for (const Segment& o : original.segments())
                nearest = std::min(nearest, distance(end, o.pointAt(nearestParameter(o, end))));
            QVERIFY(nearest < tol::kSamePoint);
        }
    }
    QCOMPARE(found, expected);
}

bool sameShape(const Contour& a, const Contour& b) {
    if (a.segments().size() != b.segments().size())
        return false;
    // Compared as sets of segments, either way round.
    for (const Segment& x : a.segments()) {
        bool matched = false;
        for (const Segment& y : b.segments()) {
            const bool same = distance(x.start(), y.start()) < tol::kSamePoint &&
                              distance(x.end(), y.end()) < tol::kSamePoint;
            const bool reversed = distance(x.start(), y.end()) < tol::kSamePoint &&
                                  distance(x.end(), y.start()) < tol::kSamePoint;
            matched = matched || (x.kind() == y.kind() && (same || reversed));
        }
        if (!matched)
            return false;
    }
    return true;
}

} // namespace

class TestFillet : public QObject {
    Q_OBJECT

private slots:
    void filletSquare() {
        const Contour square = rectangle(10, 10);
        const CornerOutcome out = fillet(square, 1.0, {});
        QCOMPARE(out.corners,
                 reports({{0, R::Treated}, {1, R::Treated}, {2, R::Treated}, {3, R::Treated}}));
        QCOMPARE(countKind(out.contour, Segment::Kind::Line), 4);
        QCOMPARE(countKind(out.contour, Segment::Kind::Arc), 4);
        QVERIFY(std::abs(out.contour.signedArea() - (100.0 - (4.0 - pi))) < kAreaSlack);
        checkFillets(square, out.contour, 1.0, 4);
        // Vertex 0 was treated, so the contour starts with its arc.
        QCOMPARE(out.contour.segments().front().kind(), Segment::Kind::Arc);
        QVERIFY(distance(out.contour.start(), Vec2{0, 1}) < tol::kSamePoint);
        QVERIFY(distance(out.contour.segments().front().end(), Vec2{1, 0}) < tol::kSamePoint);
    }

    void filletAcuteTriangle() {
        const double h = 5.0 * std::sqrt(3.0);
        const Contour triangle = *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({5, h}).close();
        const CornerOutcome out = fillet(triangle, 1.0, {});
        QCOMPARE(out.corners.size(), std::size_t{3});
        // Each corner of 60 degrees loses the kite of its tangents less the sector of
        // 120 degrees of the arc.
        const double lost = std::sqrt(3.0) - pi / 3.0;
        QVERIFY(std::abs(out.contour.signedArea() - (25.0 * std::sqrt(3.0) - 3.0 * lost)) <
                kAreaSlack);
        checkFillets(triangle, out.contour, 1.0, 3);
        QVERIFY(distance(out.contour.segments()[1].start(), Vec2{std::sqrt(3.0), 0}) <
                tol::kSamePoint);
    }

    void filletConcaveCorner() {
        const Contour shape = ell();
        const CornerOutcome one = fillet(shape, 1.0, {3});
        QCOMPARE(one.corners, reports({{3, R::Treated}}));
        QVERIFY(std::abs(one.contour.signedArea() - (75.0 + 1.0 - pi / 4.0)) < kAreaSlack);
        checkFillets(shape, one.contour, 1.0, 1);
        // The arc turns right, with the contour.
        for (const Segment& s : one.contour.segments())
            if (s.kind() == Segment::Kind::Arc)
                QVERIFY(s.sweep() < 0.0);

        const CornerOutcome all = fillet(shape, 1.0, {});
        QCOMPARE(all.corners.size(), std::size_t{6});
        QVERIFY(std::abs(all.contour.signedArea() - (75.0 - 4.0 * (1.0 - pi / 4.0))) < kAreaSlack);
        checkFillets(shape, all.contour, 1.0, 6);
    }

    void reversedContourGetsTheSameShape() {
        for (const Contour& shape : {ell(), dee(5.0), lens(), rectangle(10, 1.5)}) {
            const CornerOutcome forward = fillet(shape, 1.0, {});
            const CornerOutcome backward = fillet(shape.reversed(), 1.0, {});
            QVERIFY(sameShape(forward.contour, backward.contour));
            QVERIFY(std::abs(forward.contour.signedArea() + backward.contour.signedArea()) <
                    kAreaSlack);
        }
    }

    void filletLineAndArc() {
        const Contour shape = dee(5.0);
        const CornerOutcome out = fillet(shape, 1.0, {});
        QCOMPARE(out.corners, reports({{0, R::Treated}, {1, R::Treated}}));
        checkFillets(shape, out.contour, 1.0, 2);
        // The centre is 1 above the line and 4 from the arc's centre.
        const double x = std::sqrt(15.0);
        bool seen = false;
        for (const Segment& s : out.contour.segments()) {
            if (s.kind() == Segment::Kind::Arc && std::abs(s.radius() - 1.0) < kAreaSlack &&
                s.centre().x > 0.0) {
                QVERIFY(distance(s.centre(), Vec2{x, 1.0}) < tol::kSamePoint);
                QVERIFY(distance(s.start(), Vec2{x, 0.0}) < tol::kSamePoint);
                QVERIFY(distance(s.end(), Vec2{x, 1.0} * 1.25) < tol::kSamePoint);
                seen = true;
            }
        }
        QVERIFY(seen);

        // Outside the arc: a concave corner where a line meets a half disc cut into a
        // block. The arc runs clockwise, and the centre lies outside its circle.
        const Contour bite = *ContourBuilder({-10, 0})
                                  .lineTo({-5, 0})
                                  .arcTo({5, 0}, -1.0)
                                  .lineTo({10, 0})
                                  .lineTo({10, 10})
                                  .lineTo({-10, 10})
                                  .close();
        const CornerOutcome outside = fillet(bite, 1.0, {1, 2});
        QCOMPARE(outside.corners, reports({{1, R::Treated}, {2, R::Treated}}));
        checkFillets(bite, outside.contour, 1.0, 2);
    }

    void filletBetweenArcs() {
        const Contour shape = lens();
        const CornerOutcome out = fillet(shape, 0.5, {});
        QCOMPARE(out.corners, reports({{0, R::Treated}, {1, R::Treated}}));
        checkFillets(shape, out.contour, 0.5, 2);
        QCOMPARE(countKind(out.contour, Segment::Kind::Line), 0);
        QVERIFY(out.contour.signedArea() < shape.signedArea());
    }

    // The fillet lies along its edges where it touches them; with a large radius
    // the two run within kSamePoint of each other for a long way, which must not
    // count as cutting the contour.
    void largeRadiiTouchWithoutCutting() {
        for (const double scale : {1.0, 100.0, 1e4}) {
            const CornerOutcome square = fillet(rectangle(10 * scale, 10 * scale), 4.9 * scale, {});
            QCOMPARE(square.corners,
                     reports({{0, R::Treated}, {1, R::Treated}, {2, R::Treated}, {3, R::Treated}}));
            const CornerOutcome half = fillet(dee(5.0 * scale), 2.0 * scale, {});
            QCOMPARE(half.corners, reports({{0, R::Treated}, {1, R::Treated}}));
            const CornerOutcome pointed =
                fillet(lens().transformed(Transform::scaling(scale, scale)), 0.5 * scale, {});
            QCOMPARE(pointed.corners, reports({{0, R::Treated}, {1, R::Treated}}));
        }
    }

    void noFitInsideASmallArc() {
        const CornerOutcome out = fillet(dee(0.8), 1.0, {});
        QCOMPARE(out.corners, reports({{0, R::NoFit}, {1, R::NoFit}}));
        QVERIFY(sameShape(out.contour, dee(0.8)));
    }

    void competingCornersOnAShortEdge() {
        // The ends are 1.5 long, so only one of their two corners has room. The one
        // further left, then lower, wins.
        const CornerOutcome out = fillet(rectangle(10, 1.5), 1.0, {});
        QCOMPARE(
            out.corners,
            reports(
                {{0, R::Treated}, {1, R::Treated}, {2, R::EdgeTooShort}, {3, R::EdgeTooShort}}));
        // An edge shorter than the tangent leaves no room at all.
        const CornerOutcome thin = fillet(rectangle(10, 0.5), 1.0, {});
        QCOMPARE(thin.corners, reports({{0, R::EdgeTooShort},
                                        {1, R::EdgeTooShort},
                                        {2, R::EdgeTooShort},
                                        {3, R::EdgeTooShort}}));
        QVERIFY(sameShape(thin.contour, rectangle(10, 0.5)));
    }

    void arcThatCutsTheContour() {
        // An edge runs 0.2 inside the corner at the origin; an arc of radius 1 there
        // would cross it at (0.2, 0.4).
        const Contour hook = *ContourBuilder({10, 0})
                                  .lineTo({0, 0})
                                  .lineTo({0, 10})
                                  .lineTo({0.2, 10})
                                  .lineTo({0.2, 0.2})
                                  .lineTo({10, 0.2})
                                  .open();
        QCOMPARE(fillet(hook, 1.0, {1}).corners, reports({{1, R::CutsContour}}));
        QCOMPARE(fillet(hook, 0.1, {1}).corners, reports({{1, R::Treated}}));
    }

    void smoothVerticesAreNoCorners() {
        const Contour straight = *ContourBuilder({0, 0})
                                      .lineTo({5, 0})
                                      .lineTo({10, 0})
                                      .lineTo({10, 10})
                                      .lineTo({0, 10})
                                      .close();
        const CornerOutcome all = fillet(straight, 1.0, {});
        QCOMPARE(all.corners,
                 reports({{0, R::Treated}, {2, R::Treated}, {3, R::Treated}, {4, R::Treated}}));
        QCOMPARE(fillet(straight, 1.0, {1}).corners, reports({{1, R::NoCorner}}));
        QCOMPARE(chamfer(straight, 1.0, {1}).corners, reports({{1, R::NoCorner}}));

        // Bent by 4e-8: rounding or cutting it would move the contour by far less
        // than kSamePoint.
        const Contour bent = *ContourBuilder({0, 0})
                                  .lineTo({5, 1e-7})
                                  .lineTo({10, 0})
                                  .lineTo({10, 10})
                                  .lineTo({0, 10})
                                  .close();
        QCOMPARE(fillet(bent, 1.0, {1}).corners, reports({{1, R::NoCorner}}));
        QCOMPARE(chamfer(bent, 1.0, {1}).corners, reports({{1, R::NoCorner}}));
        QCOMPARE(fillet(bent, 1.0, {}).corners.size(), std::size_t{4});

        // A rounded rectangle has no corners left.
        const double t = std::tan(pi / 8.0);
        const Contour rounded = *ContourBuilder({1, 0})
                                     .lineTo({9, 0})
                                     .arcTo({10, 1}, t)
                                     .lineTo({10, 5})
                                     .arcTo({9, 6}, t)
                                     .lineTo({1, 6})
                                     .arcTo({0, 5}, t)
                                     .lineTo({0, 1})
                                     .arcTo({1, 0}, t)
                                     .close();
        const CornerOutcome none = fillet(rounded, 0.5, {});
        QVERIFY(none.corners.empty());
        QVERIFY(sameShape(none.contour, rounded));
    }

    void openContoursKeepTheirEnds() {
        const Contour path = *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).open();
        const CornerOutcome out = fillet(path, 2.0, {});
        QCOMPARE(out.corners, reports({{1, R::Treated}}));
        QVERIFY(!out.contour.closed());
        QCOMPARE(out.contour.start(), (Vec2{0, 0}));
        QCOMPARE(out.contour.end(), (Vec2{10, 10}));
        QCOMPARE(fillet(path, 2.0, {0, 2, 7}).corners,
                 reports({{0, R::NoCorner}, {2, R::NoCorner}, {7, R::NoCorner}}));
    }

    void curvedEdges() {
        const Contour shape =
            *ContourBuilder({0, 0}).lineTo({10, 0}).cubicTo({12, 4}, {8, 8}, {0, 10}).close();
        const auto all = reports({{0, R::Treated}, {1, R::Treated}, {2, R::Treated}});
        const CornerOutcome out = fillet(shape, 1.0, {});
        QCOMPARE(out.corners, all);
        QCOMPARE(countKind(out.contour, Segment::Kind::Arc), 3);
        checkCurved(shape, out.contour, 1.0);
        const CornerOutcome back = fillet(shape.reversed(), 1.0, {});
        QCOMPARE(back.corners, all);
        QVERIFY(std::abs(back.contour.signedArea() + out.contour.signedArea()) < kAreaSlack);
        const Contour gentle =
            *ContourBuilder({0, 0}).lineTo({10, 0}).cubicTo({10, 3}, {10, 7}, {9.9, 10}).open();
        QCOMPARE(fillet(gentle, 5.0, {1}).corners, reports({{1, R::Treated}}));
        QCOMPARE(fillet(gentle, 15.0, {1}).corners, reports({{1, R::EdgeTooShort}}));
    }

    // The curve turns back on itself within less than the radius.
    void tooBentACurve() {
        const Contour hook =
            *ContourBuilder({-20, 0}).lineTo({0, 0}).cubicTo({0, 1.3}, {-2, 1.3}, {-2, 0.1}).open();
        QCOMPARE(fillet(hook, 0.2, {1}).corners, reports({{1, R::Treated}}));
        QCOMPARE(fillet(hook, 5.0, {1}).corners, reports({{1, R::NoFit}}));
    }

    // One curve that is both edges of the only corner.
    void drop() {
        const Contour drop = *ContourBuilder({0, 0}).cubicTo({10, 10}, {-10, 10}, {0, 0}).close();
        for (const Contour& shape : {drop, drop.reversed()}) {
            const CornerOutcome out = fillet(shape, 0.5, {});
            QCOMPARE(out.corners, reports({{0, R::Treated}}));
            QCOMPARE(out.contour.segments().size(), std::size_t(2));
            checkCurved(shape, out.contour, 0.5);
            QCOMPARE(fillet(shape, 50.0, {}).corners.front().result == R::Treated, false);
        }
    }

    // Lines and arcs that are written as cubics get the arc that they get as they are.
    void curvesThatAreLinesAndArcs() {
        std::mt19937 random(22);
        std::uniform_real_distribution<double> unit(-1.0, 1.0);
        std::uniform_real_distribution<double> radii(0.05, 8.0);
        int treated = 0;
        int refused = 0;
        for (int i = 0; i < 3000; ++i) {
            const Vec2 a{-5.0 + unit(random), 5.0 * unit(random)};
            const Vec2 c{5.0 + unit(random), 5.0 * unit(random)};
            const Vec2 v{2.0 * unit(random), 2.0 * unit(random)};
            // Arcs of up to some 45 degrees, which a cubic follows to about 1e-5 of the radius.
            const double bulges[] = {random() % 2 ? 0.2 * unit(random) : 0.0,
                                     random() % 2 ? 0.2 * unit(random) : 0.0};
            const Contour plain = *ContourBuilder(a).arcTo(v, bulges[0]).arcTo(c, bulges[1]).open();
            const int which = 1 + i % 3; // the first edge, the second, or both
            ContourBuilder build(a);
            for (std::size_t k = 0; k < 2; ++k) {
                const Segment& s = plain.segments()[k];
                if (which & (1 << k)) {
                    const Segment cubic = asCubic(s);
                    build.cubicTo(cubic.control1(), cubic.control2(), cubic.end());
                } else {
                    build.arcTo(s.end(), bulges[k]);
                }
            }
            const Contour curved = *build.open();
            const double radius = radii(random);
            const CornerOutcome want = fillet(plain, radius, {1});
            const CornerOutcome out = fillet(curved, radius, {1});
            const QByteArray name = QByteArray::number(i);
            if (want.corners != out.corners) {
                // Only where a little more or less of an edge decides.
                const R other = fillet(plain, radius * 1.001, {1}).corners.front().result;
                const R less = fillet(plain, radius * 0.999, {1}).corners.front().result;
                QVERIFY2(other != less || want.corners.front().result != R::Treated, name);
                QVERIFY2(out.corners.front().result != R::Treated || other != less, name);
                continue;
            }
            if (want.corners.front().result != R::Treated) {
                ++refused;
                QVERIFY(sameShape(out.contour, curved));
                continue;
            }
            ++treated;
            QCOMPARE(out.contour.segments().size(), std::size_t(3));
            const Segment& arc = out.contour.segments()[1];
            const Segment& wanted = want.contour.segments()[1];
            QVERIFY2(std::abs(arc.radius() - radius) < 1e-5, name);
            // Between edges that are nearly one line or lie nearly on each other, the centre
            // moves much further than the edges do.
            QVERIFY2(distance(arc.centre(), wanted.centre()) < 0.02, name);
            QVERIFY2(arc.sweep() * wanted.sweep() > 0.0, name);
            checkCurved(curved, out.contour, radius);
            if (QTest::currentTestFailed())
                QFAIL(name);
        }
        QVERIFY(treated > 1500);
        QVERIFY(refused > 20);
    }

    void randomCurves() {
        std::mt19937 random(23);
        std::uniform_real_distribution<double> unit(-1.0, 1.0);
        std::uniform_real_distribution<double> radii(0.05, 2.0);
        const auto near = [&](double x, double y) {
            return Vec2{x + 3.0 * unit(random), y + 3.0 * unit(random)};
        };
        int treated = 0;
        for (int i = 0; i < 3000; ++i) {
            const Vec2 v = near(0, 0);
            const Contour shape = *ContourBuilder(near(-10, 0))
                                       .cubicTo(near(-7, 0), near(-3, 0), v)
                                       .cubicTo(near(3, 0), near(7, 0), near(10, 0))
                                       .open();
            const double radius = radii(random);
            const CornerOutcome out = fillet(shape, radius, {1});
            const CornerOutcome back = fillet(shape.reversed(), radius, {1});
            QCOMPARE(back.corners, out.corners);
            if (out.corners.front().result != R::Treated)
                continue;
            ++treated;
            checkCurved(shape, out.contour, radius);
            QVERIFY(distance(back.contour.segments()[1].centre(),
                             out.contour.segments()[1].centre()) < tol::kSamePoint);
            if (QTest::currentTestFailed())
                QFAIL(QByteArray::number(i));
        }
        QVERIFY2(treated > 2000, QByteArray::number(treated));
    }

    // An ellipse and a star tip in one outline, as the owner drew it.
    void starOnAnEllipse() {
        const Contour shape = *ContourBuilder({570, 720})
                                   .lineTo({880, 690})
                                   .lineTo({575, 900})
                                   .lineTo({530, 760})
                                   .cubicTo({430, 800}, {170, 720}, {170, 550})
                                   .cubicTo({170, 300}, {640, 280}, {640, 550})
                                   .cubicTo({640, 615}, {615, 675}, {570, 720})
                                   .close();
        for (const double radius : {1.0, 5.0, 20.0}) {
            const CornerOutcome out = fillet(shape, radius, {0, 3});
            QCOMPARE(out.corners, reports({{0, R::Treated}, {3, R::Treated}}));
            checkCurved(shape, out.contour, radius);
            // Both are hollow, so the shape gains.
            QVERIFY(std::abs(out.contour.signedArea()) > std::abs(shape.signedArea()));
        }
    }

    // The side of a sharp tip between a line and a curve whose handle there says nothing: it has no
    // length and lies along the line, or it points past the line and the curve soon comes back.
    void tipsWithTinyHandles_data() {
        QTest::addColumn<double>("handle");
        QTest::addColumn<double>("past");
        QTest::addColumn<double>("bend");
        QTest::newRow("none, along the line") << 0.0 << 0.0 << 0.0;
        for (const double handle : {1e-9, 1e-7, 1e-6}) {
            QTest::addRow("%g along the line", handle) << handle << 0.0 << 0.0;
            QTest::addRow("%g past the line", handle) << handle << 0.8 << 1.0;
        }
        QTest::newRow("long enough to count") << 1e-4 << 0.01 << 1.0;
    }
    void tipsWithTinyHandles() {
        QFETCH(const double, handle);
        QFETCH(const double, past);
        QFETCH(const double, bend);
        for (int k = 0; k < 400; ++k) {
            const double angle = 0.0157 * k;
            const double side = k % 2 == 0 ? 1.0 : -1.0;
            const auto at = [&](double x, double y) {
                y *= side;
                return Vec2{x * std::cos(angle) - y * std::sin(angle) + 300.0,
                            x * std::sin(angle) + y * std::cos(angle) - 200.0};
            };
            ContourBuilder build(at(-20, 0));
            build.lineTo(at(0, 0));
            build.cubicTo(at(-handle * std::cos(past), -handle * std::sin(past)), at(-5, bend),
                          at(-5, 5));
            const Contour there = *build.open();
            // The curve is above the line, which comes from the left.
            QVERIFY2(turnAt(there, 1) * side > 0.0, qPrintable(QString::number(k)));
            QVERIFY2(turnAt(there.reversed(), 1) * side < 0.0, qPrintable(QString::number(k)));
        }
    }

    // Curves that leave the corner side by side, turn back within a tenth of a millimetre and cross
    // on the way. The bend at the corner does not say which is on the left where they part.
    void tipsOfCurvesThatTurnBack() {
        struct Tip {
            Vec2 out1, out2, outEnd, in2, in1, inStart;
        };
        const Tip tips[] = {
            {{0.049253, 0},
             {0.034741, -0.000096},
             {0.001777, -0.000532},
             {0.059909, 0},
             {0.039516, -0.000231},
             {0.038178, 0.000793}},
            {{0.099247, 0},
             {0.177279, 0.000041},
             {0.101465, -0.000943},
             {0.065187, 0},
             {0.095142, -0.000011},
             {0.043370, 0.000179}},
            {{0.056711, 0},
             {0.085783, 0.000484},
             {0.058055, -0.000678},
             {0.029926, 0},
             {0.048263, 0.000115},
             {0.011185, 0.000509}},
        };
        for (const Tip& tip : tips) {
            for (const double side : {1.0, -1.0}) {
                const auto at = [&](Vec2 p) { return Vec2{p.x, p.y * side}; };
                ContourBuilder build(at(tip.inStart));
                build.cubicTo(at(tip.in1), at(tip.in2), {0, 0});
                build.cubicTo(at(tip.out1), at(tip.out2), at(tip.outEnd));
                const Contour there = *build.open();
                QVERIFY(turnAt(there, 1) * side > 0.0);
                QVERIFY(turnAt(there.reversed(), 1) * side < 0.0);
            }
        }
    }

    void manyCurvesTakeNoTime() {
        ContourBuilder build({0, 0});
#ifdef __SANITIZE_ADDRESS__
        constexpr int kWaves = 500; // with the sanitizers 5000 take minutes
#else
        constexpr int kWaves = 5000;
#endif
        for (int i = 0; i < kWaves; ++i)
            build.cubicTo({10.0 * i + 2, 6}, {10.0 * i + 8, 6}, {10.0 * i + 10, 0});
        const Contour waves = *build.open();
        QElapsedTimer timer;
        timer.start();
        const CornerOutcome out = fillet(waves, 1.0, {});
        qInfo("%lld ms", static_cast<long long>(timer.elapsed()));
        QCOMPARE(out.corners.size(), std::size_t(kWaves - 1));
        for (const CornerReport& report : out.corners)
            QCOMPARE(report.result, R::Treated);
        QVERIFY(timer.elapsed() < 60000);
    }

    // Corners between lines and arcs of random bulge, filleted with random radii.
    // Whatever is treated must be an arc of the radius that joins both edges
    // without a kink where they are.
    void randomCorners() {
        std::mt19937 random(5);
        std::uniform_real_distribution<double> unit(-1.0, 1.0);
        std::uniform_real_distribution<double> radii(0.05, 3.0);
        int treated = 0;
        int refused = 0;
        for (int i = 0; i < 4000; ++i) {
            const Vec2 a{-5.0 + unit(random), 5.0 * unit(random)};
            const Vec2 c{5.0 + unit(random), 5.0 * unit(random)};
            const Vec2 v{2.0 * unit(random), 2.0 * unit(random)};
            ContourBuilder build(a);
            if (random() % 2)
                build.arcTo(v, 0.9 * unit(random));
            else
                build.lineTo(v);
            if (random() % 2)
                build.arcTo(c, 0.9 * unit(random));
            else
                build.lineTo(c);
            const auto made = build.open();
            QVERIFY(made);
            const double radius = radii(random);
            const CornerOutcome out = fillet(*made, radius, {1});
            QCOMPARE(out.corners.size(), std::size_t{1});
            if (out.corners.front().result != R::Treated) {
                ++refused;
                QVERIFY(sameShape(out.contour, *made));
                continue;
            }
            ++treated;
            QCOMPARE(out.contour.segments().size(), std::size_t{3});
            checkFillets(*made, out.contour, radius, 1);
            if (QTest::currentTestFailed())
                QFAIL(qPrintable(QStringLiteral("case %1").arg(i)));
            // The arc turns the way the corner did.
            const Segment& arc = out.contour.segments()[1];
            const double turn =
                cross(made->segments()[0].endDirection(), made->segments()[1].startDirection());
            QVERIFY(arc.sweep() * turn > 0.0);
        }
        QVERIFY(treated > 1000);
        QVERIFY(refused > 20);
    }

    void chamferSquare() {
        const CornerOutcome out = chamfer(rectangle(10, 10), 1.0, {});
        QCOMPARE(out.corners.size(), std::size_t{4});
        QCOMPARE(countKind(out.contour, Segment::Kind::Line), 8);
        QVERIFY(std::abs(out.contour.signedArea() - 98.0) < kAreaSlack);
        QVERIFY(distance(out.contour.start(), Vec2{0, 1}) < tol::kSamePoint);
    }

    void chamferCurvedEdges() {
        const Contour shapes[] = {
            dee(5.0), lens(),
            *ContourBuilder({0, 0}).lineTo({10, 0}).cubicTo({12, 4}, {8, 8}, {0, 10}).close()};
        for (const Contour& shape : shapes) {
            const CornerOutcome out = chamfer(shape, 1.0, {});
            QVERIFY(!out.corners.empty());
            // Each new line runs between two points 1 from a corner of the original.
            for (const CornerReport& report : out.corners) {
                QCOMPARE(report.result, R::Treated);
                const Vec2 corner = shape.segments()[report.vertex].start();
                bool found = false;
                for (const Segment& s : out.contour.segments())
                    found =
                        found || (s.kind() == Segment::Kind::Line &&
                                  std::abs(distance(s.start(), corner) - 1.0) < tol::kSamePoint &&
                                  std::abs(distance(s.end(), corner) - 1.0) < tol::kSamePoint);
                QVERIFY(found);
            }
            QVERIFY(out.contour.signedArea() < shape.signedArea());
        }
    }

    void chamferTooLong() {
        QCOMPARE(chamfer(rectangle(10, 0.5), 1.0, {0}).corners, reports({{0, R::EdgeTooShort}}));
    }

    void edgesUsedUpExactly() {
        // The inscribed circle of a triangle with sides 3, 4 and 5 uses up all three.
        const Contour triangle = *ContourBuilder({0, 0}).lineTo({4, 0}).lineTo({0, 3}).close();
        for (const Contour& shape : {triangle, triangle.reversed()}) {
            const auto disc = fillet(shape, 1.0, {});
            QCOMPARE(disc.corners, reports({{0, R::Treated}, {1, R::Treated}, {2, R::Treated}}));
            QCOMPARE(disc.contour.segments().size(), std::size_t(3));
            QVERIFY(std::abs(std::abs(disc.contour.signedArea()) - pi) < 1e-5);
            for (const Segment& s : disc.contour.segments())
                QVERIFY(distance(s.centre(), {1, 1}) < 2.0 * tol::kSamePoint);
            // Two cuts of 1.5 use up the side of 3 only.
            QCOMPARE(countKind(chamfer(shape, 1.5, {}).contour, Segment::Kind::Line), 5);
        }

        // An open contour that is one corner becomes one arc.
        const Contour angle = *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).open();
        const auto arc = fillet(angle, 10.0, {});
        QCOMPARE(arc.corners, reports({{1, R::Treated}}));
        QCOMPARE(arc.contour.segments().size(), std::size_t(1));
        QCOMPARE(arc.contour.start(), Vec2(0, 0));
        QCOMPARE(arc.contour.end(), Vec2(10, 10));
    }

    void cutsThatWouldLeaveNothing() {
        // The first corner's line is the diagonal. The opposite corner's would be the
        // same line, and nothing would lie between them.
        const auto half = chamfer(rectangle(10, 10), 10.0, {});
        QCOMPARE(half.corners, reports({{0, R::Treated},
                                        {1, R::EdgeTooShort},
                                        {2, R::CutsContour},
                                        {3, R::EdgeTooShort}}));
        QVERIFY(std::abs(half.contour.signedArea() - 50.0) < kAreaSlack);
        // The line would lie on the third side.
        const Contour triangle = *ContourBuilder({0, 0}).lineTo({6, 0}).lineTo({3, 4}).close();
        const auto same = chamfer(triangle, 5.0, {2});
        QCOMPARE(same.corners, reports({{2, R::CutsContour}}));
        QCOMPARE(same.contour, triangle);
    }

    // One edge is used up, and thousandths of a millimetre of the arc remain: two lines
    // there and back. Shorter by more than that, something is left.
    void chamferAsLongAsTheShape() {
        for (int pose = 0; pose < 20; ++pose) {
            const Vec2 at{100.0 * pose, 57.0 * pose};
            const Vec2 across = rotated(Vec2{10, 0}, 0.157 * pose);
            const Contour half =
                *ContourBuilder(at - across).lineTo(at + across).arcTo(at - across, 1.0).close();
            for (const double less : {0.0, 1e-9, 5e-7}) {
                const auto refused = chamfer(half, 20 - less, {0});
                QCOMPARE(refused.corners, reports({{0, R::CutsContour}}));
                QCOMPARE(refused.contour, half);
            }
            const auto treated = chamfer(half, 19.0, {0});
            QCOMPARE(treated.corners, reports({{0, R::Treated}}));
            QVERIFY(treated.contour.signedArea() > 1.0);
        }
    }

    // The two halves of a figure eight have opposite areas, which says nothing about
    // whether there is something left.
    void figureEight() {
        const Contour eight =
            *ContourBuilder({0, 0}).lineTo({10, 10}).lineTo({10, 0}).lineTo({0, 10}).close();
        QCOMPARE(eight.signedArea(), 0.0);
        const auto all =
            reports({{0, R::Treated}, {1, R::Treated}, {2, R::Treated}, {3, R::Treated}});
        QCOMPARE(chamfer(eight, 1.0, {}).corners, all);
        QCOMPARE(fillet(eight, 1.0, {}).corners, all);
    }

    // Two cuts use up each upright edge. The loops cross further from the corners than the
    // cuts reach.
    void figureEightWithUsedUpEdges() {
        for (int pose = 0; pose < 40; ++pose) {
            const auto at = [pose](double x, double y) {
                return rotated(Vec2{x, y}, 0.157 * pose) + Vec2{13.0 * pose, 7.0 * pose};
            };
            const Contour eight = *ContourBuilder(at(0, 0))
                                       .lineTo(at(10, 10))
                                       .lineTo(at(10, 0))
                                       .lineTo(at(0, 10))
                                       .close();
            // With a vertex where the loops cross, on one or both of the ways through.
            const Contour once = *ContourBuilder(at(0, 0))
                                      .lineTo(at(5, 5))
                                      .lineTo(at(10, 10))
                                      .lineTo(at(10, 0))
                                      .lineTo(at(0, 10))
                                      .close();
            const Contour twice = *ContourBuilder(at(0, 0))
                                       .lineTo(at(5, 5))
                                       .lineTo(at(10, 10))
                                       .lineTo(at(10, 0))
                                       .lineTo(at(5, 5))
                                       .lineTo(at(0, 10))
                                       .close();
            // The same, with the two vertices not quite in one place.
            const Contour nearly = *ContourBuilder(at(0, 0))
                                        .lineTo(at(5, 5))
                                        .lineTo(at(10, 10))
                                        .lineTo(at(10, 0))
                                        .lineTo(at(5 + 5e-7, 5))
                                        .lineTo(at(0, 10))
                                        .close();
            for (const Contour& contour : {eight, once, twice, nearly, eight.reversed(),
                                           once.reversed(), twice.reversed(), nearly.reversed()}) {
                for (const auto& outcome :
                     {chamfer(contour, 5.0, {}), fillet(contour, 5.0 * std::tan(pi / 8.0), {})}) {
                    QCOMPARE(outcome.corners.size(), std::size_t(4));
                    for (const auto& corner : outcome.corners)
                        QCOMPARE(corner.result, R::Treated);
                }
            }
        }
    }

    // A contour that only touches itself has an area that counts.
    void pinchedInsideTheCorner() {
        for (int pose = 0; pose < 40; ++pose) {
            const auto at = [pose](double x, double y) {
                return rotated(Vec2{x, y}, 0.157 * pose) + Vec2{13.0 * pose, 7.0 * pose};
            };
            const Contour vertex = *ContourBuilder(at(0, 0))
                                        .lineTo(at(10, 0))
                                        .lineTo(at(6, 1))
                                        .lineTo(at(5, 0))
                                        .lineTo(at(4, 1))
                                        .lineTo(at(0, 10))
                                        .close();
            const Contour arc = *ContourBuilder(at(0, 0))
                                     .lineTo(at(10, 0))
                                     .lineTo(at(6, 1))
                                     .arcTo(at(4, 1), -1.0)
                                     .lineTo(at(0, 10))
                                     .close();
            // The edges on both sides of a tiny one meet, but it is one way through.
            const Vec2 step = rotated(Vec2{0.6e-6, -1.4e-6}, -0.3);
            const Contour tiny = *ContourBuilder(at(0, 0))
                                      .lineTo(at(10, 0))
                                      .lineTo(at(3, 3))
                                      .lineTo(at(3 + step.x, 3 + step.y))
                                      .lineTo(at(0, 10))
                                      .close();
            QCOMPARE(tiny.segments().size(), std::size_t(5));
            for (const Contour& contour : {vertex, arc, tiny}) {
                const auto outcome = chamfer(contour, 10.0, {0});
                QCOMPARE(outcome.corners, reports({{0, R::CutsContour}}));
                QCOMPARE(outcome.contour, contour);
            }
        }
    }

    // The contour goes on into the corner that is cut off, and crosses itself elsewhere. The
    // crossing must not hide that the cut would turn the rest inside out.
    void restInsideWithACrossingElsewhere() {
        const Vec2 along = (Vec2{3, 3} - Vec2{10, 0}) / length(Vec2{3, 3} - Vec2{10, 0});
        const Vec2 aside = perpendicular(along);
        const Vec2 knot = Vec2{10, 0} + along * 3.5;
        const double nearly = std::sin(0.0015);
        for (int pose = 0; pose < 40; ++pose) {
            const auto at = [pose](Vec2 p) {
                return rotated(p, 0.157 * pose) + Vec2{13.0 * pose, 7.0 * pose};
            };
            const Contour loop = *ContourBuilder(at({0, 0}))
                                      .lineTo(at({10, 0}))
                                      .lineTo(at({2, 4}))
                                      .lineTo(at({4, 2}))
                                      .lineTo(at({0, 10}))
                                      .close();
            const Contour knotted = *ContourBuilder(at({0, 0}))
                                         .lineTo(at({10, 0}))
                                         .lineTo(at(knot + along * 1e-3))
                                         .lineTo(at(knot + along * 0.5e-3 + aside * 1e-3))
                                         .lineTo(at(knot))
                                         .lineTo(at(knot - aside * 1e-3))
                                         .lineTo(at({3, 3}))
                                         .lineTo(at({0, 10}))
                                         .close();
            // The third side starts inside the first edge and comes back over it.
            const Contour outward = *ContourBuilder(at({0, 0}))
                                         .lineTo(at({10, 0}))
                                         .lineTo(at({6, 4 * nearly}))
                                         .lineTo(at({5, -0.1}))
                                         .lineTo(at({3, 3}))
                                         .lineTo(at({0, 10}))
                                         .close();
            for (const Contour& shape : {loop, knotted, outward}) {
                for (const Contour& contour : {shape, shape.reversed()}) {
                    const auto outcome = chamfer(contour, 10.0, {0});
                    QCOMPARE(outcome.corners, reports({{0, R::CutsContour}}));
                    QCOMPARE(outcome.contour, contour);
                }
            }
            const Contour star = *ContourBuilder(at({5, 5}))
                                      .lineTo(at({10, 20}))
                                      .lineTo(at({0, 10}))
                                      .lineTo(at({10, 0}))
                                      .lineTo(at({0, 15}))
                                      .close();
            QCOMPARE(chamfer(star, 10.0 * std::sqrt(2.0), {2}).corners,
                     reports({{2, R::CutsContour}}));
        }
    }

    // Only one edge is used up, and there is much left around the corner. Still the contour
    // comes over that edge into the corner that is cut off, and goes on from its end.
    void restInsideAtOneEnd() {
        for (int pose = 0; pose < 40; ++pose) {
            const auto at = [pose](double x, double y) {
                return rotated(Vec2{x, y}, 0.157 * pose) + Vec2{13.0 * pose, 7.0 * pose};
            };
            // The second comes along the edge at less than 0.1 degrees, the third from outside.
            for (const auto& [x, expected] :
                 {std::pair(3.0, R::CutsContour), std::pair(0.0105, R::CutsContour),
                  std::pair(-3.0, R::Treated)}) {
                const Contour contour = *ContourBuilder(at(0, 0))
                                             .lineTo(at(20, 0))
                                             .lineTo(at(20, 30))
                                             .lineTo(at(-10, 30))
                                             .lineTo(at(-10, 3))
                                             .lineTo(at(x, 3))
                                             .lineTo(at(0, 10))
                                             .close();
                for (const Contour& way : {contour, contour.reversed()}) {
                    const auto outcome = chamfer(way, 10.0, {0});
                    QCOMPARE(outcome.corners, reports({{0, expected}}));
                    QCOMPARE(outcome.contour == way, expected == R::CutsContour);
                }
            }
        }
    }

    // Where the neighbour's cut goes on from the used-up end, the edge behind the
    // neighbour does not count, though it leads back over the corner that is cut off.
    void usedUpBesideASharpNeighbour() {
        const std::vector<Vec2> points{{0, 0}, {8, 0}, {2, 2.6}, {8, 12}, {8, 8}, {0, 12}};
        const std::size_t n = points.size();
        for (std::size_t first = 0; first < n; ++first) {
            ContourBuilder builder(points[first]);
            for (std::size_t i = 1; i < n; ++i)
                builder.lineTo(points[(first + i) % n]);
            const Contour forward = *builder.close();
            for (const Contour& contour : {forward, forward.reversed()}) {
                std::vector<std::size_t> corners;
                for (std::size_t i = 0; i < n; ++i)
                    if (contour.segments()[i].start().y == 0.0)
                        corners.push_back(i);
                QCOMPARE(corners.size(), std::size_t(2));
                QCOMPARE(chamfer(contour, 4.0, corners).corners,
                         reports({{corners[0], R::Treated}, {corners[1], R::Treated}}));
            }
        }
    }

    // Arcs a little too long for their joins, as rounded bulges make them. The circle
    // that touches the edges' own lines and circles there lies beside the edges.
    void roundedBulges() {
        const Contour plate = *ContourBuilder({1, 0})
                                   .lineTo({99, 0})
                                   .arcTo({100, 1}, 0.415)
                                   .lineTo({100, 79})
                                   .arcTo({99, 80}, 0.415)
                                   .lineTo({1, 80})
                                   .arcTo({0, 79}, 0.415)
                                   .lineTo({0, 1})
                                   .arcTo({1, 0}, 0.415)
                                   .close();
        for (const auto& [vertex, result] : fillet(plate, 6.0, {}).corners)
            QVERIFY(result != R::EdgeTooShort);
    }

    // Many programs write six decimals, which bends every smooth join of a rounded plate.
    // Only a corner somebody asks for is cut there.
    void joinsBentByRounding() {
        const double bulge = 0.414214;
        const Contour plate = *ContourBuilder({20, 0})
                                   .lineTo({80, 0})
                                   .arcTo({100, 20}, bulge)
                                   .lineTo({100, 60})
                                   .arcTo({80, 80}, bulge)
                                   .lineTo({20, 80})
                                   .arcTo({0, 60}, bulge)
                                   .lineTo({0, 20})
                                   .arcTo({20, 0}, bulge)
                                   .close();
        for (const Contour& contour : {plate, plate.reversed()})
            for (const double size : {1.0, 3.0, 10.0, 19.0}) {
                for (const auto& outcome :
                     {chamfer(contour, size, {}), fillet(contour, size, {})}) {
                    QCOMPARE(outcome.corners, reports({}));
                    QCOMPARE(outcome.contour, contour);
                }
            }
        QCOMPARE(chamfer(plate, 3.0, {1}).corners, reports({{1, R::Treated}}));

        // A blunt corner that somebody drew is one, and a blunter one can be chosen.
        const auto roof = [](double rise) {
            return *ContourBuilder({0, 0})
                        .lineTo({100, 0})
                        .lineTo({100, 50})
                        .lineTo({50, 50 + rise})
                        .lineTo({0, 50})
                        .close();
        };
        QCOMPARE(chamfer(roof(0.03), 3.0, {}).corners.size(), std::size_t(5)); // 0.0012 rad
        QCOMPARE(chamfer(roof(0.02), 3.0, {}).corners.size(), std::size_t(4)); // 0.0008 rad
        QCOMPARE(chamfer(roof(0.02), 3.0, {3}).corners, reports({{3, R::Treated}}));
    }

    // Both edges are used up and the rest of the contour is what the corner would get.
    void restOnTheCut_data() {
        QTest::addColumn<bool>("round");
        QTest::addColumn<double>("bulge"); // of the third side, 0 for a straight cubic
        const double quarter = -std::tan(pi / 8.0);
        for (const double off : {0.0, 1e-13, 1e-9, 1e-7, 1e-5, -1e-13, -1e-9, -1e-7, -1e-5})
            QTest::addRow("arc off by %g", off) << true << quarter + off;
        QTest::newRow("cubic") << false << 0.0;
        for (const double off : {1e-9, 1e-7, 1e-5, -1e-9, -1e-7, -1e-5})
            QTest::addRow("flat arc %g", off) << false << off;
    }

    void restOnTheCut() {
        QFETCH(bool, round);
        QFETCH(double, bulge);
        ContourBuilder builder({0, 0});
        builder.lineTo({10, 0});
        if (bulge == 0.0)
            builder.cubicTo({7, 3}, {3, 7}, {0, 10});
        else
            builder.arcTo({0, 10}, bulge);
        const Contour gusset = *builder.close();
        for (const Contour& contour : {gusset, gusset.reversed()}) {
            const auto outcome = round ? fillet(contour, 10.0, {0}) : chamfer(contour, 10.0, {0});
            QCOMPARE(outcome.corners, reports({{0, R::CutsContour}}));
            QCOMPARE(outcome.contour, contour);
        }
    }

    // The rest of the contour lies within the corner that would be cut off. Nothing
    // crosses the cut, but the shape would be turned inside out.
    void restInsideTheCorner() {
        const auto dart = [](Vec2 tip) {
            return *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo(tip).lineTo({0, 10}).close();
        };
        for (const Contour& contour : {dart({3, 3}), dart({3, 3}).reversed(), dart({4.999, 5})}) {
            const auto outcome = chamfer(contour, 10.0, {0});
            QCOMPARE(outcome.corners, reports({{0, R::CutsContour}}));
            QCOMPARE(outcome.contour, contour);
        }
        // Beyond the cut something is left.
        const auto beyond = chamfer(dart({6, 6}), 10.0, {0});
        QCOMPARE(beyond.corners, reports({{0, R::Treated}}));
        QVERIFY(std::abs(beyond.contour.signedArea() - 10.0) < kAreaSlack);
        const auto arc = fillet(dart({3, 3}), 10.0, {0});
        QCOMPARE(arc.corners, reports({{0, R::Treated}}));
        QVERIFY(std::abs(arc.contour.signedArea() - (30.0 - (4.0 - pi) * 25.0)) < kAreaSlack);
        // The concave corner gains area, also with both of its edges used up.
        const auto concave = chamfer(dart({3, 3}), std::hypot(7.0, 3.0), {2});
        QCOMPARE(concave.corners, reports({{2, R::Treated}}));
        QVERIFY(std::abs(concave.contour.signedArea() - 50.0) < kAreaSlack);
    }

    // Another part of the contour crosses what would be cut away, and would be left hanging
    // outside the shape: its area would even change its sign.
    void cornersThatAreCrossed() {
        const double bulge = -std::tan(std::asin(8.23 / 20.0) / 4.0);
        const auto crossed = [bulge](double over, int pose) {
            const auto at = [pose](double x, double y) {
                return rotated(Vec2{x, y}, 0.157 * pose) + Vec2{13.0 * pose, 7.0 * pose};
            };
            return std::vector<std::pair<bool, Contour>>{
                // Both ends reach over the edges of the corner.
                {false, *ContourBuilder(at(0, 0))
                             .lineTo(at(10, 0))
                             .lineTo(at(10, -over))
                             .lineTo(at(3, 3))
                             .lineTo(at(-over, 10))
                             .lineTo(at(0, 10))
                             .close()},
                // The rest leaves along the edges, or along the cut, bends into the corner and
                // has a small loop there.
                {true, *ContourBuilder(at(0, 0))
                            .lineTo(at(10, 0))
                            .arcTo(at(1.77, 1.77), bulge)
                            .lineTo(at(1.77 + over / 4, 1.77))
                            .lineTo(at(1.77 + over / 5, 1.77 + over / 7))
                            .lineTo(at(1.77, 1.77))
                            .arcTo(at(0, 10), bulge)
                            .close()},
                {false, *ContourBuilder(at(0, 0))
                             .lineTo(at(10, 0))
                             .cubicTo(at(8, 2), at(4, 2), at(2, 2))
                             .lineTo(at(2 + over / 4, 2))
                             .lineTo(at(2 + over / 5, 2 - over / 7))
                             .lineTo(at(2, 2))
                             .cubicTo(at(2, 4), at(2, 8), at(0, 10))
                             .close()}};
        };
        for (int pose = 0; pose < 40; ++pose)
            for (const double over : {0.01, 0.1, 1.0})
                for (const auto& [round, shape] : crossed(over, pose))
                    for (const Contour& contour : {shape, shape.reversed()})
                        for (const double size : {10.0, 9.9}) {
                            const auto outcome =
                                round ? fillet(contour, size, {0}) : chamfer(contour, size, {0});
                            QVERIFY(outcome.corners == reports({{0, R::CutsContour}}) ||
                                    (round && outcome.corners == reports({{0, R::NoFit}})));
                            QCOMPARE(outcome.contour, contour);
                        }
    }

    // An edge that passes through the last thousandth of the tip leaves nothing that counts.
    void tipThatIsCrossed() {
        const auto crossed = [](double from) {
            return *ContourBuilder({0, 0})
                        .lineTo({10, 0})
                        .lineTo({10, -5})
                        .lineTo({5, from - 5})
                        .lineTo({from - 5, 5})
                        .lineTo({0, 10})
                        .close();
        };
        QCOMPARE(chamfer(crossed(0.001), 2.0, {0}).corners, reports({{0, R::Treated}}));
        QCOMPARE(chamfer(crossed(0.01), 2.0, {0}).corners, reports({{0, R::CutsContour}}));
    }

    // The arc comes over the line 4 from the corner and round to it: no other part, but the
    // corner is crossed all the same.
    void edgesThatCrossEachOther() {
        const Vec2 centre{2, -3};
        const double radius = std::sqrt(13.0);
        const Vec2 above = centre + Vec2{0, radius};
        // Clockwise from above over (4, 0) and round below to the corner.
        const double sweep = -2.0 * std::numbers::pi + std::atan2(2.0, 3.0);
        const Contour loop = *ContourBuilder({0, 0})
                                  .lineTo({20, 0})
                                  .lineTo({20, 10})
                                  .lineTo({2, 10})
                                  .lineTo(above)
                                  .arcTo({0, 0}, std::tan(sweep / 4.0))
                                  .close();
        const CornerOutcome past = chamfer(loop, 6.0, {0});
        QCOMPARE(past.corners, reports({{0, R::CutsContour}}));
        QCOMPARE(past.contour, loop);
        QCOMPARE(chamfer(loop, 3.0, {0}).corners, reports({{0, R::Treated}}));
    }

    // An edge that runs along the cut, inside it, is another part that passes through.
    void edgeAlongTheCut() {
        const Contour crossed = *ContourBuilder({0, 0})
                                     .lineTo({10, 0})
                                     .lineTo({10, -5})
                                     .lineTo({-5, 10})
                                     .lineTo({0, 10})
                                     .close();
        QCOMPARE(chamfer(crossed, 4.999, {0}).corners, reports({{0, R::Treated}}));
        const double deep = 5.0 + 2.0 * std::numbers::sqrt2 * tol::kCurve;
        for (const double size : {1.0001 * deep, 5.1, 8.0})
            QCOMPARE(chamfer(crossed, size, {0}).corners, reports({{0, R::CutsContour}}));
    }

    // Review of M4-24. The middle of the upper edge lies exactly on a corner with a curved edge, as
    // snapping to a middle gives. Far from the origin the angle seen from there took seconds.
    void anotherEdgeTouchesTheCornerOfACurve() {
        const Vec2 corner{200000, 100000};
        const auto at = [&](double x, double y) { return corner + Vec2{x, y}; };
        const Contour outline = *ContourBuilder(corner)
                                     .cubicTo(at(4, -14), at(8, -24), at(20, -40))
                                     .lineTo(at(60, -40))
                                     .lineTo(at(60, 0))
                                     .lineTo(at(-60, 0))
                                     .lineTo(at(-60, -40))
                                     .lineTo(at(-20, -40))
                                     .close();
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(chamfer(outline, 1.0, {0}).corners, reports({{0, R::Treated}}));
        const qint64 taken = timer.elapsed();
        QVERIFY2(taken < 500, qPrintable(QStringLiteral("%1 ms").arg(taken)));
    }

    // Random contours of straight edges that cross each other as they like. Whether another
    // edge passes through the triangle that a chamfer cuts off is asked by a plain test of
    // which side points are on.
    void chamferOfRandomCrossingContours() {
        std::mt19937 random(11);
        std::uniform_real_distribution<double> place(0.0, 10.0);
        const auto cross3 = [](Vec2 a, Vec2 b, Vec2 c) { return cross(b - a, c - a); };
        const auto meets = [&](Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
            return cross3(a, b, c) * cross3(a, b, d) < 0.0 &&
                   cross3(c, d, a) * cross3(c, d, b) < 0.0;
        };
        int treated = 0;
        int refused = 0;
        for (int i = 0; i < 3000; ++i) {
            std::vector<Vec2> points;
            const int count = 4 + i % 6;
            for (int k = 0; k < count; ++k)
                points.push_back({place(random), place(random)});
            const double size = 0.2 + place(random) / 2.0;
            const Vec2 corner = points[0];
            if (distance(points[1], corner) < size || distance(points.back(), corner) < size)
                continue;
            const auto along = [&](Vec2 end, double reach) {
                return corner + (end - corner) * (reach / distance(end, corner));
            };
            const Vec2 out = along(points[1], size);
            const Vec2 in = along(points.back(), size);
            bool throughCut = false;
            bool throughCorner = false;
            // What passes only through the last few thousandths of the tip does not count.
            bool throughTip = false;
            for (std::size_t k = 1; k + 1 < points.size(); ++k) {
                const Vec2 a = points[k];
                const Vec2 b = points[k + 1];
                throughCut = throughCut || meets(a, b, in, out);
                throughCorner =
                    throughCorner || meets(a, b, corner, in) || meets(a, b, corner, out);
                throughTip = throughTip || meets(a, b, corner, along(points[1], 0.01)) ||
                             meets(a, b, corner, along(points.back(), 0.01));
            }
            if (throughTip)
                continue;
            ContourBuilder builder(corner);
            for (std::size_t k = 1; k < points.size(); ++k)
                builder.lineTo(points[k]);
            const auto outcome = chamfer(*builder.close(), size, {0});
            const R expected = throughCut || throughCorner ? R::CutsContour : R::Treated;
            QCOMPARE(outcome.corners, reports({{0, expected}}));
            treated += expected == R::Treated ? 1 : 0;
            refused += throughCorner && !throughCut ? 1 : 0;
        }
        QVERIFY(treated > 300);
        QVERIFY(refused > 50);
    }

    // The largest circle in a half disc and in a lens uses up both edges, half
    // from either end, and the edges moved by its radius only just touch. Rounding must
    // not decide whether they do, wherever on the sheet the shape lies.
    void largestCircleInAnyPose() {
        const Contour half = dee(10.0);
        const Contour thin =
            *ContourBuilder({-10, 0}).arcTo({10, 0}, 0.2).arcTo({-10, 0}, 0.2).close();
        std::mt19937 random(5);
        std::uniform_real_distribution<double> angle(0.0, 360.0);
        std::uniform_real_distribution<double> place(-3000.0, 3000.0);
        for (int i = 0; i < 300; ++i) {
            const Transform pose = compose(Transform::translation({place(random), place(random)}),
                                           Transform::rotationDegrees(angle(random)));
            for (const auto& [shape, radius] : {std::pair(half, 5.0), std::pair(thin, 2.0)}) {
                const auto outcome = fillet(shape.transformed(pose), radius, {});
                QCOMPARE(outcome.corners, reports({{0, R::Treated}, {1, R::Treated}}));
                QVERIFY(std::abs(outcome.contour.signedArea() - pi * radius * radius) < 1e-4);
            }
        }
        // A little smaller, and a little of the edges is left. A little larger, and it
        // does not fit.
        const auto smaller = fillet(half, 4.999, {});
        QCOMPARE(smaller.corners, reports({{0, R::Treated}, {1, R::Treated}}));
        QCOMPARE(smaller.contour.segments().size(), 4u);
        const auto larger = fillet(half, 5.001, {});
        QCOMPARE(larger.corners, reports({{0, R::NoFit}, {1, R::NoFit}}));
    }
};

HOBEL_TEST_MAIN(TestFillet)
#include "tst_fillet.moc"
