// SPDX-License-Identifier: EUPL-1.2
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <QTest>

#include <cmath>
#include <limits>
#include <numbers>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

bool near(double a, double b, double allowed = 1e-9) {
    return std::abs(a - b) <= allowed;
}
bool near(Vec2 a, Vec2 b, double allowed = 1e-9) {
    return distance(a, b) <= allowed;
}

QByteArray text(Vec2 p) {
    return QByteArray::number(p.x, 'g', 17) + ' ' + QByteArray::number(p.y, 'g', 17);
}

// Every segment starts in the direction the one before it ends: no kinks.
bool smooth(const Contour& c, double allowed = 1e-12) {
    const auto& s = c.segments();
    for (std::size_t i = 0; i < s.size(); ++i) {
        const Segment& next = s[(i + 1) % s.size()];
        if (!near(s[i].endDirection(), next.startDirection(), allowed))
            return false;
    }
    return true;
}

// Points along every segment, ends included.
template <typename Check> void sample(const Contour& c, int perSegment, Check check) {
    for (const Segment& s : c.segments())
        for (int i = 0; i <= perSegment; ++i)
            check(s.pointAt(static_cast<double>(i) / perSegment));
}

// How far p is from the ellipse at most: if p = c + r (rx cos u, ry sin u), the
// ellipse point at the same u is |r - 1| |(rx cos u, ry sin u)| <= |r - 1| max(rx, ry)
// away, and the nearest one is no farther.
double offEllipse(Vec2 p, Vec2 c, double rx, double ry) {
    const double r = std::hypot((p.x - c.x) / rx, (p.y - c.y) / ry);
    return std::abs(r - 1.0) * std::max(rx, ry);
}

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

} // namespace

class TestShapes : public QObject {
    Q_OBJECT

private slots:
    void directions() {
        QCOMPARE(directionDegrees(0), (Vec2{1, 0}));
        QCOMPARE(directionDegrees(90), (Vec2{0, 1}));
        QCOMPARE(directionDegrees(-270), (Vec2{0, 1}));
        QCOMPARE(directionDegrees(180), (Vec2{-1, 0}));
        QCOMPARE(directionDegrees(-180), (Vec2{-1, 0}));
        QCOMPARE(directionDegrees(270), (Vec2{0, -1}));
        QCOMPARE(directionDegrees(720), (Vec2{1, 0}));
        QVERIFY(near(directionDegrees(30), Vec2{std::sqrt(3.0) / 2, 0.5}, 1e-15));
        QVERIFY(near(directionDegrees(-45), Vec2{std::sqrt(0.5), -std::sqrt(0.5)}, 1e-15));
    }

    void sharpRectangle() {
        const auto r = rectangleOutline({2, 3}, 10, 4, 0);
        QVERIFY(r);
        QVERIFY(r->closed());
        QCOMPARE(r->segments().size(), std::size_t{4});
        QCOMPARE(r->start(), (Vec2{2, 3}));
        QCOMPARE(r->segments()[1].start(), (Vec2{12, 3}));
        QCOMPARE(r->segments()[2].start(), (Vec2{12, 7}));
        QCOMPARE(r->segments()[3].start(), (Vec2{2, 7}));
        QCOMPARE(r->signedArea(), 40.0);
        QCOMPARE(r->length(), 28.0);
        // A radius too small to make arcs of gives sharp corners.
        QCOMPARE(rectangleOutline({2, 3}, 10, 4, tol::kSamePoint)->segments().size(),
                 std::size_t{4});
    }

