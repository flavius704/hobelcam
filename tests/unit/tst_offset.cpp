// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/offset.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "support/test_parts.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <utility>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

// Areas are sums of many segment areas, each exact to rounding of coordinates of a
// few units. This allows for that and nothing more.
constexpr double kAreaSlack = 1e3 * tol::kLength * tol::kSamePoint;

// Sample points are tested on a fine polyline of the result, which is off by much
// less than this, so a point this close to the expected edge says nothing.
constexpr double kSampleMargin = 1e-2;
// A chord this long is off its arc by chord² / 8r: a tenth of the margin at radius
// 0.05, smaller than any curve in these tests.
constexpr double kPolylineChord = 2e-2;

Contour rect(double x0, double y0, double x1, double y1) {
    return *ContourBuilder({x0, y0}).lineTo({x1, y0}).lineTo({x1, y1}).lineTo({x0, y1}).close();
}

Contour circle(Vec2 centre, double radius) {
    return *ContourBuilder(centre + Vec2{radius, 0})
                .arcTo(centre - Vec2{radius, 0}, 1.0)
                .arcTo(centre + Vec2{radius, 0}, 1.0)
                .close();
}

double area(const std::vector<Contour>& contours) {
    double sum = 0.0;
    for (const Contour& c : contours)
        sum += c.signedArea();
    return sum;
}

int count(const std::vector<Contour>& contours, double sign) {
    int n = 0;
    for (const Contour& c : contours)
        n += c.signedArea() * sign > 0.0 ? 1 : 0;
    return n;
}

int countKind(const std::vector<Contour>& contours, Segment::Kind kind) {
    int n = 0;
    for (const Contour& c : contours)
        for (const Segment& s : c.segments())
            n += s.kind() == kind ? 1 : 0;
    return n;
}

using Polyline = std::vector<std::pair<Vec2, Vec2>>;

Polyline polyline(const std::vector<Contour>& contours) {
    Polyline edges;
    for (const Contour& c : contours) {
        for (const Segment& s : c.segments()) {
            const int steps = s.kind() == Segment::Kind::Line
                                  ? 1
                                  : 1 + static_cast<int>(s.length() / kPolylineChord);
            Vec2 a = s.start();
            for (int i = 1; i <= steps; ++i) {
                const Vec2 b = i == steps ? s.end() : s.pointAt(static_cast<double>(i) / steps);
                edges.emplace_back(a, b);
                a = b;
            }
        }
    }
    return edges;
}

int winding(const Polyline& edges, Vec2 p) {
    int w = 0;
    for (const auto& [a, b] : edges) {
        if (a.y <= p.y && b.y > p.y && cross(b - a, p - a) > 0.0)
            ++w;
        else if (a.y > p.y && b.y <= p.y && cross(b - a, p - a) < 0.0)
            --w;
    }
    return w;
}

double distanceTo(const Contour& contour, Vec2 p) {
    double best = INFINITY;
    for (const Segment& s : contour.segments())
        best = std::min(best, distance(p, s.pointAt(nearestParameter(s, p))));
    return best;
}

double distanceTo(const std::vector<Contour>& contours, Vec2 p) {
    double best = INFINITY;
    for (const Contour& c : contours)
        best = std::min(best, distanceTo(c, p));
    return best;
}

// Under EvenOdd, as the regions in these tests are given.
bool inside(const Polyline& edges, Vec2 p) {
    return winding(edges, p) % 2 != 0;
}

// The result covers p exactly when p is within distance of the region or, for a
// shrink, is in it and farther than -distance from its edge. Points near where the
// edge should be are skipped.
void checkSamples(const std::vector<Contour>& given, double distance,
                  const std::vector<Contour>& result, Bounds box) {
    const Polyline givenEdges = polyline(given);
    const Polyline resultEdges = polyline(result);
    std::mt19937 random(7);
    std::uniform_real_distribution<double> x(box.min.x, box.max.x);
    std::uniform_real_distribution<double> y(box.min.y, box.max.y);
    int checked = 0;
    for (int i = 0; i < 2000; ++i) {
        const Vec2 p{x(random), y(random)};
        const double edge = distanceTo(given, p);
        const bool in = inside(givenEdges, p);
        const double signedEdge = in ? -edge : edge;
        if (std::abs(signedEdge - distance) < kSampleMargin)
            continue;
        const bool expected = signedEdge < distance;
        const int w = winding(resultEdges, p);
        if ((w != 0) != expected)
            QFAIL(qPrintable(QStringLiteral("point %1 %2: winding %3, edge distance %4")
                                 .arg(p.x, 0, 'g', 17)
                                 .arg(p.y, 0, 'g', 17)
                                 .arg(w)
                                 .arg(signedEdge, 0, 'g', 17)));
        QVERIFY(w == 0 || w == 1);
        ++checked;
    }
    QVERIFY(checked > 1500);
}

void checkStrokeSamples(const Contour& given, double distance, const std::vector<Contour>& result,
                        Bounds box) {
    const Polyline resultEdges = polyline(result);
    std::mt19937 random(11);
    std::uniform_real_distribution<double> x(box.min.x, box.max.x);
    std::uniform_real_distribution<double> y(box.min.y, box.max.y);
    int checked = 0;
    for (int i = 0; i < 2000; ++i) {
        const Vec2 p{x(random), y(random)};
        const double edge = distanceTo(given, p);
        if (std::abs(edge - distance) < kSampleMargin)
            continue;
        const int w = winding(resultEdges, p);
        if ((w != 0) != (edge < distance))
            QFAIL(qPrintable(QStringLiteral("point %1 %2: winding %3, distance %4")
                                 .arg(p.x, 0, 'g', 17)
                                 .arg(p.y, 0, 'g', 17)
                                 .arg(w)
                                 .arg(edge, 0, 'g', 17)));
        QVERIFY(w == 0 || w == 1);
        ++checked;
    }
    QVERIFY(checked > 1500);
}

Bounds grownBox(const std::vector<Contour>& contours, double by) {
    Bounds box = contours.front().bounds();
    for (const Contour& c : contours) {
        const Bounds b = c.bounds();
        box.min = {std::min(box.min.x, b.min.x), std::min(box.min.y, b.min.y)};
        box.max = {std::max(box.max.x, b.max.x), std::max(box.max.y, b.max.y)};
    }
    return {box.min - Vec2{by, by}, box.max + Vec2{by, by}};
}

// An L with a concave corner, an arc and a cubic, so every kind of edge and both
// kinds of corner are in it.
Contour mixed() {
    return *ContourBuilder({0, 0})
                .lineTo({12, 0})
                .arcTo({12, 6}, 0.6)
                .lineTo({5, 6})
                .lineTo({5, 12})
                .cubicTo({3, 14}, {1, 10}, {0, 12})
                .close();
}

