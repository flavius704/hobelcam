// SPDX-License-Identifier: EUPL-1.2
#include "geom/corner.h"
#include "geom/intersect.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

constexpr double kClose = 1e-9;
// Points nearer the outline than this are not judged. Arcs of r = 3 flattened in
// 128 steps are within 1e-3 of the true outline.
constexpr double kMargin = 1e-2;

double degrees(double d) {
    return d * pi / 180.0;
}

// From `leg` out along one edge to the corner at the origin and `leg` out along the
// other. The angle on the left is `angle`, symmetric about +y.
Contour wedge(double angle, double leg) {
    const double s = std::sin(angle / 2.0);
    const double c = std::cos(angle / 2.0);
    return *ContourBuilder({-leg * s, leg * c}).lineTo({0, 0}).lineTo({leg * s, leg * c}).open();
}

// The same, closed by a line across: counter-clockwise, the corner is vertex 1.
Contour closedWedge(double angle, double leg) {
    const double s = std::sin(angle / 2.0);
    const double c = std::cos(angle / 2.0);
    return *ContourBuilder({-leg * s, leg * c}).lineTo({0, 0}).lineTo({leg * s, leg * c}).close();
}

Contour rectangle(double width, double height) {
    return *ContourBuilder({0, 0})
                .lineTo({width, 0})
                .lineTo({width, height})
                .lineTo({0, height})
                .close();
}

CornerOptions options(double radius, std::vector<std::size_t> vertices = {},
                      Side cutter = Side::Left, double largestAngle = degrees(179.0)) {
    CornerOptions result;
    result.cutter = cutter;
    result.radius = radius;
    result.largestAngle = largestAngle;
    result.vertices = std::move(vertices);
    return result;
}

std::vector<CornerReport>
reports(std::initializer_list<std::pair<std::size_t, CornerResult>> list) {
    std::vector<CornerReport> result;
    for (const auto& [vertex, outcome] : list)
        result.push_back({vertex, outcome});
    return result;
}

bool nearTo(Vec2 a, Vec2 b, double within = kClose) {
    return distance(a, b) <= within;
}

bool passesThrough(const Contour& contour, Vec2 p) {
    return std::any_of(contour.segments().begin(), contour.segments().end(),
                       [p](const Segment& s) { return s.start() == p; });
}

// Fine polyline of a contour, for a winding test.
std::vector<Vec2> flattened(const Contour& contour) {
    constexpr int kSteps = 128;
    std::vector<Vec2> points;
    for (const Segment& segment : contour.segments())
        for (int i = 0; i < (segment.kind() == Segment::Kind::Line ? 1 : kSteps); ++i)
            points.push_back(segment.pointAt(double(i) / kSteps));
    return points;
}

bool inside(const std::vector<Vec2>& polygon, Vec2 p) {
    int winding = 0;
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const Vec2 a = polygon[i];
        const Vec2 b = polygon[(i + 1) % polygon.size()];
        if (a.y <= p.y && b.y > p.y && cross(b - a, p - a) > 0)
            ++winding;
        else if (a.y > p.y && b.y <= p.y && cross(b - a, p - a) < 0)
            --winding;
    }
    return winding != 0;
}

double gapTo(const std::vector<Vec2>& polygon, Vec2 p) {
    double best = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const Vec2 a = polygon[i];
        const Vec2 b = polygon[(i + 1) % polygon.size()];
        const double t = std::clamp(dot(p - a, b - a) / dot(b - a, b - a), 0.0, 1.0);
        best = std::min(best, distance(p, a + (b - a) * t));
    }
    return best;
}

// Every point of the disc that is not within `margin` of the outline is inside.
bool covers(const std::vector<Vec2>& polygon, Vec2 centre, double radius, double margin) {
    constexpr int kSteps = 16;
    for (int i = -kSteps; i <= kSteps; ++i) {
        for (int j = -kSteps; j <= kSteps; ++j) {
            const Vec2 p = centre + Vec2{double(i), double(j)} * (radius / kSteps);
            if (distance(p, centre) <= radius && !inside(polygon, p) && gapTo(polygon, p) >= margin)
                return false;
        }
    }
    return true;
}

bool sameCycle(const Contour& a, const Contour& b) {
    const auto& x = a.segments();
    const auto& y = b.segments();
    if (x.size() != y.size())
        return false;
    for (std::size_t shift = 0; shift < x.size(); ++shift) {
        bool same = true;
        for (std::size_t i = 0; same && i < x.size(); ++i)
            same = x[i] == y[(i + shift) % x.size()];
        if (same)
            return true;
    }
    return false;
}

// What a dogbone adds at a corner between straight edges, worked out at
// discAtStraightCorners and slotBelowRightAngles.
double addedArea(double angle, double r) {
    if (angle >= pi / 2.0) {
        const double reach = 2.0 * r * std::cos(angle / 2.0);
        return pi * r * r - 0.5 * r * r * (2.0 * angle - std::sin(2.0 * angle)) -
               0.5 * reach * reach * std::sin(angle);
    }
    return 0.5 * pi * r * r + r * r / std::tan(angle / 2.0) - 2.0 * r * r;
}

double sweepOf(const Contour& contour) {
    double sum = 0.0;
    for (const Segment& s : contour.segments())
        if (s.kind() == Segment::Kind::Arc)
            sum += s.sweep();
    return sum;
}

// Every piece of the result lies on the circle or on the original.
bool onCircleOrOriginal(const Contour& result, const Contour& original, Vec2 centre, double r) {
    for (const Segment& s : result.segments()) {
        for (double t : {0.0, 0.25, 0.5, 0.75, 1.0}) {
            const Vec2 p = s.pointAt(t);
            bool onOriginal = false;
            for (const Segment& o : original.segments())
                onOriginal = onOriginal || nearTo(o.pointAt(nearestParameter(o, p)), p, 1e-7);
            const bool onCircle =
                s.kind() == Segment::Kind::Arc && std::abs(distance(p, centre) - r) <= 1e-9;
            if (!onCircle && !onOriginal)
                return false;
        }
    }
    return true;
}

} // namespace

