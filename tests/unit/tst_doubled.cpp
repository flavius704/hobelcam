// SPDX-License-Identifier: EUPL-1.2
#include "geom/check.h"
#include "geom/doubled.h"
#include "geom/intersect.h"
#include "geom/shapes.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <QTest>

#include <cmath>
#include <random>

using namespace hobel::geom;

namespace {

Contour polyline(const std::vector<Vec2>& points, bool closed = false) {
    ContourBuilder build(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        build.lineTo(points[i]);
    return closed ? *build.close() : *build.open();
}

Contour line(Vec2 a, Vec2 b) {
    return polyline({a, b});
}

Contour square(double x, double y, double side) {
    return polyline({{x, y}, {x + side, y}, {x + side, y + side}, {x, y + side}}, true);
}

// A part of the circle around 0,0, in degrees.
Contour arc(double radius, double from, double to) {
    const auto at = [&](double degrees) {
        const double a = degrees * std::acos(-1.0) / 180.0;
        return Vec2{radius * std::cos(a), radius * std::sin(a)};
    };
    const double bulge = std::tan((to - from) * std::acos(-1.0) / 720.0);
    return *ContourBuilder(at(from)).arcTo(at(to), bulge).open();
}

DoubledOutcome removed(const std::vector<Contour>& contours, bool wholeOnly = false) {
    std::vector<const Contour*> all;
    for (const Contour& contour : contours)
        all.push_back(&contour);
    return removeDoubled(all, {wholeOnly}, [](double) { return true; });
}

QString number(double value) {
    return QString::number(std::round(value * 1000.0) / 1000.0 + 0.0, 'g', 8);
}

// "0,0 10,0" for an open contour, with "closed" behind it for another, and an arc or a curve
// in brackets with the point in its middle.
QString told(const Contour& contour) {
    const auto point = [](Vec2 p) { return number(p.x) + u"," + number(p.y); };
    QString all = point(contour.start());
    for (const Segment& segment : contour.segments()) {
        if (segment.kind() != Segment::Kind::Line)
            all += u" (" + point(segment.pointAt(0.5)) + u")";
        all += u" " + point(segment.end());
    }
    return contour.closed() ? all + u" closed" : all;
}

// One line for each contour: "same", "gone", or what is left of it.
QStringList told(const DoubledOutcome& outcome) {
    QStringList all;
    for (const auto& contour : outcome.contours) {
        QStringList left;
        if (contour)
            for (const Contour& each : *contour)
                left << told(each);
        all << (!contour         ? QStringLiteral("same")
                : left.isEmpty() ? QStringLiteral("gone")
                                 : left.join(u" | "));
    }
    return all;
}

QStringList cutsOf(const DoubledOutcome& outcome) {
    QStringList all;
    for (const DoubledCut& cut : outcome.cuts)
        all << QStringLiteral("%1 at %2,%3 length %4")
                   .arg(cut.contour)
                   .arg(number(cut.at.x), number(cut.at.y), number(cut.length));
    return all;
}

QStringList lines(const char* text) {
    return QString::fromLatin1(text).split(u'\n');
}

double distanceTo(const std::vector<Contour>& contours, Vec2 p) {
    double nearest = INFINITY;
    for (const Contour& contour : contours)
        for (const Segment& segment : contour.segments())
            nearest = std::min(nearest, distance(p, segment.pointAt(nearestParameter(segment, p))));
    return nearest;
}

} // namespace

class TestDoubled : public QObject {
    Q_OBJECT
private slots:
    void single_data() {
        QTest::addColumn<std::vector<Contour>>("contours");
        QTest::addColumn<QString>("left");
        QTest::addColumn<QString>("cuts");

        const Contour base = line({0, 0}, {100, 0});
        QTest::newRow("nothing") << std::vector<Contour>{} << "" << "";
        QTest::newRow("one line") << std::vector{base} << "same" << "";
        QTest::newRow("crossing") << std::vector{base, line({50, -50}, {50, 50})} << "same\nsame"
                                  << "";
        QTest::newRow("end to end")
            << std::vector{base, line({100, 0}, {200, 0})} << "same\nsame" << "";
        QTest::newRow("beside") << std::vector{base, line({0, 0.0011}, {100, 0.0011})}
                                << "same\nsame" << "";
        QTest::newRow("twice") << std::vector{base, base} << "same\ngone" << "1 at 0,0 length 100";
        QTest::newRow("turned round") << std::vector{base, base.reversed()} << "same\ngone"
                                      << "1 at 100,0 length 100";
        QTest::newRow("nearly there") << std::vector{base, line({0, 0.0009}, {100, 0.0009})}
                                      << "same\ngone" << "1 at 0,0.001 length 100";
        QTest::newRow("three times")
            << std::vector{base, base, base.reversed()} << "same\ngone\ngone"
            << "1 at 0,0 length 100\n2 at 100,0 length 100";
        // The first of equals stays although the second is a hair longer.
        QTest::newRow("the first stays")
            << std::vector{base, line({0, 0}, {100.0005, 0})} << "same\ngone"
            << "1 at 0,0 length 100.001";
        QTest::newRow("in pieces")
            << std::vector{line({0, 0}, {30, 0}), line({80, 0}, {30, 0}), base,
                           line({80, 0}, {100, 0})}
            << "gone\ngone\nsame\ngone"
            << "0 at 0,0 length 30\n1 at 80,0 length 50\n3 at 80,0 length 20";
        QTest::newRow("longer stays")
            << std::vector{line({20, 0}, {30, 0}), base} << "gone\nsame" << "0 at 20,0 length 10";
        QTest::newRow("sticks out") << std::vector{base, line({90, 0}, {110, 0})}
                                    << "same\n100,0 110,0" << "1 at 95,0 length 10";
        QTest::newRow("sticks out behind") << std::vector{base, line({10, 0}, {-20, 0})}
                                           << "same\n0,0 -20,0" << "1 at 5,0 length 10";
        QTest::newRow("sticks out on both sides")
            << std::vector{polyline({{40, 0}, {60, 0}, {60, 200}}), base}
            << "same\n0,0 40,0 | 60,0 100,0" << "1 at 50,0 length 20";
        QTest::newRow("chain") << std::vector{line({0, 0}, {50, 0}), line({40, 0}, {89, 0}),
                                              line({80, 0}, {128, 0})}
                               << "same\n50,0 89,0\n89,0 128,0"
                               << "1 at 45,0 length 10\n2 at 84.5,0 length 9";
        // The third lies half on what is left of the second, half where that was cut.
        QTest::newRow("over a cut")
            << std::vector{line({0, 0}, {50, 0}), line({20, 0}, {69, 0}), line({40, 0}, {60, 0})}
            << "same\n50,0 69,0\ngone" << "1 at 35,0 length 30\n2 at 40,0 length 20";
        // Only the shortest of the three pieces in between is cut away with what is around it.
        QTest::newRow("rest of 0.009") << std::vector{base, line({90, 0}, {100.009, 0})}
                                       << "same\ngone" << "1 at 90,0 length 10.009";
        QTest::newRow("rest of 0.011")
            << std::vector{base, line({90, 0}, {100.011, 0})} << "same\n100,0 100.011,0"
            << "1 at 95,0 length 10";
        QTest::newRow("only 0.009")
            << std::vector{base, line({99.991, 0}, {120, 0})} << "same\nsame" << "";
        QTest::newRow("only 0.012")
            << std::vector{base, line({99.988, 0}, {120, 0})} << "same\n100,0 120,0"
            << "1 at 99.994,0 length 0.012";
        // As short as that, but all of it is there already.
        QTest::newRow("tiny and doubled") << std::vector{base, line({50, 0}, {50.005, 0})}
                                          << "same\ngone" << "1 at 50,0 length 0.005";
        // What goes only together with something tiny beside it is not worth a cut.
        QTest::newRow("0.008 beside 0.008")
            << std::vector{line({0, 0}, {120, 0}),
                           polyline({{0.008, 0}, {0.016, 0}, {0.016, -200}})}
            << "same\nsame" << "";
        QTest::newRow("of the same length") << std::vector{base, line({50, 0}, {150, 0})}
                                            << "same\n100,0 150,0" << "1 at 75,0 length 50";
        QTest::newRow("beside, for a part")
            << std::vector{base, line({90, 0.0009}, {110, 0.0009})} << "same\n100,0.001 110,0.001"
            << "1 at 95,0.001 length 10";
        // The second goes there, so that the third is not on anything that stays. Otherwise a pile
        // of lines could wander off.
        QTest::newRow("on what was cut") << std::vector{base, line({90, 0.0008}, {150, 0.0008}),
                                                        line({92, 0.0016}, {110, 0.0016})}
                                         << "same\n100,0.001 150,0.001\n92,0.002 100,0.002"
                                         << "1 at 95,0.001 length 10\n2 at 105,0.002 length 10";
        // The same within one contour.
        QTest::newRow("on what was cut of itself")
            << std::vector{line({-100, 0}, {15, 0}), polyline({{10, 0.0008},
                                                               {20, 0.0008},
                                                               {20, 30},
                                                               {9, 30},
                                                               {9, 0.0016},
                                                               {21, 0.0016}})}
            << "same\n15,0.001 20,0.001 20,30 9,30 9,0.002 15,0.002 | 20,0.002 21,0.002"
            << "1 at 12.5,0.001 length 10";
        QTest::newRow("on a piece that was cut of itself")
            << std::vector{line({-100, 0}, {50, 0}), polyline({{10, 0.0008},
                                                               {20, 0.0008},
                                                               {20, 30},
                                                               {9, 30},
                                                               {9, 0.0016},
                                                               {21, 0.0016}})}
            << "same\n20,0.001 20,30 9,30 9,0.002 21,0.002" << "1 at 15,0.001 length 10";
        // On two at once, which are too far from each other to be the same.
        QTest::newRow("on two") << std::vector{line({0, -0.0008}, {100, -0.0008}),
                                               line({50, 0.0008}, {149, 0.0008}),
                                               line({90, 0}, {110, 0}), line({40, 0}, {60, 0}),
                                               line({80, 0}, {160, 0})}
                                << "same\nsame\ngone\ngone\n149,0 160,0"
                                << "2 at 90,0 length 20\n3 at 40,0 length 20\n"
                                   "4 at 114.5,0 length 69";
        QTest::newRow("on two, one within the other")
            << std::vector{line({0, -0.0008}, {100, -0.0008}),
                           polyline({{50, 0.0008}, {60, 0.0008}, {60, 200}}),
                           line({40, 0}, {80, 0})}
            << "same\nsame\ngone" << "2 at 40,0 length 40";
        QTest::newRow("the longest piece names the place")
            << std::vector{polyline({{0, 0}, {2, 0}, {10, 0}, {10, 10}}), line({-50, 0}, {50, 0})}
            << "10,0 10,10\nsame" << "0 at 6,0 length 10";
        // The short one is not cut and leaves no point behind in the line.
        QTest::newRow("short and long")
            << std::vector{base, polyline({{0, 5}, {40, 5}, {40, 0}, {60, 0}}),
                           polyline({{20, 5}, {20.008, 5}, {20.008, 24}})}
            << "same\n0,5 40,5 40,0\nsame" << "1 at 50,0 length 20";
        // Nor does it where the same line is cut elsewhere.
        QTest::newRow("short beside long")
            << std::vector{base, polyline({{0, 5}, {40, 5}, {40, 0}}),
                           polyline({{20, 5}, {20.008, 5}, {20.008, -200}}),
                           polyline({{40, 30}, {40, 3}, {90, 3}})}
            << "same\n0,5 40,5 | 40,3 40,0\nsame\nsame" << "1 at 40,4 length 2";
        QTest::newRow("far away") << std::vector{line({1e6, 1e6}, {1e6 + 10, 1e6}),
                                                 line({1e6 + 5, 1e6}, {1e6 + 14, 1e6})}
                                  << "same\n1000010,1000000 1000014,1000000"
                                  << "1 at 1000007.5,1000000 length 5";
    }
    void single() {
        QFETCH(std::vector<Contour>, contours);
        QFETCH(QString, left);
        QFETCH(QString, cuts);
        const DoubledOutcome outcome = removed(contours);
        QVERIFY(outcome.isComplete);
        QCOMPARE(told(outcome).join(u'\n'), left);
        QCOMPARE(cutsOf(outcome).join(u'\n'), cuts);
    }