    void roundRectangle_data() {
        QTest::addColumn<double>("width");
        QTest::addColumn<double>("height");
        QTest::addColumn<double>("radius");
        QTest::addColumn<int>("segments");
        QTest::newRow("small radius") << 10.0 << 4.0 << 1.0 << 8;
        QTest::newRow("round ends") << 10.0 << 4.0 << 2.0 << 6;
        QTest::newRow("round sides") << 3.0 << 8.0 << 1.5 << 6;
        QTest::newRow("circle") << 5.0 << 5.0 << 2.5 << 4;
        QTest::newRow("just above sharp") << 10.0 << 4.0 << 2 * tol::kSamePoint << 8;
        QTest::newRow("large") << 1e6 << 3e5 << 1e4 << 8;
    }
    void roundRectangle() {
        QFETCH(double, width);
        QFETCH(double, height);
        QFETCH(double, radius);
        QFETCH(int, segments);
        const Vec2 corner{-7, 11};
        const auto r = rectangleOutline(corner, width, height, radius);
        QVERIFY(r);
        QVERIFY(r->closed());
        QCOMPARE(int(r->segments().size()), segments);
        QCOMPARE(r->start(), (Vec2{corner.x + radius, corner.y}));
        const double size = std::max(width, height);
        QVERIFY(near(r->signedArea(), width * height - (4 - pi) * radius * radius,
                     1e-12 * size * size));
        QVERIFY(
            near(r->length(), 2 * (width + height) - 8 * radius + 2 * pi * radius, 1e-12 * size));
        QVERIFY(smooth(*r, 1e-9));
        const Bounds b = r->bounds();
        QVERIFY(near(b.min, corner, 1e-12 * size));
        QVERIFY(near(b.max, corner + Vec2{width, height}, 1e-12 * size));
        for (const Segment& s : r->segments())
            if (s.kind() == Segment::Kind::Arc)
                QVERIFY(near(s.radius(), radius, 1e-9 * size));
    }

    // At most half the shorter side, whatever the last digit of a calculated radius is.
    void largestRadius_data() {
        QTest::addColumn<double>("height");
        QTest::addColumn<double>("radius");
        QTest::newRow("half") << 0.6 << 0.3;
        QTest::newRow("sum") << 0.6 << 0.1 + 0.2;
        QTest::newRow("three times") << 6.6 << 3 * 1.1;
        QTest::newRow("within the tolerance") << 2.0 << 1.0 + 0.5 * tol::kSamePoint;
    }
    void largestRadius() {
        QFETCH(const double, height);
        QFETCH(const double, radius);
        const auto r = rectangleOutline({0, 0}, 40, height, radius);
        QVERIFY(r);
        QCOMPARE(r->segments().size(), std::size_t{6});
        QCOMPARE(r->bounds().height(), height);
    }

    void rectangleRefusals() {
        QVERIFY(!rectangleOutline({0, 0}, 0, 4, 0));
        QVERIFY(!rectangleOutline({0, 0}, 4, -1, 0));
        QVERIFY(!rectangleOutline({0, 0}, 4, 2, -0.5));
        QVERIFY(!rectangleOutline({0, 0}, 4, 2, 1.0 + 2.0 * tol::kSamePoint));
        QVERIFY(!rectangleOutline({0, 0}, 4, 2, kNaN));
        QVERIFY(!rectangleOutline({kInf, 0}, 4, 2, 0));
        QVERIFY(!rectangleOutline({0, 0}, kNaN, 2, 0));
    }

    void circle() {
        const auto c = ellipseOutline({3, -4}, 2.5, 2.5);
        QVERIFY(c);
        QVERIFY(c->closed());
        QCOMPARE(c->segments().size(), std::size_t{2});
        for (const Segment& s : c->segments()) {
            QCOMPARE(s.kind(), Segment::Kind::Arc);
            QCOMPARE(s.centre(), (Vec2{3, -4}));
            QCOMPARE(s.radius(), 2.5);
        }
        QCOMPARE(c->start(), (Vec2{5.5, -4}));
        QVERIFY(near(c->signedArea(), pi * 6.25, 1e-12));
        QVERIFY(near(c->length(), 5 * pi, 1e-12));
    }

