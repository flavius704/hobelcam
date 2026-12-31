// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/nodes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;
using Kind = Segment::Kind;
using T = NodeType;

namespace {

constexpr double kSlack = 1e-9; // sums of a few terms of size 10, exact to rounding

const double kQuarter = std::tan(pi / 8.0); // bulge of a quarter circle

Contour square() { // 10 by 10, counter-clockwise
    return *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).lineTo({0, 10}).close();
}

// A line, a quarter circle that goes on in its direction, and a cubic that turns off.
Contour mixed() {
    return *ContourBuilder({0, 0})
                .lineTo({10, 0})
                .arcTo({15, 5}, kQuarter)
                .cubicTo({18, 5}, {20, 8}, {20, 12})
                .open();
}

// Two cubics that meet in (10, 0) with handles of 3 and 6 in one line.
Contour wave() {
    return *ContourBuilder({0, 0})
                .cubicTo({0, 4}, {7, 0}, {10, 0})
                .cubicTo({16, 0}, {20, 5}, {20, 10})
                .open();
}

Chosen only(const Contour& contour, std::initializer_list<std::size_t> nodes) {
    Chosen chosen(nodeCount(contour), false);
    for (const std::size_t node : nodes)
        chosen[node] = true;
    return chosen;
}

Chosen segmentsOf(const Contour& contour, std::initializer_list<std::size_t> segments) {
    Chosen chosen(contour.segments().size(), false);
    for (const std::size_t segment : segments)
        chosen[segment] = true;
    return chosen;
}

std::vector<T> typesOf(const Contour& contour) {
    std::vector<T> types;
    for (const Node& node : nodesOf(contour))
        types.push_back(node.type);
    return types;
}

bool isNear(Vec2 p, Vec2 q, double slack = kSlack) {
    return distance(p, q) <= slack;
}

// The greatest distance of either from the other, at points close enough for these sizes.
double apart(const Contour& a, const Contour& b) {
    double worst = 0.0;
    for (const auto& [from, to] : {std::pair(&a, &b), std::pair(&b, &a)})
        for (const Segment& s : from->segments())
            for (int k = 0; k <= 50; ++k) {
                const Vec2 p = s.pointAt(k / 50.0);
                const ContourPlace near = nearestPlace(*to, p);
                worst = std::max(worst, distance(p, to->segments()[near.segment].pointAt(near.t)));
            }
    return worst;
}

} // namespace

class NodesTest : public QObject {
    Q_OBJECT

private slots:
    void lists() {
        const std::vector<Node> nodes = nodesOf(mixed());
        QCOMPARE(nodes.size(), 4u);
        QCOMPARE(typesOf(mixed()), (std::vector<T>{T::End, T::Smooth, T::Corner, T::End}));
        QCOMPARE(nodes[0].at, (Vec2{0, 0}));
        QCOMPARE(nodes[3].at, (Vec2{20, 12}));
        QVERIFY(!nodes[1].in && !nodes[1].out && !nodes[2].in && !nodes[3].out);
        QCOMPARE(*nodes[2].out, (Vec2{18, 5}));
        QCOMPARE(*nodes[3].in, (Vec2{20, 8}));

        QCOMPARE(typesOf(square()), std::vector<T>(4, T::Corner));
        QCOMPARE(typesOf(wave()), (std::vector<T>{T::End, T::Smooth, T::End}));
        const Contour even = *ContourBuilder({0, 0})
                                  .cubicTo({0, 4}, {7, 0}, {10, 0})
                                  .cubicTo({13, 0}, {20, 5}, {20, 10})
                                  .open();
        QCOMPARE(typesOf(even), (std::vector<T>{T::End, T::Symmetric, T::End}));
        // A handle at its node says nothing about lengths.
        const Contour bare = *ContourBuilder({0, 0})
                                  .cubicTo({0, 4}, {10, 0}, {10, 0})
                                  .cubicTo({10, 0}, {16, -4}, {20, -4})
                                  .open();
        QCOMPARE(nodesOf(bare)[1].type, T::Corner);
        const Contour drawnIn = *ContourBuilder({0, 0})
                                     .cubicTo({0, 4}, {10, 0}, {10, 0})
                                     .cubicTo({10, 0}, {20, -4}, {20, -9})
                                     .open();
        QCOMPARE(nodesOf(drawnIn)[1].type, T::Smooth);

        // A closed contour of one segment meets itself.
        const Contour loop =
            *Contour::fromSegments({Segment::cubic({0, 0}, {10, 0}, {-10, 0}, {0, 0})}, true);
        QCOMPARE(typesOf(loop), std::vector<T>{T::Symmetric});
        QCOMPARE(*nodesOf(loop)[0].in, (Vec2{-10, 0}));
        QCOMPARE(*nodesOf(loop)[0].out, (Vec2{10, 0}));
    }

    void typesAllowForRounding() {
        const auto turned = [](double angle, double reach) {
            return *ContourBuilder({0, 0})
                        .cubicTo({0, 4}, {7, 0}, {10, 0})
                        .cubicTo(Vec2{10, 0} + rotated({reach, 0}, angle), {20, 5}, {20, 10})
                        .open();
        };
        QCOMPARE(nodesOf(turned(0.9 * tol::kSmooth, 3)).at(1).type, T::Symmetric);
        QCOMPARE(nodesOf(turned(-1.1 * tol::kSmooth, 3)).at(1).type, T::Corner);
        QCOMPARE(nodesOf(turned(0, 3 * (1 + 0.9 * tol::kSmooth))).at(1).type, T::Symmetric);
        QCOMPARE(nodesOf(turned(0, 3 * (1 + 1.1 * tol::kSmooth))).at(1).type, T::Smooth);
    }

