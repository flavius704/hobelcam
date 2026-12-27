// SPDX-License-Identifier: EUPL-1.2
// Which point numbers about the selected objects refer to, and what commands become of them.
#include "doc/document.h"
#include "geom/path.h"
#include "geom/transform.h"
#include "shell/transformer.h"

#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QTest>

#include <cmath>

using namespace hobel;
using namespace hobel::shell;
using geom::Vec2;
using Kind = TransformOrder::Kind;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

SheetIndex::Object object(const char* id, std::vector<geom::Contour> contours) {
    auto made = std::make_shared<proto::Drawable>();
    made->id = str(id);
    made->contours = std::move(contours);
    geom::Bounds bounds;
    for (const geom::Contour& contour : made->contours)
        bounds.include(contour.bounds());
    return {made, bounds};
}

geom::Contour box(Vec2 corner, double width, double height) {
    return *geom::ContourBuilder(corner)
                .lineTo({corner.x + width, corner.y})
                .lineTo({corner.x + width, corner.y + height})
                .lineTo({corner.x, corner.y + height})
                .close();
}

using Objects = std::vector<SheetIndex::Object>;

// From (10, 20) to (70, 50), of two objects.
Objects two(Vec2 by = {}) {
    return {object("b", {box(Vec2{10, 20} + by, 20, 10)}),
            object("a", {box(Vec2{50, 30} + by, 20, 20)})};
}

bool isAt(const std::optional<Vec2>& point, Vec2 at) {
    return point && geom::distance(*point, at) < 1e-9;
}

Vec2 aboutOf(const Transformer::Call& call) {
    const QJsonArray about = call.args.value(str("about")).toArray();
    return {about.at(0).toDouble(), about.at(1).toDouble()};
}

double numberOf(const Transformer::Call& call, const char* name) {
    const QJsonValue value = call.args.value(str(name));
    return value.isDouble() ? value.toDouble() : std::nan("");
}

} // namespace

class TstTransformer : public QObject {
    Q_OBJECT
private slots:
    void placesOfABox() {
        Transformer transformer;
        QVERIFY(transformer.take(two()));
        const Vec2 places[] = {{10, 20}, {40, 20}, {70, 20}, {10, 35}, {40, 35},
                               {70, 35}, {10, 50}, {40, 50}, {70, 50}};
        for (int i = 0; i < kAnchors; ++i) {
            transformer.choose(static_cast<Anchor>(i));
            QVERIFY2(isAt(transformer.point(), places[i]), qPrintable(QString::number(i)));
            QCOMPARE(transformer.anchor(), std::optional(static_cast<Anchor>(i)));
        }
    }

    void withoutObjects() {
        Transformer transformer;
        QVERIFY(transformer.isEmpty());
        transformer.choose(Anchor::UpperLeft);
        QVERIFY(!transformer.point());
        QVERIFY(!transformer.anchor());
        transformer.put({1, 2});
        QVERIFY(!transformer.point());
        QVERIFY(!transformer.call({Kind::MoveBy, 1.0, 1.0}));
        QVERIFY(!transformer.call({Kind::MirrorSides}));
        // What was chosen counts as soon as there is something.
        QVERIFY(transformer.take(two()));
        QVERIFY(isAt(transformer.point(), {10, 50}));
        QVERIFY(transformer.take({}));
        QVERIFY(!transformer.point());
        QVERIFY(!transformer.hasWidth());
    }

    void goesAlong() {
        Transformer transformer;
        transformer.take(two());
        transformer.choose(Anchor::LowerLeft);
        // The order of the drawing has nothing to do with it.
        Objects moved = two({5, -3});
        std::swap(moved[0], moved[1]);
        QVERIFY(!transformer.take(moved));
        QVERIFY(isAt(transformer.point(), {15, 17}));
        QCOMPARE(transformer.anchor(), std::optional(Anchor::LowerLeft));

        transformer.put({100, 100});
        QVERIFY(!transformer.anchor());
        QVERIFY(!transformer.take(two({6, -3})));
        QVERIFY(isAt(transformer.point(), {101, 100}));
        // Once more the same ones.
        const Objects same = two({6, -3});
        transformer.take(same);
        transformer.take(same);
        QVERIFY(isAt(transformer.point(), {101, 100}));
    }

