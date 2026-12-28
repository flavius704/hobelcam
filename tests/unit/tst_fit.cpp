// SPDX-License-Identifier: EUPL-1.2
#include "geom/fit.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;
using Kind = Segment::Kind;

namespace {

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

// Points on the circle about `centre` from angle `from` to `to`, `steps` lines.
std::vector<Vec2> onCircle(Vec2 centre, double radius, double from, double to, int steps) {
    std::vector<Vec2> points;
    for (int i = 0; i <= steps; ++i) {
        const double a = from + (to - from) * i / steps;
        points.push_back(centre + Vec2{radius * std::cos(a), radius * std::sin(a)});
    }
    return points;
}

Contour through(const std::vector<Vec2>& points, bool closed) {
    ContourBuilder build(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        build.lineTo(points[i]);
    return closed ? *build.close() : *build.open();
}

// Cubics are also sampled, so that this check does not rest on nearestParameter() alone.
double distanceTo(const Contour& contour, Vec2 p) {
    double best = std::numeric_limits<double>::infinity();
    for (const Segment& s : contour.segments()) {
        const Bounds box = s.bounds();
        const Vec2 outside{std::max({box.min.x - p.x, 0.0, p.x - box.max.x}),
                           std::max({box.min.y - p.y, 0.0, p.y - box.max.y})};
        if (length(outside) >= best)
            continue;
        best = std::min(best, distance(p, s.pointAt(nearestParameter(s, p))));
        if (s.kind() == Kind::Cubic)
            for (int k = 0; k <= 64; ++k)
                best = std::min(best, distance(p, s.pointAt(k / 64.0)));
    }
    return best;
}

// The largest distance from a point of either contour to the other, measured at
// `samples` points of every segment.
double apart(const Contour& a, const Contour& b, int samples = 200) {
    double worst = 0.0;
    for (const auto& [from, to] : {std::pair{&a, &b}, std::pair{&b, &a}})
        for (const Segment& s : from->segments())
            for (int k = 0; k <= samples; ++k)
                worst =
                    std::max(worst, distanceTo(*to, s.pointAt(static_cast<double>(k) / samples)));
    return worst;
}

int count(const Contour& c, Kind kind) {
    return static_cast<int>(std::count_if(c.segments().begin(), c.segments().end(),
                                          [&](const Segment& s) { return s.kind() == kind; }));
}

bool near(Vec2 a, Vec2 b, double within = tol::kSamePoint) {
    return distance(a, b) < within;
}

// Neighbouring segments leave and arrive in the same direction.
bool smooth(const Contour& c) {
    const auto& s = c.segments();
    for (std::size_t i = 0; i + 1 < s.size(); ++i)
        if (distance(s[i].endDirection(), s[i + 1].startDirection()) > 1e-9)
            return false;
    return true;
}

} // namespace

class TestFit : public QObject {
    Q_OBJECT

private slots:
    // Strokes that grow: the farthest vertex is the last but one in every step.
    void simplifyLongHatches() {
        for (const double grows : {0.0, 0.001}) {
            std::vector<Vec2> points;
            for (int i = 0; i < 100000; ++i)
                points.push_back({i * 0.1, i % 2 ? 20.0 + i * grows : 0.0});
            const Contour hatch = through(points, false);
            const hobel::test::WorkTimer timer;
            QCOMPARE(simplify(hatch, 1e-3), hatch);
            QVERIFY2(timer.elapsed() < 10000, QByteArray::number(timer.elapsed()));
        }
    }

    void simplifyStraightNoise() {
        const Contour noisy = polyline({{0, 0}, {1, 0.0004}, {2, -0.0003}, {3, 0.0002}, {4, 0}});
        QCOMPARE(simplify(noisy, 1e-3), polyline({{0, 0}, {4, 0}}));
        // Every deviation is above 1e-4, so every vertex stays.
        QCOMPARE(simplify(noisy, 1e-4), noisy);
        // Not finite or too small counts as kSamePoint.
        const Contour fine = polyline({{0, 0}, {1, 1e-7}, {2, 0}});
        QCOMPARE(simplify(fine, NAN), polyline({{0, 0}, {2, 0}}));
        QCOMPARE(simplify(fine, -1.0), polyline({{0, 0}, {2, 0}}));
        QCOMPARE(simplify(polyline({{0, 0}, {1, 1e-5}, {2, 0}}), 0.0).segments().size(),
                 std::size_t{2});
    }

