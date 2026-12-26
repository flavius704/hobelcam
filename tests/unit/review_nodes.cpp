// SPDX-License-Identifier: EUPL-1.2
// Tests by the reviewer of M5-08. Points and distances are worked out here from the
// coordinates, not with pointAt() or nearestPlace().
#include "geom/nodes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;
using Kind = Segment::Kind;
using T = NodeType;

namespace {

double far(Vec2 p, Vec2 q) {
    return std::hypot(p.x - q.x, p.y - q.y);
}

// Points along a contour, `each` steps a segment.
std::vector<Vec2> pointsOf(const Contour& contour, int each) {
    std::vector<Vec2> points{contour.start()};
    for (const Segment& s : contour.segments())
        for (int k = 1; k <= each; ++k) {
            const double t = double(k) / each;
            const double u = 1.0 - t;
            const Vec2 a = s.start();
            const Vec2 b = s.end();
            if (s.kind() == Kind::Line) {
                points.push_back({a.x * u + b.x * t, a.y * u + b.y * t});
            } else if (s.kind() == Kind::Cubic) {
                const Vec2 c = s.control1();
                const Vec2 d = s.control2();
                const double w[] = {u * u * u, 3 * u * u * t, 3 * u * t * t, t * t * t};
                points.push_back({w[0] * a.x + w[1] * c.x + w[2] * d.x + w[3] * b.x,
                                  w[0] * a.y + w[1] * c.y + w[2] * d.y + w[3] * b.y});
            } else {
                // Around the centre, which is (1 - b^2) / 4b of the chord to its left.
                const double m = s.bulge();
                const double off = (1 - m * m) / (4 * m);
                const Vec2 centre{(a.x + b.x) / 2 - (b.y - a.y) * off,
                                  (a.y + b.y) / 2 + (b.x - a.x) * off};
                const double angle = 4 * std::atan(m) * t;
                const Vec2 r{a.x - centre.x, a.y - centre.y};
                points.push_back({centre.x + r.x * std::cos(angle) - r.y * std::sin(angle),
                                  centre.y + r.x * std::sin(angle) + r.y * std::cos(angle)});
            }
        }
    return points;
}

double toChord(Vec2 p, Vec2 a, Vec2 b) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double squared = dx * dx + dy * dy;
    const double t =
        squared > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / squared, 0.0, 1.0) : 0.0;
    return far(p, {a.x + dx * t, a.y + dy * t});
}

// The greatest distance of either from the other. The chords are 1/2000 of a segment, for
// curves of size 20 closer to them than 1e-5.
double apart(const Contour& a, const Contour& b) {
    double worst = 0.0;
    for (const auto& [from, to] : {std::pair(&a, &b), std::pair(&b, &a)}) {
        const std::vector<Vec2> chords = pointsOf(*to, 2000);
        for (const Vec2 p : pointsOf(*from, 37)) {
            double least = 1e300;
            for (std::size_t i = 1; i < chords.size(); ++i)
                least = std::min(least, toChord(p, chords[i - 1], chords[i]));
            worst = std::max(worst, least);
        }
    }
    return worst;
}

Chosen only(std::size_t count, std::initializer_list<std::size_t> which) {
    Chosen chosen(count, false);
    for (const std::size_t i : which)
        chosen[i] = true;
    return chosen;
}

Contour single(Vec2 a, Vec2 b, Vec2 c, Vec2 d, bool closed = false) {
    return *Contour::fromSegments({Segment::cubic(a, b, c, d)}, closed);
}

// How far off the shape is after a node was added at t and removed; infinite if it is gone.
double afterThereAndBack(const Contour& contour, std::size_t segment, double t) {
    const auto added = addNode(contour, {segment, t});
    if (!added)
        return -1.0;
    const auto back = removeNodes(added->contour, only(nodeCount(added->contour), {added->node}));
    return back ? apart(*back, contour) : INFINITY;
}

} // namespace

class NodesReview : public QObject {
    Q_OBJECT

private slots:
    // The task: "adding and removing a node gives the same shape within 0.001 mm".