    void staysWhereItWasTurnedAbout() {
        Transformer transformer;
        transformer.take(two());
        transformer.choose(Anchor::LowerLeft);
        // Turned to the left about it, the box is elsewhere.
        Objects turned;
        const auto turn = geom::Transform::rotationDegrees(90.0, {10, 20});
        for (const auto& each : two())
            turned.push_back(object(each.drawable->id.toLatin1().constData(),
                                    {each.drawable->contours.front().transformed(turn)}));
        QVERIFY(!transformer.take(turned));
        QVERIFY(isAt(transformer.point(), {10, 20}));
        QVERIFY(!transformer.anchor());
        // And back.
        QVERIFY(!transformer.take(two()));
        QVERIFY(isAt(transformer.point(), {10, 20}));
        QCOMPARE(transformer.anchor(), std::optional(Anchor::LowerLeft));
    }

    void onlyOneOfThemMoved() {
        Transformer transformer;
        transformer.take(two());
        transformer.choose(Anchor::LowerLeft);
        Objects apart = two();
        apart[1] = two({7, 0})[1];
        QVERIFY(!transformer.take(apart));
        QVERIFY(isAt(transformer.point(), {10, 20}));
        apart = two({7, 0});
        QVERIFY(!transformer.take(apart));
        QVERIFY(isAt(transformer.point(), {10, 20}));
    }

    // The other one is the very same as before.
    void onlyTheFirstMoved() {
        const Objects before = two();
        Transformer transformer;
        transformer.take(before);
        // Not a place of the box, as that is found from the box anyway.
        transformer.put({0, 0});
        transformer.take({before[0], two({7, 0})[1]});
        QVERIFY(isAt(transformer.point(), {0, 0}));
    }

    // It ends where it did, and still it is no movement.
    void mirroredAboutItsChord() {
        const auto withArc = [](double bulge) {
            return Objects{
                object("a", {box({0, 4}, 10, 2)}),
                object("b", {*geom::ContourBuilder({20, 5}).arcTo({24, 5}, bulge).open()})};
        };
        Transformer transformer;
        transformer.take(withArc(2.0));
        transformer.choose(Anchor::Upper);
        const Vec2 at = *transformer.point();
        transformer.take(withArc(-2.0));
        QVERIFY(isAt(transformer.point(), at));
    }

    // That leaves its first point in place, but the others go along.
    void sizedFromItsCorner() {
        Transformer transformer;
        transformer.take({object("a", {box({10, 20}, 20, 10)})});
        transformer.choose(Anchor::UpperRight);
        transformer.take({object("a", {box({10, 20}, 40, 20)})});
        QVERIFY(isAt(transformer.point(), {50, 40}));
        QCOMPARE(transformer.anchor(), std::optional(Anchor::UpperRight));
        // One that is on none of the places keeps its own part of the way.
        transformer.put({20, 25});
        transformer.take({object("a", {box({10, 20}, 80, 10)})});
        QVERIFY(isAt(transformer.point(), {30, 22.5}));
        QVERIFY(!transformer.anchor());
        QCOMPARE(transformer.chosen(), Anchor::UpperRight);
    }

    // Two of them, one also moved: there is no size of all.
    void notSizedAlike() {
        Transformer transformer;
        transformer.take(two());
        transformer.put({0, 0});
        const auto sized = [](Vec2 by) {
            return Objects{object("b", {box(Vec2{20, 40} + by, 40, 20)}),
                           object("a", {box({100, 60}, 40, 40)})};
        };
        transformer.take(sized({0, 1}));
        QVERIFY(isAt(transformer.point(), {0, 0}));
        transformer.take(two());
        transformer.put({5, 5});
        transformer.take(sized({}));
        QVERIFY(isAt(transformer.point(), {10, 10}));
    }

