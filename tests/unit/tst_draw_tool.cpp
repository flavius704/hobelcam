// SPDX-License-Identifier: EUPL-1.2
// What the mouse and typed numbers make of each other while something is drawn.
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "shell/draw_tool.h"
#include "shell/letter_maker.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFontInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::shell;
using hobel::test::obj;
using hobel::test::str;

namespace {

using Shape = DrawTool::Shape;

const DrawTool& toolOf(Shape shape) {
    for (const DrawTool& tool : drawTools())
        if (tool.shape == shape)
            return tool;
    qFatal("There is no such tool");
}

// With the usual numbers.
Drawing start(Shape shape) {
    const DrawTool& tool = shape == Shape::CurveText ? textTool(true) : toolOf(shape);
    std::vector<double> numbers;
    for (const PathField& field : tool.fields)
        numbers.push_back(field.usual);
    return {tool, numbers};
}

std::size_t fieldOf(const Drawing& drawing, const char* name) {
    const auto fields = drawing.tool().fields;
    for (std::size_t i = 0; i < fields.size(); ++i)
        if (str(fields[i].name) == str(name))
            return i;
    qFatal("There is no field %s", name);
}

void type(Drawing& drawing, const char* name, std::optional<double> number) {
    drawing.type(fieldOf(drawing, name), number);
}

double number(const Drawing& drawing, const char* name) {
    return drawing.numbers()[fieldOf(drawing, name)];
}

// Command and arguments, or why there is none.
QString madeBy(const Drawing& drawing) {
    const auto call = drawing.call();
    if (!call)
        return str("nothing");
    return call->command + u' ' +
           QString::fromUtf8(QJsonDocument(call->args).toJson(QJsonDocument::Compact));
}

bool isNear(geom::Vec2 a, geom::Vec2 b) {
    return std::hypot(a.x - b.x, a.y - b.y) < 1e-9;
}

// The corners it goes through and the frame around it.
bool isFrom(const std::optional<geom::Contour>& outline, geom::Vec2 min, geom::Vec2 max) {
    if (!outline)
        return false;
    const geom::Bounds bounds = outline->bounds();
    const bool is = std::hypot(bounds.min.x - min.x, bounds.min.y - min.y) < 1e-6 &&
                    std::hypot(bounds.max.x - max.x, bounds.max.y - max.y) < 1e-6;
    if (!is)
        qWarning() << bounds.min.x << bounds.min.y << bounds.max.x << bounds.max.y;
    return is;
}

// A tool in the hand of someone who has written this, in a font that need not exist.
Drawing written(const char* words) {
    Drawing drawing = start(Shape::Text);
    drawing.write({.text = str(words),
                   .family = str("Plain"),
                   .style = str("Bold"),
                   .weight = 700,
                   .align = doc::TextAlign::Center});
    return drawing;
}

// Something to write along.
SheetIndex::Outline line(const char* id, std::vector<geom::Contour> contours,
                         std::size_t which = 0) {
    auto made = std::make_shared<proto::Drawable>();
    made->id = str(id);
    made->contours = std::move(contours);
    return {made, which};
}

geom::Contour straight(geom::Vec2 from, geom::Vec2 to) {
    return *geom::ContourBuilder(from).lineTo(to).open();
}

// Letters like a block, half as high as the font.
std::shared_ptr<const Letters> block(const Wording& of) {
    auto letters = std::make_shared<Letters>();
    letters->of = of;
    letters->contours.push_back(*geom::rectangleOutline({0, 0}, 30, 0.5 * of.em, 0));
    letters->bounds = letters->contours[0].bounds();
    return letters;
}

} // namespace

class DrawToolTest : public QObject {
    Q_OBJECT

private slots:
    void init() {
        QLocale::setDefault(QLocale::c());
        QSettings().clear();
    }

    // From (10, 20) to (40, 60), 50 mm away.
    void eachByMouse_data() {
        QTest::addColumn<int>("shape");
        QTest::addColumn<QString>("made");
        QTest::addColumn<QString>("size");
        const auto row = [](const char* name, Shape shape, const char* made, const QString& size) {
            QTest::newRow(name) << static_cast<int>(shape) << str(made) << size;
        };
        row("rectangle", Shape::Rectangle,
            R"(draw.rectangle {"corner":[10,20],"radius":0,"size":[30,40]})",
            QStringLiteral("30 \u00d7 40 mm"));
        row("circle", Shape::Circle, R"(draw.circle {"centre":[10,20],"radius":50})",
            QStringLiteral("\u2300 100 mm"));
        row("ellipse", Shape::Ellipse, R"(draw.ellipse {"centre":[10,20],"radii":[30,40]})",
            QStringLiteral("60 \u00d7 80 mm"));
        row("polygon", Shape::Polygon,
            R"(draw.polygon {"angle":90,"centre":[10,20],"radius":50,"vertices":6})",
            QStringLiteral("R 50 mm"));
        row("star", Shape::Star,
            R"(draw.star {"angle":90,"centre":[10,20],"inner":20,"outer":50,"tips":5})",
            QStringLiteral("R 50 mm"));
    }
    void eachByMouse() {
        QFETCH(int, shape);
        QFETCH(QString, made);
        QFETCH(QString, size);
        Drawing drawing = start(static_cast<Shape>(shape));
        QVERIFY(!drawing.isBegun());
        QVERIFY(!drawing.outline());
        QVERIFY(!drawing.press({{10, 20}}));
        QVERIFY(drawing.isBegun());
        // A click alone is nothing, whatever the numbers said before.
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(drawing.why().isEmpty());
        drawing.moveTo({{40, 60}});
        QCOMPARE(drawing.sizeText(), size);
        QCOMPARE(madeBy(drawing), made);
        const auto shown = drawing.outline();
        QVERIFY(shown);
        QVERIFY(drawing.press({{40, 60}}));
        const auto call = drawing.call();
        QCOMPARE(madeBy(drawing), made);
        QVERIFY(isFrom(shown, call->outline->bounds().min, call->outline->bounds().max));

        // The same is not made twice, but once a number is typed there is something new.
        drawing.made();
        QVERIFY(!drawing.isBegun());
        QVERIFY(!drawing.outline());
        QCOMPARE(madeBy(drawing), str("nothing"));
        type(drawing, "x", 10);
        QCOMPARE(madeBy(drawing), made);
    }

    // Nobody touches the mouse.
    void eachByNumbers_data() {
        QTest::addColumn<int>("shape");
        QTest::addColumn<QStringList>("numbers");
        QTest::addColumn<QString>("made");
        const auto row = [](const char* name, Shape shape, const char* numbers, const char* made) {
            QTest::newRow(name) << static_cast<int>(shape) << str(numbers).split(u' ') << str(made);
        };
        row("rectangle", Shape::Rectangle, "x 1.5 y -2 width 60 height 30.25 radius 5",
            R"(draw.rectangle {"corner":[1.5,-2],"radius":5,"size":[60,30.25]})");
        row("circle", Shape::Circle, "x 100 y 50 diameter 35",
            R"(draw.circle {"centre":[100,50],"radius":17.5})");
        row("ellipse", Shape::Ellipse, "x 100 y 50 width 60 height 5",
            R"(draw.ellipse {"centre":[100,50],"radii":[30,2.5]})");
        row("polygon", Shape::Polygon, "x 100 y 50 radius 25 vertices 3 angle -30",
            R"(draw.polygon {"angle":-30,"centre":[100,50],"radius":25,"vertices":3})");
        row("star", Shape::Star, "x 100 y 50 radius 40 inner 75 tips 8 angle 0",
            R"(draw.star {"angle":0,"centre":[100,50],"inner":30,"outer":40,"tips":8})");
    }
    void eachByNumbers() {
        QFETCH(int, shape);
        QFETCH(QStringList, numbers);
        QFETCH(QString, made);
        Drawing drawing = start(static_cast<Shape>(shape));
        for (qsizetype i = 0; i < numbers.size(); i += 2)
            type(drawing, numbers[i].toLatin1(), numbers[i + 1].toDouble());
        QVERIFY(drawing.outline());
        QCOMPARE(madeBy(drawing), made);
    }

    void inEveryDirection() {
        for (const geom::Vec2 to : {geom::Vec2{40, 60}, {-20, 60}, {-20, -20}, {40, -20}}) {
            Drawing drawing = start(Shape::Rectangle);
            drawing.press({{10, 20}});
            drawing.moveTo({to});
            QVERIFY(isFrom(drawing.outline(), {std::min(10.0, to.x), std::min(20.0, to.y)},
                           {std::max(10.0, to.x), std::max(20.0, to.y)}));
        }
        // And back over the start, with a width that is typed.
        Drawing drawing = start(Shape::Rectangle);
        drawing.press({{10, 20}});
        type(drawing, "width", 25);
        drawing.moveTo({{40, 60}});
        QVERIFY(isFrom(drawing.outline(), {10, 20}, {35, 60}));
        drawing.moveTo({{5, 0}});
        QVERIFY(isFrom(drawing.outline(), {-15, 0}, {10, 20}));
    }

    void roundsTheSize() {
        // Ten steps in a mm. The place is round, and so is the size from there.
        Drawing drawing = start(Shape::Rectangle);
        drawing.press({{10.04, 19.96}, 10});
        drawing.moveTo({{40.17, 60.02}, 10});
        QCOMPARE(madeBy(drawing),
                 str(R"(draw.rectangle {"corner":[10,20],"radius":0,"size":[30.2,40]})"));
        // What it snaps to is meant as it is.
        drawing.moveTo({{40.123, 60.456}});
        QVERIFY(isFrom(drawing.outline(), {10, 20}, {40.123, 60.456}));
        Drawing circle = start(Shape::Circle);
        circle.press({{0, 0}, 1});
        circle.moveTo({{3.3, 4.4}, 1}); // 5.5 away
        QCOMPARE(number(circle, "diameter"), 12.0);
    }

    void typedNumbersHold() {
        // The place before, then the size with the mouse.
        Drawing drawing = start(Shape::Circle);
        type(drawing, "x", 100);
        drawing.press({{7, 50}});
        drawing.moveTo({{100, 80}});
        QCOMPARE(madeBy(drawing), str(R"(draw.circle {"centre":[100,50],"radius":30})"));
        // Then the size too, and the mouse changes nothing any more.
        type(drawing, "diameter", 12);
        drawing.moveTo({{300, 300}});
        QVERIFY(drawing.isTyped(2));
        QCOMPARE(madeBy(drawing), str(R"(draw.circle {"centre":[100,50],"radius":6})"));
        // The place while it is dragged.
        type(drawing, "y", 40);
        QCOMPARE(madeBy(drawing), str(R"(draw.circle {"centre":[100,40],"radius":6})"));

        // A corner that is typed while the other one is dragged: the size goes from there.
        Drawing dragged = start(Shape::Rectangle);
        dragged.press({{10, 20}});
        dragged.moveTo({{40, 60}});
        type(dragged, "x", 0);
        QVERIFY(isFrom(dragged.outline(), {0, 20}, {40, 60}));
        type(dragged, "y", 30);
        QVERIFY(isFrom(dragged.outline(), {0, 30}, {40, 60}));

        // With the whole size typed, a click says where.
        Drawing rectangle = start(Shape::Rectangle);
        type(rectangle, "width", 60);
        QVERIFY(!rectangle.press({{5, 5}}));
        QVERIFY(rectangle.giveUp());
        type(rectangle, "width", 60);
        type(rectangle, "height", 30);
        QVERIFY(rectangle.press({{5, 5}}));
        QCOMPARE(madeBy(rectangle),
                 str(R"(draw.rectangle {"corner":[5,5],"radius":0,"size":[60,30]})"));
        // What was typed is not kept for the next one.
        rectangle.made();
        QVERIFY(!rectangle.press({{50, 50}}));
        rectangle.moveTo({{60, 70}});
        QCOMPARE(madeBy(rectangle),
                 str(R"(draw.rectangle {"corner":[50,50],"radius":0,"size":[10,20]})"));
    }