    void thereAndBack() {
        std::mt19937 random(11);
        std::uniform_real_distribution<double> place(0, 20);
        std::uniform_real_distribution<double> at(0.02, 0.98);
        const auto point = [&] { return Vec2{place(random), place(random)}; };
        for (int i = 0; i < 300; ++i) {
            const Vec2 a = point(), b = point(), c = point(), d = point();
            const double off = afterThereAndBack(single(a, b, c, d), 0, at(random));
            QVERIFY2(off < tol::kCurve, qPrintable(QString::number(off)));
        }
        // All control points in one line, a cusp, and an arc of 340 degrees.
        QVERIFY(afterThereAndBack(single({0, 0}, {5, 0}, {15, 0}, {20, 0}), 0, 0.3) < tol::kCurve);
        QVERIFY(afterThereAndBack(single({0, 0}, {20, 10}, {0, 10}, {20, 0}), 0, 0.5) <
                tol::kCurve);
        const double sweep = 340.0 * pi / 180.0;
        const Contour most =
            *ContourBuilder({5, 0})
                 .arcTo({5 * std::cos(sweep), 5 * std::sin(sweep)}, std::tan(sweep / 4))
                 .open();
        QVERIFY(afterThereAndBack(most, 0, 0.7) < tol::kCurve);
    }

    void thereAndBackLargeOrNearlyACusp() {
        std::mt19937 random(23);
        std::uniform_real_distribution<double> place(-1000, 1000);
        std::uniform_real_distribution<double> little(-0.05, 0.05);
        const auto point = [&] { return Vec2{1e5 + place(random), 1e5 + place(random)}; };
        for (int i = 0; i < 100; ++i) {
            const Contour large = single(point(), point(), point(), point());
            const auto added = *addNode(large, {0, 0.5 + 8 * little(random)});
            const Contour back = *removeNodes(added.contour, only(3, {1}));
            // The same curve has the same control points.
            QVERIFY(far(back.segments()[0].control1(), large.segments()[0].control1()) < 1e-3);
            QVERIFY(far(back.segments()[0].control2(), large.segments()[0].control2()) < 1e-3);
            const Contour sharp =
                single({0, 0}, {20 + little(random), 10}, {0, 10 + little(random)}, {20, 0});
            const double off = afterThereAndBack(sharp, 0, 0.5 + little(random) / 10);
            QVERIFY2(off < tol::kCurve, qPrintable(QString::number(off)));
        }
    }

    // A curve with one handle at its node, as node.set-type corner makes them, and as many
    // drawing programs do.
    void thereAndBackWithoutAHandle() {
        for (const double t : {0.1, 0.3, 0.5, 0.8})
            for (const Contour& contour : {single({0, 0}, {0, 0}, {10, 10}, {20, 0}),
                                           single({0, 0}, {5, 10}, {20, 0}, {20, 0})}) {
                const double off = afterThereAndBack(contour, 0, t);
                QVERIFY2(off >= 0.0 && off < tol::kCurve,
                         qPrintable(QStringLiteral("%1 mm off at t = %2").arg(off).arg(t)));
            }
    }

    // A closed contour of one curve, which has one node.
    void thereAndBackOnALoop() {
        const Contour loop = single({0, 0}, {10, 0}, {0, 10}, {0, 0}, true);
        const double off = afterThereAndBack(loop, 0, 0.5);
        QVERIFY2(off >= 0.0 && off < tol::kCurve, "the loop is gone");
    }

