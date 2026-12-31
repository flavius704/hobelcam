// SPDX-License-Identifier: EUPL-1.2
// What a person points at.
#include "geom/shapes.h"
#include "shell/scissors.h"
#include "shell/sheet_index.h"
#include "support/test_main.h"

#include <QElapsedTimer>
#include <QTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <vector>

using namespace hobel;
using namespace hobel::shell;
using Take = SheetIndex::Take;
using Ids = std::vector<doc::Id>;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

geom::Bounds frame(geom::Vec2 a, geom::Vec2 b) {
    geom::Bounds bounds;
    bounds.include(a);
    bounds.include(b);
    return bounds;
}

geom::Contour box(geom::Vec2 corner, double width, double height) {
    return *geom::ContourBuilder(corner)
                .lineTo({corner.x + width, corner.y})
                .lineTo({corner.x + width, corner.y + height})
                .lineTo({corner.x, corner.y + height})
                .close();
}

proto::DrawablePtr drawable(const char* id, std::vector<geom::Contour> contours) {
    auto made = std::make_shared<proto::Drawable>();
    made->id = str(id);
    made->contours = std::move(contours);
    return made;
}

proto::ViewLayer layer(const char* id, std::vector<proto::DrawablePtr> drawables) {
    proto::ViewLayer made;
    made.id = str(id);
    made.visible = true;
    made.locked = false;
    made.drawables = std::move(drawables);
    return made;
}

std::shared_ptr<proto::View> view(std::vector<proto::ViewLayer> layers) {
    auto made = std::make_shared<proto::View>();
    proto::ViewSheet sheet;
    sheet.id = str("s1");
    sheet.size = {200.0, 100.0};
    sheet.layers = std::move(layers);
    made->sheets = {sheet};
    return made;
}

using Kind = Snap::Kind;

std::optional<Snap> snapped(Kind kind, geom::Vec2 at) {
    return Snap{kind, at};
}

// The same to the last bits, as a crossing is computed.
bool isAt(const std::optional<Snap>& snap, Kind kind, geom::Vec2 at) {
    return snap && snap->kind == kind && geom::distance(snap->point, at) < 1e-9;
}

std::optional<doc::Id> id(const char* text) {
    return str(text);
}

} // namespace

class SheetIndexTest : public QObject {
    Q_OBJECT

private slots:
    void objectsWithTheirSize() {
        SheetIndex index;
        const auto shown =
            view({layer("l1", {drawable("a", {box({10, 10}, 20, 5)}),
                               drawable("b", {box({0, 0}, 1, 1), box({40, 50}, 2, 2)})}),
                  layer("l2", {drawable("c", {box({5, 5}, 5, 5)})})});
        index.show(shown, str("s1"));
        const auto found = index.objects({str("c"), str("b"), str("z")});
        QCOMPARE(found.size(), std::size_t(2));
        QCOMPARE(found[0].drawable, shown->sheets[0].layers[0].drawables[1]);
        QCOMPARE(found[0].bounds, frame({0, 0}, {42, 52}));
        QCOMPARE(found[1].drawable->id, str("c"));
        QVERIFY(index.objects({}).empty());
    }

    // Two lines on each other, one in pieces of its own, so that the distances to them differ in
    // the last digit. The one in front is the one that is seen, as the commands take it too.
    void theUpperOfTwoOnEachOther() {
        int lines = 0;
        int corners = 0;
        for (int i = 0; i < 40; ++i) {
            const double slope = 0.13 + 0.017 * i;
            const auto on = [&](double x) { return geom::Vec2{x, slope * x}; };
            const auto line = [&](double from, double to) {
                return *geom::ContourBuilder(on(from)).lineTo(on(to)).open();
            };
            // The corner of the upper one is a last digit to the right or the left.
            const double x = 50.1 + i;
            const double other = std::nextafter(x, i % 2 == 0 ? 0.0 : 1000.0);
            SheetIndex index;
            index.show(
                view({layer("l1", {drawable("a", {line(0, 30)}), drawable("b", {line(-3, 33.7)}),
                                   drawable("c", {box({x, 80}, 5, 5)}),
                                   drawable("d", {box({other, 80}, 5, 5)})})}),
                str("s1"));
            const auto outline = index.outlineAt(on(20.3) + geom::Vec2{0.1, 0}, 1);
            QVERIFY(outline);
            lines += outline->drawable->id == str("b") ? 0 : 1;
            for (const double beside : {-0.3, 0.3}) {
                const auto corner = index.cornerAt({x + beside, 80}, 1, 0.1);
                QVERIFY(corner);
                corners += corner->outline.drawable->id == str("d") ? 0 : 1;
            }
        }
        QCOMPARE(lines, 0);
        QCOMPARE(corners, 0);
    }

