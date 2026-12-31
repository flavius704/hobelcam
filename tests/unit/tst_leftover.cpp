// SPDX-License-Identifier: EUPL-1.2
#include "geom/compare.h"
#include "geom/leftover.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;

namespace {

// As in review_leftover.cpp: with the address sanitizer, and beside other tests, it takes longer.
#ifdef __SANITIZE_ADDRESS__
constexpr qint64 kSlower = 6;
#else
constexpr qint64 kSlower = 1;
#endif

Contour polyline(const std::vector<Vec2>& points, bool closed) {
    ContourBuilder build(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        build.lineTo(points[i]);
    return closed ? *build.close() : *build.open();
}

Contour box(double x, double y, double width, double height) {
    return polyline({{x, y}, {x + width, y}, {x + width, y + height}, {x, y + height}}, true);
}

Contour circle(Vec2 centre, double radius) {
    const Vec2 right{centre.x + radius, centre.y};
    return *ContourBuilder(right)
                .arcTo({centre.x - radius, centre.y}, 1.0)
                .arcTo(right, 1.0)
                .close();
}

const Bounds kSheet{{0.0, 0.0}, {2500.0, 1250.0}};

QString told(const std::optional<Leftover>& one) {
    if (!one)
        return QStringLiteral("none");
    QString all = QStringLiteral("%1x%2 at %3,%4:")
                      .arg(one->kept.width())
                      .arg(one->kept.height())
                      .arg(one->kept.min.x)
                      .arg(one->kept.min.y);
    for (const Vec2 p : one->line)
        all += QStringLiteral(" %1,%2").arg(p.x).arg(p.y);
    return all;
}

QString str(const char* text) {
    return QString::fromLatin1(text);
}

// The largest free rectangle in a corner of the sheet, by trying all with whole sides. With
// `isStraight` only those that go along a whole side.
double largest(const std::vector<Bounds>& parts, int width, int height, int distance,
               bool isStraight) {
    double best = 0.0;
    for (int w = 1; w <= width; ++w)
        for (int h = 1; h <= height; ++h) {
            if (isStraight && w != width && h != height)
                continue;
            if (w * h <= best)
                continue;
            for (const Vec2 at : {Vec2{0, 0}, Vec2(width - w, 0), Vec2(0, height - h),
                                  Vec2(width - w, height - h)}) {
                const bool isFree = std::ranges::none_of(parts, [&](const Bounds& p) {
                    return p.min.x - distance < at.x + w && p.max.x + distance > at.x &&
                           p.min.y - distance < at.y + h && p.max.y + distance > at.y;
                });
                if (isFree)
                    best = w * h;
            }
        }
    return best;
}

} // namespace

class TestLeftover : public QObject {
    Q_OBJECT

private slots:
    // The owner's example: a third of a sheet of plywood is used.
    void keepsTheRestOfASheet() {
        const auto found = leftovers({box(20, 20, 380, 1200), box(420, 20, 380, 600)}, kSheet, 20);
        QVERIFY(!found.isAllFree);
        QCOMPARE(told(found.straight), str("1680x1250 at 820,0: 820,0 820,1250"));
        QCOMPARE(told(found.cornered), str("none"));
    }

    void goesToEachSide_data() {
        QTest::addColumn<double>("x");
        QTest::addColumn<double>("y");
        QTest::addColumn<double>("width");
        QTest::addColumn<double>("height");
        QTest::addColumn<QString>("line");
        QTest::newRow("right") << 0.0 << 0.0 << 90.0 << 1250.0
                               << str("2400x1250 at 100,0: 100,0 100,1250");
        QTest::newRow("left") << 2410.0 << 0.0 << 90.0 << 1250.0
                              << str("2400x1250 at 0,0: 2400,0 2400,1250");
        QTest::newRow("up") << 0.0 << 0.0 << 2500.0 << 90.0
                            << str("2500x1150 at 0,100: 0,100 2500,100");
        QTest::newRow("down") << 0.0 << 1160.0 << 2500.0 << 90.0
                              << str("2500x1150 at 0,0: 0,1150 2500,1150");
    }
    void goesToEachSide() {
        QFETCH(double, x);
        QFETCH(double, y);
        QFETCH(double, width);
        QFETCH(double, height);
        const auto found = leftovers({box(x, y, width, height)}, kSheet, 10);
        QTEST(told(found.straight), "line");
        QCOMPARE(told(found.cornered), str("none"));
    }