    void simplifyKeepsCorners() {
        const Contour bent = polyline({{0, 0}, {5, 0.0005}, {10, 0}, {10, 5}, {10, 10}});
        QCOMPARE(simplify(bent, 1e-3), polyline({{0, 0}, {10, 0}, {10, 10}}));
    }

    void simplifyLeavesCurves() {
        const Contour mixed = *ContourBuilder({0, 0})
                                   .lineTo({1, 0.0001})
                                   .lineTo({2, 0})
                                   .arcTo({4, 0}, 0.5)
                                   .lineTo({5, 0.0001})
                                   .lineTo({6, 0})
                                   .cubicTo({7, 1}, {8, 1}, {9, 0})
                                   .lineTo({10, 0.0001})
                                   .lineTo({11, 0})
                                   .open();
        const Contour expected = *ContourBuilder({0, 0})
                                      .lineTo({2, 0})
                                      .arcTo({4, 0}, 0.5)
                                      .lineTo({6, 0})
                                      .cubicTo({7, 1}, {8, 1}, {9, 0})
                                      .lineTo({11, 0})
                                      .open();
        QCOMPARE(simplify(mixed, 1e-3), expected);
    }

    void simplifyClosed() {
        const Contour square =
            polygon({{0, 0}, {5, 0}, {10, 0}, {10, 5}, {10, 10}, {5, 10}, {0, 10}, {0, 5}});
        QCOMPARE(simplify(square, 1e-3), polygon({{0, 0}, {10, 0}, {10, 10}, {0, 10}}));
        // A sliver within the tolerance of one line keeps three vertices.
        const Contour sliver = polygon({{0, 0}, {10, 0}, {5, 0.0005}});
        QCOMPARE(simplify(sliver, 1e-3), sliver);
        // The start stays even where it lies on a straight edge.
        const Contour shifted = polygon({{5, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0}});
        QCOMPARE(simplify(shifted, 1e-3), shifted);
    }

    void simplifyALoopBackToItsStart() {
        // An open run that comes back to where it started keeps a vertex, so no
        // line of no length is made.
        const Contour loop = polyline({{0, 0}, {0.0004, 0}, {0.0004, 0.0004}, {0, 0}});
        const Contour out = simplify(loop, 1e-3);
        QCOMPARE(out.segments().size(), std::size_t{2});
        QCOMPARE(out.segments()[0].end(), (Vec2{0.0004, 0.0004}));
    }

    void fitAFlattenedArc() {
        const Contour flat = through(onCircle({3, 4}, 10, 0, pi / 2, 20), false);
        const Contour out = fitArcs(flat, 0.01);
        QCOMPARE(out.segments().size(), std::size_t{1});
        const Segment& arc = out.segments().front();
        QCOMPARE(arc.kind(), Kind::Arc);
        QCOMPARE(arc.start(), flat.start());
        QCOMPARE(arc.end(), flat.end());
        QVERIFY(near(arc.centre(), {3, 4}, 1e-9));
        QVERIFY(std::abs(arc.sweep() - pi / 2) < 1e-12);
        QVERIFY(apart(out, flat) <= 0.01);
        // At a tighter tolerance than the lines' own sagitta it cannot be an arc.
        QCOMPARE(fitArcs(flat, 0.005), flat);
        // Clockwise.
        const Contour back = fitArcs(flat.reversed(), 0.01);
        QCOMPARE(back.segments().size(), std::size_t{1});
        QVERIFY(std::abs(back.segments().front().sweep() + pi / 2) < 1e-12);
    }

    void fitAFlattenedCircle() {
        std::vector<Vec2> points = onCircle({0, 0}, 10, 0, 2 * pi, 72);
        points.pop_back();
        const Contour flat = through(points, true);
        const Contour out = fitArcs(flat, 0.01);
        QVERIFY(out.closed());
        QCOMPARE(count(out, Kind::Arc), static_cast<int>(out.segments().size()));
        // A half turn at most each; the one exactly opposite the start may fall
        // either side of a half turn by rounding.
        QVERIFY(out.segments().size() == 2 || out.segments().size() == 3);
        for (const Segment& s : out.segments())
            QVERIFY(std::abs(s.sweep()) <= pi + 1e-12);
        QCOMPARE(out.start(), (Vec2{10, 0}));
        QVERIFY(apart(out, flat) <= 0.01);
    }

