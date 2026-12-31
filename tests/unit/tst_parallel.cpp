// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/offset.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <utility>
#include <vector>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

constexpr auto kRound = OffsetCorners::Round;
constexpr auto kSharp = OffsetCorners::Sharp;
constexpr auto kBevel = OffsetCorners::Bevel;
constexpr auto kLeft = LineSide::Left;
constexpr auto kRight = LineSide::Right;

// Curves are followed within tol::kCurve, and the check itself looks for the nearest place only
// that well.
constexpr double kSlack = 2.0 * tol::kCurve;
// Where two parts of a result cross at a narrow angle, that moves the tip between them by more.
// Something that is really missing leaves a gap far longer than this.
constexpr double kTipSlack = 0.05;

Contour lines(std::vector<Vec2> points) {
    ContourBuilder builder(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        builder.lineTo(points[i]);
    return *builder.open();
}

QString text(const Contour& contour) {
    QString all = contour.closed() ? QStringLiteral("closed") : QStringLiteral("open");
    const auto add = [&](Vec2 p) {
        // Without -0.
        all += QStringLiteral(" %1,%2").arg(p.x + 0.0, 0, 'f', 3).arg(p.y + 0.0, 0, 'f', 3);
    };
    for (const Segment& segment : contour.segments()) {
        add(segment.start());
        if (segment.kind() == Segment::Kind::Arc)
            all += QStringLiteral(" arc");
        else if (segment.kind() == Segment::Kind::Cubic)
            all += QStringLiteral(" cubic");
    }
    if (!contour.closed())
        add(contour.end());
    all.replace(QStringLiteral("-0.000"), QStringLiteral("0.000"));
    return all;
}

QString text(const std::optional<std::vector<Contour>>& contours) {
    if (!contours)
        return QStringLiteral("refused");
    QStringList all;
    for (const Contour& contour : *contours)
        all += text(contour);
    all.sort();
    return all.join(QStringLiteral("; "));
}

struct Nearest {
    double distance = 1e300;
    double side = 0.0;  // positive to the left
    bool isEnd = false; // of the line, or a corner that does not tell the side
};

Nearest nearest(const Contour& line, Vec2 p) {
    Nearest found;
    const auto segments = std::span(line.segments());
    std::size_t after = 0; // the segment that starts at the corner
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const double t = nearestParameter(segments[i], p);
        const Vec2 at = segments[i].pointAt(t);
        if (const double d = distance(p, at); d < found.distance) {
            found = {d, cross(segments[i].derivativeAt(t), p - at), t < 1e-6 || t > 1.0 - 1e-6};
            after = t < 0.5 ? i : i + 1;
        }
    }
    if (found.isEnd && after > 0 && after < segments.size()) {
        const Vec2 in = segments[after - 1].endDirection();
        const Vec2 out = segments[after].startDirection();
        const double turned = std::atan2(cross(in, out), dot(in, out));
        // What is nearest to a corner is on its outer side.
        found.side = -turned;
        found.isEnd = std::abs(turned) < 0.01 || std::abs(turned) > pi - 0.01;
    }
    return found;
}

double nearest(const std::vector<Contour>& contours, Vec2 p) {
    double found = 1e300;
    for (const Contour& contour : contours)
        found = std::min(found, nearest(contour, p).distance);
    return found;
}

double total(const std::vector<Contour>& contours) {
    double all = 0.0;
    for (const Contour& contour : contours)
        all += contour.length();
    return all;
}

Contour randomLine(std::mt19937& random) {
    const auto between = [&](double a, double b) {
        return std::uniform_real_distribution<double>(a, b)(random);
    };
    const auto point = [&] { return Vec2{between(0.0, 100.0), between(0.0, 100.0)}; };
    ContourBuilder builder(point());
    const int count = 1 + int(between(0.0, 7.0));
    for (int i = 0; i < count; ++i) {
        const double kind = between(0.0, 3.0);
        // One after the other: as arguments each compiler would take them in its own order.
        if (kind < 1.0) {
            builder.lineTo(point());
        } else if (kind < 2.0) {
            const double bulge = between(-1.5, 1.5);
            builder.arcTo(point(), bulge);
        } else {
            const Vec2 to = point();
            const Vec2 arriving = point();
            const Vec2 leaving = point();
            builder.cubicTo(leaving, arriving, to);
        }
    }
    return *builder.open();
}

} // namespace

class TestParallel : public QObject {
    Q_OBJECT

private slots:
    void corner() {
        const Contour line = lines({{0, 0}, {50, 0}, {50, 30}});
        // The way in needs no corner of its own.
        for (const OffsetCorners corners : {kRound, kSharp, kBevel})
            QCOMPARE(text(parallel(line, 5.0, kLeft, corners)),
                     QStringLiteral("open 0.000,5.000 45.000,5.000 45.000,30.000"));
        QCOMPARE(text(parallel(line, 5.0, kRight, kRound)),
                 QStringLiteral("open 0.000,-5.000 50.000,-5.000 arc 55.000,0.000 55.000,30.000"));
        QCOMPARE(text(parallel(line, 5.0, kRight, kSharp)),
                 QStringLiteral("open 0.000,-5.000 55.000,-5.000 55.000,30.000"));
        QCOMPARE(text(parallel(line, 5.0, kRight, kBevel)),
                 QStringLiteral("open 0.000,-5.000 50.000,-5.000 55.000,0.000 55.000,30.000"));
    }

    void arcsStayArcs() {
        const Contour half = *arcPath({0, 0}, 10.0, 0.0, 180.0);
        QCOMPARE(text(parallel(half, 3.0, kLeft)),
                 QStringLiteral("open 7.000,0.000 arc -7.000,0.000"));
        QCOMPARE(text(parallel(half, 3.0, kRight)),
                 QStringLiteral("open 13.000,0.000 arc -13.000,0.000"));
        // The last digit of the bulge does not make two arcs of it, more than rounding does.
        const auto rightOf = [](double bulge) {
            return parallel(*ContourBuilder({10, 0}).arcTo({-10, 0}, bulge).open(), 3.0, kRight)
                ->at(0)
                .segments()
                .size();
        };
        QCOMPARE(rightOf(std::nextafter(1.0, 0.0)), 1u);
        QCOMPARE(rightOf(std::nextafter(1.0, 2.0)), 1u);
        QCOMPARE(rightOf(1.001), 2u);
        // Beyond the centre all of it is nearer to another place of the arc.
        QCOMPARE(text(parallel(half, 12.0, kLeft)), QString());
    }