    void closedOnes() {
        const Contour one = square(0, 0, 100);
        // Starts elsewhere, runs the other way, and has more points.
        const Contour same =
            polyline({{100, 50}, {100, 0}, {0, 0}, {0, 30}, {0, 100}, {100, 100}}, true);
        QCOMPARE(told(removed({one, same})), lines("same\ngone"));

        // The open one goes, wherever it comes in the drawing.
        const Contour around = polyline({{0, 0}, {100, 0}, {100, 100}, {0, 100}, {0, 0}});
        QCOMPARE(told(removed({around, one})), lines("gone\nsame"));
        QCOMPARE(told(removed({polyline({{-300, 0}, {500, 0}}), one})),
                 lines("-300,0 0,0 | 100,0 500,0\nsame"));

        // Side by side with a common edge, cut from the smaller one.
        QCOMPARE(told(removed({square(100, 0, 90), one})),
                 lines("100,0 190,0 190,90 100,90\nsame"));
        // The common edge is in the middle of what is left, where the contour started.
        QCOMPARE(told(removed({square(0, 100, 90), one})),
                 lines("90,100 90,190 0,190 0,100\nsame"));
        // Two pieces, one of them over the start.
        QCOMPARE(told(removed(
                     {one, polyline({{0, 0}, {0, 20}, {100, 20}, {100, 40}, {-30, 40}, {-30, 0}},
                                    true)})),
                 lines("same\n100,40 -30,40 -30,0 0,0 | 0,20 100,20"));
    }