    void theSameElsewhere_data() {
        QTest::addColumn<std::vector<Contour>>("parts");
        QTest::newRow("full height") << std::vector{box(0.0, 0.0, 100.1, 140.6)};
        QTest::newRow("nearly full height") << std::vector{box(10.0, 4.95, 90.1, 130.7)};
        QTest::newRow("full width") << std::vector{box(4.95, 4.95, 290.3, 40.1)};
        QTest::newRow("in a corner") << std::vector{box(0.1, 0.3, 90.1, 40.7)};
        QTest::newRow("in the middle") << std::vector{box(120.1, 40.3, 60.0, 60.0)};
        QTest::newRow("two") << std::vector{box(10.1, 10.3, 60.1, 50.7),
                                            box(80.3, 10.3, 60.1, 20.7)};
    }

    // Where the job lies on the sheet changes the last digits of everything, and nothing else.
    void theSameElsewhere() {
        QFETCH(const std::vector<Contour>, parts);
        const Bounds sheet{{0.0, 0.0}, {300.2, 140.6}};
        const auto left = [&](Vec2 by) {
            std::vector<Contour> moved;
            for (const Contour& part : parts)
                moved.push_back(part.transformed(Transform::translation(by)));
            return leftovers(moved, {sheet.min + by, sheet.max + by}, 4.95);
        };
        const Leftovers first = left({});
        for (int i = 1; i < 60; ++i) {
            const Vec2 by{0.1 * i, 0.7 * i};
            const Leftovers other = left(by);
            QCOMPARE(other.isAllFree, first.isAllFree);
            for (const auto which : {&Leftovers::straight, &Leftovers::cornered}) {
                const std::optional<Leftover>& a = first.*which;
                const std::optional<Leftover>& b = other.*which;
                QCOMPARE(b.has_value(), a.has_value());
                if (!a)
                    continue;
                QCOMPARE(b->line.size(), a->line.size());
                for (std::size_t n = 0; n < a->line.size(); ++n)
                    QVERIFY2(isSame(a->line[n] + by, b->line[n], tol::kCurve),
                             qPrintable(QStringLiteral("moved %1 times, node %2").arg(i).arg(n)));
            }
        }
    }

    // Parts along the left and the bottom edge.
    void turnsOnce() {
        const auto found = leftovers({box(0, 0, 490, 1250), box(0, 0, 2500, 240)}, kSheet, 10);
        QCOMPARE(told(found.straight), str("none"));
        QCOMPARE(told(found.cornered), str("2000x1000 at 500,250: 500,1250 500,250 2500,250"));
        const auto other = leftovers({box(0, 0, 490, 700), box(0, 0, 2000, 240)}, kSheet, 10);
        QCOMPARE(told(other.straight), str("2500x540 at 0,710: 0,710 2500,710"));
        QCOMPARE(told(other.cornered), str("2000x1000 at 500,250: 500,1250 500,250 2500,250"));
    }

    void findsNothing() {
        const auto full = leftovers({box(10, 10, 2480, 1230)}, kSheet, 10);
        QVERIFY(!full.isAllFree && !full.straight && !full.cornered);
        // A strip that nobody can hold.
        const auto strip = leftovers({box(0, 0, 2499.95, 1250)}, kSheet, 0);
        QVERIFY(!strip.isAllFree && !strip.straight && !strip.cornered);
        const auto around = leftovers({box(-10, -10, 2600, 1300)}, kSheet, 0);
        QVERIFY(!around.isAllFree && !around.straight && !around.cornered);
    }

    void nothingIsInTheWay() {
        QVERIFY(leftovers({}, kSheet, 10).isAllFree);
        // Put aside, and just far enough.
        QVERIFY(leftovers({box(2510, 0, 100, 100)}, kSheet, 10).isAllFree);
        const auto near = leftovers({box(2509, 0, 100, 100)}, kSheet, 10);
        QVERIFY(!near.isAllFree);
        QCOMPARE(told(near.straight), str("2499x1250 at 0,0: 2499,0 2499,1250"));
        const auto aside = leftovers({box(0, 0, 90, 90), box(3000, 0, 100, 1250)}, kSheet, 10);
        QCOMPARE(told(aside.straight), str("2400x1250 at 100,0: 100,0 100,1250"));
    }