    void sizedLine() {
        const auto line = [](double y, double length) {
            return Objects{
                object("a", {*geom::ContourBuilder({10, y}).lineTo({10 + length, y}).open()})};
        };
        Transformer transformer;
        transformer.take(line(20, 30));
        transformer.put({25, 24});
        transformer.take(line(20, 60));
        QVERIFY(isAt(transformer.point(), {40, 24}));
    }

    // The box of a square is the same after a quarter turn, but it is no size.
    void aSquareThatTurned() {
        Transformer transformer;
        const geom::Contour square = box({0, 0}, 20, 20);
        transformer.take({object("a", {square})});
        transformer.put({0, 20});
        // About (0, 0), so it is to the left of it.
        transformer.take(
            {object("a", {square.transformed(geom::Transform::rotationDegrees(90.0))})});
        QVERIFY(isAt(transformer.point(), {0, 20}));
    }

    void otherObjects() {
        Transformer transformer;
        transformer.take(two());
        transformer.choose(Anchor::Right);
        transformer.put({0, 0});
        QVERIFY(transformer.take({object("a", {box({0, 0}, 10, 10)})}));
        QVERIFY(isAt(transformer.point(), {10, 5}));
        QCOMPARE(transformer.anchor(), std::optional(Anchor::Right));
        QVERIFY(transformer.take({object("c", {box({0, 0}, 10, 10)})}));
        QVERIFY(transformer.take(two()));
    }

    void manySmallMoves() {
        Transformer transformer;
        transformer.take(two());
        transformer.choose(Anchor::UpperRight);
        for (int i = 1; i <= 5000; ++i)
            transformer.take(two({i * 0.1, 0}));
        QCOMPARE(*transformer.point(), placeOf(Anchor::UpperRight, transformer.box()));
    }

    void moves() {
        Transformer transformer;
        transformer.take(two());
        transformer.choose(Anchor::LowerLeft);
        auto call = transformer.call({Kind::MoveTo, 0.0, 0.0});
        QVERIFY(call && call->by);
        QCOMPARE(call->command, str("transform.move"));
        QCOMPARE(*call->by, Vec2(-10, -20));
        QCOMPARE(call->args.value(str("by")).toArray(), (QJsonArray{-10.0, -20.0}));
        QVERIFY(!call->args.contains(str("about")));
        // What was not said stays.
        call = transformer.call({Kind::MoveTo, std::nullopt, 25.0});
        QCOMPARE(*call->by, Vec2(0, 5));
        call = transformer.call({Kind::MoveBy, 3.0, std::nullopt});
        QCOMPARE(*call->by, Vec2(3, 0));
        QVERIFY(!transformer.call({Kind::MoveTo, 10.0, 20.0}));
        QVERIFY(!transformer.call({Kind::MoveTo}));
        QVERIFY(!transformer.call({Kind::MoveBy, 0.0, 0.0}));
    }

    void copies() {
        Transformer transformer;
        QVERIFY(!transformer.call({Kind::CopyBy, 3.0, 4.0}));
        transformer.take(two());
        const auto call = transformer.call({Kind::CopyBy, 3.0, std::nullopt});
        QVERIFY(call);
        QCOMPARE(call->command, str("arrange.copy"));
        QCOMPARE(call->args, (QJsonObject{{str("by"), QJsonArray{3.0, 0.0}}}));
        // The ones that are there stay where they are.
        QVERIFY(!call->by);
        // Or it would lie on what it is of.
        QVERIFY(!transformer.call({Kind::CopyBy, 0.0, 0.0}));
        QVERIFY(!transformer.call({Kind::CopyBy}));
        const double most = doc::kLargestCoordinate;
        QVERIFY(transformer.call({Kind::CopyBy, most - 70, 0.0}));
        QVERIFY(!transformer.call({Kind::CopyBy, most - 69, 0.0}));
        QVERIFY(transformer.isTooFar({Kind::CopyBy, most - 69, 0.0}));
    }