    void onItself() {
        QCOMPARE(told(removed({polyline({{0, 0}, {50, 0}, {20, 0}})})), lines("0,0 50,0"));
        // Back over itself and on: the way back is gone, and the rest is a piece of its own.
        QCOMPARE(told(removed({polyline({{0, 0}, {50, 0}, {50, 30}, {50, 0}, {90, 0}})})),
                 lines("0,0 50,0 50,30 | 50,0 90,0"));
        // Twice round stays closed.
        const std::vector<Vec2> round{{0, 0}, {10, 0}, {10, 10}, {0, 10}};
        std::vector<Vec2> twice = round;
        twice.insert(twice.end(), round.begin(), round.end());
        QCOMPARE(told(removed({polyline(twice, true)})), lines("0,0 10,0 10,10 0,10 0,0 closed"));
        // One that was open is not closed, only shortened.
        twice.push_back({0, 0});
        QCOMPARE(told(removed({polyline(twice)})), lines("0,0 10,0 10,10 0,10 0,0"));
        // There and back again in one line each.
        QCOMPARE(told(removed({polyline({{0, 0}, {70, 0}}, true)})), lines("0,0 70,0"));
        // Steps back as small as this are noise.
        const Contour noisy = polyline({{0, 0}, {50, 0}, {49.996, 0}, {100, 0}});
        QCOMPARE(told(removed({noisy})), lines("same"));
        // Longer ones go, and leave no hole.
        QCOMPARE(told(removed({polyline({{0, 0}, {50, 0}, {20, 0}, {90, 0}})})),
                 lines("0,0 50,0 90,0"));
        // Where the numbers are not round, the ends meet only nearly.
        const std::vector<Contour> slanted{polyline({{0, 0}, {5, 1.7}, {2, 0.68}, {9.1, 3.094}})};
        QCOMPARE(told(removed(slanted)), lines("0,0 5,1.7 9.1,3.094"));
        // A way out and back over another contour, between the last piece and the first.
        QCOMPARE(
            told(removed({polyline({{10, 0}, {10, -200}, {100, -200}}, true),
                          polyline({{20, 5}, {20, 15}, {300, 100}}, true),
                          polyline({{0, 0}, {10, 0}, {10, -5}, {10, 0}, {20, 0}, {20, 20}, {0, 20}},
                                   true)})),
            lines("same\nsame\n20,15 20,20 0,20 0,0 10,0 20,0 20,5"));
        // The same way out and back at the very start of it.
        QCOMPARE(
            told(removed({polyline({{10, 0}, {10, -200}, {100, -200}}, true),
                          polyline({{20, 5}, {20, 15}, {300, 100}}, true),
                          polyline({{10, 0}, {10, -5}, {10, 0}, {20, 0}, {20, 20}, {0, 20}, {0, 0}},
                                   true)})),
            lines("same\nsame\n20,15 20,20 0,20 0,0 10,0 20,0 20,5"));
        QCOMPARE(told(removed({polyline({{0, 0}, {50, 0}, {20, 0}, {90, 0}, {90, 40}}, true)})),
                 lines("0,0 50,0 90,0 90,40 0,0 closed"));
        // The same way out and back at the end of it.
        QCOMPARE(told(removed({polyline({{10, 0}, {10, -200}, {100, -200}}, true),
                               polyline({{20, 5}, {20, 15}, {300, 100}}, true),
                               polyline({{20, 5},
                                         {20, 15},
                                         {20, 20},
                                         {0, 20},
                                         {0, 0},
                                         {10, 0},
                                         {10, -5},
                                         {10, 0},
                                         {20, 0}},
                                        true)})),
                 lines("same\nsame\n20,15 20,20 0,20 0,0 10,0 20,0 20,5"));
        QCOMPARE(told(removed({polyline({{0, 0}, {50, 0}, {20, 0}, {90, 0}, {90, 40}}, true)})),
                 lines("0,0 50,0 90,0 90,40 0,0 closed"));
        // The same at the start of a closed one, and with a piece that really is missing.
        QCOMPARE(
            told(removed({polyline({{0, 0}, {30, 0}, {30, 50}, {0, 50}, {0, 0}, {0, 20}}, true)})),
            lines("0,0 30,0 30,50 0,50 0,0 closed"));
        QCOMPARE(
            told(removed({line({30, 20}, {30, 220}),
                          polyline({{0, 0}, {30, 0}, {30, 50}, {0, 50}, {0, 0}, {0, 20}}, true)})),
            lines("30,50 30,220\n0,0 30,0 30,50 0,50 0,0 closed"));
        QCOMPARE(told(removed({line({30, 20}, {30, 220}),
                               polyline({{0, 0}, {30, 0}, {30, 50}, {0, 50}, {0, 0}, {0, 20}})})),
                 lines("same\n0,0 30,0 30,20 | 30,50 0,50 0,0"));
    }