// Whether both outlines have the same nodes, whichever comes first.
bool sameNodes(const Contour& a, const Contour& b) {
    if (a.segments().size() != b.segments().size())
        return false;
    return std::ranges::all_of(a.segments(), [&](const Segment& s) {
        return std::ranges::any_of(b.segments(), [&](const Segment& t) {
            return distance(s.start(), t.start()) < 10.0 * tol::kSamePoint;
        });
    });
}

Contour polygon(const std::vector<Vec2>& points) {
    ContourBuilder builder(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        builder.lineTo(points[i]);
    return *builder.close();
}

} // namespace

class TestOffset : public QObject {
    Q_OBJECT

private slots:
    void growSquare() {
        const auto grown = offset({{rect(0, 0, 10, 10)}}, 1.0);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        QVERIFY(std::abs(area(*grown) - (140.0 + pi)) < kAreaSlack);
        // Round corners, as a cutter of that radius leaves them.
        QCOMPARE(countKind(*grown, Segment::Kind::Arc) > 0, true);
        QCOMPARE(countKind(*grown, Segment::Kind::Line), 4);
    }

    void shrinkSquare() {
        const auto shrunk = offset({{rect(0, 0, 10, 10)}}, -1.0);
        QVERIFY(shrunk);
        QCOMPARE(shrunk->size(), std::size_t{1});
        QVERIFY(std::abs(area(*shrunk) - 64.0) < kAreaSlack);
        // Corners that shrink stay sharp.
        QCOMPARE(countKind(*shrunk, Segment::Kind::Arc), 0);
        QCOMPARE(shrunk->front().segments().size(), std::size_t{4});
    }

    void shrinkToNothing() {
        const auto gone = offset({{rect(0, 0, 10, 10)}}, -6.0);
        QVERIFY(gone);
        QVERIFY(gone->empty());
        const auto circleGone = offset({{circle({0, 0}, 5)}}, -5.0);
        QVERIFY(circleGone);
        QVERIFY(circleGone->empty());
    }

    // The discs and bands around corners of radius 4 touch each other, and with a large
    // distance their radii are nearly the same, so they run together for a long way.
    // Positions where that once gave nothing.
    void roundedCornersFarOut_data() {
        QTest::addColumn<double>("distance");
        QTest::addColumn<double>("angle");
        QTest::addColumn<double>("x");
        QTest::addColumn<double>("y");
        const auto row = [](double distance, double degrees, double x, double y) {
            QTest::addRow("%g at %g,%g", distance, x, y) << distance << degrees << x << y;
        };
        constexpr double kRadian = 180.0 / pi;
        row(100, 4.1364667281336107 * kRadian, -36.300762091770622, 13.380643707944358);
        row(200, 5.419783602134034 * kRadian, 74.51656512305982, -116.22227307968606);
        const auto spread = [&](double distance, int i) {
            row(distance, std::fmod(i * 137.50776, 360.0),
                std::fmod(i * 61.803398875, 400.0) - 200.0, std::fmod(i * 24.13, 400.0) - 200.0);
        };
        for (int i : {5, 7, 92})
            spread(200, i);
        for (int i : {8, 27, 37, 48, 53, 58, 68, 89})
            spread(500, i);
        for (int i : {11, 13, 14, 15, 17, 18, 24, 26})
            spread(3000, i);
    }
    void roundedCornersFarOut() {
        QFETCH(double, distance);
        QFETCH(double, angle);
        QFETCH(double, x);
        QFETCH(double, y);
        const auto plain = rectangleOutline({-30, -40}, 60, 80, 4);
        QVERIFY(plain);
        const Contour turned = plain->transformed(
            compose(Transform::translation({x, y}), Transform::rotationDegrees(angle)));
        const auto grown = offset({{turned}}, distance);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        // The area of what lies within a distance of a convex shape.
        const double length = turned.length();
        const double expected = turned.signedArea() + length * distance + pi * distance * distance;
        const double slack = 2.0 * tol::kSamePoint * grown->front().length();
        QVERIFY2(std::abs(area(*grown) - expected) < slack,
                 qPrintable(QString::number(area(*grown) - expected)));
    }

    // Review of M4-10: other convex shapes, up to a hundred metres, further out.
    void convexShapesFarOut_data() {
        QTest::addColumn<double>("width");
        QTest::addColumn<double>("height");
        QTest::addColumn<double>("radius");
        QTest::newRow("nearly sharp") << 60.0 << 80.0 << 0.001;
        QTest::newRow("small radius") << 60.0 << 80.0 << 0.5;
        QTest::newRow("sheet") << 2500.0 << 1250.0 << 30.0;
        QTest::newRow("strip") << 6.0 << 3000.0 << 1.5;
        QTest::newRow("tiny") << 0.5 << 0.8 << 0.1;
        QTest::newRow("circle") << 40.0 << 40.0 << 20.0;
    }
    void convexShapesFarOut() {
        QFETCH(double, width);
        QFETCH(double, height);
        QFETCH(double, radius);
        const auto plain = radius * 2.0 < width
                               ? rectangleOutline({-width / 2, -height / 2}, width, height, radius)
                               : std::optional<Contour>(circle({0, 0}, radius));
        QVERIFY(plain);
        // Before M4-10 each of the shapes was refused at one or more of these.
        for (const double distance : {0.01, 1000.0, 10000.0, 100000.0})
            for (const int i : {1, 3, 8}) {
                const Vec2 to{std::fmod(i * 618.03398875, 4000.0) - 2000.0,
                              std::fmod(i * 1241.3, 4000.0) - 2000.0};
                const Contour turned = plain->transformed(
                    compose(Transform::translation(to),
                            Transform::rotationDegrees(std::fmod(i * 137.50776, 360.0))));
                const auto grown = offset({{turned}}, distance);
                const QByteArray at =
                    QStringLiteral("%1, position %2").arg(distance).arg(i).toUtf8();
                QVERIFY2(grown, at.constData());
                QVERIFY2(grown->size() == 1, at.constData());
                const double expected =
                    turned.signedArea() + turned.length() * distance + pi * distance * distance;
                const double slack = 2.0 * tol::kSamePoint * grown->front().length();
                QVERIFY2(std::abs(area(*grown) - expected) < slack, at.constData());
            }
    }

    void circlesStayCircles() {
        const auto grown = offset({{circle({1, 2}, 5)}}, 2.0);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        QVERIFY(std::abs(area(*grown) - 49.0 * pi) < kAreaSlack);
        QCOMPARE(countKind(*grown, Segment::Kind::Line), 0);
        QCOMPARE(countKind(*grown, Segment::Kind::Cubic), 0);
        for (const Segment& s : grown->front().segments())
            QVERIFY(std::abs(s.radius() - 7.0) < tol::kSamePoint);

        const auto shrunk = offset({{circle({1, 2}, 5)}}, -2.0);
        QVERIFY(shrunk);
        QVERIFY(std::abs(area(*shrunk) - 9.0 * pi) < kAreaSlack);
        QCOMPARE(countKind(*shrunk, Segment::Kind::Line), 0);
    }