    void fitKeepsCornersAndJoinsStraightRuns() {
        const Contour corner = polyline({{0, 0}, {10, 0}, {10, 10}});
        QCOMPARE(fitArcs(corner, 0.01), corner);
        const Contour straight = polyline({{0, 0}, {1, 0}, {2, 0}, {3, 0.0001}, {4, 0}, {4, 3}});
        QCOMPARE(fitArcs(straight, 1e-3), polyline({{0, 0}, {4, 0}, {4, 3}}));
        // A straight run then an arc run: each becomes one segment.
        std::vector<Vec2> points{{-10, 0}, {-5, 0}};
        for (const Vec2 p : onCircle({0, 10}, 10, -pi / 2, 0, 30))
            points.push_back(p);
        const Contour mixed = through(points, false);
        const Contour out = fitArcs(mixed, 0.01);
        QCOMPARE(out.segments().size(), std::size_t{2});
        QCOMPARE(out.segments()[0].kind(), Kind::Line);
        QVERIFY(near(out.segments()[0].end(), {0, 0}, 1e-12));
        QCOMPARE(out.segments()[1].kind(), Kind::Arc);
        QVERIFY(near(out.segments()[1].centre(), {0, 10}, 1e-9));
    }

    void fitOnlyRunsThatTurnOneWay() {
        // The run steps back half a degree before going on round: an arc from
        // its start would leave out that step, 0.087 from it.
        std::vector<Vec2> points{{10, 0}};
        for (int i = -1; i <= 60; ++i)
            points.push_back(Vec2{10 * std::cos(i * pi / 360), 10 * std::sin(i * pi / 360)});
        points.erase(points.begin() + 2); // the second 0 degrees
        const Contour back = through(points, false);
        const Contour out = fitArcs(back, 0.01);
        QVERIFY(apart(out, back) <= 0.01);
        QCOMPARE(out.segments().size(), std::size_t{2});
        QCOMPARE(out.segments()[0].kind(), Kind::Line);
        QCOMPARE(out.segments()[1].kind(), Kind::Arc);
    }

    void fitLeavesAVertexOffTheCircle() {
        std::vector<Vec2> points = onCircle({0, 0}, 10, 0, pi / 2, 40);
        points[25] = points[25] * 1.002; // 0.02 outside
        const Contour bumped = through(points, false);
        const Contour out = fitArcs(bumped, 0.01);
        QVERIFY(out.segments().size() > 1);
        QVERIFY(apart(out, bumped) <= 0.01);
    }

    void fitPrefersALineToAnArc() {
        // An arc of radius 6667 fits these as well as the line does.
        const Contour noisy = polyline({{0, 0}, {1, 0.0004}, {2, -0.0003}, {3, 0.0002}, {4, 0}});
        QCOMPARE(fitArcs(noisy, 1e-3), polyline({{0, 0}, {4, 0}}));
    }

    void fitMakesNoLineOfNoLength() {
        const Contour tiny = polygon({{0, 0}, {0.0005, 0}, {0.0002, 0.0004}});
        const Contour out = fitArcs(tiny, 1e-3);
        QVERIFY(out.closed());
        QCOMPARE(out.segments().size(), std::size_t{2});
        for (const Segment& s : out.segments())
            QVERIFY(distance(s.start(), s.end()) > tol::kSamePoint);
    }

    void fitKeepsArcs() {
        const Contour arcs = *ContourBuilder({0, 0}).arcTo({4, 0}, 0.3).arcTo({8, 0}, -0.7).open();
        QCOMPARE(fitArcs(arcs, 0.01), arcs);
    }

    void fitACubicQuarterCircle() {
        // The usual cubic for a quarter circle, off by 2.7e-4 of the radius.
        const double k = 0.5522847498;
        const Contour cubic =
            *ContourBuilder({10, 0}).cubicTo({10, 10 * k}, {10 * k, 10}, {0, 10}).open();
        const Contour out = fitArcs(cubic, 1e-3);
        QCOMPARE(count(out, Kind::Cubic), 0);
        QCOMPARE(out.start(), cubic.start());
        QCOMPARE(out.end(), cubic.end());
        QVERIFY(smooth(out));
        QVERIFY(near(out.segments().front().startDirection(), {0, 1}, 1e-9));
        QVERIFY(near(out.segments().back().endDirection(), {-1, 0}, 1e-9));
        QVERIFY(apart(out, cubic) <= 1e-3 * 1.05);
        // The pair for the whole cubic is symmetric about y = x, its joint on it.
        const Contour loose = fitArcs(cubic, 0.01);
        QCOMPARE(loose.segments().size(), std::size_t{2});
        const Vec2 joint = loose.segments()[0].end();
        QVERIFY(std::abs(joint.x - joint.y) < 1e-9);
        QVERIFY(std::abs(loose.segments()[0].radius() - loose.segments()[1].radius()) < 1e-9);
    }