    void arcs() {
        const Contour circle = *ellipseOutline({0, 0}, 100, 100);
        QCOMPARE(told(removed({arc(100, 30, 80), circle})), lines("gone\nsame"));
        QCOMPARE(told(removed({arc(100, 80, 30), arc(100, 0, 90)})), lines("gone\nsame"));
        // Another circle through the same two points.
        QCOMPARE(
            told(removed({arc(100, 0, 90), *ContourBuilder({100, 0}).arcTo({0, 100}, 0.5).open()})),
            lines("same\nsame"));
        const DoubledOutcome half = removed({arc(100, 0, 90), arc(100, 45, 134)});
        QCOMPARE(told(half).first(), QStringLiteral("same"));
        QCOMPARE(half.contours[1]->size(), std::size_t(1));
        const Segment left = half.contours[1]->front().segments().front();
        QVERIFY(left.kind() == Segment::Kind::Arc);
        QVERIFY(distance(left.start(), {0, 100}) < 1e-9);
        QVERIFY(distance(left.end(), arc(100, 45, 134).end()) < 1e-9);
        QVERIFY(distance(left.centre(), {0, 0}) < 1e-6);
        // Two arcs that together are more than the circle: both ends of the second go.
        const DoubledOutcome both = removed({arc(100, 0, 200), arc(100, 180, 379)});
        QCOMPARE(both.contours[1]->size(), std::size_t(1));
        QVERIFY(std::abs(both.contours[1]->front().length() - 100 * std::acos(-1.0) * 160 / 180) <
                1e-6);
        // A line only touches a circle.
        QCOMPARE(told(removed({circle, line({-50, 100}, {50, 100})})), lines("same\nsame"));
    }