    // Whichever of three is nearer by less than counts, and in whichever order they were drawn.
    void theUpperOfThreeNearlyOnEachOther() {
        std::array<int, 3> order{0, 1, 2};
        do {
            std::vector<proto::DrawablePtr> all;
            for (std::size_t i = 0; i < 3; ++i)
                all.push_back(drawable(std::array{"a", "b", "c"}[i],
                                       {box({10.1 + 4e-7 * order[i], 10}, 5, 5)}));
            // One that is plainly farther, in front of them all.
            all.push_back(drawable("d", {box({10.101, 10}, 5, 5)}));
            SheetIndex index;
            index.show(view({layer("l1", all)}), str("s1"));
            for (const double reach : {0.6, 5.0}) {
                const auto line = index.outlineAt({9.6, 12}, reach);
                QVERIFY(line);
                QCOMPARE(line->drawable->id, str("c"));
                const auto corner = index.cornerAt({9.6, 10}, reach, 0.1);
                QVERIFY(corner);
                QCOMPARE(corner->outline.drawable->id, str("c"));
            }
            // From the other side the one that is farther is the nearest.
            QCOMPARE(index.outlineAt({10.6, 12}, 1)->drawable->id, str("d"));
            QCOMPARE(index.cornerAt({10.6, 10}, 1, 0.1)->outline.drawable->id, str("d"));
        } while (std::ranges::next_permutation(order).found);
    }

    void nothing() {
        SheetIndex index;
        QVERIFY(!index.at({0, 0}, 1) && index.all().empty());
        index.show(view({layer("l1", {drawable("v1", {box({0, 0}, 10, 10)})})}), str("s2"));
        QVERIFY(!index.at({0, 0}, 1) && index.all().empty());
        index.show(nullptr, str("s1"));
        QVERIFY(!index.at({0, 0}, 1) && index.in(frame({-9, -9}, {99, 99}), Take::Touched).empty());
    }

    void nearestWithinReach() {
        SheetIndex index;
        index.show(view({layer("l1", {drawable("v1", {box({10, 10}, 50, 30)}),
                                      drawable("v2", {box({20, 15}, 10, 10)})})}),
                   str("s1"));
        QCOMPARE(index.at({10, 20}, 1), id("v1"));
        QCOMPARE(index.at({9.1, 20}, 1), id("v1"));
        QVERIFY(!index.at({8.9, 20}, 1));
        // The corner, from outside of both sides.
        QVERIFY(index.at({9.4, 9.4}, 1) && !index.at({9.2, 9.2}, 1));
        QVERIFY(!index.at({40, 25}, 1)); // inside is not on it
        QCOMPARE(index.at({21, 20}, 20), id("v2"));
        QCOMPARE(index.at({12, 20}, 20), id("v1"));
        const IdSet first{str("v1")};
        QCOMPARE(index.at({21, 20}, 20, &first), id("v1"));
        QVERIFY(!index.at({21, 20}, 2, &first));
    }

    // ---- Snapping. Within reach of 2 mm each kind costs 0.2 mm more than the one before.

    void snapsToABox() {
        SheetIndex index;
        QVERIFY(!index.snap({0, 0}, 2));
        index.show(view({layer("l1", {drawable("v1", {box({20, 20}, 40, 30)})})}), str("s1"));
        QCOMPARE(index.snap({21, 21}, 2), snapped(Kind::End, {20, 20}));
        QCOMPARE(index.snap({61, 49}, 2), snapped(Kind::End, {60, 50}));
        QCOMPARE(index.snap({41, 19}, 2), snapped(Kind::Middle, {40, 20}));
        QCOMPARE(index.snap({20, 36}, 2), snapped(Kind::Middle, {20, 35}));
        QCOMPARE(index.snap({41, 36}, 2), snapped(Kind::Centre, {40, 35}));
        QVERIFY(isAt(index.snap({30, 21}, 2), Kind::Outline, {30, 20}));
        QVERIFY(!index.snap({30, 23}, 2) && !index.snap({30, 17}, 2));
        // The outline is nearer, but the corner is within reach.
        QCOMPARE(index.snap({21.9, 20}, 2), snapped(Kind::End, {20, 20}));
        QVERIFY(isAt(index.snap({22.1, 20.5}, 2), Kind::Outline, {22.1, 20}));
        // At just its reach.
        QCOMPARE(index.snap({18, 20}, 2), snapped(Kind::End, {20, 20}));
        QVERIFY(!index.snap({17.99, 20}, 2));
    }

