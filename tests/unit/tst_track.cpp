// SPDX-License-Identifier: EUPL-1.2
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "geom/track.h"
#include "support/test_main.h"

#include <QTest>

#include <cmath>
#include <numbers>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

bool near(Vec2 a, Vec2 b, double allowed = 1e-9) {
    return distance(a, b) <= allowed;
}

QByteArray text(const Track::Place& place) {
    const auto number = [](double v) { return QByteArray::number(v, 'g', 12); };
    return number(place.point.x) + ' ' + number(place.point.y) + " towards " +
           number(place.direction.x) + ' ' + number(place.direction.y);
}

Contour contour(std::vector<Segment> segments, bool closed = false) {
    return Contour::fromSegments(std::move(segments), closed).value();
}

#define ISAT(track, way, point_, direction_, allowed)                                              \
    do {                                                                                           \
        const Track::Place there = (track).at(way);                                                \
        QVERIFY2(near(there.point, point_, allowed) && near(there.direction, direction_, allowed), \
                 text(there).constData());                                                         \
    } while (false)

} // namespace

class TestTrack : public QObject {
    Q_OBJECT

private slots:
    // An open contour goes on nowhere, and at a corner the segment after it decides.
    void alongLines() {
        const Track track(contour({Segment::line({0, 0}, {30, 0}), Segment::line({30, 0}, {30, 0}),
                                   Segment::line({30, 0}, {30, 40})}));
        QCOMPARE(track.length(), 70.0);
        ISAT(track, 0.0, (Vec2{0, 0}), (Vec2{1, 0}), 0.0);
        ISAT(track, 12.0, (Vec2{12, 0}), (Vec2{1, 0}), 1e-12);
        ISAT(track, 29.999, (Vec2{29.999, 0}), (Vec2{1, 0}), 1e-12);
        ISAT(track, 30.0, (Vec2{30, 0}), (Vec2{0, 1}), 0.0);
        ISAT(track, 30.0 - 0.5 * tol::kLength, (Vec2{30, 0}), (Vec2{0, 1}), 0.0);
        ISAT(track, 50.0, (Vec2{30, 20}), (Vec2{0, 1}), 1e-12);
        ISAT(track, 70.0, (Vec2{30, 40}), (Vec2{0, 1}), 0.0);
        ISAT(track, 90.0, (Vec2{30, 40}), (Vec2{0, 1}), 0.0);
        ISAT(track, -5.0, (Vec2{0, 0}), (Vec2{1, 0}), 0.0);
    }

    // A closed one goes round, either way.
    void roundASquare() {
        const Track track(rectangleOutline({0, 0}, 10, 10, 0).value());
        QCOMPARE(track.length(), 40.0);
        for (const int turn : {-2, -1, 0, 1, 3}) {
            ISAT(track, turn * 40.0, (Vec2{0, 0}), (Vec2{1, 0}), 1e-9);
            ISAT(track, turn * 40.0 + 5.0, (Vec2{5, 0}), (Vec2{1, 0}), 1e-9);
            ISAT(track, turn * 40.0 + 10.0, (Vec2{10, 0}), (Vec2{0, 1}), 1e-9);
            ISAT(track, turn * 40.0 + 35.0, (Vec2{0, 5}), (Vec2{0, -1}), 1e-9);
        }
        ISAT(track, 40.0 - 0.5 * tol::kLength, (Vec2{0, 0}), (Vec2{1, 0}), 0.0);
        ISAT(track, -0.5 * tol::kLength, (Vec2{0, 0}), (Vec2{1, 0}), 0.0);
    }

    void alongArcs() {
        // From the left over the top to the right, then below back to the left.
        const Contour circle = contour(
            {Segment::arc({-50, 0}, {50, 0}, -1.0), Segment::arc({50, 0}, {-50, 0}, -1.0)}, true);
        const Track track(circle);
        QVERIFY(std::abs(track.length() - 100.0 * pi) < 1e-10);
        for (int i = 0; i < 48; ++i) {
            const double angle = pi - i * pi / 24.0;
            ISAT(track, i * 100.0 * pi / 48.0, (Vec2{50 * std::cos(angle), 50 * std::sin(angle)}),
                 (Vec2{std::sin(angle), -std::cos(angle)}), 1e-6);
        }
        const Track back(circle.reversed());
        ISAT(back, 25.0 * pi, (Vec2{0, -50}), (Vec2{1, 0}), 1e-9);
    }