    void movesNodes() {
        const Contour moved = *moveNodes(square(), only(square(), {0}), {-2, -3});
        QCOMPARE(
            moved,
            *ContourBuilder({-2, -3}).lineTo({10, 0}).lineTo({10, 10}).lineTo({0, 10}).close());

        // The arc keeps its angle, and only the handle of the moved node goes with it.
        const Contour bent = *moveNodes(mixed(), only(mixed(), {2}), {1, 1});
        QCOMPARE(bent, *ContourBuilder({0, 0})
                            .lineTo({10, 0})
                            .arcTo({16, 6}, kQuarter)
                            .cubicTo({19, 6}, {20, 8}, {20, 12})
                            .open());
        QCOMPARE(*moveNodes(bent, only(bent, {2}), {-1, -1}), mixed());

        // All of them: the whole contour.
        const Contour all = *moveNodes(mixed(), only(mixed(), {0, 1, 2, 3}), {5, 0});
        QCOMPARE(all, mixed().transformed(Transform::translation({5, 0})));
    }

    void movingOntoTheNext() {
        // The first side goes, and what is left is a triangle.
        const Contour triangle = *moveNodes(square(), only(square(), {1}), {-10, 0});
        QCOMPARE(triangle, *ContourBuilder({0, 0}).lineTo({10, 10}).lineTo({0, 10}).close());
        // Not quite there: the ends are joined exactly.
        const Contour near = *moveNodes(square(), only(square(), {1}), {-10 + 5e-7, 0});
        QCOMPARE(near.segments().size(), 3u);
        QCOMPARE(near.start(), near.end());
        // The same between two that stay.
        const Contour inner = *moveNodes(square(), only(square(), {2}), {0, -10 + 5e-7});
        QCOMPARE(inner, *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({0, 10}).close());

        // Two sides there and back are one line, and one onto its other end is nothing.
        const Contour line = *moveNodes(triangle, only(triangle, {1}), {-10, 0});
        QCOMPARE(line, *ContourBuilder({0, 0}).lineTo({0, 10}).open());
        QVERIFY(!moveNodes(line, only(line, {1}), {0, -10}));
        QVERIFY(moveNodes(line, only(line, {0, 1}), {0, -10}));

        // A curve that comes back to its start is a loop, unless its handles are there too.
        const Contour curve = *ContourBuilder({0, 0}).cubicTo({5, 5}, {10, 5}, {10, 0}).open();
        QCOMPARE(moveNodes(curve, only(curve, {1}), {-10, 0})->segments().size(), 1u);
        const Contour flat = *ContourBuilder({0, 0}).cubicTo({0, 0}, {10, 0}, {10, 0}).open();
        QVERIFY(!moveNodes(flat, only(flat, {1}), {-10, 0}));

        // A segment that was tiny before stays if it is not touched.
        const Contour tiny =
            *ContourBuilder({0, 0}).lineTo({1e-7, 0}).lineTo({5, 0}).lineTo({9, 0}).open();
        QCOMPARE(moveNodes(tiny, only(tiny, {3}), {1, 0})->segments().size(), 3u);
        QCOMPARE(moveNodes(tiny, only(tiny, {0, 1}), {1, 0})->segments().size(), 3u);
    }

    void movesHandles() {
        // Smooth: the other turns and keeps its length of 6.
        const Contour turned = *moveHandle(wave(), 1, NodeSide::In, {10, 5}, false);
        QVERIFY(isNear(*nodesOf(turned)[1].in, {10, 5}));
        QVERIFY(isNear(*nodesOf(turned)[1].out, {10, -6}));
        QCOMPARE(nodesOf(turned)[1].type, T::Smooth);
        QCOMPARE(turned.segments()[0].control1(), (Vec2{0, 4}));
        QCOMPARE(turned.segments()[1].control2(), (Vec2{20, 5}));
        // Alone it makes a corner.
        const Contour corner = *moveHandle(wave(), 1, NodeSide::Out, {10, 5}, true);
        QCOMPARE(*nodesOf(corner)[1].in, (Vec2{7, 0}));
        QCOMPARE(nodesOf(corner)[1].type, T::Corner);
        // Which then stays one.
        QCOMPARE(*nodesOf(*moveHandle(corner, 1, NodeSide::Out, {12, 5}, false))[1].in,
                 (Vec2{7, 0}));
        // To its node: the direction stays, and the handle just off the node.
        const Contour drawn = *moveHandle(wave(), 1, NodeSide::Out, {10, 0}, false);
        QCOMPARE(*nodesOf(drawn)[1].in, (Vec2{7, 0}));
        QVERIFY(distance(*nodesOf(drawn)[1].out, {10, 0}) < 3 * tol::kSamePoint);
        QCOMPARE(nodesOf(drawn)[1].type, T::Smooth);

        // Symmetric: the same length as well.
        const Contour even = setNodeType(wave(), only(wave(), {1}), T::Symmetric).contour;
        const Contour pulled = *moveHandle(even, 1, NodeSide::Out, {11, 2}, false);
        QVERIFY(isNear(*nodesOf(pulled)[1].in, {9, -2}));
        const Contour shut = *moveHandle(even, 1, NodeSide::In, {10, 0}, false);
        QCOMPARE(nodesOf(shut)[1].type, T::Symmetric);
        QVERIFY(distance(*nodesOf(shut)[1].out, {10, 0}) < 3 * tol::kSamePoint);

        // The two handles of a loop are on one segment.
        const Contour loop =
            *Contour::fromSegments({Segment::cubic({0, 0}, {10, 0}, {-10, 0}, {0, 0})}, true);
        const Contour looped = *moveHandle(loop, 0, NodeSide::Out, {0, 4}, false);
        QCOMPARE(looped.segments()[0], Segment::cubic({0, 0}, {0, 4}, {0, -4}, {0, 0}));
    }