    // From 6.4 to 16.4 it is a last digit less than 10, and 5 has to be half of that all the same.
    void radiusOfHalfTheSide() {
        QVERIFY(16.4 - 6.4 < 10.0);
        Drawing drawing = start(Shape::Rectangle);
        type(drawing, "radius", 5);
        drawing.press({{6.4, 0}});
        drawing.moveTo({{16.4, 40}});
        QCOMPARE(drawing.why(), QString());
        const auto made = drawing.call();
        QVERIFY(made);
        const QJsonArray size = made->args.value(str("size")).toArray();
        const double radius = made->args.value(str("radius")).toDouble();
        // The command itself takes no more than half.
        QVERIFY(radius <= 0.5 * size.at(0).toDouble());
        QVERIFY(std::abs(radius - 5.0) < 1e-9);
    }

    void saysWhatIsWrong() {
        Drawing drawing = start(Shape::Rectangle);
        type(drawing, "width", std::nullopt);
        QVERIFY(drawing.why().startsWith(str("Width:")));
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(!drawing.outline());
        type(drawing, "width", 0);
        QVERIFY(drawing.why().startsWith(str("Width:")));
        QCOMPARE(number(drawing, "width"), 100.0); // the last one that was right
        type(drawing, "width", 60);
        QCOMPARE(drawing.why(), QString());
        type(drawing, "radius", -1);
        QVERIFY(drawing.why().startsWith(str("Corner radius:")));
        // 50 high, so 25 is possible and nothing above it.
        type(drawing, "radius", 25);
        QCOMPARE(drawing.why(), QString());
        QVERIFY(madeBy(drawing).startsWith(str("draw.rectangle")));
        type(drawing, "radius", 26);
        QCOMPARE(drawing.why(), str("The corner radius can be at most half of the shorter side."));
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(isFrom(drawing.outline(), {0, 0}, {60, 50})); // shown as it can be

        Drawing polygon = start(Shape::Polygon);
        for (const double wrong : {2.0, 3.5, 10001.0}) {
            type(polygon, "vertices", wrong);
            QVERIFY(polygon.why().startsWith(str("Corners:")));
        }
        type(polygon, "vertices", 10000);
        QCOMPARE(polygon.why(), QString());
        Drawing star = start(Shape::Star);
        for (const double wrong : {0.0, 99.5}) {
            type(star, "inner", wrong);
            QVERIFY(star.why().startsWith(str("Inner radius:")));
        }
    }

    void tooSmallIsNothing() {
        // Above zero, but no size that anybody could type.
        Drawing drawing = start(Shape::Rectangle);
        drawing.press({{10, 20}});
        drawing.moveTo({{40, 20 + 1e-9}});
        QVERIFY(number(drawing, "height") > 0.0);
        QCOMPARE(madeBy(drawing), str("nothing"));
        drawing.moveTo({{40, 21}});
        QVERIFY(madeBy(drawing).startsWith(str("draw.rectangle")));
    }

    void givesUp() {
        Drawing drawing = start(Shape::Rectangle);
        QVERIFY(!drawing.giveUp());
        QVERIFY(!drawing.takeBackPoint());
        type(drawing, "x", 7);
        QVERIFY(!drawing.takeBackPoint()); // there is none
        QVERIFY(drawing.giveUp());
        QVERIFY(!drawing.isTyped(0));
        QVERIFY(!drawing.giveUp());
        type(drawing, "y", std::nullopt);
        QVERIFY(drawing.giveUp());
        QCOMPARE(drawing.why(), QString());
        // The numbers are those from before the mouse came.
        drawing.press({{10, 20}});
        drawing.moveTo({{40, 60}});
        QVERIFY(drawing.giveUp());
        QVERIFY(!drawing.isBegun());
        QCOMPARE(number(drawing, "width"), 100.0);
        QCOMPARE(number(drawing, "height"), 50.0);
        drawing.press({{10, 20}});
        QVERIFY(drawing.takeBackPoint());
        QVERIFY(!drawing.isBegun());
    }

    // ---- Arcs

    // From (0, 0) to (60, 0), through a third place. It comes out as put there, and what the
    // command makes is what is shown.
    void arcsByMouse_data() {
        QTest::addColumn<double>("x");
        QTest::addColumn<double>("y");
        QTest::addColumn<double>("radius");
        QTest::addColumn<double>("sweep");
        QTest::newRow("half, above") << 30.0 << 30.0 << 30.0 << -180.0;
        QTest::newRow("half, below") << 30.0 << -30.0 << 30.0 << 180.0;
        QTest::newRow("short, above") << 30.0 << 10.0 << 50.0 << -73.739795;
        QTest::newRow("short, below") << 30.0 << -10.0 << 50.0 << 73.739795;
        QTest::newRow("long, above") << 30.0 << 90.0 << 50.0 << -286.260205;
        QTest::newRow("long, below") << 30.0 << -90.0 << 50.0 << 286.260205;
        QTest::newRow("beside the end") << 80.0 << 40.0 << 50.0 << -286.260205;
    }
    void arcsByMouse() {
        QFETCH(double, x);
        QFETCH(double, y);
        QFETCH(double, radius);
        QFETCH(double, sweep);
        for (const double turn : {0.0, 33.0, 180.0, 271.5}) {
            const auto turned = [&](geom::Vec2 at) {
                return geom::Vec2{100, 50} + geom::Transform::rotationDegrees(turn)(at);
            };
            Drawing drawing = start(Shape::Arc);
            QVERIFY(!drawing.press({turned({0, 0})}));
            drawing.moveTo({turned({60, 0})});
            // Its way, but no arc yet.
            QVERIFY(drawing.outline());
            QCOMPARE(madeBy(drawing), str("nothing"));
            QVERIFY(!drawing.press({turned({60, 0})}));
            QCOMPARE(madeBy(drawing), str("nothing"));
            drawing.moveTo({turned({x, y})});
            QVERIFY(std::abs(number(drawing, "radius") - radius) < 1e-9);
            QCOMPARE(drawing.sizeText(), str("R %1 mm").arg(radius));
            QVERIFY(drawing.press({turned({x, y})}));
            const auto call = drawing.call();
            QVERIFY(call);
            QCOMPARE(call->command, str("draw.arc"));
            QVERIFY(std::abs(call->args[str("sweep")].toDouble() - sweep) < 1e-5);
            QVERIFY(isNear(call->outline->start(), turned({0, 0})));
            QVERIFY(isNear(call->outline->end(), turned({60, 0})));
            QVERIFY(std::abs(call->outline->length() -
                             radius * std::abs(sweep) * std::numbers::pi / 180.0) < 1e-4);
        }
    }

    void arcsByNumbers() {
        Drawing drawing = start(Shape::Arc);
        type(drawing, "x", 10);
        type(drawing, "y", 20);
        QVERIFY(!drawing.outline());
        type(drawing, "end-x", 70);
        type(drawing, "end-y", 20);
        QVERIFY(drawing.outline());
        QCOMPARE(madeBy(drawing), str("nothing"));
        type(drawing, "radius", 29.9);
        QVERIFY(drawing.why().contains(str("half of the distance")));
        QCOMPARE(madeBy(drawing), str("nothing"));
        type(drawing, "radius", 0);
        QVERIFY(!drawing.why().isEmpty());
        type(drawing, "radius", 30);
        QVERIFY(drawing.why().isEmpty());
        // Short and counter-clockwise, so below the way to the right.
        QVERIFY(isFrom(drawing.call()->outline, {10, -10}, {70, 20}));
        type(drawing, "radius", 50);
        QVERIFY(isFrom(drawing.call()->outline, {10, 10}, {70, 20}));
        drawing.made();
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(!drawing.outline());
    }

    // The mouse chooses one of the four.
    void arcsOfATypedRadius() {
        Drawing drawing = start(Shape::Arc);
        drawing.press({{0, 0}});
        drawing.press({{60, 0}});
        QCOMPARE(drawing.nextNumber(), fieldOf(drawing, "radius"));
        type(drawing, "radius", 50);
        drawing.moveTo({{30, 1}});
        QVERIFY(isFrom(drawing.call()->outline, {0, 0}, {60, 10}));
        drawing.moveTo({{30, -1}});
        QVERIFY(isFrom(drawing.call()->outline, {0, -10}, {60, 0}));
        drawing.moveTo({{30, 300}});
        QVERIFY(isFrom(drawing.call()->outline, {-20, 0}, {80, 90}));
        drawing.moveTo({{30, -300}});
        QVERIFY(isFrom(drawing.call()->outline, {-20, -90}, {80, 0}));
        QCOMPARE(number(drawing, "radius"), 50.0);
    }

    void arcsRoundTheRadius() {
        Drawing drawing = start(Shape::Arc);
        drawing.press({{0, 0}});
        drawing.moveTo({{60.04, 0.03}, 10.0});
        QCOMPARE(number(drawing, "end-x"), 60.0);
        QCOMPARE(number(drawing, "end-y"), 0.0);
        drawing.press({{60.24, 0.0}});
        drawing.moveTo({{30, 12.345}, 10.0});
        QCOMPARE(number(drawing, "radius") * 10.0, std::round(number(drawing, "radius") * 10.0));
        // Rounded down, half a circle would not reach.
        drawing.moveTo({{30.1, 30.1}, 10.0});
        QVERIFY(drawing.call());
        QCOMPARE(number(drawing, "radius"), 30.12);
        QVERIFY(isNear(drawing.call()->outline->end(), {60.24, 0}));

        // The hand has not moved since the end, so it does not say where the arc bends.
        for (const double off : {0.04, -0.04}) {
            Drawing still = start(Shape::Arc);
            still.press({{0, 0}, 10.0});
            still.press({{60 + off, off}, 10.0});
            QCOMPARE(madeBy(still), str("nothing"));
            type(still, "radius", 50);
            QVERIFY(isFrom(still.call()->outline, {0, -10}, {60, 0}));
        }
    }