    void holesMoveTheOtherWay() {
        const std::vector<Contour> frame{rect(0, 0, 10, 10), rect(3, 3, 7, 7)};
        const auto grown = offset({frame}, 1.0);
        QVERIFY(grown);
        QCOMPARE(count(*grown, 1.0), 1);
        QCOMPARE(count(*grown, -1.0), 1);
        QVERIFY(std::abs(area(*grown) - (140.0 + pi - 4.0)) < kAreaSlack);

        // The hole closes up: 2 from each side meets in the middle.
        const auto filled = offset({frame}, 2.0);
        QVERIFY(filled);
        QCOMPARE(filled->size(), std::size_t{1});
        QVERIFY(std::abs(area(*filled) - (180.0 + 4.0 * pi)) < kAreaSlack);

        const auto shrunk = offset({frame}, -1.0);
        QVERIFY(shrunk);
        QCOMPARE(count(*shrunk, -1.0), 1);
        QVERIFY(std::abs(area(*shrunk) - (64.0 - (32.0 + pi))) < kAreaSlack);
    }

    // Two squares that overlap: their shared inside edges are no boundary.
    void overlapsAreMergedFirst() {
        const auto shrunk =
            offset({{rect(0, 0, 10, 10), rect(5, 0, 15, 10)}, FillRule::NonZero}, -1.0);
        QVERIFY(shrunk);
        QCOMPARE(shrunk->size(), std::size_t{1});
        QVERIFY(std::abs(area(*shrunk) - 13.0 * 8.0) < kAreaSlack);
    }

    void shrinkSplitsANarrowWaist() {
        // Two 10 by 10 squares joined by a 1 wide bridge fall apart at -1.
        const Contour dumbbell = *ContourBuilder({0, 0})
                                      .lineTo({10, 0})
                                      .lineTo({10, 4.5})
                                      .lineTo({14, 4.5})
                                      .lineTo({14, 0})
                                      .lineTo({24, 0})
                                      .lineTo({24, 10})
                                      .lineTo({14, 10})
                                      .lineTo({14, 5.5})
                                      .lineTo({10, 5.5})
                                      .lineTo({10, 10})
                                      .lineTo({0, 10})
                                      .close();
        const auto shrunk = offset({{dumbbell}}, -1.0);
        QVERIFY(shrunk);
        QCOMPARE(shrunk->size(), std::size_t{2});
        // Each 8 by 8 square bulges a little toward the bridge, where the nearest
        // edge is a concave corner of it, 1 away: four lenses between y 4.5 and 5.5.
        const double lens = 0.5 - std::sqrt(3.0) / 8.0 - pi / 12.0;
        QVERIFY(std::abs(area(*shrunk) - (128.0 + 4.0 * lens)) < kAreaSlack);
        QCOMPARE(countKind(*shrunk, Segment::Kind::Arc), 4);
    }

    void mixedShapeMatchesDistances_data() {
        QTest::addColumn<double>("distance");
        QTest::newRow("grow 0.5") << 0.5;
        QTest::newRow("grow 1.5") << 1.5;
        QTest::newRow("shrink 0.5") << -0.5;
        QTest::newRow("shrink 2") << -2.0;
    }
    void mixedShapeMatchesDistances() {
        QFETCH(double, distance);
        const std::vector<Contour> given{mixed()};
        const auto result = offset({given}, distance);
        QVERIFY(result);
        QVERIFY(!result->empty());
        checkSamples(given, distance, *result, grownBox(given, 4.0));
    }

    // Moved inwards, its curve leaves nothing but discs. The program once crashed there.
    void speckInwards() {
        const Contour speck = *ContourBuilder({0, 0})
                                   .lineTo({58e-6, -52e-6})
                                   .cubicTo({106e-6, -30e-6}, {72e-6, -18e-6}, {58e-6, -54e-6})
                                   .close();
        for (const double distance : {-0.25, -3.0})
            for (const OffsetCorners corners :
                 {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel}) {
                const auto result = offset({{speck}}, distance, corners);
                QVERIFY(result);
                QVERIFY(result->empty());
            }
    }

    void roundedRectangle() {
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
        struct Expected {
            double distance, area, radius;
            int arcs;
        };
        for (const Expected e :
             {Expected{1.0, 80.0 + 4.0 * pi, 2.0, 4}, Expected{-0.5, 44.0 + 0.25 * pi, 0.5, 4},
              Expected{-1.0, 32.0, 0.0, 0}, Expected{-2.0, 12.0, 0.0, 0}}) {
            const auto result = offset({{rounded}}, e.distance);
            QVERIFY(result);
            QCOMPARE(result->size(), std::size_t{1});
            QVERIFY(std::abs(area(*result) - e.area) < kAreaSlack);
            QCOMPARE(countKind(*result, Segment::Kind::Line), 4);
            QCOMPARE(countKind(*result, Segment::Kind::Arc) > 0, e.arcs > 0);
            for (const Segment& s : result->front().segments())
                if (s.kind() == Segment::Kind::Arc)
                    QVERIFY(std::abs(s.radius() - e.radius) < tol::kSamePoint);
        }
    }

    void sharedEdgeIsNoBoundary() {
        const std::vector<Contour> halves{rect(0, 0, 5, 5), rect(5, 0, 10, 5)};
        const auto shrunk = offset({halves}, -1.0);
        QVERIFY(shrunk);
        QCOMPARE(shrunk->size(), std::size_t{1});
        QVERIFY(std::abs(area(*shrunk) - 24.0) < kAreaSlack);
        const auto grown = offset({halves}, 1.0);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        QVERIFY(std::abs(area(*grown) - (80.0 + pi)) < kAreaSlack);
    }

    void touchingShapes() {
        const std::vector<Contour> circles{circle({0, 0}, 1), circle({2, 0}, 1)};
        const auto grown = offset({circles}, 0.5);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        checkSamples(circles, 0.5, *grown, grownBox(circles, 1.0));
        const auto shrunk = offset({circles}, -0.5);
        QVERIFY(shrunk);
        QCOMPARE(shrunk->size(), std::size_t{2});
        QVERIFY(std::abs(area(*shrunk) - 0.5 * pi) < kAreaSlack);

        const std::vector<Contour> corners{rect(0, 0, 1, 1), rect(1, 1, 2, 2)};
        for (const double d : {0.25, -0.25}) {
            const auto result = offset({corners}, d);
            QVERIFY(result);
            QCOMPARE(result->size(), std::size_t{d > 0 ? 1u : 2u});
            checkSamples(corners, d, *result, grownBox(corners, 1.0));
        }
    }