    void curves() {
        const Contour curve = *ContourBuilder({0, 0}).cubicTo({30, 80}, {60, -80}, {90, 10}).open();
        const Segment& whole = curve.segments().front();
        const auto pieces = whole.split(0.25);
        const Contour part = *Contour::fromSegments({pieces.second}, false);
        QCOMPARE(told(removed({part, curve})), lines("gone\nsame"));
        // With a tail, so that the curve is the shorter one and falls into two.
        const auto end = pieces.second.split(0.5);
        const Contour tail = *Contour::fromSegments(
            {Segment::line(end.first.start() - Vec2{0, 500}, end.first.start()), end.first}, false);
        const DoubledOutcome cut = removed({curve, tail});
        QVERIFY(!cut.contours[1]);
        QCOMPARE(cut.contours[0]->size(), std::size_t(2));
        QCOMPARE(cut.contours[0]->front().start(), curve.start());
        QVERIFY(distance(cut.contours[0]->front().end(), end.first.start()) < 1e-6);
        QVERIFY(distance(cut.contours[0]->back().start(), end.first.end()) < 1e-6);
        QCOMPARE(cut.contours[0]->back().end(), curve.end());
    }

    void wholeOnly() {
        const Contour one = square(0, 0, 100);
        QCOMPARE(told(removed({one, square(100, 0, 90), line({0, 0}, {50, 0}), one,
                               line({50, 0}, {150, 0}), polyline({{0, 0}, {50, 0}, {20, 0}})},
                              true)),
                 lines("same\nsame\ngone\ngone\ngone\ngone"));
        // Kept whole, so that it hides others there, too.
        QCOMPARE(
            told(removed({line({0, 0}, {50, 0}), line({30, 0}, {70, 0}), line({55, 0}, {65, 0})},
                         true)),
            lines("same\nsame\ngone"));
    }

