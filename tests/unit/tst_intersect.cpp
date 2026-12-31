// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/polynomial.h"
#include "geom/tolerance.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <algorithm>
#include <array>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

struct Random {
    std::mt19937_64 engine{20261221};
    double between(double low, double high) {
        return low + (high - low) * (static_cast<double>(engine() >> 11) * 0x1p-53);
    }
    Vec2 point(double size) { return {between(-size, size), between(-size, size)}; }
    Segment segment(Segment::Kind kind, double size) {
        // One after the other: as arguments each compiler would take them in its own order.
        const double bulge = kind == Segment::Kind::Arc ? between(-3, 3) : 0.0;
        const Vec2 end = point(size);
        const Vec2 arriving = kind == Segment::Kind::Cubic ? point(size) : end;
        const Vec2 leaving = kind == Segment::Kind::Cubic ? point(size) : end;
        const Vec2 start = point(size);
        switch (kind) {
        case Segment::Kind::Line:
            return Segment::line(start, end);
        case Segment::Kind::Arc:
            return Segment::arc(start, end, bulge);
        case Segment::Kind::Cubic:
            break;
        }
        return Segment::cubic(start, leaving, arriving, end);
    }
};

constexpr Segment::Kind kKinds[] = {Segment::Kind::Line, Segment::Kind::Arc, Segment::Kind::Cubic};

// Half a circle, counter-clockwise from angle `from`.
Segment halfCircle(Vec2 centre, double radius, double from) {
    const Vec2 r = rotated({radius, 0}, from);
    return Segment::arc(centre + r, centre - r, 1.0);
}

double gap(const Segment& s, Vec2 p) {
    return distance(p, s.pointAt(nearestParameter(s, p)));
}

// Crossings found by brute force: both segments as many short lines.
struct Slow {
    int crossings = 0;
    double smallestTurn = 1.0; // sine of the angle
    bool nearEnd = false;
};
Slow slowSearch(const Segment& a, const Segment& b) {
    constexpr int kCount = 1500;
    std::vector<Vec2> pa, pb;
    for (int i = 0; i <= kCount; ++i) {
        pa.push_back(a.pointAt(double(i) / kCount));
        pb.push_back(b.pointAt(double(i) / kCount));
    }
    Slow result;
    const auto compare = [&](std::size_t i, std::size_t j) {
        const Vec2 u = pa[i + 1] - pa[i];
        const Vec2 v = pb[j + 1] - pb[j];
        const Vec2 w = pb[j] - pa[i];
        const double turn = cross(u, v);
        const double s = cross(w, v), t = cross(w, u);
        const double low = std::min(turn, 0.0), high = std::max(turn, 0.0);
        if (turn == 0 || s < low || s >= high || t < low || t >= high)
            return;
        ++result.crossings;
        result.smallestTurn =
            std::min(result.smallestTurn, std::abs(turn) / (length(u) * length(v)));
    };
    // Blocks of lines whose boxes are apart cannot cross. This only saves time.
    constexpr std::size_t kBlock = 30;
    const auto boxes = [](const std::vector<Vec2>& points) {
        std::vector<Bounds> all;
        for (std::size_t i = 0; i < kCount; i += kBlock) {
            Bounds box;
            for (std::size_t k = i; k <= i + kBlock; ++k)
                box.include(points[k]);
            all.push_back(box);
        }
        return all;
    };
    const auto boxesA = boxes(pa), boxesB = boxes(pb);
    for (std::size_t i = 0; i < kCount; ++i) {
        for (std::size_t block = 0; block < boxesB.size(); ++block) {
            const Bounds& x = boxesA[i / kBlock];
            const Bounds& y = boxesB[block];
            if (x.max.x < y.min.x || y.max.x < x.min.x || x.max.y < y.min.y || y.max.y < x.min.y)
                continue;
            for (std::size_t j = block * kBlock; j < (block + 1) * kBlock; ++j)
                compare(i, j);
        }
    }
    for (Vec2 end : {a.start(), a.end()})
        result.nearEnd = result.nearEnd || gap(b, end) < 0.05;
    for (Vec2 end : {b.start(), b.end()})
        result.nearEnd = result.nearEnd || gap(a, end) < 0.05;
    return result;
}

} // namespace

class TestIntersect : public QObject {
    Q_OBJECT
private slots:
    void nearestOnEachKind();
    void nearestAgainstSampling();
    void nearestAtTheMiddles();
    void nearestToTheCentre();
    void crossings();
    void ends();
    void endNearAnEnd();
    void sharedStretches();
    void tangents_data();
    void tangents();
    void thinSlivers_data();
    void thinSlivers();
    void nearlyFlatArcs();
    void arcsCloseForLong();
    void cubicTouches();
    void shallowCrossingsAreExact();
    void farFromOrigin();
    void randomTouches();
    void randomSharedStretches();
    void againstSlowSearch();
    void cubicsAlongLines();
    void turnBackInsideLine();
    void swappedAndReversed();
    void nestedRetracingCubics();
    void turnAtStart();
    void cubicsThatStandStill();
    void nearlyTheSameCubics();
};

void TestIntersect::nearestOnEachKind() {
    const Segment line = Segment::line({0, 0}, {10, 0});
    QCOMPARE(nearestParameter(line, {3, 5}), 0.3);
    QCOMPARE(nearestParameter(line, {-3, 5}), 0.0);
    QCOMPARE(nearestParameter(line, {30, 5}), 1.0);
    const Segment arc = halfCircle({0, 0}, 5, 0); // upper half
    QVERIFY(std::abs(nearestParameter(arc, {0, 100}) - 0.5) < 1e-12);
    QVERIFY(std::abs(nearestParameter(arc, {1, 1}) - 0.25) < 1e-12);
    QCOMPARE(nearestParameter(arc, {4, -1}), 0.0);
    QCOMPARE(nearestParameter(arc, {-4, -1}), 1.0);
    // Three quarters of a circle from (5,0). (4,-3) lies in the gap, nearer to the start.
    const Segment most = Segment::arc({5, 0}, {0, -5}, std::tan(1.5 * pi / 4));
    QCOMPARE(nearestParameter(most, {4, -3}), 0.0);
    QCOMPARE(nearestParameter(most, {3, -4}), 1.0);
}