    void handlesBesideLinesAndArcs() {
        const Contour contour = *ContourBuilder({0, 0})
                                     .lineTo({10, 0})
                                     .cubicTo({13, 0}, {20, 5}, {20, 10})
                                     .arcTo({15, 15}, kQuarter)
                                     .open();
        QCOMPARE(typesOf(contour), (std::vector<T>{T::End, T::Smooth, T::Smooth, T::End}));
        const auto out = [&](Vec2 to) {
            return *nodesOf(*moveHandle(contour, 1, NodeSide::Out, to, false))[1].out;
        };
        QVERIFY(isNear(out({15, 4}), {15, 0}));
        // No further back than the node, and not onto it.
        QVERIFY(distance(out({4, 4}), {10, 0}) < 3 * tol::kSamePoint);
        QVERIFY(out({4, 4}).x > 10 + tol::kSamePoint);
        const Contour in = *moveHandle(contour, 2, NodeSide::In, {17, 3}, false);
        QVERIFY(isNear(*nodesOf(in)[2].in, {20, 3}));
        QCOMPARE(*nodesOf(*moveHandle(contour, 2, NodeSide::In, {17, 3}, true))[2].in,
                 (Vec2{17, 3}));

        // There is none on a line, an arc, or outside an open contour.
        QVERIFY(!moveHandle(contour, 1, NodeSide::In, {1, 1}, false));
        QVERIFY(!moveHandle(contour, 2, NodeSide::Out, {1, 1}, true));
        QVERIFY(!moveHandle(wave(), 0, NodeSide::In, {1, 1}, false));
        QVERIFY(!moveHandle(wave(), 2, NodeSide::Out, {1, 1}, false));
        QVERIFY(moveHandle(wave(), 0, NodeSide::Out, {1, 1}, false));
    }

    void makesCorners() {
        const TypeOutcome one = setNodeType(wave(), only(wave(), {0, 1}), T::Corner);
        QCOMPARE(one.ends, std::vector<std::size_t>{0});
        QVERIFY(one.fixed.empty());
        QCOMPARE(one.contour, *ContourBuilder({0, 0})
                                   .cubicTo({0, 4}, {10, 0}, {10, 0})
                                   .cubicTo({10, 0}, {20, 5}, {20, 10})
                                   .open());

        // A curve between two corners is a line.
        const Contour round =
            setNodeType(square(), only(square(), {0, 1, 2, 3}), T::Smooth).contour;
        const TypeOutcome back = setNodeType(round, only(round, {0, 1, 2, 3}), T::Corner);
        QCOMPARE(back.contour, square());

        // Corners stay as they are, with their handles.
        const Contour corner = *moveHandle(wave(), 1, NodeSide::Out, {10, 5}, true);
        QCOMPARE(setNodeType(corner, only(corner, {1}), T::Corner).contour, corner);
        // From a line straight into an arc nothing can be drawn in.
        const TypeOutcome fixed = setNodeType(mixed(), only(mixed(), {1, 2}), T::Corner);
        QCOMPARE(fixed.fixed, std::vector<std::size_t>{1});
        QCOMPARE(fixed.contour, mixed());
        // Nor would a loop be anything without its handles.
        const Contour loop =
            *Contour::fromSegments({Segment::cubic({0, 0}, {10, 0}, {-10, 0}, {0, 0})}, true);
        QCOMPARE(setNodeType(loop, only(loop, {0}), T::Corner).fixed, std::vector<std::size_t>{0});
    }

    void makesSmooth() {
        // Between two lines both become curves. The far ends keep their direction.
        const Contour one = setNodeType(square(), only(square(), {1}), T::Smooth).contour;
        const double part = 10.0 / 3.0 / std::sqrt(2.0);
        QCOMPARE(one.segments().size(), 4u);
        QCOMPARE(one.segments()[0].kind(), Kind::Cubic);
        QVERIFY(isNear(one.segments()[0].control1(), {10.0 / 3.0, 0}));
        QVERIFY(isNear(one.segments()[0].control2(), {10 - part, -part}));
        QVERIFY(isNear(one.segments()[1].control1(), {10 + part, part}));
        QVERIFY(isNear(one.segments()[1].control2(), {10, 20.0 / 3.0}));
        QCOMPARE(one.segments()[2], square().segments()[2]);
        QCOMPARE(typesOf(one), (std::vector<T>{T::Corner, T::Symmetric, T::Corner, T::Corner}));

        // All at once gives the same all round, whichever comes first.
        const Contour all = setNodeType(square(), only(square(), {0, 1, 2, 3}), T::Smooth).contour;
        QCOMPARE(typesOf(all), std::vector<T>(4, T::Symmetric));
        for (const Segment& s : all.segments())
            QVERIFY(std::abs(s.length() - all.segments()[0].length()) < kSlack);

        // Between two curves both turn half way and keep their lengths of 3 and 5.
        const Contour corner = *moveHandle(wave(), 1, NodeSide::Out, {10, 5}, true);
        const Node node = nodesOf(setNodeType(corner, only(corner, {1}), T::Smooth).contour)[1];
        QCOMPARE(node.type, T::Smooth);
        QVERIFY(isNear(*node.in, Vec2{10, 0} - Vec2{3, 3} / std::sqrt(2.0)));
        QVERIFY(isNear(*node.out, Vec2{10, 0} + Vec2{5, 5} / std::sqrt(2.0)));
        // Smooth ones stay as they are.
        QCOMPARE(setNodeType(wave(), only(wave(), {1}), T::Smooth).contour, wave());
        const Contour even = setNodeType(wave(), only(wave(), {1}), T::Symmetric).contour;
        QCOMPARE(setNodeType(even, only(even, {1}), T::Smooth).contour, even);
        // Exactly, also where the handles are not quite in one line.
        const Contour off = *ContourBuilder({0, 0})
                                 .cubicTo({0, 4}, {7, 0}, {10, 0})
                                 .cubicTo({13, 1.5 * tol::kSmooth}, {20, 5}, {20, 10})
                                 .open();
        QCOMPARE(nodesOf(off)[1].type, T::Symmetric);
        QCOMPARE(setNodeType(off, only(off, {1}), T::Smooth).contour, off);
    }