    // Radii that differ in their last digit only are those of a circle.
    void calculatedCircle() {
        const auto c = ellipseOutline({3, -4}, 0.3, 0.1 + 0.2);
        QVERIFY(c);
        QCOMPARE(c->segments().size(), std::size_t{2});
        for (const Segment& s : c->segments())
            QCOMPARE(s.kind(), Segment::Kind::Arc);
    }

    void ellipse_data() {
        QTest::addColumn<double>("rx");
        QTest::addColumn<double>("ry");
        QTest::newRow("wide") << 10.0 << 4.0;
        QTest::newRow("tall") << 0.5 << 30.0;
        QTest::newRow("nearly round") << 100.0 << 100.00001;
        QTest::newRow("thin") << 1000.0 << 0.01;
        QTest::newRow("sheet") << 1250.0 << 800.0;
        // The pieces of the unit circle are kept for up to eight in a half, and made for more.
        QTest::newRow("eight pieces in a half") << 15e3 << 9e3;
        QTest::newRow("nine pieces in a half") << 16e3 << 9e3;
        QTest::newRow("huge") << 1e6 << 2e5;
        QTest::newRow("format limit") << 1e9 << 3e8;
        QTest::newRow("tiny") << 1e-5 << 3e-6;
    }
    void ellipse() {
        QFETCH(double, rx);
        QFETCH(double, ry);
        const Vec2 centre{20, -5};
        const auto e = ellipseOutline(centre, rx, ry);
        QVERIFY(e);
        QVERIFY(e->closed());
        QVERIFY(near(e->start(), centre + Vec2{rx, 0}, 1e-15 * rx + 1e-12));
        double worst = 0;
        sample(*e, 64, [&](Vec2 p) { worst = std::max(worst, offEllipse(p, centre, rx, ry)); });
        QVERIFY2(worst <= tol::kCurve, QByteArray::number(worst));
        QVERIFY(e->signedArea() > 0);
        // The area between the outline and the ellipse is at most the tolerance times
        // the perimeter, which is less than 2 pi max(rx, ry).
        QVERIFY2(near(e->signedArea(), pi * rx * ry, tol::kCurve * 2 * pi * std::max(rx, ry)),
                 QByteArray::number(e->signedArea() - pi * rx * ry));
        QVERIFY(smooth(*e, 1e-9));
        // Each piece goes once around: the angle of its points only grows.
        double before = -1;
        sample(*e, 8, [&](Vec2 p) {
            const double angle = std::atan2((p.y - centre.y) / ry, (p.x - centre.x) / rx);
            const double turn = angle < -1e-9 ? angle + 2 * pi : std::max(angle, 0.0);
            if (before > 6.0 && turn < 0.5)
                return; // the last point, back at the start
            QVERIFY2(turn >= before - 1e-12, text(p).constData());
            before = turn;
        });
    }

    void ellipseMapped() {
        // Quarter turned, 1000 times as large, and moved.
        const Transform matrix{0, 1000, -1000, 0, 7, 8};
        const auto e = ellipseOutline({1, 2}, 3, 2, matrix);
        QVERIFY(e);
        const Vec2 centre = matrix({1, 2});
        double worst = 0;
        sample(*e, 64, [&](Vec2 p) { worst = std::max(worst, offEllipse(p, centre, 2000, 3000)); });
        QVERIFY2(worst <= tol::kCurve, QByteArray::number(worst));
        QVERIFY(near(e->start(), matrix({4, 2}), 1e-9));

        // Round only because of the matrix, or no longer because of it.
        const auto round = ellipseOutline({1, 2}, 3, 2, Transform::scaling(2, 3));
        QCOMPARE(round->segments().size(), std::size_t{2});
        QVERIFY(round->segments()[0].kind() == Segment::Kind::Arc);
        const auto squashed = ellipseOutline({1, 2}, 3, 3, Transform::scaling(2, 3));
        QVERIFY(squashed->segments()[0].kind() == Segment::Kind::Cubic);
        // A mirrored one runs clockwise.
        QVERIFY(ellipseOutline({1, 2}, 3, 3, Transform::scaling(-1, 1))->signedArea() < 0);
    }

