// SPDX-License-Identifier: EUPL-1.2
#include "geom/bspline.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <QTest>

#include <cmath>
#include <limits>
#include <numbers>
#include <random>

using namespace hobel::geom;

namespace {

constexpr std::size_t kPlenty = 100000;

bool near(Vec2 a, Vec2 b, double allowed = 1e-12) {
    return distance(a, b) <= allowed;
}

bool isCubic(const Segment& s, Vec2 start, Vec2 control1, Vec2 control2, Vec2 end) {
    return s.kind() == Segment::Kind::Cubic && near(s.start(), start) &&
           near(s.control1(), control1) && near(s.control2(), control2) && near(s.end(), end);
}

double awayFrom(const std::vector<Segment>& segments, Vec2 p) {
    double best = std::numeric_limits<double>::infinity();
    for (const Segment& s : segments)
        best = std::min(best, distance(p, s.pointAt(nearestParameter(s, p))));
    return best;
}

const double kHalfRoot = std::sqrt(0.5);

// The usual circle of nine points, radius 10 around 0.
BSpline circle() {
    const double w = kHalfRoot;
    return {
        2,
        {{10, 0}, {10, 10}, {0, 10}, {-10, 10}, {-10, 0}, {-10, -10}, {0, -10}, {10, -10}, {10, 0}},
        {1, w, 1, w, 1, w, 1, w, 1},
        {0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 4}};
}

} // namespace

class TestBSpline : public QObject {
    Q_OBJECT
private slots:
    void oneCubic() {
        const auto s = segmentsOf(
            {3, {{0, 0}, {1, 5}, {7, 6}, {9, 1}}, {}, {0, 0, 0, 0, 1, 1, 1, 1}}, kPlenty);
        QVERIFY(s && s->size() == 1);
        QVERIFY(isCubic(s->front(), {0, 0}, {1, 5}, {7, 6}, {9, 1}));
    }

    void quadratic() {
        const auto s = segmentsOf({2, {{0, 0}, {3, 6}, {6, 0}}, {}, {0, 0, 0, 2, 2, 2}}, kPlenty);
        QVERIFY(s && s->size() == 1);
        QVERIFY(isCubic(s->front(), {0, 0}, {2, 4}, {4, 4}, {6, 0}));
    }

    void degreeOne() {
        const auto s = segmentsOf({1, {{0, 0}, {3, 6}, {6, 0}}, {}, {0, 0, 1, 2, 2}}, kPlenty);
        QVERIFY(s && s->size() == 2);
        QCOMPARE((*s)[0], Segment::line({0, 0}, {3, 6}));
        QCOMPARE((*s)[1], Segment::line({3, 6}, {6, 0}));
    }

    // With evenly spaced knots the curve starts at (P0 + 4 P1 + P2) / 6, and its handles are
    // at the thirds between P1 and P2.
    void endsAwayFromThePoints() {
        const auto s = segmentsOf(
            {3, {{0, 0}, {6, 0}, {6, 6}, {0, 6}}, {}, {0, 1, 2, 3, 4, 5, 6, 7}}, kPlenty);
        QVERIFY(s && s->size() == 1);
        QVERIFY(isCubic(s->front(), {5, 1}, {6, 2}, {6, 4}, {5, 5}));
    }

    void twoPieces() {
        const Vec2 a{0, 0}, b{0, 4}, c{4, 8}, d{8, 4}, e{8, 0};
        const auto s = segmentsOf({3, {a, b, c, d, e}, {}, {0, 0, 0, 0, 1, 2, 2, 2, 2}}, kPlenty);
        QVERIFY(s && s->size() == 2);
        QVERIFY(isCubic((*s)[0], a, b, {2, 6}, {4, 6}));
        QVERIFY(isCubic((*s)[1], {4, 6}, {6, 6}, d, e));
        QCOMPARE((*s)[0].end(), (*s)[1].start());
    }

    // The first three points again at the end, with even knots: a closed curve.
    void periodic() {
        const std::vector<Vec2> corners{{0, 0}, {9, 0}, {9, 9}, {0, 9}};
        BSpline spline{3, corners, {}, {}};
        spline.points.insert(spline.points.end(), corners.begin(), corners.begin() + 3);
        for (int i = 0; i < 11; ++i)
            spline.knots.push_back(i * 0.1);
        const auto s = segmentsOf(spline, kPlenty);
        QVERIFY(s && s->size() == 4);
        QVERIFY(near(s->front().start(), {7.5, 1.5}));
        QVERIFY(near(s->back().end(), {7.5, 1.5}));
        for (std::size_t i = 1; i < s->size(); ++i)
            QCOMPARE((*s)[i].start(), (*s)[i - 1].end());
    }