    // Inside a part nothing is free, though no line is near.
    void isNeverInsideAPart() {
        for (const Contour& part : {box(-500, -500, 2000, 1500), circle({0, 0}, 1200)})
            for (const double distance : {0.0, 10.0, 600.0}) {
                const Bounds all = part.bounds();
                const auto found = leftovers({part}, kSheet, distance);
                QCOMPARE(told(found.cornered), str("none"));
                QCOMPARE(found.straight->kept.min.x, all.max.x + distance);
            }
    }

    void followsRoundParts() {
        // The corner of the cut is where the distance along X and Y to the circle is 100.
        const auto found = leftovers({circle({0, 0}, 1000)}, {{0, 0}, {1200, 1200}}, 100);
        QVERIFY(found.straight && found.cornered);
        QCOMPARE(told(found.straight), str("100x1200 at 1100,0: 1100,0 1100,1200"));
        const Vec2 inner = found.cornered->line[1];
        double best = 0.0;
        for (double a = 0.0; a < 1.5707; a += 1e-5)
            best = std::max(best, (1100 - 1000 * std::cos(a)) * (1100 - 1000 * std::sin(a)));
        const double kept = found.cornered->kept.width() * found.cornered->kept.height();
        QVERIFY(kept <= best + 1e-6);
        QVERIFY(kept >= best - tol::kLeftoverStep * 2400);
        QVERIFY(std::hypot(inner.x - 100, inner.y - 100) >= 1000 - 1e-9);
    }

    // Beside a slanted line, where the largest one is known: up to the step, and not ten of them.
    void isWithinTheStep() {
        for (double shift = 0.0; shift < 1.0; shift += 0.07) {
            const double x0 = 2500.0 + 2.0 * shift;
            const auto found =
                leftovers({polyline({{0, 1250 + shift}, {x0, 0}}, false)}, kSheet, 0);
            QVERIFY(found.cornered);
            const Bounds& kept = found.cornered->kept;
            // x y on the line, at its largest. The rectangle above the line is smaller.
            const double best = (1250 + shift) * (1250 + shift) / 2.0;
            const double area = kept.width() * kept.height();
            QVERIFY(area <= best + 1e-6);
            QVERIFY2(area >= best - tol::kLeftoverStep * (kept.width() + kept.height()),
                     qPrintable(QString::number(best - area)));
        }
    }

    // Of two equal ones the one further right, and then further up.
    void choosesBetweenEqualOnes() {
        const Bounds square{{0, 0}, {1000, 1000}};
        const auto middle = leftovers({box(400, 400, 200, 200)}, square, 0);
        QCOMPARE(told(middle.straight), str("400x1000 at 600,0: 600,0 600,1000"));
        const auto levels = leftovers({box(0, 400, 1000, 200)}, square, 0);
        QCOMPARE(told(levels.straight), str("1000x400 at 0,600: 0,600 1000,600"));
        // Parts across the middle both ways: all four corners are equal.
        const auto cross = leftovers({box(0, 400, 1000, 200), box(400, 0, 200, 1000)}, square, 0);
        QCOMPARE(told(cross.cornered), str("400x400 at 600,600: 600,1000 600,600 1000,600"));
    }

    // A circle that passes just outside the corner of what is in the way, and one just inside.
    void grazesTheCorner() {
        const Bounds square{{0, 0}, {1000, 1000}};
        const std::vector<Contour> others{box(900, 0, 100, 1000), box(0, 900, 1000, 100)};
        for (const double by : {-0.03, 0.03}) {
            // Its point at 45 degrees is that far from (-20, -20), outwards or inwards.
            const double r = 100.0;
            const double c = -20.0 + (by - r) / std::numbers::sqrt2;
            std::vector<Contour> drawn = others;
            drawn.push_back(circle({c, c}, r));
            const auto found = leftovers(drawn, square, 20);
            const bool hasRoom = found.cornered && found.cornered->kept.min.x == 0.0 &&
                                 found.cornered->kept.min.y == 0.0;
            QCOMPARE(hasRoom, by < 0.0);
        }
    }

    // Each next one is nearer to a corner than the last.
    void circlesThroughOnePointAreQuick() {
        std::vector<Contour> drawn;
        for (int i = 1; i <= 2000; ++i) {
            const double r = 1750.0 * i / 2000;
            drawn.push_back(circle({1250 + r, 1250}, r));
        }
        hobel::test::WorkTimer timer;
        leftovers(drawn, {{0, 0}, {2500, 2500}}, 20);
        QVERIFY2(timer.elapsed() < 2000 * kSlower, qPrintable(QString::number(timer.elapsed())));
    }