void TestIntersect::nearestAgainstSampling() {
    Random r;
    for (int round = 0; round < 600; ++round) {
        const Segment s = r.segment(kKinds[round % 3], 100);
        const Vec2 p = r.point(150);
        double best = 1e300;
        for (int i = 0; i <= 2000; ++i)
            best = std::min(best, distance(p, s.pointAt(i / 2000.0)));
        const double found = gap(s, p);
        QVERIFY2(found <= best + 1e-9, qPrintable(QString::number(round)));
        QVERIFY(found >= best - 1.0); // samples are at most about 1 mm apart
    }
}

void TestIntersect::nearestAtTheMiddles() {
    // The cubic is halved at 1/2, 1/4 and 3/4 first, and a turn of the distance
    // right where it is halved changes the sign of neither half.
    Random r;
    for (int round = 0; round < 1000; ++round) {
        const Segment s = r.segment(Segment::Kind::Cubic, 100);
        for (const double t : {0.5, 0.25, 0.75, 0.125}) {
            const Vec2 on = s.pointAt(t);
            const Vec2 d = s.derivativeAt(t);
            // On the cubic, and beside it on both sides.
            for (const double off : {0.0, 3.0, -7.0}) {
                const Vec2 p = on + perpendicular(d / length(d)) * off;
                QVERIFY2(
                    gap(s, p) <= distance(p, on) + tol::kSamePoint,
                    qPrintable(QStringLiteral("%1 at %2, %3 beside").arg(round).arg(t).arg(off)));
            }
        }
    }
}

