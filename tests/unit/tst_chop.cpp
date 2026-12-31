// SPDX-License-Identifier: EUPL-1.2
#include "geom/chop.h"
#include "geom/compare.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QElapsedTimer>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <random>

using namespace hobel::geom;

namespace {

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

// Measured in its own way: places along the lines against places along the outlines.
double nearest(const std::vector<ChopLine>& lines, const std::vector<Contour>& parts) {
    std::vector<Vec2> outline;
    for (const Contour& part : parts)
        for (const Segment& s : part.segments()) {
            const int count = std::max(1, int(s.length() / 2.0));
            for (int i = 0; i < count; ++i)
                outline.push_back(s.pointAt(double(i) / count));
        }
    double least = 1e9;
    for (const ChopLine& line : lines)
        for (const auto& piece : line.pieces)
            for (std::size_t i = 1; i < piece.size(); ++i) {
                const Vec2 along = piece[i] - piece[i - 1];
                for (const Vec2 p : outline) {
                    const double t =
                        std::clamp(dot(p - piece[i - 1], along) / dot(along, along), 0.0, 1.0);
                    least = std::min(least, distance(p, piece[i - 1] + along * t));
                }
            }
    return least;
}

bool runsThrough(const ChopLine& line, const Bounds& area) {
    if (line.isInterrupted || line.pieces.size() != 1)
        return false;
    const Vec2 a = line.pieces[0].front();
    const Vec2 b = line.pieces[0].back();
    return line.isUpright ? a.y == area.min.y && b.y == area.max.y
                          : a.x == area.min.x && b.x == area.max.x;
}

QByteArray told(const ChopLine& line) {
    QByteArray text(line.isUpright ? "upright" : "level");
    if (line.isInterrupted)
        text += " interrupted";
    for (const auto& piece : line.pieces) {
        text += " |";
        for (const Vec2 p : piece)
            text += ' ' + QByteArray::number(p.x, 'f', 2) + ',' + QByteArray::number(p.y, 'f', 2);
    }
    return text;
}

} // namespace

class ChopTest : public QObject {
    Q_OBJECT

private slots:
    void emptySheet() {
        const auto lines = chopLines({}, kSheet, {}, {2, 1, 10.0});
        QCOMPARE(lines.size(), 3u);
        QCOMPARE(told(lines[0]), "upright | 833.33,0.00 833.33,1250.00");
        QCOMPARE(told(lines[1]), "upright | 1666.67,0.00 1666.67,1250.00");
        QCOMPARE(told(lines[2]), "level | 0.00,625.00 2500.00,625.00");
    }

    void theSameElsewhere_data() {
        QTest::addColumn<std::vector<Contour>>("parts");
        // Left and right of it are equally good.
        QTest::newRow("in the middle") << std::vector{box(120.1, 40.3, 60.0, 60.0)};
        QTest::newRow("at the edges")
            << std::vector{box(0.0, 0.0, 120.1, 50.3), box(180.1, 90.3, 120.2, 50.3)};
        QTest::newRow("round") << std::vector{
            circle({75.1, 70.3}, 20.1), circle({150.15, 70.3}, 20.1), circle({225.2, 70.3}, 20.1)};
        std::vector<Contour> grid;
        for (int i = 0; i < 6; ++i)
            grid.push_back(box(10.1 + 95.1 * (i % 3), 10.3 + 62.7 * double(i / 3), 85.1, 52.7));
        QTest::newRow("a grid") << grid;
    }

    // Where the job lies on the sheet changes the last digits of everything, and nothing else.
    void theSameElsewhere() {
        QFETCH(const std::vector<Contour>, parts);
        const Bounds sheet{{0.0, 0.0}, {300.2, 140.6}};
        const auto lines = [&](Vec2 by) {
            std::vector<Contour> moved;
            for (const Contour& part : parts)
                moved.push_back(part.transformed(Transform::translation(by)));
            return chopLines(moved, {sheet.min + by, sheet.max + by}, {}, {1, 1, 4.95});
        };
        const std::vector<ChopLine> first = lines({});
        QCOMPARE(first.size(), 2u);
        for (const int i : {1, 2, 3, 7, 25, 46}) {
            const Vec2 by{0.1 * i, 0.7 * i};
            const std::vector<ChopLine> other = lines(by);
            QCOMPARE(other.size(), first.size());
            for (std::size_t k = 0; k < first.size(); ++k) {
                QCOMPARE(other[k].isInterrupted, first[k].isInterrupted);
                QCOMPARE(other[k].pieces.size(), first[k].pieces.size());
                for (std::size_t piece = 0; piece < first[k].pieces.size(); ++piece) {
                    const std::vector<Vec2>& a = first[k].pieces[piece];
                    const std::vector<Vec2>& b = other[k].pieces[piece];
                    QCOMPARE(b.size(), a.size());
                    for (std::size_t n = 0; n < a.size(); ++n)
                        QVERIFY2(
                            isSame(a[n] + by, b[n], tol::kCurve),
                            qPrintable(QStringLiteral("moved %1 times, node %2").arg(i).arg(n)));
                }
            }
        }
    }

    // The gaps are off the places where the lines start.
    void middleOfTheGaps() {
        std::vector<Contour> parts;
        for (int column = 0; column < 3; ++column)
            for (int row = 0; row < 2; ++row)
                parts.push_back(box(20.0 + column * 730.0, 20.0 + row * 560.0, 700.0, 520.0));
        const auto lines = chopLines(parts, kSheet, {}, {2, 1, 10.0});
        QCOMPARE(told(lines[0]), "upright | 735.00,0.00 735.00,1250.00");
        QCOMPARE(told(lines[1]), "upright | 1465.00,0.00 1465.00,1250.00");
        QCOMPARE(told(lines[2]), "level | 0.00,560.00 2500.00,560.00");
    }

    void gapOfExactlyTwiceTheClearance_data() {
        QTest::addColumn<double>("angle");
        for (const double angle : {0.0, 1.0, 13.0, 30.0, 44.9})
            QTest::addRow("%g degrees", angle) << angle;
    }