    void followsItsCopies() {
        const auto copies = [](Vec2 by) {
            Objects all = two(by);
            auto first = std::make_shared<proto::Drawable>(*all[0].drawable);
            auto second = std::make_shared<proto::Drawable>(*all[1].drawable);
            first->id = str("x");
            second->id = str("y");
            all[0].drawable = first;
            all[1].drawable = second;
            return all;
        };
        Transformer transformer;
        transformer.take(two());
        transformer.choose(Anchor::LowerLeft);
        transformer.follow(copies({5, -3}), {5, -3});
        QVERIFY(isAt(transformer.point(), {15, 17}));
        QCOMPARE(transformer.anchor(), std::optional(Anchor::LowerLeft));
        // They are what it is about from now on.
        QVERIFY(!transformer.take(copies({6, -3})));
        QVERIFY(isAt(transformer.point(), {16, 17}));
        // A place elsewhere goes along too, and comes back.
        transformer.put({100, 100});
        transformer.follow(copies({16, -3}), {10, 0});
        QVERIFY(isAt(transformer.point(), {110, 100}));
        transformer.follow(two({6, -3}), {-10, 0});
        QVERIFY(isAt(transformer.point(), {100, 100}));
        QVERIFY(!transformer.anchor());
        transformer.follow({}, {1, 1});
        QVERIFY(transformer.isEmpty() && !transformer.point());
        // Then there is no point that could go along.
        transformer.follow(two(), {1, 1});
        QVERIFY(isAt(transformer.point(), {10, 20}));
    }

    // Neither side of the box may go beyond the largest coordinate.
    void movesNoFurtherThanAllowed() {
        Transformer transformer;
        QVERIFY(transformer.take(two()));
        const double most = doc::kLargestCoordinate;
        const auto isTooFar = [&](Vec2 by) {
            return transformer.isTooFar({Kind::MoveBy, by.x, by.y});
        };
        QVERIFY(!isTooFar({most - 70, most - 50}));
        QVERIFY(isTooFar({most - 69, 0}) && isTooFar({0, most - 49}));
        QVERIFY(!isTooFar({-most - 10, -most - 20}));
        QVERIFY(isTooFar({-most - 11, 0}) && isTooFar({0, -most - 21}));
    }

    // From the reference point both ways.
    void sizesNoFurtherThanAllowed() {
        Transformer transformer;
        QVERIFY(!transformer.isTooFar({Kind::Size, 1.0}));
        QVERIFY(transformer.take(two()));
        const double most = doc::kLargestCoordinate;
        const geom::Bounds box = transformer.box();
        transformer.put(box.min);
        const auto isTooFar = [&](std::optional<double> x, std::optional<double> y) {
            const TransformOrder order{Kind::Size, x, y};
            const bool isBeyond = transformer.isTooFar(order);
            // It is what decides whether there is a command.
            return isBeyond == !transformer.call(order) ? std::optional(isBeyond) : std::nullopt;
        };
        QCOMPARE(isTooFar(most - box.min.x - 1, std::nullopt), std::optional(false));
        QCOMPARE(isTooFar(most - box.min.x + 1, std::nullopt), std::optional(true));
        QCOMPARE(isTooFar(std::nullopt, most - box.min.y - 1), std::optional(false));
        QCOMPARE(isTooFar(std::nullopt, most - box.min.y + 1), std::optional(true));
        transformer.put(box.max);
        QCOMPARE(isTooFar(most + box.max.x - 1, std::nullopt), std::optional(false));
        QCOMPARE(isTooFar(most + box.max.x + 1, std::nullopt), std::optional(true));
        QCOMPARE(isTooFar(std::nullopt, most + box.max.y - 1), std::optional(false));
        QCOMPARE(isTooFar(std::nullopt, most + box.max.y + 1), std::optional(true));
    }