    void stops() {
        const std::vector contours(300, line({0, 0}, {10, 0}));
        std::vector<Contour> fan;
        for (int i = 0; i < 300; ++i)
            fan.push_back(line({0, 0}, {10, i / 10.0}));
        std::vector<const Contour*> all;
        for (const Contour& contour : fan)
            all.push_back(&contour);
        const auto goOn = [](double) { return true; };
        QVERIFY(removeDoubled(all, {false, 44850}, goOn).isComplete); // 300 * 299 / 2
        QVERIFY(!removeDoubled(all, {false, 44849}, goOn).isComplete);

        int asked = 0;
        double last = 0.0;
        QVERIFY(removeDoubled(all, {}, [&](double part) {
                    ++asked;
                    if (!(part >= last && part <= 1.0))
                        qFatal("%f after %f", part, last);
                    last = part;
                    return true;
                }).isComplete);
        QVERIFY(asked > 100);
        for (int allowed = 0; allowed < asked; ++allowed) {
            int count = 0;
            QVERIFY(!removeDoubled(all, {}, [&](double) { return ++count <= allowed; }).isComplete);
            QCOMPARE(count, allowed + 1);
        }
    }

    // Drawings with much on top of each other. What is left covers the same places, less long
    // by what was cut, and has nothing doubled in it any more.
    void random() {
        std::mt19937 random(17);
        const auto pick = [&](int n) { return int(random() % unsigned(n)); };
        int gone = 0;
        int shorter = 0;
        for (int round = 0; round < 400; ++round) {
            std::vector<Contour> contours;
            for (int n = 2 + pick(8); n > 0; --n) {
                const Vec2 start{pick(5) * 10.0, pick(5) * 10.0};
                if (pick(6) == 0) {
                    const int from = pick(12) * 30;
                    contours.push_back(arc(20, from, from + 30 + pick(10) * 30));
                    continue;
                }
                ContourBuilder build(start);
                Vec2 at = start;
                for (int k = 1 + pick(6); k > 0; --k) {
                    Vec2 next = at;
                    (pick(2) == 0 ? next.x : next.y) = pick(5) * 10.0;
                    if (next == at)
                        continue;
                    if (pick(5) == 0)
                        build.arcTo(next, pick(2) == 0 ? 1.0 : -1.0);
                    else
                        build.lineTo(next);
                    at = next;
                }
                if (const auto made = pick(3) == 0 ? build.close() : build.open())
                    contours.push_back(*made);
            }
            const DoubledOutcome outcome = removed(contours);
            QVERIFY(outcome.isComplete);
            std::vector<Contour> left;
            double lost = 0.0;
            for (std::size_t i = 0; i < contours.size(); ++i) {
                lost += contours[i].length();
                if (!outcome.contours[i]) {
                    left.push_back(contours[i]);
                    continue;
                }
                ++(outcome.contours[i]->empty() ? gone : shorter);
                left.insert(left.end(), outcome.contours[i]->begin(), outcome.contours[i]->end());
            }
            for (const Contour& contour : left)
                lost -= contour.length();
            for (const DoubledCut& cut : outcome.cuts)
                lost -= cut.length;
            QVERIFY2(std::abs(lost) < 1e-6,
                     QByteArray::number(round) + ": " + QByteArray::number(lost));
            for (const Contour& contour : contours)
                for (const Segment& segment : contour.segments())
                    for (int k = 0; k <= 50; ++k)
                        QVERIFY2(distanceTo(left, segment.pointAt(k / 50.0)) < 0.002,
                                 QByteArray::number(round));
            for (const Contour& contour : left)
                for (const Segment& segment : contour.segments())
                    for (int k = 0; k <= 10; ++k)
                        QVERIFY(distanceTo(contours, segment.pointAt(k / 10.0)) < 1e-6);
            std::vector<const Contour*> all;
            for (const Contour& contour : left)
                all.push_back(&contour);
            for (const Finding& f : check(all, {}, [](double) { return true; }).findings)
                QVERIFY2(f.flaw != Flaw::Duplicate && f.flaw != Flaw::Overlap,
                         QByteArray::number(round));
        }
        qInfo("%d gone, %d shorter", gone, shorter);
        QVERIFY(gone > 100 && shorter > 300);
    }