    // The inner edge of an arc's band shrinks to the centre when the arc is no
    // larger than the cutter, and must not fold over there.
    void strokeArcAgainstItsRadius_data() {
        QTest::addColumn<double>("distance");
        QTest::newRow("r > d") << 1.5;
        QTest::newRow("r = d") << 2.0;
        QTest::newRow("r < d") << 2.5;
    }
    void strokeArcAgainstItsRadius() {
        QFETCH(double, distance);
        // Radius 2 about the origin, over a quarter, a half and three quarters.
        for (const double sweep : {0.5 * pi, pi, 1.5 * pi}) {
            const Contour arc =
                *ContourBuilder({2, 0}).arcTo(rotated({2, 0}, sweep), std::tan(sweep / 4.0)).open();
            QVERIFY(std::abs(arc.segments().front().radius() - 2.0) < tol::kSamePoint);
            const auto s = stroke(arc, distance);
            QVERIFY(s);
            checkStrokeSamples(arc, distance, *s, grownBox({arc}, distance + 1.0));
        }
    }

    void zeroDistanceOnlyMerges() {
        const auto same = offset({{rect(0, 0, 10, 10), rect(5, 0, 15, 10)}}, 0.0);
        QVERIFY(same);
        QVERIFY(std::abs(area(*same) - 100.0) < kAreaSlack);
    }

    void sharpAndBevelledSquare() {
        const Contour square = rect(0, 0, 10, 10);
        const auto sharp = offset({{square}}, 1.0, OffsetCorners::Sharp);
        QVERIFY(sharp);
        QCOMPARE(sharp->size(), std::size_t{1});
        QVERIFY(sameNodes(sharp->front(), rect(-1, -1, 11, 11)));
        const auto bevelled = offset({{square}}, 1.0, OffsetCorners::Bevel);
        QVERIFY(bevelled);
        QCOMPARE(bevelled->size(), std::size_t{1});
        QVERIFY(sameNodes(
            bevelled->front(),
            polygon({{0, -1}, {10, -1}, {11, 0}, {11, 10}, {10, 11}, {0, 11}, {-1, 10}, {-1, 0}})));
        // Where the edges cross there is nothing to choose.
        for (const auto corners : {OffsetCorners::Sharp, OffsetCorners::Bevel}) {
            const auto shrunk = offset({{square}}, -1.0, corners);
            QVERIFY(shrunk);
            QCOMPARE(shrunk->size(), std::size_t{1});
            QVERIFY(sameNodes(shrunk->front(), rect(1, 1, 9, 9)));
            const auto gone = offset({{square}}, -6.0, corners);
            QVERIFY(gone);
            QVERIFY(gone->empty());
        }
    }

    void sharpThereAndBack() {
        for (const Contour& given :
             {polygon({{0, 0}, {10, 0}, {3, 7}}), polygon({{0, 0}, {12, 1}, {15, 9}, {4, 11}}),
              polygon({{0, 0}, {20, 0}, {20, 20}, {10, 20}, {10, 10}, {0, 10}}),
              rect(1, 2, 9, 4)}) {
            const auto grown = offset({{given}}, 0.75, OffsetCorners::Sharp);
            QVERIFY(grown);
            QCOMPARE(grown->size(), std::size_t{1});
            QCOMPARE(grown->front().segments().size(), given.segments().size());
            const auto back = offset({*grown}, -0.75, OffsetCorners::Sharp);
            QVERIFY(back);
            QCOMPARE(back->size(), std::size_t{1});
            QVERIFY(sameNodes(back->front(), given));
        }
    }

    void cornersOfAHole() {
        const std::vector<Contour> frame{rect(0, 0, 10, 10), rect(3, 3, 7, 7)};
        const auto sharp = offset({frame}, -1.0, OffsetCorners::Sharp);
        QVERIFY(sharp);
        QVERIFY(std::abs(area(*sharp) - (64.0 - 36.0)) < kAreaSlack);
        QCOMPARE(countKind(*sharp, Segment::Kind::Line), 8);
        const auto bevelled = offset({frame}, -1.0, OffsetCorners::Bevel);
        QVERIFY(bevelled);
        QVERIFY(std::abs(area(*bevelled) - (64.0 - 34.0)) < kAreaSlack);
        QCOMPARE(countKind(*bevelled, Segment::Kind::Line), 12);
        const auto grown = offset({frame}, 1.0, OffsetCorners::Sharp);
        QVERIFY(grown);
        QVERIFY(std::abs(area(*grown) - (144.0 - 4.0)) < kAreaSlack);
    }

    // As far as kSharpReach a corner is sharp, beyond that it is cut off there.
    void verySharpCorners() {
        for (const double degrees : {12.0, 11.0, 5.0, 0.5}) {
            const double half = degrees * pi / 360.0;
            const double run = 30.0;
            // The corner at the origin points to the left.
            const Contour needle =
                polygon({{0, 0}, {run, -run * std::tan(half)}, {run, run * std::tan(half)}});
            const auto grown = offset({{needle}}, 0.5, OffsetCorners::Sharp);
            QVERIFY(grown);
            QCOMPARE(grown->size(), std::size_t{1});
            const bool isWhole = 1.0 / std::sin(half) <= kSharpReach;
            QCOMPARE(grown->front().segments().size(), std::size_t{isWhole ? 3u : 4u});
            const double reach = std::min(kSharpReach, 1.0 / std::sin(half)) * 0.5;
            QVERIFY(std::abs(grown->front().bounds().min.x + reach) < 10.0 * tol::kSamePoint);
        }
    }

    // Edges that end in a corner beside each other, without an angle between them.
    void cornersWithoutAnAngle() {
        const double quarter = std::tan(pi / 8.0);
        const Contour horn = *ContourBuilder({0, 0})
                                  .arcTo({10, 10}, quarter)
                                  .lineTo({4, 10})
                                  .arcTo({0, 0}, -(std::sqrt(29.0) - 5.0) / 2.0)
                                  .close();
        for (const auto corners : {OffsetCorners::Sharp, OffsetCorners::Bevel}) {
            for (const double by : {0.5, -0.5}) {
                const auto made = offset({{horn}}, by, corners);
                QVERIFY(made);
                QCOMPARE(made->size(), std::size_t{1});
                QCOMPARE(area(*made) > area({horn}), by > 0.0);
            }
        }
    }