    void fitAnSCubic() {
        const Contour s = *ContourBuilder({0, 0}).cubicTo({5, 10}, {5, -10}, {10, 0}).open();
        const Contour out = fitArcs(s, 1e-3);
        QCOMPARE(count(out, Kind::Cubic), 0);
        QVERIFY(smooth(out));
        QVERIFY(out.segments().size() >= 4);
        QVERIFY(apart(out, s) <= 1e-3 * 1.05);
        // It is cut at its inflection, (5, 0) at t = 1/2, so a joint lies there.
        bool cut = false;
        for (const Segment& seg : out.segments())
            cut = cut || near(seg.end(), {5, 0}, 1e-9);
        QVERIFY(cut);
    }

    void fitCutsAtTheInflection() {
        // The curvature changes sign where 3t² + 7t - 4 = 0.
        const Contour s = *ContourBuilder({0, 0}).cubicTo({3, 10}, {5, -10}, {10, 0}).open();
        const Contour out = fitArcs(s, 1e-3);
        QVERIFY(smooth(out));
        QVERIFY(apart(out, s) <= 1e-3 * 1.05);
        const Vec2 inflection = s.segments().front().pointAt((std::sqrt(97.0) - 7.0) / 6.0);
        bool cut = false;
        for (const Segment& seg : out.segments())
            cut = cut || near(seg.end(), inflection, 1e-9);
        QVERIFY(cut);
    }

    void fitNoArcOverAHalfTurn() {
        // It turns about 233 degrees clockwise.
        const Contour u = *ContourBuilder({0, 0}).cubicTo({-5, 10}, {15, 10}, {10, 0}).open();
        for (const double tolerance : {1e-3, 0.01, 0.1, 1.0}) {
            const Contour out = fitArcs(u, tolerance);
            QVERIFY(smooth(out));
            QVERIFY(apart(out, u) <= tolerance * 1.05);
            for (const Segment& s : out.segments())
                QVERIFY(std::abs(s.sweep()) <= pi);
        }
    }

    void fitALoopedCubic() {
        const Contour loop = *ContourBuilder({0, 0}).cubicTo({15, 10}, {-5, 10}, {10, 0}).open();
        for (const double tolerance : {1e-3, 0.01, 0.1, 1.0}) {
            const Contour out = fitArcs(loop, tolerance);
            QVERIFY(smooth(out));
            QVERIFY(apart(out, loop) <= tolerance * 1.05);
        }
    }

    void fitALopsidedTurn() {
        const Contour hook = *ContourBuilder({0, 0}).cubicTo({-8, 8}, {4, 12}, {12, 12}).open();
        const Contour back = *ContourBuilder({12, 12}).cubicTo({4, 12}, {-8, 8}, {0, 0}).open();
        for (const double tolerance : {1e-3, 0.01, 0.1, 1.0}) {
            for (const Contour& c : {hook, back}) {
                const Contour out = fitArcs(c, tolerance);
                QVERIFY(smooth(out));
                QVERIFY(apart(out, c) <= tolerance * 1.05);
                for (const Segment& s : out.segments())
                    QVERIFY(std::abs(s.sweep()) <= pi);
            }
        }
    }

    void fitCubicsWithControlsOnTheirEnds() {
        const Contour corner = *ContourBuilder({0, 0}).cubicTo({0, 0}, {10, 0}, {10, 10}).open();
        const Contour out = fitArcs(corner, 1e-3);
        QCOMPARE(count(out, Kind::Cubic), 0);
        QVERIFY(near(out.segments().front().startDirection(), {1, 0}, 1e-9));
        QVERIFY(apart(out, corner) <= 1e-3 * 1.05);
        // A straight cubic gives lines.
        const Contour line = *ContourBuilder({0, 0}).cubicTo({0, 0}, {10, 10}, {10, 10}).open();
        const Contour flat = fitArcs(line, 1e-3);
        QCOMPARE(count(flat, Kind::Line), static_cast<int>(flat.segments().size()));
        QVERIFY(apart(flat, line) <= 1e-9);
    }