class TestCorner : public QObject {
    Q_OBJECT

private slots:
    // Teeth from the left and from the right that nearly touch with their ends, so that the reliefs
    // at the corners would meet, though none reaches the other tooth. Reliefs are made from left to
    // right, so all those on the left are there before the first on the right.
    void reliefsThatMeetMuchEarlierOnes() {
        constexpr int kTeeth = 300;
        constexpr double kTop = 10.0 * kTeeth;
        ContourBuilder build({-20, kTop});
        build.lineTo({-20, -20});
        build.lineTo({20, -20});
        build.lineTo({20, kTop});
        build.lineTo({10, kTop});
        for (int i = kTeeth - 1; i >= 0; --i) {
            build.lineTo({10, 10.0 * i + 4});
            build.lineTo({0.5, 10.0 * i + 4});
            build.lineTo({0.5, 10.0 * i});
            build.lineTo({10, 10.0 * i});
        }
        build.lineTo({10, -10});
        build.lineTo({-10, -10});
        for (int i = 0; i < kTeeth; ++i) {
            build.lineTo({-10, 10.0 * i});
            build.lineTo({0, 10.0 * i});
            build.lineTo({0, 10.0 * i + 4});
            build.lineTo({-10, 10.0 * i + 4});
        }
        build.lineTo({-10, kTop});
        const Contour teeth = *build.close();
        const CornerOutcome out = dogbone(teeth, options(1.0));
        int refused = 0;
        for (const CornerReport& report : out.corners) {
            const double x = teeth.segments()[report.vertex].start().x;
            if (x == 0.0)
                QCOMPARE(report.result, CornerResult::Treated);
            if (x != 0.5)
                continue;
            QCOMPARE(report.result, CornerResult::CutsContour);
            ++refused;
        }
        QCOMPARE(refused, 2 * kTeeth);
    }

    void discAtStraightCorners_data();
    void discAtStraightCorners();
    void slotBelowRightAngles_data();
    void slotBelowRightAngles();
    void plainDiscLeavesMaterial();
    void squareInsideAndOutside();
    void otherSideIsReversed();
    void startsWithTheCutAtVertexZero();
    void shortEdges();
    void cutMeetingTheContour();
    void chosenVertices();
    void curvedEdges();
    void tboneRightAngle();
    void tboneEdgeChoice();
    void tboneEdgeByPlace();
    void tboneNearRightAngle();
    void exactlyAtTheLimit();
    void edgesAsLong();
    void cornersAsFarLeft();
    void tboneTouchAndEntry();
    void randomStars();
};

// Disc centre C = (0, r) on the bisector. For straight edges at angle θ it crosses
// each edge 2r·cos(θ/2) from the corner, so the arc it adds sweeps 2π − 2θ. The area
// added is the disc less the part inside the wedge: a triangle with two sides of
// 2r·cos(θ/2) at angle θ and the circular segment over a sweep of 2θ.
void TestCorner::discAtStraightCorners_data() {
    QTest::addColumn<double>("angle");
    for (double d : {90.0, 100.0, 120.0, 150.0, 170.0})
        QTest::addRow("%g", d) << degrees(d);
}

void TestCorner::discAtStraightCorners() {
    QFETCH(double, angle);
    const double r = 3.0;
    const double reach = 2.0 * r * std::cos(angle / 2.0);
    const Contour original = wedge(angle, 20.0);
    const CornerOutcome result = dogbone(original, options(r));
    QCOMPARE(result.corners, reports({{1, CornerResult::Treated}}));

    const auto& s = result.contour.segments();
    QCOMPARE(s.size(), std::size_t(4));
    QVERIFY(s[0].kind() == Segment::Kind::Line && s[3].kind() == Segment::Kind::Line);
    QVERIFY(nearTo(s[0].end(), Vec2{-std::sin(angle / 2.0), std::cos(angle / 2.0)} * reach));
    QVERIFY(nearTo(s[3].start(), Vec2{std::sin(angle / 2.0), std::cos(angle / 2.0)} * reach));
    QCOMPARE(s[1].end(), (Vec2{0, 0})); // exactly through the corner
    QVERIFY(std::abs(sweepOf(result.contour) - (2.0 * pi - 2.0 * angle)) < kClose);
    QVERIFY(onCircleOrOriginal(result.contour, original, {0, r}, r));

    // Long enough that the disc stays below the line across.
    const Contour closed = closedWedge(angle, 100.0);
    const CornerOutcome area = dogbone(closed, options(r, {1}));
    const double added = pi * r * r - 0.5 * r * r * (2.0 * angle - std::sin(2.0 * angle)) -
                         0.5 * reach * reach * std::sin(angle);
    QVERIFY(std::abs(area.contour.signedArea() - closed.signedArea() - added) < 1e-9);
}

// Below 90 degrees: the cutter's disc touches both edges with its centre F at
// r/sin(θ/2) on the bisector. The slot from there to C = (0, r) has sides x = ±r,
// which the edges cross at y = r·cot(θ/2). Area added: the half disc below y = r,
// the rectangle 2r wide from y = r to r·cot(θ/2), less the wedge's triangle below
// that, r²·cot(θ/2).
void TestCorner::slotBelowRightAngles_data() {
    QTest::addColumn<double>("angle");
    for (double d : {30.0, 60.0, 89.0})
        QTest::addRow("%g", d) << degrees(d);
}