    void arcsStepByStep() {
        Drawing drawing = start(Shape::Arc);
        drawing.press({{10, 10}});
        // Where it began is no end.
        drawing.press({{10, 10}});
        drawing.moveTo({{40, 10}});
        QCOMPARE(number(drawing, "end-x"), 40.0);
        drawing.press({{40, 10}});
        drawing.moveTo({{25, 25}});
        QVERIFY(drawing.call());
        // On the line between the ends there is no arc, and the click makes none.
        drawing.moveTo({{30, 10}});
        QCOMPARE(madeBy(drawing), str("nothing"));
        drawing.moveTo({{90, 10}});
        QCOMPARE(madeBy(drawing), str("nothing"));
        drawing.moveTo({{25, 25}});
        const auto again = drawing.ifRefused();
        QVERIFY(again && again->call());
        type(drawing, "radius", 100);
        QVERIFY(drawing.takeBackPoint());
        QVERIFY(drawing.isBegun() && !drawing.isAnyTyped());
        QCOMPARE(number(drawing, "end-x"), 25.0); // follows again
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(!drawing.ifRefused());
        QVERIFY(drawing.takeBackPoint());
        QVERIFY(!drawing.isBegun());
        QVERIFY(!drawing.takeBackPoint());

        // With the end typed the next click is for the bend already.
        drawing.press({{0, 0}});
        type(drawing, "end-x", 60);
        type(drawing, "end-y", 0);
        QVERIFY(drawing.press({{30, 30}}));
        QVERIFY(isFrom(drawing.call()->outline, {0, 0}, {60, 30}));

        // Also if it was typed before the start was clicked. The next arc has its own end.
        for (const bool isMade : {true, false}) {
            Drawing typed = start(Shape::Arc);
            type(typed, "end-x", 60);
            type(typed, "end-y", 0);
            QVERIFY(!typed.press({{0, 0}}));
            QVERIFY(typed.why().isEmpty());
            QVERIFY(typed.press({{30, 30}}));
            if (isMade)
                typed.made();
            else
                QVERIFY(typed.giveUp());
            QVERIFY(typed.nextNumber() != fieldOf(typed, "radius"));
            // Numbers alone don't go to the side that the mouse chose for the last one.
            Drawing numbers = typed;
            type(numbers, "x", 0);
            type(numbers, "y", 0);
            type(numbers, "end-x", 60);
            type(numbers, "end-y", 0);
            type(numbers, "radius", 50);
            QVERIFY(isFrom(numbers.call()->outline, {0, -10}, {60, 0}));
            QVERIFY(!typed.press({{0, 0}}));
            QVERIFY(!typed.press({{0, 40}}));
            typed.moveTo({{20, 20}});
            QVERIFY(isFrom(typed.call()->outline, {0, 0}, {20, 40}));
        }

        // An end that is no number is none.
        Drawing wrong = start(Shape::Arc);
        wrong.press({{0, 0}});
        wrong.type(fieldOf(wrong, "end-x"), std::nullopt);
        QVERIFY(!wrong.press({{60, 5}}));
        type(wrong, "end-x", 50);
        wrong.moveTo({{70, 10}});
        QCOMPARE(number(wrong, "end-y"), 10.0);
    }

    void arcsAsFlatAsCanBe() {
        for (const double x : {1500.0, 1000.0, 1.0}) {
            Drawing drawing = start(Shape::Arc);
            drawing.press({{1234.567, 2345.678}});
            drawing.press({{1234.567 + 2.0 * x, 45.678}});
            type(drawing, "radius", 1e8);
            const auto call = drawing.call();
            QVERIFY(call);
            QVERIFY(geom::distance(call->outline->start(), {1234.567, 2345.678}) <
                    geom::tol::kSamePoint);
            QVERIFY(geom::distance(call->outline->end(), {1234.567 + 2.0 * x, 45.678}) <
                    geom::tol::kSamePoint);
            type(drawing, "radius", 1.1e8);
            QVERIFY(drawing.why().contains(str("at most")));
            QCOMPARE(madeBy(drawing), str("nothing"));
        }
        // By mouse it is no arc then.
        Drawing drawing = start(Shape::Arc);
        drawing.press({{0, 0}});
        drawing.press({{1000, 0}});
        drawing.moveTo({{500, 1e-4}});
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(drawing.why().isEmpty());
        drawing.moveTo({{500, 0.01}});
        QVERIFY(drawing.call());
    }

    // Worked out from nothing but the numbers that are sent, in more digits than the tool has.
    void arcsEndWhereTheyWerePut() {
        using Wide = long double;
        struct Place {
            Wide x, y;
            Wide to(geom::Vec2 other) const { return std::hypot(x - other.x, y - other.y); }
        };
        Wide worstEnd = 0.0, worstBend = 0.0;
        int count = 0;
        const auto check = [&](const Drawing& drawing, geom::Vec2 from, geom::Vec2 to,
                               std::optional<geom::Vec2> bend) {
            const auto call = drawing.call();
            if (!call)
                return false;
            ++count;
            // As it arrives at the other side.
            const QJsonObject args =
                QJsonDocument::fromJson(QJsonDocument(call->args).toJson()).object();
            const QJsonArray centre = args[str("centre")].toArray();
            const Place middle{centre[0].toDouble(), centre[1].toDouble()};
            const Wide radius = args[str("radius")].toDouble();
            const Wide first = args[str("start")].toDouble();
            const Wide sweep = args[str("sweep")].toDouble();
            const auto on = [&](Wide degrees) {
                const Wide turn = degrees * std::numbers::pi_v<Wide> / 180.0L;
                return Place{middle.x + radius * std::cos(turn),
                             middle.y + radius * std::sin(turn)};
            };
            worstEnd = std::max({worstEnd, on(first).to(from), on(first + sweep).to(to),
                                 Wide(geom::distance(call->outline->start(), from)),
                                 Wide(geom::distance(call->outline->end(), to))});
            if (!bend)
                return true;
            worstBend = std::max(worstBend, std::abs(middle.to(*bend) - radius));
            // On the way that it goes, not on the rest of the circle.
            const Wide at = std::atan2(bend->y - middle.y, bend->x - middle.x) * 180.0L /
                            std::numbers::pi_v<Wide>;
            Wide way = std::fmod(sweep > 0 ? at - first : first - at, 360.0L);
            if (way < 0)
                way += 360.0L;
            return way < std::abs(sweep);
        };
        for (const double chord : {1e-4, 0.01, 1.0, 37.3, 1000.0, 5000.0, 1e5})
            for (const double turn : {0.0, 45.0, 90.0, 123.4, 180.0, 269.99, 359.0})
                for (const geom::Vec2 from : {geom::Vec2{0, 0}, geom::Vec2{1234.567, -987.654}}) {
                    const geom::Vec2 along = geom::directionDegrees(turn);
                    const geom::Vec2 to = from + chord * along;
                    const geom::Vec2 up = geom::perpendicular(along);
                    for (const double side : {1.0, -1.0}) {
                        // From nearly straight to nearly a full circle.
                        for (const double height : {1e-3, 0.1, 0.4999, 0.5, 0.5001, 3.0, 1000.0})
                            for (const double beside : {0.0, 0.3, 0.5}) {
                                const geom::Vec2 bend =
                                    from + (beside * chord) * along + (side * height * chord) * up;
                                Drawing drawing = start(Shape::Arc);
                                drawing.press({from});
                                drawing.press({to});
                                drawing.moveTo({bend});
                                // Through a bend up to 100 m away. An arc of 100 km misses it by
                                // 2e-5 mm, which is no matter.
                                const bool isNearby = height * chord <= 1e5;
                                QVERIFY(check(drawing, from, to,
                                              isNearby ? std::optional(bend) : std::nullopt));
                            }
                        for (const double radius :
                             {0.5 * chord, 0.5 * chord + 1e-9, 0.7 * chord, 1e3 * chord, 1e7, 1e8})
                            for (const double height : {0.1, 5.0}) {
                                if (radius < 0.5 * chord)
                                    continue;
                                Drawing drawing = start(Shape::Arc);
                                drawing.press({from});
                                drawing.press({to});
                                type(drawing, "radius", radius);
                                drawing.moveTo(
                                    {from + 0.5 * chord * along + side * height * chord * up});
                                QVERIFY(check(drawing, from, to, std::nullopt));
                            }
                    }
                }
        qInfo("%d arcs, ends at most %.3Lg mm off, bends %.3Lg mm", count, worstEnd, worstBend);
        QVERIFY(worstEnd < geom::tol::kSamePoint);
        QVERIFY(worstBend < geom::tol::kSamePoint);
    }

    // The same numbers make the same arc, whoever comes first.
    void arcsInAnyOrder() {
        const std::vector<std::pair<const char*, double>> all{
            {"x", 10.5}, {"y", 20}, {"end-x", 70}, {"end-y", -5.25}, {"radius", 44}};
        std::vector<std::size_t> order{0, 1, 2, 3, 4};
        QString wanted[2];
        do {
            for (const bool isBegun : {false, true}) {
                Drawing drawing = start(Shape::Arc);
                if (isBegun)
                    drawing.press({{300, 300}});
                for (const std::size_t i : order)
                    type(drawing, all[i].first, all[i].second);
                if (isBegun)
                    drawing.moveTo({{40, 200}}); // to the left of the way
                QVERIFY(drawing.why().isEmpty());
                const auto call = drawing.call();
                QVERIFY(call);
                QVERIFY(isNear(call->outline->start(), {10.5, 20}));
                QVERIFY(isNear(call->outline->end(), {70, -5.25}));
                if (wanted[isBegun].isEmpty())
                    wanted[isBegun] = madeBy(drawing);
                QCOMPARE(madeBy(drawing), wanted[isBegun]);
            }
        } while (std::ranges::next_permutation(order).found);
    }

    // What was typed is taken back, so nothing is said about it any more.
    void arcsForgetARadiusThatWasTooLarge() {
        for (const bool isEscaped : {true, false}) {
            Drawing drawing = start(Shape::Arc);
            drawing.press({{0, 0}});
            drawing.press({{60, 0}});
            type(drawing, "radius", 2e8);
            QVERIFY(!drawing.why().isEmpty());
            QVERIFY(isEscaped ? drawing.giveUp() : drawing.takeBackPoint());
            QVERIFY(!drawing.isAnyTyped());
            QCOMPARE(drawing.why(), QString());
        }
        Drawing drawing = start(Shape::Arc);
        type(drawing, "radius", 2e8);
        QVERIFY(drawing.giveUp());
        QCOMPARE(drawing.why(), QString());
    }

    // The line through both ends lies between two sides, and says nothing about either.
    void arcsKeepTheirSideOnTheLine() {
        Drawing drawing = start(Shape::Arc);
        drawing.press({{0, 0}});
        drawing.press({{60, 0}});
        type(drawing, "radius", 50);
        for (const double side : {0.5, -0.5}) {
            drawing.moveTo({{90, side}});
            const QString before = madeBy(drawing);
            drawing.moveTo({{90, 0}});
            QCOMPARE(madeBy(drawing), before);
        }
    }