    // The other way round, left is right and the result runs the other way.
    void backwards() {
        const Contour line = lines({{0, 0}, {50, 0}, {50, 30}, {80, 10}});
        for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
            const auto left = parallel(line, 4.0, kLeft, corners);
            const auto right = parallel(line.reversed(), 4.0, kRight, corners);
            QVERIFY(left && right && left->size() == 1 && right->size() == 1);
            QCOMPARE(text(left->front()), text(right->front().reversed()));
        }
    }

    // A box of which one corner is open by less than twice the distance.
    void nearlyClosed() {
        const Contour box = lines({{0, 0}, {50, 0}, {50, 50}, {0, 50}, {0, 3}});
        const auto inside = parallel(box, 5.0, kLeft);
        QVERIFY(inside && inside->size() == 1);
        QVERIFY(inside->front().closed());
        QCOMPARE(inside->front().signedArea(), 1600.0);
        // Outside of it, it ends beside both ends.
        QCOMPARE(text(parallel(box, 5.0, kRight, kSharp)),
                 QStringLiteral("open 0.000,-5.000 55.000,-5.000 55.000,55.000 -5.000,55.000 "
                                "-5.000,3.000"));
    }

    // Between two parts that are nearer than twice the distance there is no room.
    void hairpin() {
        const Contour line = lines({{0, 0}, {50, 0}, {50, 8}, {0, 8}});
        QCOMPARE(text(parallel(line, 5.0, kLeft)), QString());
        QCOMPARE(text(parallel(line, 3.0, kLeft)),
                 QStringLiteral("open 0.000,3.000 47.000,3.000 47.000,5.000 0.000,5.000"));
        QCOMPARE(text(parallel(line, 5.0, kRight, kSharp)),
                 QStringLiteral("open 0.000,-5.000 55.000,-5.000 55.000,13.000 0.000,13.000"));
    }

    // It has no side at its end, so both go round it, and with every corner.
    void exactlyBack() {
        const Contour line = lines({{0, 0}, {50, 0}, {10, 0}});
        const Contour arcs = *ContourBuilder({0, 0}).arcTo({50, 0}, 0.4).arcTo({0, 0}, -0.4).open();
        for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
            QCOMPARE(
                text(parallel(line, 5.0, kLeft, corners)),
                QStringLiteral("open 0.000,5.000 50.000,5.000 arc 50.000,-5.000 10.000,-5.000"));
            QCOMPARE(
                text(parallel(line, 5.0, kRight, corners)),
                QStringLiteral("open 0.000,-5.000 50.000,-5.000 arc 50.000,5.000 10.000,5.000"));
            for (const LineSide side : {kLeft, kRight}) {
                const auto made = parallel(arcs, 5.0, side, corners);
                QVERIFY(made && made->size() == 1);
                QCOMPARE(made->front().segments().size(), std::size_t{3});
            }
        }
    }

    // A curve with a tip that is a tight bend, a cusp or a loop too small to be seen: the way round
    // it is on the same side each time.
    void tips_data() {
        QTest::addColumn<double>("across");
        for (const double across : {-0.1, -1e-2, -1e-3, -1e-4, -1e-6, 0.0, 1e-6, 1e-4, 1e-3})
            QTest::addRow("%g", across) << across;
    }
    void tips() {
        QFETCH(const double, across);
        const Contour line =
            *ContourBuilder({0, 0}).cubicTo({60 + across, 40}, {-across, 40}, {60, 0}).open();
        const Vec2 beyond{30, 35};
        for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
            for (const Contour& drawn : {line, line.reversed()}) {
                const bool isLeft = drawn.start() == line.start();
                const auto outer = parallel(drawn, 5.0, isLeft ? kLeft : kRight, corners);
                const auto inner = parallel(drawn, 5.0, isLeft ? kRight : kLeft, corners);
                QVERIFY(outer && inner);
                QCOMPARE(outer->size(), std::size_t{1});
                QVERIFY2(nearest(*outer, beyond) < 0.05, qPrintable(text(outer)));
                QCOMPARE(inner->size(), std::size_t{1});
                QVERIFY2(nearest(*inner, beyond) > 5.0, qPrintable(text(inner)));
            }
        }
    }

    // What lies in one line on both sides of the drawing is not one edge.
    void backThenACorner() {
        const Contour line = lines({{0, 0}, {50, 0}, {20, 0}, {20, -30}});
        const Contour mirrored = lines({{0, 0}, {50, 0}, {20, 0}, {20, 30}});
        for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
            const auto right = parallel(line, 3.0, kRight, corners);
            const auto left = parallel(mirrored, 3.0, kLeft, corners);
            QVERIFY(right && left);
            for (const double x : {21.0, 35.0, 49.0}) {
                QVERIFY2(nearest(*right, {x, 3}) < 1e-9, qPrintable(text(right)));
                QVERIFY2(nearest(*left, {x, -3}) < 1e-9, qPrintable(text(left)));
            }
            const auto back = parallel(line.reversed(), 3.0, kLeft, corners);
            QVERIFY(back);
            // An arc round the tip on both sides, and nothing farther out.
            for (const auto& side : {right, left, back, parallel(line, 3.0, kLeft, corners)}) {
                QVERIFY(side);
                QVERIFY2(nearest(*side, {53, 0}) < 1e-9, qPrintable(text(side)));
                for (const Contour& part : *side)
                    QVERIFY2(part.bounds().max.x < 53.0 + 1e-9, qPrintable(text(side)));
            }
            QVERIFY(std::abs(total(*back) - total(*right)) < 1e-6);
            QVERIFY(std::abs(total(*left) - total(*right)) < 1e-6);
        }
    }

    // A handle that nobody can see changes nothing, wherever it points: at the ends of a line and
    // at a corner in it, on both sides, with all corners.
    void tinyHandles_data() {
        QTest::addColumn<double>("handle");
        for (const double handle : {1e-7, 1e-6, 1e-5, 1e-4, 1e-3, 9e-3})
            QTest::addRow("%g mm", handle) << handle;
    }
    void tinyHandles() {
        QFETCH(const double, handle);
        const auto line = [](Vec2 first, Vec2 before, Vec2 after, Vec2 last) {
            return *Contour::fromSegments(
                {Segment::cubic({0, 0}, first, {30, 25}, {40, 0}),
                 Segment::cubic({40, 0}, {40, 25}, Vec2{60, 5} + before, {60, 5}),
                 Segment::cubic({60, 5}, Vec2{60, 5} + after, {45, -30}, {70, -40}),
                 Segment::cubic({70, -40}, {90, -45}, Vec2{95, -10} + last, {95, -10})},
                false);
        };
        const Contour plain = line({}, {}, {}, {});
        std::vector<Contour> hooked;
        for (int i = 0; i < (hobel::test::kIsSanitized ? 2 : 5); ++i) {
            const auto tiny = [&](int more) {
                return rotated(Vec2{handle, 0}, 2.0 * pi * (i + 0.37 * more) / 5.0);
            };
            hooked.push_back(line(tiny(0), tiny(5), tiny(11), tiny(16)));
        }
        for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
            for (const LineSide side : {kLeft, kRight}) {
                const auto wanted = parallel(plain, 4.0, side, corners);
                QVERIFY(wanted && !wanted->empty());
                for (const Contour& each : hooked) {
                    const auto made = parallel(each, 4.0, side, corners);
                    QVERIFY(made);
                    QCOMPARE(made->size(), wanted->size());
                    // The curve itself moves by less than half of the handle.
                    QVERIFY2(std::abs(total(*made) - total(*wanted)) < handle + 0.01,
                             qPrintable(text(made)));
                    double farthest = 0.0;
                    for (const Contour& part : *made)
                        for (const Segment& segment : part.segments())
                            for (const double t : {0.0, 0.5})
                                farthest = std::max(farthest, nearest(*wanted, segment.pointAt(t)));
                    for (const Contour& part : *made)
                        farthest = std::max(farthest, nearest(*wanted, part.end()));
                    QVERIFY2(farthest < handle + kSlack, qPrintable(text(made)));
                }
            }
            const auto wanted = outlineOf({plain}, 4.0, corners, LineEnds::Flat);
            QVERIFY(wanted);
            for (const Contour& each : hooked) {
                const auto made = outlineOf({each}, 4.0, corners, LineEnds::Flat);
                QVERIFY(made && made->size() == wanted->size());
                QVERIFY2(std::abs(total(*made) - total(*wanted)) < 2.0 * handle + 0.02,
                         qPrintable(text(made)));
            }
        }
    }

    // Steps that nobody can see, many or few, are as good as one line through them: in a straight
    // line, at a corner and across the line.
    void tinySteps_data() {
        QTest::addColumn<double>("step");
        QTest::addColumn<int>("count");
        for (const double step : {1e-7, 5e-7, 9e-7, 1.1e-6, 3e-6, 1.2e-5, 1e-4})
            for (const int count : {1, 2, 7, 2000})
                QTest::addRow("%d of %g mm", count, step) << step << count;
    }
    void tinySteps() {
        QFETCH(const double, step);
        QFETCH(const int, count);
        const Vec2 first{-30, 7};
        struct Shape {
            const char* name;
            double way; // of the steps
            Vec2 on;    // from their end to the end of the line
        };
        const double straight = std::atan2(-7.0, 30.0);
        for (const Shape& shape : {Shape{"straight", straight, {30, -7}},
                                   {"left", straight + 0.8, {4, 40}},
                                   {"right", straight - 0.8, {4, -40}},
                                   {"across", straight + pi / 2.0, {30, -7}},
                                   {"back", straight + pi, {30, -7.5}}}) {
            std::vector<Vec2> all{first, {0, 0}};
            const Vec2 each = rotated(Vec2{step, 0}, shape.way);
            for (int i = 1; i <= count; ++i)
                all.push_back(each * double(i));
            const Vec2 last = each * double(count);
            all.push_back(last + shape.on);
            std::vector<Vec2> few{first, {0, 0}};
            if (length(last) > 1e-5) // from there on it is an edge like others
                few.push_back(last);
            few.push_back(last + shape.on);
            for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
                for (const LineSide side : {kLeft, kRight}) {
                    const auto wanted = parallel(lines(few), 4.0, side, corners);
                    const auto made = parallel(lines(all), 4.0, side, corners);
                    QVERIFY(wanted && made);
                    const QByteArray told =
                        QByteArray(shape.name) + (corners == kRound   ? " round"
                                                  : corners == kSharp ? " sharp"
                                                                      : " bevel") +
                        (side == kLeft ? " left " : " right ") + text(made).left(300).toUtf8();
                    QVERIFY2(made->size() == wanted->size(), told);
                    QVERIFY2(std::abs(total(*made) - total(*wanted)) < 0.005, told);
                    for (const Contour& part : *made)
                        for (const Segment& segment : part.segments())
                            QVERIFY2(nearest(*wanted, segment.end()) < 0.002, told);
                }
            }
        }
    }

    // The same between arcs and cubics and at the ends, in any direction. Steps that stay within
    // less than one step are nothing, whatever they are drawn with.
    void tinyStepsBetweenCurves() {
        std::mt19937 random(451);
        const auto between = [&](double low, double high) {
            return low + (high - low) * (double(random()) / 4294967296.0);
        };
        const auto way = [&](double far) { return rotated(Vec2{far, 0}, between(0, 2 * pi)); };
        for (int i = 0; i < 60; ++i) {
            std::vector<Segment> clean;
            std::vector<Segment> drawn;
            Vec2 at{0, 0};
            Vec2 node{0, 0};
            const auto addTiny = [&] {
                // All of them within 4e-6 mm of the node.
                for (int count = int(between(1, 9)); count > 0; --count) {
                    const Vec2 to = node + way(std::pow(10.0, between(-8, -5.4)));
                    switch (random() % 3) {
                    case 0:
                        drawn.push_back(Segment::line(at, to));
                        break;
                    case 1:
                        drawn.push_back(Segment::arc(at, to, between(-1, 1)));
                        break;
                    default:
                        drawn.push_back(Segment::cubic(at, node + way(1e-6), node + way(1e-6), to));
                    }
                    at = to;
                }
            };
            for (int k = 0; k < 3; ++k) {
                addTiny();
                const Vec2 next = node + rotated(Vec2{between(15, 40), 0}, between(-1.2, 1.2));
                const unsigned kind = unsigned(random() % 3);
                const double bend = between(-0.4, 0.4);
                for (auto [all, from] : {std::pair{&clean, node}, std::pair{&drawn, at}}) {
                    const Vec2 along = (next - from) * 0.33;
                    if (kind == 0)
                        all->push_back(Segment::line(from, next));
                    else if (kind == 1)
                        all->push_back(Segment::arc(from, next, bend));
                    else
                        all->push_back(Segment::cubic(from, from + rotated(along, bend),
                                                      next - rotated(along, -bend), next));
                }
                at = node = next;
            }
            addTiny();
            for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
                for (const LineSide side : {kLeft, kRight}) {
                    const auto wanted =
                        parallel(*Contour::fromSegments(clean, false), 3.0, side, corners);
                    const auto made =
                        parallel(*Contour::fromSegments(drawn, false), 3.0, side, corners);
                    QVERIFY(wanted && made);
                    const QByteArray told = QByteArray::number(i) + ' ' + text(made).toUtf8();
                    QVERIFY2(made->size() == wanted->size(), told);
                    QVERIFY2(std::abs(total(*made) - total(*wanted)) < 0.01, told);
                    for (const Contour& part : *made)
                        for (const Segment& segment : part.segments())
                            QVERIFY2(nearest(*wanted, segment.end()) < 0.01, told);
                }
            }
        }
    }

    // Taken together does not mean left out: steps of half of the smallest size that add up to a
    // bend still are one.
    void bendOfTinySteps() {
        const double radius = 0.02;
        const int count = 12566; // of 5e-6 mm
        std::vector<Vec2> points{{-radius, -20}, {-radius, 0}};
        for (int i = 1; i < count; ++i)
            points.push_back(rotated(Vec2{-radius, 0}, -pi * i / count));
        points.push_back({radius, 0});
        points.push_back({radius, -20});
        const Contour drawn = lines(points);
        const Contour exact = *Contour::fromSegments({Segment::line({-radius, -20}, {-radius, 0}),
                                                      Segment::arc({-radius, 0}, {radius, 0}, -1.0),
                                                      Segment::line({radius, 0}, {radius, -20})},
                                                     false);
        for (const double distance : {0.01, 3.0}) {
            const auto wanted = parallel(exact, distance, kLeft);
            const auto made = parallel(drawn, distance, kLeft);
            QVERIFY(wanted && made);
            QCOMPARE(made->size(), std::size_t(1));
            QCOMPARE(wanted->size(), std::size_t(1));
            QVERIFY(std::abs(total(*made) - total(*wanted)) < 0.001);
            for (const Segment& segment : made->front().segments())
                QVERIFY(nearest(*wanted, segment.end()) < 1e-4);
        }
    }

    // Handles as short as a hook that nobody means are the shape itself where the curve is as small.
    void smallCurveKeepsItsHandles() {
        const double radius = 0.015;
        const double handle = radius * 0.5522847498;
        const Contour quarter = *Contour::fromSegments(
            {Segment::cubic({radius, 0}, {radius, handle}, {handle, radius}, {0, radius})}, false);
        const auto made = parallel(quarter, 3.0, kRight);
        QVERIFY(made);
        QCOMPARE(made->size(), std::size_t(1));
        QVERIFY(std::abs(made->front().length() - (3.0 + radius) * pi / 2.0) < 0.05);
    }

    // An arc that nearly closes would have another radius if a step were added to it.
    void stepBesideANearlyClosedArc() {
        const Vec2 first{10, 0};
        const Vec2 last{10, -2e-5}; // once round 0,0
        const std::vector<Segment> plain{Segment::arc(first, last, 2e6),
                                         Segment::line(last, {30, 5})};
        std::vector<Segment> drawn = plain;
        drawn.insert(drawn.begin(), Segment::line({10, 5e-6}, first));
        for (const LineSide side : {kLeft, kRight}) {
            const auto wanted = parallel(*Contour::fromSegments(plain, false), 3.0, side);
            const auto made = parallel(*Contour::fromSegments(drawn, false), 3.0, side);
            QVERIFY(wanted && made);
            QVERIFY(total(*wanted) > 30.0);
            QCOMPARE(made->size(), wanted->size());
            for (const Contour& part : *made)
                for (const Segment& segment : part.segments())
                    QVERIFY2(nearest(*wanted, segment.pointAt(0.5)) < 0.01, qPrintable(text(made)));
        }
    }

    // Short parts are only left out beside a longer one.
    void shortLineAlone() {
        for (const double size : {0.003, 0.009}) {
            for (const LineSide side : {kLeft, kRight}) {
                const auto made = parallel(lines({{0, 0}, {size, 0}}), 2.0, side);
                QVERIFY(made);
                QCOMPARE(made->size(), std::size_t(1));
                QVERIFY(std::abs(made->front().length() - size) < 1e-5);
            }
        }
    }

    // Nor does a short handle that belongs to the curve: it goes on smoothly there.
    void shortHandlesOfASmoothNode() {
        const Contour line =
            *Contour::fromSegments({Segment::cubic({0, 0}, {20, 0}, {49.995, 0}, {50, 0}),
                                    Segment::cubic({50, 0}, {50.005, 0}, {70, 20}, {70, 50})},
                                   false);
        for (const LineSide side : {kLeft, kRight}) {
            const auto round = parallel(line, 4.0, side, kRound);
            const auto sharp = parallel(line, 4.0, side, kSharp);
            QVERIFY(round && sharp && round->size() == 1);
            QCOMPARE(text(sharp), text(round));
        }
    }

    // With both handles at one end the curve is a line, and moves like one.
    void bothHandlesAtOneEnd() {
        std::mt19937 random(45);
        const auto between = [&](double low, double high) {
            return low + (high - low) * (double(random()) / 4294967296.0);
        };
        const Vec2 start{0, 0};
        const Vec2 end{60, 0};
        const Segment before = Segment::line({-20, 30}, start);
        const Segment after = Segment::line(end, {90, 20});
        for (int i = 0; i < 100; ++i) {
            const Vec2 at = i % 2 == 0 ? start : end;
            const auto tiny = [&] {
                return at + rotated(Vec2{std::pow(10.0, between(-7, -2.1)), 0}, between(0, 2 * pi));
            };
            const Vec2 first = tiny();
            const Segment curve = Segment::cubic(start, first, tiny(), end);
            for (const bool isAlone : {true, false}) {
                const auto line = [&](const Segment& middle) {
                    return isAlone ? *Contour::fromSegments({middle}, false)
                                   : *Contour::fromSegments({before, middle, after}, false);
                };
                for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
                    for (const LineSide side : {kLeft, kRight}) {
                        const auto wanted =
                            parallel(line(Segment::line(start, end)), 3.0, side, corners);
                        const auto made = parallel(line(curve), 3.0, side, corners);
                        QVERIFY(wanted && made);
                        QCOMPARE(made->size(), wanted->size());
                        QVERIFY2(std::abs(total(*made) - total(*wanted)) < 0.02,
                                 qPrintable(text(*made)));
                        for (const Contour& part : *made)
                            for (const Segment& segment : part.segments())
                                QVERIFY2(nearest(*wanted, segment.end()) < 0.01,
                                         qPrintable(text(*made)));
                    }
                }
            }
        }
    }

    // A cusp at a node, with coordinates as a file has them. Which side the first micrometres count
    // to depends on the last digit, and must not leave loose scraps.
    void cuspWithRoundedHandles() {
        std::mt19937 random(7);
        const auto between = [&](double low, double high) {
            return low + (high - low) * (double(random()) / 4294967296.0);
        };
        const auto rounded = [](Vec2 v) {
            return Vec2{std::round(v.x * 1000.0) / 1000.0, std::round(v.y * 1000.0) / 1000.0};
        };
        int others = 0;
        for (int i = 0; i < 40; ++i) {
            const double way = between(0, 2 * pi);
            const double distance = between(1, 6);
            const Vec2 node = rounded({between(-50, 50), between(-50, 50)});
            const auto at = [&](double far, double turned) {
                return node + rotated(Vec2{far, 0}, way + turned);
            };
            // One number after the other, in the same order with every compiler.
            const auto within = [&](double near, double far, double low, double high) {
                const double turned = between(low, high);
                return rounded(at(between(near, far), turned));
            };
            const Vec2 from = within(20, 60, 0.2, 1.0);
            const Vec2 leaving = within(15, 40, 0.1, 0.8);
            const Vec2 to = within(20, 60, -1.0, 1.0);
            const Vec2 arriving = within(15, 40, -0.8, 0.8);
            const Vec2 before = at(between(4, 25), 0);
            const Vec2 after = at(between(4, 25), 0);
            const auto line = [&](Vec2 a, Vec2 b) {
                return *Contour::fromSegments(
                    {Segment::cubic(from, leaving, a, node), Segment::cubic(node, b, arriving, to)},
                    false);
            };
            for (const LineSide side : {kLeft, kRight}) {
                const auto wanted = parallel(line(before, after), distance, side);
                const auto made = parallel(line(rounded(before), rounded(after)), distance, side);
                QVERIFY(wanted && made);
                QVERIFY2(std::abs(total(*made) - total(*wanted)) < 0.1, qPrintable(text(*made)));
                for (const Contour& part : *made)
                    QVERIFY2(part.length() >= tol::kJoinGap, qPrintable(text(*made)));
                others += made->size() != wanted->size();
            }
        }
        // Curves that leave nearly straight stay on the wrong side for a little longer.
        QVERIFY2(others <= 2, qPrintable(QString::number(others)));
    }

    // Told without the offset of another line: the result ends at right angles to what can be seen
    // of the ends, with nothing round them, and one curve has no corner that could be sharp.
    void endsBesideTinyHandles() {
        std::mt19937 random(38);
        const auto between = [&](double low, double high) {
            return low + (high - low) * (double(random()) / 4294967296.0);
        };
        const auto besideIt = [](Vec2 from, Vec2 to, double way) {
            return Vec2{from.y - to.y, to.x - from.x} * (way / distance(from, to));
        };
        const Vec2 start{0, 0};
        const Vec2 end{60, 0};
        for (int i = 0; i < 150; ++i) {
            const auto tiny = [&] {
                return rotated(Vec2{std::pow(10.0, between(-7, -2)), 0}, between(0, 2 * pi));
            };
            // Bent so little that nothing of the result is hidden.
            const Vec2 seen{between(20, 30), between(-8, 8)};
            const Contour first =
                *Contour::fromSegments({Segment::cubic(start, start + tiny(), seen, end)}, false);
            const Contour both = *Contour::fromSegments(
                {Segment::cubic(start, start + tiny(), end + tiny(), end)}, false);
            for (const bool isBoth : {false, true}) {
                const Contour& line = isBoth ? both : first;
                const Vec2 leavesTo = isBoth ? end : seen;
                const Vec2 comesFrom = isBoth ? start : seen;
                for (const LineSide side : {kLeft, kRight}) {
                    const double way = side == kLeft ? 3.0 : -3.0;
                    for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
                        const auto made = parallel(line, 3.0, side, corners);
                        QVERIFY(made && made->size() == 1);
                        const Contour& part = made->front();
                        const Vec2 from = start + besideIt(start, leavesTo, way);
                        const Vec2 to = end + besideIt(comesFrom, end, way);
                        QVERIFY2(distance(part.start(), from) < 0.05, qPrintable(text(made)));
                        QVERIFY2(distance(part.end(), to) < 0.05, qPrintable(text(made)));
                        QVERIFY(std::abs(total(*made) - line.length()) < 5.0);
                    }
                }
            }
        }
    }

    // A node close to a tip changes nothing.
    void cutBesideTheTip_data() {
        QTest::addColumn<double>("across");
        for (const double across : {-1e-2, -1e-4, 0.0, 1e-4})
            QTest::addRow("%g", across) << across;
    }
    void cutBesideTheTip() {
        QFETCH(const double, across);
        const Contour cusp =
            *ContourBuilder({0, 0}).cubicTo({60 + across, 40}, {-across, 40}, {60, 0}).open();
        const Contour uneven =
            *ContourBuilder({11.301964082954232, 52.611916615402976})
                 .cubicTo({0.60432, 35.12214}, {4.60432 + across, 6.77}, {-9.2, 77.9})
                 .open();
        for (const Contour& line : {cusp, uneven}) {
            for (const double beside : {-1e-3, 1e-6, 1e-2}) {
                const auto [first, second] = line.segments().front().split(0.5 + beside);
                const Contour cut = *Contour::fromSegments({first, second}, false);
                for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
                    for (const LineSide side : {kLeft, kRight}) {
                        const LineSide other = side == kLeft ? kRight : kLeft;
                        const auto whole = parallel(line, 5.0, side, corners);
                        const auto parts = parallel(cut, 5.0, side, corners);
                        const auto back = parallel(cut.reversed(), 5.0, other, corners);
                        QVERIFY(whole && parts && back);
                        QVERIFY2(std::abs(total(*parts) - total(*whole)) < 0.5,
                                 qPrintable(text(parts)));
                        QVERIFY2(std::abs(total(*back) - total(*whole)) < 0.5,
                                 qPrintable(text(back)));
                    }
                }
            }
        }
    }

    // One where the loop has half a turn on each side of the node.
    void cutInTheLoop() {
        const Contour line = *ContourBuilder({11.301964082954232, 52.611916615402976})
                                  .cubicTo({4.2531811837898301, 41.087788866624109},
                                           {5.9518786454824149, 28.040270968598115},
                                           {5.9990807815840004, 27.55833634713554})
                                  .cubicTo({6.0462829176855859, 27.076401725672973},
                                           {4.4419897281961713, 39.160050380773825},
                                           {-9.2127744733322281, 77.89825573824865})
                                  .open();
        for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
            for (const Contour& drawn : {line, line.reversed()}) {
                const bool isForward = drawn.start() == line.start();
                const auto outer = parallel(drawn, 8.0, isForward ? kLeft : kRight, corners);
                const auto inner = parallel(drawn, 8.0, isForward ? kRight : kLeft, corners);
                QVERIFY(outer && inner);
                QVERIFY2(nearest(*outer, {6.5, 19.6}) < 0.1, qPrintable(text(outer)));
                QVERIFY2(nearest(*inner, {6.5, 19.6}) > 4.0, qPrintable(text(inner)));
            }
        }
    }

    void crossingItself() {
        const Contour line = lines({{0, 0}, {50, 50}, {50, 0}, {0, 50}});
        const auto left = parallel(line, 3.0, kLeft);
        const auto right = parallel(line, 3.0, kRight);
        QVERIFY(left && right);
        QCOMPARE(left->size(), std::size_t(2));
        // Two pieces beside the ends, and one that goes round between the crossing and the corners.
        QCOMPARE(right->size(), std::size_t(3));
        QCOMPARE(std::ranges::count_if(*right, &Contour::closed), 1);
    }

    // The round end around the start touches the middle of a line beside another part. That one has
    // to stay.
    void besideTheRoundEnd() {
        const auto left = parallel(lines({{60, 70}, {60, 90}, {90, 60}, {60, 80}}), 10.0, kLeft);
        QVERIFY(left && left->size() == 1);
        QCOMPARE(left->front().start(), (Vec2{50.0, 70.0}));
    }

    void outline() {
        const Contour line = lines({{0, 0}, {50, 0}});
        QCOMPARE(text(outlineOf({line}, 5.0, kSharp, LineEnds::Flat)),
                 QStringLiteral("closed 0.000,5.000 0.000,-5.000 50.000,-5.000 50.000,5.000"));
        const auto slot = outlineOf({line}, 5.0);
        QVERIFY(slot && slot->size() == 1);
        QVERIFY(std::abs(slot->front().signedArea() - (500.0 + 25.0 * pi)) < 1e-6);
        const Contour corner = lines({{0, 0}, {50, 0}, {50, 30}});
        const auto area = [&](OffsetCorners corners, LineEnds ends) {
            const auto made = outlineOf({corner}, 5.0, corners, ends);
            return made && made->size() == 1 ? made->front().signedArea() : 0.0;
        };
        // Two strips that share a square of 5 x 5, and what is put at the corner.
        const double strips = 500.0 + 300.0 - 25.0;
        QVERIFY(std::abs(area(kSharp, LineEnds::Flat) - strips - 25.0) < 1e-6);
        QVERIFY(std::abs(area(kBevel, LineEnds::Flat) - strips - 12.5) < 1e-6);
        QVERIFY(std::abs(area(kRound, LineEnds::Flat) - strips - 25.0 * pi / 4.0) < 1e-6);
        QVERIFY(std::abs(area(kSharp, LineEnds::Round) - strips - 25.0 - 25.0 * pi) < 1e-6);
    }

    // Lines that cross have one outline.
    void outlineOfACross() {
        const auto cross = outlineOf({lines({{0, 0}, {40, 0}}), lines({{20, -20}, {20, 20}})}, 2.0,
                                     kSharp, LineEnds::Flat);
        QVERIFY(cross && cross->size() == 1);
        QCOMPARE(cross->front().segments().size(), std::size_t(12));
        QVERIFY(std::abs(cross->front().signedArea() - (160.0 + 160.0 - 16.0)) < 1e-6);
    }

    void refusals() {
        const Contour line = lines({{0, 0}, {50, 0}});
        const Contour closed = *rectangleOutline({0, 0}, 10, 10, 0);
        for (const double distance : {0.0, -1.0, std::nan(""), HUGE_VAL, tol::kSamePoint / 2.0}) {
            QVERIFY(!parallel(line, distance, kLeft));
            QVERIFY(!outlineOf({line}, distance));
        }
        QVERIFY(!parallel(closed, 1.0, kLeft));
        QVERIFY(!outlineOf({line, closed}, 1.0));
    }

    // The two ways cross a hair behind their tip. What is parallel goes round the tip on the side
    // that is outside there, and the tiny loop leaves nothing on the other.
    void tinyLoopAtTheTip() {
        const Vec2 tip{69.562, 59.485};
        const Contour line = *ContourBuilder({22.207, 90.9})
                                  .cubicTo({36.878, 95.241}, {17.536, 0.57}, tip)
                                  .cubicTo({66.235, 55.941}, {98.418, 46.244}, {63.616, 28.798})
                                  .open();
        const double by = 6.65;
        for (const Contour& drawn : {line, line.reversed()}) {
            const bool isForward = drawn.start() == line.start();
            const auto around = parallel(drawn, by, isForward ? kLeft : kRight);
            const auto inside = parallel(drawn, by, isForward ? kRight : kLeft);
            QVERIFY(around && inside);
            const Vec2 beyond = tip + Vec2{1.0, 1.0} * (by / std::numbers::sqrt2);
            QVERIFY2(nearest(*around, beyond) < 0.1, qPrintable(text(around)));
            QVERIFY2(nearest(*inside, beyond) > by, qPrintable(text(inside)));
            for (const auto& made : {*around, *inside})
                for (const Contour& part : made)
                    for (const Segment& segment : part.segments())
                        for (const double t : {0.0, 0.25, 0.5, 0.75, 1.0})
                            QVERIFY(std::abs(nearest(line, segment.pointAt(t)).distance - by) <
                                    kSlack);
        }
    }

    void matchesDistances_data() {
        QTest::addColumn<int>("first");
        for (int first = 0; first < 200; first += 50)
            QTest::addRow("from %d", first) << first;
    }
    // By what "parallel" means: every place of it is that far from the line and on its side, and
    // no place that is both is missing.
    void matchesDistances() {
        QFETCH(const int, first);
        for (int seed = first; seed < first + (hobel::test::kIsSanitized ? 10 : 50); ++seed) {
            std::mt19937 random(static_cast<unsigned>(seed));
            const Contour line = randomLine(random);
            const double by = std::pow(10.0, std::uniform_real_distribution(-0.5, 1.3)(random));
            std::vector<Vec2> beside;
            for (const LineSide side : {kLeft, kRight}) {
                const double sign = side == kLeft ? 1.0 : -1.0;
                const auto made = parallel(line, by, side);
                QVERIFY(made);
                for (const Contour& part : *made) {
                    for (const Segment& segment : part.segments()) {
                        beside.push_back(segment.pointAt(0.5));
                        for (const double t : {0.0, 0.25, 0.5, 0.75, 1.0}) {
                            const Nearest at = nearest(line, segment.pointAt(t));
                            QVERIFY2(std::abs(at.distance - by) < kSlack, qPrintable(text(line)));
                            // Tiny ones can lie where the sides meet.
                            if (t == 0.5 && !at.isEnd && segment.length() > 0.05)
                                QVERIFY2(at.side * sign > 0.0, qPrintable(text(line)));
                        }
                    }
                }
                for (const Segment& segment : line.segments()) {
                    for (int i = 1; i < 20; ++i) {
                        const Vec2 along = segment.derivativeAt(i / 20.0);
                        if (length(along) < tol::kSamePoint)
                            continue;
                        const Vec2 there = segment.pointAt(i / 20.0) +
                                           perpendicular(along / length(along)) * (sign * by);
                        if (nearest(line, there).distance > by - tol::kSamePoint)
                            QVERIFY2(nearest(*made, there) < kTipSlack, qPrintable(text(line)));
                    }
                }
            }
            const auto around = outlineOf({line}, by);
            QVERIFY(around);
            for (const Contour& contour : *around)
                for (const Segment& segment : contour.segments())
                    for (const double t : {0.0, 0.25, 0.5, 0.75})
                        QVERIFY2(std::abs(nearest(line, segment.pointAt(t)).distance - by) < kSlack,
                                 qPrintable(text(line)));
            // It has both parallels and what is left of the round ends.
            for (const Vec2 there : beside)
                QVERIFY2(nearest(*around, there) < kTipSlack, qPrintable(text(line)));
            for (const Vec2 end : {line.start(), line.end()}) {
                for (int i = 0; i < 24; ++i) {
                    const double angle = 2.0 * pi * i / 24.0;
                    const Vec2 there = end + Vec2{std::cos(angle), std::sin(angle)} * by;
                    if (nearest(line, there).distance > by - tol::kSamePoint)
                        QVERIFY2(nearest(*around, there) < kTipSlack, qPrintable(text(line)));
                }
            }
        }
    }

    // All that is beside the steps of the tight turns lies across each other. 700 of them once took
    // 15 seconds.
    void veryManyStepsInOnePlace_data() {
        QTest::addColumn<int>("count");
        for (const int count : {60, 200, 700})
            QTest::addRow("%d", count) << count;
    }
    void veryManyStepsInOnePlace() {
        QFETCH(int, count);
        stepsInOnePlace(count);
    }
    // A function of its own, for parts share functions, not rows.
    void mostStepsInOnePlace() { stepsInOnePlace(3000); }

    // What nobody can see gets no corners as large as the distance.
    void bitsThatNobodyCanSee_data() {
        QTest::addColumn<Contour>("drawn");
        QTest::addColumn<Contour>("meant");
        const Contour straight = lines({{-10, 0}, {10, 0}});
        const Contour angle = lines({{-10, 0}, {0, 0}, {0, 10}});
        QTest::newRow("at the end") << lines({{-10, 0}, {10, 0}, {10, 0.001}}) << straight;
        QTest::newRow("at the start") << lines({{-10.004, 0.008}, {-10, 0}, {10, 0}}) << straight;
        QTest::newRow("back at the end") << lines({{-10, 0}, {10, 0}, {9.995, 0}}) << straight;
        QTest::newRow("wandering at the end")
            << lines({{-10, 0}, {10, 0}, {10, 7e-6}, {9.999991, 2e-6}, {10.000003, -5e-6}})
            << straight;
        QTest::newRow("out and back")
            << lines({{-10, 0}, {0, 0}, {0, 0.001}, {0, 0}, {10, 0}}) << straight;
        QTest::newRow("out and nearly back")
            << lines({{-10, 0}, {0, 0}, {0, 0.006}, {0.005, 0}, {10, 0}}) << straight;
        QTest::newRow("too far at a corner")
            << lines({{-10, 0}, {0.002, 0}, {0, 0}, {0, 10}}) << angle;
        QTest::newRow("at an arc")
            << *ContourBuilder({-10, 0})
                    .lineTo({0, 0})
                    .lineTo({-0.003, 0.004})
                    .lineTo({0, 0})
                    .arcTo({10, 10}, 0.4)
                    .open()
            << *ContourBuilder({-10, 0}).lineTo({0, 0}).arcTo({10, 10}, 0.4).open();
        const auto curved = [](Vec2 control, Vec2 end) {
            return *ContourBuilder({-10, 0})
                        .lineTo({0, 0})
                        .cubicTo({0, 0.008}, control, end)
                        .lineTo({10, 0})
                        .open();
        };
        QTest::newRow("a curve out and back") << curved({0, 0.008}, {0, 0}) << straight;
        QTest::newRow("a curve out and beside it back")
            << curved({0.001, 0.008}, {0.001, 0}) << straight;
        QTest::newRow("a curve out, back past the start and home")
            << curved({0, -0.008}, {0, 0}) << straight;
        // Handles that run past each other, though the curve never goes back.
        const auto rounded = [](double handle) {
            return *ContourBuilder({-10, 0})
                        .lineTo({0, 0})
                        .cubicTo({handle, 0}, {0.005, 0.005 - handle}, {0.005, 0.005})
                        .lineTo({0.005, 10})
                        .open();
        };
        QTest::newRow("a fillet with crossed handles") << rounded(0.00525) << rounded(0.005);
        // This one bends to both sides, and only its corner is left.
        QTest::newRow("a fillet with handles crossed far")
            << rounded(0.0075) << lines({{-10, 0}, {0.005, 0}, {0.005, 10}});
        const auto tip = [](Vec2 control1, Vec2 control2) {
            return *ContourBuilder({-10, 0})
                        .lineTo({0, 0})
                        .cubicTo(control1, control2, {0, 0.006})
                        .lineTo({-10, 0.006})
                        .open();
        };
        const Contour blunt = lines({{-10, 0}, {0, 0}, {0, 0.006}, {-10, 0.006}});
        QTest::newRow("a tip with swapped handles") << tip({0, 0.004}, {0, 0.002}) << blunt;
        QTest::newRow("a tip with both handles in one place")
            << tip({0, 0.003}, {0, 0.003 - 1e-9}) << blunt;
        QTest::newRow("a tip with both handles nearly in one place")
            << tip({0, 0.003}, {1e-9, 0.003}) << blunt;
        // These were meant, or they are how a curve was drawn.
        const auto itself = [](const char* name, const Contour& line) {
            QTest::newRow(name) << line << line;
        };
        itself("a bevel", lines({{-10, 0}, {0, 0}, {0.005, 0.005}, {0.005, 10}}));
        itself("one that can be seen", lines({{-10, 0}, {10, 0}, {10, 0.02}}));
        itself("one beside a short piece", lines({{0, 0}, {0.05, 0}, {0.05, 0.008}}));
        std::vector<Vec2> steps;
        for (int i = 0; i <= 200; ++i)
            steps.push_back({0.5 * std::cos(0.015 * i), 0.5 * std::sin(0.015 * i)});
        itself("a curve in short steps", lines(steps));
    }
    void bitsThatNobodyCanSee() {
        QFETCH(Contour, drawn);
        QFETCH(Contour, meant);
        const bool isItself = drawn.segments() == meant.segments();
        for (const OffsetCorners corners :
             {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel}) {
            const auto isMade = [&](const std::optional<std::vector<Contour>>& made,
                                    const std::optional<std::vector<Contour>>& wanted) {
                if (!made || !wanted || made->size() != wanted->size())
                    return false;
                for (const auto& [some, others] : {std::pair(&*made, &*wanted), {&*wanted, &*made}})
                    for (const Contour& contour : *some)
                        for (const Segment& segment : contour.segments())
                            for (const double t : {0.0, 0.5})
                                if (nearest(*others, segment.pointAt(t)) > 0.02)
                                    return false;
                return true;
            };
            for (const LineSide side : {LineSide::Left, LineSide::Right}) {
                const auto made = parallel(drawn, 3.0, side, corners);
                QVERIFY2(isMade(made, parallel(meant, 3.0, side, corners)), qPrintable(text(made)));
            }
            for (const LineEnds ends : {LineEnds::Round, LineEnds::Flat}) {
                const auto made = outlineOf({drawn}, 3.0, corners, ends);
                QVERIFY2(isMade(made, outlineOf({meant}, 3.0, corners, ends)),
                         qPrintable(text(made)));
            }
            if (!isItself || corners != OffsetCorners::Round)
                continue;
            // The corners of a bevel or of a piece that can be seen are still there.
            const auto right = parallel(drawn, 3.0, LineSide::Right, corners);
            const Vec2 last = right->front().end();
            const Vec2 along = drawn.segments().back().endDirection();
            const Vec2 beside = drawn.end() + 3.0 * Vec2{along.y, -along.x};
            QVERIFY2(right->size() == 1 && distance(last, beside) < 0.001, qPrintable(text(right)));
        }
    }

    // A step of a few micrometres between two pieces may be left out, but neither of them may turn
    // for it: at the free end the offset goes astray by as much as its distance is long.
    void neighboursOfABitDoNotTurn_data() {
        QTest::addColumn<Contour>("line");
        QTest::addColumn<double>("by");
        QTest::newRow("a short piece at the end")
            << lines({{-20, 0}, {0, 0}, {0, 0.008}, {0.8, 0.008}}) << 3.0;
        QTest::newRow("a short piece at the start")
            << lines({{0.8, 0.008}, {0, 0.008}, {0, 0}, {-20, 0}}) << 3.0;
        QTest::newRow("a short piece, farther")
            << lines({{-20, 0}, {0, 0}, {0, 0.008}, {0.8, 0.008}}) << 20.0;
        QTest::newRow("equally long pieces, far")
            << lines({{-10, 0}, {0, 0}, {0, 0.005}, {10, 0.005}}) << 100.0;
    }
    void neighboursOfABitDoNotTurn() {
        QFETCH(Contour, line);
        QFETCH(double, by);
        for (const LineSide side : {LineSide::Left, LineSide::Right}) {
            const auto made = parallel(line, by, side, OffsetCorners::Round);
            QVERIFY(made && made->size() == 1);
            const auto beside = [&](Vec2 at, Vec2 along) {
                const Vec2 left{-along.y, along.x};
                return at + (side == LineSide::Left ? by : -by) * left;
            };
            const Vec2 first = beside(line.start(), line.segments().front().startDirection());
            const Vec2 last = beside(line.end(), line.segments().back().endDirection());
            QVERIFY2(distance(made->front().start(), first) < 0.02 &&
                         distance(made->front().end(), last) < 0.02,
                     qPrintable(text(made)));
        }
    }

    // Two corners the same way, a little more than half a turn in all: nothing goes out and back.
    void narrowTurnStays() {
        const Contour line = lines({{0, 0}, {10, 0}, {10, 0.008}, {0, 0.002}});
        const auto made = parallel(line, 3.0, LineSide::Right, OffsetCorners::Sharp);
        QVERIFY(made && made->size() == 1);
        // Round the square end of the turn: 10 mm there, 3 + 6 + 3 mm round it, and back.
        const double length = made->front().length();
        QVERIFY2(std::abs(length - 32.0) < 0.05, qPrintable(text(made)));
    }

    // The same with a round end: an arc of half a turn is no way straight back.
    // Out, round a curve too narrow to be seen, and back: the parallel goes round the end too.
    void roundTheEndOfANarrowTurn() {
        for (const double width : {0.0001, 0.001, 0.003, 0.0079, 0.0081, 0.01, 0.013, 0.05})
            for (const double distance : {0.1, 3.0})
                for (const auto corners :
                     {OffsetCorners::Round, OffsetCorners::Sharp, OffsetCorners::Bevel}) {
                    const double handle = 0.6625 * width;
                    const Contour line =
                        *ContourBuilder({0, 0})
                             .lineTo({10, 0})
                             .cubicTo({10 + handle, 0}, {10 + handle, width}, {10, width})
                             .lineTo({0, width})
                             .open();
                    const auto made = parallel(line, distance, LineSide::Right, corners);
                    QVERIFY(made && made->size() == 1);
                    const double far = made->front().bounds().max.x;
                    QVERIFY2(std::abs(far - (10.0 + width / 2.0 + distance)) < 5.0 * tol::kCurve,
                             qPrintable(QStringLiteral("width %1, distance %2, corners %3: %4")
                                            .arg(width)
                                            .arg(distance)
                                            .arg(int(corners))
                                            .arg(far)));
                }
    }

    void narrowRoundTurnStays_data() {
        QTest::addColumn<Contour>("line");
        const auto turn = [](double bulge, double to) {
            return *ContourBuilder({0, 0})
                        .lineTo({10, 0})
                        .arcTo({10, 0.008}, bulge)
                        .lineTo({0, to})
                        .open();
        };
        QTest::newRow("the sides come closer") << turn(1.0, 0.002);
        QTest::newRow("the sides open") << turn(1.0, 0.02);
        QTest::newRow("a little more than half a circle") << turn(1.001, 0.008);
        QTest::newRow("a cubic") << *ContourBuilder({0, 0})
                                         .lineTo({10, 0})
                                         .cubicTo({10.0053, 0}, {10.0053, 0.008}, {10, 0.008})
                                         .lineTo({0, 0.002})
                                         .open();
    }
    void narrowRoundTurnStays() {
        QFETCH(Contour, line);
        const auto made = parallel(line, 3.0, LineSide::Right, OffsetCorners::Sharp);
        QVERIFY(made && made->size() == 1);
        const double length = made->front().length();
        QVERIFY2(std::abs(length - (20.0 + 3.0 * std::numbers::pi)) < 0.05, qPrintable(text(made)));
    }

    // Cubics that hardly leave their start are nothing but a disc on each side. Several of them,
    // and no other piece, once crashed the program.
    void onlyHooks_data() {
        QTest::addColumn<double>("size");
        QTest::newRow("0.002 mm") << 0.002;
        QTest::newRow("0.004 mm") << 0.004;
        QTest::newRow("0.007 mm") << 0.007;
    }
    void onlyHooks() {
        QFETCH(double, size);
        const auto hook = [size](Vec2 at) {
            return *ContourBuilder(at)
                        .cubicTo(at + Vec2{size, 0.0}, at + Vec2{size, 0.01 * size},
                                 at + Vec2{0.0, 0.01 * size})
                        .open();
        };
        const Vec2 meet{0.0, 0.01 * size};
        const Contour corner =
            *ContourBuilder({0, 0})
                 .cubicTo({size, 0.0}, {size, meet.y}, meet)
                 .cubicTo({0.0, size}, {0.01 * size, size}, {0.01 * size, meet.y})
                 .open();
        for (const OffsetCorners corners : {kRound, kSharp, kBevel}) {
            const auto made = outlineOf({hook({0, 0}), hook({10, 0})}, 3.0, corners);
            QVERIFY(made && made->size() == 2);
            for (const Contour& disc : *made)
                QVERIFY2(std::abs(disc.signedArea() - 9.0 * pi) < 20.0 * size,
                         qPrintable(text(disc)));
            QVERIFY(outlineOf({hook({0, 0}), hook({10, 0})}, 3.0, corners, LineEnds::Flat));
            for (const LineSide side : {kLeft, kRight})
                QVERIFY(parallel(corner, 3.0, side, corners));
        }
    }