void TestCorner::slotBelowRightAngles() {
    QFETCH(double, angle);
    const double r = 3.0;
    const double cot = 1.0 / std::tan(angle / 2.0);
    const CornerOutcome result = dogbone(wedge(angle, 40.0), options(r));
    QCOMPARE(result.corners, reports({{1, CornerResult::Treated}}));
    const auto& s = result.contour.segments();
    QCOMPARE(s.size(), std::size_t(6));
    const std::vector<Vec2> expected{{-r, r * cot}, {-r, r}, {0, 0}, {r, r}, {r, r * cot}};
    for (std::size_t i = 0; i < expected.size(); ++i)
        QVERIFY2(nearTo(s[i].end(), expected[i]), qPrintable(QString::number(i)));
    QCOMPARE(s[2].end(), (Vec2{0, 0}));
    QVERIFY(s[2].kind() == Segment::Kind::Arc && s[3].kind() == Segment::Kind::Arc);
    QVERIFY(std::abs(sweepOf(result.contour) - pi) < kClose);

    const Contour closed = closedWedge(angle, 40.0);
    const CornerOutcome area = dogbone(closed, options(r, {1}));
    const double added = 0.5 * pi * r * r + r * r * cot - 2.0 * r * r;
    QVERIFY(std::abs(area.contour.signedArea() - closed.signedArea() - added) < 1e-9);

    // The cutter gets from where it touches both edges to the corner.
    const auto polygon = flattened(area.contour);
    const double reachF = r / std::sin(angle / 2.0);
    for (int i = 0; i <= 10; ++i)
        QVERIFY(covers(polygon, {0, reachF + (r - reachF) * i / 10.0}, r, kMargin));
}

// Why dogbone() cuts a slot too: at 60 degrees with r = 3 a plain disc leaves about 0.35 mm of
// material in the cutter's way from F to C. Measured here against the wedge and the
// disc directly, which is what the slot is for.
void TestCorner::plainDiscLeavesMaterial() {
    const double r = 3.0;
    const double half = degrees(30.0);
    const auto outside = [&](Vec2 p) {
        const double toDisc = std::max(0.0, distance(p, {0, r}) - r);
        const double side = std::abs(p.x) * std::cos(half) - p.y * std::sin(half);
        const double along = std::abs(p.x) * std::sin(half) + p.y * std::cos(half);
        const double toWedge = along < 0 ? length(p) : std::max(0.0, side);
        return std::min(toDisc, toWedge);
    };
    double deepest = 0.0;
    for (int i = 0; i <= 200; ++i) {
        const Vec2 centre{0, r + r * i / 200.0}; // F is at 2r
        for (int k = 0; k < 720; ++k)
            deepest = std::max(deepest, outside(centre + rotated({r, 0}, k * pi / 360.0)));
    }
    QVERIFY2(deepest > 0.34 && deepest < 0.355, qPrintable(QString::number(deepest)));
}

void TestCorner::squareInsideAndOutside() {
    const double r = 3.0;
    const Contour square = rectangle(20, 20);
    const CornerOutcome inside = dogbone(square, options(r));
    QCOMPARE(inside.corners, reports({{0, CornerResult::Treated},
                                      {1, CornerResult::Treated},
                                      {2, CornerResult::Treated},
                                      {3, CornerResult::Treated}}));
    QCOMPARE(inside.contour.segments().size(), std::size_t(12));
    QVERIFY(std::abs(inside.contour.signedArea() - (400.0 + 4.0 * (0.5 * pi * r * r - r * r))) <
            1e-9);
    for (Vec2 p : {Vec2{0, 0}, Vec2{20, 0}, Vec2{20, 20}, Vec2{0, 20}})
        QVERIFY(passesThrough(inside.contour, p));

    // Cutting outside, the cutter reaches every corner of a square.
    const CornerOutcome outside = dogbone(square, options(r, {}, Side::Right));
    QVERIFY(outside.corners.empty());
    QCOMPARE(outside.contour, square);

    // An L: only the inner corner, vertex 3 at (10, 10), stops a cutter outside.
    const Contour ell = *ContourBuilder({0, 0})
                             .lineTo({20, 0})
                             .lineTo({20, 10})
                             .lineTo({10, 10})
                             .lineTo({10, 20})
                             .lineTo({0, 20})
                             .close();
    const CornerOutcome notch = dogbone(ell, options(r, {}, Side::Right));
    QCOMPARE(notch.corners, reports({{3, CornerResult::Treated}}));
    QVERIFY(std::abs(notch.contour.signedArea() - (ell.signedArea() - (0.5 * pi * r * r - r * r))) <
            1e-9);
    QVERIFY(passesThrough(notch.contour, {10, 10}));
}

void TestCorner::otherSideIsReversed() {
    const Contour ell = *ContourBuilder({0, 0})
                             .lineTo({20, 0})
                             .lineTo({20, 10})
                             .lineTo({10, 10})
                             .arcTo({4, 16}, 0.3)
                             .lineTo({0, 20})
                             .close();
    for (bool tee : {false, true}) {
        const auto run = [&](const Contour& c, Side side) {
            return tee ? tbone(c, options(2.0, {}, side), TboneEdge::Longer, degrees(30.0))
                       : dogbone(c, options(2.0, {}, side, degrees(150.0)));
        };
        const CornerOutcome left = run(ell, Side::Left);
        const CornerOutcome right = run(ell.reversed(), Side::Right);
        QVERIFY(!left.corners.empty());
        // The same segments; both start with the cut at vertex 0 if it has one.
        QVERIFY(sameCycle(right.contour, left.contour.reversed()));
        QCOMPARE(right.contour.segments().front().kind() == Segment::Kind::Arc,
                 left.contour.segments().front().kind() == Segment::Kind::Arc);
        // Vertex i of a closed contour is vertex (n - i) mod n of the reversed one.
        QCOMPARE(right.corners.size(), left.corners.size());
        for (const CornerReport& report : left.corners) {
            const CornerReport mirrored{(6 - report.vertex) % 6, report.result};
            QVERIFY(std::find(right.corners.begin(), right.corners.end(), mirrored) !=
                    right.corners.end());
        }
    }
    // Open: vertex 1 of a two-segment contour is vertex 1 of the reversed one too.
    const Contour open = wedge(degrees(70.0), 20.0);
    const CornerOutcome openLeft = dogbone(open, options(2.0));
    const CornerOutcome openRight = dogbone(open.reversed(), options(2.0, {}, Side::Right));
    QCOMPARE(openLeft.corners, reports({{1, CornerResult::Treated}}));
    QCOMPARE(openRight.corners, openLeft.corners);
    QCOMPARE(openRight.contour, openLeft.contour.reversed());
}