    void smoothBesideLinesAndArcs() {
        // The curve turns to the arc, which arrives going up.
        const Contour contour = setNodeType(mixed(), only(mixed(), {2}), T::Smooth).contour;
        QCOMPARE(contour.segments()[1], mixed().segments()[1]);
        QVERIFY(isNear(contour.segments()[2].control1(), {15, 8}));

        // The curve turns to the line, on either side.
        const Contour line = *ContourBuilder({0, 0})
                                  .cubicTo({0, 3}, {8, 5}, {10, 5})
                                  .lineTo({10, 0})
                                  .cubicTo({12, 0}, {20, 5}, {20, 10})
                                  .open();
        const Contour both = setNodeType(line, only(line, {1, 2}), T::Smooth).contour;
        QCOMPARE(both.segments()[1], line.segments()[1]);
        QVERIFY(isNear(both.segments()[0].control2(), {10, 7}));
        QVERIFY(isNear(both.segments()[2].control1(), {10, -2}));

        // A line that becomes a curve at its other end is free here as well.
        const Contour chain = *ContourBuilder({0, 0})
                                   .cubicTo({0, 3}, {7, 0}, {10, 0})
                                   .lineTo({10, 9})
                                   .lineTo({20, 9})
                                   .open();
        for (const Contour& c :
             {setNodeType(chain, only(chain, {1, 2}), T::Smooth).contour,
              setNodeType(chain.reversed(), only(chain, {1, 2}), T::Smooth).contour.reversed()}) {
            const Node node = nodesOf(c)[1];
            QVERIFY(isNear(*node.in, Vec2{10, 0} - Vec2{3, 3} / std::sqrt(2.0)));
            QVERIFY(isNear(*node.out, Vec2{10, 0} + Vec2{3, 3} / std::sqrt(2.0)));
        }

        // Between a line and an arc the line gives way, and between two arcs nothing can.
        const Contour arcs =
            *ContourBuilder({0, 0}).lineTo({10, 0}).arcTo({5, 5}, kQuarter).arcTo({0, 5}, 1).open();
        const TypeOutcome outcome = setNodeType(arcs, only(arcs, {1, 2}), T::Smooth);
        QCOMPARE(outcome.fixed, std::vector<std::size_t>{2});
        QCOMPARE(outcome.contour.segments()[0].kind(), Kind::Cubic);
        QCOMPARE(nodesOf(outcome.contour)[1].type, T::Smooth);
        QCOMPARE(outcome.contour.segments()[1], arcs.segments()[1]);
    }

    void makesSymmetric() {
        const Node node = nodesOf(setNodeType(wave(), only(wave(), {1}), T::Symmetric).contour)[1];
        QVERIFY(isNear(*node.in, {5.5, 0}));
        QVERIFY(isNear(*node.out, {14.5, 0}));
        // Lines become curves even where they go straight on.
        const Contour straight = *ContourBuilder({0, 0}).lineTo({6, 0}).lineTo({18, 0}).open();
        const Contour made = setNodeType(straight, only(straight, {1}), T::Symmetric).contour;
        QCOMPARE(nodesOf(made)[1].type, T::Symmetric);
        QVERIFY(isNear(*nodesOf(made)[1].in, {3, 0}));
        QVERIFY(isNear(*nodesOf(made)[1].out, {9, 0}));
        // An arc cannot have a handle.
        QCOMPARE(setNodeType(mixed(), only(mixed(), {1, 2}), T::Symmetric).fixed,
                 (std::vector<std::size_t>{1, 2}));
    }

    void smoothWhereItTurnsBack() {
        // In (10, 0) it goes straight back. It then goes on upwards, as the path does.
        const Contour spike = *ContourBuilder({0, 0})
                                   .cubicTo({0, 4}, {7, 0}, {10, 0})
                                   .cubicTo({4, 0}, {0, 5}, {0, 10})
                                   .open();
        const Node node = nodesOf(setNodeType(spike, only(spike, {1}), T::Smooth).contour)[1];
        QVERIFY(isNear(*node.in, {10, -3}));
        QVERIFY(isNear(*node.out, {10, 6}));
        // Or downwards.
        const Contour below = spike.transformed(Transform::scaling(1, -1));
        const Node other = nodesOf(setNodeType(below, only(below, {1}), T::Smooth).contour)[1];
        QVERIFY(isNear(*other.in, {10, 3}));
        QVERIFY(isNear(*other.out, {10, -6}));
        // A handle that was at its node gets a third of the length of its curve.
        const Contour bare = *ContourBuilder({0, 0})
                                  .cubicTo({0, 0}, {10, 0}, {10, 0})
                                  .cubicTo({10, 3}, {16, 9}, {20, 9})
                                  .open();
        const Node made = nodesOf(setNodeType(bare, only(bare, {1}), T::Smooth).contour)[1];
        QVERIFY(isNear(*made.in, Vec2{10, 0} - Vec2{1, 1} * (10.0 / 3.0 / std::sqrt(2.0)), 1e-6));
    }