void TestIntersect::nearestToTheCentre() {
    // Quarter circles as cubics, common in imported files. All the way round, the
    // distance from the centre differs by little more than rounding, and the search
    // must not follow that. It took up to 2.5 s for one of them.
    const double k = 0.5522847498307936;
    const hobel::test::WorkTimer timer;
    for (const double radius : {7.5, 100.0, 1000.0}) {
        for (const Vec2 centre : {Vec2{0, 0}, Vec2{123.4, -987.6}}) {
            for (int degrees = 0; degrees < 360; degrees += 5) {
                const Transform turn = Transform::rotationDegrees(degrees, centre);
                const auto at = [&](double x, double y) {
                    return turn(centre + Vec2{x, y} * radius);
                };
                const Segment s = Segment::cubic(at(1, 0), at(1, k), at(k, 1), at(0, 1));
                const double found = gap(s, centre);
                for (int i = 0; i <= 100; ++i)
                    QVERIFY(found <= distance(centre, s.pointAt(0.01 * i)) + tol::kSamePoint);
                QCOMPARE(meetings(s, Segment::line(centre, at(2, 1.4))).size(), std::size_t(1));
            }
        }
    }
    QVERIFY(timer.elapsed() < 20'000);
}

void TestIntersect::crossings() {
    const auto lines = meetings(Segment::line({0, 0}, {10, 10}), Segment::line({0, 8}, {8, 0}));
    QCOMPARE(lines.size(), std::size_t(1));
    QVERIFY(distance(lines[0].point, {4, 4}) < 1e-12);
    QVERIFY(std::abs(lines[0].ta - 0.4) < 1e-12);
    QVERIFY(std::abs(lines[0].tb - 0.5) < 1e-12);

    // Circle of radius 5 and the line y = 3: 3-4-5 triangle.
    const auto chord = meetings(Segment::line({-10, 3}, {10, 3}), halfCircle({0, 0}, 5, 0));
    QCOMPARE(chord.size(), std::size_t(2));
    QVERIFY(distance(chord[0].point, {-4, 3}) < 1e-12);
    QVERIFY(distance(chord[1].point, {4, 3}) < 1e-12);

    // Two circles of radius 5 whose centres are 6 apart meet at (3, 4).
    const auto arcs = meetings(halfCircle({0, 0}, 5, 0), halfCircle({6, 0}, 5, 0));
    QCOMPARE(arcs.size(), std::size_t(1));
    QVERIFY(distance(arcs[0].point, {3, 4}) < 1e-12);

    // y = 4x(1-x)(1-2x) crosses the axis at 0, 0.5 and 1.
    const Segment wave = Segment::cubic({0, 0}, {1.0 / 3, 4.0 / 3}, {2.0 / 3, -4.0 / 3}, {1, 0});
    const auto three = meetings(Segment::line({-1, 0}, {3, 0}), wave);
    QCOMPARE(three.size(), std::size_t(3));
    QVERIFY(distance(three[1].point, {0.5, 0}) < 1e-12);

    QVERIFY(meetings(Segment::line({0, 0}, {1, 0}), Segment::line({2, -1}, {2, 1})).empty());
}

void TestIntersect::ends() {
    const Segment line = Segment::line({0, 0}, {10, 0});
    const auto tee = meetings(line, Segment::line({4, 0}, {4, 7}));
    QCOMPARE(tee.size(), std::size_t(1));
    QCOMPARE(tee[0].tb, 0.0);
    QVERIFY(std::abs(tee[0].ta - 0.4) < 1e-12);
    const auto corner = meetings(line, Segment::line({10, 0}, {4, 7}));
    QCOMPARE(corner.size(), std::size_t(1));
    QCOMPARE(corner[0].ta, 1.0);
    QCOMPARE(corner[0].tb, 0.0);
    // Just inside and just outside the tolerance.
    QCOMPARE(meetings(line, Segment::line({4, 0.9e-6}, {4, 7})).size(), std::size_t(1));
    QVERIFY(meetings(line, Segment::line({4, 1.1e-6}, {4, 7})).empty());
    // The two halves of a circle share both ends and nothing else.
    const auto circle = meetings(halfCircle({0, 0}, 5, 0), halfCircle({0, 0}, 5, pi));
    QCOMPARE(circle.size(), std::size_t(2));
    QCOMPARE(circle[0].tb, 1.0);
    QCOMPARE(circle[1].tb, 0.0);
}

void TestIntersect::endNearAnEnd() {
    // The end of a is 0.99 nm from b, 0.2 nm before the end of b and so 1.01 nm from it.
    // Moving the place on b to b's end would put it out of reach.
    const Segment a = Segment::line({5, 7}, {10 - 0.2e-6, 0.99e-6});
    const Segment b = Segment::line({0, 0}, {10, 0});
    for (const bool swap : {false, true}) {
        for (const bool reverse : {false, true}) {
            const Segment first = reverse ? a.reversed() : a;
            const auto found = swap ? meetings(b, first) : meetings(first, b);
            QCOMPARE(found.size(), std::size_t(1));
            const double end = swap ? found[0].tb : found[0].ta;
            const double on = swap ? found[0].ta : found[0].tb;
            QCOMPARE(end, reverse ? 0.0 : 1.0);
            QVERIFY(std::abs(on - (1 - 0.02e-6)) < 1e-12);
            QVERIFY(distance(found[0].point, first.pointAt(end)) <= tol::kSamePoint);
            QVERIFY(distance(found[0].point, b.pointAt(on)) <= tol::kSamePoint);
        }
    }

    // The same with arcs, from M1-05: the end of a is 0.997 nm from b, at
    // tb = 0.99999997, and 1.014 nm from the end of b.
    const Segment c = Segment::arc({4.000000207136253, 1.0202217807585297e-06},
                                   {1.054947697198827e-06, 1.0202217807585297e-06}, 1);
    const Segment d = Segment::arc({4.0000002587419194, 8.3481452444573817e-07},
                                   {2.0518594325835693e-06, 8.3481452444573817e-07}, 1);
    const auto arcs = meetings(c, d);
    QCOMPARE(arcs.size(), std::size_t(3));
    QCOMPARE(arcs[2].ta, 1.0);
    QVERIFY(arcs[2].tb < 1.0);
    QVERIFY(distance(arcs[2].point, d.pointAt(arcs[2].tb)) <= tol::kSamePoint);
    const auto back = meetings(d, c);
    QCOMPARE(back.size(), std::size_t(3));
    QCOMPARE(back[2].tb, 1.0);
    // Both reversed, the shared start is a shared end: exactly 1 on both.
    const auto reversed = meetings(c.reversed(), d.reversed());
    QCOMPARE(reversed.size(), std::size_t(3));
    QCOMPARE(reversed[0].ta, 0.0);
    QCOMPARE(reversed[2].ta, 1.0);
    QCOMPARE(reversed[2].tb, 1.0);

    // Ends from 0.5 to 1.2 nm off b, from 0.5 nm past its end to 1.5 nm before it, so
    // that many are in reach of b and not of its end. Main lost about one in fifteen.
    Random random;
    const std::array kinds{Segment::Kind::Line, Segment::Kind::Arc, Segment::Kind::Cubic};
    int checked = 0;
    for (int i = 0; i < 600; ++i) {
        const Segment other = random.segment(kinds[std::size_t(i % 3)], 1000);
        const Vec2 last = other.end() - other.pointAt(1 - 1e-6);
        const Vec2 along = last * (1 / std::hypot(last.x, last.y));
        const Vec2 off{-along.y, along.x};
        const Vec2 tip = other.end() - along * random.between(-0.5e-6, 1.5e-6) +
                         off * random.between(-1.2e-6, 1.2e-6);
        const Segment from = random.segment(kinds[std::size_t(i / 3 % 3)], 1000);
        const Segment one =
            from.kind() == Segment::Kind::Cubic
                ? Segment::cubic(from.start(), from.control1(), from.control2(), tip)
            : from.kind() == Segment::Kind::Arc ? Segment::arc(from.start(), tip, from.bulge())
                                                : Segment::line(from.start(), tip);
        const double away = gap(other, tip);
        if (std::abs(away - tol::kSamePoint) < 0.02 * tol::kSamePoint)
            continue;
        ++checked;
        const auto found = meetings(one, other);
        const int ends = int(std::count_if(found.begin(), found.end(),
                                           [](const Meeting& m) { return m.ta == 1.0; }));
        QCOMPARE(ends, away < tol::kSamePoint ? 1 : 0);
    }
    QVERIFY(checked > 500);
}

void TestIntersect::sharedStretches() {
    const auto lines = meetings(Segment::line({0, 0}, {10, 0}), Segment::line({15, 0}, {5, 0}));
    QCOMPARE(lines.size(), std::size_t(2));
    QVERIFY(distance(lines[0].point, {5, 0}) < 1e-12);
    QVERIFY(distance(lines[1].point, {10, 0}) < 1e-12);

    const auto arcs = meetings(halfCircle({0, 0}, 50, 0), halfCircle({0, 0}, 50, 1));
    QCOMPARE(arcs.size(), std::size_t(2));
    QVERIFY(distance(arcs[0].point, rotated({50, 0}, 1)) < 1e-9);

    const Segment wave = Segment::cubic({0, 0}, {40, 90}, {60, -70}, {100, 10});
    const auto [first, rest] = wave.split(0.3);
    const auto [middle, last] = rest.split(0.5);
    const auto part = meetings(wave, middle.reversed());
    QCOMPARE(part.size(), std::size_t(2));
    QVERIFY(std::abs(part[0].ta - 0.3) < 1e-9);
    QVERIFY(std::abs(part[1].ta - 0.65) < 1e-9);
    QCOMPARE(part[0].tb, 1.0);
    QCOMPARE(meetings(wave, wave).size(), std::size_t(2));

    // Three quarters of the same circle each, half a circle apart: two shared quarters.
    const double most = std::tan(1.5 * pi / 4);
    const auto twice =
        meetings(Segment::arc({5, 0}, {0, -5}, most), Segment::arc({-5, 0}, {0, 5}, most));
    QCOMPARE(twice.size(), std::size_t(4));
    QVERIFY(distance(twice[1].point, {0, 5}) < 1e-12);
    QVERIFY(distance(twice[2].point, {-5, 0}) < 1e-12);
}

void TestIntersect::tangents_data() {
    QTest::addColumn<double>("radius");
    QTest::addColumn<double>("depth"); // of the line below the top of the circle
    QTest::addColumn<int>("count");
    for (double radius : {0.5, 10.0, 1000.0, 1e5}) {
        for (auto [depth, count] :
             {std::pair{-2e-6, 0}, {-5e-7, 1}, {0.0, 1}, {5e-7, 2}, {2e-6, 2}, {1e-3, 2}, {0.1, 2}})
            QTest::addRow("r %g depth %g", radius, depth) << radius << depth << count;
    }
}

void TestIntersect::tangents() {
    QFETCH(double, radius);
    QFETCH(double, depth);
    QFETCH(int, count);
    // Not at the middle of the arc, where pieces join.
    const Segment arc = halfCircle({0, 0}, radius, -0.3);
    const Segment line =
        Segment::line({-1.7 * radius, radius - depth}, {1.1 * radius, radius - depth});
    const auto found = meetings(line, arc);
    QCOMPARE(int(found.size()), count);
    const double half = depth > 0 ? std::sqrt(depth * (2 * radius - depth)) : 0.0;
    for (const Meeting& m : found) {
        QVERIFY(gap(arc, m.point) <= tol::kSamePoint);
        QVERIFY(gap(line, m.point) <= tol::kSamePoint);
        // A touch can be reported anywhere the gap is below the tolerance. A crossing
        // is as exact as coordinates of this size allow at this angle.
        const double allowed = depth > 0 ? 1e-15 * radius * radius / half + 1e-15 * radius
                                         : std::sqrt(2 * radius * tol::kSamePoint);
        QVERIFY2(std::abs(std::abs(m.point.x) - half) <= allowed,
                 qPrintable(QString::number((std::abs(m.point.x) - half) / allowed)));
    }
}

void TestIntersect::thinSlivers_data() {
    QTest::addColumn<double>("radius");
    QTest::addColumn<double>("depth");
    QTest::addColumn<int>("count");
    for (double radius : {0.5, 10.0, 1000.0}) {
        for (auto [depth, count] : {std::pair{1e-12, 1}, {1e-9, 1}, {1e-7, 1}, {2e-7, 2}})
            QTest::addRow("r %g depth %g", radius, depth) << radius << depth << count;
    }
}

void TestIntersect::thinSlivers() {
    QFETCH(double, radius);
    QFETCH(double, depth);
    QFETCH(int, count);
    // A line this little below the top of a circle crosses it twice, but the sliver
    // between is so thin that rounding could as well remove it: one touch, which does
    // not change the side either. Two crossings once it is clearly there.
    const Segment arc = halfCircle({0, 0}, radius, -0.3);
    const Segment line =
        Segment::line({-1.7 * radius, radius - depth}, {1.1 * radius, radius - depth});
    for (const bool swap : {false, true}) {
        const auto found = swap ? meetings(arc, line) : meetings(line, arc);
        QCOMPARE(int(found.size()), count);
        for (const Meeting& m : found) {
            QVERIFY(gap(arc, m.point) <= tol::kSamePoint);
            QVERIFY(gap(line, m.point) <= tol::kSamePoint);
        }
        // The touch is where the line is deepest inside, not anywhere along the
        // sliver, which is 0.03 mm long at a radius of 1000.
        if (count == 1)
            QVERIFY(std::abs(found[0].point.x) <= tol::kSamePoint);
    }
}

void TestIntersect::nearlyFlatArcs() {
    // Rises 0.001 mm over 2500 mm. The centre is 7.8e8 mm away.
    const Segment flat = Segment::arc({0, 0}, {2500, 0}, -2 * 1e-3 / 2500);
    const auto one = meetings(flat, Segment::line({1000, -5}, {1000, 5}));
    QCOMPARE(one.size(), std::size_t(1));
    // Parabola, exact to far below this: 4 h x (c - x) / c^2.
    QVERIFY(distance(one[0].point, {1000, 4e-3 * 1000 * 1500 / (2500.0 * 2500)}) < 1e-11);
    const auto two = meetings(flat, Segment::line({-10, 5e-4}, {2600, 5e-4}));
    QCOMPARE(two.size(), std::size_t(2));
    // Where the parabola has half its height: c/2 (1 -+ sqrt(1/2)).
    QVERIFY(std::abs(two[0].point.x - 1250 * (1 - std::sqrt(0.5))) < 1e-2);
    QVERIFY(std::abs(two[1].point.x - 1250 * (1 + std::sqrt(0.5))) < 1e-2);
}

void TestIntersect::arcsCloseForLong() {
    // Circles of radius 2 that cross at a shallow angle near (3.95, 0.43), and are
    // at most 1.03 nm apart from there to the end. Dividing took 350 ms.
    const Segment a = Segment::arc({4.000000207136253, 1.0202217807585297e-06},
                                   {1.054947697198827e-06, 1.0202217807585297e-06}, 1);
    const Segment b = Segment::arc({4.0000002587419194, 8.3481452444573817e-07},
                                   {2.0518594325835693e-06, 8.3481452444573817e-07}, 1);
    const auto found = meetings(a, b);
    // The start, the crossing, and the end of a, which lies on b (endNearAnEnd).
    QCOMPARE(found.size(), std::size_t(3));
    QCOMPARE(found[0].ta, 0.0);
    QCOMPARE(found[0].tb, 0.0);
    QVERIFY(std::abs(found[1].ta - 0.068414) < 1e-6);
    QVERIFY(std::abs(found[1].tb - 0.068414) < 1e-6);
    QCOMPARE(found[2].ta, 1.0);

    // Pairs like it, moved by less than the tolerance. A generous bound, so that a
    // slow machine or the sanitizers do not fail it, but far below the old times.
    Random random;
    const hobel::test::WorkTimer timer;
    for (int i = 0; i < 50; ++i) {
        const Vec2 move = random.point(0.5e-6);
        const Segment c = Segment::arc(b.start() + move, b.end() + random.point(0.5e-6), 1);
        for (const Meeting& m : meetings(a, c)) {
            QVERIFY(gap(a, m.point) <= tol::kSamePoint);
            QVERIFY(gap(c, m.point) <= tol::kSamePoint);
        }
    }
    const qint64 spent = timer.elapsed();
    QVERIFY2(spent < 500, qPrintable(QString::number(spent)));
}

void TestIntersect::cubicTouches() {
    // Highest at (5, 7.5).
    const Segment bump = Segment::cubic({0, 0}, {0, 10}, {10, 10}, {10, 0});
    QCOMPARE(meetings(bump, Segment::line({-3, 7.5}, {17, 7.5})).size(), std::size_t(1));
    QCOMPARE(meetings(bump, Segment::line({-3, 7.4999}, {17, 7.4999})).size(), std::size_t(2));
    QVERIFY(meetings(bump, Segment::line({-3, 7.50001}, {17, 7.50001})).empty());
    const auto kiss = meetings(bump, halfCircle({5, 10.5}, 3, pi)); // lowest at (5, 7.5)
    QCOMPARE(kiss.size(), std::size_t(1));
    QVERIFY(distance(kiss[0].point, {5, 7.5}) < 1e-2);
}

// Two segments turned to touch, then pushed together by more than a sliver: they cross
// twice at a small angle, and where is still exact.
void TestIntersect::shallowCrossingsAreExact() {
    Random r;
    int crossings = 0;
    for (int round = 0; round < 3000; ++round) {
        const Segment a = r.segment(kKinds[1 + round % 2], 100);
        Segment b = r.segment(kKinds[1 + round / 2 % 2], 100);
        const double ta = r.between(0.2, 0.8), tb = r.between(0.2, 0.8);
        const double depth = std::pow(10.0, r.between(-5.7, -3.0));
        const Vec2 x = a.derivativeAt(ta) / length(a.derivativeAt(ta));
        const Vec2 y = b.derivativeAt(tb) / length(b.derivativeAt(tb));
        const double c = dot(x, y), s = cross(y, x);
        b = b.transformed(Transform{c, s, -s, c, 0, 0}).front();
        // Towards the inside of the bend of a, so that they cross.
        const double side = cross(x, a.derivativeAt(std::min(ta + 1e-3, 1.0))) > 0 ? 1 : -1;
        b = b.transformed(Transform::translation(a.pointAt(ta) + perpendicular(x) * (side * depth) -
                                                 b.pointAt(tb)))
                .front();
        for (const Meeting& m : meetings(a, b)) {
            ++crossings;
            QVERIFY2(distance(a.pointAt(m.ta), b.pointAt(m.tb)) < 1e-10,
                     qPrintable(QStringLiteral("round %1: %2 mm apart")
                                    .arg(round)
                                    .arg(distance(a.pointAt(m.ta), b.pointAt(m.tb)))));
        }
    }
    QVERIFY(crossings > 3000);
}

void TestIntersect::farFromOrigin() {
    Random r;
    const Vec2 far{1e5, -1e5};
    const auto moved = [&far](const Segment& s) {
        return s.transformed(Transform::translation(far)).front();
    };
    for (int round = 0; round < 300; ++round) {
        const Segment a = r.segment(kKinds[round % 3], 100);
        const Segment b = r.segment(kKinds[round / 3 % 3], 100);
        const auto here = meetings(a, b);
        const auto there = meetings(moved(a), moved(b));
        QCOMPARE(there.size(), here.size());
        for (std::size_t i = 0; i < here.size(); ++i)
            QVERIFY(distance(here[i].point + far, there[i].point) < 1e-6);
    }
}

void TestIntersect::randomTouches() {
    // b is turned until it runs along a at a random place, then moved aside by a gap.
    Random r;
    int touches = 0;
    for (int round = 0; round < 9000; ++round) {
        const Segment a = r.segment(kKinds[round % 3], 100);
        const Segment shape = r.segment(kKinds[round / 3 % 3], 100);
        const double ta = r.between(0.1, 0.9);
        const double tb = r.between(0.1, 0.9);
        const Vec2 u = a.derivativeAt(ta);
        const Vec2 v = shape.derivativeAt(tb);
        if (length(u) < 1 || length(v) < 1)
            continue;
        const double turn = std::atan2(cross(v, u), dot(v, u)) * 180 / pi;
        const Segment turned = shape.transformed(Transform::rotationDegrees(turn)).front();
        const double side = r.between(-1, 1);
        const double aside = side * side * side * 1e-3;
        const Vec2 place = a.pointAt(ta);
        const Vec2 target = place + perpendicular(u / length(u)) * aside;
        const Segment b =
            turned.transformed(Transform::translation(target - turned.pointAt(tb))).front();

        const auto found = meetings(a, b);
        QCOMPARE(meetings(b, a).size(), found.size());
        bool here = false;
        for (const Meeting& m : found) {
            QVERIFY(distance(m.point, a.pointAt(m.ta)) <= tol::kSamePoint);
            QVERIFY(distance(m.point, b.pointAt(m.tb)) <= tol::kSamePoint);
            here = here || distance(m.point, place) < 1;
        }
        // Two lines report the ends of the stretch they share, which can be far off.
        const bool lines = a.kind() == Segment::Kind::Line && b.kind() == Segment::Kind::Line;
        if (std::abs(aside) <= 0.9 * tol::kSamePoint && !lines) {
            ++touches;
            QVERIFY2(here, qPrintable(QStringLiteral("round %1 aside %2").arg(round).arg(aside)));
        }
    }
    QVERIFY(touches > 500);
}

void TestIntersect::randomSharedStretches() {
    // Two parts of the same segment that overlap between t = 0.4 and 0.6 or so.
    Random r;
    for (int round = 0; round < 3000; ++round) {
        const Segment whole = r.segment(kKinds[round % 3], 100);
        const double from = r.between(0.3, 0.45);
        const double to = r.between(0.55, 0.7);
        const Segment a = whole.split(to).first;
        const Segment b = whole.split(from).second;
        const auto found = meetings(a, round % 2 ? b.reversed() : b);
        const auto has = [&found](Vec2 p) {
            return std::any_of(found.begin(), found.end(), [p](const Meeting& m) {
                return distance(m.point, p) <= tol::kSamePoint;
            });
        };
        QVERIFY2(has(whole.pointAt(from)) && has(whole.pointAt(to)),
                 qPrintable(QString::number(round)));
        // A cubic can also cross itself, once, which gives up to two more.
        const std::size_t most = whole.kind() == Segment::Kind::Cubic ? 4 : 2;
        QVERIFY2(found.size() >= 2 && found.size() <= most,
                 qPrintable(QStringLiteral("round %1: %2").arg(round).arg(found.size())));
    }
}

void TestIntersect::againstSlowSearch() {
    Random r;
    int compared = 0, crossings = 0;
    for (int round = 0; round < 270; ++round) {
        const Segment a = r.segment(kKinds[round % 3], 100);
        const Segment b = r.segment(kKinds[round / 3 % 3], 100);
        const auto found = meetings(a, b);
        for (const Meeting& m : found) {
            QVERIFY(distance(m.point, a.pointAt(m.ta)) < 1e-9);
            QVERIFY(distance(m.point, b.pointAt(m.tb)) < 1e-9);
        }
        const Slow slow = slowSearch(a, b);
        // The short lines are not reliable for these.
        if (slow.nearEnd || slow.smallestTurn < 0.05)
            continue;
        ++compared;
        crossings += slow.crossings;
        QVERIFY2(int(found.size()) == slow.crossings,
                 qPrintable(QStringLiteral("round %1: %2 instead of %3")
                                .arg(round)
                                .arg(found.size())
                                .arg(slow.crossings)));
    }
    qInfo("%d pairs compared, %d crossings", compared, crossings);
    QVERIFY(compared > 200);
    QVERIFY(crossings > 100);
}

// All four points on a line. Such a cubic does not bend, but it can run back and forth,
// so it meets others where that line does, up to three times each.
void TestIntersect::cubicsAlongLines() {
    // Straight up with uneven speed, through the upper half of a circle.
    const Segment up = Segment::cubic({3, 2}, {3, 4}, {3, 3}, {3, 4});
    const Segment half = halfCircle({2, 1}, 2, 0);
    for (const auto& found : {meetings(up, half), meetings(half, up)}) {
        QCOMPARE(found.size(), std::size_t(1));
        QVERIFY(distance(found[0].point, {3, 1 + std::sqrt(3)}) < 1e-12);
    }

    Random r;
    int compared = 0, hits = 0, repeated = 0;
    for (int round = 0; round < 6000; ++round) {
        const Vec2 start = r.point(100);
        const Vec2 along = r.point(100) - start;
        const double u = r.between(-1.5, 2.5), v = r.between(-1.5, 2.5);
        const Segment cubic =
            Segment::cubic(start, start + along * u, start + along * v, start + along);
        const Segment other = r.segment(kKinds[round % 3], 100);
        // Place along the line as a polynomial of the parameter, lowest power first.
        const std::array<double, 4> place{0, 3 * u, 3 * v - 6 * u, 1 + 3 * u - 3 * v};
        const std::array<double, 3> speed{place[1], 2 * place[2], 3 * place[3]};
        std::vector<double> turns = signChanges(speed);
        for (double& t : turns)
            t = evaluate(place, t);

        std::size_t expected = 0;
        bool clear = true;
        for (const Meeting& m :
             meetings(Segment::line(start - along * 3, start + along * 4), other)) {
            const double s = dot(m.point - start, along) / dot(along, along);
            // An end or a turning point close by, or a touch, can go either way.
            for (double special : {0.0, 1.0})
                clear &= std::abs(s - special) > 1e-3;
            for (double special : turns)
                clear &= std::abs(s - special) > 1e-3;
            const Vec2 d = other.derivativeAt(m.tb);
            clear &= m.tb > 1e-3 && m.tb < 1 - 1e-3 &&
                     std::abs(cross(d, along)) > 1e-2 * length(d) * length(along);
            auto shifted = place;
            shifted[0] -= s;
            const std::size_t times = signChanges(shifted).size();
            expected += times;
            repeated += times > 1;
        }
        if (!clear)
            continue;
        ++compared;
        hits += static_cast<int>(expected);
        for (const auto& found : {meetings(cubic, other), meetings(other, cubic)})
            QVERIFY2(found.size() == expected,
                     qPrintable(QStringLiteral("round %1: %2 instead of %3")
                                    .arg(round)
                                    .arg(found.size())
                                    .arg(expected)));
    }
    qInfo("%d compared, %d meetings, %d places passed more than once", compared, hits, repeated);
    QVERIFY(compared > 5000);
    QVERIFY(repeated > 300);
}

// A cubic runs along a line, turns back in the middle of it and stops further on.
// The shared stretches end where it turns, which is not an end of either segment.
void TestIntersect::turnBackInsideLine() {
    // The cubic runs from 0 out to `farthest`, back to `nearest` and on to 0.2, all
    // on the line. The line is covered once up to `nearest`, three times up to 0.2
    // and twice up to `farthest`, so all four places are meetings.
    const Segment there = Segment::cubic({0, 0}, {1.5, 0}, {0, 0}, {0.2, 0});
    double farthest = 0.0;
    int turn = 0;
    constexpr int kSamples = 100000;
    for (int i = 0; i <= kSamples; ++i) {
        const double x = there.pointAt(double(i) / kSamples).x;
        if (x > farthest) {
            farthest = x;
            turn = i;
        }
    }
    double nearest = farthest;
    for (int i = turn; i <= kSamples; ++i)
        nearest = std::min(nearest, there.pointAt(double(i) / kSamples).x);
    QVERIFY(nearest > 0.1 && nearest < 0.2);
    for (const Segment& cubic : {there, there.reversed()}) {
        for (const Segment& line : {Segment::line({0, 0}, {1, 0}), Segment::line({1, 0}, {0, 0})}) {
            for (const bool swap : {false, true}) {
                const auto found = swap ? meetings(cubic, line) : meetings(line, cubic);
                QCOMPARE(found.size(), std::size_t(4));
                std::vector<double> xs;
                for (const Meeting& m : found)
                    xs.push_back(m.point.x);
                std::sort(xs.begin(), xs.end());
                QVERIFY(std::abs(xs[0]) < 1e-12);
                QVERIFY(std::abs(xs[1] - nearest) < 1e-9);
                QVERIFY(std::abs(xs[2] - 0.2) < 1e-12);
                QVERIFY(std::abs(xs[3] - farthest) < 1e-9);
            }
        }
    }

    // From a merged shape: a cubic comes to a sharp corner and stops rising just
    // before it, within kSamePoint of the line that leaves the corner. It does not
    // turn back along the line there, so only the corner is a meeting.
    const Segment arriving = Segment::cubic(
        {6.9451507715971186, 0.97295150068385883}, {7.2493479343956375, 0.98998025041509674},
        {7.5996270037067344, 0.99999899616481491}, {7.9999991552773011, 0.99999888193042663});
    const Segment leaving = Segment::line({7.9999991552773011, 0.99999888193042663},
                                          {7.1379693635326351, 1.1231461681123502});
    for (const auto& found : {meetings(arriving, leaving), meetings(leaving, arriving)}) {
        QCOMPARE(found.size(), std::size_t(1));
        QVERIFY(distance(found[0].point, leaving.start()) < 1e-12);
    }
}

void TestIntersect::swappedAndReversed() {
    Random r;
    for (int round = 0; round < 900; ++round) {
        const Segment a = r.segment(kKinds[round % 3], 100);
        const Segment b = r.segment(kKinds[round / 3 % 3], 100);
        const auto found = meetings(a, b);
        const auto swapped = meetings(b, a);
        const auto reversed = meetings(a.reversed(), b);
        QCOMPARE(swapped.size(), found.size());
        QCOMPARE(reversed.size(), found.size());
        for (std::size_t i = 0; i < found.size(); ++i)
            QVERIFY(distance(found[i].point, reversed[found.size() - 1 - i].point) < 1e-7);
    }
}

// From B's third review of M1-02. Two straight cubics run three times over the same
// line, one inside the other: x = T3(2t - 1) times v and times v / 2. Each pass of
// the outer one meets both ends and both turns of the inner one, so there are 12
// meetings, in every order. A stretch from one pass of the outer cubic to the next
// passed its turn, outside the inner one, and hid two of them.
void TestIntersect::nestedRetracingCubics() {
    const auto trip = [](Vec2 v) { return Segment::cubic(-1 * v, 5 * v, -5 * v, v); };
    const auto pass = [](double t) -> std::size_t { return t < 0.25 ? 0 : t < 0.75 ? 1 : 2; };
    for (const Vec2 v : {Vec2{1, 0}, Vec2{3, 4}}) {
        for (int order = 0; order < 8; ++order) {
            const Segment outer = trip(order & 1 ? -1 * v : v);
            const Segment inner = trip(order & 2 ? -0.5 * v : 0.5 * v);
            const bool swap = (order & 4) != 0;
            const auto found = swap ? meetings(inner, outer) : meetings(outer, inner);
            QCOMPARE(found.size(), std::size_t(12));
            std::array<std::array<int, 4>, 3> count{};
            for (Meeting m : found) {
                if (swap)
                    std::swap(m.ta, m.tb);
                QVERIFY(distance(outer.pointAt(m.ta), inner.pointAt(m.tb)) <= tol::kSamePoint);
                // The turns lie where the ends do, so the parameter tells them apart.
                constexpr std::array<double, 4> kPlaces{0.0, 0.25, 0.75, 1.0};
                std::size_t place = 0;
                for (std::size_t i = 1; i < kPlaces.size(); ++i)
                    if (std::abs(m.tb - kPlaces[i]) < std::abs(m.tb - kPlaces[place]))
                        place = i;
                QVERIFY(distance(inner.pointAt(m.tb), inner.pointAt(kPlaces[place])) <=
                        tol::kSamePoint);
                ++count[pass(m.ta)][place];
            }
            for (const auto& row : count)
                for (const int n : row)
                    QCOMPARE(n, 1);
        }
    }
}

// A cubic that turns back a few nanometres after its start, then runs back past it
// and turns again, along a line. The first turn is the same place as the start, so
// the stretch from there to the second turn is shared and not cut by it.
void TestIntersect::turnAtStart() {
    const Segment there = Segment::cubic({0, 0}, {1e-7, 0}, {-1, 0}, {1, 0});
    double nearest = 0.0;
    constexpr int kSamples = 100000;
    for (int i = 0; i <= kSamples; ++i)
        nearest = std::min(nearest, there.pointAt(double(i) / kSamples).x);
    QVERIFY(nearest < -0.1);
    for (const Segment& cubic : {there, there.reversed()}) {
        for (const Segment& line :
             {Segment::line({-1, 0}, {2, 0}), Segment::line({2, 0}, {-1, 0})}) {
            for (const bool swap : {false, true}) {
                const auto found = swap ? meetings(cubic, line) : meetings(line, cubic);
                QCOMPARE(found.size(), std::size_t(3));
                std::vector<double> xs;
                for (const Meeting& m : found)
                    xs.push_back(m.point.x);
                std::sort(xs.begin(), xs.end());
                QVERIFY(std::abs(xs[0] - nearest) < 1e-9);
                QVERIFY(std::abs(xs[1]) < 1e-9);
                QVERIFY(std::abs(xs[2] - 1) < 1e-12);
            }
        }
    }
}

// Where a cubic stands still, many places are equally near up to rounding. Two cubics that run
// along each other past such a place share one stretch, and finding that takes no time.
void TestIntersect::cubicsThatStandStill() {
    const auto onlyTheEnds = [](const Segment& a, const Segment& b) {
        for (const auto& found : {meetings(a, b), meetings(b, a)}) {
            if (found.size() != 2 || found[0].ta != 0.0 || found[0].tb != 0.0 ||
                found[1].ta != 1.0 || found[1].tb != 1.0)
                return false;
        }
        return true;
    };
    const hobel::test::WorkTimer timer;
    // A place inside the shared stretch was reported too.
    QVERIFY(onlyTheEnds(Segment::cubic({-5.1007402637161547, -5.4853482208332469},
                                       {-5.1008537802742966, -5.4857149552220976},
                                       {-5.1046727322286145, -5.4980522400530711},
                                       {-5.1073823449860178, -5.5068057907975989}),
                        Segment::cubic({-5.1007402637161547, -5.4853482208332469},
                                       {-5.1025320166327566, -5.491136566685209},
                                       {-5.0985550389748893, -5.478288744914714},
                                       {-5.1073823449860178, -5.5068057907975989})));
    // Right, but it took 15 seconds.
    QVERIFY(onlyTheEnds(
        Segment::cubic(
            {9.3276321454260085, -37.802806573141773}, {82.45484269095958, -50.850505708977678},
            {92.587614729946765, -52.658442316848067}, {99.899401877494299, -53.963045598373057}),
        Segment::cubic(
            {9.3276321454260085, -37.802806573141773}, {100.07818993511989, -53.994945800330399},
            {9.5067738288974315, -37.834769870677469}, {99.899401877494299, -53.963045598373057})));
    Random random;
    for (int i = 0; i < 200; ++i) {
        const double size = std::pow(10.0, random.between(-2, 2));
        const Vec2 start = random.point(size);
        const double angle = random.between(0, 2 * pi);
        const Vec2 along = Vec2{std::cos(angle), std::sin(angle)} * size;
        const auto onLine = [&](double first, double second) {
            return Segment::cubic(start, start + along * first, start + along * second,
                                  start + along);
        };
        // ((t - r)^3 + r^3) / ((1 - r)^3 + r^3) stands still at r and never turns back.
        const double r = random.between(0.2, 0.8);
        const double all = std::pow(1 - r, 3) + std::pow(r, 3);
        const Segment still = onLine(r * r / all, (2 * r * r - r) / all);
        const Segment steady = onLine(random.between(0.01, 0.34), random.between(0.67, 0.99));
        QVERIFY2(onlyTheEnds(steady, still), qPrintable(QString::number(i)));
    }
    // The second pair alone took longer. All of this takes far less, also with sanitizers.
    QVERIFY(timer.isWithin(10'000));
}

// The same curve twice, one a few nanometres beside the other. They are within the tolerance of
// each other in tens of thousands of short pieces, and comparing each with all took minutes.
void TestIntersect::nearlyTheSameCubics() {
    Random r;
    for (const double off : {1e-6, 1.5e-6, 3e-6, 1e-5}) {
        for (int i = 0; i < 6; ++i) {
            const double w = r.between(1, 200);
            const double h = r.between(1, 200);
            const auto moved = [&](Vec2 p) {
                return p + Vec2{r.between(-off, off), r.between(-off, off)};
            };
            const Vec2 p[] = {{0, 0}, {0.3 * w, -0.2 * h}, {0.7 * w, -0.2 * h}, {w, 0}};
            const Segment one = Segment::cubic(p[0], p[1], p[2], p[3]);
            const Segment other =
                Segment::cubic(moved(p[0]), moved(p[1]), moved(p[2]), moved(p[3]));
            const auto found = meetings(one, other);
            QVERIFY(found.size() < 10);
            for (const Meeting& m : found) {
                QVERIFY(distance(one.pointAt(m.ta), m.point) <= tol::kSamePoint);
                QVERIFY(distance(other.pointAt(m.tb), m.point) <= tol::kSamePoint);
            }
        }
    }
}

HOBEL_TEST_MAIN(TestIntersect)
#include "tst_intersect.moc"