void TestCorner::startsWithTheCutAtVertexZero() {
    const double r = 3.0;
    const double reach = 2.0 * r * std::cos(pi / 4.0);
    const CornerOutcome left = dogbone(rectangle(20, 20), options(r, {0}));
    QVERIFY(left.contour.segments().front().kind() == Segment::Kind::Arc);
    QVERIFY(nearTo(left.contour.start(), {0, reach}));

    const CornerOutcome one = dogbone(rectangle(20, 20), options(r, {1}));
    QCOMPARE(one.contour.start(), (Vec2{0, 0}));

    // Clockwise, cutter on the right: the same corner, the cut still comes first.
    const Contour clockwise = rectangle(20, 20).reversed();
    const CornerOutcome right = dogbone(clockwise, options(r, {0}, Side::Right));
    QCOMPARE(right.corners, reports({{0, CornerResult::Treated}}));
    QVERIFY(right.contour.segments().front().kind() == Segment::Kind::Arc);
    QVERIFY(nearTo(right.contour.start(), {reach, 0}));
    QVERIFY(nearTo(right.contour.end(), {reach, 0}));
}

// 2r·cos(45°) = 4.24 from each corner: a 4 mm edge is too short for one cut, an 8 mm
// edge for two. The corner further left wins, then the lower one.
void TestCorner::shortEdges() {
    const double r = 3.0;
    const Contour small = rectangle(4, 4);
    const CornerOutcome none = dogbone(small, options(r));
    QCOMPARE(none.corners, reports({{0, CornerResult::EdgeTooShort},
                                    {1, CornerResult::EdgeTooShort},
                                    {2, CornerResult::EdgeTooShort},
                                    {3, CornerResult::EdgeTooShort}}));
    QCOMPARE(none.contour, small);

    const CornerOutcome some = dogbone(rectangle(10, 8), options(r));
    QCOMPARE(some.corners, reports({{0, CornerResult::Treated},
                                    {1, CornerResult::Treated},
                                    {2, CornerResult::EdgeTooShort},
                                    {3, CornerResult::EdgeTooShort}}));
    QVERIFY(std::abs(some.contour.signedArea() - (80.0 + 2.0 * (0.5 * pi * r * r - r * r))) < 1e-9);

    // The same corners win whichever vertex the contour starts at.
    const Contour turned =
        *ContourBuilder({10, 8}).lineTo({0, 8}).lineTo({0, 0}).lineTo({10, 0}).close();
    QCOMPARE(dogbone(turned, options(r)).corners, reports({{0, CornerResult::EdgeTooShort},
                                                           {1, CornerResult::EdgeTooShort},
                                                           {2, CornerResult::Treated},
                                                           {3, CornerResult::Treated}}));

    // The cut leaves a 90 degree corner 2r·cos(45°) from it: exactly at the end of
    // a 4 mm edge when r = 2√2.
    QCOMPARE(dogbone(wedge(degrees(90.0), 4.0), options(2.0 * std::sqrt(2.0))).corners,
             reports({{1, CornerResult::EdgeTooShort}}));
    // Two cuts on an 8 mm edge that leave less than kSamePoint of it are as bad as
    // two that overlap.
    const auto fits = [](double gap) { return (8.0 - gap) / (2.0 * std::sqrt(2.0)); };
    QCOMPARE(dogbone(rectangle(10, 8), options(fits(tol::kSamePoint / 10.0))).corners,
             reports({{0, CornerResult::Treated},
                      {1, CornerResult::Treated},
                      {2, CornerResult::EdgeTooShort},
                      {3, CornerResult::EdgeTooShort}}));
    QCOMPARE(dogbone(rectangle(10, 8), options(fits(tol::kSamePoint * 10.0))).corners,
             reports({{0, CornerResult::Treated},
                      {1, CornerResult::Treated},
                      {2, CornerResult::Treated},
                      {3, CornerResult::Treated}}));
    QCOMPARE(dogbone(wedge(degrees(90.0), 4.0), options(2.8)).corners,
             reports({{1, CornerResult::Treated}}));

    // A 30 degree slot reaches r/sin(15°) = 11.6 along each edge.
    QCOMPARE(dogbone(wedge(degrees(30.0), 11.0), options(r)).corners,
             reports({{1, CornerResult::EdgeTooShort}}));
    QCOMPARE(dogbone(wedge(degrees(30.0), 12.0), options(r)).corners,
             reports({{1, CornerResult::Treated}}));
}