    void snapsToTheSheet() {
        SheetIndex index;
        index.show(view({}), str("s1"));
        QCOMPARE(index.snap({1, -1}, 2), snapped(Kind::End, {0, 0}));
        QCOMPARE(index.snap({199, 1}, 2), snapped(Kind::End, {200, 0}));
        QCOMPARE(index.snap({201, 101}, 2), snapped(Kind::End, {200, 100}));
        QCOMPARE(index.snap({0, 99}, 2), snapped(Kind::End, {0, 100}));
        QCOMPARE(index.snap({100, 101}, 2), snapped(Kind::Middle, {100, 100}));
        QCOMPARE(index.snap({101, 50}, 2), snapped(Kind::Centre, {100, 50}));
        QVERIFY(isAt(index.snap({201, 30}, 2), Kind::Outline, {200, 30}));
        QVERIFY(!index.snap({150, 30}, 2));
        index.show(view({}), str("s2"));
        QVERIFY(!index.snap({0, 0}, 2));
    }

    void snapsToCrossings() {
        const auto line = [](geom::Vec2 a, geom::Vec2 b) {
            return std::vector{*geom::ContourBuilder(a).lineTo(b).open()};
        };
        SheetIndex index;
        index.show(view({layer("l1", {drawable("v1", line({10, 10}, {50, 50})),
                                      drawable("v2", line({10, 40}, {60, 40}))})}),
                   str("s1"));
        QVERIFY(isAt(index.snap({41, 41}, 2), Kind::Crossing, {40, 40}));
        QVERIFY(isAt(index.grip({41, 41}, 2, {str("v1"), str("v2")}), Kind::Crossing, {40, 40}));
        // One alone crosses nothing.
        const IdSet second{str("v2")};
        QVERIFY(isAt(index.snap({41, 41}, 2, &second), Kind::Outline, {41, 41}));
        QVERIFY(!index.grip({41, 41}, 2, second));
        QCOMPARE(index.snap({35, 40.5}, 2), snapped(Kind::Middle, {35, 40}));
    }

    // What wins when two are within reach: the nearer, and the better if they are about as near.
    void theBetterOfTwo() {
        const auto line = [](geom::Vec2 a, geom::Vec2 b) {
            return std::vector{*geom::ContourBuilder(a).lineTo(b).open()};
        };
        SheetIndex index;
        // An end at (30, 50), and a middle at (32, 50).
        index.show(view({layer("l1", {drawable("v1", line({30, 50}, {30, 90})),
                                      drawable("v2", line({32, 40}, {32, 60}))})}),
                   str("s1"));
        // The middle costs 0.4 mm more.
        QCOMPARE(index.snap({31.1, 50}, 2), snapped(Kind::End, {30, 50}));
        QCOMPARE(index.snap({31.3, 50}, 2), snapped(Kind::Middle, {32, 50}));
    }

    void snapsToCurves() {
        const auto circle = *geom::ellipseOutline({50, 50}, 20, 20);
        // Its handles make it lopsided, so that its middle is not where t is a half.
        const auto curve =
            *geom::ContourBuilder({100, 20}).cubicTo({100, 60}, {110, 60}, {180, 20}).open();
        const auto quarter = *geom::arcPath({150, 80}, 10, 0, 90);
        const auto sliver = *geom::arcPath({30, 90}, 10, 0, 50);
        SheetIndex index;
        index.show(view({layer("l1", {drawable("v1", {circle}), drawable("v2", {curve}),
                                      drawable("v3", {quarter}), drawable("v4", {sliver})})}),
                   str("s1"));
        QVERIFY(isAt(index.snap({51, 50}, 2), Kind::Centre, {50, 50}));
        QVERIFY(isAt(index.snap({150, 81}, 2), Kind::Centre, {150, 80}));
        const double half = 10 * std::sqrt(0.5);
        QVERIFY(
            isAt(index.snap({150 + half, 80 + half}, 1), Kind::Middle, {150 + half, 80 + half}));
        QVERIFY(!index.snap({30, 90}, 2)); // too short to have one
        const geom::Vec2 there = curve.segments()[0].pointAt(0.5);
        const auto on = index.snap(there, 1);
        QVERIFY(on && on->kind == Kind::Outline);
        QCOMPARE(index.snap({101, 20}, 2), snapped(Kind::End, {100, 20}));
    }