    void circleBecomesArcs() {
        const auto s = segmentsOf(circle(), kPlenty);
        QVERIFY(s && s->size() == 4);
        for (const Segment& arc : *s) {
            QCOMPARE(arc.kind(), Segment::Kind::Arc);
            QVERIFY(near(arc.centre(), {0, 0}, 1e-9));
            QVERIFY(std::abs(arc.radius() - 10) < 1e-9);
            QVERIFY(std::abs(arc.sweep() - std::numbers::pi / 2) < 1e-9);
        }
        QVERIFY(near((*s)[1].end(), {-10, 0}));
    }

    void clockwiseArc() {
        const auto s = segmentsOf(
            {2, {{0, 10}, {10, 10}, {10, 0}}, {1, kHalfRoot, 1}, {0, 0, 0, 1, 1, 1}}, kPlenty);
        QVERIFY(s && s->size() == 1);
        QCOMPARE(s->front().kind(), Segment::Kind::Arc);
        QVERIFY(std::abs(s->front().sweep() + std::numbers::pi / 2) < 1e-9);
    }

    void ellipse() {
        BSpline spline = circle();
        for (Vec2& p : spline.points)
            p = {p.x * 30, p.y * 10};
        const auto s = segmentsOf(spline, kPlenty);
        QVERIFY(s && s->size() >= 4 && s->size() <= 64);
        for (int i = 0; i < 720; ++i) {
            const double angle = i * std::numbers::pi / 360;
            QVERIFY(awayFrom(*s, {300 * std::cos(angle), 100 * std::sin(angle)}) <= tol::kCurve);
        }
        // Also the other way round: every segment is on the ellipse.
        for (const Segment& segment : *s) {
            for (int i = 0; i <= 20; ++i) {
                const Vec2 p = segment.pointAt(i / 20.0);
                QVERIFY(std::abs(std::hypot(p.x / 300, p.y / 100) - 1) * 100 <= tol::kCurve);
            }
        }
    }

    void equalWeightsAreNone() {
        const auto s = segmentsOf(
            {3, {{0, 0}, {1, 5}, {7, 6}, {9, 1}}, {3, 3, 3, 3}, {0, 0, 0, 0, 1, 1, 1, 1}}, kPlenty);
        QVERIFY(s && s->size() == 1);
        QVERIFY(isCubic(s->front(), {0, 0}, {1, 5}, {7, 6}, {9, 1}));
    }

    // Nearer to a quarter of a circle than anyone sees, but not one: arcs in its place would
    // meet at corners.
    void nearlyAnArc() {
        const double k = 4.0 / 3.0 * std::tan(std::numbers::pi / 8);
        // The same curve with a degree of 4.
        const std::vector<Vec2> points{
            {1, 0}, {1, 0.75 * k}, {(1 + k) / 2, (1 + k) / 2}, {0.75 * k, 1}, {0, 1}};
        const std::vector<double> knots{0, 0, 0, 0, 0, 1, 1, 1, 1, 1};
        for (const std::vector<double>& weights :
             {std::vector<double>{}, std::vector<double>(5, 2.0)}) {
            const auto s = segmentsOf({4, points, weights, knots}, kPlenty);
            QVERIFY(s && s->size() == 1);
            QVERIFY(isCubic(s->front(), {1, 0}, {1, k}, {k, 1}, {0, 1}));
        }
    }

    // One piece begins with exactly the last digits the one before it ended with.
    void piecesMeet() {
        std::mt19937 random(7);
        std::uniform_real_distribution<double> in(-100, 100);
        for (int round = 0; round < 200; ++round) {
            BSpline spline{3, {}, {}, {0, 0, 0, 0}};
            for (int i = 0; i < 12; ++i)
                spline.points.push_back({in(random), in(random)});
            for (int i = 1; i <= 8; ++i)
                spline.knots.push_back(i + in(random) / 300);
            spline.knots.insert(spline.knots.end(), 4, 9.0);
            const auto s = segmentsOf(spline, kPlenty);
            QVERIFY(s && s->size() == 9);
            for (std::size_t i = 1; i < s->size(); ++i)
                QVERIFY((*s)[i].start() == (*s)[i - 1].end());
        }
    }