// A thin wall hangs from the top edge to within 2 mm of the bottom, 2.5 to 3 mm
// from the left edge: it passes through the disc at (0, 0), centred (2.12, 2.12).
void TestCorner::cutMeetingTheContour() {
    const Contour walled = *ContourBuilder({0, 0})
                                .lineTo({20, 0})
                                .lineTo({20, 20})
                                .lineTo({3, 20})
                                .lineTo({3, 2})
                                .lineTo({2.5, 2})
                                .lineTo({2.5, 20})
                                .lineTo({0, 20})
                                .close();
    const CornerOutcome result = dogbone(walled, options(3.0, {0, 1}));
    QCOMPARE(result.corners, reports({{0, CornerResult::CutsContour}, {1, CornerResult::Treated}}));
    QVERIFY(std::abs(result.contour.signedArea() - walled.signedArea() - (0.5 * pi * 9.0 - 9.0)) <
            1e-9);
    // The wall moved out of the way.
    const Contour moved = *ContourBuilder({0, 0})
                               .lineTo({20, 0})
                               .lineTo({20, 20})
                               .lineTo({6.5, 20})
                               .lineTo({6.5, 2})
                               .lineTo({6, 2})
                               .lineTo({6, 20})
                               .lineTo({0, 20})
                               .close();
    QCOMPARE(dogbone(moved, options(3.0, {0})).corners, reports({{0, CornerResult::Treated}}));

    // A 2 mm peninsula hangs from the top edge. The discs at its base cut 0.29r
    // into it from either side, and at r = 4 the two cuts meet above the contour.
    // The left one wins.
    const Contour peninsula = *ContourBuilder({0, 0})
                                   .lineTo({20, 0})
                                   .lineTo({20, 20})
                                   .lineTo({11, 20})
                                   .lineTo({11, 5})
                                   .lineTo({9, 5})
                                   .lineTo({9, 20})
                                   .lineTo({0, 20})
                                   .close();
    QCOMPARE(dogbone(peninsula, options(4.0, {3, 6})).corners,
             reports({{3, CornerResult::CutsContour}, {6, CornerResult::Treated}}));
    QCOMPARE(dogbone(peninsula, options(3.0, {3, 6})).corners,
             reports({{3, CornerResult::Treated}, {6, CornerResult::Treated}}));

    // The incoming curve crosses the outgoing edge inside the disc and leaves it
    // between the corner and the outgoing edge's exit. No other meeting gives it away.
    const Contour crossing =
        *ContourBuilder({0.7, -2}).cubicTo({0.7, 2}, {0, 2}, {0, 0}).lineTo({10, 0}).open();
    QCOMPARE(dogbone(crossing, options(1.0)).corners, reports({{1, CornerResult::CutsContour}}));
}

void TestCorner::chosenVertices() {
    const Contour open = wedge(degrees(90.0), 10.0);
    QCOMPARE(dogbone(open, options(1.0, {0, 1, 2, 7, 1})).corners,
             reports({{0, CornerResult::NoCorner},
                      {1, CornerResult::Treated},
                      {2, CornerResult::NoCorner},
                      {7, CornerResult::NoCorner}}));
    // Above the angle limit, or reached by the cutter.
    QCOMPARE(dogbone(open, options(1.0, {1}, Side::Left, degrees(80.0))).corners,
             reports({{1, CornerResult::Reachable}}));
    QCOMPARE(dogbone(open, options(1.0, {1}, Side::Right)).corners,
             reports({{1, CornerResult::Reachable}}));
    const Contour straight = *ContourBuilder({0, 0}).lineTo({1, 0}).lineTo({2, 0}).close();
    QCOMPARE(dogbone(straight, options(0.1, {1})).corners, reports({{1, CornerResult::Reachable}}));
    // Without a list, corners above the limit are not reported at all.
    QVERIFY(dogbone(open, options(1.0, {}, Side::Left, degrees(80.0))).corners.empty());
}

void TestCorner::curvedEdges() {
    const double r = 2.0;
    // A corner of 113 degrees between an arc and a cubic, one of 77 degrees between
    // an arc and a line. Both arcs bulge away from the cut.
    const Contour right =
        *ContourBuilder({-10, 0}).arcTo({0, 0}, 0.2).cubicTo({0, 3}, {2, 6}, {1, 10}).open();
    const Contour sharp =
        *ContourBuilder({0, 12})
             .arcTo({0, 0}, 0.15)
             .lineTo(Vec2{std::sin(degrees(60.0)), std::cos(degrees(60.0))} * 12.0)
             .open();
    for (const Contour& original : {right, sharp}) {
        const CornerOutcome result = dogbone(original, options(r));
        QCOMPARE(result.corners, reports({{1, CornerResult::Treated}}));
        QVERIFY(passesThrough(result.contour, {0, 0}));
        QVERIFY(result.contour.start() == original.start());
        QVERIFY(result.contour.end() == original.end());
        const Vec2 dIn = original.segments()[0].endDirection();
        const Vec2 dOut = original.segments()[1].startDirection();
        const Vec2 bisector = (dOut - dIn) / length(dOut - dIn);
        const double angle = pi - std::atan2(cross(dIn, dOut), dot(dIn, dOut));
        const Vec2 centre = bisector * r;
        // Closed with a reachF loop, so that the area and the covering can be checked.
        std::vector<Segment> loop = result.contour.segments();
        loop.push_back(Segment::line(result.contour.end(), {20, 30}));
        loop.push_back(Segment::line({20, 30}, {-20, 30}));
        loop.push_back(Segment::line({-20, 30}, result.contour.start()));
        const Contour closed = *Contour::fromSegments(loop, true);
        const auto polygon = flattened(closed);
        if (angle >= pi / 2.0 - 1e-9) {
            QVERIFY(onCircleOrOriginal(result.contour, original, centre, r));
            QVERIFY(covers(polygon, centre, r, kMargin));
        } else {
            const double reachF = r / std::sin(angle / 2.0);
            for (int i = 0; i <= 10; ++i)
                QVERIFY(covers(polygon, bisector * (reachF + (r - reachF) * i / 10.0), r, kMargin));
        }
    }
}

