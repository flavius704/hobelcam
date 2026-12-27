// SPDX-License-Identifier: EUPL-1.2
// Where the handles around the selected objects are, and what comes of pulling at them.
#include "doc/document.h"
#include "shell/handles.h"

#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QTest>

#include <cmath>
#include <set>

using namespace hobel;
using namespace hobel::shell;
using geom::Vec2;
using Kind = Handle::Kind;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

bool isNear(Vec2 a, Vec2 b) {
    return geom::distance(a, b) < 1e-9;
}

Vec2 direction(double degrees) {
    return geom::Transform::rotationDegrees(degrees)({1, 0});
}

geom::Bounds box(Vec2 min, Vec2 max) {
    geom::Bounds made;
    made.include(min);
    made.include(max);
    return made;
}

// 60 wide and 30 high, with the point in the middle.
Handles usual(Vec2 point = {40, 35}) {
    return Handles(box({10, 20}, {70, 50}), point);
}

// One pixel is one mm.
Camera camera(double scale = 1.0) {
    Camera made;
    made.zoom(scale / made.scale(), {0, 0});
    return made;
}

constexpr Handle kRight{Kind::Size, Anchor::Right};
constexpr Handle kUpper{Kind::Size, Anchor::Upper};
constexpr Handle kLowerLeft{Kind::Size, Anchor::LowerLeft};
constexpr Handle kUpperRight{Kind::Size, Anchor::UpperRight};
constexpr Handle kTurn{Kind::Turn, Anchor::UpperRight};

std::size_t countOf(const std::vector<Handles::Place>& places, Kind kind) {
    std::size_t count = 0;
    for (const Handles::Place& place : places)
        count += place.handle.kind == kind ? 1 : 0;
    return count;
}

} // namespace

class TstHandles : public QObject {
    Q_OBJECT
private slots:
    void aroundTheBox() {
        const Camera view = camera(4.0);
        const Handles handles = usual();
        const auto places = handles.places(view);
        QCOMPARE(countOf(places, Kind::Size), std::size_t(8));
        QCOMPARE(countOf(places, Kind::Turn), std::size_t(4));
        QCOMPARE(countOf(places, Kind::Point), std::size_t(1));
        const QPointF least = view.toCanvas({10, 50});
        const QPointF most = view.toCanvas({70, 20});
        for (const Handles::Place& place : places) {
            QCOMPARE(handles.at(place.at, view), std::optional(place.handle));
            const bool isInside = place.at.x() >= least.x() && place.at.x() <= most.x() &&
                                  place.at.y() >= least.y() && place.at.y() <= most.y();
            QCOMPARE(isInside, place.handle.kind == Kind::Point);
            // Beside its own place, and not beside another one.
            if (const auto held = handles.held(place.handle)) {
                const QPointF way = place.at - view.toCanvas(*held);
                QVERIFY(std::hypot(way.x(), way.y()) < 20.0);
            }
            // None is in the way of another one.
            for (const Handles::Place& other : places) {
                const QPointF way = other.at - place.at;
                QVERIFY(other.handle == place.handle ||
                        std::hypot(way.x(), way.y()) > 2.0 * Handles::kReach);
            }
        }
        QVERIFY(!handles.at(view.toCanvas({30, 35}), view));
        QVERIFY(!handles.at({-500, -500}, view));
        // What is on a corner of the box can still be clicked, and a point there be held.
        QVERIFY(!handles.at(view.toCanvas({70, 50}), view));
        QCOMPARE(usual({70, 50}).at(view.toCanvas({70, 50}), view),
                 std::optional(Handle{Kind::Point}));
    }

    void withoutRoom() {
        // 6 by 3 pixels: the middles would be on top of the corners.
        const auto small = usual().places(camera(0.1));
        QCOMPARE(countOf(small, Kind::Size), std::size_t(4));
        QCOMPARE(countOf(small, Kind::Turn), std::size_t(4));
        // 60 by 30 pixels.
        QCOMPARE(countOf(usual().places(camera()), Kind::Size), std::size_t(8));
    }