    // The radii are compared where the ellipse is drawn, not before the matrix enlarges them.
    void almostRoundAndEnlarged_data() {
        QTest::addColumn<double>("rx");
        QTest::addColumn<double>("ry");
        QTest::addColumn<double>("scale");
        QTest::newRow("a tenth of a micrometre") << 1e-4 << 1.009e-4 << 1e5;
        QTest::newRow("smaller than a micrometre") << 1e-7 << 9e-7 << 1e6;
        QTest::newRow("a millimetre") << 1.0 << 1.0000009 << 1e4;
    }
    void almostRoundAndEnlarged() {
        QFETCH(const double, rx);
        QFETCH(const double, ry);
        QFETCH(const double, scale);
        const auto e = ellipseOutline({}, rx, ry, Transform::scaling(scale, scale));
        QVERIFY(e);
        double worst = 0.0;
        sample(*e, 64, [&](Vec2 p) {
            worst = std::max(worst, offEllipse(p, {}, scale * rx, scale * ry));
        });
        QVERIFY2(worst <= 1.001 * tol::kCurve, QByteArray::number(worst));
    }

    void ellipseRefusals() {
        QVERIFY(!ellipseOutline({0, 0}, 0, 1));
        QVERIFY(!ellipseOutline({0, 0}, 1, -1));
        QVERIFY(!ellipseOutline({0, 0}, kNaN, 1));
        QVERIFY(!ellipseOutline({0, kNaN}, 1, 1));
        QVERIFY(!ellipseOutline({0, 0}, kInf, kInf));
    }

    void polygon() {
        const auto square = polygonOutline({1, 1}, 2, 4, 0);
        QVERIFY(square);
        QCOMPARE(square->segments().size(), std::size_t{4});
        QCOMPARE(square->segments()[0].start(), (Vec2{3, 1}));
        QCOMPARE(square->segments()[1].start(), (Vec2{1, 3}));
        QCOMPARE(square->segments()[2].start(), (Vec2{-1, 1}));
        QCOMPARE(square->segments()[3].start(), (Vec2{1, -1}));
        QCOMPARE(square->signedArea(), 8.0);

        for (int n : {3, 5, 6, 7, 100, 10000}) {
            const auto p = polygonOutline({-3, 4}, 10, n, 90);
            QVERIFY(p);
            QCOMPARE(int(p->segments().size()), n);
            QCOMPARE(p->start(), (Vec2{-3, 14}));
            QVERIFY(near(p->signedArea(), 0.5 * n * 100 * std::sin(2 * pi / n), 1e-9));
            QVERIFY(near(p->length(), 2 * n * 10 * std::sin(pi / n), 1e-9));
            for (const Segment& s : p->segments()) {
                QCOMPARE(s.kind(), Segment::Kind::Line);
                QVERIFY(near(distance(s.start(), {-3, 4}), 10, 1e-12));
            }
        }
        QVERIFY(!polygonOutline({0, 0}, 1, 2, 0));
        QVERIFY(!polygonOutline({0, 0}, 1, 10001, 0));
        QVERIFY(!polygonOutline({0, 0}, 0, 5, 0));
        QVERIFY(!polygonOutline({0, 0}, 1, 5, kNaN));
    }