    void turnsAndSlants() {
        Transformer transformer;
        transformer.take(two());
        transformer.put({3, 4});
        auto call = transformer.call({Kind::Turn, 30.0});
        QVERIFY(call && !call->by);
        QCOMPARE(call->command, str("transform.rotate"));
        QCOMPARE(numberOf(*call, "angle"), 30.0);
        QCOMPARE(aboutOf(*call), Vec2(3, 4));
        for (const double none : {0.0, 360.0, -360.0})
            QVERIFY(!transformer.call({Kind::Turn, none}));
        QVERIFY(!transformer.call({Kind::Turn}));

        call = transformer.call({Kind::Slant, 10.0, std::nullopt});
        QCOMPARE(call->command, str("transform.skew"));
        QCOMPARE(numberOf(*call, "x"), 10.0);
        QCOMPARE(numberOf(*call, "y"), 0.0);
        QCOMPARE(aboutOf(*call), Vec2(3, 4));
        call = transformer.call({Kind::Slant, 0.0, -5.0});
        QCOMPARE(numberOf(*call, "y"), -5.0);
        QVERIFY(!transformer.call({Kind::Slant, 0.0, 0.0}));

        call = transformer.call({Kind::MirrorSides});
        QCOMPARE(call->command, str("transform.mirror"));
        QCOMPARE(numberOf(*call, "angle"), 90.0);
        QCOMPARE(aboutOf(*call), Vec2(3, 4));
        QCOMPARE(numberOf(*transformer.call({Kind::MirrorHeights}), "angle"), 0.0);
    }

    void sizes() {
        Transformer transformer;
        transformer.take(two()); // 60 by 30
        transformer.choose(Anchor::LowerLeft);
        auto call = transformer.call({Kind::Size, 90.0, 60.0});
        QCOMPARE(call->command, str("transform.scale"));
        QCOMPARE(numberOf(*call, "x"), 1.5);
        QCOMPARE(numberOf(*call, "y"), 2.0);
        QCOMPARE(aboutOf(*call), Vec2(10, 20));
        call = transformer.call({Kind::Size, std::nullopt, 60.0});
        QCOMPARE(numberOf(*call, "x"), 1.0);
        QCOMPARE(numberOf(*call, "y"), 2.0);
        // The other side goes along.
        call = transformer.call({Kind::Size, std::nullopt, 60.0, false, true});
        QCOMPARE(numberOf(*call, "x"), 2.0);
        QCOMPARE(numberOf(*call, "y"), 2.0);
        call = transformer.call({Kind::Size, 30.0, std::nullopt, false, true});
        QCOMPARE(numberOf(*call, "x"), 0.5);
        QCOMPARE(numberOf(*call, "y"), 0.5);
        // In percent.
        call = transformer.call({Kind::Size, 50.0, std::nullopt, true, false});
        QCOMPARE(numberOf(*call, "x"), 0.5);
        QCOMPARE(numberOf(*call, "y"), 1.0);
        QVERIFY(!transformer.call({Kind::Size, 100.0, 100.0, true, false}));
        QVERIFY(!transformer.call({Kind::Size, 60.0, 30.0}));
        QVERIFY(!transformer.call({Kind::Size}));
    }

    void sizeOfALine() {
        Transformer transformer;
        transformer.take({object("a", {*geom::ContourBuilder({5, 5}).lineTo({25, 5}).open()})});
        QVERIFY(transformer.hasWidth());
        QVERIFY(!transformer.hasHeight());
        QVERIFY(!transformer.call({Kind::Size, std::nullopt, 10.0}));
        QVERIFY(!transformer.call({Kind::Size, 10.0, 10.0}));
        const auto call = transformer.call({Kind::Size, 10.0, std::nullopt, false, true});
        QCOMPARE(numberOf(*call, "x"), 0.5);
        QCOMPARE(numberOf(*call, "y"), 0.5);
        QVERIFY(transformer.call({Kind::Size, std::nullopt, 50.0, true, true}));
    }
};

HOBEL_TEST_MAIN(TstTransformer)
#include "tst_transformer.moc"
