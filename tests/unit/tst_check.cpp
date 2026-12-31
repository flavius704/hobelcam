// SPDX-License-Identifier: EUPL-1.2
#include "geom/check.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

Contour through(const std::vector<Vec2>& points, bool closed = false) {
    ContourBuilder build(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        build.lineTo(points[i]);
    return closed ? *build.close() : *build.open();
}

Contour square(double x, double y, double side) {
    return through({{x, y}, {x + side, y}, {x + side, y + side}, {x, y + side}}, true);
}

Contour one(const Segment& segment) {
    return *Contour::fromSegments({segment}, false);
}

CheckReport look(const std::vector<Contour>& contours, const CheckOptions& options = {}) {
    std::vector<const Contour*> all;
    for (const Contour& contour : contours)
        all.push_back(&contour);
    return check(all, options, [](double) { return true; });
}

QString name(Flaw flaw) {
    switch (flaw) {
    case Flaw::Open:
        return QStringLiteral("open");
    case Flaw::Gap:
        return QStringLiteral("gap");
    case Flaw::Duplicate:
        return QStringLiteral("duplicate");
    case Flaw::Overlap:
        return QStringLiteral("overlap");
    case Flaw::SelfCrossing:
        return QStringLiteral("crossing");
    case Flaw::TinySegments:
        return QStringLiteral("tiny");
    }
    return {};
}

QString number(double value) {
    const QString text = QString::number(value, 'f', 4);
    return text == u"-0.0000" ? QStringLiteral("0.0000") : text;
}

// "gap 0 1 at 10.0000,0.0000 size 0.0050" and so on, without those named in `without`.
QStringList told(const CheckReport& report, const QStringList& without = {}) {
    QStringList all;
    for (const Finding& f : report.findings) {
        if (without.contains(name(f.flaw)))
            continue;
        QString line = QStringLiteral("%1 %2 %3 at %4,%5 size %6")
                           .arg(name(f.flaw))
                           .arg(f.first)
                           .arg(f.second)
                           .arg(number(f.at.x), number(f.at.y), number(f.size));
        if (f.count != 1)
            line += QStringLiteral(" x%1").arg(f.count);
        all.append(line);
    }
    return all;
}

QStringList lines(std::initializer_list<const char*> all) {
    QStringList list;
    for (const char* line : all)
        list.append(QString::fromLatin1(line));
    return list;
}

const QStringList kNoEnds{QStringLiteral("open"), QStringLiteral("gap")};

} // namespace

class TestCheck : public QObject {
    Q_OBJECT

private slots:
    void nothing() {
        QVERIFY(look({}).findings.empty());
        QVERIFY(look({}).isComplete);
        // Sharing a corner, crossing each other and lying inside each other are no flaws.
        const auto report = look({square(0, 0, 10), square(10, 10, 5), square(5, 5, 8),
                                  square(2, 2, 1), *ellipseOutline({50, 50}, 10, 10)});
        QCOMPARE(told(report), QStringList());
        QVERIFY(report.isComplete);
    }

    void openAndGaps() {
        // The ends at 10,0 are 0.01 apart, which still counts, those at 20,0 a bit more.
        QCOMPARE(told(look({through({{0, 0}, {10, 0}}), through({{10, 0.01}, {20, 5}, {20, 0}}),
                            through({{20.0101, 0}, {30, 0}})})),
                 lines({"open 0 0 at 0.0000,0.0000 size 10.0000",
                        "open 1 1 at 10.0000,0.0100 size 10.0000",
                        "open 2 2 at 20.0101,0.0000 size 9.9899",
                        "gap 0 1 at 10.0000,0.0000 size 0.0100"}));
        CheckOptions wide;
        wide.gap = 0.0102;
        QCOMPARE(told(look({through({{0, 0}, {10, 0}}), through({{20, 0}, {10.0101, 0}})}, wide),
                      {QStringLiteral("open")}),
                 lines({"gap 0 1 at 10.0000,0.0000 size 0.0101"}));
    }