    // A tip whose edges end beside each other is drawn out only on the side where the region has
    // its tip, or its notch. On the other side that would reach over something else.
    void drawnOutOnlyWhereItOpens() {
        // A notch from below, 9 deep in a block 10 high.
        const double r = 81.25;
        const double b = std::tan(std::asin(9.0 / r) / 4.0);
        const Contour notched = *ContourBuilder({-5, 0})
                                     .lineTo({-0.5, 0})
                                     .arcTo({0, 9}, b)
                                     .arcTo({0.5, 0}, b)
                                     .lineTo({5, 0})
                                     .lineTo({5, 10})
                                     .lineTo({-5, 10})
                                     .close();
        const double slack = 10.0 * tol::kSamePoint;
        const auto grown = offset({{notched}}, 1.0, OffsetCorners::Sharp);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        QVERIFY(std::abs(grown->front().bounds().max.y - 11.0) < slack);
        QVERIFY(std::abs(area(*grown) - 12.0 * 12.0) < 24.0 * slack);
        // Shrunk by 0.05, the notch goes on to 0.5 above its tip.
        const auto shrunk = offset({{notched}}, -0.05, OffsetCorners::Sharp);
        QVERIFY(shrunk);
        QCOMPARE(shrunk->size(), std::size_t{1});
        QCOMPARE(winding(polyline(*shrunk), {0, 9.49}), 0);
        QCOMPARE(winding(polyline(*shrunk), {0, 9.51}), 1);

        // The same shape as a spike, with a block 0.5 beyond its tip.
        const Contour spike =
            *ContourBuilder({0.5, 0}).arcTo({0, 9}, -b).arcTo({-0.5, 0}, -b).close();
        const Contour block = rect(-5, 9.5, 5, 20);
        const auto less = offset({{spike, block}}, -0.2, OffsetCorners::Sharp);
        QVERIFY(less);
        const Contour lessBlock = rect(-4.8, 9.7, 4.8, 19.8);
        QVERIFY(
            std::ranges::any_of(*less, [&](const Contour& c) { return sameNodes(c, lessBlock); }));
        const auto more = offset({{spike}}, 0.2, OffsetCorners::Sharp);
        QVERIFY(more);
        QVERIFY(std::abs(more->front().bounds().max.y - 11.0) < slack);
    }

    // The round end of a narrow slot is no corner, however short its handles are.
    void noSpikeAtTheEndOfANarrowSlot() {
        for (const double width : {0.0079, 0.0081, 0.01, 0.012, 0.0122, 0.02})
            for (const double distance : {0.5, 3.0}) {
                const double handle = 0.6625 * width;
                const Contour slot =
                    *ContourBuilder({0, 0})
                         .lineTo({10, 0})
                         .cubicTo({10 + handle, 0}, {10 + handle, width}, {10, width})
                         .lineTo({0, width})
                         .close();
                const auto outline = offset({{slot}}, distance, OffsetCorners::Sharp);
                QVERIFY(outline && outline->size() == 1);
                const double far = outline->front().bounds().max.x;
                QVERIFY2(std::abs(far - (10.0 + width / 2.0 + distance)) < 5.0 * tol::kCurve,
                         qPrintable(QStringLiteral("width %1, distance %2: %3")
                                        .arg(width)
                                        .arg(distance)
                                        .arg(far)));
            }
    }

    // A curve that starts and ends in one place and is almost a line. At that place the edge moved
    // to the side opens by a few times tol::kSamePoint, which closed to a cut down to the line.
    void noCutIntoAnAlmostFlatCurve() {
        const auto nearest = [](const std::vector<Contour>& outline, const Contour& curve) {
            double least = 1e9;
            for (const Contour& contour : outline)
                for (const Segment& piece : contour.segments())
                    for (int i = 0; i < 8; ++i)
                        least = std::min(least, distanceTo(curve, piece.pointAt(i / 8.0)));
            return least;
        };
        int number = 0;
        for (const double gap : {0.9e-6, 1.1e-6, 1.5e-6, 1.8e-6, 2.5e-6, 5e-6, 9.9e-6, 1.1e-5})
            for (const double side : {1.0, -1.0}) {
                const double distance = 0.7 + 0.31 * (number % 5);
                const Vec2 along = rotated({1, 0}, 0.77 * ++number);
                const Vec2 across = perpendicular(along) * (side * gap / distance);
                const Vec2 at{75.838728261808129, 38.931157848405746};
                const Contour curve = *Contour::fromSegments(
                    {Segment::cubic(at, at + along * 9.14, at - (along - across) * 10.87, at)},
                    true);
                for (const auto corners : {OffsetCorners::Round, OffsetCorners::Sharp}) {
                    const auto outline = offset({{curve}}, distance, corners);
                    QVERIFY(outline);
                    const double least = nearest(*outline, curve);
                    QVERIFY2(least > distance - 3.0 * tol::kCurve,
                             qPrintable(QStringLiteral("gap %1, side %2, distance %3: %4")
                                            .arg(gap)
                                            .arg(side)
                                            .arg(distance)
                                            .arg(least)));
                }
            }
    }

    // Which edge of a tip is on which side shows only beside each other, not at the same share of
    // two edges of different lengths. Both edges of this tip bend up, the longer one less.
    void tipOfACrescent() {
        const Vec2 low{15.0 * std::sin(1.0), 15.0 - 15.0 * std::cos(1.0)};
        const Vec2 high{10.0 * std::sin(0.3), 10.0 - 10.0 * std::cos(0.3)};
        const Contour crescent = *ContourBuilder({0, 0})
                                      .arcTo(low, std::tan(1.0 / 4.0))
                                      .lineTo(high)
                                      .arcTo({0, 0}, -std::tan(0.3 / 4.0))
                                      .close();
        const auto grown = offset({{crescent}}, 0.1, OffsetCorners::Sharp);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        QVERIFY(std::abs(grown->front().bounds().min.x + 1.0) < 10.0 * tol::kSamePoint);
        const auto shrunk = offset({{crescent, rect(-5, -1, -0.3, 1)}}, -0.1, OffsetCorners::Sharp);
        QVERIFY(shrunk);
        const Contour less = rect(-4.9, -0.9, -0.4, 0.9);
        QVERIFY(std::ranges::any_of(*shrunk, [&](const Contour& c) { return sameNodes(c, less); }));
    }

    // A node in a straight side was put there by somebody, unlike those that the corners leave.
    void nodesInStraightSidesStay() {
        const Contour given = polygon({{0, 0}, {4, 0}, {10, 0}, {10, 10}, {0, 10}});
        const Contour above = rect(4, 20, 8, 24); // with a corner straight above the node
        for (const auto corners :
             {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel})
            for (const double by : {1.0, -1.0}) {
                const auto made = offset({{given, above}}, by, corners);
                QVERIFY(made);
                QCOMPARE(made->size(), std::size_t{2});
                const auto isThere = [&](const Segment& s) {
                    return distance(s.start(), {4, -by}) < 10.0 * tol::kSamePoint;
                };
                QVERIFY(std::ranges::any_of(*made, [&](const Contour& c) {
                    return std::ranges::any_of(c.segments(), isThere);
                }));
            }
    }