    void movesByTheDistance() {
        std::mt19937 random(3);
        std::uniform_real_distribution<double> place(-50, 50);
        const auto point = [&] { return Vec2{place(random), place(random)}; };
        for (int run = 0; run < 300; ++run) {
            ContourBuilder build(point());
            const int count = 2 + run % 5;
            for (int i = 0; i < count; ++i) {
                const Vec2 to = point(), b = point(), c = point();
                if ((run + i) % 3 == 0)
                    build.lineTo(to);
                else if ((run + i) % 3 == 1)
                    build.arcTo(to, place(random) / 25.0);
                else
                    build.cubicTo(b, c, to);
            }
            const Contour contour = run % 2 ? *build.open() : *build.close();
            const std::size_t nodes = nodeCount(contour);
            QCOMPARE(nodes, contour.segments().size() + (contour.closed() ? 0u : 1u));
            Chosen chosen(nodes, false);
            for (std::size_t i = 0; i < nodes; ++i)
                chosen[i] = random() % 2;
            if (run % 7 == 0)
                chosen.assign(nodes, true);
            const Vec2 by = point();
            const Contour moved = *moveNodes(contour, chosen, by);
            QCOMPARE(moved.segments().size(), contour.segments().size());
            const auto expect = [&](std::size_t node, Vec2 p) {
                return chosen[node % nodes] ? Vec2{p.x + by.x, p.y + by.y} : p;
            };
            for (std::size_t i = 0; i < moved.segments().size(); ++i) {
                const Segment& was = contour.segments()[i];
                const Segment& is = moved.segments()[i];
                QCOMPARE(is.kind(), was.kind());
                QVERIFY(far(is.start(), expect(i, was.start())) < 1e-12);
                QVERIFY(far(is.end(), expect(i + 1, was.end())) < 1e-12);
                if (is.kind() == Kind::Arc)
                    QCOMPARE(is.bulge(), was.bulge());
                if (is.kind() == Kind::Cubic) {
                    QVERIFY(far(is.control1(), expect(i, was.control1())) < 1e-12);
                    QVERIFY(far(is.control2(), expect(i + 1, was.control2())) < 1e-12);
                }
            }
            const Contour back = *moveNodes(moved, chosen, {-by.x, -by.y});
            for (std::size_t i = 0; i < back.segments().size(); ++i)
                QVERIFY(far(back.segments()[i].end(), contour.segments()[i].end()) < 1e-12);
        }
    }

    // "Next to a line or an arc, the handle goes to the nearest place that keeps the direction",
    // and "a smooth node stays smooth".
    void handleDraggedBack() {
        const Contour contour =
            *ContourBuilder({0, 0}).lineTo({10, 0}).cubicTo({13, 0}, {20, 5}, {20, 10}).open();
        QCOMPARE(nodesOf(contour)[1].type, T::Smooth);
        // Ahead of the node it slides along the line's direction.
        const Contour ahead = *moveHandle(contour, 1, NodeSide::Out, {15, 7}, false);
        QCOMPARE(*nodesOf(ahead)[1].out, (Vec2{15, 0}));
        const Contour back = *moveHandle(contour, 1, NodeSide::Out, {5, 1}, false);
        QCOMPARE(nodesOf(back)[1].type, T::Smooth);
    }

    // The middle, 23.75, is in line with the ends but not between them.
    void noArcThroughAMiddleBeyondTheEnds() {
        const Contour contour = single({0, 0}, {30, 0}, {30, 0}, {10, 0});
        const KindOutcome made = setSegmentKind(contour, {true}, Kind::Arc);
        QCOMPARE(made.notArcs, std::vector<std::size_t>{0});
        QCOMPARE(*made.contour, contour);
    }

    // As moveNodes, removeNodes and setSegmentKind do it.
    void noClosedContourOfTwoLines() {
        const Contour lens = *ContourBuilder({0, 0})
                                  .cubicTo({0, 5}, {10, 5}, {10, 0})
                                  .cubicTo({10, -5}, {0, -5}, {0, 0})
                                  .close();
        const Contour flat = setNodeType(lens, {true, true}, T::Corner).contour;
        QCOMPARE(flat, *ContourBuilder({0, 0}).lineTo({10, 0}).open());
    }