    void ofALine() {
        const Handles flat(box({10, 20}, {70, 20}), {10, 20});
        std::set<Anchor> there;
        for (const auto& place : flat.places(camera()))
            if (place.handle.kind == Kind::Size)
                there.insert(place.handle.place);
        QCOMPARE(there, (std::set{Anchor::Left, Anchor::Right}));
        const Handles upright(box({10, 20}, {10, 50}), {10, 20});
        there.clear();
        for (const auto& place : upright.places(camera()))
            if (place.handle.kind == Kind::Size)
                there.insert(place.handle.place);
        QCOMPARE(there, (std::set{Anchor::Lower, Anchor::Upper}));
        const auto pull = flat.pull(kRight, {70, 20}, {100, 90}, {.isProportional = true}, 1.0);
        QVERIFY(pull);
        QVERIFY(isNear(pull->transform()({70, 20}), {100, 20}));
    }

    void sizesFromTheOtherSide() {
        const Handles handles = usual();
        auto pull = handles.pull(kRight, {70, 35}, {100.04, 999}, {}, 10.0);
        QVERIFY(pull);
        QCOMPARE(pull->command(), str("transform.scale"));
        QCOMPARE(pull->args().value(str("about")).toArray(), (QJsonArray{10.0, 35.0}));
        QCOMPARE(pull->args().value(str("x")).toDouble(), 1.5);
        QCOMPARE(pull->args().value(str("y")).toDouble(), 1.0);
        pull = handles.pull(kUpper, {40, 50}, {999, 35}, {}, 10.0);
        QCOMPARE(pull->factors, (Vec2{1.0, 0.5}));
        QVERIFY(isNear(pull->about, {40, 20}));
        pull = handles.pull(kLowerLeft, {10, 20}, {40, -10}, {}, 10.0);
        QCOMPARE(pull->factors, (Vec2{0.5, 2.0}));
        QVERIFY(isNear(pull->about, {70, 50}));
        QVERIFY(isNear(pull->transform()({10, 20}), {40, -10}));
    }

    void keepsTheProportions() {
        const Handles handles = usual();
        const Handles::Keys keys{.isProportional = true};
        QCOMPARE(handles.pull(kRight, {}, {100, 35}, keys, 10.0)->factors, (Vec2{1.5, 1.5}));
        QCOMPARE(handles.pull(kUpper, {}, {40, 80}, keys, 10.0)->factors, (Vec2{2.0, 2.0}));
        // What asks for more counts.
        QCOMPARE(handles.pull(kUpperRight, {}, {100, 80}, keys, 10.0)->factors, (Vec2{2.0, 2.0}));
        QCOMPARE(handles.pull(kUpperRight, {}, {130, 21}, keys, 10.0)->factors, (Vec2{2.0, 2.0}));
        // The longer side of a corner is the round one, or a thin object would go in leaps.
        const Handles thin(box({0, 0}, {300, 3}), {0, 0});
        const auto wider = thin.pull(kUpperRight, {}, {304.12, 0}, keys, 10.0);
        QVERIFY(std::abs(wider->factors.x * 300.0 - 304.1) < 1e-9);
        QCOMPARE(wider->factors.y, wider->factors.x);
        // And one thinner than a step does not grow when it is made smaller.
        const Handles thinner(box({0, 0}, {300, 0.8}), {0, 0});
        const auto less = thinner.pull(kUpperRight, {}, {150, 0.7}, keys, 1.0);
        QVERIFY(less->factors.x < 1.0 && less->factors.x > 0.8);
    }

    void sizesAboutThePoint() {
        const Handles handles = usual({20, 30});
        const auto pull =
            handles.pull(kUpperRight, {}, {120, 40}, {.isAboutPoint = true}, std::nullopt);
        QVERIFY(isNear(pull->about, {20, 30}));
        QVERIFY(isNear(pull->factors, {2.0, 0.5}));
        QVERIFY(isNear(pull->transform()({70, 50}), {120, 40}));
        // The point is on the side that is held, so that cannot say how large.
        QVERIFY(
            usual({70, 35}).pull(kRight, {}, {120, 35}, {.isAboutPoint = true}, 10.0)->isNothing());
    }