    void fitAClosedCubicCircle() {
        const double k = 0.5522847498 * 5;
        const Contour circle = *ContourBuilder({5, 0})
                                    .cubicTo({5, k}, {k, 5}, {0, 5})
                                    .cubicTo({-k, 5}, {-5, k}, {-5, 0})
                                    .cubicTo({-5, -k}, {-k, -5}, {0, -5})
                                    .cubicTo({k, -5}, {5, -k}, {5, 0})
                                    .close();
        const Contour out = fitArcs(circle, 1e-3);
        QVERIFY(out.closed());
        QCOMPARE(count(out, Kind::Arc), static_cast<int>(out.segments().size()));
        QVERIFY(apart(out, circle) <= 1e-3 * 1.05);
        QVERIFY(std::abs(out.signedArea() - circle.signedArea()) < 1e-3 * circle.length());
    }

    // Random contours of all kinds, some with runs of short lines along circles.
    void randomContours() {
        std::mt19937 random(23);
        std::uniform_real_distribution<double> coordinate(-20.0, 20.0);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        double worstSimplify = 0.0;
        double worstFit = 0.0;
        int arcsFromLines = 0;
        for (int round = 0; round < 100; ++round) {
            const double tolerance = std::pow(10.0, -1.0 - 2.0 * unit(random));
            ContourBuilder build({coordinate(random), coordinate(random)});
            const int pieces = 1 + static_cast<int>(random() % 5);
            for (int i = 0; i < pieces; ++i) {
                const Vec2 p{coordinate(random), coordinate(random)};
                switch (random() % 4) {
                case 0:
                    build.lineTo(p);
                    break;
                case 1:
                    build.arcTo(p, unit(random) * 1.6 - 0.8);
                    break;
                case 2:
                    build.cubicTo({coordinate(random), coordinate(random)},
                                  {coordinate(random), coordinate(random)}, p);
                    break;
                default: {
                    // A flattened arc with a little noise on its vertices.
                    const Vec2 centre{coordinate(random), coordinate(random)};
                    const double radius = 1.0 + 10.0 * unit(random);
                    const double from = 2 * pi * unit(random);
                    const double sweep = (unit(random) * 2.0 - 1.0) * pi;
                    const int steps = 10 + static_cast<int>(random() % 50);
                    for (Vec2 q : onCircle(centre, radius, from, from + sweep, steps))
                        build.lineTo(q + Vec2{unit(random) - 0.5, unit(random) - 0.5} *
                                             (tolerance * 0.2));
                }
                }
            }
            const bool closed = random() % 2 == 0;
            const std::optional<Contour> made = closed ? build.close() : build.open();
            if (!made)
                continue;
            const Contour& input = *made;

            const Contour simple = simplify(input, tolerance);
            QCOMPARE(simple.closed(), input.closed());
            QCOMPARE(simple.start(), input.start());
            QCOMPARE(simple.end(), input.end());
            QVERIFY(simple.segments().size() <= input.segments().size());
            worstSimplify = std::max(worstSimplify, apart(simple, input, 24) / tolerance);

            const Contour fitted = fitArcs(input, tolerance);
            QCOMPARE(fitted.closed(), input.closed());
            QCOMPARE(fitted.start(), input.start());
            QCOMPARE(fitted.end(), input.end());
            QCOMPARE(count(fitted, Kind::Cubic), 0);
            for (const Segment& s : fitted.segments())
                if (s.kind() == Kind::Arc)
                    QVERIFY(std::abs(s.sweep()) <= pi + 1e-12 ||
                            std::find(input.segments().begin(), input.segments().end(), s) !=
                                input.segments().end());
            worstFit = std::max(worstFit, apart(fitted, input, 24) / tolerance);
            arcsFromLines += count(fitted, Kind::Arc) - count(input, Kind::Arc);
        }
        qInfo("worst distance over tolerance: simplify %.6f, fit arcs %.6f", worstSimplify,
              worstFit);
        QVERIFY(worstSimplify <= 1.0 + 1e-9);
        QVERIFY(worstFit <= 1.05);
        QVERIFY(arcsFromLines > 50);
    }
};

HOBEL_TEST_MAIN(TestFit)
#include "tst_fit.moc"