// Centre on the incoming edge at (-r, 0): the cut is the half circle below it, from
// (-2r, 0) to the corner. On the outgoing edge at (0, r): the half circle to the
// right, from the corner to (0, 2r). Either adds half a disc.
void TestCorner::tboneRightAngle() {
    const double r = 3.0;
    const Contour corner = *ContourBuilder({-20, 0}).lineTo({0, 0}).lineTo({0, 10}).open();
    const CornerOutcome longer = tbone(corner, options(r), TboneEdge::Longer, degrees(5.0));
    QCOMPARE(longer.corners, reports({{1, CornerResult::Treated}}));
    const auto& a = longer.contour.segments();
    QCOMPARE(a.size(), std::size_t(3));
    QVERIFY(nearTo(a[0].end(), {-2 * r, 0}));
    QVERIFY(a[1].kind() == Segment::Kind::Arc && std::abs(a[1].sweep() - pi) < kClose);
    QVERIFY(nearTo(a[1].centre(), {-r, 0}));
    QCOMPARE(a[2], Segment::line({0, 0}, {0, 10}));

    const CornerOutcome shorter = tbone(corner, options(r), TboneEdge::Shorter, degrees(5.0));
    const auto& b = shorter.contour.segments();
    QCOMPARE(b.size(), std::size_t(3));
    QCOMPARE(b[0], Segment::line({-20, 0}, {0, 0}));
    QVERIFY(b[1].kind() == Segment::Kind::Arc && std::abs(b[1].sweep() - pi) < kClose);
    QVERIFY(nearTo(b[1].centre(), {0, r}));
    QVERIFY(nearTo(b[2].start(), {0, 2 * r}));

    const Contour closed = rectangle(20, 20);
    const CornerOutcome all = tbone(closed, options(r), TboneEdge::Horizontal, degrees(5.0));
    QVERIFY(std::abs(all.contour.signedArea() - (400.0 + 4.0 * 0.5 * pi * r * r)) < 1e-9);
    // Edges shorter than 2r cannot hold the circle.
    QCOMPARE(tbone(rectangle(20, 5), options(r, {0}), TboneEdge::Vertical, degrees(5.0)).corners,
             reports({{0, CornerResult::EdgeTooShort}}));
    QCOMPARE(tbone(rectangle(20, 5), options(r, {0}), TboneEdge::Horizontal, degrees(5.0)).corners,
             reports({{0, CornerResult::Treated}}));
}

void TestCorner::tboneEdgeChoice() {
    const double r = 1.0;
    const Contour wide = rectangle(30, 10); // vertex 0: in is the left edge, out the bottom
    const auto centreAtZero = [&](const Contour& c, TboneEdge edge, Side side) {
        const CornerOutcome result = tbone(c, options(r, {0}, side), edge, degrees(1.0));
        for (const Segment& s : result.contour.segments())
            if (s.kind() == Segment::Kind::Arc && nearTo(s.start(), {0, 0}, 3 * r))
                return s.centre();
        return Vec2{99, 99};
    };
    QVERIFY(nearTo(centreAtZero(wide, TboneEdge::Longer, Side::Left), {r, 0}));
    QVERIFY(nearTo(centreAtZero(wide, TboneEdge::Shorter, Side::Left), {0, r}));
    QVERIFY(nearTo(centreAtZero(wide, TboneEdge::Horizontal, Side::Left), {r, 0}));
    QVERIFY(nearTo(centreAtZero(wide, TboneEdge::Vertical, Side::Left), {0, r}));
    // A tie goes to the centre further left, then lower, whatever the direction.
    const Contour square = rectangle(10, 10);
    QVERIFY(nearTo(centreAtZero(square, TboneEdge::Longer, Side::Left), {0, r}));
    QVERIFY(nearTo(centreAtZero(square.reversed(), TboneEdge::Longer, Side::Right), {0, r}));
    QVERIFY(nearTo(centreAtZero(square, TboneEdge::Shorter, Side::Left), {0, r}));
    // At vertex 1, (10, 0), the bottom edge's centre (9, 0) lies left of (10, 1).
    const CornerOutcome one = tbone(square, options(r, {1}), TboneEdge::Longer, degrees(1.0));
    QVERIFY(nearTo(one.contour.segments()[1].centre(), {10 - r, 0}));
    // At vertex 2, (10, 10), the top edge's centre (9, 10) lies left of (10, 9).
    const CornerOutcome two = tbone(square, options(r, {2}), TboneEdge::Longer, degrees(1.0));
    QVERIFY(nearTo(two.contour.segments()[2].centre(), {10 - r, 10}));
    // Both edges at 45 degrees are as horizontal. The incoming one, further left, is
    // shorter than r and loses the tie.
    const Contour vee = *ContourBuilder({-0.5, 0.5}).lineTo({0, 0}).lineTo({5, 5}).open();
    const CornerOutcome tie = tbone(vee, options(r), TboneEdge::Horizontal, degrees(1.0));
    QCOMPARE(tie.corners, reports({{1, CornerResult::Treated}}));
    QCOMPARE(tie.contour.segments()[0], Segment::line({-0.5, 0.5}, {0, 0}));
    QVERIFY(nearTo(tie.contour.segments()[1].centre(), Vec2{1, 1} * (r / std::sqrt(2.0))));
    // The centre needs an edge of r, the cut one of 2r.
    const Contour thin = rectangle(10, 1.5);
    QCOMPARE(tbone(thin, options(r), TboneEdge::Vertical, degrees(1.0)).corners,
             reports({{0, CornerResult::EdgeTooShort},
                      {1, CornerResult::EdgeTooShort},
                      {2, CornerResult::EdgeTooShort},
                      {3, CornerResult::EdgeTooShort}}));
}