    // Of an arc in several pieces, and of an outline made of many short ones.
    void centresOfPieces() {
        const auto arcs = [](geom::Vec2 centre, double each, int many) {
            const auto at = [&](int i) {
                const double angle = each * i * std::numbers::pi / 180.0;
                return centre + 10.0 * geom::Vec2{std::cos(angle), std::sin(angle)};
            };
            geom::ContourBuilder builder(at(0));
            for (int i = 1; i <= many; ++i)
                builder.arcTo(at(i), std::tan(each * std::numbers::pi / 720.0));
            return std::vector{*builder.open()};
        };
        SheetIndex index;
        index.show(view({layer("l1", {drawable("v1", arcs({50, 30}, 20, 4)),
                                      drawable("v2", arcs({150, 30}, 20, 2))})}),
                   str("s1"));
        QVERIFY(isAt(index.snap({50, 31}, 2), Kind::Centre, {50, 30}));
        QVERIFY(!index.snap({150, 31}, 2));
    }

    void snapsToLockedButNotHidden() {
        auto hidden = layer("l2", {drawable("v2", {box({20, 60}, 10, 10)})});
        hidden.visible = false;
        auto locked = layer("l3", {drawable("v3", {box({60, 60}, 10, 10)})});
        locked.locked = true;
        const auto first = layer("l1", {drawable("v1", {box({20, 20}, 10, 10)})});
        SheetIndex index;
        index.show(view({first, hidden, locked}), str("s1"));
        QCOMPARE(index.snap({60, 61}, 2), snapped(Kind::End, {60, 60}));
        QVERIFY(!index.snap({20, 60}, 2));
        const IdSet both{str("v1"), str("v3")};
        QVERIFY(!index.snap({60, 60}, 2, &both) && !index.snap({20, 20}, 2, &both));
        const IdSet one{str("v1")};
        QCOMPARE(index.snap({60, 60}, 2, &one), snapped(Kind::End, {60, 60}));
        // Unlocked it is the same one.
        locked.locked = false;
        index.show(view({first, hidden, locked}), str("s1"));
        QCOMPARE(index.snap({60, 61}, 2), snapped(Kind::End, {60, 60}));
        QCOMPARE(index.at({60, 61}, 2), id("v3"));
    }

    // What is only read may be locked. What is there to change goes first.
    void linesToWriteAlong() {
        auto hidden = layer("l2", {drawable("v2", {box({20, 60}, 10, 10)})});
        hidden.visible = false;
        const auto far = drawable("v3", {box({60, 60}, 10, 10), box({100, 60}, 10, 10)});
        auto locked = layer("l3", {far, drawable("v4", {box({20, 21}, 10, 10)})});
        locked.locked = true;
        const auto near = drawable("v1", {box({20, 20}, 10, 10)});
        SheetIndex index;
        index.show(view({layer("l1", {near}), hidden, locked}), str("s1"));
        using Outline = SheetIndex::Outline;
        QVERIFY(index.lineAt({25, 20.8}, 2) == std::optional(Outline{near, 0}));
        QVERIFY(index.lineAt({105, 61}, 2) == std::optional(Outline{far, 1}));
        QVERIFY(!index.outlineAt({105, 61}, 2));
        QVERIFY(!index.lineAt({25, 60}, 2) && !index.lineAt({150, 5}, 2));

        // The same one after a change, wherever its layer is now.
        const auto moved = drawable("v3", {box({0, 0}, 5, 5), box({9, 0}, 5, 5)});
        index.show(view({layer("l1", {near, moved})}), str("s1"));
        QVERIFY(index.now({far, 1}) == std::optional(Outline{moved, 1}));
        QVERIFY(index.now({near, 0}) == std::optional(Outline{near, 0}));
        index.show(view({layer("l1", {drawable("v3", {box({0, 0}, 5, 5)})})}), str("s1"));
        QVERIFY(!index.now({far, 1}) && !index.now({near, 0}));
    }

