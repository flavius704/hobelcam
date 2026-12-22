// SPDX-License-Identifier: EUPL-1.2
#include "geom/path.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;
using R = PathResult;

namespace {

// Lengths and areas here are sums of a few terms of size 10, exact to rounding.
constexpr double kSlack = 1e-9;

Contour polyline(std::initializer_list<Vec2> points) {
    ContourBuilder build(*points.begin());
    for (auto it = points.begin() + 1; it != points.end(); ++it)
        build.lineTo(*it);
    return *build.open();
}

Contour polygon(std::initializer_list<Vec2> points) {
    ContourBuilder build(*points.begin());
    for (auto it = points.begin() + 1; it != points.end(); ++it)
        build.lineTo(*it);
    return *build.close();
}

Contour square() {
    return polygon({{0, 0}, {10, 0}, {10, 10}, {0, 10}});
}

Contour circle(Vec2 centre, double radius) {
    return *ContourBuilder(centre + Vec2{radius, 0})
                .arcTo(centre - Vec2{radius, 0}, 1.0)
                .arcTo(centre + Vec2{radius, 0}, 1.0)
                .close();
}

bool near(Vec2 a, Vec2 b) {
    return distance(a, b) < tol::kSamePoint;
}

bool near(double a, double b) {
    return std::abs(a - b) < kSlack;
}

// Each segment ends exactly where the next starts: Contour guarantees it, so this
// checks the ends of a whole contour and its length.
bool runs(const Contour& c, Vec2 from, Vec2 to, double length) {
    return near(c.start(), from) && near(c.end(), to) && near(c.length(), length);
}

} // namespace

class TestPath : public QObject {
    Q_OBJECT

private slots:
    void nearestPlaceTakesTheFirstOfEquals() {
        const Contour path = polyline({{0, 0}, {10, 0}, {10, 10}});
        QCOMPARE(nearestPlace(path, {4, 3}), (ContourPlace{0, 0.4}));
        QCOMPARE(nearestPlace(path, {12, 5}), (ContourPlace{1, 0.5}));
        // (11, -1) is equally near the end of segment 0 and the start of segment 1.
        QCOMPARE(nearestPlace(path, {11, -1}), (ContourPlace{0, 1.0}));
    }

    void splitOpen() {
        const Contour path = polyline({{0, 0}, {10, 0}, {10, 10}});
        const PathOutcome one = split(path, {{0, 0.5}});
        QCOMPARE(one.result, R::Done);
        QCOMPARE(one.contours.size(), std::size_t{2});
        QVERIFY(runs(one.contours[0], {0, 0}, {5, 0}, 5));
        QVERIFY(runs(one.contours[1], {5, 0}, {10, 10}, 15));
        QCOMPARE(one.contours[1].segments().size(), std::size_t{2});

        // Any order; the ends of an open contour and repeats are skipped.
        const PathOutcome many = split(path, {{1, 0.5}, {0, 0.5}, {0, 0.0}, {1, 1.0}, {0, 0.5}});
        QCOMPARE(many.result, R::Done);
        QCOMPARE(many.contours.size(), std::size_t{3});
        QVERIFY(runs(many.contours[0], {0, 0}, {5, 0}, 5));
        QVERIFY(runs(many.contours[1], {5, 0}, {10, 5}, 10));
        QVERIFY(runs(many.contours[2], {10, 5}, {10, 10}, 5));
    }

    void splitAtAndNearVertices() {
        const Contour path = polyline({{0, 0}, {10, 0}, {10, 10}});
        // The end of segment 0, the start of segment 1 and a place 1e-7 before the
        // vertex are all the vertex, so the original segments come back unchanged.
        for (const ContourPlace place :
             {ContourPlace{0, 1.0}, ContourPlace{1, 0.0}, ContourPlace{0, 1.0 - 1e-8}}) {
            const PathOutcome out = split(path, {place});
            QCOMPARE(out.result, R::Done);
            QCOMPARE(out.contours.size(), std::size_t{2});
            QCOMPARE(out.contours[0].segments().front(), path.segments()[0]);
            QCOMPARE(out.contours[1].segments().front(), path.segments()[1]);
        }
        QCOMPARE(split(path, {{0, 1e-8}}).result, R::Unchanged);
    }

