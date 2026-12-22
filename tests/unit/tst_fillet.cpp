// SPDX-License-Identifier: EUPL-1.2
#include "geom/corner.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "support/test_main.h"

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

    void cubicEdgesAreRefused() {
        const Contour shape =
            *ContourBuilder({0, 0}).lineTo({10, 0}).cubicTo({12, 4}, {8, 8}, {0, 10}).close();
        QCOMPARE(fillet(shape, 1.0, {}).corners,
                 reports({{0, R::Treated}, {1, R::CubicEdge}, {2, R::CubicEdge}}));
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
};

HOBEL_TEST_MAIN(TestFillet)
#include "tst_fillet.moc"