    void sizesAreRoundNumbers() {
        const Handles odd(box({0, 0}, {33.3333, 10}), {0, 0});
        auto pull = odd.pull(kRight, {}, {50.123, 0}, {}, 10.0);
        QVERIFY(std::abs(pull->factors.x * 33.3333 - 50.1) < 1e-9);
        // Exactly where it snaps to.
        pull = odd.pull(kRight, {}, {50.123, 0}, {}, std::nullopt);
        QVERIFY(std::abs(pull->factors.x * 33.3333 - 50.123) < 1e-9);
        // Back again is as it was.
        QVERIFY(odd.pull(kRight, {}, {33.3333, 0}, {}, 10.0)->isNothing());
    }

    void neverMirrors() {
        const Handles handles = usual();
        for (const bool isProportional : {false, true}) {
            const auto pull = handles.pull(kUpperRight, {}, {-500, -500},
                                           {.isProportional = isProportional}, 10.0);
            QVERIFY(pull->factors.x > 0.0 && pull->factors.y > 0.0);
            QVERIFY(std::abs(pull->factors.x * 60.0 - 0.1) < 1e-9 || isProportional);
            QVERIFY(handles
                        .pull(kUpperRight, {}, {10, 20}, {.isProportional = isProportional},
                              std::nullopt)
                        ->factors.x > 0.0);
        }
        // One that is smaller than a step already does not grow by that.
        const Handles tiny(box({0, 0}, {0.01, 0.01}), {0, 0});
        QVERIFY(tiny.pull(kRight, {}, {-5, 0}, {}, 10.0)->factors.x <= 1.0);
    }

    void turnsAboutThePoint_data() {
        QTest::addColumn<Vec2>("to");
        QTest::addColumn<bool>("isStepped");
        QTest::addColumn<double>("angle");
        QTest::newRow("a quarter") << Vec2{0, 10} << false << 90.0;
        QTest::newRow("to the right") << Vec2{0, -10} << false << -90.0;
        QTest::newRow("half") << Vec2{-10, 0} << false << 180.0;
        QTest::newRow("half from below") << Vec2{-10, -1e-9} << false << 180.0;
        QTest::newRow("a tenth") << 10.0 * direction(12.34) << false << 12.3;
        QTest::newRow("stepped") << 10.0 * direction(38.0) << true << 45.0;
        QTest::newRow("stepped back") << 10.0 * direction(-7.0) << true << 0.0;
        QTest::newRow("nowhere") << Vec2{10, 0} << false << 0.0;
    }
    void turnsAboutThePoint() {
        QFETCH(Vec2, to);
        QFETCH(bool, isStepped);
        QFETCH(double, angle);
        const Vec2 point{40, 35};
        // It may begin anywhere, also where the angles of a circle begin again.
        for (const double first : {0.0, 90.0, 179.95, -45.0, -135.0}) {
            const auto turned = geom::Transform::rotationDegrees(first);
            const auto pull = usual(point).pull(kTurn, point + turned({10, 0}), point + turned(to),
                                                {.isStepped = isStepped}, 10.0);
            QVERIFY(pull);
            QCOMPARE(pull->command(), str("transform.rotate"));
            QCOMPARE(pull->args().value(str("angle")).toDouble(), angle);
            QVERIFY(isNear(pull->about, point));
            QCOMPARE(pull->isNothing(), angle == 0.0);
            QVERIFY(isNear(pull->transform()(point + Vec2{1, 0}), point + direction(angle)));
        }
        QVERIFY(!usual().held(kTurn));
    }

    void notBeyondWhereCoordinatesEnd() {
        const double far = doc::kLargestCoordinate;
        QVERIFY(usual().pull(kRight, {}, {far, 35}, {}, std::nullopt));
        QVERIFY(!usual().pull(kRight, {}, {1.01 * far, 35}, {}, std::nullopt));
        QVERIFY(!usual({far, 0}).pull(kTurn, {}, {far, far}, {}, 10.0));
        QVERIFY(!usual().pull({Kind::Point}, {}, {1, 1}, {}, 10.0));
    }
};

HOBEL_TEST_MAIN(TstHandles)
#include "tst_handles.moc"