private:
    static void stepsInOnePlace(int count) {
        constexpr double kBy = 4.0;
        const Segment curve = Segment::cubic({0, 0}, {40, 30}, {0, 30}, {40, 0});
        ContourBuilder builder(curve.start());
        for (int i = 1; i < count; ++i)
            builder.lineTo(curve.pointAt(double(i) / count));
        const Contour line = *builder.lineTo(curve.end()).open();
        const Contour exact = *ContourBuilder(curve.start())
                                   .cubicTo(curve.control1(), curve.control2(), curve.end())
                                   .open();
        // The steps leave the curve by less and less.
        const double slack = std::max(0.005, 400.0 / count / count);
        // Looking at each of them takes minutes with the sanitizers.
        constexpr std::size_t kStep = hobel::test::kIsSanitized ? 8 : 1;
        for (const LineSide side : {LineSide::Left, LineSide::Right}) {
            const hobel::test::WorkTimer time;
            const auto made = parallel(line, kBy, side, OffsetCorners::Round);
            QVERIFY2(time.isWithin(6000), qPrintable(QString::number(time.elapsed())));
            const auto wanted = parallel(exact, kBy, side, OffsetCorners::Round);
            QVERIFY(made && wanted);
            QCOMPARE(made->size(), wanted->size());
            for (const auto& [some, others] : {std::pair(&*made, &*wanted), {&*wanted, &*made}})
                for (const Contour& contour : *some)
                    for (std::size_t i = 0; i < contour.segments().size(); i += kStep) {
                        const double off = nearest(*others, contour.segments()[i].pointAt(0.5));
                        QVERIFY2(off < slack, qPrintable(QString::number(off)));
                    }
        }
    }
};

HOBEL_PARTS_TEST_MAIN(TestParallel)
#include "tst_parallel.moc"