    void gapOfExactlyTwiceTheClearance() {
        QFETCH(double, angle);
        const Transform turned = Transform::rotationDegrees(angle, {1250.0, 625.0});
        std::vector<Contour> parts;
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 3; ++row)
                parts.push_back(box(620.0 + column * 320.0, 180.0 + row * 300.0 + column % 2 * 60.0,
                                    300.0, 280.0)
                                    .transformed(turned));
        const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
        QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
        QVERIFY2(lines[0].pieces[0].size() <= 14, told(lines[0]));
        // A thousandth more and there is no way through.
        const auto wider = chopLines(parts, kSheet, {}, {1, 0, 10.001});
        QVERIFY(nearest(wider, parts) >= 10.001 - tol::kSamePoint);
    }

    void circlesAtExactlyTwiceTheClearance() {
        std::vector<Contour> parts;
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row)
                parts.push_back(circle({600.0 + 220.0 * column, 250.0 + 220.0 * row}, 100.0));
        const auto lines = chopLines(parts, kSheet, {}, {1, 1, 10.0});
        for (const ChopLine& line : lines)
            QVERIFY2(runsThrough(line, kSheet), told(line));
        QVERIFY(nearest(lines, parts) >= 10.0 - 2.0 * tol::kSamePoint);
    }

    // Measured to the circles themselves, not to places on them.
    void neverNearerBesideCircles() {
        std::vector<Contour> parts;
        std::vector<std::pair<Vec2, double>> circles;
        for (int i = 0; i < 12; ++i) {
            const double radius = 30.0 + 7.0 * i;
            const Vec2 centre{1250.0 + (i % 2 == 0 ? -1.0 : 1.0) * (radius - 11.0 + i),
                              60.0 + 100.0 * i};
            circles.emplace_back(centre, radius);
            parts.push_back(circle(centre, radius));
        }
        for (const double clearance : {3.0, 8.0, 12.5, 40.0}) {
            const auto lines = chopLines(parts, kSheet, {}, {1, 0, clearance});
            QVERIFY(!lines[0].pieces.empty());
            for (const auto& piece : lines[0].pieces)
                for (std::size_t i = 1; i < piece.size(); ++i)
                    for (const auto& [centre, radius] : circles) {
                        const Vec2 along = piece[i] - piece[i - 1];
                        const double t = std::clamp(
                            dot(centre - piece[i - 1], along) / dot(along, along), 0.0, 1.0);
                        const double room = distance(centre, piece[i - 1] + along * t) - radius;
                        QVERIFY2(room >= clearance - 2.0 * tol::kSamePoint,
                                 QByteArray::number(room, 'g', 12));
                    }
        }
    }

    void neverNearerBesideCurves_data() {
        QTest::addColumn<double>("turn");
        for (const double turn : {0.0, 37.0, 90.0, 201.0})
            QTest::addRow("%g degrees", turn) << turn;
    }

    void neverNearerBesideCurves() {
        QFETCH(double, turn);
        // One bulges out and is hollow, one has a loop, and one is an ellipse.
        const std::vector<Contour> shapes{
            *ContourBuilder({0.0, 0.0})
                 .cubicTo({90.0, -60.0}, {200.0, 130.0}, {300.0, 0.0})
                 .cubicTo({340.0, 90.0}, {260.0, 120.0}, {310.0, 210.0})
                 .cubicTo({200.0, 150.0}, {90.0, 330.0}, {0.0, 0.0})
                 .close(),
            *ContourBuilder({0.0, 0.0})
                 .cubicTo({400.0, 260.0}, {-120.0, 260.0}, {280.0, 0.0})
                 .close(),
            *ellipseOutline({150.0, 100.0}, 150.0, 60.0)};
        std::vector<Contour> parts;
        for (int i = 0; i < 12; ++i)
            parts.push_back(
                shapes[std::size_t(i % 3)]
                    .transformed(Transform::rotationDegrees(turn, {150.0, 100.0}))
                    .transformed(Transform::translation(
                        {30.0 + 350.0 * (i % 7) + 40.0 * (i / 7), 30.0 + 300.0 * (i / 7)})));
        const auto lines = chopLines(parts, kSheet, {}, {3, 2, 45.0});
        double least = 1e9;
        for (const Contour& part : parts)
            for (const Segment& s : part.segments())
                for (int i = 0; i < 4000; ++i) {
                    const Vec2 p = s.pointAt(i / 4000.0);
                    for (const ChopLine& line : lines)
                        for (const auto& piece : line.pieces)
                            for (std::size_t k = 1; k < piece.size(); ++k) {
                                const Vec2 along = piece[k] - piece[k - 1];
                                const double t = std::clamp(
                                    dot(p - piece[k - 1], along) / dot(along, along), 0.0, 1.0);
                                least = std::min(least, distance(p, piece[k - 1] + along * t));
                            }
                }
        QVERIFY2(least >= 45.0 - 2.0 * tol::kSamePoint, QByteArray::number(least, 'g', 12));
        QVERIFY2(least < 45.001, QByteArray::number(least, 'g', 12));
    }

    // A straight line does not fit between them, and every bend needs its room.
    void betweenARoundEdgeAndAHollowOne() {
        for (const double more : {0.0, 1e-4, 0.01}) {
            if (hobel::test::kIsSanitized && more != 1e-4)
                continue; // half a minute each in the normal build
            const double outer = 220.0 + more;
            const std::vector<Contour> parts{circle({1250.0, 625.0}, 200.0),
                                             *ContourBuilder({1250.0, 625.0 - outer})
                                                  .arcTo({1250.0, 625.0 + outer}, 1.0)
                                                  .lineTo({1250.0, 1000.0})
                                                  .lineTo({1700.0, 1000.0})
                                                  .lineTo({1700.0, 250.0})
                                                  .lineTo({1250.0, 250.0})
                                                  .close(),
                                             box(0.0, 0.0, 1040.0, 1250.0)};
            const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
            QVERIFY(lines[0].pieces.size() < 3);
            for (const auto& piece : lines[0].pieces)
                for (std::size_t i = 1; i < piece.size(); ++i) {
                    QVERIFY(distance(piece[i], {1250.0, 625.0}) >= 210.0 - 2.0 * tol::kSamePoint);
                    if (piece[i].x > 1250.0 && std::abs(piece[i].y - 625.0) < 210.0)
                        QVERIFY(distance(piece[i], {1250.0, 625.0}) <=
                                outer - 10.0 + 2.0 * tol::kSamePoint);
                }
        }
    }

    // It is open below, so without care the line goes in at its place, and out again.
    void notIntoAHollowPart_data() {
        QTest::addColumn<double>("shift");
        QTest::addColumn<bool>("isTurned");
        for (const double shift : {-100.0, 0.0, 100.0})
            for (const bool isTurned : {false, true})
                QTest::addRow("%g%s", shift, isTurned ? " turned" : "") << shift << isTurned;
    }

    void notIntoAHollowPart() {
        QFETCH(double, shift);
        QFETCH(bool, isTurned);
        Contour part = polyline({{990.0, 300.0},
                                 {1040.0, 300.0},
                                 {1040.0, 900.0},
                                 {1540.0, 900.0},
                                 {1540.0, 300.0},
                                 {1590.0, 300.0},
                                 {1590.0, 960.0},
                                 {990.0, 960.0}},
                                true)
                           .transformed(Transform::translation({shift - 40.0, 0.0}));
        if (isTurned)
            part = part.transformed(Transform::rotationDegrees(180.0, {1250.0, 625.0}));
        const auto lines = chopLines({part}, kSheet, {}, {1, 0, 10.0});
        QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
        QVERIFY(nearest(lines, {part}) >= 10.0 - tol::kSamePoint);
        double way = 0.0;
        for (std::size_t i = 1; i < lines[0].pieces[0].size(); ++i)
            way += distance(lines[0].pieces[0][i - 1], lines[0].pieces[0][i]);
        QVERIFY2(way < 1250.0 + 2.0 * (310.0 - std::abs(shift)) + 100.0, told(lines[0]));
    }

    void throughSmallParts_data() {
        QTest::addColumn<unsigned>("seed");
        for (const unsigned seed : {1u, 2u, 3u, 4u, 5u, 6u})
            QTest::addRow("%u", seed) << seed;
    }

    // Two large parts, and between them many of 2 to 10 mm, but none that is too near to one
    // winding way from below to above. So there is a way, hardly wider than it has to be.
    void throughSmallParts() {
        QFETCH(unsigned, seed);
        std::mt19937 random(seed);
        const auto number = [&](double from, double to) {
            return from + (to - from) * (double(random()) / 4294967296.0);
        };
        constexpr double kClearance = 0.5;
        // As wide as this, the cells are as large as the parts.
        const Bounds sheet{{0.0, 0.0}, {12000.0, 200.0}};
        std::vector<Vec2> way{{number(5970.0, 6030.0), 0.0}};
        while (way.back().y < sheet.max.y)
            way.push_back({std::clamp(way.back().x + number(-25.0, 25.0), 5920.0, 6080.0),
                           std::min(way.back().y + number(8.0, 30.0), sheet.max.y)});
        const std::vector<ChopLine> known{{true, {way}, false}};
        std::vector<Contour> parts{box(0.0, 0.0, 5900.0, 200.0), box(6100.0, 0.0, 5900.0, 200.0)};
        for (double x = 5901.0; x < 6095.0; x += 7.0)
            for (double y = -3.0; y < 200.0; y += 7.0) {
                const Contour part =
                    box(x, y, number(4.0, 6.5), number(4.0, 6.5))
                        .transformed(Transform::rotationDegrees(number(-5.0, 5.0), {x, y}));
                for (const double size : {1.0, 0.75, 0.5}) {
                    const Contour smaller =
                        part.transformed(Transform::scaling(size, size, part.start()));
                    if (nearest(known, {smaller}) >= kClearance + 0.01) {
                        parts.push_back(smaller);
                        break;
                    }
                }
            }
        const auto lines = chopLines(parts, sheet, {}, {1, 0, kClearance});
        QCOMPARE(lines.size(), 1u);
        QVERIFY(!lines.front().isInterrupted);
        QCOMPARE(lines.front().pieces.size(), 1u);
        QVERIFY(nearest(lines, parts) >= kClearance - 2.0 * tol::kSamePoint);
    }

    // The arms hang together above the sheet only. Where their back comes nearer to its edge than
    // the clearance, nothing can end between them.
    void endsBetweenArms_data() {
        QTest::addColumn<double>("back");
        QTest::addColumn<bool>("isBetween");
        QTest::newRow("far out") << 1300.0 << true;
        QTest::newRow("just far enough") << 1260.0 << true;
        QTest::newRow("just too near") << 1259.99 << false;
        QTest::newRow("on the sheet") << 1240.0 << false;
    }

    void endsBetweenArms() {
        QFETCH(double, back);
        QFETCH(bool, isBetween);
        const std::vector<Contour> parts{polyline({{500.0, 400.0},
                                                   {1200.0, 400.0},
                                                   {1200.0, back},
                                                   {1300.0, back},
                                                   {1300.0, 400.0},
                                                   {2000.0, 400.0},
                                                   {2000.0, 1400.0},
                                                   {500.0, 1400.0}},
                                                  true)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
        if (isBetween)
            QCOMPARE(told(lines[0]), "upright | 1250.00,0.00 1250.00,1250.00");
        else
            QVERIFY2(lines[0].isInterrupted || lines[0].pieces[0].back().x < 490.0 ||
                         lines[0].pieces[0].back().x > 2010.0,
                     told(lines[0]));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
    }

    void throughAPartThatIsInTheWay() {
        const std::vector<Contour> parts{box(50.0, 50.0, 2400.0, 1150.0),
                                         circle({1250.0, 600.0}, 300.0)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 1, 10.0});
        QCOMPARE(
            told(lines[0]),
            "upright interrupted | 1250.00,0.00 1250.00,40.00 | 1250.00,1210.00 1250.00,1250.00");
        QCOMPARE(told(lines[1]),
                 "level interrupted | 0.00,625.00 40.00,625.00 | 2460.00,625.00 2500.00,625.00");
    }

    void aroundASmallPart() {
        const std::vector<Contour> parts{box(1200.0, 500.0, 200.0, 200.0)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 1, 10.0});
        for (const ChopLine& line : lines)
            QVERIFY2(runsThrough(line, kSheet), told(line));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
    }

    // Where a gap ends, a line goes back to its place without a fold, also when that place lies in
    // a part. It had such folds at the right end of this nesting.
    void noFoldsWhereAGapEnds() {
        const std::vector<Contour> parts{
            box(30.0, 30.0, 260.0, 330.0),    box(314.0, 30.0, 420.0, 330.0),
            circle({848.0, 195.0}, 90.0),     box(962.0, 30.0, 420.0, 330.0),
            box(1406.0, 30.0, 340.0, 231.0),  circle({1860.0, 195.0}, 90.0),
            box(1974.0, 30.0, 300.0, 330.0),  box(30.0, 384.0, 180.0, 250.0),
            box(234.0, 384.0, 180.0, 175.0),  box(438.0, 384.0, 340.0, 175.0),
            circle({927.0, 509.0}, 125.0),    box(1076.0, 384.0, 340.0, 250.0),
            circle({1565.0, 509.0}, 125.0),   box(1714.0, 384.0, 300.0, 250.0),
            box(2038.0, 384.0, 420.0, 250.0), circle({160.0, 808.0}, 130.0),
            circle({464.0, 808.0}, 150.0),    box(638.0, 658.0, 300.0, 210.0),
            box(962.0, 658.0, 180.0, 210.0),  box(1166.0, 658.0, 300.0, 210.0),
            box(1490.0, 658.0, 340.0, 210.0), circle({2004.0, 808.0}, 150.0),
            box(30.0, 982.0, 300.0, 200.0),   circle({454.0, 1082.0}, 100.0),
            box(578.0, 982.0, 340.0, 200.0),  circle({1032.0, 1082.0}, 90.0),
            box(1146.0, 982.0, 420.0, 200.0), box(1590.0, 982.0, 340.0, 200.0),
            box(1954.0, 982.0, 420.0, 140.0),
        };
        const auto lines = chopLines(parts, kSheet, {}, {4, 3, 10.0});
        for (const ChopLine& line : lines) {
            if (line.isUpright)
                continue;
            QVERIFY2(runsThrough(line, kSheet), told(line));
            const auto& points = line.pieces[0];
            for (std::size_t i = 1; i < points.size(); ++i) {
                const Vec2 way = points[i] - points[i - 1];
                QVERIFY2(way.x > 0.0 && std::abs(way.y) <= 2.0 * way.x, told(line));
            }
        }
        QVERIFY(nearest(lines, parts) >= 10.0 - 2.0 * tol::kSamePoint);
    }

    // The same outline twice, as files of clients have it, and one that overlaps.
    void doubledAndOverlapping() {
        const std::vector<Contour> parts{box(50.0, 50.0, 2400.0, 1150.0),
                                         box(50.0, 50.0, 2400.0, 1150.0),
                                         box(40.0, 300.0, 2400.0, 600.0)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
        QCOMPARE(
            told(lines[0]),
            "upright interrupted | 1250.00,0.00 1250.00,40.00 | 1250.00,1210.00 1250.00,1250.00");
    }

    void overTheEdgeAndBeside() {
        const std::vector<Contour> parts{box(1100.0, -100.0, 300.0, 400.0),
                                         box(3000.0, 0.0, 300.0, 400.0),
                                         box(2505.0, 500.0, 300.0, 250.0)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 1, 10.0});
        QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
    }

    // The last line has the area up to the edge to itself, also the last half share of it.
    void lastLineUpToTheEdge() {
        const std::vector<Contour> parts{box(1100.0, -10.0, 990.0, 1270.0)};
        const auto lines = chopLines(parts, kSheet, {}, {2, 0, 10.0});
        QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
        QVERIFY2(runsThrough(lines[1], kSheet), told(lines[1]));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
    }

    // Beginning far beside its place would be as long a way round as any other.
    void endsBeforeAWidePartAtTheEdge() {
        const auto widePart = [](double half) {
            return std::vector<Contour>{box(1250.0 - half, -10.0, 2.0 * half, 210.0)};
        };
        const auto round = chopLines(widePart(200.0), kSheet, {}, {1, 0, 10.0});
        QVERIFY2(runsThrough(round[0], kSheet), told(round[0]));
        const auto ends = chopLines(widePart(900.0), kSheet, {}, {1, 0, 10.0});
        QVERIFY2(ends[0].isInterrupted, told(ends[0]));
        QCOMPARE(ends[0].pieces.size(), 1u);
        QVERIFY2(std::abs(ends[0].pieces[0].back().x - 1250.0) < 1.0, told(ends[0]));
        QVERIFY2(std::abs(ends[0].pieces[0].front().x - 1250.0) < 1.0, told(ends[0]));
    }

    // Thinner than the cells of the grid, and not in the way of any of its nodes.
    void aroundThinParts() {
        for (double y = 600.0; y < 606.0; y += 0.7) {
            const std::vector<Contour> parts{box(1050.0, y, 400.0, 0.5)};
            const auto lines = chopLines(parts, kSheet, {}, {1, 0, 0.2});
            QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
            QVERIFY(nearest(lines, parts) >= 0.2 - tol::kSamePoint);
        }
    }

    // Tip to tip, a little nearer than twice the clearance: a node in the middle of the gap can be
    // far enough from both.
    void aroundANarrowGapBetweenTips() {
        const auto diamond = [](Vec2 c) {
            return polyline(
                {{c.x - 100.0, c.y}, {c.x, c.y - 100.0}, {c.x + 100.0, c.y}, {c.x, c.y + 100.0}},
                true);
        };
        for (double y = 600.0; y < 606.0; y += 0.7) {
            const std::vector<Contour> parts{diamond({1250.0 - 109.99, y}),
                                             diamond({1250.0 + 109.99, y})};
            const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
            QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
            QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
        }
    }

    // Neither in the middle nor at its place, or it would jump where the gap gets narrower.
    void littleByLittleInAWideGap() {
        const std::vector<Contour> parts{box(20.0, -10.0, 180.0, 1270.0),
                                         box(1800.0, -10.0, 680.0, 1270.0)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
        QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
        for (const Vec2 p : lines[0].pieces[0])
            QVERIFY2(p.x > 1050.0 && p.x < 1200.0, told(lines[0]));
    }

    void outlineThatGoesAroundTwice() {
        const std::vector<Contour> parts{polyline({{700, 300},
                                                   {1800, 300},
                                                   {1800, 950},
                                                   {700, 950},
                                                   {700, 320},
                                                   {1780, 320},
                                                   {1780, 930},
                                                   {720, 930}},
                                                  true)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
        QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
    }

    // No way round, so nothing may be drawn inside either.
    void acrossTheWholeSheet() {
        const Contour twice = polyline({{-10, 300},
                                        {2510, 300},
                                        {2510, 950},
                                        {-10, 950},
                                        {-10, 320},
                                        {2490, 320},
                                        {2490, 930},
                                        {10, 930}},
                                       true);
        // The second is thinner than the cells of the grid, and nearer to no node than asked for.
        for (const auto& [part, clearance] :
             {std::pair{twice, 10.0}, std::pair{box(-10.0, 601.3, 2520.0, 0.5), 0.2}}) {
            const auto lines = chopLines({part}, kSheet, {}, {1, 0, clearance});
            QVERIFY2(lines[0].isInterrupted, told(lines[0]));
            QCOMPARE(lines[0].pieces.size(), 2u);
            QVERIFY(nearest(lines, {part}) >= clearance - tol::kSamePoint);
        }
    }

    void gapOverTheEdge_data() {
        QTest::addColumn<double>("half");
        QTest::addColumn<double>("from");
        QTest::addColumn<bool>("isOpen");
        QTest::newRow("in the sheet") << 8.0 << 790.0 << false;
        QTest::newRow("from the edge on") << 8.0 << 800.0 << false;
        QTest::newRow("only just in the way") << 8.0 << 805.99 << false;
        QTest::newRow("only just not") << 8.0 << 806.01 << true;
        QTest::newRow("beyond the edge") << 8.0 << 808.0 << true;
        QTest::newRow("narrow, beyond the edge") << 1.0 << 809.0 << false;
        QTest::newRow("touching beyond the edge") << 0.0 << 809.99 << false;
        QTest::newRow("too far beyond it") << 0.0 << 810.01 << true;
    }

    // What closes a gap only outside the sheet does not end a line at the edge. It does where a
    // place on the edge is too near to both parts.
    void gapOverTheEdge() {
        QFETCH(double, half);
        QFETCH(double, from);
        QFETCH(bool, isOpen);
        const std::vector<Contour> parts{box(-50.0, from, 550.0 - half, 100.0),
                                         box(500.0 + half, from, 550.0 - half, 100.0)};
        const Bounds sheet{{0.0, 0.0}, {1000.0, 800.0}};
        for (const bool isTurned : {false, true}) {
            // The same with the parts over the left edge, for a level line.
            const Transform turn = Transform::rotationDegrees(isTurned ? 90.0 : 0.0);
            Bounds area;
            area.include(turn(sheet.min));
            area.include(turn(sheet.max));
            std::vector<Contour> own;
            for (const Contour& part : parts)
                own.push_back(part.transformed(turn));
            const auto lines = chopLines(own, area, {}, {isTurned ? 0 : 1, isTurned ? 1 : 0, 10.0});
            QCOMPARE(lines.size(), 1u);
            QVERIFY2(runsThrough(lines[0], area) == isOpen, told(lines[0]));
            QVERIFY(nearest(lines, own) >= 10.0 - tol::kSamePoint);
        }
    }

    // A line that ends at a part anyway goes straight there, and does not lean over to where the
    // part is a little less wide.
    void straightToAPartInTheWay() {
        const std::vector<Contour> parts{
            polyline({{-10.0, 500.0}, {2510.0, 300.0}, {2510.0, 900.0}, {-10.0, 800.0}}, true)};
        const auto lines = chopLines(parts, kSheet, {}, {4, 0, 10.0});
        QCOMPARE(lines.size(), 4u);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            QVERIFY2(lines[i].isInterrupted && lines[i].pieces.size() == 2, told(lines[i]));
            for (const auto& piece : lines[i].pieces)
                for (const Vec2 p : piece)
                    QVERIFY2(std::abs(p.x - 500.0 * double(i + 1)) < tol::kSamePoint,
                             told(lines[i]));
        }
    }

    // Straight on is only for a line without a way, even if the way is a long one.
    void aLongWayRoundBeforeAnEnd() {
        const Bounds area{{0.0, 0.0}, {1000.0, 1000.0}};
        const std::vector<Contour> parts{box(100.0, 100.0, 300.0, 800.0),
                                         box(600.0, 100.0, 300.0, 800.0)};
        const auto lines = chopLines(parts, area, {}, {0, 1, 5.0});
        QCOMPARE(lines.size(), 1u);
        QVERIFY2(runsThrough(lines[0], area), told(lines[0]));
        QVERIFY(nearest(lines, parts) >= 5.0 - tol::kSamePoint);
    }

    // But it goes on beside a row of parts that it would have to run along inside.
    void besideARowOfPartsBeforeAnEnd() {
        const std::vector<Contour> parts{
            box(1200.0, 100.0, 100.0, 295.0), box(1200.0, 400.0, 100.0, 295.0),
            box(1200.0, 700.0, 100.0, 295.0), box(-10.0, 1100.0, 2520.0, 50.0)};
        const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
        QVERIFY2(lines[0].isInterrupted, told(lines[0]));
        QCOMPARE(lines[0].pieces.size(), 2u);
        QVERIFY2(lines[0].pieces[0].front().y == 0.0 &&
                     std::abs(lines[0].pieces[0].back().y - 1090.0) < 0.01,
                 told(lines[0]));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
    }

    void stops_data() {
        QTest::addColumn<std::vector<Contour>>("parts");
        QTest::addColumn<int>("times");
        QTest::newRow("a box") << std::vector{box(1200.0, 500.0, 200.0, 200.0)} << 40;
        // Only comparing these two with each other is long enough for questions of its own.
        // Each edge of one is as near to the other as the next, so none can be left out. With more
        // than twice the clearance between them they would not be compared.
        const auto alongACircle = [](double radius, double back) {
            std::vector<Vec2> corners;
            for (int i = 0; i <= 2000; ++i) {
                const double angle = 0.0006 * (i - 1000);
                corners.push_back(
                    {600.0 + radius * std::cos(angle), 600.0 + radius * std::sin(angle)});
            }
            corners.push_back({back, corners.back().y});
            corners.push_back({back, corners.front().y});
            return polyline(corners, true);
        };
        QTest::newRow("many corners")
            << std::vector{alongACircle(500.0, 300.0), alongACircle(515.0, 2000.0)} << 5;
    }

    void stops() {
        QFETCH(std::vector<Contour>, parts);
        QFETCH(int, times);
        std::vector<double> told;
        const auto listen = [&](std::size_t most) {
            return [&told, most](double done) {
                told.push_back(done);
                return told.size() < most;
            };
        };
        QCOMPARE(chopLines(parts, kSheet, {}, {2, 2, 10.0}, listen(1000000)).size(), 4u);
        const std::size_t all = told.size();
        QVERIFY(all > 20);
        QVERIFY(std::ranges::is_sorted(told));
        QVERIFY(told.front() >= 0.0 && told.back() <= 1.0);
        for (std::size_t most = 1; most < all; most += 1 + all / std::size_t(times)) {
            told.clear();
            QVERIFY(chopLines(parts, kSheet, {}, {2, 2, 10.0}, listen(most)).empty());
            QCOMPARE(told.size(), most);
        }
    }

    // Only its last segment is near.
    void openOnesNearWithAnyPiece() {
        const auto lines = chopLines({}, kSheet, {}, {1, 0, 10.0});
        const auto open = [](double x) {
            ContourBuilder builder({100.0, 100.0});
            builder.lineTo({400.0, 100.0});
            builder.lineTo({400.0, 300.0});
            builder.lineTo({x, 300.0});
            return *builder.open();
        };
        QCOMPARE(openOnesNear(lines, {open(1239.0)}, 10.0), 0u);
        QCOMPARE(openOnesNear(lines, {open(1241.0)}, 10.0), 1u);
        QCOMPARE(openOnesNear(lines, {open(1500.0), open(1239.0)}, 10.0), 1u);
    }

    // How near an end is to a long line has to be known better than the clearance is small.
    void openOnesNearByAHair() {
        std::mt19937 random(5);
        const auto between = [&](double low, double high) {
            return low + (high - low) * (double(random()) / 4294967296.0);
        };
        const double clearance = 1e-4;
        const double reach = clearance - tol::kSamePoint;
        for (int i = 0; i < 500; ++i) {
            const Vec2 from{between(-9000.0, 0.0), between(-4000.0, 0.0)};
            const Vec2 to{between(1000.0, 9000.0), between(1000.0, 4000.0)};
            const Vec2 along = (to - from) / distance(from, to);
            const Vec2 aside{-along.y, along.x};
            const Vec2 foot = from + (to - from) * between(0.1, 0.9);
            const std::vector<ChopLine> lines{{.pieces = {{from, to}}}};
            const auto open = [&](double room) {
                return polyline({foot + aside * room, foot + aside * 50.0}, false);
            };
            QCOMPARE(openOnesNear(lines, {open(0.99 * reach)}, clearance), 1u);
            QCOMPARE(openOnesNear(lines, {open(1.01 * reach)}, clearance), 0u);
        }
    }

    // The circle lies over both plates, whose edges are nearly flat arcs. If one of the crossings
    // is missed, the line takes another way.
    void crossingsOfFlatArcsAreFoundFarOut() {
        const auto told = [](double out) {
            const auto at = [&](double x, double y) { return Vec2{out + x, out + y}; };
            const std::vector<Contour> parts{
                *ContourBuilder(at(10.0, 10.0))
                     .arcTo(at(490.0, 10.92844616), -3.7665767808534119e-10)
                     .arcTo(at(490.0, 210.0), 1.0323259675274952e-10)
                     .arcTo(at(10.0, 210.0), 5.3017090049069228e-11)
                     .arcTo(at(10.0, 10.0), 1.3130279895114485e-11)
                     .close(),
                *ContourBuilder(at(10.0, 290.0))
                     .arcTo(at(490.0, 291.45894115), -8.3542706556438829e-12)
                     .lineTo(at(490.0, 490.0))
                     .lineTo(at(10.0, 490.0))
                     .close(),
                circle(at(250.29294201, 250.0), 59.62887836)};
            const auto lines =
                chopLines(parts, {at(0.0, 0.0), at(500.0, 500.0)}, {}, {0, 1, 16.25105});
            QByteArray all = lines[0].isInterrupted ? "interrupted" : "";
            for (const auto& piece : lines[0].pieces) {
                all += " |";
                for (const Vec2 p : piece)
                    all += ' ' + QByteArray::number(p.x - out, 'f', 3) + ',' +
                           QByteArray::number(p.y - out, 'f', 3);
            }
            return all;
        };
        QCOMPARE(told(1e6), told(0.0));
    }

    void wasteOnlyBesideWhatIsFree() {
        const std::vector<Vec2> straight{{1000.0, 0.0}, {1000.0, 1250.0}};
        const std::vector<Vec2> bent{{1000.0, 0.0}, {1000.0, 700.0}, {0.0, 700.0}};
        const Contour part = box(1500.0, 800.0, 300.0, 300.0);
        QVERIFY(wasteBeside(straight, kSheet, {part}));
        QVERIFY(wasteBeside(bent, kSheet, {part}));
        // Around everything, so that no outline is in the rectangle.
        const Contour around = box(-50.0, -50.0, 2600.0, 1350.0);
        QVERIFY(!wasteBeside(straight, kSheet, {around}));
        QVERIFY(!wasteBeside(bent, kSheet, {around}));
        QVERIFY(!wasteBeside(bent, kSheet, {part, box(100.0, 100.0, 50.0, 50.0)}));
    }

    void openOnesAreNoParts() {
        const auto lines = chopLines({polyline({{100.0, 300.0}, {2400.0, 300.0}}, false)}, kSheet,
                                     {}, {1, 0, 10.0});
        QCOMPARE(told(lines[0]), "upright | 1250.00,0.00 1250.00,1250.00");
    }

    void nothingInTheKeptRectangle() {
        const std::vector<Contour> parts{box(30.0, 30.0, 600.0, 1100.0),
                                         box(660.0, 30.0, 900.0, 250.0)};
        const Bounds kept{{650.0, 300.0}, {2500.0, 1250.0}};
        const auto lines = chopLines(parts, kSheet, kept, {2, 1, 10.0});
        QCOMPARE(told(lines[1]), "upright | 1666.67,0.00 1666.67,300.00");
        for (const ChopLine& line : lines)
            for (const auto& piece : line.pieces)
                for (const Vec2 p : piece)
                    QVERIFY2(p.x <= kept.min.x + 1e-9 || p.y <= kept.min.y + 1e-9, told(line));
        QVERIFY(nearest(lines, parts) >= 10.0 - tol::kSamePoint);
    }

    void randomParts() {
#ifdef __SANITIZE_ADDRESS__
        const int count = 10;
#else
        const int count = 30;
#endif
        std::mt19937 random(17);
        const auto between = [&](double from, double to) {
            return std::uniform_real_distribution<double>(from, to)(random);
        };
        int through = 0;
        for (int i = 0; i < count; ++i) {
            const Bounds area{{0.0, 0.0}, {between(200.0, 3000.0), between(200.0, 2000.0)}};
            std::vector<Contour> parts;
            const int many = int(between(0.0, 25.0));
            for (int k = 0; k < many; ++k) {
                const Vec2 at{between(-50.0, area.max.x), between(-50.0, area.max.y)};
                if (k % 4 == 0)
                    parts.push_back(circle(at, between(1.0, 200.0)));
                else
                    parts.push_back(
                        box(at.x, at.y, between(1.0, 400.0), between(1.0, 400.0))
                            .transformed(Transform::rotationDegrees(between(0.0, 180.0), at)));
            }
            const double clearance = i % 10 == 0 ? 0.0 : between(0.0, 40.0);
            const auto lines = chopLines(parts, area, {}, {i % 4, i % 3, clearance});
            QCOMPARE(lines.size(), std::size_t(i % 4 + i % 3));
            for (const ChopLine& line : lines) {
                for (const auto& piece : line.pieces) {
                    QVERIFY(piece.size() >= 2);
                    for (const Vec2 p : piece)
                        QVERIFY(p.x >= 0.0 && p.y >= 0.0 && p.x <= area.max.x && p.y <= area.max.y);
                }
                QVERIFY2(line.isInterrupted || runsThrough(line, area), told(line));
                through += line.isInterrupted ? 0 : 1;
            }
            const double least = nearest(lines, parts);
            QVERIFY2(least >= clearance - 2.0 * tol::kSamePoint,
                     qPrintable(QStringLiteral("%1: %2 < %3").arg(i).arg(least).arg(clearance)));
        }
        QVERIFY2(through > count / 2, qPrintable(QString::number(through)));
    }

    // The lower side is one straight curve that first goes back past its corner, and so reaches
    // out beyond it. That tip belongs to the part like everything else.
    void curvesThatTurnBack_data() {
        QTest::addColumn<double>("side");
        QTest::addColumn<double>("back");
        for (const double side : {100.0, 400.0, 2000.0})
            for (const double back : {0.02, 0.045, 0.1, 0.3})
                QTest::addRow("%g long, %g back", side, back) << side << back;
    }

    void curvesThatTurnBack() {
        QFETCH(double, side);
        QFETCH(double, back);
        const double corner = 2450.0 - side;
        const Contour part = *ContourBuilder({corner, 300.0})
                                  .cubicTo({corner - back * side, 300.0},
                                           {corner + side * 2.0 / 3.0, 300.0}, {2450.0, 300.0})
                                  .lineTo({2450.0, 500.0})
                                  .lineTo({corner, 500.0})
                                  .close();
        const Vec2 tip{part.bounds().min.x, 300.0};
        QVERIFY(tip.x < corner);
        // Leaves a gap of just twice the clearance beside the tip.
        const double clearance = 10.0;
        const double edge = tip.x - 2.0 * clearance;
        const Contour other = box(edge - 40.0, 250.0, 40.0, 300.0);
        const Bounds area{{2.0 * (tip.x - clearance) - 2500.0, 0.0}, {2500.0, 1250.0}};
        const auto lines = chopLines({part, other}, area, {}, {1, 0, clearance});
        QVERIFY(!lines[0].pieces.empty());
        double least = 1e9;
        for (const auto& piece : lines[0].pieces)
            for (std::size_t i = 1; i < piece.size(); ++i) {
                const Vec2 along = piece[i] - piece[i - 1];
                const double t =
                    std::clamp(dot(tip - piece[i - 1], along) / dot(along, along), 0.0, 1.0);
                least = std::min(least, distance(tip, piece[i - 1] + along * t));
            }
        QVERIFY2(least >= clearance - 2.0 * tol::kSamePoint, QByteArray::number(least, 'g', 12));
    }

    // All corners of the bar lie in the arms of the other part, but what is between them does not.
    void aBarAcrossTheArms() {
        const std::vector<Contour> parts{polyline({{200.0, 200.0},
                                                   {800.0, 200.0},
                                                   {800.0, 800.0},
                                                   {700.0, 800.0},
                                                   {700.0, 300.0},
                                                   {300.0, 300.0},
                                                   {300.0, 800.0},
                                                   {200.0, 800.0}},
                                                  true),
                                         box(250.0, 600.0, 500.0, 50.0)};
        const auto lines = chopLines(parts, {{0.0, 0.0}, {1000.0, 1000.0}}, {}, {0, 1, 5.0});
        QVERIFY2(nearest(lines, parts) >= 5.0 - tol::kSamePoint, told(lines[0]));
    }

    // Two parts with a common edge, one in the notch of the other: neither lies in the other.
    void aPartThatFillsTheNotchOfAnother() {
        const Bounds area{{0.0, 0.0}, {1000.0, 1000.0}};
        const Contour notched = polyline({{500.0, 20.0},
                                          {980.0, 20.0},
                                          {980.0, 980.0},
                                          {500.0, 980.0},
                                          {500.0, 800.0},
                                          {750.0, 500.0},
                                          {500.0, 200.0}},
                                         true);
        const Contour filling = polyline({{500.0, 200.0}, {750.0, 500.0}, {500.0, 800.0}}, true);
        // Leaves no other way than through the notch.
        const Contour nose = polyline({{20.0, 20.0},
                                       {470.0, 20.0},
                                       {470.0, 400.0},
                                       {560.0, 500.0},
                                       {470.0, 600.0},
                                       {470.0, 980.0},
                                       {20.0, 980.0}},
                                      true);
        QByteArrayList wrong;
        for (const double turned : {0.0, 90.0, 180.0, 270.0})
            for (const bool isReversed : {false, true}) {
                const Transform turn = Transform::rotationDegrees(turned, {500.0, 500.0});
                std::vector<Contour> parts;
                for (const Contour& part : {notched, filling, nose})
                    parts.push_back((isReversed ? part.reversed() : part).transformed(turn));
                const bool isUpright = turned == 0.0 || turned == 180.0;
                const Chops chops{isUpright ? 1 : 0, isUpright ? 0 : 1, 10.0};
                const auto lines = chopLines(parts, area, {}, chops);
                if (nearest(lines, parts) < 10.0 - tol::kSamePoint)
                    wrong << QByteArray::number(turned) + (isReversed ? " reversed" : "");
            }
        QVERIFY2(wrong.isEmpty(), wrong.join(", ").constData());
    }

    // A hole on the edge or touching it changes nothing.
    void holesThatTouchTheEdge() {
        const Bounds area{{0.0, 0.0}, {1000.0, 1000.0}};
        const std::vector<Contour> whole{box(100.0, 100.0, 300.0, 800.0),
                                         box(600.0, 100.0, 300.0, 800.0)};
        std::vector<Contour> holed = whole;
        holed.push_back(box(100.0, 300.0, 100.0, 100.0));               // on the edge
        holed.push_back(*ellipseOutline({800.0, 500.0}, 100.0, 100.0)); // touches it
        holed.push_back(box(650.0, 700.0, 100.0, 100.0));
        const Chops chops{1, 1, 5.0};
        const auto expected = chopLines(whole, area, {}, chops);
        const auto lines = chopLines(holed, area, {}, chops);
        QCOMPARE(lines.size(), expected.size());
        for (std::size_t i = 0; i < lines.size(); ++i)
            QVERIFY2(lines[i].pieces == expected[i].pieces, told(lines[i]));
    }

    // With curves, and with a line that finds no way and is looked for again in finer cells.
    void stopsBesideCurvesAndWithoutAWay() {
        const Bounds area{{0.0, 0.0}, {600.0, 400.0}};
        std::vector<Contour> parts{box(-10.0, 180.0, 620.0, 40.0)};
        for (int i = 0; i < 5; ++i)
            parts.push_back(*ellipseOutline({60.0 + 120.0 * i, 90.0}, 50.0, 30.0));
        long asked = 0;
        long most = -1;
        const auto listen = [&](double) { return ++asked != most; };
        const Chops chops{1, 1, 4.0};
        const auto whole = chopLines(parts, area, {}, chops, listen);
        QCOMPARE(whole.size(), 2u);
        QVERIFY(whole[0].isInterrupted);
        const long all = asked;
        const int times = hobel::test::kIsSanitized ? 2 : 12;
        for (int i = 0; i <= times; ++i) {
            most = i == times ? all : 1 + all * i / times;
            asked = 0;
            QVERIFY(chopLines(parts, area, {}, chops, listen).empty());
            QCOMPARE(asked, most);
        }
    }

    void manyParts() {
        std::vector<Contour> parts;
        for (int column = 0; column < 40; ++column)
            for (int row = 0; row < 25; ++row)
                parts.push_back(circle({30.0 + 62.0 * column, 25.0 + 50.0 * row}, 20.0));
        QElapsedTimer clock;
        clock.start();
        const auto lines = chopLines(parts, kSheet, {}, {4, 3, 5.0});
        qInfo("%lld ms", static_cast<long long>(clock.elapsed()));
        for (const ChopLine& line : lines)
            QVERIFY2(runsThrough(line, kSheet), told(line));
    }

    // Many of them lie between two places that are looked at, and have to go to a side all the
    // same: to the one of the line there, which is not that of its place on the sheet.
    void specksAtTheEdge_data() {
        QTest::addColumn<double>("from");
        QTest::addColumn<double>("to");
        QTest::addColumn<double>("longest");
        // Around the nearer end it is 1250 and what the way to the side adds.
        QTest::newRow("on both sides") << 1000.0 << 1500.0 << 1330.0;
        QTest::newRow("mostly on the right") << 1240.0 << 1500.0 << 1270.0;
    }
    void specksAtTheEdge() {
        QFETCH(double, from);
        QFETCH(double, to);
        QFETCH(double, longest);
        constexpr int kSpecks = 3000;
        std::vector<Contour> parts;
        for (int i = 0; i < kSpecks; ++i)
            parts.push_back(box(from + (to - from) * i / kSpecks, 1249.9, 0.1, 0.2));
        const auto lines = chopLines(parts, kSheet, {}, {1, 0, 10.0});
        QCOMPARE(lines.size(), 1u);
        QVERIFY2(runsThrough(lines[0], kSheet), told(lines[0]));
        double length = 0.0;
        for (std::size_t i = 1; i < lines[0].pieces[0].size(); ++i)
            length += distance(lines[0].pieces[0][i - 1], lines[0].pieces[0][i]);
        QVERIFY2(length < longest, told(lines[0]));
    }

    // It took minutes to straighten the line, which can be a single piece.
    void alongVeryManyParts() {
        const Bounds strip{{0.0, 0.0}, {3.0, 100000.0}};
#ifdef __SANITIZE_ADDRESS__
        constexpr int kParts = 250; // all of them take many minutes then
#else
        constexpr int kParts = 2000;
#endif
        std::vector<Contour> parts;
        for (int i = 0; i < kParts; ++i)
            parts.push_back(box(i % 2 == 0 ? 2.0 : 0.2, 1.0 + 49.0 * i, 0.8, 0.8));
        const hobel::test::WorkTimer clock;
        const auto lines = chopLines(parts, strip, {}, {1, 0, 0.3});
        const bool isQuick = clock.isWithin(60000);
        const qint64 took = clock.elapsed();
        qInfo("%lld ms", static_cast<long long>(took));
        QCOMPARE(lines.size(), 1u);
        QVERIFY2(runsThrough(lines[0], strip), told(lines[0]));
        QCOMPARE(lines[0].pieces[0].size(), 2u);
        QVERIFY2(isQuick, qPrintable(QString::number(took)));
    }
};

HOBEL_PARTS_TEST_MAIN(ChopTest)

#include "tst_chop.moc"
