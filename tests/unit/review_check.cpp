// SPDX-License-Identifier: EUPL-1.2

// A reviewer's checks of geom::check(), written without looking at tst_check.
#include "geom/check.h"
#include "support/test_main.h"

#include <cmath>
#include <random>

using namespace hobel::geom;

namespace {

Contour path(const std::vector<Vec2>& points, bool closed = false) {
    std::vector<Segment> segments;
    for (std::size_t i = 1; i < points.size(); ++i)
        segments.push_back(Segment::line(points[i - 1], points[i]));
    if (closed)
        segments.push_back(Segment::line(points.back(), points.front()));
    return *Contour::fromSegments(segments, closed);
}

double sizeOf(const std::vector<const Contour*>& contours, Flaw flaw) {
    double size = 0.0;
    for (const Finding& finding : check(contours, {}, [](double) { return true; }).findings)
        if (finding.flaw == flaw)
            size += flaw == Flaw::SelfCrossing ? double(finding.count) : finding.size;
    return size;
}

double turn(Vec2 a, Vec2 b, Vec2 c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

} // namespace

class ReviewCheck : public QObject {
    Q_OBJECT
private slots:
    // The control points are in order on the line between the ends, up to rounding. The area
    // the loop is worked out from is then nothing but rounding.
    void straightCurveDoesNotCrossItself() {
        const Contour curve =
            *Contour::fromSegments({Segment::cubic({678.77704609555462, 557.45142342373947},
                                                   {644.83852250906341, 517.39729212054147},
                                                   {643.66755808999744, 516.01532385450548},
                                                   {639.68855415962514, 511.31931680879802})},
                                   false);
        QCOMPARE(sizeOf({&curve}, Flaw::SelfCrossing), 0.0);
    }

    // A path that comes back over its own first line in short steps. Close to the crossing a
    // step lies within 0.001 mm of the line, but that is no overlap worth telling of.
    void crossingInShortSteps_data() {
        QTest::addColumn<double>("step");
        QTest::addColumn<double>("degrees");
        QTest::newRow("0.5 mm, 30 degrees") << 0.5 << 30.0;
        QTest::newRow("0.05 mm, 30 degrees") << 0.05 << 30.0;
        QTest::newRow("0.012 mm, 5 degrees") << 0.012 << 5.0;
        QTest::newRow("0.008 mm, 5 degrees") << 0.008 << 5.0;
        QTest::newRow("0.002 mm, 30 degrees") << 0.002 << 30.0;
    }
    void crossingInShortSteps() {
        QFETCH(const double, step);
        QFETCH(const double, degrees);
        const double angle = degrees * std::acos(-1.0) / 180.0;
        std::vector<Vec2> points{{0, 0}, {40, 0}, {40, -20}};
        // The line is crossed in the middle of a step.
        for (int i = -30; i < 30; ++i)
            points.push_back(
                {15.0 + (i + 0.5) * step * std::cos(angle), (i + 0.5) * step * std::sin(angle)});
        points.push_back({15, 20});
        const Contour contour = path(points);
        const double found =
            sizeOf({&contour}, Flaw::SelfCrossing) + sizeOf({&contour}, Flaw::Overlap);
        QVERIFY(found > 0.0);
    }

    // Twelve places far apart, each of them shorter than an overlap has to be.
    void crossingsAreNoOverlap_data() {
        QTest::addColumn<int>("steps");
        QTest::newRow("0.5 mm") << 4;
        QTest::newRow("0.004 mm") << 500;
    }
    void crossingsAreNoOverlap() {
        QFETCH(const int, steps);
        std::vector<Vec2> wave;
        for (int i = 0; i <= 12 * steps; ++i) {
            const int back = i / steps % 2;
            const double part = double(i % steps) / steps - 0.5;
            wave.push_back({2.0 * i / steps, (back ? -part : part) * 0.4});
        }
        const Contour first = path(wave);
        const Contour line = path({{-1, 0}, {30, 0}});
        QCOMPARE(sizeOf({&first, &line}, Flaw::Overlap), 0.0);
    }

    // Every pair of lines by the signs of four areas.
    void randomPolygons() {
        std::mt19937_64 random(20261227);
        std::uniform_real_distribution<double> any(0.0, 1000.0);
        int crossing = 0;
        for (int round = 0; round < 3000; ++round) {
            const std::size_t n = 3 + random() % 6;
            std::vector<Vec2> p;
            for (std::size_t i = 0; i < n; ++i)
                p.push_back({any(random), any(random)});
            int expected = 0;
            for (std::size_t i = 0; i < n; ++i)
                for (std::size_t k = i + 2; k < n; ++k) {
                    if (i == 0 && k + 1 == n)
                        continue;
                    const Vec2 a = p[i], b = p[i + 1], c = p[k], d = p[(k + 1) % n];
                    expected += (turn(a, b, c) > 0) != (turn(a, b, d) > 0) &&
                                (turn(c, d, a) > 0) != (turn(c, d, b) > 0);
                }
            const Contour contour = path(p, true);
            QCOMPARE(sizeOf({&contour}, Flaw::SelfCrossing), double(expected));
            crossing += expected > 0;
        }
        QVERIFY(crossing > 500);
    }
};

HOBEL_TEST_MAIN(ReviewCheck)
#include "review_check.moc"