    void degreeFive() {
        const std::vector<Vec2> points{{0, 0}, {10, 80}, {40, -60}, {70, 90}, {90, -30}, {100, 20}};
        const auto s = segmentsOf({5, points, {}, {0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1}}, kPlenty);
        QVERIFY(s && s->size() > 1);
        const std::vector<double> binomials{1, 5, 10, 10, 5, 1};
        for (int i = 0; i <= 500; ++i) {
            const double t = i / 500.0;
            Vec2 p;
            for (std::size_t k = 0; k < 6; ++k)
                p = p + points[k] * (binomials[k] * std::pow(t, static_cast<double>(k)) *
                                     std::pow(1 - t, static_cast<double>(5 - k)));
            QVERIFY(awayFrom(*s, p) <= tol::kCurve);
        }
    }

    void straight() {
        const auto s = segmentsOf(
            {3, {{0, 0}, {1, 1}, {5, 5}, {9, 9}}, {}, {0, 0, 0, 0, 1, 1, 1, 1}}, kPlenty);
        QVERIFY(s && s->size() == 1);
        QCOMPARE(s->front(), Segment::line({0, 0}, {9, 9}));
        // Handles beyond the ends make the curve run past them and back.
        const auto past = segmentsOf(
            {3, {{0, 0}, {-9, 0}, {18, 0}, {9, 0}}, {}, {0, 0, 0, 0, 1, 1, 1, 1}}, kPlenty);
        QVERIFY(past && past->size() == 1);
        QCOMPARE(past->front().kind(), Segment::Kind::Cubic);
    }

    void gap() {
        // Four equal knots inside a cubic: two curves that need not touch.
        const std::vector<double> knots{0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2};
        std::vector<Vec2> points{{0, 0}, {1, 2}, {2, 2}, {3, 0}, {5, 0}, {6, 2}, {7, 2}, {8, 0}};
        QVERIFY(!segmentsOf({3, points, {}, knots}, kPlenty));
        points[4] = {3, 0};
        const auto s = segmentsOf({3, points, {}, knots}, kPlenty);
        QVERIFY(s && s->size() == 2);
    }

    void unsound() {
        const BSpline good{
            3, {{0, 0}, {1, 5}, {7, 6}, {9, 1}}, {1, 2, 2, 1}, {0, 0, 0, 0, 1, 1, 1, 1}};
        QVERIFY(segmentsOf(good, kPlenty));
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const auto refuses = [&](auto&& change) {
            BSpline bad = good;
            change(bad);
            return !segmentsOf(bad, kPlenty).has_value();
        };
        QVERIFY(refuses([](BSpline& s) { s.degree = 0; }));
        QVERIFY(refuses([](BSpline& s) { s.degree = -1; }));
        QVERIFY(refuses([](BSpline& s) { s.degree = 4; }));
        QVERIFY(refuses([](BSpline& s) { s.degree = std::numeric_limits<int>::max(); }));
        QVERIFY(refuses([](BSpline& s) { s.points.pop_back(); }));
        QVERIFY(refuses([](BSpline& s) {
            s = {26, std::vector<Vec2>(27, Vec2{1, 1}), {}, std::vector<double>(27, 0.0)};
            s.points.back() = {2, 3};
            s.knots.insert(s.knots.end(), 27, 1.0);
        }));
        QVERIFY(refuses([](BSpline& s) { s.points.clear(); }));
        QVERIFY(refuses([](BSpline& s) { s.weights.pop_back(); }));
        QVERIFY(refuses([](BSpline& s) { s.weights[1] = 0; }));
        QVERIFY(refuses([](BSpline& s) { s.weights[1] = -1; }));
        QVERIFY(refuses([](BSpline& s) { s.knots.pop_back(); }));
        QVERIFY(refuses([](BSpline& s) { s.knots[2] = 2; }));
        QVERIFY(refuses([](BSpline& s) { s.knots.assign(8, 1.0); }));
        QVERIFY(refuses([&](BSpline& s) { s.points[1].y = nan; }));
        QVERIFY(refuses([&](BSpline& s) { s.weights[1] = nan; }));
        QVERIFY(refuses([&](BSpline& s) { s.knots[3] = nan; }));
    }