    // What is taken hold of: never a mere outline, and nothing of others or of the sheet.
    void grips() {
        SheetIndex index;
        index.show(view({layer("l1", {drawable("v1", {box({0, 0}, 40, 30)}),
                                      drawable("v2", {box({1, 1}, 10, 10)})})}),
                   str("s1"));
        const IdSet second{str("v2")};
        QCOMPARE(index.grip({0, 0}, 2, second), snapped(Kind::End, {1, 1}));
        QCOMPARE(index.grip({6, 6}, 2, second), snapped(Kind::Centre, {6, 6}));
        QCOMPARE(index.grip({6, 0}, 2, second), snapped(Kind::Middle, {6, 1}));
        QVERIFY(!index.grip({4, 1}, 1, second));
        QVERIFY(!index.grip({40, 30}, 2, second) && !index.grip({0, 0}, 2, {}));
    }

    // Two outlines on each other, where only the last bits decide which is nearer.
    void theOneInFront() {
        const auto under = drawable("v1", {box({10, 10}, 50, 30)});
        const auto over = drawable("v2", {box({10 + 1e-9, 10}, 50, 30)});
        SheetIndex index;
        for (const double x : {9.5, 10.0, 10.5}) {
            index.show(view({layer("l1", {under, over})}), str("s1"));
            QCOMPARE(index.at({x, 20}, 1), id("v2"));
            index.show(view({layer("l1", {over, under})}), str("s1"));
            QCOMPARE(index.at({x, 20}, 1), id("v1"));
            index.show(view({layer("l1", {over}), layer("l2", {under})}), str("s1"));
            QCOMPARE(index.at({x, 20}, 1), id("v1"));
        }
    }

    void leavesOutHiddenAndLocked() {
        auto hidden = layer("l2", {drawable("v2", {box({10, 10}, 5, 5)})});
        hidden.visible = false;
        auto locked = layer("l3", {drawable("v3", {box({10, 10}, 5, 5)})});
        locked.locked = true;
        const auto first = layer("l1", {drawable("v1", {box({10, 10}, 5, 5)})});
        const auto last = layer("l4", {drawable("v4", {box({50, 10}, 5, 5)})});
        SheetIndex index;
        index.show(view({first, hidden, locked, last}), str("s1"));
        QCOMPARE(index.at({10, 12}, 1), id("v1"));
        QCOMPARE(index.all(), (Ids{str("v1"), str("v4")}));
        QCOMPARE(index.in(frame({0, 0}, {99, 99}), Take::Touched), index.all());
        QCOMPARE(index.among({str("v4"), str("v3"), str("v2"), str("v9")}), Ids{str("v4")});
        // Shown again it is back.
        hidden.visible = true;
        index.show(view({first, hidden, locked, last}), str("s1"));
        QCOMPARE(index.at({10, 12}, 1), id("v2"));
    }

    void frames() {
        SheetIndex index;
        index.show(
            view({layer("l1", {drawable("v1", {box({10, 10}, 50, 30)}),
                               drawable("v2", {*geom::ellipseOutline({100, 50}, 20, 20)}),
                               drawable("v3", {box({150, 10}, 5, 5), box({170, 10}, 5, 5)})})}),
            str("s1"));
        const auto whole = [&](geom::Vec2 a, geom::Vec2 b) {
            return index.in(frame(a, b), Take::Whole);
        };
        const auto touched = [&](geom::Vec2 a, geom::Vec2 b) {
            return index.in(frame(a, b), Take::Touched);
        };
        QCOMPARE(whole({5, 5}, {65, 45}), Ids{str("v1")});
        QCOMPARE(whole({10, 10}, {60, 40}), Ids{str("v1")});
        QCOMPARE(whole({11, 5}, {65, 45}), Ids{});
        QCOMPARE(touched({11, 5}, {65, 45}), Ids{str("v1")});
        // Across it, with no corner of it inside, and in the middle of it.
        QCOMPARE(touched({20, 0}, {30, 90}), Ids{str("v1")});
        QCOMPARE(touched({20, 15}, {30, 30}), Ids{});
        // Within the box around the circle, but not on it.
        QCOMPARE(touched({81, 31}, {84, 34}), Ids{});
        QCOMPARE(touched({81, 31}, {90, 40}), Ids{str("v2")});
        // A bulge over the edge, between its ends.
        QCOMPARE(touched({75, 45}, {80.5, 46}), Ids{str("v2")});
        // Only one part of it.
        QCOMPARE(whole({145, 5}, {160, 20}), Ids{});
        QCOMPARE(touched({145, 5}, {160, 20}), Ids{str("v3")});
        QCOMPARE(whole({0, 0}, {200, 100}), (Ids{str("v1"), str("v2"), str("v3")}));
        // Without any width.
        QCOMPARE(touched({20, 0}, {20, 90}), Ids{str("v1")});
    }