    // A right angle with a line of no length in it. Neither node goes on straight.
    void cornerWithALineOfNoLength() {
        const Contour contour =
            *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 0}).lineTo({10, 10}).open();
        const std::vector<Node> nodes = nodesOf(contour);
        QVERIFY(nodes[1].type == T::Corner || nodes[2].type == T::Corner);
    }

    // ---- Second review: the repairs

    // A curve without a handle at an end goes there towards its other handle. Cutting it further on
    // changes nothing about that, wherever the curve is.
    void cutWithoutAHandle() {
        const Contour contour = *ContourBuilder({12.3, 4.7})
                                     .lineTo({15.3, 8.7})
                                     .cubicTo({15.3, 8.7}, {21.3, 16.7}, {33.1, 8.7})
                                     .open();
        QCOMPARE(nodesOf(contour)[1].type, T::Smooth);
        int corners = 0;
        int off = 0;
        double most = 0.0;
        for (int i = 1; i < 100; ++i) {
            const auto added = *addNode(contour, {1, i / 100.0});
            corners += nodesOf(added.contour)[1].type == T::Corner;
            const double d = apart(*removeNodes(added.contour, only(4, {2})), contour);
            off += d > tol::kCurve;
            most = std::max(most, d);
        }
        QVERIFY2(corners == 0 && off == 0,
                 qPrintable(QStringLiteral("of 99 cuts %1 make the node before a corner, and "
                                           "%2 do not go back, by up to %3 mm")
                                .arg(corners)
                                .arg(off)
                                .arg(most)));
    }

    // Any curve without a handle at one end or both, open or closed, cut up to three times.
    void withoutHandlesAnywhere() {
        std::mt19937 random(31);
        std::uniform_real_distribution<double> place(0, 20);
        std::uniform_real_distribution<double> at(0.03, 0.97);
        const auto point = [&] { return Vec2{place(random), place(random)}; };
        int wrong = 0;
        double most = 0.0;
        for (int i = 0; i < 240; ++i) {
            const Vec2 a = point(), d = i % 8 < 4 ? point() : a;
            const Vec2 b = i % 4 == 0 || i % 8 == 2 ? a : point();
            const Vec2 c = i % 4 == 1 || i % 8 == 2 ? d : point();
            const Contour contour = single(a, b, c, d, i % 8 >= 4);
            Contour cut = contour;
            Chosen chosen(nodeCount(contour), false);
            for (int k = 0; k <= i % 3; ++k) {
                const auto added = *addNode(cut, {0, at(random)});
                cut = added.contour;
                chosen.insert(chosen.begin() + 1, true);
            }
            const auto back = removeNodes(cut, chosen);
            QVERIFY(back);
            const double off = apart(*back, contour);
            wrong += off > tol::kCurve;
            most = std::max(most, off);
        }
        QVERIFY2(
            wrong == 0,
            qPrintable(QStringLiteral("%1 of 240 are off, by up to %2 mm").arg(wrong).arg(most)));
    }

    // The documentation: degenerate if the curve would become a point.
    void aLoopIsNotPutOnItsNode() {
        const Contour loop = single({5, 0}, {5, 17}, {5, -17}, {5, 0}, true);
        QCOMPARE(nodesOf(loop)[0].type, T::Symmetric);
        const auto moved = moveHandle(loop, 0, NodeSide::Out, {5, 0}, false);
        QVERIFY2(!moved, "a contour smaller than 0.00001 mm");
    }

    // Beside a line of no length there is no direction to be smooth in: the node becomes smooth, or
    // it is left as it was and listed.
    void smoothBesideALineOfNoLength() {
        const Contour contour = *ContourBuilder({0, 0})
                                     .cubicTo({0, 5}, {7, 5}, {10, 0})
                                     .lineTo({10, 0})
                                     .lineTo({20, 0})
                                     .open();
        QCOMPARE(nodesOf(contour)[1].type, T::Corner);
        const TypeOutcome made = setNodeType(contour, only(4, {1}), T::Smooth);
        const bool isLeft = made.contour == contour && made.fixed.size() == 1;
        QVERIFY2(isLeft || nodesOf(made.contour)[1].type == T::Smooth,
                 qPrintable(QStringLiteral("still a corner, %1 listed, the curve's handle at %2,%3")
                                .arg(made.fixed.size())
                                .arg(made.contour.segments()[0].control2().x)
                                .arg(made.contour.segments()[0].control2().y)));
    }

    // One segment in place of a random run leaves and arrives as the run did.
    void aRunKeepsItsDirections() {
        std::mt19937 random(32);
        std::uniform_real_distribution<double> place(-50, 50);
        const auto point = [&] { return Vec2{place(random), place(random)}; };
        for (int run = 0; run < 1500; ++run) {
            const Vec2 start = point();
            ContourBuilder build(start);
            const int count = 2 + run % 4;
            Vec2 at = start;
            for (int i = 0; i < count; ++i) {
                const Vec2 to = point(), b = point(), c = point();
                switch (random() % 6) {
                case 0:
                    build.lineTo(to);
                    break;
                case 1:
                    build.arcTo(to, place(random) / 25.0);
                    break;
                case 2:
                    build.cubicTo(at, c, to);
                    break;
                case 3:
                    build.cubicTo(b, to, to);
                    break;
                case 4:
                    build.cubicTo(at, to, to);
                    break;
                default:
                    build.cubicTo(b, c, to);
                }
                at = to;
            }
            const Contour contour = run % 3 ? *build.open() : *build.close();
            Chosen chosen(nodeCount(contour), true);
            chosen.front() = false;
            if (!contour.closed())
                chosen.back() = false;
            const auto one = removeNodes(contour, chosen);
            const bool isLines = std::ranges::all_of(
                contour.segments(), [](const Segment& s) { return s.kind() == Kind::Line; });
            if (isLines)
                continue;
            QVERIFY(one);
            QCOMPARE(one->segments().size(), 1u);
            QCOMPARE(one->start(), contour.start());
            QCOMPARE(one->end(), contour.end());
            QVERIFY(far(one->segments()[0].startDirection(),
                        contour.segments().front().startDirection()) < 2 * tol::kSmooth);
            QVERIFY(far(one->segments()[0].endDirection(),
                        contour.segments().back().endDirection()) < 2 * tol::kSmooth);
        }
    }

    // Wherever its handles are put, a smooth node stays smooth, also far from the origin, and the
    // node after it is cut and put together again.
    void smoothWhereverTheHandleGoes() {
        std::mt19937 random(33);
        std::uniform_real_distribution<double> place(-50, 50);
        for (const double origin : {0.0, 2500.0, 1e5})
            for (int run = 0; run < 300; ++run) {
                const auto point = [&] {
                    return Vec2{origin + place(random), origin + place(random)};
                };
                ContourBuilder build(point());
                const Vec2 node = point();
                if (run % 3 == 0)
                    build.lineTo(node);
                else if (run % 3 == 1)
                    build.arcTo(node, place(random) / 40);
                else
                    build.cubicTo(point(), point(), node);
                const Contour rough = *build.cubicTo(point(), point(), point()).open();
                const Contour contour =
                    setNodeType(rough, only(3, {1}), run % 2 ? T::Smooth : T::Symmetric).contour;
                const T type = nodesOf(contour)[1].type;
                if (type == T::Corner)
                    continue; // symmetric beside an arc
                const Vec2 where = nodesOf(contour)[1].at;
                const Vec2 to = run % 5 == 0   ? where
                                : run % 5 == 1 ? Vec2{where.x + 1e-7, where.y - 1e-7}
                                               : point();
                const NodeSide side = run % 3 == 2 && run % 4 < 2 ? NodeSide::In : NodeSide::Out;
                const Contour moved = *moveHandle(contour, 1, side, to, false);
                // Two handles of a smooth node can be equally long by chance.
                const T now = nodesOf(moved)[1].type;
                QVERIFY2(now == T::Symmetric || (now == T::Smooth && type == T::Smooth),
                         qPrintable(QStringLiteral("%1 at %2").arg(run).arg(origin)));
                const auto added = *addNode(moved, {1, 0.3});
                QVERIFY(nodesOf(added.contour)[1].type != T::Corner);
                const Contour back = *removeNodes(added.contour, only(4, {2}));
                QVERIFY(nodesOf(back)[1].type != T::Corner);
                QVERIFY(far(back.segments()[1].control1(), moved.segments()[1].control1()) < 1e-3);
            }
    }

    // ---- Third review: what else puts a handle at its node somewhere else

    // A path that is moved as a whole keeps its shape, so its nodes keep their types.
    void movedWithoutAHandle() {
        const Contour contour = *ContourBuilder({12.3, 4.7})
                                     .lineTo({15.3, 8.7})
                                     .cubicTo({15.3, 8.7}, {21.3, 16.7}, {33.1, 8.7})
                                     .open();
        QCOMPARE(nodesOf(contour)[1].type, T::Smooth);
        int corners = 0;
        int off = 0;
        double most = 0.0;
        for (int i = 1; i < 100; ++i) {
            const Contour moved = *moveNodes(contour, {true, true, true}, {0.1 * i, 0.3 * i});
            corners += nodesOf(moved)[1].type == T::Corner;
            // One node alone: the curve goes on leaving it towards its other handle.
            const Contour one = *moveNodes(contour, only(3, {1}), {0.1 * i, 0.3 * i});
            const Segment& s = one.segments()[1];
            const Vec2 way = s.control2() - s.start();
            const double turned = far(s.startDirection(), way / length(way));
            off += turned > tol::kSmooth;
            most = std::max(most, turned);
        }
        QVERIFY2(corners == 0 && off == 0,
                 qPrintable(QStringLiteral("of 99 moves %1 make the smooth node a corner; of 99 of "
                                           "one node %2 turn the curve there, by up to %3")
                                .arg(corners)
                                .arg(off)
                                .arg(most)));
    }

    // -0.204 + 0.454 is rounded so that the distance moved, added again, gives another last digit.
    void movedToAnUnevenPlace() {
        const Contour contour = *ContourBuilder({-10.204, 0})
                                     .lineTo({-0.204, 0})
                                     .cubicTo({-0.204, 0}, {10, 0}, {20, 10})
                                     .open();
        QCOMPARE(nodesOf(contour)[1].type, T::Smooth);
        const Contour moved = *moveNodes(contour, {true, true, true}, {0.454, 0});
        QCOMPARE(nodesOf(moved)[1].type, T::Smooth);
        QCOMPARE(moved.segments()[1].control1(), moved.segments()[1].start());
    }

    // The handle is of the curve; the line beside its node has nothing to do with it.
    void handleBesideALineOfNoLength() {
        for (const double size : {0.0, 3e-6}) {
            const Contour contour = *ContourBuilder({0, 0})
                                         .cubicTo({0, 5}, {7, 5}, {10, 0})
                                         .lineTo({10 + size, 0})
                                         .lineTo({20, 0})
                                         .open();
            const auto moved = moveHandle(contour, 1, NodeSide::In, {8, 6}, true);
            QVERIFY2(moved, qPrintable(QStringLiteral("refused beside %1 mm").arg(size)));
            QCOMPARE(moved->segments()[0].control2(), (Vec2{8, 6}));
        }
    }

    // The same at a smooth node: the line only gives the direction there, it is not changed.
    void handleBesideAShortLineAtASmoothNode() {
        for (const double size : {1e-7, 3e-6, 3.9e-6, 4.1e-6, 1e-5}) {
            const Contour contour = *ContourBuilder({0, 0})
                                         .cubicTo({0, 5}, {7, 0}, {10, 0})
                                         .lineTo({10 + size, 0})
                                         .lineTo({20, 3})
                                         .open();
            QCOMPARE(nodesOf(contour)[1].type, T::Smooth);
            const auto moved = moveHandle(contour, 1, NodeSide::In, {8, 6}, false);
            QVERIFY2(moved, qPrintable(QStringLiteral("refused beside %1 mm").arg(size)));
            QVERIFY(far(moved->segments()[0].control2(), {8, 0}) < tol::kSamePoint);
            QCOMPARE(moved->segments()[1].end(), contour.segments()[1].end());
        }
    }

    // What is small but not a point is still taken.
    void smallLoops() {
        for (const double size : {1e-5, 1e-4, 1e-3, 1.0}) {
            const Contour loop = single({5, 0}, {5, 17}, {5, -17}, {5, 0}, true);
            for (const NodeSide side : {NodeSide::In, NodeSide::Out}) {
                const auto moved = moveHandle(loop, 0, side, {5 + size, 0}, false);
                QVERIFY(moved);
                QCOMPARE(nodesOf(*moved)[0].type, T::Symmetric);
            }
            // Only one handle goes to the node, the other stays long.
            QVERIFY(moveHandle(loop, 0, NodeSide::Out, {5, 0}, true));
            const Contour open = single({0, 0}, {0, size}, {size, size}, {size, 0}, false);
            QVERIFY(moveHandle(open, 0, NodeSide::Out, {0, 0}, true));
        }
    }

    // Cutting a curve differs from the plain formula only where two control points are equal.
    void cutsAreOtherwiseTheSame() {
        std::mt19937 random(34);
        std::uniform_real_distribution<double> place(-1000, 1000);
        std::uniform_real_distribution<double> at(0.001, 0.999);
        const auto point = [&] { return Vec2{place(random), place(random)}; };
        for (int i = 0; i < 5000; ++i) {
            const double t = i % 5 ? at(random) : 0.5;
            const auto mix = [t](Vec2 a, Vec2 b) { return a * (1.0 - t) + b * t; };
            const Vec2 a = point(), d = point();
            const Vec2 b = i % 4 == 1 ? a : point();
            const Vec2 c = i % 4 == 2 ? d : i % 4 == 3 ? b : point();
            const auto [first, second] = Segment::cubic(a, b, c, d).split(t);
            const Vec2 ab = mix(a, b), bc = mix(b, c), cd = mix(c, d);
            const std::vector<std::pair<Vec2, Vec2>> pairs{{first.control1(), ab},
                                                           {first.control2(), mix(ab, bc)},
                                                           {second.control1(), mix(bc, cd)},
                                                           {second.control2(), cd}};
            for (const auto& [is, plain] : pairs) {
                QVERIFY(far(is, plain) < 1e-12);
                if (i % 4 == 0 || t == 0.5)
                    QCOMPARE(is, plain);
            }
            QCOMPARE(first.end(), second.start());
        }
    }

    void typesKeepTheRest() {
        // Nodes stay where they are, and the types of the nodes that were not chosen too.
        std::mt19937 random(8);
        std::uniform_real_distribution<double> place(-50, 50);
        const auto point = [&] { return Vec2{place(random), place(random)}; };
        for (int run = 0; run < 300; ++run) {
            ContourBuilder build(point());
            for (int i = 0; i < 6; ++i) {
                const Vec2 to = point(), b = point(), c = point();
                if (random() % 3 == 0)
                    build.lineTo(to);
                else if (random() % 3 == 0)
                    build.arcTo(to, place(random) / 40.0);
                else
                    build.cubicTo(b, c, to);
            }
            const Contour now = run % 2 ? *build.open() : *build.close();
            const std::size_t count = nodeCount(now);
            for (const T type : {T::Symmetric, T::Smooth}) {
                const TypeOutcome all = setNodeType(now, Chosen(count, true), type);
                const std::vector<Node> nodes = nodesOf(all.contour);
                for (std::size_t i = 0; i < count; ++i)
                    if (std::ranges::count(all.ends, i) + std::ranges::count(all.fixed, i) == 0)
                        QVERIFY(nodes[i].type == T::Symmetric || nodes[i].type == type);
            }
            const Contour smooth = setNodeType(now, Chosen(count, true), T::Smooth).contour;
            const std::size_t chosen = random() % count;
            const T type = std::array{T::Corner, T::Smooth, T::Symmetric}[random() % 3];
            const Contour made = setNodeType(smooth, only(count, {chosen}), type).contour;
            const std::vector<Node> before = nodesOf(smooth);
            const std::vector<Node> after = nodesOf(made);
            QCOMPARE(after.size(), before.size());
            for (std::size_t i = 0; i < count; ++i) {
                QCOMPARE(after[i].at, before[i].at);
                if (i != chosen && before[i].type != T::Symmetric)
                    QCOMPARE(after[i].type, before[i].type);
            }
        }
    }

    void curvesForArcs() {
        for (const double r : {1.0, 500.0, 5e4, 1e6})
            for (const double sweep : {0.3, 1.5, 3.0, 6.0}) {
                const Contour arc =
                    *ContourBuilder({r, 0})
                         .arcTo({r * std::cos(sweep), r * std::sin(sweep)}, std::tan(sweep / 4))
                         .open();
                const Contour made = *setSegmentKind(arc, {true}, Kind::Cubic).contour;
                QCOMPARE(made.start(), arc.start());
                QCOMPARE(made.end(), arc.end());
                for (const Vec2 p : pointsOf(made, 50))
                    QVERIFY(std::abs(std::hypot(p.x, p.y) - r) < tol::kCurve);
            }
    }
};

HOBEL_TEST_MAIN(NodesReview)
#include "review_nodes.moc"