    // One number is enough for the next one, which bends as the last one did.
    void arcsAreMadeAgain() {
        Drawing drawing = start(Shape::Arc);
        drawing.press({{0, 0}});
        drawing.press({{60, 0}});
        drawing.moveTo({{30, 10}});
        QVERIFY(isFrom(drawing.call()->outline, {0, 0}, {60, 10}));
        drawing.made();
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(!drawing.outline());
        type(drawing, "y", 60);
        type(drawing, "end-y", 60);
        QVERIFY(isFrom(drawing.call()->outline, {0, 60}, {60, 70}));
        // Too far for the radius that it has.
        type(drawing, "end-x", 101);
        QVERIFY(drawing.why().contains(str("half of the distance")));
        QCOMPARE(madeBy(drawing), str("nothing"));
        // The mouse begins from nothing.
        QVERIFY(drawing.giveUp());
        drawing.press({{0, 0}});
        drawing.press({{60, 0}});
        QCOMPARE(madeBy(drawing), str("nothing"));
    }

    // Near half a circle a little less radius is a lot less bend.
    void arcsStayUnderTheMouse() {
        double worst = 0.0;
        double worstAt = 0.0;
        for (int height = 5; height <= 1500; ++height) {
            Drawing drawing = start(Shape::Arc);
            drawing.press({{0, 0}, 1.0});
            drawing.press({{801, 0}, 1.0});
            drawing.moveTo({{400.5, 1.0 * height}, 1.0}); // one step is one pixel
            const double top = drawing.outline()->bounds().max.y;
            if (std::abs(top - height) > worst) {
                worst = std::abs(top - height);
                worstAt = height;
            }
        }
        qInfo("%.1f pixels beside the mouse, at a height of %.0f", worst, worstAt);
        QVERIFY(worst < 3.0);
    }

    // Wherever the mouse is, and whoever said where the ends are. The radius stays as round as that
    // allows.
    void arcsStayUnderTheMouseEverywhere() {
        for (const double perMm : {0.1, 1.0, 10.0, 100.0}) {
            double worst = 0.0;
            int count = 0, round = 0;
            for (const double turn : {0.0, 33.0, 90.0, 201.7})
                for (const double chord : {3.0, 40.0, 333.0, 801.0})
                    for (const bool isTyped : {false, true})
                        for (int i = 0; i < 20; ++i)
                            for (int j = -30; j <= 30; ++j) {
                                const geom::Vec2 along = geom::directionDegrees(turn);
                                const geom::Vec2 from{17.31 / perMm, -5.77 / perMm};
                                const geom::Vec2 to = from + chord / perMm * along;
                                const geom::Vec2 mouse =
                                    from + ((0.12 * i - 0.7) * chord / perMm) * along +
                                    ((0.04 * j + 0.0013) * chord / perMm) *
                                        geom::perpendicular(along);
                                Drawing drawing = start(Shape::Arc);
                                drawing.press({from, perMm});
                                if (isTyped) {
                                    type(drawing, "end-x", to.x);
                                    type(drawing, "end-y", to.y);
                                } else {
                                    drawing.press({to, perMm});
                                }
                                drawing.moveTo({mouse, perMm});
                                const auto call = drawing.call();
                                if (!call)
                                    continue; // on the line
                                const QJsonArray centre = call->args[str("centre")].toArray();
                                const double radius = call->args[str("radius")].toDouble();
                                const double off =
                                    std::abs(std::hypot(mouse.x - centre[0].toDouble(),
                                                        mouse.y - centre[1].toDouble()) -
                                             radius) *
                                    perMm;
                                worst = std::max(worst, off);
                                ++count;
                                round +=
                                    std::abs(radius * perMm - std::round(radius * perMm)) < 1e-6;
                            }
            qInfo("%g steps in a mm: %d arcs, at most %.2f steps beside the mouse, %d%% round",
                  perMm, count, worst, 100 * round / count);
            QVERIFY(count > 30000);
            QVERIFY(worst <= 1.0 + 1e-6);
            QVERIFY(round > count / 2);
        }
    }

    // A radius above the most is given up, and does not come back with the next arc.
    void arcsAreNotMadeAgainTooLarge() {
        double most = 0.0, worst = 0.0;
        for (int turn = 0; turn < 360; turn += 7) {
            const geom::Vec2 end = 1000.0 * geom::directionDegrees(turn);
            Drawing drawing = start(Shape::Arc);
            drawing.press({{0, 0}});
            drawing.press({end});
            drawing.moveTo({0.5 * end + 0.1 * geom::perpendicular(end)});
            drawing.made();
            type(drawing, "radius", 1e9);
            QCOMPARE(madeBy(drawing), str("nothing"));
            QVERIFY(drawing.giveUp());
            type(drawing, "x", 1);
            const auto call = drawing.call();
            if (!call)
                continue;
            most = std::max(most, call->args[str("radius")].toDouble());
            worst = std::max({worst, geom::distance(call->outline->start(), {1, 0}),
                              geom::distance(call->outline->end(), end)});
        }
        qInfo("radius up to %g, ends at most %g mm off", most, worst);
        QVERIFY(most <= 1e8);
        QVERIFY(worst < geom::tol::kSamePoint);
    }

    // The next one from a single number, on each of the four ways that the last one may have gone.
    void arcsAreMadeAgainOnAllWays() {
        for (const bool isTyped : {false, true})
            for (const double height : {10.0, -10.0, 90.0, -90.0}) {
                Drawing drawing = start(Shape::Arc);
                drawing.press({{0, 0}});
                drawing.press({{60, 0}});
                if (isTyped)
                    type(drawing, "radius", 50);
                drawing.moveTo({{30, height}});
                const geom::Bounds last = drawing.call()->outline->bounds();
                const auto refused = drawing.ifRefused();
                drawing.made();
                // Refused, it is there again with all it had.
                QVERIFY(refused && refused->call() && refused->isEndSet());
                type(drawing, "y", 0.0);
                QVERIFY(drawing.call());
                QVERIFY(isFrom(drawing.call()->outline, last.min, last.max));
                // Again by numbers, and again after that one.
                drawing.made();
                QCOMPARE(madeBy(drawing), str("nothing"));
                type(drawing, "end-x", 60);
                QVERIFY(isFrom(drawing.call()->outline, last.min, last.max));
                // Given up, it does not come by itself, nor with the mouse.
                QVERIFY(drawing.giveUp());
                QVERIFY(!drawing.outline());
                QVERIFY(!drawing.press({{5, 5}}));
                drawing.moveTo({{45, 5}});
                QCOMPARE(madeBy(drawing), str("nothing"));
            }
    }

    // On the line the side stays also if the ends or the radius are typed there, but not from one
    // end to another one.
    void arcsForgetTheirSideWithTheEnd() {
        Drawing drawing = start(Shape::Arc);
        drawing.press({{0, 0}});
        drawing.press({{60, 0}});
        type(drawing, "radius", 50);
        drawing.moveTo({{30, 1}});
        drawing.moveTo({{30, 0}});
        QVERIFY(isFrom(drawing.call()->outline, {0, 0}, {60, 10}));
        type(drawing, "radius", 34);
        QVERIFY(isFrom(drawing.call()->outline, {0, 0}, {60, 18}));
        QVERIFY(drawing.takeBackPoint());
        drawing.press({{60, 0}});
        type(drawing, "radius", 50);
        QVERIFY(isFrom(drawing.call()->outline, {0, -10}, {60, 0}));
        // Without a typed radius the line is no arc, as before.
        QVERIFY(drawing.takeBackPoint());
        drawing.press({{60, 0}});
        drawing.moveTo({{30, 1}});
        drawing.moveTo({{30, 0}});
        QCOMPARE(madeBy(drawing), str("nothing"));
    }

    // Everything that a person can do, in no order at all. What is offered can always be made, and
    // nothing is said about numbers that nobody typed.
    void arcsWhateverHappens() {
        std::mt19937 dice(23);
        const auto roll = [&](std::size_t sides) { return std::size_t(dice()) % sides; };
        const std::vector<double> places{0, 30, 60, 1000, -45.5, 3e8};
        const std::vector<double> radii{1e-3, 30, 50, 1e8, 1.1e8, 1e9, 1e300};
        int calls = 0, refusals = 0;
        for (int run = 0; run < 3000; ++run) {
            Drawing drawing = start(Shape::Arc);
            for (int step = 0; step < 40; ++step) {
                const geom::Vec2 at{places[roll(5)], places[roll(5)]};
                const double perMm = roll(2) ? 0.0 : 1.0;
                switch (roll(8)) {
                case 0:
                case 1:
                    if (drawing.press({at, perMm}) && drawing.call())
                        drawing.made();
                    break;
                case 2:
                    drawing.moveTo({at, perMm});
                    break;
                case 3:
                    drawing.type(roll(4), places[roll(6)]);
                    break;
                case 4:
                    type(drawing, "radius", radii[roll(7)]);
                    break;
                case 5:
                    drawing.takeBackPoint();
                    break;
                case 6:
                    drawing.giveUp();
                    break;
                default:
                    if (const auto again = drawing.ifRefused(); drawing.call()) {
                        drawing.made();
                        if (again && roll(2))
                            drawing = *again;
                    }
                }
                const auto call = drawing.call();
                refusals += !drawing.why().isEmpty();
                if (!drawing.isAnyTyped())
                    QCOMPARE(drawing.why(), QString());
                if (!call)
                    continue;
                ++calls;
                QVERIFY(drawing.why().isEmpty());
                QVERIFY(drawing.isBegun() || drawing.isAnyTyped());
                const std::vector<double>& n = drawing.numbers();
                QVERIFY(call->args[str("radius")].toDouble() <= 1e8);
                QVERIFY(geom::distance(call->outline->start(), {n[0], n[1]}) <
                        geom::tol::kSamePoint);
                QVERIFY(geom::distance(call->outline->end(), {n[2], n[3]}) < geom::tol::kSamePoint);
                QVERIFY(drawing.outline()->bounds().min.x == call->outline->bounds().min.x);
            }
        }
        qInfo("%d arcs offered, %d times it said why not", calls, refusals);
        QVERIFY(calls > 1000 && refusals > 1000);
    }