    // One arc of more than half a circle, closed by a line.
    void moreThanHalfACircle() {
        const Contour cut = *ContourBuilder({-2, 0}).arcTo({2, 0}, 2.0).close();
        const Segment arc = cut.segments().front();
        const Vec2 centre = arc.centre();
        const double r = arc.radius();
        for (const auto corners :
             {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel})
            for (const double by : {0.5, -0.5}) {
                const auto made = offset({{cut}}, by, corners);
                QVERIFY(made);
                QCOMPARE(made->size(), std::size_t{1});
                const Polyline edges = polyline(*made);
                // Inwards, the line takes away some at both ends of the arc.
                for (int i = by > 0.0 ? 1 : 8; i <= (by > 0.0 ? 31 : 24); ++i) {
                    const Vec2 out = (arc.pointAt(i / 32.0) - centre) / r;
                    QCOMPARE(winding(edges, centre + out * (r + by - 0.01)), 1);
                    QCOMPARE(winding(edges, centre + out * (r + by + 0.01)), 0);
                }
            }
    }

    // Edges that go smoothly into each other have no corners, however they are drawn.
    void smoothOutlinesHaveNoCorners() {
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
        const Contour egg = *ContourBuilder({-6, 0})
                                 .cubicTo({-6, -4}, {-3, -5}, {0, -5})
                                 .cubicTo({3, -5}, {5, -4}, {5, 0})
                                 .cubicTo({5, 4}, {3, 5}, {0, 5})
                                 .cubicTo({-3, 5}, {-6, 4}, {-6, 0})
                                 .close();
        for (const Contour& given : {circle({1, 2}, 5), rounded, egg}) {
            for (const double by : {0.7, -0.7, -2.5}) {
                const auto round = offset({{given}}, by);
                QVERIFY(round);
                for (const auto corners : {OffsetCorners::Sharp, OffsetCorners::Bevel}) {
                    const auto made = offset({{given}}, by, corners);
                    QVERIFY(made);
                    QCOMPARE(made->size(), round->size());
                    // An area is off by at most the error of the edge along all of it.
                    QVERIFY(std::abs(area(*made) - area(*round)) <
                            2.0 * tol::kCurve * given.length());
                }
            }
        }
    }

    // The tip of this curve is narrower than the lines that follow it may be off. Once it
    // left a speck behind, which reached beyond the end of its line.
    void narrowTipOfACurve() {
        const Contour tongue = *ContourBuilder({12.3308929053, 0.02216512654})
                                    .cubicTo({12.0071549427, -0.784188508018},
                                             {11.914264371, -0.92372315656}, {12.3700830968, 0})
                                    .close();
        for (const OffsetCorners corners :
             {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel})
            for (const double distance : {-0.03, -0.3, -3.0}) {
                const auto shrunk = offset({{tongue}}, distance, corners);
                QVERIFY(shrunk);
                QCOMPARE(shrunk->size(), std::size_t{0});
            }
    }

    // One curve can be both edges of its corner. A node in it changes nothing.
    void sharpCornerOfOneCurve() {
        for (const double opening : {1e-2, 9e-4, 5e-4, 1e-4}) {
            int tooNear = 0;
            for (int i = 0; i < 40; ++i) {
                const Vec2 corner{0.37 * i, 5.0 - 0.21 * i};
                const double way = 0.15 * i;
                const Segment drop = Segment::cubic(
                    corner, corner + 30.0 * Vec2{std::cos(way), std::sin(way)},
                    corner + 40.0 * Vec2{std::cos(way + opening), std::sin(way + opening)}, corner);
                const auto [first, second] = drop.split(0.5);
                for (const std::vector<Segment>& edges :
                     {std::vector{drop}, std::vector{first, second}}) {
                    const Region region{{*Contour::fromSegments(edges, true)}, FillRule::NonZero};
                    const auto grown = offset(region, 1.0, OffsetCorners::Sharp);
                    QVERIFY(grown);
                    double least = 1e9;
                    for (const Contour& contour : *grown)
                        for (const Segment& s : contour.segments())
                            least = std::min(
                                least, distance(s.pointAt(nearestParameter(s, corner)), corner));
                    tooNear += least < 1.0 - tol::kCurve ? 1 : 0;
                }
            }
            QCOMPARE(tooNear, 0);
        }
    }

    // The points of the notch, moved, lie on the line that the sides beside it move to.
    void sharpBesideANotch() {
        const Contour notched =
            polygon({{0, 0}, {4.5, 0}, {5, 3}, {5.5, 0}, {10, 0}, {10, 10}, {0, 10}});
        const auto grown = offset({{notched}}, 1.0, OffsetCorners::Sharp);
        QVERIFY(grown);
        QCOMPARE(grown->size(), std::size_t{1});
        QVERIFY(sameNodes(grown->front(), rect(-1, -1, 11, 11)));
    }

    // The line at right angles to a curve covers all that it passes over, also beyond the centre of
    // a bend, where the arcs that follow the curve spread out again.
    void tightBendsLeaveNoGaps_data() {
        QTest::addColumn<double>("distance");
        QTest::addColumn<double>("height"); // of the bend: into the shape, or out of it
        QTest::newRow("out 2") << 2.0 << 0.5;
        QTest::newRow("out 3") << 3.0 << 0.5;
        QTest::newRow("in 2") << -2.0 << -0.5;
        QTest::newRow("in 3") << -3.0 << -0.5;
    }
    void tightBendsLeaveNoGaps() {
#if defined(__SANITIZE_ADDRESS__)
        constexpr int kEach = 14; // the last one is 99
#else
        constexpr int kEach = 1;
#endif
        QFETCH(double, distance);
        QFETCH(double, height);
        const Contour bent = *ContourBuilder({0, 0})
                                  .cubicTo({0, height}, {2, height}, {2, 0})
                                  .lineTo({12, 0})
                                  .lineTo({12, 20})
                                  .lineTo({-10, 20})
                                  .lineTo({-10, 0})
                                  .close();
        const Segment curve = bent.segments().front();
        for (const OffsetCorners corners : {OffsetCorners::Bevel, OffsetCorners::Sharp}) {
            const auto made = offset({{bent}}, distance, corners);
            QVERIFY(made);
            QCOMPARE(made->size(), std::size_t{1});
            const Polyline edges = polyline(*made);
            const int steps = 400;
            for (int i = 1; i < steps; ++i) {
                const double at = double(i) / steps;
                const Vec2 along = curve.pointAt(at + 0.0005) - curve.pointAt(at - 0.0005);
                const Vec2 away = perpendicular(along / length(along)) * -distance;
                for (int k = 1; k < 100; k += kEach) {
                    // The edge may run between two places of the curve, as exactly as it is
                    // followed.
                    const Vec2 place = curve.pointAt(at) + away * (k / 100.0);
                    if (inside(edges, place) != (distance > 0.0))
                        QVERIFY(distanceTo(*made, place) <= tol::kCurve);
                }
            }
        }
    }