    // Everything against many points on the outlines.
    void random() {
        std::mt19937 random(5);
        const auto number = [&](double from, double to) {
            return std::uniform_real_distribution<double>(from, to)(random);
        };
        const auto place = [&] { return geom::Vec2{number(0, 100), number(0, 100)}; };
        constexpr double kFine = 0.05; // between two of the points
        for (int round = 0; round < 8; ++round) {
            std::vector<proto::DrawablePtr> all;
            std::vector<std::vector<geom::Vec2>> points;
            for (int i = 0; i < 12; ++i) {
                geom::ContourBuilder builder(place());
                // More than are looked at together.
                const int n = i == 0 ? 70 : int(number(1, 6));
                for (int k = 0; k < n; ++k)
                    switch (int(number(0, 3))) {
                    case 0:
                        builder.lineTo(place());
                        break;
                    case 1:
                        builder.arcTo(place(), number(-1, 1));
                        break;
                    default:
                        builder.cubicTo(place(), place(), place());
                    }
                const auto contour = builder.open();
                QVERIFY(contour);
                auto& on = points.emplace_back();
                for (const geom::Segment& segment : contour->segments())
                    for (int k = 0; k <= 8000; ++k)
                        on.push_back(segment.pointAt(k / 8000.0));
                auto one = std::make_shared<proto::Drawable>();
                one->id = str("v%1").arg(i);
                one->contours = {*contour};
                all.push_back(one);
            }
            SheetIndex index;
            index.show(view({layer("l1", all)}), str("s1"));
            for (int k = 0; k < 10; ++k) {
                const geom::Vec2 at = place();
                const double reach = number(0.5, 5);
                std::vector<double> distances;
                for (const auto& on : points) {
                    double least = std::numeric_limits<double>::infinity();
                    for (const geom::Vec2 p : on)
                        least = std::min(least, geom::distance(p, at));
                    distances.push_back(least);
                }
                const double least = std::ranges::min(distances);
                const auto found = index.at(at, reach);
                if (found) {
                    const double its = distances[std::size_t(found->mid(1).toInt())];
                    // Twice the difference that counts as none, for one that wins by a chain.
                    QVERIFY(its <= reach + kFine && its <= least + 0.2 * reach + kFine);
                } else {
                    QVERIFY(least > reach - kFine);
                }

                const geom::Bounds box =
                    frame(at, at + geom::Vec2{number(-20, 20), number(-20, 20)});
                const auto depth = [&](geom::Vec2 p) { // negative outside
                    return std::min(
                        {p.x - box.min.x, box.max.x - p.x, p.y - box.min.y, box.max.y - p.y});
                };
                const Ids touched = index.in(box, Take::Touched);
                const Ids whole = index.in(box, Take::Whole);
                for (std::size_t i = 0; i < points.size(); ++i) {
                    double most = -std::numeric_limits<double>::infinity();
                    double shallowest = std::numeric_limits<double>::infinity();
                    for (const geom::Vec2 p : points[i]) {
                        most = std::max(most, depth(p));
                        shallowest = std::min(shallowest, depth(p));
                    }
                    const bool isTouched = std::ranges::count(touched, all[i]->id) == 1;
                    const bool isWhole = std::ranges::count(whole, all[i]->id) == 1;
                    if (std::abs(most) > kFine)
                        QCOMPARE(isTouched, most > 0);
                    if (std::abs(shallowest) > kFine)
                        QCOMPARE(isWhole, shallowest > 0);
                }
            }
        }
    }

    // ---- Outlines