    // What comes back after a refusal is what was sent, and only an arc has places of clicks in it.
    void comesBackAsItWas() {
        const auto isSame = [](const Drawing& a, const Drawing& b) {
            return a.numbers() == b.numbers() && madeBy(a) == madeBy(b) &&
                   madeBy(a) != str("nothing") && a.isAnyTyped() == b.isAnyTyped() &&
                   a.isBegun() == b.isBegun() && a.isEndSet() == b.isEndSet();
        };
        // One that is drawn with the mouse is quickly drawn again.
        for (const Shape shape :
             {Shape::Rectangle, Shape::Ellipse, Shape::Circle, Shape::Polygon}) {
            Drawing drawing = start(shape);
            drawing.type(0, 50);
            drawing.press({{10, 10}});
            drawing.moveTo({{40, 50}});
            QVERIFY(drawing.call());
            QVERIFY(!drawing.ifRefused());
            // But not one that was typed.
            Drawing byNumbers = start(shape);
            byNumbers.type(0, 50);
            byNumbers.type(1, 60);
            byNumbers.type(2, 70);
            if (shape == Shape::Rectangle || shape == Shape::Ellipse)
                byNumbers.type(3, 80);
            auto again = byNumbers.ifRefused();
            QVERIFY(again && isSame(*again, byNumbers));
            again->type(0, 7);
            again->takeBack(0, 50);
            QCOMPARE(madeBy(*again), madeBy(byNumbers));
        }
        // By length and angle, or by where the point is, with the mouse in between or not.
        for (const Shape shape : {Shape::Line, Shape::Curve}) {
            for (const bool isPolar : {false, true}) {
                Drawing drawing = start(shape);
                drawing.press({{10.123, 10}});
                const std::size_t field = isPolar ? fieldOf(drawing, "length") : 0;
                drawing.type(field, 60);
                drawing.moveTo({{30, 40}});
                drawing.press({{30, 40}});
                drawing.moveTo({{80, 90}});
                drawing.press({{80, 90}});
                drawing.moveTo({{100, 20}});
                auto again = drawing.ifRefused();
                QVERIFY(again && isSame(*again, drawing));
                again = again->ifRefused();
                QVERIFY(again && isSame(*again, drawing));
                // The next point is the mouse's again.
                const std::vector<double> before = again->numbers();
                again->type(field, 7);
                QVERIFY(again->numbers() != before);
                again->takeBack(field, 60);
                QCOMPARE(again->numbers(), before);
                QCOMPARE(madeBy(*again), madeBy(drawing));
            }
        }
        // Typed or clicked, each number of an arc, also with a refusal after the other.
        for (int typed = 0; typed < 16; ++typed) {
            Drawing drawing = start(Shape::Arc);
            const double exact = 10.0 + 1.0 / 3.0;
            const double numbers[] = {15.5, 25.5, 85.5, 45.5};
            const auto type = [&](std::size_t from) {
                for (std::size_t i = from; i < from + 2; ++i)
                    if (typed & (1 << i))
                        drawing.type(i, numbers[i]);
            };
            type(0);
            drawing.press({{exact, exact}});
            type(2);
            if (!drawing.isEndSet())
                drawing.press({{70 + exact, exact}});
            QVERIFY(drawing.isEndSet());
            drawing.moveTo({{50, 90}});
            for (int refusal = 0; refusal < 3; ++refusal) {
                auto again = drawing.ifRefused();
                QVERIFY(again && isSame(*again, drawing));
                for (std::size_t i = 0; i < 4; ++i) {
                    const double shown = std::round(again->numbers()[i] * 1000.0) / 1000.0;
                    again->type(i, 7);
                    again->takeBack(i, shown);
                    again->moveTo({{51, 91}});
                    again->moveTo({{50, 90}});
                    QCOMPARE(again->numbers()[i], drawing.numbers()[i]);
                    QCOMPARE(madeBy(*again), madeBy(drawing));
                }
                drawing = *again;
            }
        }
    }

    // The place of a text too, if it came back typed.
    void undoneNumberOfARefusedText() {
        Drawing drawing = written("Ab");
        drawing.type(0, 50);
        drawing.moveTo({{100, 80}});
        auto again = drawing.ifRefused();
        QVERIFY(again);
        QCOMPARE(again->numbers()[0], 50.0);
        again->type(0, 7);
        again->takeBack(0, 50);
        QCOMPARE(again->numbers()[0], 50.0);
    }

    // The number of a refused text holds against the mouse again, as before the refusal, and only
    // until the text is made or given up.
    void undoneNumberHoldsAgain() {
        Drawing drawing = written("Ab");
        drawing.type(0, 50);
        drawing.moveTo({{100, 80}});
        auto again = drawing.ifRefused();
        QVERIFY(again);
        again->type(0, 7);
        again->takeBack(0, 50);
        QVERIFY(again->isTyped(0));
        again->moveTo({{120, 90}});
        QCOMPARE(again->numbers()[0], 50.0);
        QCOMPARE(again->numbers()[1], 90.0);
        // Y was the mouse's when it was refused, and is so again.
        again->type(1, 5);
        again->takeBack(1, 90);
        QVERIFY(!again->isTyped(1));
        again->moveTo({{130, 95}});
        QCOMPARE(again->numbers()[1], 95.0);

        for (const bool isMade : {true, false}) {
            Drawing next = *again;
            if (isMade)
                next.made();
            else
                QVERIFY(next.giveUp());
            next.type(0, 7);
            next.takeBack(0, 50);
            QVERIFY(!next.isTyped(0));
            next.moveTo({{140, 95}});
            QCOMPARE(next.numbers()[0], 140.0);
        }
    }

    // Backspace takes the end of an arc and its radius away, and with them what was typed there.
    void takenBackEndIsNotTypedAgain() {
        Drawing drawing = start(Shape::Arc);
        drawing.press({{60, 40}});
        drawing.press({{110, 40}});
        drawing.moveTo({{85, 65}});
        drawing.type(4, 40);
        auto again = drawing.ifRefused();
        QVERIFY(again);
        QVERIFY(again->takeBackPoint());
        QVERIFY(!again->press({{110, 40}}));
        again->moveTo({{85, 65}});
        again->type(4, 70);
        again->takeBack(4, 40);
        QVERIFY(!again->isTyped(4));
        again->moveTo({{85, 65}});
        QCOMPARE(again->numbers()[4], 25.0);
    }

    // Whatever came back typed is afterwards as if it had not been typed over, also if the mouse
    // begins in between what came back by numbers.
    void typedOverAndTakenBackIsNothing_data() {
        QTest::addColumn<int>("shape");
        QTest::addColumn<int>("clicks");
        for (const Shape shape : {Shape::Rectangle, Shape::Circle, Shape::Ellipse, Shape::Polygon,
                                  Shape::Star, Shape::Arc, Shape::Text})
            for (const int clicks : {0, 1})
                QTest::addRow("%s, %d clicks", toolOf(shape).name, clicks) << int(shape) << clicks;
    }
    void typedOverAndTakenBackIsNothing() {
        QFETCH(int, shape);
        QFETCH(int, clicks);
        const Shape is = Shape(shape);
        Drawing drawing = is == Shape::Text ? written("Ab") : start(is);
        const double numbers[] = {50.123456789, 60, 70, 80, 90};
        // The last one is left to what it was, so that a click does not make it at once.
        const std::size_t typed = is == Shape::Arc ? 5 : is == Shape::Circle ? 2 : 3;
        for (std::size_t i = 0; i < typed; ++i)
            drawing.type(i, numbers[i]);
        if (is == Shape::Circle)
            drawing.moveTo({{300, 200}});
        auto again = drawing.ifRefused();
        QVERIFY(again);
        if (clicks > 0)
            again->press({{10, 10}});
        for (const Drawing::Pointer& mouse :
             {Drawing::Pointer{{200, 170}}, Drawing::Pointer{{-150, -130}}})
            for (std::size_t i = 0; i < typed; ++i) {
                again->moveTo(mouse);
                const std::vector<double> before = again->numbers();
                const QString made = madeBy(*again);
                QVERIFY(again->isTyped(i));
                QCOMPARE(before[i], numbers[i]);
                again->type(i, 7);
                again->takeBack(i, numbers[i]);
                QVERIFY(again->isTyped(i));
                QCOMPARE(again->numbers()[i], numbers[i]);
                QCOMPARE(again->numbers(), before);
                QCOMPARE(madeBy(*again), made);
            }
    }

    // Every field, by numbers alone.
    void anyFieldTypedOverAndTakenBack() {
        for (const Shape shape : {Shape::Rectangle, Shape::Circle, Shape::Ellipse, Shape::Polygon,
                                  Shape::Star, Shape::Arc, Shape::Text}) {
            Drawing drawing = shape == Shape::Text ? written("Ab") : start(shape);
            const double numbers[] = {50.125, 60, 70, 40, 12};
            const std::size_t fields = drawing.numbers().size();
            for (std::size_t i = 0; i < fields; ++i)
                drawing.type(i, i < 5 ? numbers[i] : 33.0);
            if (shape == Shape::Arc)
                drawing.type(4, 40);
            auto again = drawing.ifRefused();
            QVERIFY(again);
            const std::vector<double> before = again->numbers();
            const QString made = madeBy(*again);
            QVERIFY2(made != str("nothing") || shape == Shape::Text, toolOf(shape).name);
            for (std::size_t i = 0; i < fields; ++i) {
                for (const std::optional<double> over :
                     {std::optional(5.0), std::optional<double>()}) {
                    again->type(i, over);
                    again->takeBack(i, before[i]);
                    QVERIFY(again->isTyped(i) && !again->isWrong(i));
                    QCOMPARE(again->numbers(), before);
                    QCOMPARE(madeBy(*again), made);
                }
            }
        }
    }

    // Typed over and taken back is as if that had never been, whatever happens before and between.
    void takenBackWhateverHappens() {
        std::mt19937 dice(42);
        const auto roll = [&](std::size_t sides) { return std::size_t(dice()) % sides; };
        const Shape shapes[] = {Shape::Rectangle, Shape::Circle, Shape::Ellipse, Shape::Polygon,
                                Shape::Star,      Shape::Arc,    Shape::Arc,     Shape::Text};
        const double usual[] = {50, 60, 120, 60, 40, 33};
        const auto place = [&] {
            return Drawing::Pointer{{10.0 * double(roll(20)), 10.0 * double(roll(20)) + 3.0},
                                    roll(2) ? 0.0 : 1.0};
        };
        int compared = 0, clicked = 0, ofEnds = 0;
        for (int run = 0; run < 40000; ++run) {
            const Shape shape = shapes[roll(8)];
            Drawing drawing = shape == Shape::Text ? written("Ab") : start(shape);
            const std::size_t fields = drawing.numbers().size();
            // Some typed, the rest by the mouse, before or after.
            if (roll(2))
                drawing.press(place());
            for (std::size_t i = 0; i < fields; ++i)
                if (roll(3))
                    drawing.type(i, shape == Shape::Arc || i < 3 ? usual[i] : 30.0);
            drawing.moveTo(place());
            if (shape == Shape::Arc && drawing.isBegun() && !drawing.isEndSet())
                drawing.press(place());
            drawing.moveTo(place());
            auto again = drawing.ifRefused();
            if (!again)
                continue;
            std::vector<bool> isNoted;
            for (std::size_t i = 0; i < fields; ++i)
                isNoted.push_back(drawing.isTyped(i) && !drawing.isWrong(i));
            const std::vector<double> sent = drawing.numbers();
            const std::size_t field = roll(fields);
            const auto happens = [&](std::vector<Drawing*> all) {
                const std::size_t what = roll(5);
                const Drawing::Pointer at = place();
                const std::size_t other = (field + 1 + roll(fields - 1)) % fields;
                bool isGoingOn = true;
                for (Drawing* one : all) {
                    const bool isEnd = one->isEndSet();
                    if (what == 0 && one->press(at)) {
                        isGoingOn = false;
                    } else if (what == 1) {
                        one->moveTo(at);
                    } else if (what == 2) {
                        one->type(other, 45.0);
                    } else if (what == 3 && one->takeBackPoint()) {
                        for (std::size_t i = isEnd ? 2 : 0; i < fields; ++i)
                            isNoted[i] = false;
                    } else if (what == 4 && shape == Shape::Text) {
                        Drawing next = start(shape);
                        next.type(other, 45.0);
                        one->typeAsIn(next);
                        isNoted[other] = false;
                    }
                }
                clicked += what == 0;
                return isGoingOn;
            };
            bool isGoingOn = true;
            for (std::size_t i = roll(4); i > 0 && isGoingOn; --i)
                isGoingOn = happens({&*again});
            if (!isGoingOn || !isNoted[field])
                continue;
            Drawing left = *again;
            left.type(field, sent[field]);
            Drawing over = left;
            // With no number a click chooses no end, and that is another way to go.
            const bool isNumber = roll(3) > 0;
            over.type(field, isNumber ? std::optional(35.0) : std::nullopt);
            for (std::size_t i = isNumber ? roll(3) : 0; i > 0 && isGoingOn; --i)
                isGoingOn = happens({&left, &over});
            if (!isGoingOn || !isNoted[field])
                continue;
            over.takeBack(field, sent[field]);
            const Drawing::Pointer at = place();
            left.moveTo(at);
            over.moveTo(at);
            ++compared;
            ofEnds += left.isEndSet();
            const QByteArray which = QByteArray(toolOf(shape).name) + ' ' +
                                     QByteArray::number(int(field)) + ", run " +
                                     QByteArray::number(run);
            QVERIFY2(over.isTyped(field) && !over.isWrong(field), which);
            QVERIFY2(over.numbers()[field] == sent[field], which);
            // An arc without an end has no radius yet, and shows the last one there was.
            const bool hasRadius =
                shape != Shape::Arc || left.isEndSet() || !left.isBegun() || left.isTyped(4);
            for (std::size_t i = 0; i < fields; ++i)
                if (i != 4 || hasRadius)
                    QVERIFY2(over.numbers()[i] == left.numbers()[i], which);
            QVERIFY2(over.isBegun() == left.isBegun(), which);
            QVERIFY2(over.isEndSet() == left.isEndSet(), which);
            QVERIFY2(madeBy(over) == madeBy(left), which);
            for (std::size_t i = 0; i < fields; ++i)
                QVERIFY2(over.isTyped(i) == left.isTyped(i), which);
        }
        qInfo() << compared << "compared," << clicked << "clicks," << ofEnds << "with a chosen end";
        QVERIFY(compared > 5000 && ofEnds > 500);
    }