    // Beside a curve the result is a few arcs, not hundreds of short lines.
    void curvesBecomeArcs() {
        const Contour bow = *ContourBuilder({3, 0})
                                 .cubicTo({3, 10}, {0, 10}, {0, 0})
                                 .lineTo({0, -5})
                                 .lineTo({3, -5})
                                 .close();
        const Segment curve = bow.segments().front();
        for (const OffsetCorners corners :
             {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel})
            for (const double by : {-0.5, 0.5, 5.0}) {
                const auto made = offset({{bow}}, by, corners);
                QVERIFY(made);
                QCOMPARE(made->size(), std::size_t{1});
                const bool isBevelled = corners == OffsetCorners::Bevel;
                QVERIFY(made->front().segments().size() <= (isBevelled ? 130u : 45u));
                // Three sides, and as many bevels as open corners.
                QCOMPARE(countKind(*made, Segment::Kind::Line), isBevelled && by > 0.0 ? 5 : 3);
                for (const Segment& s : made->front().segments()) {
                    if (s.kind() != Segment::Kind::Arc || s.start().y < 0.0 || s.end().y < 0.0)
                        continue;
                    for (const double t : {0.25, 0.5, 0.75, 1.0}) {
                        const Vec2 p = s.pointAt(t);
                        const double away = distance(p, curve.pointAt(nearestParameter(curve, p)));
                        QVERIFY(std::abs(away - std::abs(by)) <= 1.1 * tol::kCurve);
                    }
                }
            }
    }

    // Numbers rounded to a few places leave handles that point anywhere. The corner is what the
    // curve looks like without its hook.
    void shortHandlesMakeNoSpikes_data() {
        QTest::addColumn<Vec2>("handle");
        QTest::newRow("down") << Vec2{0.0, -0.001};
        QTest::newRow("down and to the left") << Vec2{-0.001, -0.001};
        QTest::newRow("up") << Vec2{0.0, 0.001};
        QTest::newRow("right") << Vec2{0.001, 0.0};
        QTest::newRow("left") << Vec2{-0.001, 0.0};
        // A drawing with one decimal in points.
        QTest::newRow("0.1 pt down") << Vec2{0.0, -0.0353};
        QTest::newRow("0.1 pt down and to the right") << Vec2{0.0353, -0.0353};
        // These cross the next edge and enclose a speck there.
        QTest::newRow("0.1 pt down and to the left") << Vec2{-0.0353, -0.0353};
        QTest::newRow("0.4 pt down and 0.1 to the left") << Vec2{-0.0353, -0.1412};
        QTest::newRow("0.01 mm down and to the left") << Vec2{-0.02, -0.04};
    }
    void shortHandlesMakeNoSpikes() {
        QFETCH(Vec2, handle);
        const auto plate = [](Vec2 by) {
            const Vec2 corner{0, 60};
            return *ContourBuilder({0, 0})
                        .lineTo({100, 0})
                        .lineTo({100, 60})
                        .cubicTo({70, 80}, corner + by, corner)
                        .close();
        };
        for (const double by : {3.0, -3.0}) {
            const auto hooked = offset({{plate(handle)}}, by, OffsetCorners::Sharp);
            const auto plain = offset({{plate({})}}, by, OffsetCorners::Sharp);
            QVERIFY(hooked && plain);
            QCOMPARE(hooked->size(), std::size_t{1});
            // The curve between them moves too, by less than the handle along its length.
            QVERIFY2(std::abs(area(*hooked) - area(*plain)) < length(handle) * 110.0,
                     qPrintable(QString::number(area(*hooked) - area(*plain))));
        }
    }

    // The same where the handle goes on along the line before it, which nobody sees and which is no
    // smooth join in the drawing: the corner stays a corner.
    void aHandleAlongTheLineRoundsNoCorner_data() {
        QTest::addColumn<double>("handle");
        for (const double handle : {1e-9, 1e-6, 1e-4, 0.001, 0.004})
            QTest::newRow(qPrintable(QString::number(handle))) << handle;
    }
    void aHandleAlongTheLineRoundsNoCorner() {
        QFETCH(double, handle);
        const auto plate = [](double by) {
            return *ContourBuilder({0, 0})
                        .lineTo({100, 0})
                        .lineTo({100, 60})
                        .cubicTo({100, 60 + by}, {70, 60}, {0, 60})
                        .close();
        };
        for (const OffsetCorners corners : {OffsetCorners::Sharp, OffsetCorners::Bevel}) {
            const auto hooked = offset({{plate(handle)}}, 3.0, corners);
            const auto plain = offset({{plate(0.0)}}, 3.0, corners);
            QVERIFY(hooked && plain);
            // The curve moves a little with its handle, and a bevel with the direction there. A
            // round corner is 1.9 smaller or 2.6 larger.
            QVERIFY2(std::abs(area(*hooked) - area(*plain)) < 1e-3 + handle * 250.0,
                     qPrintable(QString::number(area(*hooked) - area(*plain))));
        }
    }

    // What is smaller than the tolerance has no sharp corners, and is not lost either.
    void specksHaveNoSharpCorners() {
        const auto square = [](double size) {
            return *ContourBuilder({0, 0})
                        .lineTo({size, 0})
                        .lineTo({size, size})
                        .lineTo({0, size})
                        .close();
        };
        const auto speck = offset({{square(0.005)}}, 3.0, OffsetCorners::Sharp);
        const auto drawn = offset({{square(0.01)}}, 3.0, OffsetCorners::Sharp);
        QVERIFY(speck && drawn);
        QVERIFY(std::abs(area(*speck) - 9.0 * std::numbers::pi) < 0.1);
        QVERIFY(std::abs(area(*drawn) - 6.01 * 6.01) < 1e-6);
    }