    // The way there, measured on the piece up to it, is the way that was asked for.
    void alongCubics() {
        const std::vector<Segment> curves{
            Segment::cubic({0, 0}, {30, 90}, {70, -90}, {100, 0}),
            Segment::cubic({0, 0}, {0, 0}, {40, 60}, {100, 0}), // both handles at the ends
            Segment::cubic({0, 0}, {0, 0}, {100, 0}, {100, 0}),
            Segment::cubic({0, 0}, {120, 80}, {-20, 80}, {100, 0}), // a loop
            Segment::cubic({0, 0}, {1000, 0.1}, {-900, 0.1}, {100, 0}),
        };
        for (const Segment& curve : curves) {
            const Track track(contour({curve}));
            QVERIFY(std::abs(track.length() - curve.length()) < 1e-6);
            ISAT(track, 0.0, curve.start(), curve.startDirection(), 0.0);
            ISAT(track, track.length(), curve.end(), curve.endDirection(), 0.0);
            for (int i = 1; i < 50; ++i) {
                const double t = i / 50.0;
                const auto [before, after] = curve.split(t);
                ISAT(track, before.length(), curve.pointAt(t), after.startDirection(), 1e-5);
            }
        }
    }

    // It comes in upwards to the left and leaves downwards to the left, and stops in between.
    void atACusp() {
        const Segment curve = Segment::cubic({0, 0}, {100, 100}, {0, 100}, {100, 0});
        const Track track(contour({curve}));
        const double half = curve.split(0.5).first.length();
        QVERIFY(near(curve.derivativeAt(0.5), {0, 0}));
        ISAT(track, half, (Vec2{50, 75}), (Vec2{0, -1}), 1e-9);
        ISAT(track, half - 1e-3, (Vec2{50, 75}), (Vec2{0, 1}), 0.02);
        ISAT(track, half + 1e-3, (Vec2{50, 75}), (Vec2{0, -1}), 0.02);
        QVERIFY(std::abs(track.length() - curve.length()) < 1e-6);
    }

    // The node in the middle, where rounding leaves the way a little before or behind it.
    void behindANodeWithoutAHandle() {
        for (int i = 0; i < 200; ++i) {
            const double x = 30.0 + 0.37 * i;
            const double y = 40.0 - 0.13 * i;
            const Vec2 node{x, y / 3.0};
            const Track track(
                contour({Segment::cubic({0, 0}, {x / 7.0, y}, node, node),
                         Segment::cubic(node, node, {2.0 * x - x / 7.0, y}, {2.0 * x, 0})}));
            const Vec2 leaves = Vec2{2.0 * x - x / 7.0, y} - node;
            ISAT(track, track.length() / 2.0, node, leaves / length(leaves), 1e-6);
        }
    }

    // It runs to 130 or so and comes back on itself.
    void turningBack() {
        const Segment curve = Segment::cubic({0, 0}, {200, 0}, {200, 0}, {100, 0});
        const Track track(contour({curve}));
        double furthest = 0.0;
        for (int i = 0; i <= 1000; ++i)
            furthest = std::max(furthest, curve.pointAt(i / 1000.0).x);
        QVERIFY(track.length() > furthest);
        ISAT(track, furthest - 1.0, (Vec2{furthest - 1.0, 0}), (Vec2{1, 0}), 1e-3);
        ISAT(track, track.length() - 10.0, (Vec2{110, 0}), (Vec2{-1, 0}), 1e-6);
    }

    void aPointHasNoLength() {
        QCOMPARE(Track(contour({Segment::line({5, 5}, {5, 5})})).length(), 0.0);
        QCOMPARE(Track(contour({Segment::cubic({5, 5}, {5, 5}, {5, 5}, {5, 5})})).length(), 0.0);
    }

    // On coordinates as large as a project may hold.
    void farAndLarge() {
        const Track track(contour({Segment::line({-1e9, 1e9}, {1e9, 1e9}),
                                   Segment::cubic({1e9, 1e9}, {1e9, 0}, {0, 0}, {0, -1e9})}));
        ISAT(track, 1.5e9, (Vec2{5e8, 1e9}), (Vec2{1, 0}), 1e-5);
        ISAT(track, track.length(), (Vec2{0, -1e9}), (Vec2{0, -1}), 0.0);
        const Track::Place there = track.at(3e9);
        QVERIFY2(there.point.x > 0 && there.point.x < 1e9, text(there).constData());
    }
};

HOBEL_TEST_MAIN(TestTrack)
#include "tst_track.moc"