    void addsNodes() {
        const AddedNode added = *addNode(mixed(), {1, 0.25});
        QCOMPARE(added.node, 2u);
        QCOMPARE(nodeCount(added.contour), 5u);
        QCOMPARE(nodesOf(added.contour)[2].at, mixed().segments()[1].pointAt(0.25));
        QVERIFY(apart(added.contour, mixed()) < kSlack);
        // On the last side of a closed one it becomes the last node.
        const AddedNode last = *addNode(square(), {3, 0.5});
        QCOMPARE(last.node, 4u);
        QCOMPARE(nodesOf(last.contour)[4].at, (Vec2{0, 5}));

        for (const ContourPlace place :
             {ContourPlace{0, 0}, ContourPlace{0, 1}, ContourPlace{4, 0.5}, ContourPlace{0, 5e-8},
              ContourPlace{0, 1 - 5e-8}, ContourPlace{0, std::nan("")}})
            QVERIFY(!addNode(square(), place));
    }

    void removesWhatWasAdded() {
        const Contour loops = *ContourBuilder({0, 0})
                                   .cubicTo({30, 10}, {-20, 10}, {10, 0})
                                   .cubicTo({14, -4}, {25, 3}, {20, 10})
                                   .open();
        for (const Contour& contour : {mixed(), wave(), square(), loops})
            for (std::size_t s = 0; s < contour.segments().size(); ++s)
                for (const double t : {0.1, 0.4, 0.8}) {
                    const AddedNode one = *addNode(contour, {s, t});
                    const AddedNode two = *addNode(one.contour, {one.node, 0.3});
                    for (const Contour& back :
                         {*removeNodes(one.contour, only(one.contour, {one.node})),
                          *removeNodes(two.contour, only(two.contour, {one.node, two.node}))}) {
                        QCOMPARE(nodeCount(back), nodeCount(contour));
                        QCOMPARE(back.segments()[s].kind(), contour.segments()[s].kind());
                        QVERIFY(apart(back, contour) < tol::kCurve);
                    }
                }
    }

    void removesNodes() {
        QCOMPARE(*removeNodes(square(), only(square(), {1})),
                 *ContourBuilder({0, 0}).lineTo({10, 10}).lineTo({0, 10}).close());
        // The first one: it starts at the next.
        QCOMPARE(*removeNodes(square(), only(square(), {0})),
                 *ContourBuilder({10, 0}).lineTo({10, 10}).lineTo({0, 10}).close());
        QCOMPARE(*removeNodes(square(), only(square(), {0, 3})),
                 *ContourBuilder({10, 0}).lineTo({10, 10}).open());
        QVERIFY(!removeNodes(square(), only(square(), {0, 1, 3})));
        QVERIFY(!removeNodes(square(), only(square(), {0, 1, 2, 3})));
        QCOMPARE(*removeNodes(square(), only(square(), {})), square());

        // An open one ends at the next.
        QCOMPARE(*removeNodes(mixed(), only(mixed(), {0, 3})),
                 *ContourBuilder({10, 0}).arcTo({15, 5}, kQuarter).open());
        QVERIFY(!removeNodes(mixed(), only(mixed(), {0, 1, 2})));

        // Between nodes at one place lines are nothing.
        const Contour detour = *ContourBuilder({0, 0})
                                    .lineTo({10, 0})
                                    .lineTo({10, 5})
                                    .lineTo({10, 0})
                                    .lineTo({20, 0})
                                    .open();
        QCOMPARE(*removeNodes(detour, only(detour, {2})),
                 *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({20, 0}).open());

        // One that was tiny before stays, but nothing can be closed with it alone.
        ContourBuilder tiny({0, 0});
        tiny.lineTo({1e-7, 0}).lineTo({5, 0});
        const Contour ring = *ContourBuilder(tiny).close();
        QCOMPARE(ring.segments().size(), 3u);
        QVERIFY(!removeNodes(ring, only(ring, {2})));
        const Contour open = *tiny.lineTo({9, 0}).open();
        QCOMPARE(removeNodes(open, only(open, {2}))->segments().size(), 2u);
    }

    void removesSegments() {
        const auto without = [](const Contour& contour, std::initializer_list<std::size_t> which) {
            return removeSegments(contour, segmentsOf(contour, which));
        };
        using All = std::vector<Contour>;
        QCOMPARE(without(square(), {}), All{square()});
        // It opens and starts behind the gap.
        QCOMPARE(
            without(square(), {1}),
            All{*ContourBuilder({10, 10}).lineTo({0, 10}).lineTo({0, 0}).lineTo({10, 0}).open()});
        // At the start node, before it and after it.
        QCOMPARE(
            without(square(), {0}),
            All{*ContourBuilder({10, 0}).lineTo({10, 10}).lineTo({0, 10}).lineTo({0, 0}).open()});
        QCOMPARE(
            without(square(), {3}),
            All{*ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).lineTo({0, 10}).open()});
        QCOMPARE(without(square(), {0, 3}),
                 All{*ContourBuilder({10, 0}).lineTo({10, 10}).lineTo({0, 10}).open()});
        QCOMPARE(without(square(), {0, 2}), (All{*ContourBuilder({10, 0}).lineTo({10, 10}).open(),
                                                 *ContourBuilder({0, 10}).lineTo({0, 0}).open()}));
        QCOMPARE(without(square(), {0, 1, 2, 3}), All{});