    void isAsLargeAsPossible() {
        std::mt19937 random(518);
        const auto upTo = [&](int most) { return int(random() % unsigned(most + 1)); };
        int cornered = 0;
        int straight = 0;
        for (int round = 0; round < 1500; ++round) {
            const int width = 10 + upTo(30);
            const int height = 10 + upTo(20);
            const int distance = upTo(3);
            std::vector<Bounds> parts;
            std::vector<Contour> drawn;
            for (int i = 1 + upTo(4); i > 0; --i) {
                const int x = upTo(width + 10) - 8;
                const int y = upTo(height + 10) - 8;
                const int w = 1 + upTo(width / 2);
                const int h = 1 + upTo(height / 2);
                parts.push_back({Vec2(x, y), Vec2(x + w, y + h)});
                drawn.push_back(box(x, y, w, h));
            }
            const auto found = leftovers(drawn, {{0, 0}, Vec2(width, height)}, distance);
            const auto area = [](const std::optional<Leftover>& one) {
                return one ? one->kept.width() * one->kept.height() : 0.0;
            };
            const double all = width * height;
            const double line = largest(parts, width, height, distance, true);
            const double corner = largest(parts, width, height, distance, false);
            QCOMPARE(found.isAllFree, line == all);
            if (found.isAllFree)
                continue;
            QCOMPARE(area(found.straight), line);
            QCOMPARE(area(found.cornered), corner > line ? corner : 0.0);
            straight += found.straight.has_value();
            cornered += found.cornered.has_value();
            for (const auto& one : {found.straight, found.cornered})
                if (one) {
                    const Bounds& k = one->kept;
                    QVERIFY(k.min.x >= 0 && k.min.y >= 0 && k.max.x <= width && k.max.y <= height);
                    QVERIFY(std::ranges::none_of(parts, [&](const Bounds& p) {
                        return p.min.x - distance < k.max.x && p.max.x + distance > k.min.x &&
                               p.min.y - distance < k.max.y && p.max.y + distance > k.min.y;
                    }));
                    // From edge to edge, along the free side.
                    for (const Vec2 end : {one->line.front(), one->line.back()})
                        QVERIFY(end.x == 0 || end.y == 0 || end.x == width || end.y == height);
                    Bounds line2;
                    for (const Vec2 p : one->line)
                        line2.include(p);
                    if (one->line.size() == 3)
                        QCOMPARE(line2, k);
                }
        }
        QVERIFY(straight > 300 && cornered > 300);
    }

    // Further out than a project goes, places are further apart than kSamePoint. What is left of a
    // curve between two of them cannot be halved, and the search has to end there.
    void endsWherePlacesAreFarApart() {
        for (const double d : {1e9, 1e11, 1e12, 1e13, 1e15}) {
            std::mt19937 random(7);
            const auto between = [&](double least, double most) {
                return d * std::lerp(least, most, double(random() % 1000) / 1000);
            };
            for (int i = 0; i < 1500; ++i) {
                // One call in each statement: the order within one is the compiler's.
                Vec2 ends[4];
                const double left[4] = {-1.2, -1.1, -1.0, -1.0};
                const double right[4] = {-1.0, -1.0, -0.9, -0.8};
                for (int k = 0; k < 4; ++k) {
                    ends[k].x = between(left[k], right[k]);
                    ends[k].y = between(0.0, 1.0);
                }
                ContourBuilder build(ends[0]);
                const Contour curve = *build.cubicTo(ends[1], ends[2], ends[3]).open();
                leftovers({curve}, {{0, 0}, {1000, 1000}}, d);
            }
        }
    }

    void isQuick() {
        std::vector<Contour> drawn;
        for (int i = 0; i < 20000; ++i)
            drawn.push_back(circle({(i % 200) * 10.0, (i / 200) * 10.0}, 4));
        drawn.push_back(polyline({{-1e6, -1e6}, {1e6, 1e6 + 300}}, false));
        hobel::test::WorkTimer timer;
        leftovers(drawn, kSheet, 10);
        QVERIFY2(timer.elapsed() < 3000 * kSlower, qPrintable(QString::number(timer.elapsed())));
    }
};

HOBEL_TEST_MAIN(TestLeftover)
#include "tst_leftover.moc"