    void splitClosed() {
        // One place: the contour opens there and runs once round.
        const PathOutcome one = split(square(), {{2, 0.5}});
        QCOMPARE(one.result, R::Done);
        QCOMPARE(one.contours.size(), std::size_t{1});
        QVERIFY(!one.contours[0].closed());
        QVERIFY(runs(one.contours[0], {5, 10}, {5, 10}, 40));
        QCOMPARE(one.contours[0].segments().size(), std::size_t{5});

        // Two places, given backwards: the first piece starts at the first along it.
        const PathOutcome two = split(square(), {{3, 0.5}, {1, 0.5}});
        QCOMPARE(two.contours.size(), std::size_t{2});
        QVERIFY(runs(two.contours[0], {10, 5}, {0, 5}, 20));
        QVERIFY(runs(two.contours[1], {0, 5}, {10, 5}, 20));

        // At the start vertex, from either side of it.
        const PathOutcome start = split(square(), {{3, 1.0}});
        QCOMPARE(start.contours.size(), std::size_t{1});
        QCOMPARE(start.contours[0].segments(), square().segments());
    }

    void splitCurves() {
        const Contour half = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1.0).open();
        const PathOutcome arcs = split(half, {{0, 0.5}});
        QCOMPARE(arcs.contours.size(), std::size_t{2});
        for (const Contour& c : arcs.contours) {
            QCOMPARE(c.segments().front().kind(), Segment::Kind::Arc);
            QVERIFY(near(c.segments().front().radius(), 5.0));
            QVERIFY(near(c.segments().front().sweep(), pi / 2.0));
        }
        QVERIFY(near(arcs.contours[0].end(), {0, 5}));