    // Two curves that touch in a tip and leave it by a little more than that on the wrong sides of
    // each other, as rounding can make them. The tip opens all the same.
    void tipsOfTouchingCurves_data() {
        QTest::addColumn<double>("wrong");
        QTest::addColumn<double>("distance");
        for (const double wrong : {0.0, 1e-7, 1e-6})
            for (const double distance : {3.0, 300.0})
                QTest::addRow("%g, %g", wrong, distance) << wrong << distance;
    }
    void tipsOfTouchingCurves() {
        QFETCH(double, wrong);
        QFETCH(double, distance);
        const Contour leaf = *ContourBuilder({0, -5})
                                  .cubicTo({3, -5}, {7, 0}, {10, 0})
                                  .cubicTo({7, -wrong}, {3, 5}, {0, 5})
                                  .close();
        for (const auto& [corners, reach] :
             {std::pair(OffsetCorners::Round, 1.0), std::pair(OffsetCorners::Sharp, kSharpReach)}) {
            const auto made = offset({{leaf}}, distance, corners);
            QVERIFY(made);
            QCOMPARE(made->size(), std::size_t{1});
            const double right = made->front().bounds().max.x - 10.0;
            QVERIFY2(std::abs(right - reach * distance) < 1e-4, qPrintable(QString::number(right)));
        }
    }

    // Where a curve ends in a tiny hook, nothing stays open between it and the corner.
    void noSpecksBesideHooks() {
        const Contour shape = *ContourBuilder({6.278, 2.499})
                                   .lineTo({-3.941, 2.853})
                                   .cubicTo({-3.941, 2.853}, {-0.974, -3.057}, {-0.976, -3.057})
                                   .cubicTo({-0.976, -3.056}, {6.291, 2.505}, {6.278, 2.499})
                                   .close();
        for (const auto corners : {OffsetCorners::Round, OffsetCorners::Sharp}) {
            const auto made = offset({{shape}}, 0.12717203636662258, corners);
            QVERIFY(made);
            QCOMPARE(made->size(), std::size_t{1});
        }
    }

    // Round covers all that bevel does and sharp all that round does, and they differ only
    // near corners.
    void cornersLieWithinEachOther_data() { mixedShapeMatchesDistances_data(); }
    void cornersLieWithinEachOther() {
        QFETCH(double, distance);
        const std::vector<Contour> given{mixed()};
        const auto round = offset({given}, distance);
        const auto sharp = offset({given}, distance, OffsetCorners::Sharp);
        const auto bevelled = offset({given}, distance, OffsetCorners::Bevel);
        QVERIFY(round && sharp && bevelled);
        const Polyline inRound = polyline(*round);
        const Polyline inSharp = polyline(*sharp);
        const Polyline inBevel = polyline(*bevelled);
        const Bounds box = grownBox(given, 4.0);
        std::mt19937 random(3);
        std::uniform_real_distribution<double> x(box.min.x, box.max.x);
        std::uniform_real_distribution<double> y(box.min.y, box.max.y);
        std::uniform_real_distribution<double> aside(-3.0 * std::abs(distance),
                                                     3.0 * std::abs(distance));
        const auto edges = given.front().segments();
        int differ = 0;
        for (std::size_t i = 0; i < 6000; ++i) {
            // Two of three near a corner, where they differ.
            const Vec2 p = i % 3 == 0 ? Vec2{x(random), y(random)}
                                      : edges[i / 3 % edges.size()].start() +
                                            Vec2{aside(random), aside(random)};
            if (std::min({distanceTo(*round, p), distanceTo(*sharp, p), distanceTo(*bevelled, p)}) <
                kSampleMargin)
                continue;
            const bool isInRound = winding(inRound, p) != 0;
            const bool isInSharp = winding(inSharp, p) != 0;
            const bool isInBevel = winding(inBevel, p) != 0;
            // Growing, a sharp corner covers more, and shrinking it takes more away.
            QVERIFY(distance > 0.0 ? isInRound <= isInSharp : isInSharp <= isInRound);
            QVERIFY(distance > 0.0 ? isInBevel <= isInRound : isInRound <= isInBevel);
            if (isInSharp != isInBevel) {
                ++differ;
                double nearest = INFINITY;
                for (const Segment& s : edges)
                    nearest = std::min(nearest, hobel::geom::distance(p, s.start()));
                QVERIFY(nearest < kSharpReach * std::abs(distance));
            }
        }
        QVERIFY(differ > 0);
    }

    void refusals() {
        QVERIFY(!offset({{rect(0, 0, 10, 10)}}, NAN));
        QVERIFY(!offset({{rect(0, 0, 10, 10)}}, INFINITY));
        const Contour open = *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).open();
        QVERIFY(!offset({{open}}, 1.0));
        QVERIFY(!stroke(open, NAN));
        QVERIFY(!stroke(open, 0.0));
        QVERIFY(!stroke(open, -1.0));
        QVERIFY(!stroke(open, 0.5 * tol::kSamePoint));
        QVERIFY(offset({{}}, 1.0));
        QVERIFY(offset({{}}, 1.0)->empty());
    }

    void strokeLine() {
        const auto s = stroke(*ContourBuilder({0, 0}).lineTo({10, 0}).open(), 1.0);
        QVERIFY(s);
        QCOMPARE(s->size(), std::size_t{1});
        QVERIFY(std::abs(area(*s) - (20.0 + pi)) < kAreaSlack);
    }

    void strokeCorner() {
        const auto s = stroke(*ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).open(), 1.0);
        QVERIFY(s);
        QCOMPARE(s->size(), std::size_t{1});
        QVERIFY(std::abs(area(*s) - (39.0 + 1.25 * pi)) < kAreaSlack);
    }

    void strokeClosedCircleIsARing() {
        const auto s = stroke(circle({0, 0}, 5), 1.0);
        QVERIFY(s);
        QCOMPARE(count(*s, 1.0), 1);
        QCOMPARE(count(*s, -1.0), 1);
        QVERIFY(std::abs(area(*s) - 20.0 * pi) < kAreaSlack);
    }

    void strokeMatchesDistances_data() {
        QTest::addColumn<double>("distance");
        QTest::newRow("thin") << 0.25;
        // Wider than both arcs are round, so their bands reach past their centres.
        QTest::newRow("wide") << 2.5;
    }
    void strokeMatchesDistances() {
        QFETCH(double, distance);
        const Contour wiggle = *ContourBuilder({0, 0})
                                    .arcTo({2, 0}, -1.0)
                                    .lineTo({6, 0})
                                    .cubicTo({8, 6}, {10, -6}, {12, 0})
                                    .arcTo({12, 3}, 2.0)
                                    .open();
        const auto s = stroke(wiggle, distance);
        QVERIFY(s);
        checkStrokeSamples(wiggle, distance, *s, grownBox({wiggle}, distance + 1.0));
        // Kept to the thin row: the cubic, followed by short lines, is the slow
        // part, and the wide row covers the same edges in wiggle.
        if (distance < 1.0) {
            const auto closed = stroke(mixed(), distance);
            QVERIFY(closed);
            checkStrokeSamples(mixed(), distance, *closed, grownBox({mixed()}, distance + 1.0));
        }
    }
};

HOBEL_PARTS_TEST_MAIN(TestOffset)
#include "tst_offset.moc"