    void star() {
        const auto s = starOutline({0, 0}, 10, 4, 5, 90);
        QVERIFY(s);
        QCOMPARE(s->segments().size(), std::size_t{10});
        QCOMPARE(s->start(), (Vec2{0, 10}));
        for (std::size_t i = 0; i < 10; ++i)
            QVERIFY(near(length(s->segments()[i].start()), i % 2 == 0 ? 10 : 4, 1e-12));
        // A valley half way between the first two tips.
        QVERIFY(near(s->segments()[1].start(), directionDegrees(90 + 36) * 4, 1e-12));
        QVERIFY(near(s->signedArea(), 5 * 10 * 4 * std::sin(pi / 5), 1e-9));

        const auto square = starOutline({0, 0}, 2, 1, 4, 0);
        QCOMPARE(square->segments()[2].start(), (Vec2{0, 2}));
        QVERIFY(!starOutline({0, 0}, 4, 4, 5, 0));
        QVERIFY(!starOutline({0, 0}, 4, 5, 5, 0));
        QVERIFY(!starOutline({0, 0}, 4, 0, 5, 0));
        QVERIFY(!starOutline({0, 0}, 4, 2, 2, 0));
        QVERIFY(!starOutline({0, 0}, 4, 2, 10001, 0));
        QVERIFY(!starOutline({0, 0}, kInf, 2, 5, 0));
    }

    void arc_data() {
        QTest::addColumn<double>("start");
        QTest::addColumn<double>("sweep");
        QTest::addColumn<int>("segments");
        QTest::newRow("quarter") << 0.0 << 90.0 << 1;
        QTest::newRow("clockwise") << 90.0 << -90.0 << 1;
        QTest::newRow("half") << 30.0 << 180.0 << 1;
        QTest::newRow("more than half") << 30.0 << 181.0 << 2;
        QTest::newRow("almost full") << -45.0 << 359.999 << 2;
        QTest::newRow("almost full back") << 200.0 << -359.5 << 2;
        QTest::newRow("small") << 10.0 << 0.1 << 1;
    }
    void arc() {
        QFETCH(double, start);
        QFETCH(double, sweep);
        QFETCH(int, segments);
        const Vec2 centre{5, 5};
        const double radius = 3;
        const auto a = arcPath(centre, radius, start, sweep);
        QVERIFY(a);
        QVERIFY(!a->closed());
        QCOMPARE(int(a->segments().size()), segments);
        QCOMPARE(a->start(), centre + directionDegrees(start) * radius);
        QCOMPARE(a->end(), centre + directionDegrees(start + sweep) * radius);
        QVERIFY(near(a->length(), radius * std::abs(sweep) * pi / 180, 1e-9));
        for (const Segment& s : a->segments()) {
            QCOMPARE(s.kind(), Segment::Kind::Arc);
            QVERIFY(near(s.centre(), centre, 1e-9));
            QVERIFY((s.sweep() > 0) == (sweep > 0));
        }
        if (segments == 2)
            QVERIFY(
                near(a->segments()[0].endDirection(), a->segments()[1].startDirection(), 1e-12));
    }

    // Half a turn that was worked out from two angles can be more than 180 degrees by its last
    // digit. It stays one arc, with a bulge that every file may hold.
    void halfTurnsStayOne() {
        for (int i = 0; i < 2000; ++i) {
            const double start = -180.0 + 0.18 * i;
            for (const double sweep : {180.0, std::nextafter(180.0, 200.0), 180.0 + 1e-13,
                                       180.0 - 1e-13, (start + 180.0) - start}) {
                for (const double turn : {sweep, -sweep}) {
                    const auto a = arcPath({500, 300}, 6.35, start, turn);
                    QVERIFY(a);
                    QCOMPARE(a->segments().size(), std::size_t{1});
                    QVERIFY(std::abs(a->segments()[0].bulge()) <= 1.0);
                    QVERIFY(near(a->segments()[0].centre(), {500, 300}, 1e-9));
                }
            }
        }
        // What can be measured is more than half a turn, on a large circle too.
        QCOMPARE(arcPath({0, 0}, 6.35, 0, 180.001)->segments().size(), std::size_t{2});
        QCOMPARE(arcPath({0, 0}, 1e6, 0, 180.0 + 1e-9)->segments().size(), std::size_t{2});
    }