    // X was sent as 50. The field shows the mouse at 100 when 60 is typed for the next text, then
    // the first one is refused. Nobody typed 100.
    void numberTypedMeanwhileIsNotTheOneSent() {
        Drawing drawing = written("Ab");
        drawing.type(0, 50);
        auto again = drawing.ifRefused();
        QVERIFY(again);
        Drawing next = start(Shape::Text);
        next.moveTo({{100, 80}});
        next.type(0, 60);
        again->typeAsIn(next);
        QCOMPARE(again->numbers()[0], 60.0);
        again->takeBack(0, 100);
        again->moveTo({{200, 170}});
        QVERIFY(!again->isTyped(0));
        QCOMPARE(again->numbers()[0], 200.0);
    }

    // Both ends typed is an end, no matter how the second one came to be typed.
    void takenBackEndIsChosenAsATypedOne() {
        for (const bool isTakenBack : {false, true}) {
            Drawing drawing = start(Shape::Arc);
            const double numbers[] = {50, 60, 120, 60, 40};
            for (std::size_t i = 0; i < 5; ++i)
                drawing.type(i, numbers[i]);
            QVERIFY(drawing.call());
            auto again = drawing.ifRefused();
            QVERIFY(again);
            again->type(2, std::nullopt); // is no number yet
            again->press({{50, 60}});
            QVERIFY(!again->isEndSet());
            if (isTakenBack)
                again->takeBack(2, 120);
            else
                again->type(2, 120);
            QVERIFY2(again->isEndSet(), isTakenBack ? "taken back" : "typed");
        }
    }

    // A point that was still being typed is not a part of the line that was sent. An undone number
    // of it is the mouse's, in both ways to say it.
    void undonePointOfARefusedLine() {
        for (const Shape shape : {Shape::Line, Shape::Curve}) {
            for (const char* name : {"x", "length"}) {
                Drawing drawing = start(shape);
                drawing.press({{10, 10}});
                drawing.press({{60, 10}});
                drawing.moveTo({{60, 40}});
                type(drawing, name, 25);
                const QString made = madeBy(drawing);
                QVERIFY(made != str("nothing"));
                auto again = drawing.ifRefused();
                QVERIFY(again);
                QCOMPARE(madeBy(*again), made);
                QVERIFY(again->isTyped(fieldOf(*again, name)));
                // One way, then the other one, then the first: never both at once.
                type(*again, name, 7);
                again->takeBack(fieldOf(*again, name), 25);
                QVERIFY(!again->isAnyTyped());
                QCOMPARE(number(*again, "x"), 60.0);
                QCOMPARE(number(*again, "y"), 40.0);
                QCOMPARE(number(*again, "length"), 30.0);
                QCOMPARE(madeBy(*again), made);
            }
        }
    }

    // ---- Point after point

    void linesByMouse() {
        Drawing drawing = start(Shape::Line);
        QVERIFY(!drawing.press({{10, 10}}));
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(!drawing.closesAt());
        drawing.moveTo({{40, 50}});
        QCOMPARE(drawing.sizeText(), QStringLiteral("50 mm, 53.13\u00b0"));
        QVERIFY(isFrom(drawing.outline(), {10, 10}, {40, 50}));
        QCOMPARE(madeBy(drawing), str("nothing")); // nobody has clicked there
        QVERIFY(!drawing.press({{40, 50}}));
        QCOMPARE(madeBy(drawing), str(R"(draw.line {"from":[10,10],"to":[40,50]})"));
        // Twice on the same place is one point, and back to the start is no line.
        QVERIFY(!drawing.press({{40, 50}}));
        QVERIFY(!drawing.press({{10, 10}}));
        QCOMPARE(madeBy(drawing), str(R"(draw.line {"from":[10,10],"to":[40,50]})"));
        QVERIFY(!drawing.press({{70, 10}}));
        QCOMPARE(madeBy(drawing),
                 str(R"(draw.polyline {"closed":false,"points":[[10,10],[40,50],[70,10]]})"));
        QCOMPARE(drawing.closesAt(), std::optional(geom::Vec2{10, 10}));
        QVERIFY(drawing.press({{10, 10}}));
        const auto call = drawing.call();
        QVERIFY(call && call->outline->closed());
        QCOMPARE(call->args.value(str("closed")).toBool(), true);
        QVERIFY(isFrom(call->outline, {10, 10}, {70, 50}));
        // The next one is open again.
        drawing.made();
        drawing.press({{0, 0}});
        drawing.press({{0, 5}});
        drawing.press({{5, 5}});
        QCOMPARE(madeBy(drawing),
                 str(R"(draw.polyline {"closed":false,"points":[[0,0],[0,5],[5,5]]})"));
    }

    void takesBackPoints() {
        Drawing drawing = start(Shape::Line);
        for (const geom::Vec2 at : {geom::Vec2{0, 0}, {10, 0}, {10, 10}})
            drawing.press({at});
        drawing.moveTo({{50, 0}});
        QVERIFY(drawing.takeBackPoint());
        QCOMPARE(madeBy(drawing), str(R"(draw.line {"from":[0,0],"to":[10,0]})"));
        QCOMPARE(number(drawing, "length"), 40.0); // from the point that is the last now
        QVERIFY(drawing.takeBackPoint());
        QCOMPARE(number(drawing, "length"), 50.0);
        QVERIFY(drawing.takeBackPoint());
        QVERIFY(!drawing.isBegun());
        QVERIFY(!drawing.takeBackPoint());
    }

    void linesByNumbers() {
        Drawing drawing = start(Shape::Line);
        QVERIFY(!drawing.isOfUse(fieldOf(drawing, "length")));
        QVERIFY(drawing.isOfUse(fieldOf(drawing, "x")));
        QVERIFY(!drawing.hasTypedPoint());
        type(drawing, "x", 10);
        type(drawing, "y", 20);
        QVERIFY(drawing.hasTypedPoint());
        QVERIFY(!drawing.addPoint());
        QVERIFY(!drawing.hasTypedPoint());
        QVERIFY(drawing.isOfUse(fieldOf(drawing, "length")));
        // 50 upwards, and then 30 on in the same direction.
        type(drawing, "length", 50);
        type(drawing, "angle", 90);
        QVERIFY(isFrom(drawing.outline(), {10, 20}, {10, 70}));
        drawing.addPoint();
        type(drawing, "length", 30);
        QCOMPARE(number(drawing, "angle"), 90.0);
        drawing.addPoint();
        // The other way to say it takes the place of the first one.
        type(drawing, "length", 5);
        QCOMPARE(number(drawing, "y"), 105.0);
        type(drawing, "x", 60);
        QCOMPARE(number(drawing, "y"), 105.0); // as it was shown
        type(drawing, "y", 100);
        QVERIFY(!drawing.isTyped(fieldOf(drawing, "length")));
        QCOMPARE(number(drawing, "length"), 50.0);
        QCOMPARE(number(drawing, "angle"), 0.0);
        drawing.addPoint();
        const auto call = drawing.call();
        QVERIFY(call);
        const auto segments = call->outline->segments();
        QCOMPARE(segments.size(), std::size_t{3});
        QVERIFY(isNear(segments[0].end(), {10, 70}));
        QVERIFY(isNear(segments[1].end(), {10, 100}));
        QVERIFY(isNear(segments[2].end(), {60, 100}));
        // To the first point again.
        type(drawing, "x", 10);
        type(drawing, "y", 20);
        QVERIFY(drawing.addPoint());
        QVERIFY(drawing.call()->outline->closed());
    }

    void numbersAfterTheMouse() {
        // Where the mouse was left says nothing about the next point.
        Drawing drawing = start(Shape::Line);
        drawing.press({{0, 0}});
        drawing.moveTo({{30, 40}});
        type(drawing, "length", 10);
        type(drawing, "angle", 0);
        drawing.addPoint();
        QVERIFY(isFrom(drawing.outline(), {0, 0}, {10, 0}));
        type(drawing, "length", 5);
        QCOMPARE(number(drawing, "angle"), 0.0);
        drawing.addPoint();
        QVERIFY(isNear(drawing.call()->outline->end(), {15, 0}));
    }

    void lengthWithTheMouse() {
        Drawing drawing = start(Shape::Line);
        drawing.press({{0, 0}});
        type(drawing, "length", 10);
        drawing.moveTo({{30, 40}});
        drawing.press({{30, 40}});
        QVERIFY(isNear(drawing.call()->outline->end(), {6, 8}));
        type(drawing, "angle", 0);
        drawing.moveTo({{6, 28}}); // 20 away
        drawing.press({{6, 28}});
        QVERIFY(isNear(drawing.call()->outline->end(), {26, 8}));
        // Neither holds for the next one.
        drawing.press({{1, 2}});
        QVERIFY(isNear(drawing.call()->outline->end(), {1, 2}));
        type(drawing, "length", 0);
        QVERIFY(drawing.why().startsWith(str("Length:")));
        QVERIFY(!drawing.press({{90, 90}}));
        QVERIFY(!drawing.addPoint());
        QCOMPARE(madeBy(drawing), str("nothing"));
    }