    // Of two that are equally long the first stays, wherever they lie on the sheet. In a drawing
    // that is the topmost.
    void theFirstOfEquallyLongStaysAnywhere() {
        const auto isCut = [](Vec2 at) {
            const std::vector<Contour> lines{
                *ContourBuilder(at).lineTo(at + Vec2{100, 0}).open(),
                *ContourBuilder(at + Vec2{50, 0}).lineTo(at + Vec2{150, 0}).open()};
            const DoubledOutcome outcome = removed(lines);
            return std::pair(outcome.contours[0].has_value(), outcome.contours[1].has_value());
        };
        const auto first = isCut({0, 0});
        QVERIFY(!first.first && first.second);
        for (int i = 0; i < 400; ++i)
            QVERIFY2(isCut({0.1 * i + 0.3, 0.7 * i + 0.1}) == first, QByteArray::number(i));
    }

    void doesNotTakeLong() {
        // Two grids of 10,000 squares on top of each other, with every edge there four times.
        std::vector<Contour> contours;
        for (int copy = 0; copy < 2; ++copy)
            for (int x = 0; x < 100; ++x)
                for (int y = 0; y < 100; ++y)
                    contours.push_back(square(x, y, 1));
        hobel::test::WorkTimer timer;
        const DoubledOutcome outcome = removed(contours);
        qInfo("%lld ms", timer.elapsed());
        QVERIFY(outcome.isComplete);
        double left = 0.0;
        for (std::size_t i = 0; i < contours.size(); ++i)
            if (!outcome.contours[i])
                left += contours[i].length();
            else
                for (const Contour& contour : *outcome.contours[i])
                    left += contour.length();
        QVERIFY(std::abs(left - 2 * 101 * 100) < 1e-6);
#ifdef __SANITIZE_ADDRESS__
        constexpr int kMost = 100'000; // about 20 s of work there
#else
        constexpr int kMost = 20'000;
#endif
        QVERIFY2(timer.elapsed() < kMost, QByteArray::number(timer.elapsed()));
    }
};

HOBEL_TEST_MAIN(TestDoubled)
#include "tst_doubled.moc"