        const Contour curve = *ContourBuilder({0, 0}).cubicTo({0, 10}, {10, 10}, {10, 0}).open();
        const PathOutcome cubics = split(curve, {{0, 0.25}, {0, 0.75}});
        QCOMPARE(cubics.contours.size(), std::size_t{3});
        double total = 0.0;
        for (const Contour& c : cubics.contours) {
            QCOMPARE(c.segments().front().kind(), Segment::Kind::Cubic);
            total += c.length();
        }
        QVERIFY(std::abs(total - curve.length()) < tol::kCurve);
        // B(1/2) of this cubic is (5, 7.5).
        QVERIFY(near(cubics.contours[1].segments().front().pointAt(0.5), {5, 7.5}));
    }

    void splitRefusals() {
        const Contour path = polyline({{0, 0}, {10, 0}});
        QCOMPARE(split(path, {{1, 0.5}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, 1.5}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, -0.1}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, std::nan("")}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, 0.0}, {0, 1.0}}).result, R::Unchanged);
        QCOMPARE(split(path, {}).result, R::Unchanged);
    }

    void trimBetweenCutters() {
        const Contour line = polyline({{0, 0}, {10, 0}});
        const std::vector<Contour> cutters{polyline({{3, -1}, {3, 1}}),
                                           polyline({{7, -1}, {7, 1}})};
        const PathOutcome middle = trim(line, cutters, {5, 0.2});
        QCOMPARE(middle.result, R::Done);
        QCOMPARE(middle.contours.size(), std::size_t{2});
        QVERIFY(runs(middle.contours[0], {0, 0}, {3, 0}, 3));
        QVERIFY(runs(middle.contours[1], {7, 0}, {10, 0}, 3));

        // No meeting beyond: to the end.
        const PathOutcome right = trim(line, cutters, {8.5, 0});
        QCOMPARE(right.contours.size(), std::size_t{1});
        QVERIFY(runs(right.contours[0], {0, 0}, {7, 0}, 7));
        const PathOutcome left = trim(line, cutters, {1, -3});
        QCOMPARE(left.contours.size(), std::size_t{1});
        QVERIFY(runs(left.contours[0], {3, 0}, {10, 0}, 7));

        QCOMPARE(trim(line, cutters, {3, 0.5}).result, R::AtIntersection);
        QCOMPARE(trim(line, {}, {5, 0}).result, R::NoIntersection);
        QCOMPARE(trim(line, {polyline({{0, 5}, {10, 5}})}, {5, 0}).result, R::NoIntersection);
        QCOMPARE(trim(line, cutters, {NAN, 0}).result, R::BadPlace);
        // A cutter only at its own end leaves nothing.
        QCOMPARE(trim(line, {polyline({{0, -1}, {0, 1}})}, {5, 0}).result, R::WouldVanish);
    }

    void trimAtASelfCrossing() {
        // Segment 3 crosses segment 0 at (5, 0); trimming at (8, 0) takes off the loop.
        const Contour hook = polyline({{0, 0}, {10, 0}, {10, 5}, {5, 5}, {5, -5}});
        const PathOutcome out = trim(hook, {}, {8, 0});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{2});
        QVERIFY(runs(out.contours[0], {0, 0}, {5, 0}, 5));
        QVERIFY(runs(out.contours[1], {5, 0}, {5, -5}, 5));
        // The shared vertices of neighbouring segments are not meetings.
        QCOMPARE(trim(polyline({{0, 0}, {10, 0}, {10, 10}}), {}, {5, 0}).result, R::NoIntersection);
    }

    void trimClosed() {
        const std::vector<Contour> cutter{polyline({{5, -5}, {5, 15}})};
        const PathOutcome out = trim(square(), cutter, {10, 5});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{1});
        QVERIFY(!out.contours[0].closed());
        QVERIFY(runs(out.contours[0], {5, 10}, {5, 0}, 20));
        // From the other side, across the start vertex.
        const PathOutcome other = trim(square(), cutter, {0, 5});
        QVERIFY(runs(other.contours[0], {5, 0}, {5, 10}, 20));
        // Touched once, nothing would be left.
        QCOMPARE(trim(square(), {polyline({{10, 5}, {20, 5}})}, {0, 5}).result, R::WouldVanish);
    }

    void trimAlongACoincidentEdge() {
        const Contour line = polyline({{0, 0}, {10, 0}});
        const PathOutcome out = trim(line, {polyline({{4, 0}, {6, 0}})}, {5, 0});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{2});
        QVERIFY(runs(out.contours[0], {0, 0}, {4, 0}, 4));
        QVERIFY(runs(out.contours[1], {6, 0}, {10, 0}, 4));
    }

    void trimAnArc() {
        // y = 3 meets the circle of radius 5 at (±4, 3).
        const Contour half = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1.0).open();
        const PathOutcome out = trim(half, {polyline({{-10, 3}, {10, 3}})}, {0, 6});
        QCOMPARE(out.contours.size(), std::size_t{2});
        const double side = 5.0 * std::atan2(3.0, 4.0);
        QVERIFY(runs(out.contours[0], {5, 0}, {4, 3}, side));
        QVERIFY(runs(out.contours[1], {-4, 3}, {-5, 0}, side));
        for (const Contour& c : out.contours)
            QVERIFY(near(c.segments().front().centre(), {0, 0}));
    }

    void extendLinesToSuccessiveBoundaries() {
        const std::vector<Contour> walls{polyline({{5, -5}, {5, 5}}), polyline({{8, -5}, {8, 5}})};
        const PathOutcome first = extend(polyline({{0, 0}, {2, 0}}), ContourEnd::End, walls);
        QCOMPARE(first.result, R::Done);
        QVERIFY(runs(first.contours[0], {0, 0}, {5, 0}, 5));
        // Already touching the first wall, it goes on to the next.
        const PathOutcome second = extend(first.contours[0], ContourEnd::End, walls);
        QVERIFY(runs(second.contours[0], {0, 0}, {8, 0}, 8));
        QCOMPARE(second.contours[0].segments().size(), std::size_t{1});
        QCOMPARE(extend(second.contours[0], ContourEnd::End, walls).result, R::NoBoundary);

        // The start runs backwards along its segment.
        const PathOutcome start = extend(polyline({{2, 0}, {4, 0}, {4, 4}}), ContourEnd::Start,
                                         {polyline({{-1, -5}, {-1, 5}})});
        QCOMPARE(start.result, R::Done);
        QVERIFY(runs(start.contours[0], {-1, 0}, {4, 4}, 9));
    }

    void extendLinesToCurves() {
        const Contour line = polyline({{0, 0}, {1, 0}});
        const PathOutcome toCircle = extend(line, ContourEnd::End, {circle({10, 0}, 5)});
        QVERIFY(runs(toCircle.contours[0], {0, 0}, {5, 0}, 5));
        // The cubic is symmetric about (6, 0), its point at t = 1/2.
        const Contour cubic = *ContourBuilder({6, -3}).cubicTo({7, -1}, {5, 1}, {6, 3}).open();
        const PathOutcome toCubic = extend(line, ContourEnd::End, {cubic});
        QCOMPARE(toCubic.result, R::Done);
        QVERIFY(runs(toCubic.contours[0], {0, 0}, {6, 0}, 6));
    }

    void extendArcs() {
        // A quarter of the circle of radius 5 about the origin, from (5, 0) to (0, 5).
        const Contour quarter = *ContourBuilder({5, 0}).arcTo({0, 5}, std::tan(pi / 8.0)).open();
        const PathOutcome out = extend(quarter, ContourEnd::End, {polyline({{-3, 0}, {-3, 10}})});
        QCOMPARE(out.result, R::Done);
        const Segment& arc = out.contours[0].segments().front();
        QCOMPARE(arc.kind(), Segment::Kind::Arc);
        QVERIFY(near(arc.start(), {5, 0}));
        QVERIFY(near(arc.end(), {-3, 4}));
        QVERIFY(near(arc.centre(), {0, 0}));
        QVERIFY(near(arc.sweep(), std::atan2(4.0, -3.0)));

        // x² + y² = 25 and (x + 5)² + y² = 9 meet at x = -4.1, first at y > 0.
        const PathOutcome toCircle = extend(quarter, ContourEnd::End, {circle({-5, 0}, 3)});
        QVERIFY(near(toCircle.contours[0].end(), {-4.1, std::sqrt(25.0 - 4.1 * 4.1)}));
        // This cubic passes (-5, 0), at t = 1/2, and stays outside the circle above.
        const Contour cubic = *ContourBuilder({-5, -3}).cubicTo({-4, -1}, {-6, 1}, {-5, 3}).open();
        const PathOutcome toCubic = extend(quarter, ContourEnd::End, {cubic});
        QCOMPARE(toCubic.result, R::Done);
        QVERIFY(near(toCubic.contours[0].end(), {-5, 0}));
        QVERIFY(near(toCubic.contours[0].segments().front().sweep(), pi));

        // Its own start is never a boundary: an arc does not become a circle.
        QCOMPARE(extend(quarter, ContourEnd::End, {}).result, R::NoBoundary);
        // Its start, extended clockwise, meets the line x = 3 at (3, -4).
        const PathOutcome back = extend(quarter, ContourEnd::Start, {polyline({{3, -10}, {3, 0}})});
        QVERIFY(near(back.contours[0].start(), {3, -4}));
        QVERIFY(near(back.contours[0].segments().front().sweep(), pi / 2.0 + std::atan2(4.0, 3.0)));
    }

    void extendIntoItself() {
        // Going on round from (0, 5), the arc meets the first line at (0, -5).
        const Contour hook = *ContourBuilder({0, -6})
                                  .lineTo({0, 0})
                                  .lineTo({5, 0})
                                  .arcTo({0, 5}, std::tan(pi / 8.0))
                                  .open();
        const PathOutcome out = extend(hook, ContourEnd::End, {});
        QCOMPARE(out.result, R::Done);
        QVERIFY(near(out.contours[0].end(), {0, -5}));
        QVERIFY(near(out.contours[0].segments().back().sweep(), 1.5 * pi));
    }

    void extendRefusals() {
        QCOMPARE(extend(square(), ContourEnd::End, {}).result, R::Closed);
        const Contour curve = *ContourBuilder({0, 0}).cubicTo({1, 1}, {2, 1}, {3, 0}).open();
        QCOMPARE(extend(curve, ContourEnd::Start, {polyline({{-5, -5}, {-5, 5}})}).result,
                 R::CubicEnd);
    }

    void joinInAnyOrderAndDirection() {
        const Contour a = polyline({{0, 0}, {1, 0}});
        const Contour b = polyline({{2, 0}, {1, 0}});
        const Contour c = polyline({{2, 0}, {3, 0}});
        const JoinOutcome abc = join({a, b, c}, 0.0);
        QCOMPARE(abc.contours.size(), std::size_t{1});
        QVERIFY(runs(abc.contours[0], {0, 0}, {3, 0}, 3));
        QCOMPARE(abc.sources, (std::vector<std::vector<std::size_t>>{{0, 1, 2}}));

        // The lowest input, c, keeps its direction.
        const JoinOutcome cab = join({c, a, b}, 0.0);
        QVERIFY(runs(cab.contours[0], {0, 0}, {3, 0}, 3));
        QCOMPARE(cab.sources, (std::vector<std::vector<std::size_t>>{{1, 2, 0}}));
        const JoinOutcome reversed = join({c.reversed(), a, b}, 0.0);
        QVERIFY(runs(reversed.contours[0], {3, 0}, {0, 0}, 3));
        QCOMPARE(reversed.sources, (std::vector<std::vector<std::size_t>>{{0, 2, 1}}));

        // Unjoined and closed inputs pass through in order.
        const JoinOutcome mixed = join({square(), polyline({{20, 0}, {30, 0}}), a, b}, 0.0);
        QCOMPARE(mixed.contours.size(), std::size_t{3});
        QCOMPARE(mixed.contours[0], square());
        QCOMPARE(mixed.sources, (std::vector<std::vector<std::size_t>>{{0}, {1}, {2, 3}}));
    }

    void joinClosesGapsAtTheMidpoint() {
        const Contour a = polyline({{0, 0}, {1, 0}});
        const Contour b = polyline({{1.004, 0}, {2, 0}});
        const JoinOutcome joined = join({a, b}, 0.01);
        QCOMPARE(joined.contours.size(), std::size_t{1});
        QVERIFY(near(joined.contours[0].segments()[0].end(), {1.002, 0}));
        QVERIFY(runs(joined.contours[0], {0, 0}, {2, 0}, 2));
        QCOMPARE(join({a, b}, 0.001).contours.size(), std::size_t{2});
        // Not finite or negative counts as 0.
        QCOMPARE(join({a, b}, NAN).contours.size(), std::size_t{2});
        QCOMPARE(join({a, b}, -1.0).contours.size(), std::size_t{2});
        // A gap within kSamePoint joins whatever the gap.
        QCOMPARE(join({a, polyline({{1 + 1e-7, 0}, {2, 0}})}, 0.0).contours.size(), std::size_t{1});
    }

    void joinNearestFirst() {
        // Three ends near the origin: a with c is the nearest pair, b stays apart.
        const Contour a = polyline({{-1, 0}, {0, 0}});
        const Contour b = polyline({{0.003, 0}, {1, 0}});
        const Contour c = polyline({{0, 0.002}, {0, 1}});
        std::vector<Contour> inputs{a, b, c};
        std::vector<std::size_t> order{0, 1, 2};
        do {
            std::vector<Contour> shuffled;
            for (const std::size_t i : order)
                shuffled.push_back(inputs[i]);
            const JoinOutcome out = join(shuffled, 0.01);
            QCOMPARE(out.contours.size(), std::size_t{2});
            for (std::size_t k = 0; k < out.contours.size(); ++k) {
                if (out.sources[k].size() == 1)
                    QCOMPARE(order[out.sources[k][0]], std::size_t{1});
            }
        } while (std::next_permutation(order.begin(), order.end()));
    }

    void joinTiesGoLeft() {
        // b and c are exactly as far from a's end; the pair further left wins.
        const Contour a = polyline({{0, 1}, {0, 0}});
        const Contour b = polyline({{-0.002, 0}, {-1, 0}});
        const Contour c = polyline({{0.002, 0}, {1, 0}});
        std::vector<Contour> inputs{a, b, c};
        std::vector<std::size_t> order{0, 1, 2};
        do {
            std::vector<Contour> shuffled;
            for (const std::size_t i : order)
                shuffled.push_back(inputs[i]);
            const JoinOutcome out = join(shuffled, 0.01);
            QCOMPARE(out.contours.size(), std::size_t{2});
            for (std::size_t k = 0; k < out.contours.size(); ++k) {
                if (out.sources[k].size() == 1)
                    QCOMPARE(order[out.sources[k][0]], std::size_t{2});
            }
        } while (std::next_permutation(order.begin(), order.end()));
    }

    void joinClosesChains() {
        // Two half circles with a gap of 0.004 at (-5, 0).
        const Contour upper = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1.0).open();
        const Contour lower = *ContourBuilder({-5, -0.004}).arcTo({5, 0}, 1.0).open();
        const JoinOutcome out = join({upper, lower}, 0.01);
        QCOMPARE(out.contours.size(), std::size_t{1});
        const Contour& ring = out.contours[0];
        QVERIFY(ring.closed());
        QCOMPARE(ring.segments().size(), std::size_t{2});
        for (const Segment& s : ring.segments())
            QCOMPARE(s.kind(), Segment::Kind::Arc);
        QVERIFY(near(ring.segments()[0].end(), {-5, -0.002}));
        QVERIFY(std::abs(ring.signedArea() - 25.0 * pi) < 0.1);

        // One contour whose own ends are within the gap.
        const Contour almost = polyline({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0.004}});
        const JoinOutcome self = join({almost}, 0.01);
        QVERIFY(self.contours[0].closed());
        QCOMPARE(self.contours[0].segments().size(), std::size_t{4});
        QVERIFY(near(self.contours[0].start(), {0, 0.002}));
    }

    void joinKeepsCubicsCubic() {
        const Contour curve = *ContourBuilder({0, 0}).cubicTo({1, 2}, {2, 2}, {3, 0}).open();
        const Contour line = polyline({{3.004, 0}, {5, 0}});
        const JoinOutcome out = join({curve, line}, 0.01);
        const Segment& c = out.contours[0].segments()[0];
        QCOMPARE(c.kind(), Segment::Kind::Cubic);
        QVERIFY(near(c.end(), {3.002, 0}));
        // The end's control point moved with it, so the end direction is the same.
        QVERIFY(near(c.control2(), {2.002, 2}));
        QVERIFY(near(c.control1(), {1, 2}));
    }

    void joinBridgesWhenMovingWouldCollapse() {
        // b's end joins c first (gap 0); then a's end and b's start are 0.004
        // apart, and their midpoint is b's end, so moving b's start would make it a
        // point. A line bridges instead.
        const Contour a = polyline({{-1, 0}, {0, 0}});
        const Contour b = polyline({{0.004, 0}, {0.002, 0}});
        const Contour c = polyline({{0.002, 0}, {0.002, 1}});
        const JoinOutcome out = join({a, b, c}, 0.005);
        QCOMPARE(out.contours.size(), std::size_t{1});
        const auto& s = out.contours[0].segments();
        QCOMPARE(s.size(), std::size_t{4});
        QCOMPARE(s[1], Segment::line({0, 0}, {0.004, 0}));
        QCOMPARE(s[2], b.segments()[0]);
    }

    void closeWithinAndBeyondTheGap() {
        const Contour almost = polyline({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0.004}});
        const PathOutcome within = close(almost, 0.01);
        QCOMPARE(within.result, R::Done);
        QVERIFY(within.contours[0].closed());
        QCOMPARE(within.contours[0].segments().size(), std::size_t{4});
        QVERIFY(near(within.contours[0].start(), {0, 0.002}));

        const PathOutcome beyond = close(polyline({{0, 0}, {10, 0}, {10, 10}}), 0.01);
        QCOMPARE(beyond.contours[0].segments().size(), std::size_t{3});
        QVERIFY(near(beyond.contours[0].signedArea(), 50.0));
        QCOMPARE(close(square(), 0.01).result, R::Closed);

        // One arc short of a full circle by 0.001 rad, 0.005 at its ends: it is
        // halved, so that moving both its ends does not leave a point. Both halves
        // keep their bulge, so the gap spreads round the circle and the shape moves
        // by less than half of it.
        const double sweep = 2.0 * pi - 0.001;
        const Contour nearly =
            *ContourBuilder({5, 0}).arcTo(rotated(Vec2{5, 0}, sweep), std::tan(sweep / 4.0)).open();
        const PathOutcome ring = close(nearly, 0.01);
        QCOMPARE(ring.contours[0].segments().size(), std::size_t{2});
        QVERIFY(ring.contours[0].closed());
        for (const Segment& s : ring.contours[0].segments())
            for (int k = 0; k <= 64; ++k)
                QVERIFY(std::abs(length(s.pointAt(k / 64.0)) - 5.0) < 0.0025);
    }

    // A random polyline cut at random places and joined again gives back its shape;
    // reversed, every piece comes back reversed and in reverse order.
    void randomSplitAndJoin() {
        std::mt19937 random(11);
        std::uniform_real_distribution<double> coordinate(-10.0, 10.0);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        for (int round = 0; round < 200; ++round) {
            ContourBuilder build({coordinate(random), coordinate(random)});
            const int n = 2 + static_cast<int>(random() % 6);
            for (int i = 0; i < n; ++i) {
                const Vec2 p{coordinate(random), coordinate(random)};
                if (random() % 2)
                    build.lineTo(p);
                else
                    build.arcTo(p, unit(random) * 2.0 - 1.0);
            }
            const bool closed = random() % 2 == 0;
            const Contour contour = closed ? *build.close() : *build.open();
            const std::size_t count = contour.segments().size();
            std::vector<ContourPlace> places;
            for (int k = 0; k < 4; ++k)
                places.push_back({static_cast<std::size_t>(random()) % count, unit(random)});
            const PathOutcome pieces = split(contour, places);
            QCOMPARE(pieces.result, R::Done);
            double total = 0.0;
            for (const Contour& c : pieces.contours)
                total += c.length();
            QVERIFY(std::abs(total - contour.length()) < kSlack * 100.0);

            const JoinOutcome joined = join(pieces.contours, 0.0);
            QCOMPARE(joined.contours.size(), std::size_t{1});
            QCOMPARE(joined.contours[0].closed(), closed);
            QVERIFY(std::abs(joined.contours[0].length() - contour.length()) < kSlack * 100.0);
            if (closed)
                QVERIFY(std::abs(joined.contours[0].signedArea() - contour.signedArea()) <
                        kSlack * 1000.0);

            std::vector<ContourPlace> mirrored;
            for (const ContourPlace& p : places)
                mirrored.push_back({count - 1 - p.segment, 1.0 - p.t});
            const PathOutcome back = split(contour.reversed(), mirrored);
            QCOMPARE(back.contours.size(), pieces.contours.size());
            const std::size_t m = pieces.contours.size();
            for (std::size_t k = 0; k < m; ++k) {
                // A closed contour's pieces start at a different first place.
                const Contour& theirs =
                    closed ? back.contours[(2 * m - k - 2) % m] : back.contours[m - 1 - k];
                QVERIFY(near(theirs.start(), pieces.contours[k].end()));
                QVERIFY(near(theirs.end(), pieces.contours[k].start()));
                QVERIFY(std::abs(theirs.length() - pieces.contours[k].length()) < kSlack * 100.0);
            }
        }
    }

    // Trimming a reversed contour at the same point leaves the same pieces, reversed
    // and in reverse order; what is left and what was taken add up to the whole.
    void randomTrimBothWays() {
        std::mt19937 random(17);
        std::uniform_real_distribution<double> coordinate(-10.0, 10.0);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        int done = 0;
        for (int round = 0; round < 300; ++round) {
            const auto randomContour = [&](int n, bool closed) {
                ContourBuilder build({coordinate(random), coordinate(random)});
                for (int i = 0; i < n; ++i) {
                    const Vec2 p{coordinate(random), coordinate(random)};
                    if (random() % 2)
                        build.lineTo(p);
                    else
                        build.arcTo(p, unit(random) * 1.6 - 0.8);
                }
                return closed ? *build.close() : *build.open();
            };
            const bool closed = random() % 2 == 0;
            const Contour target = randomContour(2 + static_cast<int>(random() % 4), closed);
            const std::vector<Contour> cutters{randomContour(2, false), randomContour(1, false)};
            const Vec2 point{coordinate(random), coordinate(random)};
            const PathOutcome forward = trim(target, cutters, point);
            const PathOutcome backward = trim(target.reversed(), cutters, point);
            if (forward.result == R::AtIntersection || backward.result == R::AtIntersection)
                continue; // a point equally near two places can land differently
            const ContourPlace a = nearestPlace(target, point);
            const ContourPlace b = nearestPlace(target.reversed(), point);
            if (distance(target.segments()[a.segment].pointAt(a.t),
                         target.reversed().segments()[b.segment].pointAt(b.t)) > tol::kSamePoint)
                continue; // two places equally near: either may be taken
            QCOMPARE(forward.result, backward.result);
            if (forward.result != R::Done)
                continue;
            ++done;
            const std::size_t m = forward.contours.size();
            QCOMPARE(backward.contours.size(), m);
            for (std::size_t k = 0; k < m; ++k) {
                const Contour& theirs = backward.contours[m - 1 - k];
                QVERIFY(near(theirs.start(), forward.contours[k].end()));
                QVERIFY(near(theirs.end(), forward.contours[k].start()));
            }
            double left = 0.0;
            for (const Contour& c : forward.contours)
                left += c.length();
            QVERIFY(left < target.length());
        }
        QVERIFY(done > 100);
    }

    // Many pieces of one long chain, shuffled and some reversed, join into one.
    void manyPiecesJoinQuickly() {
        std::mt19937 random(3);
        std::vector<Contour> pieces;
        for (int i = 0; i < 5000; ++i) {
            const double x = i;
            const Contour piece = polyline({{x, 0.001 * (i % 2)}, {x + 0.999, 0.0}});
            pieces.push_back(random() % 2 ? piece.reversed() : piece);
        }
        std::shuffle(pieces.begin(), pieces.end(), random);
        const JoinOutcome out = join(pieces, 0.01);
        QCOMPARE(out.contours.size(), std::size_t{1});
        QCOMPARE(out.sources[0].size(), std::size_t{5000});
        QVERIFY(std::abs(std::min(out.contours[0].start().x, out.contours[0].end().x)) < 0.01);
        QVERIFY(std::abs(std::max(out.contours[0].start().x, out.contours[0].end().x) - 4999.999) <
                0.01);
    }
};

HOBEL_TEST_MAIN(TestPath)
#include "tst_path.moc"