// The square may stand on its corner, where neither edge is longer or more horizontal.
void TestCorner::tboneEdgeByPlace() {
    const double r = 1.0;
    for (const double turned : {0.0, degrees(45.0), degrees(200.0)}) {
        const std::array<Vec2, 4> points{rotated({0, 0}, turned), rotated({10, 0}, turned),
                                         rotated({10, 10}, turned), rotated({0, 10}, turned)};
        const Contour square = *ContourBuilder(points[0])
                                    .lineTo(points[1])
                                    .lineTo(points[2])
                                    .lineTo(points[3])
                                    .close();
        for (const bool reverse : {false, true}) {
            const Contour c = reverse ? square.reversed() : square;
            const Side side = reverse ? Side::Right : Side::Left;
            for (std::size_t vertex = 0; vertex < 4; ++vertex) {
                const Vec2 corner = c.segments()[vertex].start();
                const Segment& in = c.segments()[(vertex + 3) % 4];
                const Segment& out = c.segments()[vertex];
                for (const Vec2 far : {in.start(), out.end()}) {
                    // A place on the edge, and one that only lies nearer to it.
                    const Vec2 along = (far - corner) * 0.1;
                    const Vec2 centre = corner + along * r;
                    for (const Vec2 near : {corner + along * 7.0,
                                            corner + along * 7.0 + perpendicular(along) * 2.0}) {
                        const CornerOutcome one = tbone(c, options(r, {vertex}, side),
                                                        TboneEdge::Longer, degrees(1.0), near);
                        QCOMPARE(one.corners, reports({{vertex, CornerResult::Treated}}));
                        QVERIFY(std::ranges::any_of(one.contour.segments(), [&](const Segment& s) {
                            return s.kind() == Segment::Kind::Arc && nearTo(s.centre(), centre);
                        }));
                    }
                }
            }
        }
    }
    // It is the edge that was asked for or none.
    const Contour flat = rectangle(20, 1.5);
    QCOMPARE(tbone(flat, options(r, {0}), TboneEdge::Longer, degrees(1.0), Vec2{0, 1}).corners,
             reports({{0, CornerResult::EdgeTooShort}}));
    QCOMPARE(tbone(flat, options(r, {0}), TboneEdge::Shorter, degrees(1.0), Vec2{9, 0}).corners,
             reports({{0, CornerResult::Treated}}));
}

// At 80 degrees the edge without the centre goes back into the circle and leaves it
// 2r·cos(80°) from the corner. At 100 degrees it stays outside and the cut ends at
// the corner.
void TestCorner::tboneNearRightAngle() {
    const double r = 3.0;
    for (double d : {80.0, 100.0}) {
        const double angle = degrees(d);
        const Vec2 out{-std::cos(angle), std::sin(angle)};
        const Contour corner = *ContourBuilder({-20, 0}).lineTo({0, 0}).lineTo(out * 10.0).open();
        const CornerOutcome result = tbone(corner, options(r), TboneEdge::Longer, degrees(15.0));
        QCOMPARE(result.corners, reports({{1, CornerResult::Treated}}));
        const auto& s = result.contour.segments();
        QVERIFY(nearTo(s.front().end(), {-2 * r, 0}));
        QVERIFY(nearTo(s.back().start(), d < 90.0 ? out * (2 * r * std::cos(angle)) : Vec2{0, 0}));
        QVERIFY(passesThrough(result.contour, {0, 0}));
        QCOMPARE(tbone(corner, options(r), TboneEdge::Longer, degrees(5.0)).corners,
                 reports({{1, CornerResult::NotRightAngle}}));
    }
    // At 80 degrees an edge shorter than 2r·cos(80°) = 0.35r ends inside the circle
    // and would be left inside the cut.
    const Vec2 back = rotated({1, 0}, degrees(80.0));
    for (double leg : {0.3 * r, 0.4 * r}) {
        const Contour corner = *ContourBuilder(back * leg).lineTo({0, 0}).lineTo({10, 0}).open();
        QCOMPARE(
            tbone(corner, options(r), TboneEdge::Horizontal, degrees(15.0)).corners,
            reports({{1, leg < 0.35 * r ? CornerResult::EdgeTooShort : CornerResult::Treated}}));
    }
}

// A regular shape with nine corners has 140 degrees at each, as many as the usual limit. Rounding
// decides on which side of it they come out, so without a tolerance about half of them stayed.
void TestCorner::exactlyAtTheLimit() {
    int cut = 0;
    int cutBelow = 0;
    int tBones = 0;
    int tBonesBelow = 0;
    constexpr int kPlaces = 60;
    for (int i = 0; i < kPlaces; ++i) {
        const Vec2 centre{100.3 + 7.7 * i, 200.7 - 3.1 * i};
        const Contour nine = *polygonOutline(centre, 50.0, 9, 1.7 * i);
        const auto treated = [](const CornerOutcome& result) {
            return int(
                std::ranges::count(result.corners, CornerResult::Treated, &CornerReport::result));
        };
        cut += treated(dogbone(nine, options(2.0, {}, Side::Left, degrees(140.0))));
        cutBelow += treated(dogbone(nine, options(2.0, {}, Side::Left, degrees(139.9))));

        // The same for how far from a right angle the corner of a T-bone may be.
        const double turn = degrees(2.3 * i);
        const double wide = degrees(i % 2 == 0 ? 95.0 : 85.0);
        const Contour corner = *ContourBuilder(centre + rotated({20, 0}, turn + wide))
                                    .lineTo(centre)
                                    .lineTo(centre + rotated({20, 0}, turn))
                                    .open();
        tBones += treated(tbone(corner, options(1.0), TboneEdge::Longer, degrees(5.0)));
        tBonesBelow += treated(tbone(corner, options(1.0), TboneEdge::Longer, degrees(4.9)));
    }
    QCOMPARE(cut, 9 * kPlaces);
    QCOMPARE(cutBelow, 0);
    QCOMPARE(tBones, kPlaces);
    QCOMPARE(tBonesBelow, 0);
}