    void curves() {
        Drawing drawing = start(Shape::Curve);
        drawing.press({{0, 0}});
        drawing.pull({{0, 10}});
        QVERIFY(drawing.handle());
        QVERIFY(isNear(drawing.handle()->first, {0, -10}));
        QVERIFY(isNear(drawing.handle()->second, {0, 10}));
        drawing.moveTo({{30, 0}});
        drawing.press({{30, 0}});
        QVERIFY(!drawing.handle()); // a corner
        QCOMPARE(madeBy(drawing),
                 str(R"(draw.curve {"closed":false,"points":[[0,0],[0,10],[30,0],[30,0]]})"));
        drawing.press({{60, 0}});
        QCOMPARE(madeBy(drawing), str(R"(draw.curve {"closed":false,"points":)"
                                      R"([[0,0],[0,10],[30,0],[30,0],[40,0],[50,0],[60,0]]})"));
        // It comes to the first point against the handle there.
        QVERIFY(drawing.press({{0, 0}}));
        const auto call = drawing.call();
        QVERIFY(call->outline->closed());
        QCOMPARE(call->args.value(str("points")).toArray().size(), 10);
        QVERIFY(isNear(call->outline->segments().back().control2(), {0, -10}));
    }

    void twoPointsClose() {
        // One that is bent has room inside, one of two straight pieces has not.
        Drawing drawing = start(Shape::Curve);
        drawing.press({{0, 0}});
        drawing.press({{30, 0}});
        QVERIFY(!drawing.closesAt());
        drawing.pull({{30, 20}});
        QVERIFY(drawing.closesAt());
        QVERIFY(drawing.press({{0, 0}}));
        QVERIFY(drawing.call()->outline->closed());
    }

    void pullsOnlyCurves() {
        Drawing drawing = start(Shape::Line);
        drawing.press({{0, 0}});
        drawing.pull({{0, 10}});
        QVERIFY(!drawing.handle());
        Drawing curve = start(Shape::Curve);
        curve.pull({{0, 10}}); // nothing to bend yet
        QVERIFY(!curve.isBegun());
    }

    // ---- The settings

    void remembers() {
        const DrawTool& polygon = toolOf(Shape::Polygon);
        QCOMPARE(rememberedNumbers(polygon), (std::vector<double>{0, 0, 50, 6, 90}));
        rememberNumbers(polygon, {5, 6, 70.5, 8, 22.5});
        QCOMPARE(rememberedNumbers(polygon), (std::vector<double>{0, 0, 70.5, 8, 22.5}));
        // The radius of a star is another one.
        QCOMPARE(rememberedNumbers(toolOf(Shape::Star)),
                 (std::vector<double>{0, 0, 50, 40, 5, 90}));
        // Someone wrote nonsense into the file.
        for (const char* wrong : {"many", "2", "nan", "-7", "1e300"}) {
            QSettings().setValue(str("draw/polygon-vertices"), str(wrong));
            QCOMPARE(rememberedNumbers(polygon)[3], 6.0);
        }
        // A corner radius is not kept.
        const DrawTool& rectangle = toolOf(Shape::Rectangle);
        rememberNumbers(rectangle, {1, 2, 30, 40, 5});
        QCOMPARE(rememberedNumbers(rectangle), (std::vector<double>{0, 0, 30, 40, 0}));
        QSettings().setValue(str("draw/rectangle-radius"), 5);
        QCOMPARE(rememberedNumbers(rectangle), (std::vector<double>{0, 0, 30, 40, 0}));
    }

    // With a wrong number there is no new point, so a drag has nothing to bend.
    void bendsNoOtherPoint() {
        Drawing curve = start(Shape::Curve);
        QVERIFY(!curve.press({{10, 10}, 10}));
        curve.moveTo({{50, 10}, 10});
        type(curve, "x", std::nullopt);
        QVERIFY(!curve.press({{50, 10}, 10}));
        curve.pull({{60, 30}, 10});
        QVERIFY(!curve.handle());
        // Nor does one on the first point, as long as two straight pieces would be all.
        QVERIFY(curve.giveUp());
        curve.press({{0, 0}});
        curve.press({{30, 0}});
        QVERIFY(!curve.press({{0, 0}}));
        curve.pull({{0, 20}});
        QVERIFY(!curve.handle());
        // On the last point once more is how to bend it later.
        QVERIFY(!curve.press({{30, 0}}));
        curve.pull({{30, 20}});
        QVERIFY(curve.handle());
    }

    void goesOnIfRefused() {
        Drawing line = start(Shape::Line);
        for (const geom::Vec2 at : {geom::Vec2{0, 0}, {10, 0}, {10, 10}})
            line.press({at});
        QVERIFY(line.press({{0, 0}}));
        const auto again = line.ifRefused();
        line.made();
        QVERIFY(!line.isBegun());
        // Open again, so that it can be changed, and closed with another click.
        QVERIFY(again && again->isBegun());
        QCOMPARE(madeBy(*again),
                 str(R"(draw.polyline {"closed":false,"points":[[0,0],[10,0],[10,10]]})"));
        QVERIFY(Drawing(*again).press({{0, 0}}));

        Drawing typed = start(Shape::Circle);
        type(typed, "x", 100);
        QVERIFY(typed.ifRefused()->isTyped(0));
        QCOMPARE(madeBy(*typed.ifRefused()), madeBy(typed));
        // One that was dragged would only stick to the mouse.
        typed.press({{0, 0}});
        QVERIFY(!typed.ifRefused());
    }

    void textAlongALine() {
        Drawing drawing = start(Shape::CurveText);
        const auto first = line("v1", {straight({0, 0}, {5, 0}), straight({0, 0}, {90, 0})}, 1);
        const auto second = line("v2", {straight({0, 50}, {90, 50})});
        // Without words there is nothing to place, and without a line no place for them.
        QVERIFY(drawing.press({{1, 2}, 0.0, first}));
        QVERIFY(!drawing.lettersWanted());
        QCOMPARE(madeBy(drawing), str("nothing"));
        drawing = start(Shape::CurveText);
        Lettering words{.text = str("AB"), .family = str("Plain"), .style = str("Bold")};
        drawing.write(words);
        drawing.moveTo({{1, 2}, 10.0});
        QVERIFY(!drawing.lettersWanted() && !drawing.line());
        QCOMPARE(drawing.why(), QString());
        QCOMPARE(madeBy(drawing), str("nothing"));

        drawing.moveTo({{1, 2}, 10.0, first});
        QCOMPARE(drawing.line(), std::optional(first));
        const auto wanted = drawing.lettersWanted();
        QVERIFY(wanted && wanted->along);
        QCOMPARE(wanted->text, str("AB"));
        QCOMPARE(wanted->em, 50.0);
        QVERIFY(wanted->along->line == *first);
        QVERIFY(!drawing.letters());
        drawing.setLetters(block(*wanted));
        QVERIFY(!drawing.lettersWanted());
        // They are where they stand already.
        QVERIFY(drawing.letters() && drawing.letters()->at == geom::Vec2(0, 0));
        QCOMPARE(drawing.sizeText(), QString());
        QVERIFY(!drawing.isBegun() && !drawing.outline());

        // The line stays while the numbers are tried, and each number asks for other letters.
        drawing.moveTo({{300, 300}, 10.0});
        drawing.pointerLeft();
        QVERIFY(drawing.letters());
        type(drawing, "distance", 2.0);
        type(drawing, "offset", -3.5);
        type(drawing, "size", 20.0);
        type(drawing, "letter-spacing", 10.0);
        words.side = doc::CurveSide::Right;
        words.align = doc::TextAlign::Right;
        drawing.write(words);
        const auto changed = drawing.lettersWanted();
        QVERIFY(changed && changed->along);
        QCOMPARE(changed->along->distance, 2.0);
        QCOMPARE(changed->along->offset, -3.5);
        QVERIFY(changed->along->side == doc::CurveSide::Right);
        QCOMPARE(madeBy(drawing),
                 str(R"(draw.curvetext {"align":"right","along":"v1","contour":1,)"
                     R"("distance":2,"em":20,"family":"Plain","italic":false,)"
                     R"("letter_spacing":0.1,"offset":-3.5,"side":"right","style":"Bold",)"
                     R"("text":"AB","weight":400})"));

        // Those of one line are never seen at another one.
        drawing.setLetters(block(*changed));
        QVERIFY(drawing.letters());
        drawing.moveTo({{1, 50}, 10.0, second});
        QVERIFY(!drawing.letters() && drawing.lettersWanted());
        QVERIFY(madeBy(drawing).contains(str(R"("along":"v2","contour":0)")));
        drawing.moveTo({{1, 2}, 10.0, first});
        QVERIFY(drawing.letters());

        // It is gone from the sheet.
        drawing.setLine({});
        QVERIFY(!drawing.letters() && !drawing.lettersWanted());
        QCOMPARE(madeBy(drawing), str("nothing"));
    }

    void whatCannotGoAlongALine() {
        Drawing drawing = start(Shape::CurveText);
        const auto on = line("v1", {straight({0, 0}, {9, 0})});
        drawing.moveTo({{1, 0}, 10.0, on});
        drawing.write({.text = str("A\nB"), .family = str("Plain")});
        QVERIFY(drawing.why().contains(str("line break")));
        QVERIFY(!drawing.lettersWanted());
        QCOMPARE(madeBy(drawing), str("nothing"));

        drawing.write({.text = str("AB"), .family = str("Plain")});
        QCOMPARE(drawing.why(), QString());
        auto refused = std::make_shared<Letters>();
        refused->of = *drawing.lettersWanted();
        refused->refused = str("Too long.");
        drawing.setLetters(refused);
        QCOMPARE(drawing.why(), str("Too long."));
        QCOMPARE(madeBy(drawing), str("nothing"));
        // That says nothing about another line, nor about shorter letters.
        drawing.moveTo({{1, 0}, 10.0, line("v2", {straight({0, 0}, {900, 0})})});
        QCOMPARE(drawing.why(), QString());
        drawing.moveTo({{1, 0}, 10.0, on});
        QCOMPARE(drawing.why(), str("Too long."));
        type(drawing, "size", 2.0);
        QCOMPARE(drawing.why(), QString());
        QVERIFY(madeBy(drawing).startsWith(str("draw.curvetext")));

        // More segments than the host takes: said before anybody clicks.
        geom::ContourBuilder many({0, 0});
        for (std::size_t i = 0; i <= doc::kMostCurveSegments; ++i)
            many.lineTo({double(i + 1), double(i % 2)});
        drawing.moveTo({{1, 0}, 10.0, line("v3", {*many.open()})});
        QVERIFY(!drawing.lettersWanted() && !drawing.letters());
        QVERIFY2(drawing.why().contains(str("more than 5000 segments")), qPrintable(drawing.why()));
        QCOMPARE(madeBy(drawing), str("nothing"));
        drawing.moveTo({{1, 0}, 10.0, line("v1", {straight({0, 0}, {77, 0})})});
        QCOMPARE(drawing.why(), QString());
    }

