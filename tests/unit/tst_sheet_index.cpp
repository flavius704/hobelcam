// SPDX-License-Identifier: EUPL-1.2
// What a person points at.
#include "geom/shapes.h"
#include "shell/sheet_index.h"
#include "support/test_main.h"

#include <QTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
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

std::optional<doc::Id> id(const char* text) {
    return str(text);
}

} // namespace

class SheetIndexTest : public QObject {
    Q_OBJECT

private slots:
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
};

HOBEL_TEST_MAIN(SheetIndexTest)
#include "tst_sheet_index.moc"