// Codex's review of 66851ae. The cubic (-4t², 3t - 4t³), 0 <= t <= 3/4, leaves the
// corner along the circle about (-1, 0) and touches it again at t = 1/2: its squared
// distance to the centre less 1 is t²(1 - 4t²)². The touch is not an exit, and the
// cut would meet the cubic there, so the corner is left. A cubic that comes into the
// circle and ends inside it would leave its end in the cut.
void TestCorner::tboneTouchAndEntry() {
    const Contour touching = *ContourBuilder({-10, 0})
                                  .lineTo({0, 0})
                                  .cubicTo({0, 0.75}, {-0.75, 1.5}, {-2.25, 0.5625})
                                  .lineTo({-10, 2})
                                  .close();
    for (const bool reverse : {false, true}) {
        const Contour input = reverse ? touching.reversed() : touching;
        const std::size_t vertex = reverse ? 3 : 1;
        const CornerOutcome result =
            tbone(input, options(1.0, {vertex}, reverse ? Side::Right : Side::Left),
                  TboneEdge::Horizontal, degrees(12.0));
        QCOMPARE(result.corners, reports({{vertex, CornerResult::CutsContour}}));
        QVERIFY(result.contour == input);
    }
    const Contour entering =
        *ContourBuilder({-10, 0}).lineTo({0, 0}).cubicTo({0, 1}, {-1, 1}, {-1, 0.5}).open();
    const CornerOutcome result =
        tbone(entering, options(1.0, {1}), TboneEdge::Horizontal, degrees(12.0));
    QCOMPARE(result.corners, reports({{1, CornerResult::EdgeTooShort}}));
    QVERIFY(result.contour == entering);
}

// The sides of a square are equally long wherever it lies, although the last digit of their lengths
// differs. So the place decides, and all squares get the same cuts.
void TestCorner::edgesAsLong() {
    constexpr double side = 6.35;
    constexpr double r = 0.5;
    int others = 0;
    for (int i = 0; i < 200; ++i) {
        const Vec2 at{7.3 + 21.7 * i, 50.1 + 3.7 * i};
        const Contour square = *rectangleOutline(at, side, side, 0);
        const std::array expected{at + Vec2{0, r}, at + Vec2{side - r, 0},
                                  at + Vec2{side - r, side}, at + Vec2{0, side - r}};
        for (const TboneEdge edge : {TboneEdge::Longer, TboneEdge::Shorter}) {
            std::vector<Vec2> centres;
            const CornerOutcome cut = tbone(square, options(r), edge, degrees(1.0));
            for (const Segment& s : cut.contour.segments())
                if (s.kind() == Segment::Kind::Arc)
                    centres.push_back(s.centre());
            const bool areAsExpected = std::ranges::all_of(expected, [&](Vec2 wanted) {
                return std::ranges::any_of(centres,
                                           [&](Vec2 c) { return distance(c, wanted) < 1e-6; });
            });
            others += areAsExpected ? 0 : 1;
        }
    }
    QCOMPARE(others, 0);
}

// Too round for two corners on one side: the lower one of the left side wins, also where the ends
// of that side are a last digit apart, as sums in another order leave them.
void TestCorner::cornersAsFarLeft() {
    for (const double x : {0.3, std::nextafter(0.3, 1.0), std::nextafter(0.3, 0.0)}) {
        const Contour square =
            *ContourBuilder({0.3, 0}).lineTo({6.3, 0}).lineTo({6.3, 6}).lineTo({x, 6}).close();
        const CornerOutcome cut = fillet(square, 5.0, {});
        QCOMPARE(cut.corners.at(0).result, CornerResult::Treated);
        QCOMPARE(cut.corners.at(3).result, CornerResult::EdgeTooShort);
    }
}

// Star-shaped polygons: every treated corner keeps its point, the area changes by
// exactly the cuts' closed forms, and the reversed contour with the cutter on the
// other side gives the same outline.
void TestCorner::randomStars() {
    std::mt19937_64 engine{20261222};
    const auto unit = [&] { return static_cast<double>(engine() >> 11) * 0x1p-53; };
    int treated = 0;
    int skipped = 0;
    for (int round = 0; round < 60; ++round) {
        const std::size_t count = 5 + engine() % 8;
        std::vector<Vec2> points;
        for (std::size_t i = 0; i < count; ++i)
            points.push_back(rotated({10.0 + 20.0 * unit(), 0},
                                     2.0 * pi * (double(i) + 0.8 * unit()) / double(count)));
        ContourBuilder builder(points[0]);
        for (std::size_t i = 1; i < count; ++i)
            builder.lineTo(points[i]);
        const Contour star = *builder.close();
        const double r = 0.3 + 6.0 * unit();
        for (const Side side : {Side::Left, Side::Right}) {
            const CornerOutcome result = dogbone(star, options(r, {}, side));
            double change = 0.0;
            for (const CornerReport& report : result.corners) {
                if (report.result != CornerResult::Treated) {
                    ++skipped;
                    continue;
                }
                ++treated;
                const Vec2 p = points[report.vertex];
                QVERIFY(passesThrough(result.contour, p));
                const Vec2 dIn = p - points[(report.vertex + count - 1) % count];
                const Vec2 dOut = points[(report.vertex + 1) % count] - p;
                const double turn = std::atan2(cross(dIn, dOut), dot(dIn, dOut));
                change += addedArea(side == Side::Left ? pi - turn : pi + turn, r);
            }
            const double expected = star.signedArea() + (side == Side::Left ? change : -change);
            QVERIFY2(std::abs(result.contour.signedArea() - expected) < 1e-8,
                     qPrintable(QString::number(round)));
            const Side other = side == Side::Left ? Side::Right : Side::Left;
            QVERIFY(sameCycle(dogbone(star.reversed(), options(r, {}, other)).contour,
                              result.contour.reversed()));
        }
    }
    QVERIFY2(treated > 200, qPrintable(QString::number(treated)));
    QVERIFY2(skipped >= 5, qPrintable(QString::number(skipped)));
}

HOBEL_TEST_MAIN(TestCorner)
#include "tst_corner.moc"