    // Held as one arc, half a turn and a little stays where it was asked for: its ends exactly, its
    // middle and its centre within kSamePoint, on the same side, whatever the radius.
    void halfTurnsStayInPlace() {
        for (const double radius : {1e-3, 0.1, 6.35, 1e3, 1e6}) {
            for (const double over : {0.0, 1e-13, 1e-11, 1e-9, 5e-8, 5.7e-8, 5.8e-8, 1e-6, 1e-3}) {
                for (int i = 0; i < 360; ++i) {
                    for (const double sweep : {180.0 + over, -180.0 - over}) {
                        const double start = i + 0.013;
                        const Vec2 centre{500, 300};
                        const auto on = [&](double angle) {
                            return centre + directionDegrees(angle) * radius;
                        };
                        const auto a = arcPath(centre, radius, start, sweep);
                        QVERIFY(a);
                        const Segment& first = a->segments().front();
                        const Vec2 middle =
                            a->segments().size() == 1 ? first.pointAt(0.5) : first.end();
                        QVERIFY(a->start() == on(start) && a->end() == on(start + sweep));
                        QVERIFY(near(middle, on(start + 0.5 * sweep), 1e-6));
                        QVERIFY(std::abs(first.bulge()) <= 1.0 && first.bulge() * sweep > 0.0);
                    }
                }
            }
        }
    }

    // One branch makes circles and the other ellipses; between them nothing may jump.
    void ellipsesFromTheUnitCircle() {
        for (const double radius : {2e-9, 1e-7, 1e-3, 1.0, 1e6, 1e9}) {
            for (const double ratio : {1.0, 1 + 1e-13, 1 + 0.99e-12, 1 + 1.01e-12, 1 + 1e-9,
                                       1 + 1e-7, 1.0009, 3.0, 1e3, 1e6}) {
                for (const bool tall : {false, true}) {
                    const double rx = tall ? radius : radius * ratio;
                    const double ry = tall ? radius * ratio : radius;
                    const double size = 300.0 / std::max(rx, ry);
                    const Vec2 centre{radius, -3 * radius};
                    const Transform matrix{size, 0.2 * size, 0.4 * size, 0.9 * size, 7, 8};
                    const auto outline = ellipseOutline(centre, rx, ry, matrix);
                    QVERIFY(outline && matrix.inverse());
                    for (const Segment& s : outline->segments()) {
                        for (int i = 0; i <= 8; ++i) {
                            // Back on the unit circle, and what is missing there on the sheet.
                            const Vec2 p = (*matrix.inverse())(s.pointAt(i / 8.0)) - centre;
                            const Vec2 q{p.x / rx, p.y / ry};
                            const Vec2 off = q - q * (1 / length(q));
                            QVERIFY(length(matrix.applyToVector({off.x * rx, off.y * ry})) <
                                    0.00105);
                        }
                    }
                }
            }
        }
    }

    void flatArc() {
        // Rises about 1e-10 mm above its chord: a line, as Segment::arc() makes it.
        const auto a = arcPath({5, 5}, 3, 10, 0.001);
        QVERIFY(a);
        QCOMPARE(a->segments().size(), std::size_t{1});
        QCOMPARE(a->segments()[0].kind(), Segment::Kind::Line);
        QCOMPARE(a->end(), (Vec2{5, 5} + directionDegrees(10.001) * 3));
    }

    void arcRefusals() {
        QVERIFY(!arcPath({0, 0}, 1, 0, 0));
        QVERIFY(!arcPath({0, 0}, 1, 0, 360));
        QVERIFY(!arcPath({0, 0}, 1, 0, -360));
        QVERIFY(!arcPath({0, 0}, 0, 0, 90));
        QVERIFY(!arcPath({0, 0}, 1, kNaN, 90));
        QVERIFY(!arcPath({0, 0}, 1, 0, kInf));
    }
};

HOBEL_TEST_MAIN(TestShapes)
#include "tst_shapes.moc"