    void findsTheCorner() {
        SheetIndex index;
        auto locked = layer("l2", {drawable("v3", {box({100, 10}, 10, 10)})});
        locked.locked = true;
        const auto open =
            geom::ContourBuilder({150, 10}).lineTo({160, 10}).lineTo({160, 20}).open();
        const auto first = drawable("v1", {box({10, 10}, 40, 40), box({20, 20}, 10, 10)});
        index.show(view({layer("l1", {first, drawable("v2", {box({50, 10}, 20, 40)}),
                                      drawable("v4", {*open})}),
                         locked}),
                   str("s1"));
        const auto found = [&](geom::Vec2 at, double least = 0.1) {
            const auto corner = index.cornerAt(at, 1.0, least);
            return corner ? str("%1/%2/%3")
                                .arg(corner->outline.drawable->id)
                                .arg(corner->outline.contour)
                                .arg(corner->vertex)
                          : QString();
        };
        QCOMPARE(found({10.5, 10.5}), str("v1/0/0"));
        QCOMPARE(found({30.5, 20}), str("v1/1/1"));
        QCOMPARE(found({50, 50}), str("v2/0/3")); // the one in front
        QCOMPARE(found({30, 10}), QString());
        QCOMPARE(found({11.2, 10}), QString());
        QCOMPARE(found({100, 10}), QString());
        // An open one has none at its ends.
        QCOMPARE(found({150, 10}), QString());
        QCOMPARE(found({160, 20}), QString());
        QCOMPARE(found({160, 10}), str("v4/0/1"));
        QCOMPARE(found({160, 10}, 1.6), QString()); // more than a right angle
        QVERIFY(index.has(first));
        QVERIFY(!index.has(locked.drawables[0]));
        QVERIFY(!index.has(std::make_shared<proto::Drawable>(*first)));

        // Far along an outline of very many.
        geom::ContourBuilder many({0, 0});
        for (int i = 1; i <= 3000; ++i)
            many.lineTo({i * 0.05, i % 2 ? 1.0 : 0.0});
        index.show(view({layer("l1", {drawable("v1", {*many.open()})})}), str("s1"));
        for (const int i : {1, 2, 255, 256, 257, 1500, 2999}) {
            const auto corner = index.cornerAt({i * 0.05, i % 2 ? 1.01 : -0.01}, 0.02, 0.1);
            QVERIFY(corner);
            QCOMPARE(corner->vertex, std::size_t(i));
        }
    }

    void findsTheOutline() {
        SheetIndex index;
        auto locked = layer("l2", {drawable("v4", {box({100, 10}, 10, 10)})});
        locked.locked = true;
        auto hidden = layer("l3", {drawable("v5", {box({150, 10}, 10, 10)})});
        hidden.visible = false;
        index.show(
            view({layer("l1", {drawable("v1", {box({10, 10}, 40, 40), box({20, 20}, 10, 10)}),
                               drawable("v2", {box({50, 10}, 20, 40)}),
                               drawable("v3", {box({20, 60}, 5, 5)})}),
                  locked, hidden}),
            str("s1"));
        const auto found = [&](geom::Vec2 at, double reach = 1.0) {
            const auto outline = index.outlineAt(at, reach);
            return outline ? str("%1/%2").arg(outline->drawable->id).arg(outline->contour)
                           : QString();
        };
        QCOMPARE(found({10.5, 30}), str("v1/0"));
        QCOMPARE(found({20.5, 25}), str("v1/1"));
        // Both have an edge there: the one in front.
        QCOMPARE(found({50, 30}), str("v2/0"));
        QCOMPARE(found({49.5, 30}), str("v2/0"));
        QCOMPARE(found({15, 30}), QString());
        QCOMPARE(found({15, 30}, 5.0), str("v1/1")); // as near as the other, and later
        QCOMPARE(found({14.9, 30}, 5.0), str("v1/0"));
        QCOMPARE(found({9, 30}), str("v1/0"));
        QCOMPARE(found({8.99, 30}), QString());
        QCOMPARE(found({100, 15}), QString());
        QVERIFY(index.isLockedAt({100, 15}, 1.0) && !index.isLockedAt({105, 15}, 1.0));
        QVERIFY(!index.isLockedAt({10, 30}, 1.0) && !index.isLockedAt({150, 15}, 1.0));

        // What may meet it: the other one of the same object, what touches it, also when locked.
        const auto around = [&](geom::Vec2 at) {
            QStringList all;
            for (const auto& other : index.around(*index.outlineAt(at, 1.0)))
                all << str("%1/%2").arg(other.drawable->id).arg(other.contour);
            return all;
        };
        QCOMPARE(around({10, 30}), (QStringList{str("v1/1"), str("v2/0")}));
        QCOMPARE(around({20, 25}), QStringList{str("v1/0")});
        QCOMPARE(around({20, 62}), QStringList{});
    }