    void mostSegments() {
        QVERIFY(segmentsOf(circle(), 4));
        QVERIFY(!segmentsOf(circle(), 3));
        const BSpline cubics{
            3, {{0, 0}, {1, 2}, {2, 2}, {3, 0}, {5, 0}}, {}, {0, 0, 0, 0, 1, 2, 2, 2, 2}};
        QVERIFY(segmentsOf(cubics, 2));
        QVERIFY(!segmentsOf(cubics, 1));
    }

    // The slopes of a cubic that is given at some places are those of the cubic itself.
    void slopesOfACubic() {
        const auto f = [](double t) { return ((0.5 * t - 2.0) * t + 3.0) * t - 7.0; };
        const auto slope = [](double t) { return (1.5 * t - 4.0) * t + 3.0; };
        const std::vector<double> at{-1.0, 0.0, 0.25, 3.0, 3.5, 10.0};
        std::vector<double> values, steps;
        for (std::size_t i = 0; i < at.size(); ++i) {
            values.push_back(f(at[i]));
            if (i > 0)
                steps.push_back(at[i] - at[i - 1]);
        }
        const auto slopes = slopesThrough(values, steps, slope(at.front()), slope(at.back()));
        QCOMPARE(slopes.size(), at.size());
        for (std::size_t i = 0; i < at.size(); ++i)
            QVERIFY(std::abs(slopes[i] - slope(at[i])) < 1e-9);
    }

    // Checked by what the curve has to be: no jump in the second derivative anywhere.
    void slopesBendEvenly() {
        const std::vector<double> values{3, -1, 4, 1, 5, 9, 2};
        const std::vector<double> steps{1, 0.01, 200, 3, 1e6, 2, 0.5};
        const std::size_t n = values.size();
        // The second derivatives of piece i at its start and at its end.
        const auto bends = [&](const std::vector<double>& m, std::size_t i) {
            const double h = steps[i], a = m[i], b = m[(i + 1) % n];
            const double s = (values[(i + 1) % n] - values[i]) / h;
            return std::pair{(6 * s - 4 * a - 2 * b) / h, (2 * a + 4 * b - 6 * s) / h};
        };
        const auto same = [](double a, double b) {
            return std::abs(a - b) <= 1e-9 * (1.0 + std::abs(a) + std::abs(b));
        };
        for (std::size_t count = 2; count <= n; ++count) {
            const auto m = slopesThrough({values.begin(), values.begin() + long(count)}, steps,
                                         std::nullopt, std::nullopt);
            QVERIFY(same(bends(m, 0).first, 0.0));
            QVERIFY(same(bends(m, count - 2).second, 0.0));
            for (std::size_t i = 1; i + 1 < count; ++i)
                QVERIFY(same(bends(m, i - 1).second, bends(m, i).first));
        }
        const auto around = slopesAround(values, steps);
        for (std::size_t i = 0; i < n; ++i)
            QVERIFY(same(bends(around, (i + n - 1) % n).second, bends(around, i).first));
        QCOMPARE(slopesAround({1, 1}, {2, 3}), (std::vector<double>{0, 0}));
        QCOMPARE(slopesAround({1}, {2}), std::vector<double>{0});
        QVERIFY(slopesThrough({}, {}, {}, {}).empty());
    }

    void otherEnds() {
        const Segment line = Segment::line({0, 0}, {5, 0}).withEnds({0, 1}, {5, 2});
        QCOMPARE(line, Segment::line({0, 1}, {5, 2}));
        const Segment arc = Segment::arc({0, 0}, {5, 0}, 0.5).withEnds({0, 1}, {5, 2});
        QCOMPARE(arc, Segment::arc({0, 1}, {5, 2}, 0.5));
        const Segment cubic =
            Segment::cubic({0, 0}, {1, 1}, {4, 1}, {5, 0}).withEnds({0, 1}, {5, 2});
        QCOMPARE(cubic, Segment::cubic({0, 1}, {1, 2}, {4, 3}, {5, 2}));
    }
};

HOBEL_TEST_MAIN(TestBSpline)
#include "tst_bspline.moc"