    void textByMouse() {
        Drawing drawing = start(Shape::Text);
        // There is nothing to place yet.
        QVERIFY(!drawing.lettersWanted());
        drawing.press({{1, 2}});
        QCOMPARE(madeBy(drawing), str("nothing"));
        drawing = written(" \n ");
        QVERIFY(!drawing.lettersWanted());
        QCOMPARE(madeBy(drawing), str("nothing"));

        drawing = written("A\nB");
        type(drawing, "size", 20.0);
        const auto wanted = drawing.lettersWanted();
        QVERIFY(wanted);
        QCOMPARE(wanted->text, str("A\nB"));
        QCOMPARE(wanted->em, 20.0);
        QVERIFY(!drawing.letters());
        drawing.setLetters(block(*wanted));
        QVERIFY(!drawing.lettersWanted());
        QCOMPARE(drawing.sizeText(), QString()); // there is no pointer
        // It follows before there was a click, to round numbers, and is no step that is begun.
        drawing.moveTo({{10.04, 20.06}, 10.0});
        QVERIFY(!drawing.isBegun());
        QVERIFY(drawing.letters() && isNear(drawing.letters()->at, {10, 20.1}));
        QCOMPARE(drawing.sizeText(), QStringLiteral("30 \u00d7 10 mm"));
        QVERIFY(!drawing.outline());
        // One click.
        QVERIFY(drawing.press({{12.5, 20}}));
        QCOMPARE(madeBy(drawing),
                 str(R"(draw.text {"align":"center","at":[12.5,20],"em":20,"family":"Plain",)"
                     R"("italic":false,"letter_spacing":0,"line_spacing":1.2,"style":"Bold",)"
                     R"("text":"A\nB","weight":700})"));
        QVERIFY(isNear(drawing.call()->letters->at, {12.5, 20}));
        // The next text begins with nothing, or a second click would make this one twice.
        const auto again = drawing.ifRefused();
        drawing.made();
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(!drawing.letters() && !drawing.lettersWanted());
        QCOMPARE(drawing.lettering().family, str("Plain"));
        QCOMPARE(number(drawing, "size"), 20.0);
        QVERIFY(again);
        QCOMPARE(again->lettering().text, str("A\nB"));
    }

    void textByNumbers() {
        Drawing drawing = written("A");
        // Without a mouse it is where the numbers say.
        QVERIFY(madeBy(drawing).contains(str(R"("at":[0,0])")));
        type(drawing, "x", 5.5);
        drawing.moveTo({{100, 200}});
        QVERIFY(madeBy(drawing).contains(str(R"("at":[5.5,200])")));
        // The edge of the picture is no place that anybody chose.
        drawing.pointerLeft();
        QVERIFY(madeBy(drawing).contains(str(R"("at":[5.5,0])")));
        type(drawing, "letter-spacing", -12.5);
        type(drawing, "line-spacing", 150.0);
        QVERIFY(madeBy(drawing).contains(str(R"("letter_spacing":-0.125,"line_spacing":1.5)")));
        // Nor does typing bring the place back.
        QVERIFY(madeBy(drawing).contains(str(R"("at":[5.5,0])")));
        type(drawing, "line-spacing", 0.0);
        QCOMPARE(madeBy(drawing), str("nothing"));
        QVERIFY(drawing.why().startsWith(str("From line to line:")));
        QVERIFY(!drawing.lettersWanted());
        // Giving up is about the numbers. What was written took longer.
        drawing.moveTo({{100, 200}});
        QVERIFY(drawing.giveUp());
        QCOMPARE(drawing.lettering().text, str("A"));
        QVERIFY(madeBy(drawing).contains(str(R"("at":[100,200])")));
        QVERIFY(!drawing.giveUp());
        QCOMPARE(drawing.lettering().text, str("A"));
    }

    // They are made in a thread, so they may be those of a moment ago.
    void textBeforeItsLetters() {
        Drawing drawing = written("A");
        const auto first = block(*drawing.lettersWanted());
        drawing.setLetters(first);
        type(drawing, "size", 80.0);
        QCOMPARE(drawing.letters()->letters, first);
        QCOMPARE(drawing.lettersWanted()->em, 80.0);
        QVERIFY(drawing.call()); // the host knows what it says
        // A font without the letter.
        auto none = std::make_shared<Letters>();
        none->of = *drawing.lettersWanted();
        drawing.setLetters(none);
        QCOMPARE(drawing.why(), str("The text has no visible letter."));
        none = std::make_shared<Letters>(*none);
        none->refused = str("It has no A.");
        drawing.setLetters(none);
        QCOMPARE(drawing.why(), str("It has no A."));
        QVERIFY(!drawing.letters() && !drawing.lettersWanted());
        QCOMPARE(madeBy(drawing), str("nothing"));
        // That was about the other text.
        drawing.write(written("B").lettering());
        QCOMPARE(drawing.why(), QString());
        QVERIFY(drawing.call() && drawing.lettersWanted());
        // Letters that come when the text is gone.
        drawing.write({});
        drawing.setLetters(first);
        drawing.write(written("C").lettering());
        QVERIFY(!drawing.letters());
    }

    void textThatIsTooLong() {
        // Each letter is two units of UTF-16, and counts once.
        Lettering much = written("A").lettering();
        much.text = QStringLiteral("\U0001d538").repeated(10000);
        Drawing drawing = start(Shape::Text);
        drawing.write(much);
        QVERIFY(drawing.call() && drawing.lettersWanted());
        much.text += u'A';
        drawing.write(much);
        QCOMPARE(drawing.why(),
                 str("The text can have at most 10000 characters. Draw it in parts."));
        QVERIFY(!drawing.call() && !drawing.lettersWanted());
    }

    // Only the last one of many is made known, nothing is made known after forget(), and the maker
    // may go at any moment.
    void lettersFromTheThread() {
        doc::TextShape shape;
        shape.family = QFontInfo(QFont()).family();
        shape.style = QFontDatabase::styles(shape.family).value(0);
        shape.em = 20.0;
        const auto saying = [&](const QString& words) {
            doc::TextShape one = shape;
            one.text = words;
            return one;
        };
        QStringList made;
        const auto listen = [&](const LetterMaker& maker) {
            connect(&maker, &LetterMaker::made, this,
                    [&](const std::shared_ptr<const Letters>& letters) {
                        QVERIFY(QThread::currentThread() == thread());
                        QCOMPARE(letters->refused, QString());
                        made << letters->of.text;
                    });
        };
        {
            LetterMaker maker;
            listen(maker);
            for (const char* words : {"A", "AB", "ABC", "ABCD"})
                maker.request(saying(str(words)));
            QVERIFY(QTest::qWaitFor([&] { return made.contains(str("ABCD")); }));
            QCOMPARE(made, QStringList{str("ABCD")});
            // The same is not made again, unless it was forgotten.
            made.clear();
            maker.request(saying(str("ABCD")));
            QTest::qWait(100);
            QCOMPARE(made, QStringList{});
            maker.request(saying(str("E").repeated(200)));
            maker.request(saying(str("F")));
            maker.forget();
            maker.request(saying(str("ABCD")));
            QVERIFY(QTest::qWaitFor([&] { return !made.isEmpty(); }));
            QTest::qWait(100);
            QCOMPARE(made, QStringList{str("ABCD")});
        }
        made.clear();
        for (int i = 0; i < 30; ++i) {
            LetterMaker maker;
            listen(maker);
            maker.request(saying(str("AB").repeated(20)));
            maker.request(saying(str("B")));
            QTest::qWait(i % 5);
            made.clear();
        }
        QTest::qWait(20);
        QCOMPARE(made, QStringList{});
    }

    // Nothing else is asked for here: a new request would stop the letters by itself.
    void forgottenLettersAreNotMadeKnown() {
        doc::TextShape shape;
        shape.family = QFontInfo(QFont()).family();
        shape.style = QFontDatabase::styles(shape.family).value(0);
        shape.em = 20.0;
        shape.text = str("Hamburgefonstiv ").repeated(20);
        LetterMaker maker;
        QSignalSpy made(&maker, &LetterMaker::made);
        QElapsedTimer timer;
        timer.start();
        maker.request(shape);
        QVERIFY(QTest::qWaitFor([&] { return !made.isEmpty(); }, 20000));
        const qint64 needed = timer.elapsed();
        made.clear();
        maker.forget();
        maker.request(shape);
        maker.forget();
        QTest::qWait(static_cast<int>(200 + 3 * needed));
        QCOMPARE(made.size(), 0);
        // It still makes letters after that.
        maker.request(shape);
        QVERIFY(QTest::qWaitFor([&] { return !made.isEmpty(); }, 20000));
    }

    // Lines that lie on top of each other, as after the first digit of a line spacing, take
    // minutes here. Neither the next text nor the end of the maker waits for them.
    void lettersThatNobodyWaitsFor() {
        doc::TextShape slow;
        slow.family = QFontInfo(QFont()).family();
        slow.style = QFontDatabase::styles(slow.family).value(0);
        slow.em = 20.0;
        slow.text = (str("Hamburgefonstiv ").repeated(4) + u'\n').repeated(100);
        slow.lineSpacing = 0.01;
        doc::TextShape quick = slow;
        quick.text = str("A");
        QString made;
        LetterMaker maker;
        connect(&maker, &LetterMaker::made, this,
                [&](const std::shared_ptr<const Letters>& letters) { made = letters->of.text; });
        for (const int wait : {0, 50, 500}) {
            made.clear();
            maker.request(slow);
            QTest::qWait(wait);
            QCOMPARE(made, QString());
            maker.request(quick);
            QVERIFY(QTest::qWaitFor([&] { return !made.isEmpty(); }, 5000));
            QCOMPARE(made, str("A"));
        }
        QElapsedTimer timer;
        {
            LetterMaker leaves;
            leaves.request(slow);
            QTest::qWait(500);
            timer.start();
        }
        QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));
    }

    // The same for one long line, where it is the setting of the letters that takes long.
    void longLineThatNobodyWaitsFor() {
        doc::TextShape slow;
        slow.family = QFontInfo(QFont()).family();
        slow.style = QFontDatabase::styles(slow.family).value(0);
        slow.em = 20.0;
        slow.text = str("Hamburgefonstiv ").repeated(625);
        slow.letterSpacing = 0.1;
        slow.lineSpacing = 1.2;
        QVERIFY(doc::charactersIn(slow.text) <= doc::kMostTextCharacters);
        QElapsedTimer timer;
        {
            LetterMaker leaves;
            leaves.request(slow);
            QTest::qWait(300);
            timer.start();
        }
        QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));
    }

    // What the button would make is in sight, also with a size from the last time.
    void makesNothingUnseen() {
        const DrawTool& tool = toolOf(Shape::Circle);
        Drawing circle(tool, {0.0, 0.0, 35.0});
        QVERIFY(circle.outline().has_value() == circle.call().has_value());
        circle.type(0, 100.0);
        QVERIFY(circle.outline() && circle.call());
        QVERIFY(circle.giveUp());
        QVERIFY(circle.outline().has_value() == circle.call().has_value());
    }
};

HOBEL_WIDGET_TEST_MAIN(DrawToolTest)
#include "tst_draw_tool.moc"