    void lockedOnesCut() {
        SheetIndex index;
        auto locked = layer("l2", {drawable("v2", {box({30, 0}, 10, 90)})});
        locked.locked = true;
        const proto::ViewPtr shown =
            view({layer("l1", {drawable("v1", {box({10, 10}, 40, 40)})}), locked});
        index.show(shown, str("s1"));
        Scissors scissors;
        using Found = Scissors::Cut::Kind;
        const auto cut = scissors.at(shown, index, {35, 10}, 1.0);
        QVERIFY(cut.kind == Found::Piece);
        QCOMPARE(cut.objects, (Ids{str("v1"), str("v2")}));
        QCOMPARE(cut.piece->length(), 10.0);
        QVERIFY(scissors.at(shown, index, {30, 5}, 1.0).kind == Found::Locked);
        QVERIFY(scissors.at(shown, index, {25, 25}, 1.0).kind == Found::Nothing);
        QVERIFY(scissors.at(shown, index, {30, 10}, 1.0).kind == Found::AtMeeting);
    }

    void saysWhatACutWouldDo() {
        SheetIndex index;
        const auto line = [](geom::Vec2 from, geom::Vec2 to) {
            return *geom::ContourBuilder(from).lineTo(to).open();
        };
        const proto::ViewPtr shown = view({layer(
            "l1",
            {drawable("v1", {box({10, 10}, 20, 20)}), drawable("v2", {line({30, 20}, {50, 20})}),
             drawable("v3", {line({50, 0}, {50, 40})}), drawable("v4", {box({100, 10}, 20, 20)}),
             // One contour of these meets something at its ends only.
             drawable("v5", {line({50, 5}, {60, 5}), line({70, 5}, {80, 5})}),
             drawable("v6", {line({60, 0}, {60, 40})})})});
        index.show(shown, str("s1"));
        Scissors scissors;
        using Found = Scissors::Cut::Kind;
        const auto at = [&](geom::Vec2 point) { return scissors.at(shown, index, point, 1.0); };
        QVERIFY(at({10, 20}).kind == Found::Object); // touched once
        QCOMPARE(at({10, 20}).piece->length(), 80.0);
        QVERIFY(at({40, 20}).kind == Found::Object);
        QVERIFY(at({100, 20}).kind == Found::NoMeeting && !at({100, 20}).piece);
        QVERIFY(at({55, 5}).kind == Found::Contour && !at({55, 5}).piece);
        QVERIFY(at({75, 5}).kind == Found::NoMeeting);
        QVERIFY(at({50, 30}).kind == Found::Piece);
        QCOMPARE(at({50, 30}).piece->length(), 20.0);

        // The same object in another view is another one.
        const proto::ViewPtr later =
            view({layer("l1", {drawable("v3", {line({50, 0}, {50, 40})})})});
        index.show(later, str("s1"));
        QVERIFY(scissors.at(later, index, {50, 30}, 1.0).kind == Found::NoMeeting);
    }

    // The pointer stays on one outline for a while, and there it must be quick.
    void cutsOutlinesOfManyPoints() {
        const auto wave = [](double y, double height, int n) {
            geom::ContourBuilder build({0.0, y});
            for (int i = 1; i <= n; ++i)
                build.lineTo({200.0 * i / n, y + (i % 2 == 0 ? 0.0 : height)});
            return *build.open();
        };
        SheetIndex index;
        const proto::ViewPtr shown = view({layer(
            "l1", {drawable("v1", {wave(20, 3, 10000)}), drawable("v2", {wave(22, -3, 10000)})})});
        index.show(shown, str("s1"));
        Scissors scissors;
        QElapsedTimer timer;
        timer.start();
        QVERIFY(scissors.at(shown, index, {100, 20}, 5.0).kind == Scissors::Cut::Kind::Piece);
        const qint64 first = timer.restart();
        for (int i = 0; i < 20; ++i)
            QVERIFY(scissors.at(shown, index, {50.0 + i, 20}, 5.0).piece);
        qInfo() << "first" << first << "ms, then" << double(timer.elapsed()) / 20.0 << "ms";
    }
};

HOBEL_TEST_MAIN(SheetIndexTest)
#include "tst_sheet_index.moc"