        // An open one keeps its start.
        const Contour line = *ContourBuilder({0, 0}).lineTo({10, 0}).open();
        const Contour arc = *ContourBuilder({10, 0}).arcTo({15, 5}, kQuarter).open();
        const Contour curve = *ContourBuilder({15, 5}).cubicTo({18, 5}, {20, 8}, {20, 12}).open();
        QCOMPARE(without(mixed(), {1}), (All{line, curve}));
        QCOMPARE(without(mixed(), {0, 2}), All{arc});
        QCOMPARE(without(mixed(), {0, 1}), All{curve});
        QCOMPARE(without(mixed(), {1, 2}), All{line});
        QCOMPARE(without(mixed(), {0, 1, 2}), All{});

        // One segment can be a whole contour.
        const Contour loop = *ContourBuilder({0, 0}).cubicTo({9, 0}, {0, 9}, {0, 0}).close();
        QCOMPARE(loop.segments().size(), 1u);
        QCOMPARE(without(loop, {0}), All{});
    }

    // Any of them, on any contour: the others stay to the last bit and in their order.
    void removesAnySegments() {
        for (const Contour& contour : {square(), mixed(), wave()})
            for (std::size_t which = 0; which < (1u << contour.segments().size()); ++which) {
                Chosen chosen;
                std::vector<Segment> left;
                for (std::size_t i = 0; i < contour.segments().size(); ++i) {
                    chosen.push_back((which >> i & 1u) != 0);
                    if (!chosen.back())
                        left.push_back(contour.segments()[i]);
                }
                std::vector<Segment> got;
                for (const Contour& piece : removeSegments(contour, chosen)) {
                    QCOMPARE(piece.closed(), contour.closed() && which == 0);
                    std::ranges::copy(piece.segments(), std::back_inserter(got));
                }
                QVERIFY(std::ranges::is_permutation(got, left));
            }
    }

    void removesBetweenArcs() {
        // Three quarters of a circle in three pieces.
        const Contour arcs = *ContourBuilder({5, 0})
                                  .arcTo({0, 5}, kQuarter)
                                  .arcTo({-5, 0}, kQuarter)
                                  .arcTo({0, -5}, kQuarter)
                                  .open();
        const Contour one = *removeNodes(arcs, only(arcs, {1, 2}));
        QCOMPARE(one.segments().size(), 1u);
        QCOMPARE(one.segments()[0].kind(), Kind::Arc);
        QVERIFY(std::abs(one.segments()[0].bulge() - std::tan(3.0 * pi / 8.0)) < kSlack);
        // No arc has both ends at one node, but a curve can.
        const Contour circle = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1).arcTo({5, 0}, 1).close();
        const Contour loop = *removeNodes(circle, only(circle, {1}));
        QVERIFY(loop.closed());
        QCOMPARE(loop.segments().size(), 1u);
        QVERIFY(isNear(loop.segments()[0].startDirection(), {0, 1}));
        QVERIFY(isNear(loop.segments()[0].endDirection(), {0, 1}));
        QVERIFY(!removeNodes(circle, only(circle, {0, 1})));
        QVERIFY(!removeNodes(loop, {true}));

        // More than once around is no arc, least of all one that runs the other way.
        const auto on = [](double degrees) { return rotated({5, 0}, degrees * pi / 180.0); };
        const double most = std::tan(185.0 / 4.0 * pi / 180.0);
        const Contour wound =
            *ContourBuilder(on(0)).arcTo(on(185), most).arcTo(on(10), most).open();
        const Segment unwound = removeNodes(wound, only(wound, {1}))->segments()[0];
        QCOMPARE(unwound.kind(), Kind::Cubic);
        QVERIFY(isNear(unwound.startDirection(), {0, 1}));

        // Not of one circle, or the other way round: a curve with the same ends and directions.
        for (const double bulge : {0.2, -kQuarter}) {
            const Contour two =
                *ContourBuilder({5, 0}).arcTo({0, 5}, kQuarter).arcTo({-5, 0}, bulge).open();
            const Segment cubic = removeNodes(two, only(two, {1}))->segments()[0];
            QCOMPARE(cubic.kind(), Kind::Cubic);
            QVERIFY(isNear(cubic.startDirection(), two.segments()[0].startDirection()));
            QVERIFY(isNear(cubic.endDirection(), two.segments()[1].endDirection()));
        }
    }

    void oneCurveForAnArc() {
        // The best cubic for a quarter circle is off by less than 3e-4 of the radius. Made of
        // small cubics it is no arc any more, so that it has to be fitted.
        std::vector<Segment> pieces;
        Segment rest = Segment::arc({10, 0}, {0, 10}, kQuarter);
        for (int i = 0; i < 9; ++i) {
            const auto [first, second] = rest.split(1.0 / (10 - i));
            pieces.push_back(first.asCubics().front());
            rest = second;
        }
        pieces.push_back(rest.asCubics().front());
        const Contour contour = *Contour::fromSegments(pieces, false);
        const Contour one = *removeNodes(contour, only(contour, {1, 2, 3, 4, 5, 6, 7, 8, 9}));
        QCOMPARE(one.segments().size(), 1u);
        QVERIFY(apart(one, contour) < 3e-3);
    }

    void oneCurveWhereOneStops() {
        // The last piece has its handle at its start, so there the speeds say nothing.
        std::vector<Segment> pieces;
        // Each place is worked out once: the compiler and the library can differ in the last digit.
        std::vector<Vec2> on;
        for (int i = 0; i <= 10; ++i)
            on.push_back(rotated({10, 0}, i * pi / 20.0));
        for (std::size_t i = 0; i < 9; ++i)
            pieces.push_back(Segment::line(on[i], on[i + 1]));
        pieces.push_back(Segment::cubic(on[9], on[9], on[10], on[10]));
        const Contour contour = *Contour::fromSegments(pieces, false);
        const Contour one = *removeNodes(contour, only(contour, {1, 2, 3, 4, 5, 6, 7, 8, 9}));
        QCOMPARE(one.segments().size(), 1u);
        // Its ends run along the outer lines, 4.5 degrees off the circle, so it comes no nearer
        // than 0.08. With handles of a third of the length it would be 0.38.
        QVERIFY(apart(one, contour) < 0.1);
    }

    void setsKinds() {
        // Lines from arcs and curves.
        QCOMPARE(*setSegmentKind(mixed(), segmentsOf(mixed(), {1, 2}), Kind::Line).contour,
                 *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({15, 5}).lineTo({20, 12}).open());
        // Curves with the same shape. The line keeps its speed.
        const KindOutcome curves =
            setSegmentKind(mixed(), segmentsOf(mixed(), {0, 1, 2}), Kind::Cubic);
        QVERIFY(curves.notArcs.empty());
        QVERIFY(apart(*curves.contour, mixed()) < tol::kCurve);
        for (const Segment& s : curves.contour->segments())
            QCOMPARE(s.kind(), Kind::Cubic);
        QVERIFY(isNear(curves.contour->segments()[0].pointAt(0.25), {2.5, 0}));
        // A large arc needs several.
        const Contour large = *ContourBuilder({1000, 0}).arcTo({0, 1000}, kQuarter).open();
        const Contour several = *setSegmentKind(large, {true}, Kind::Cubic).contour;
        QVERIFY(several.segments().size() > 1);
        QVERIFY(apart(several, large) < tol::kCurve);

        // An arc through the middle: here a half circle.
        const Contour bow =
            *ContourBuilder({0, 0}).cubicTo({0, 20.0 / 3.0}, {10, 20.0 / 3.0}, {10, 0}).open();
        const Contour arc = *setSegmentKind(bow, {true}, Kind::Arc).contour;
        QCOMPARE(arc.segments()[0].kind(), Kind::Arc);
        QVERIFY(std::abs(arc.segments()[0].bulge() + 1.0) < kSlack);
        QCOMPARE(*setSegmentKind(arc, {true}, Kind::Arc).contour, arc);
    }

    void kindsThatAreNot() {
        const Contour loop =
            *Contour::fromSegments({Segment::cubic({0, 0}, {10, 0}, {0, 10}, {0, 0})}, true);
        QCOMPARE(setSegmentKind(loop, {true}, Kind::Arc).notArcs, std::vector<std::size_t>{0});
        QVERIFY(!setSegmentKind(loop, {true}, Kind::Line).contour);
        const KindOutcome line = setSegmentKind(square(), segmentsOf(square(), {2}), Kind::Arc);
        QCOMPARE(line.notArcs, std::vector<std::size_t>{2});
        QCOMPARE(*line.contour, square());

        // Of a loop between two lines nothing is left.
        const Contour bend = *ContourBuilder({0, 0})
                                  .lineTo({10, 0})
                                  .cubicTo({20, 0}, {10, 10}, {10, 0})
                                  .lineTo({10, -10})
                                  .open();
        QCOMPARE(*setSegmentKind(bend, segmentsOf(bend, {1}), Kind::Line).contour,
                 *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, -10}).open());
        // A circle made of lines runs there and back.
        const Contour circle = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1).arcTo({5, 0}, 1).close();
        QCOMPARE(*setSegmentKind(circle, {true, true}, Kind::Line).contour,
                 *ContourBuilder({5, 0}).lineTo({-5, 0}).open());
    }

    void bendsLinesAndArcs() {
        // Outwards from the lower side, whose left is inside: a half circle to the left.
        const Contour bow = *bendSegment(square(), 0, 0.5, {5, -5}, false);
        QCOMPARE(bow.segments()[0].kind(), Kind::Arc);
        QVERIFY(std::abs(bow.segments()[0].bulge() - 1.0) < kSlack);
        for (std::size_t i = 1; i < 4; ++i)
            QCOMPARE(bow.segments()[i], square().segments()[i]);
        // The place it was taken at does not matter, only the point it has to go through.
        std::mt19937 random(6);
        std::uniform_real_distribution<double> place(-20, 20);
        for (int i = 0; i < 200; ++i) {
            const Vec2 to{place(random), place(random)};
            const Contour bent = *bendSegment(mixed(), std::size_t(i % 2), i / 200.0, to, i % 3);
            const Segment& s = bent.segments()[std::size_t(i % 2)];
            QCOMPARE(s.start(), mixed().segments()[std::size_t(i % 2)].start());
            QCOMPARE(s.end(), mixed().segments()[std::size_t(i % 2)].end());
            QVERIFY(isNear(s.pointAt(nearestParameter(s, to)), to, 1e-7));
        }
        QCOMPARE(*bendSegment(bow, 0, 0.2, {3, 0}, false), square());
        // From there beyond an end, nothing leads back, and at an end there is no telling how.
        QVERIFY(!bendSegment(square(), 0, 0.5, {12, 0}, false));
        QVERIFY(!bendSegment(square(), 0, 0.5, {10, 0}, false));
        QVERIFY(!bendSegment(square(), 0, 0.5, {0, 0}, false));
    }

    void bendsCurves() {
        for (const double t : {0.1, 0.3, 0.5, 0.9}) {
            const Contour alone = *bendSegment(wave(), 0, t, {5, 7}, true);
            const Segment& s = alone.segments()[0];
            QVERIFY(isNear(s.pointAt(t), {5, 7}));
            QCOMPARE(s.start(), (Vec2{0, 0}));
            QCOMPARE(s.end(), (Vec2{10, 0}));
            QCOMPARE(alone.segments()[1], wave().segments()[1]);
            // The handle that is nearer moves more.
            const double first = distance(s.control1(), wave().segments()[0].control1());
            const double second = distance(s.control2(), wave().segments()[0].control2());
            QVERIFY(t == 0.5 ? std::abs(first - second) < kSlack : (first > second) == (t < 0.5));

            // The curve beyond the smooth node goes along, with a handle as long as before.
            const Contour both = *bendSegment(wave(), 0, t, {5, 7}, false);
            QVERIFY(isNear(both.segments()[0].pointAt(t), {5, 7}));
            QCOMPARE(typesOf(both)[1], T::Smooth);
            QVERIFY(std::abs(distance(both.segments()[1].control1(), {10, 0}) - 6.0) < kSlack);
            QCOMPARE(both.segments()[1].control2(), wave().segments()[1].control2());
        }
        // Close to an end the handles would have to go very far for a small step.
        const Segment before = wave().segments()[0];
        for (const double t : {0.0, 0.01, 0.99, 1.0}) {
            const Vec2 to = before.pointAt(t) + Vec2{0, 2};
            const Segment s = bendSegment(wave(), 0, t, to, true)->segments()[0];
            QVERIFY(distance(s.control1(), before.control1()) < 10.0);
            QVERIFY(distance(s.control2(), before.control2()) < 10.0);
            QVERIFY(distance(s.pointAt(t), to) <= 2.0);
        }
        // The handle after an arc keeps to the arc's direction.
        const Contour goesOn = *ContourBuilder({0, 0})
                                    .arcTo({5, 5}, kQuarter)
                                    .cubicTo({5, 8}, {10, 8}, {10, 5})
                                    .open();
        const Contour kept = *bendSegment(goesOn, 1, 0.5, {7, 12}, false);
        QCOMPARE(typesOf(kept)[1], T::Smooth);
        QCOMPARE(kept.segments()[0], goesOn.segments()[0]);
        // One curve that is a whole contour: both handles are of one node.
        const Contour loop =
            *Contour::fromSegments({Segment::cubic({0, 0}, {10, 0}, {0, 10}, {0, 0})}, true);
        QVERIFY(
            isNear(bendSegment(loop, 0, 0.5, {9, 9}, true)->segments()[0].pointAt(0.5), {9, 9}));
    }

    void startsElsewhere() {
        const Contour moved = *startAt(square(), 3);
        QCOMPARE(moved,
                 *ContourBuilder({0, 10}).lineTo({0, 0}).lineTo({10, 0}).lineTo({10, 10}).close());
        QCOMPARE(*startAt(moved, 1), square());
        QCOMPARE(*startAt(square(), 0), square());
        QVERIFY(!startAt(square(), 4));
        QVERIFY(!startAt(mixed(), 1));
    }

    void anySequence() {
        // Whatever is done one after another, a contour comes out or nothing.
        std::mt19937 random(5);
        const auto pick = [&](std::size_t count) {
            return std::uniform_int_distribution<std::size_t>(0, count - 1)(random);
        };
        std::uniform_real_distribution<double> place(-20, 20);
        for (int run = 0; run < 400; ++run) {
            std::optional<Contour> now = run % 2 ? square() : mixed();
            for (int step = 0; step < 12 && now; ++step) {
                const std::size_t node = pick(nodeCount(*now));
                Chosen some = only(*now, {node, pick(nodeCount(*now))});
                switch (pick(8)) {
                case 0:
                    now = moveNodes(*now, some, {place(random), place(random)});
                    break;
                case 1:
                    now = moveHandle(*now, node, pick(2) ? NodeSide::In : NodeSide::Out,
                                     {place(random), place(random)}, pick(2) == 1)
                              .value_or(*now);
                    break;
                case 2: {
                    const T type = std::array{T::Corner, T::Smooth, T::Symmetric}[pick(3)];
                    const TypeOutcome outcome = setNodeType(*now, some, type);
                    const std::vector<T> types = typesOf(outcome.contour);
                    for (std::size_t i = 0; i < some.size(); ++i)
                        if (some[i] && std::ranges::count(outcome.ends, i) == 0 &&
                            std::ranges::count(outcome.fixed, i) == 0 && type != T::Corner)
                            QVERIFY(types[i] == type ||
                                    (type == T::Smooth && types[i] == T::Symmetric));
                    now = outcome.contour;
                    break;
                }
                case 3:
                    if (const auto added = addNode(*now, {pick(now->segments().size()), 0.3}))
                        now = added->contour;
                    break;
                case 4:
                    now = removeNodes(*now, some);
                    break;
                case 5: {
                    Chosen segments(now->segments().size(), false);
                    segments[pick(segments.size())] = true;
                    now = setSegmentKind(*now, segments,
                                         std::array{Kind::Line, Kind::Arc, Kind::Cubic}[pick(3)])
                              .contour;
                    break;
                }
                case 6:
                    now = bendSegment(*now, pick(now->segments().size()),
                                      static_cast<double>(pick(11)) / 10.0,
                                      {place(random), place(random)}, pick(2) == 1)
                              .value_or(*now);
                    break;
                default:
                    now = startAt(*now, node).value_or(*now);
                }
                if (now) {
                    QVERIFY(now->segments().size() < 200);
                    QCOMPARE(*Contour::fromSegments(now->segments(), now->closed()), *now);
                }
            }
        }
    }
};

HOBEL_TEST_MAIN(NodesTest)
#include "tst_nodes.moc"