    void gapInOneContour() {
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 10}, {0, 0.004}})})),
                 lines({"open 0 0 at 0.0000,0.0000 size 0.0040",
                        "gap 0 0 at 0.0000,0.0000 size 0.0040"}));
        // Closed in all but name: the ends are at the same place.
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 10}, {0, 0}})})),
                 lines({"open 0 0 at 0.0000,0.0000 size 0.0000",
                        "gap 0 0 at 0.0000,0.0000 size 0.0000"}));
    }

    void gapWithTheNearest() {
        // Three ends together: each with its nearest, not every pair.
        QCOMPARE(told(look({through({{0, 0}, {-10, 0}}), through({{0.002, 0}, {10, 10}}),
                            through({{0.007, 0}, {10, -10}})}),
                      {QStringLiteral("open")}),
                 lines({"gap 0 1 at 0.0000,0.0000 size 0.0020",
                        "gap 1 2 at 0.0020,0.0000 size 0.0050"}));
        // A thousand at one point do not give half a million.
        std::vector<Contour> star;
        for (int i = 0; i < 1000; ++i)
            star.push_back(
                through({{0, 0}, {100 * std::cos(i * 0.006), 100 * std::sin(i * 0.006)}}));
        const auto report = look(star);
        QVERIFY(report.isComplete);
        const auto gaps = std::ranges::count(report.findings, Flaw::Gap, &Finding::flaw);
        QVERIFY(gaps >= 500 && gaps <= 1000);
    }

    void duplicates_data() {
        QTest::addColumn<double>("shift");
        QTest::addColumn<bool>("same");
        QTest::newRow("exact") << 0.0 << true;
        QTest::newRow("just near enough") << 0.00099 << true;
        QTest::newRow("just too far") << 0.00101 << false;
    }

    void duplicates() {
        QFETCH(double, shift);
        QFETCH(bool, same);
        const QStringList expected =
            same ? lines({"duplicate 0 1 at 0.0000,0.0000 size 0.0000"}) : QStringList();
        const Contour base = square(0, 0, 10);
        const auto check = [&](const Contour& other) {
            QCOMPARE(told(look({base, other}), {QStringLiteral("overlap")}), expected);
            QCOMPARE(look({base, other}).findings.empty(), false);
        };
        const double y = shift;
        if (!same) { // then it is no overlap either
            QCOMPARE(told(look({base, square(0, y, 10)}), {QStringLiteral("overlap")}), expected);
            return;
        }
        check(square(0, y, 10));
        check(square(0, y, 10).reversed());
        check(through({{10, 10 + y}, {0, 10 + y}, {0, y}, {10, y}}, true));
        check(through({{5, y}, {10, y}, {10, 10 + y}, {0, 10 + y}, {0, y}}, true));
        check(through({{0, y}, {0, 10 + y}, {3, 10 + y}, {10, 10 + y}, {10, y}, {7, y}}, true));
    }

    void duplicateCurves() {
        const Contour circle = *ellipseOutline({5, 5}, 5, 5);
        const Segment cubic = Segment::cubic({0, 0}, {10, 30}, {50, -30}, {60, 10});
        const auto [left, right] = cubic.split(0.5);
        const auto [some, rest] = cubic.split(0.3);
        const Contour whole = one(cubic);
        const Contour halves = *Contour::fromSegments({left, right}, false);
        const Contour parts = *Contour::fromSegments({some, rest}, false);
        const auto turned = circle.transformed(Transform::rotationDegrees(33, {5, 5}));
        const QString duplicate = QStringLiteral("duplicate");
        const auto isSame = [&](const Contour& a, const Contour& b) {
            const auto report = look({a, b});
            return std::ranges::count(report.findings, Flaw::Duplicate, &Finding::flaw) == 1 &&
                   std::ranges::count(report.findings, Flaw::Overlap, &Finding::flaw) == 0;
        };
        QVERIFY(isSame(circle, turned));
        QVERIFY(isSame(circle, turned.reversed()));
        QVERIFY(isSame(whole, halves));
        QVERIFY(isSame(halves, whole.reversed()));
        QVERIFY(isSame(halves, parts));
        // The same ends and the same box, but the other side of the diagonal.
        QVERIFY(
            !isSame(through({{0, 0}, {10, 0}, {10, 10}}), through({{0, 0}, {0, 10}, {10, 10}})));
        // An open one is not the same as a closed one that covers it.
        QVERIFY(!isSame(square(0, 0, 10), through({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0}})));
        // Two of three sides, with the same box.
        QVERIFY(!isSame(square(0, 0, 10), through({{0, 0}, {10, 0}, {10, 10}}, true)));
    }

    void manyCopies() {
        // Each with the first, not with each other, and nothing else about them.
        const auto report = look({square(0, 0, 10), square(20, 0, 10), square(0, 0, 10),
                                  square(0, 0, 10), square(20, 0, 10)});
        QCOMPARE(told(report), lines({"duplicate 0 2 at 0.0000,0.0000 size 0.0000",
                                      "duplicate 0 3 at 0.0000,0.0000 size 0.0000",
                                      "duplicate 1 4 at 20.0000,0.0000 size 0.0000"}));
        // What crosses itself is told of the first only.
        const Contour bow = through({{0, 0}, {10, 10}, {10, 0}, {0, 10}}, true);
        QCOMPARE(told(look({bow, bow})), lines({"duplicate 0 1 at 0.0000,0.0000 size 0.0000",
                                                "crossing 0 0 at 5.0000,5.0000 size 0.0000"}));
    }

    void overlaps() {
        // Two squares side by side share a side, or a part of one.
        QCOMPARE(told(look({square(0, 0, 10), square(10, 0, 10)})),
                 lines({"overlap 0 1 at 10.0000,5.0000 size 10.0000"}));
        QCOMPARE(told(look({square(0, 0, 10), square(10, 6, 10)})),
                 lines({"overlap 0 1 at 10.0000,8.0000 size 4.0000"}));
        // The stretches of one pair are told once, with the place of the longest.
        QCOMPARE(told(look({square(0, 0, 10), through({{0, 0}, {10, 0}, {10, 4}})}), kNoEnds),
                 lines({"overlap 0 1 at 5.0000,0.0000 size 14.0000"}));
        // On both sides of the tolerance.
        QCOMPARE(told(look({square(0, 0, 10), square(10.0009, 0, 10)})).size(), 1);
        QCOMPARE(told(look({square(0, 0, 10), square(10.0011, 0, 10)})), QStringList());
        // End to end is no overlap, with a hundredth in common neither.
        QCOMPARE(told(look({through({{0, 0}, {10, 0}}), through({{10, 0}, {20, 0}})}), kNoEnds),
                 QStringList());
        QCOMPARE(told(look({through({{0, 0}, {10, 0}}), through({{9.991, 0}, {20, 0}})}), kNoEnds),
                 QStringList());
        QCOMPARE(told(look({through({{0, 0}, {10, 0}}), through({{9.989, 0}, {20, 0}})}), kNoEnds),
                 lines({"overlap 0 1 at 9.9945,0.0000 size 0.0110"}));
    }

    void overlappingCurves() {
        // A quarter and a half of the same circle, in two directions.
        const double quarter = std::tan(pi / 8);
        const Contour half = one(Segment::arc({10, 0}, {-10, 0}, 1.0));
        const Contour part = one(Segment::arc({0, 10}, {10, 0}, -quarter));
        const auto arcs = look({half, part});
        QCOMPARE(told(arcs, kNoEnds), lines({"overlap 0 1 at 7.0711,7.0711 size 15.7080"}));
        // Parts of one cubic: 0 to 0.6 and 0.4 to 1.
        const Segment cubic = Segment::cubic({0, 0}, {10, 30}, {50, -30}, {60, 10});
        const auto parts =
            look({one(cubic.split(0.6).first), one(cubic.split(0.4).second.reversed())});
        const double shared = cubic.split(0.6).first.split(0.4 / 0.6).second.length();
        const auto found = std::ranges::find(parts.findings, Flaw::Overlap, &Finding::flaw);
        QVERIFY(found != parts.findings.end());
        QVERIFY(std::abs(found->size - shared) < 1e-6);
        // Touching from outside, from inside, and crossing at a small angle are no overlaps.
        const Contour big = *ellipseOutline({0, 0}, 100, 100);
        QCOMPARE(told(look({big, *ellipseOutline({200, 0}, 100, 100)})), QStringList());
        QCOMPARE(told(look({big, *ellipseOutline({1, 0}, 99, 99)})), QStringList());
        QCOMPARE(told(look({through({{0, 0}, {1000, 0}}), through({{0, -1}, {1000, 1}})}), kNoEnds),
                 QStringList());
        QCOMPARE(told(look({through({{100, -50}, {100, 50}}), big}), kNoEnds), QStringList());
    }

    void overlapWithItself() {
        // Out and back again, and only a part of the way back.
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {4, 0}})}), kNoEnds),
                 lines({"overlap 0 0 at 7.0000,0.0000 size 6.0000"}));
        QCOMPARE(
            told(look({through({{0, 0}, {10, 0}, {10, 5}, {20, 5}, {20, 0}, {8, 0}})}), kNoEnds),
            lines({"overlap 0 0 at 9.0000,0.0000 size 2.0000",
                   "crossing 0 0 at 10.0000,0.0000 size 0.0000"}));
    }

    void crossings() {
        QCOMPARE(told(look({through({{0, 0}, {10, 10}, {10, 0}, {0, 10}}, true)})),
                 lines({"crossing 0 0 at 5.0000,5.0000 size 0.0000"}));
        // Touching itself with a corner, and just not.
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 5}, {5, 0}, {0, 5}}, true)})),
                 lines({"crossing 0 0 at 5.0000,0.0000 size 0.0000"}));
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 5}, {5, 0.0001}, {0, 5}}, true)})),
                 QStringList());
        // Corner on corner is one place, though four pairs of segments meet there.
        QCOMPARE(told(look({through({{0, 0}, {5, 5}, {10, 0}, {10, 10}, {5, 5}, {0, 10}}, true)})),
                 lines({"crossing 0 0 at 5.0000,5.0000 size 0.0000"}));
        // Counted, with the first along the contour.
        QCOMPARE(
            told(look({through({{0, 0}, {30, 0}, {30, 5}, {25, -5}, {20, 5}, {15, -5}, {10, 5}})}),
                 kNoEnds),
            lines({"crossing 0 0 at 12.5000,0.0000 size 0.0000 x4"}));
        // An open one that ends on itself.
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 10}, {5, 10}, {5, 0}})}), kNoEnds),
                 lines({"crossing 0 0 at 5.0000,0.0000 size 0.0000"}));
        // Two arcs of a closed contour that meet at both ends, and a lone circle, do not.
        QCOMPARE(told(look({*Contour::fromSegments(
                     {Segment::arc({10, 0}, {-10, 0}, 1.0), Segment::arc({-10, 0}, {10, 0}, 1.0)},
                     true)})),
                 QStringList());
    }

    void endsAreNoCrossings() {
        // Closed in all but name: that is a gap, and no crossing.
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 10}, {0, 0}})}), kNoEnds),
                 QStringList());
    }

    void crossingWithItsNeighbour() {
        // A line that leaves an arc and comes back over it.
        const Segment arc = Segment::arc({0, 0}, {10, 0}, 1.0); // below the axis
        const auto report =
            look({*Contour::fromSegments({arc, Segment::line({10, 0}, {0, -4})}, false)});
        // On the circle about 5,0: (10 - 10 t - 5)^2 + (4 t)^2 = 25 at t = 100 / 116.
        QCOMPARE(told(report, kNoEnds), lines({"crossing 0 0 at 1.3793,-3.4483 size 0.0000"}));
    }

    void loopInOneCubic() {
        // Symmetric about x = 5, so it crosses itself there.
        const auto loop = look({one(Segment::cubic({0, 0}, {20, 20}, {-10, 20}, {10, 0}))});
        const auto found = std::ranges::find(loop.findings, Flaw::SelfCrossing, &Finding::flaw);
        QVERIFY(found != loop.findings.end());
        QCOMPARE(found->count, std::size_t(1));
        QVERIFY(std::abs(found->at.x - 5.0) < 1e-9);
        // x(t) = 60 t - 150 t^2 + 100 t^3 is 5 at t = 1/2 and where 100 t^2 - 100 t + 10 = 0.
        const double t = 0.5 - std::sqrt(0.15);
        QVERIFY(std::abs(found->at.y - 60.0 * t * (1.0 - t)) < 1e-9);
        // The loop is not reached, there is only an S, a cusp, or a straight line.
        for (const Segment& cubic :
             {Segment::cubic({0, 0}, {20, 20}, {-10, 20}, {10, 0}).split(0.8).first,
              Segment::cubic({0, 0}, {10, 10}, {10, -10}, {20, 0}),
              Segment::cubic({0, 0}, {10, 10}, {0, 10}, {10, 0}),
              Segment::cubic({0, 0}, {1, 0}, {2, 0}, {3, 0})})
            QCOMPARE(told(look({one(cubic)}), kNoEnds), QStringList());
    }

    // A cubic that goes back on its own line crosses itself nowhere. Rounding makes up a place.
    void foldedCubic() {
        std::mt19937 random(5);
        std::uniform_real_distribution<double> along(-50.0, 50.0);
        int crossings = 0;
        for (int i = 0; i < 500; ++i) {
            const Vec2 start{1000.0 + 0.37 * i, 0.21 * i - 1000.0};
            const Vec2 way{0.3 + 0.0013 * i, 0.7 - 0.0011 * i};
            const auto next = [&] { // as a file with six digits has it
                const Vec2 at = start + along(random) * way;
                return Vec2{std::round(at.x * 1e6) / 1e6, std::round(at.y * 1e6) / 1e6};
            };
            const Vec2 first = next();
            const Vec2 second = next();
            const CheckReport report = look({one(Segment::cubic(start, first, second, next()))});
            crossings += told(report).filter(QStringLiteral("crossing")).isEmpty() ? 0 : 1;
        }
        QCOMPARE(crossings, 0);
    }

    // Lines and arcs that go over into each other smoothly come very close to each other
    // around the common point, the closer the larger they are.
    void smoothJoins() {
        std::mt19937 random(7);
        std::uniform_real_distribution<double> any(0.0, 1.0);
        for (int round = 0; round < 3000; ++round) {
            const double angle = any(random) * 2.0 * pi;
            const double radius = std::pow(10.0, 5.0 * any(random) - 1.0);
            const double sweep = 0.01 + 3.0 * any(random);
            const double side = round % 2 == 0 ? 1.0 : -1.0;
            const Vec2 along{std::cos(angle), std::sin(angle)};
            const Vec2 across = perpendicular(along) * side;
            const Vec2 joint{1000.0 * any(random), 1000.0 * any(random)};
            const Vec2 centre = joint + across * radius;
            const Vec2 end =
                centre + along * (radius * std::sin(sweep)) - across * (radius * std::cos(sweep));
            const Segment before = Segment::line(joint - along * (1.0 + 500 * any(random)), joint);
            const Segment arc = Segment::arc(joint, end, side * std::tan(sweep / 4.0));
            const double third = radius * 4.0 / 3.0 * std::tan(sweep / 4.0);
            const Vec2 leaving = along * std::cos(sweep) + across * std::sin(sweep);
            const Segment cubic =
                Segment::cubic(joint, joint + along * third, end - leaving * third, end);
            for (const Segment& curve : {arc, cubic}) {
                const auto contour = Contour::fromSegments({before, curve}, false);
                QVERIFY(contour);
                const QStringList found =
                    told(look({*contour}), kNoEnds + QStringList{QStringLiteral("tiny")});
                if (!found.isEmpty())
                    qWarning() << "round" << round << "radius" << radius << "sweep" << sweep;
                QCOMPARE(found, QStringList());
            }
        }
    }

    void tiny() {
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 0.0099}, {10, 10}, {10, 10.005}, {0, 5}},
                                    true),
                            through({{20, 0}, {30, 0}, {30, 0.01}, {30, 10}}, true)})),
                 lines({"tiny 0 0 at 10.0000,0.0000 size 0.0050 x2"}));
        CheckOptions none;
        none.smallest = 0.0;
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 0.001}, {5, 5}}, true)}, none)),
                 QStringList());
        // The box of this arc is small, its length is not.
        CheckOptions large;
        large.smallest = 10.0;
        QCOMPARE(told(look({one(Segment::arc({0, 0}, {0.1, 0}, 20.0))}, large), kNoEnds).size(), 1);
        large.smallest = 1.0;
        QCOMPARE(told(look({one(Segment::arc({0, 0}, {0.1, 0}, 10.0))}, large), kNoEnds),
                 QStringList());
    }

    // Many segments shorter than the tolerances, as from a drawing on a fine grid.
    void finelyDivided() {
        std::vector<Vec2> points;
        for (int i = 0; i < 20000; ++i)
            points.push_back({5 * std::cos(i * pi / 10000), 5 * std::sin(i * pi / 10000)});
        QCOMPARE(told(look({through(points, true)}), {QStringLiteral("tiny")}), QStringList());
        // The corners between them do not count towards the limit.
        CheckOptions few;
        few.mostKept = 10;
        QVERIFY(look({through(points, true)}, few).isComplete);
    }

    void limits() {
        std::vector<Contour> grid;
        for (int i = 0; i < 100; ++i) {
            grid.push_back(through({{0, double(i)}, {100, double(i)}}));
            grid.push_back(through({{double(i), -1}, {double(i), 101}}));
        }
        QVERIFY(look(grid).isComplete);
        CheckOptions few;
        few.mostPairs = 1000;
        const auto stopped = look(grid, few);
        QVERIFY(!stopped.isComplete);
        QCOMPARE(std::ranges::count(stopped.findings, Flaw::Open, &Finding::flaw), 200);
        // One long zigzag over itself has 50 x 49 crossings and more.
        std::vector<Vec2> zigzag;
        for (int i = 0; i < 50; ++i)
            zigzag.push_back({double(i), i % 2 == 0 ? -1.0 : 60.0});
        for (int i = 0; i < 50; ++i)
            zigzag.push_back({i % 2 == 0 ? 60.0 : -1.0, 50.0 - i});
        CheckOptions small;
        small.mostKept = 100;
        const auto kept = look({through(zigzag)}, small);
        QVERIFY(!kept.isComplete);
        QVERIFY(kept.findings.back().count <= 101);
        QVERIFY(look({through(zigzag)}).findings.back().count > 2000);
    }

    // They take nearly all of the time, so that who does not need them can leave them out.
    // Same ends and same corners, but another way between them.
    void otherCurveBetween() {
        const auto withLast = [](const Segment& last) {
            return *Contour::fromSegments(
                {Segment::line({0, 0}, {0, 40}), Segment::line({0, 40}, {100, 40}), last}, false);
        };
        const QStringList expected = lines({"overlap 0 1 at 50.0000,40.0000 size 140.0000"});
        QCOMPARE(told(look({withLast(Segment::arc({100, 40}, {60, 20}, -0.3)),
                            withLast(Segment::arc({100, 40}, {60, 20}, -0.31))}),
                      kNoEnds),
                 expected);
        const auto cubic = [&](Vec2 first, Vec2 second) {
            return withLast(Segment::cubic({100, 40}, first, second, {60, 20}));
        };
        const Contour curve = cubic({90, 30}, {70, 30});
        QCOMPARE(told(look({curve, cubic({90, 28}, {70, 30})}), kNoEnds), expected);
        QCOMPARE(told(look({curve, cubic({90, 30}, {70, 28})}), kNoEnds), expected);
    }

    // The third is near enough to the second, but not to the first, which is what stays.
    void copyOfACopy() {
        QCOMPARE(told(look({square(0, 0, 10), square(0, 0.0008, 10), square(0, 0.0016, 10)}),
                      {QStringLiteral("overlap")}),
                 lines({"duplicate 0 1 at 0.0000,0.0000 size 0.0000"}));
    }

    void inOrder() {
        QCOMPARE(
            told(look({square(0, 0, 10), square(50, 0, 10), square(50, 0, 10), square(0, 0, 10)})),
            lines({"duplicate 0 3 at 0.0000,0.0000 size 0.0000",
                   "duplicate 1 2 at 50.0000,0.0000 size 0.0000"}));
    }

    // One covers all of the other, but goes on elsewhere or ends elsewhere. The slit starts and
    // ends at the same place of its contour, which counts as a crossing.
    void coveredIsNotTheSame() {
        const Contour plain = square(0, 0, 10);
        const Contour slit =
            through({{0, 0}, {10, 0}, {10, 10}, {5, 10}, {5, 5}, {5, 10}, {0, 10}}, true);
        QCOMPARE(told(look({plain, slit})), lines({"overlap 0 1 at 5.0000,0.0000 size 40.0000",
                                                   "overlap 1 1 at 5.0000,7.5000 size 5.0000",
                                                   "crossing 1 1 at 5.0000,10.0000 size 0.0000"}));
        QCOMPARE(told(look({slit, plain})), lines({"overlap 0 0 at 5.0000,7.5000 size 5.0000",
                                                   "overlap 0 1 at 5.0000,0.0000 size 40.0000",
                                                   "crossing 0 0 at 5.0000,10.0000 size 0.0000"}));
        QCOMPARE(
            told(look({through({{0, 0}, {10, 0}}), through({{0, 0}, {10, 0}, {4, 0}})}), kNoEnds),
            lines({"overlap 0 1 at 5.0000,0.0000 size 16.0000",
                   "overlap 1 1 at 7.0000,0.0000 size 6.0000"}));
    }

    void placeOfTheLongest() {
        // Two arcs of one circle that share 30 degrees at one end and 60 at the other.
        const auto arc = [](double from, double sweep) {
            const auto at = [](double degrees) {
                return Vec2{10 * std::cos(degrees * pi / 180), 10 * std::sin(degrees * pi / 180)};
            };
            return one(Segment::arc(at(from), at(from + sweep), std::tan(sweep * pi / 720)));
        };
        QCOMPARE(told(look({arc(0, 300), arc(240, 150)}), kNoEnds),
                 lines({"overlap 0 1 at 0.0000,-10.0000 size 15.7080"}));
        // Of several segments.
        QCOMPARE(
            told(look({through({{0, 0}, {30, 0}}),
                       through(
                           {{0, 0}, {2, 0}, {5, 5}, {10, 0}, {18, 0}, {20, 5}, {25, 0}, {28, 0}})}),
                 kNoEnds),
            lines({"overlap 0 1 at 14.0000,0.0000 size 13.0000"}));
    }

    // It starts and ends where another part of it passes: one place, not two.
    void crossingAtTheStart() {
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10, 10}, {-10, -10}, {-10, 0}}, true)})),
                 lines({"crossing 0 0 at 0.0000,0.0000 size 0.0000"}));
    }

    void threeAtOnePlace() {
        QCOMPARE(told(look({through({{-10, 0}, {10, 0}, {10, 10}, {-10, -10}, {0, -10}, {0, 10}})}),
                      kNoEnds),
                 lines({"crossing 0 0 at 0.0000,0.0000 size 0.0000 x3"}));
    }

    // An end that is almost on the end of another runs along it for less than counts.
    void crossingNextToAnEnd() {
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {20, 5}, {10, 5}, {9.9995, 0}})}), kNoEnds),
                 lines({"crossing 0 0 at 9.9995,0.0000 size 0.0000"}));
    }

    // Before and after a tiny segment the contour is at the same place, not at two.
    void noCrossingAroundATinyOne() {
        QCOMPARE(told(look({through({{0, 0}, {10, 0}, {10.00005, 0.00025}, {0, -10}})}), kNoEnds),
                 lines({"tiny 0 0 at 10.0000,0.0000 size 0.0003"}));
        // This curve is slow at its start: a small part of its length takes much more of t.
        const Vec2 start{10.00005, 0.00025};
        const auto slow =
            Contour::fromSegments({Segment::line({0, 0}, {10, 0}), Segment::line({10, 0}, start),
                                   Segment::cubic(start, start, {5, -5}, {0, -10})},
                                  false);
        QCOMPARE(told(look({*slow}), kNoEnds), lines({"tiny 0 0 at 10.0000,0.0000 size 0.0003"}));
    }

    void tinyIsBelowTheLimit() {
        CheckOptions options;
        options.smallest = 5.0;
        QCOMPARE(told(look({through({{0, 0}, {3, 4}, {20, 4}})}, options), kNoEnds), QStringList());
        QCOMPARE(told(look({through({{0, 0}, {3, 3.9}, {20, 4}})}, options), kNoEnds),
                 lines({"tiny 0 0 at 0.0000,0.0000 size 4.9204"}));
    }

    // Wherever it lies: the last digit must not decide.
    void exactlyAtTheLimits() {
        CheckOptions options;
        options.smallest = 0.1;
        options.gap = 0.1;
        int tiny = 0;
        int gaps = 0;
        for (int i = 0; i < 100; ++i) {
            const Vec2 at{10.3 + 0.7 * i, 5.1 + 1.3 * i};
            const Contour one = through({at - Vec2{9, 0}, at - Vec2{0.1, 0}, at});
            const Contour next = through({at + Vec2{0.1, 0}, at + Vec2{9, 0}});
            for (const QString& line : told(look({one, next}, options))) {
                tiny += line.startsWith(QLatin1String("tiny")) ? 1 : 0;
                gaps += line.startsWith(QLatin1String("gap")) ? 1 : 0;
            }
        }
        QCOMPARE(tiny, 0);
        QCOMPARE(gaps, 100);
    }

    // Of several equally long stretches the same one is told, wherever they lie on the sheet.
    void theSameOfEquallyLongOverlapsAnywhere() {
        const auto told = [](Vec2 at) {
            const CheckReport report =
                look({through({at, at + Vec2{10, 0}, at + Vec2{10, 10}, at + Vec2{0, 10}}, true),
                      through({at + Vec2{-3, 0}, at + Vec2{10, 0}, at + Vec2{10, 10},
                               at + Vec2{-3, 10}})});
            const auto found = std::ranges::find(report.findings, Flaw::Overlap, &Finding::flaw);
            return found == report.findings.end() ? Vec2{-1, -1} : found->at - at;
        };
        const Vec2 first = told({0, 0});
        QVERIFY(first.x >= 0.0);
        for (int i = 0; i < 400; ++i)
            QVERIFY2(length(told({0.1 * i + 0.3, 0.7 * i + 0.1}) - first) < 1e-3,
                     QByteArray::number(i));
    }

    void loopOfACopy() {
        const Contour loop = one(Segment::cubic({0, 0}, {30, 20}, {-20, 20}, {10, 0}));
        const QStringList both = told(look({loop, loop}), kNoEnds);
        QCOMPARE(both.size(), 2);
        QCOMPARE(both[0], QStringLiteral("duplicate 0 1 at 0.0000,0.0000 size 0.0000"));
        QVERIFY(both[1].startsWith(u"crossing 0 0 "));
    }

    // One segment with thousands of others at it asks, too.
    void stopsWithinASegment() {
        std::vector<Contour> comb{through({{0, 0}, {5000, 0}})};
        for (int i = 0; i < 5000; ++i)
            comb.push_back(through({{i + 0.5, -1}, {i + 0.5, 1}}));
        std::vector<const Contour*> all;
        for (const Contour& contour : comb)
            all.push_back(&contour);
        int asked = 0;
        QVERIFY(check(all, {}, [&](double part) {
                    asked += part == 0.35 ? 1 : 0; // where the pairs of the first segment are
                    return true;
                }).isComplete);
        QVERIFY2(asked >= 5000 / 256, QByteArray::number(asked));
    }

    void withoutPairs() {
        CheckOptions few;
        few.overlapsAndCrossings = false;
        few.mostPairs = 1;
        const auto report = look({through({{0, 0}, {10, 10}, {10, 0}, {0, 10}}, true),
                                  through({{0, 0}, {10, 10}}), through({{10, 10}, {0, 0}})},
                                 few);
        QCOMPARE(told(report, kNoEnds), lines({"duplicate 1 2 at 0.0000,0.0000 size 0.0000"}));
        QVERIFY(report.isComplete);
    }

    void stops() {
        std::vector<Contour> many;
        for (int i = 0; i < 2000; ++i)
            many.push_back(square(20.0 * (i % 50), 20.0 * (i / 50), 10));
        many.push_back(through({{0, 0}, {5, 5}}));
        std::vector<const Contour*> all;
        for (const Contour& contour : many)
            all.push_back(&contour);
        double last = 0.0;
        int asked = 0;
        const auto whole = check(all, {}, [&](double part) {
            ++asked;
            if (part < last || part > 1.0)
                qWarning() << "went from" << last << "to" << part;
            last = part < last ? 2.0 : part;
            return true;
        });
        QVERIFY(whole.isComplete);
        QVERIFY(last <= 1.0);
        QVERIFY(asked > 20);
        // Wherever it is told to stop, it does at once and says so.
        for (int stop = 1; stop <= asked; ++stop) {
            int now = 0;
            const auto part = check(all, {}, [&](double) { return ++now < stop; });
            QVERIFY(!part.isComplete);
            QCOMPARE(now, stop);
        }
    }

    // Where on a curve its crossings are takes longer to find out than that there are some.
    void stopsAfterThePairs() {
        std::mt19937_64 random(29);
        std::uniform_real_distribution<double> any(0.0, 1000.0);
        const auto point = [&] { return Vec2{any(random), any(random)}; };
        ContourBuilder build(point());
        for (int i = 0; i < 150; ++i) {
            const Vec2 a = point(), b = point();
            build.cubicTo(a, b, point());
        }
        const Contour curves = *build.open();
        // Two that run along each other in thousands of steps.
        std::vector<Vec2> steps;
        for (int i = 0; i < 3000; ++i)
            steps.push_back({0.1 * i, 2000.0 + 5.0 * std::sin(0.01 * i)});
        const Contour line = through(steps);
        const Contour same = through({steps.begin(), steps.end() - 1});
        const std::vector<const Contour*> all{&curves, &line, &same};
        std::vector<double> parts;
        const auto whole = check(all, {}, [&](double part) {
            parts.push_back(part);
            return true;
        });
        QVERIFY(whole.isComplete);
        const auto crossing = std::ranges::find(whole.findings, Flaw::SelfCrossing, &Finding::flaw);
        QVERIFY(crossing != whole.findings.end() && crossing->count > 3000);
        QVERIFY(std::ranges::count(whole.findings, Flaw::Overlap, &Finding::flaw) == 1);
        const auto isLate = [](double part) { return part >= 0.99; };
        const auto late = std::ranges::count_if(parts, isLate);
        QVERIFY(late > 20);
        const std::size_t first = parts.size() - std::size_t(late) + 1;
        for (const std::size_t stop : {first, first + std::size_t(late) / 2, parts.size()}) {
            std::size_t now = 0;
            const auto part = check(all, {}, [&](double) { return ++now < stop; });
            QVERIFY(!part.isComplete);
            QCOMPARE(now, stop);
            QVERIFY(std::ranges::none_of(
                part.findings, [](const Finding& f) { return f.flaw == Flaw::SelfCrossing; }));
        }
    }
};

HOBEL_TEST_MAIN(TestCheck)
#include "tst_check.moc"
