// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "geom/shapes.h"
#include "shell/shape_numbers.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <functional>
#include <numbers>

using namespace hobel;
using namespace hobel::shell;
using doc::Author;
using doc::Session;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

// Of any text: one box, half as wide as the size.
doc::Result<std::vector<geom::Contour>> letters(const doc::TextShape& shape,
                                                const std::function<bool()>&) {
    return std::vector{*geom::rectangleOutline({0.0, 0.0}, 0.5 * shape.em, shape.em, 0.0)};
}

doc::Result<std::vector<geom::Contour>> lettersAlong(const doc::CurveTextShape& shape,
                                                     const std::function<bool()>&) {
    return std::vector{*geom::rectangleOutline(shape.curve.start(), shape.em, shape.em, 0.0)};
}

const doc::Registry& registry() {
    static const doc::Registry r = [] {
        doc::Registry made;
        auto added = addStructureCommands(made);
        for (const auto& add :
             {doc::addDrawCommands, doc::addShapeCommands, doc::addTransformCommands,
              doc::addArrangeCommands, doc::addQueryCommands})
            if (added)
                added = add(made);
        if (added)
            added = addTextCommands(made, letters);
        if (added)
            added = addCurveTextCommands(made, lettersAlong);
        if (!added)
            qFatal("%s", qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// A sheet with one object, v1 at first.
struct Desk {
    Session session{registry(), doc::Project{}};

    explicit Desk(const char* draw, const QString& steps = {}) {
        QJsonObject args = read(draw);
        run("sheet.add", R"({"name":"One","size":[900,900]})");
        const QString command = args.take(str("draw")).toString();
        args.insert(str("on"), layer());
        run(qPrintable(command), args);
        for (const QString& step : steps.split(u'|', Qt::SkipEmptyParts)) {
            QJsonObject change = read(qPrintable(step.section(u' ', 1)));
            change.insert(str("objects"), id());
            run(qPrintable(step.section(u' ', 0, 0)), change);
        }
    }
    static QJsonObject read(const char* json) {
        const QJsonDocument read = QJsonDocument::fromJson(json);
        if (!read.isObject())
            qFatal("no JSON: %s", json);
        return read.object();
    }
    void run(const char* name, const char* json) { run(name, read(json)); }
    void run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Cli);
        if (!reply)
            qFatal("%s: %s", name, qPrintable(reply.error().message));
    }
    const doc::Layer& objects() const { return *session.project().sheets.back()->layers.back(); }
    QString layer() const { return objects().id; }
    QString id() const { return objects().objects.back()->id; }
    QJsonObject object() {
        const auto reply = session.run(str("query.get"), {{str("object"), id()}}, Author::Cli);
        if (!reply)
            qFatal("%s", qPrintable(reply.error().message));
        return reply.value().value[str("object")].toObject();
    }
    std::optional<ShapeNumbers> numbers(QString* why = nullptr) {
        QString reason;
        auto made = ShapeNumbers::of(object(), reason);
        if (made.has_value() != reason.isEmpty())
            qFatal("It has numbers and a reason why not, or neither");
        if (why)
            *why = reason;
        return made;
    }
    void change(const ShapeNumbers::Call& call) {
        QJsonObject args = call.args;
        args.insert(str("object"), id());
        run(qPrintable(call.command), args);
    }
    const geom::Contour& outline() const {
        return std::get<doc::Path>(objects().objects.back()->content).contours.front();
    }
};

// "width 40 height 20 radius -"
QString shown(const ShapeNumbers& shape) {
    QStringList all;
    for (const ShapeNumbers::Number& each : shape.numbers())
        all << str(each.field->name) + u' ' +
                   (each.value ? QString::number(std::round(*each.value * 1e6) / 1e6 + 0.0, 'g', 12)
                               : str("-"));
    return all.join(u' ');
}

using Typed = std::vector<std::optional<double>>;

// "width 50", for the shape
Typed typed(const ShapeNumbers& shape, const char* text) {
    Typed all(shape.numbers().size());
    const QStringList words = str(text).split(u' ', Qt::SkipEmptyParts);
    for (qsizetype i = 0; i + 1 < words.size(); i += 2) {
        const auto numbers = shape.numbers();
        const auto at = std::ranges::find(numbers, words[i], [](const ShapeNumbers::Number& each) {
            return str(each.field->name);
        });
        if (at == numbers.end())
            qFatal("no %s", qPrintable(words[i]));
        all[static_cast<std::size_t>(at - numbers.begin())] = words[i + 1].toDouble();
    }
    return all;
}

constexpr const char* kRectangle =
    R"({"draw":"draw.rectangle","corner":[100,100],"size":[40,20],"radius":2})";
constexpr const char* kCircle = R"({"draw":"draw.circle","centre":[100,100],"radius":10})";
constexpr const char* kEllipse = R"({"draw":"draw.ellipse","centre":[100,100],"radii":[30,10]})";
constexpr const char* kPolygon =
    R"({"draw":"draw.polygon","centre":[100,100],"radius":10,"vertices":5,"angle":20})";
constexpr const char* kStar =
    R"({"draw":"draw.star","centre":[100,100],"outer":10,"inner":4,"tips":5,"angle":20})";
constexpr const char* kText =
    R"({"draw":"draw.text","text":"Ab","family":"Fake","em":20,"at":[100,100]})";

} // namespace

class TestShownNumbers : public QObject {
    Q_OBJECT
private slots:
    void shows_data() {
        QTest::addColumn<QString>("draw");
        QTest::addColumn<QString>("steps");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char* name, const char* draw, const char* steps,
                            const char* expected) {
            QTest::newRow(name) << str(draw) << str(steps) << str(expected);
        };
        row("rectangle", kRectangle, "", "width 40 height 20 radius 2");
        row("rectangle turned", kRectangle, R"(transform.rotate {"angle":37})",
            "width 40 height 20 radius 2");
        row("rectangle scaled", kRectangle, R"(transform.scale {"x":3})",
            "width 120 height 60 radius 6");
        row("rectangle stretched", kRectangle, R"(transform.scale {"x":3,"y":1})",
            "width 120 height 20 radius -");
        // The slanted side is longer than it is high.
        row("rectangle slanted", kRectangle, R"(transform.skew {"x":45})",
            "width 40 height 28.284271 radius -");
        row("circle", kCircle, "", "diameter 20");
        row("circle mirrored and scaled", kCircle,
            R"(transform.mirror {"angle":17}|transform.scale {"x":1.5})", "diameter 30");
        row("circle stretched", kCircle, R"(transform.scale {"x":3,"y":1})", "width 60 height 20");
        row("ellipse", kEllipse, "", "width 60 height 20");
        row("ellipse turned", kEllipse, R"(transform.rotate {"angle":90})", "width 60 height 20");
        row("ellipse made round", kEllipse, R"(transform.scale {"x":1,"y":3})",
            "width 60 height 60");
        row("polygon", kPolygon, "", "radius 10 vertices 5 angle 20");
        row("polygon turned", kPolygon, R"(transform.rotate {"angle":30})",
            "radius 10 vertices 5 angle 50");
        row("polygon turned beyond a turn",
            R"({"draw":"draw.polygon","centre":[9,9],"radius":10,"vertices":5,"angle":350})",
            R"(transform.rotate {"angle":100})", "radius 10 vertices 5 angle 90");
        // Left and right swapped, 20 degrees become 160.
        row("polygon mirrored", kPolygon, R"(transform.mirror {"angle":90})",
            "radius 10 vertices 5 angle 160");
        row("polygon mirrored and turned", kPolygon,
            R"(transform.mirror {"angle":90}|transform.rotate {"angle":-60})",
            "radius 10 vertices 5 angle 100");
        row("polygon stretched", kPolygon, R"(transform.scale {"x":3,"y":1})",
            "radius - vertices 5 angle -");
        row("star", kStar, "", "radius 10 inner 40 tips 5 angle 20");
        row("star scaled", kStar, R"(transform.scale {"x":0.5})",
            "radius 5 inner 40 tips 5 angle 20");
        row("star slanted", kStar, R"(transform.skew {"y":10})",
            "radius - inner 40 tips 5 angle -");
        row("text", kText, "", "size 20 letter-spacing 0 line-spacing 120");
        row("text scaled", kText, R"(transform.scale {"x":2}|transform.rotate {"angle":10})",
            "size 40 letter-spacing 0 line-spacing 120");
        row("text stretched", kText, R"(transform.scale {"x":2,"y":1})",
            "size - letter-spacing 0 line-spacing 120");
    }
    void shows() {
        QFETCH(QString, draw);
        QFETCH(QString, steps);
        QFETCH(QString, expected);
        Desk desk(qPrintable(draw), steps);
        const auto shape = desk.numbers();
        QVERIFY(shape);
        QCOMPARE(shape->id(), desk.id());
        QCOMPARE(shown(*shape), expected);
        QCOMPARE(shape->whyOff().isEmpty(),
                 !expected.contains(u'-' + str(" ")) && !expected.endsWith(str(" -")));
        // Nothing typed, or what is there already, changes nothing.
        QString why;
        QVERIFY(!shape->call(Typed(shape->numbers().size()), {}, why));
        QCOMPARE(why, QString());
        Typed same;
        for (const auto& each : shape->numbers())
            same.push_back(each.value);
        QVERIFY(!shape->call(same, {}, why));
        QCOMPARE(why, QString());
    }

    // One number after the other: it becomes as typed and all others stay.
    void changesOnlyThat_data() { shows_data(); }
    void changesOnlyThat() {
        QFETCH(QString, draw);
        QFETCH(QString, steps);
        QFETCH(QString, expected);
        Desk desk(qPrintable(draw), steps);
        const std::size_t count = desk.numbers()->numbers().size();
        for (std::size_t i = 0; i < count; ++i) {
            const auto before = *desk.numbers();
            if (!before.numbers()[i].value)
                continue;
            Typed wanted(count);
            wanted[i] = *before.numbers()[i].value + 7.0;
            QString why;
            const auto call = before.call(wanted, {}, why);
            QVERIFY2(call, qPrintable(why));
            const auto predicted = before.after(*call);
            desk.change(*call);
            const auto now = *desk.numbers();
            QCOMPARE(shown(now), shown(predicted));
            for (std::size_t j = 0; j < count; ++j) {
                const auto should = j == i ? wanted[i] : before.numbers()[j].value;
                QCOMPARE(now.numbers()[j].value.has_value(), should.has_value());
                if (should)
                    QVERIFY(std::abs(*now.numbers()[j].value - *should) < 1e-6);
            }
        }
    }

    // Together with how far it is turned already it is more than a turn, which no command takes.
    void anglesBeyondATurn() {
        Desk desk(kPolygon, str(R"(transform.rotate {"angle":-100})"));
        for (const double angle : {350.0, -355.0}) {
            const auto before = *desk.numbers();
            Typed wanted(before.numbers().size());
            wanted.back() = angle;
            QString why;
            const auto call = before.call(wanted, {}, why);
            QVERIFY2(call, qPrintable(why));
            desk.change(*call);
            const double now = *desk.numbers()->numbers().back().value;
            QVERIFY(std::abs(std::remainder(now - angle, 360.0)) < 1e-6);
        }
    }

    // What is said is what is on the sheet, seen from the outline.
    void saysWhatIsThere_data() {
        QTest::addColumn<QString>("steps");
        QTest::newRow("drawn") << QString();
        QTest::newRow("turned") << str(R"(transform.rotate {"angle":200})");
        QTest::newRow("mirrored") << str(R"(transform.mirror {"angle":31})");
        QTest::newRow("all") << str(
            R"(transform.scale {"x":2.5}|transform.mirror {"angle":31}|)"
            R"(transform.rotate {"angle":-77}|transform.move {"by":[5,9]})");
    }
    void saysWhatIsThere() {
        QFETCH(QString, steps);
        const auto check = [](const Desk& desk, double radius, double angle) {
            const geom::Contour& outline = desk.outline();
            geom::Vec2 middle;
            const double count = double(outline.segments().size());
            for (const geom::Segment& each : outline.segments())
                middle = middle + (1.0 / count) * each.start();
            // Some corner is there.
            const geom::Vec2 tip =
                middle + radius * geom::Vec2{std::cos(angle * std::numbers::pi / 180.0),
                                             std::sin(angle * std::numbers::pi / 180.0)};
            return std::ranges::any_of(outline.segments(), [&](const geom::Segment& each) {
                return geom::distance(each.start(), tip) < 1e-6;
            });
        };
        for (const char* draw : {kPolygon, kStar}) {
            Desk desk(draw, steps);
            const auto shape = *desk.numbers();
            QVERIFY(check(desk, *shape.numbers().front().value, *shape.numbers().back().value));
            QString why;
            desk.change(*shape.call(typed(shape, "radius 33 angle 10"), {}, why));
            QVERIFY(check(desk, 33.0, 10.0));
        }
        Desk desk(R"({"draw":"draw.rectangle","corner":[100,100],"size":[40,20]})", steps);
        const auto shape = *desk.numbers();
        QString why;
        desk.change(*shape.call(typed(shape, "width 70"), {}, why));
        const auto lengthOf = [&](std::size_t i) {
            const geom::Segment& side = desk.outline().segments()[i];
            return geom::distance(side.start(), side.end());
        };
        QVERIFY(std::abs(std::max(lengthOf(0), lengthOf(1)) - 70.0) < 1e-6);
        QVERIFY(std::abs(std::min(lengthOf(0), lengthOf(1)) - *shape.numbers()[1].value) < 1e-6);
    }

    void sendsOnlyWhatIsNew() {
        const auto send = [](const char* draw, const char* steps, const char* numbers) {
            Desk desk(draw, str(steps));
            const auto shape = *desk.numbers();
            QString why;
            const auto call = shape.call(typed(shape, numbers), {}, why);
            if (!call)
                return why;
            return call->command + u' ' +
                   QString::fromUtf8(QJsonDocument(call->args).toJson(QJsonDocument::Compact));
        };
        QCOMPARE(send(kRectangle, "", "width 50 height 20"),
                 str(R"(shape.rectangle {"width":50})"));
        QCOMPARE(send(kCircle, "", "diameter 50"), str(R"(shape.ellipse {"rx":25,"ry":25})"));
        QCOMPARE(send(kEllipse, "", "height 50"), str(R"(shape.ellipse {"ry":25})"));
        QCOMPARE(send(kPolygon, "", "vertices 7"), str(R"(shape.polygon {"vertices":7})"));
        // The inner corners follow the tips.
        QCOMPARE(send(kStar, "", "radius 20"), str(R"(shape.star {"inner":8,"outer":20})"));
        QCOMPARE(send(kStar, "", "radius 20 inner 50"),
                 str(R"(shape.star {"inner":10,"outer":20})"));
        QCOMPARE(send(kStar, "", "inner 50"), str(R"(shape.star {"inner":5})"));
        QCOMPARE(send(kText, "", "line-spacing 150 letter-spacing -5"),
                 str(R"(shape.text {"letter_spacing":-0.05,"line_spacing":1.5})"));
        QCOMPARE(send(kText, R"(transform.scale {"x":2})", "size 100"),
                 str(R"(shape.text {"em":50})"));
        // The command takes no more than a turn.
        QCOMPARE(send(kPolygon, R"(transform.mirror {"angle":90})", "angle -300"),
                 str(R"(shape.polygon {"angle":120})"));
    }

    void saysWhatIsWrong() {
        const auto wrong = [](const char* draw, const char* numbers) {
            Desk desk(draw);
            const auto shape = *desk.numbers();
            QString why;
            return shape.call(typed(shape, numbers), {}, why) ? str("fine") : why;
        };
        QCOMPARE(wrong(kRectangle, "width 0"), str("Width: This needs a number above 0."));
        QVERIFY(wrong(kPolygon, "vertices 2").contains(str("from 3 to")));
        QVERIFY(wrong(kPolygon, "vertices 5.5").contains(str("whole number")));
        QVERIFY(wrong(kStar, "inner 100").contains(str("from 1 to 99")));
        QCOMPARE(wrong(kRectangle, "radius 10"), str("fine"));
        QCOMPARE(wrong(kRectangle, "radius 10.1"),
                 str("The corner radius can be at most half of the shorter side."));
        QVERIFY(
            wrong(kRectangle, "height 3").startsWith(str("That is too small for the corners.")));
        QCOMPARE(wrong(kRectangle, "height 3 radius 1.5"), str("fine"));
    }

    // Half of the shorter side is the most, also where turning and scaling lost the last digits.
    void fullyRound() {
        for (int angle = 1; angle < 360; angle += 7) {
            Desk desk(kRectangle, str(R"(transform.scale {"x":%1}|transform.rotate {"angle":%2})")
                                      .arg(1.0 + angle / 97.0)
                                      .arg(angle));
            const auto shape = *desk.numbers();
            QString why;
            const auto call =
                shape.call(typed(shape, "width 33.3 height 11.1 radius 5.55"), {}, why);
            QVERIFY2(call, qPrintable(why));
            desk.change(*call);
            QCOMPARE(shown(*desk.numbers()), str("width 33.3 height 11.1 radius 5.55"));
        }
        // The height stays as it was drawn, and only the radius is worked out.
        for (int percent = 101; percent < 400; ++percent) {
            Desk desk(kRectangle, str(R"(transform.scale {"x":%1})").arg(percent / 100.0));
            const auto shape = *desk.numbers();
            Typed wanted(shape.numbers().size());
            wanted.back() = percent / 10.0;
            QString why;
            const auto call = shape.call(wanted, {}, why);
            QVERIFY2(call, qPrintable(why));
            desk.change(*call);
            QVERIFY(std::abs(*desk.numbers()->numbers().back().value - percent / 10.0) < 1e-6);
        }
    }

    // The numbers typed are those on the sheet and the command gets those from before the matrix.
    // Whatever was lost on the way there, half the side stays allowed.
    void halfTheSideInEverySize() {
        const auto accepted = [](Desk& desk, const ShapeNumbers::Call& call) {
            QJsonObject args = call.args;
            args.insert(str("object"), desk.id());
            const auto reply = desk.session.run(call.command, args, Author::Cli);
            return reply ? str("accepted") : reply.error().message;
        };
        for (const double scale : {1e-3, 0.0254, 1.0 / 3.0, 0.7, 1.0, 25.4, 777.7, 1e4, 1e5}) {
            for (int i = 0; i < 24; ++i) {
                const double side = (3.0 + 7.3 * i) / scale;
                const QString steps =
                    QStringLiteral(R"(transform.rotate {"angle":%1}|transform.scale {"x":%2}|)"
                                   R"(transform.mirror {"angle":%3}|transform.rotate {"angle":%4})")
                        .arg(15 * i + 0.1)
                        .arg(scale, 0, 'g', 17)
                        .arg(7 * i)
                        .arg(-11.3 * i);
                Desk desk(qPrintable(QStringLiteral(R"({"draw":"draw.rectangle","corner":[1,2],)"
                                                    R"("size":[%1,%2]})")
                                         .arg(side, 0, 'g', 17)
                                         .arg(1.5 * side, 0, 'g', 17)),
                          steps);
                QString why;
                auto shape = desk.numbers();
                QVERIFY(shape);
                // Beside the side as it is, and together with a new one.
                for (const double width : {side * scale, 0.1 * i + 6.35, 1.0 / (i + 1), 41.7}) {
                    Typed numbers(3);
                    numbers[0] = width;
                    numbers[1] = 1.5 * width;
                    numbers[2] = 0.5 * width;
                    const auto call = shape->call(numbers, std::nullopt, why);
                    QVERIFY2(call, qPrintable(why));
                    QCOMPARE(accepted(desk, *call), str("accepted"));
                    shape = desk.numbers();
                    QVERIFY(std::abs(*shape->numbers()[0].value - width) < 1e-6);
                    QVERIFY(std::abs(*shape->numbers()[2].value - 0.5 * width) < 1e-6);
                }
            }
        }
    }

    // Half of 2.116667 with six digits is the same length on the sheet, and more is told and not
    // cut off, whatever the matrix did to the sizes before.
    void cornersInEverySize_data() {
        QTest::addColumn<double>("scale");
        QTest::newRow("as drawn") << 1.0;
        QTest::newRow("made smaller") << 1e-3;
        QTest::newRow("made larger") << 1e5;
    }
    void cornersInEverySize() {
        QFETCH(double, scale);
        Desk desk(qPrintable(QStringLiteral(R"({"draw":"draw.rectangle","corner":[1,2],)"
                                            R"("size":[%1,%1]})")
                                 .arg(2.116667 / scale, 0, 'g', 17)),
                  QStringLiteral(R"(transform.scale {"x":%1})").arg(scale, 0, 'g', 17));
        const auto shape = desk.numbers();
        QVERIFY(shape);
        QString why;
        QVERIFY(!shape->call(typed(*shape, "radius 1.05834"), std::nullopt, why));
        QVERIFY(why.contains(str("half")));
        const auto call = shape->call(typed(*shape, "radius 1.058334"), std::nullopt, why);
        QVERIFY2(call, qPrintable(why));
        desk.change(*call);
        QVERIFY(std::abs(*desk.numbers()->numbers()[2].value - 1.058334) < 1e-6);
    }

    // A stretched or slanted rectangle has no radius to type, but its sides can still become too
    // short for the one it has. The command takes whatever the window lets through.
    void cornersOfStretchedRectangles() {
        int taken = 0;
        int refused = 0;
        for (const double x : {1e-3, 0.3, 1.0, 25.4, 1e4}) {
            for (const double y : {1e-3, 0.7, 1.0, 777.7, 1e5}) {
                for (const int slant : {0, 20, -75}) {
                    for (const double off : {-1.0, 0.0, 0.5, 0.9, 1.1, 2.0, 1000.0}) {
                        Desk desk(R"({"draw":"draw.rectangle","corner":[1,2],"size":[20,30],)"
                                  R"("radius":5})",
                                  QStringLiteral(R"(transform.scale {"x":%1,"y":%2}|)"
                                                 R"(transform.rotate {"angle":33}|)"
                                                 R"(transform.skew {"x":%3})")
                                      .arg(x, 0, 'g', 17)
                                      .arg(y, 0, 'g', 17)
                                      .arg(slant));
                        const auto& path =
                            std::get<doc::Path>(desk.objects().objects.back()->content);
                        double grows = 0.0;
                        for (int i = 0; i < 7200; ++i)
                            grows = std::max(grows, geom::length(path.matrix.applyToVector(
                                                        geom::directionDegrees(i / 40.0))));
                        const auto shape = desk.numbers();
                        QVERIFY(shape);
                        // The radius would have to shrink by this.
                        const double less = off * 1e-6 / grows;
                        Typed numbers(3);
                        numbers[0] = (10.0 - 2.0 * less) / 20.0 * *shape->numbers()[0].value;
                        QString why;
                        const auto call = shape->call(numbers, std::nullopt, why);
                        QCOMPARE(call.has_value(), off < 1.0);
                        if (!call) {
                            ++refused;
                            QVERIFY(why.contains(str("too small for the corners")));
                            continue;
                        }
                        ++taken;
                        desk.change(*call);
                        const auto& now = std::get<doc::RectangleShape>(
                            std::get<doc::Path>(desk.objects().objects.back()->content).live);
                        QVERIFY(now.radius <= 0.5 * now.width);
                        QVERIFY((5.0 - now.radius) * grows < 1e-6);
                    }
                }
            }
        }
        QCOMPARE(taken, 300);
        QCOMPARE(refused, 225);
    }

    // The part that a star's inner radius is of the outer one stays, up to the largest there is.
    void starsInEverySize() {
        for (const double scale : {1e-3, 0.0254, 1.0 / 3.0, 1.0, 25.4, 1e4, 1e5}) {
            Desk desk(qPrintable(QStringLiteral(R"({"draw":"draw.star","centre":[1,2],"outer":%1,)"
                                                R"("inner":%2,"tips":5})")
                                     .arg(10.0 / scale, 0, 'g', 17)
                                     .arg(4.0 / scale, 0, 'g', 17)),
                      QStringLiteral(R"(transform.scale {"x":%1}|transform.rotate {"angle":33})")
                          .arg(scale, 0, 'g', 17));
            QString why;
            for (const double inner : {99.0, 1.0, 98.999999, 99.0}) {
                for (const double outer : {0.01, 6.35, 41.7, 1000.0}) {
                    const auto shape = desk.numbers();
                    QVERIFY(shape);
                    Typed numbers(shape->numbers().size());
                    numbers[0] = outer;
                    numbers[1] = inner;
                    const auto call = shape->call(numbers, std::nullopt, why);
                    QVERIFY2(call, qPrintable(why));
                    desk.change(*call);
                    const auto now = desk.numbers();
                    QVERIFY(std::abs(*now->numbers()[0].value - outer) < 1e-6);
                    QVERIFY(std::abs(*now->numbers()[1].value - inner) < 1e-6);
                }
            }
        }
    }

    void whyThereAreNone() {
        QString why;
        Desk path(R"({"draw":"draw.line","from":[0,0],"to":[10,0]})");
        QVERIFY(!path.numbers(&why));
        QVERIFY(why.contains(str("ordinary path")));
        Desk group(kCircle, str("arrange.group {}"));
        QVERIFY(!group.numbers(&why));
        QVERIFY(why.contains(str("Ungroup")));
        Desk slanted(kCircle, str(R"(transform.skew {"x":20})"));
        QVERIFY(!slanted.numbers(&why));
        QVERIFY(why.contains(str("slanted")));
        QJsonObject later = Desk(kCircle).object();
        later.insert(str("kind"), str("unknown"));
        QVERIFY(!ShapeNumbers::of(later, why));
        QVERIFY(why.contains(str("newer version")));
        QVERIFY(!ShapeNumbers::of({}, why));
        QVERIFY(why.contains(str("newer version")));
    }

    void texts() {
        Desk desk(kText);
        const auto shape = *desk.numbers();
        QVERIFY(shape.lettering());
        const Lettering has = *shape.lettering();
        QCOMPARE(has.text, str("Ab"));
        QCOMPARE(has.family, str("Fake"));
        const auto call = [&](const Lettering& now, bool hasFont, const char* numbers,
                              QString& why) {
            const auto made =
                shape.call(typed(shape, numbers), ShapeNumbers::Rewritten{has, now, hasFont}, why);
            return made ? made->args.keys().join(u' ') : str("nothing");
        };
        QString why;
        QCOMPARE(call(has, true, "", why), str("nothing"));
        QCOMPARE(why, QString());
        Lettering now = has;
        now.text = str("New");
        QCOMPARE(call(now, true, "", why), str("text"));
        now = has;
        now.align = doc::TextAlign::Right;
        QCOMPARE(call(now, true, "size 30", why), str("align em"));
        now = has;
        now.style = str("Bold");
        now.weight = 700;
        QCOMPARE(call(now, true, "", why), str("family italic style weight"));
        // The font is missing here: nothing happens by itself, and any change needs another one.
        QCOMPARE(call(has, false, "", why), str("nothing"));
        QCOMPARE(call(has, false, "size 30", why), str("em family italic style weight"));
        now = has;
        now.text.clear();
        QCOMPARE(call(now, true, "", why), str("nothing"));
        QVERIFY(why.contains(str("at least one letter")));
        now.text = QString(10001, u'a');
        QCOMPARE(call(now, true, "", why), str("nothing"));
        QVERIFY(why.contains(str("10000")));

        now = has;
        now.text = str("New");
        now.align = doc::TextAlign::Center;
        const auto made =
            shape.call(typed(shape, ""), ShapeNumbers::Rewritten{has, now, true}, why);
        desk.change(*made);
        QCOMPARE(*desk.numbers()->lettering(), now);
        QCOMPARE(*shape.after(*made).lettering(), now);
    }

    void textsAlongALine() {
        Desk desk(R"({"draw":"draw.line","from":[0,0],"to":[100,0]})");
        QJsonObject args = Desk::read(R"({"text":"Ab","family":"Fake","em":20,"distance":2,)"
                                      R"("offset":5,"side":"right","letter_spacing":0.1})");
        args.insert(str("on"), desk.layer());
        args.insert(str("along"), desk.id());
        desk.run("draw.curvetext", args);
        QCOMPARE(shown(*desk.numbers()), str("size 20 letter-spacing 10 distance 2 offset 5"));
        // On the sheet they are three times as long.
        desk.run("transform.scale", {{str("objects"), desk.id()}, {str("x"), 3}});
        const auto shape = *desk.numbers();
        QCOMPARE(shown(shape), str("size 60 letter-spacing 10 distance 6 offset 15"));
        QVERIFY(shape.lettering()->side == doc::CurveSide::Right);

        QString why;
        const Lettering has = *shape.lettering();
        QVERIFY(!shape.call(typed(shape, ""), ShapeNumbers::Rewritten{has, has, true}, why));
        QCOMPARE(why, QString());
        Lettering now = has;
        now.side = doc::CurveSide::Left;
        const auto made = shape.call(typed(shape, "distance 9 offset -6"),
                                     ShapeNumbers::Rewritten{has, now, true}, why);
        QVERIFY2(made, qPrintable(why));
        QCOMPARE(made->command, str("shape.curvetext"));
        QCOMPARE(made->args.keys().join(u' '), str("distance offset side"));
        desk.change(*made);
        const char* const after = "size 60 letter-spacing 10 distance 9 offset -6";
        QCOMPARE(shown(*desk.numbers()), str(after));
        QCOMPARE(shown(shape.after(*made)), str(after));
        QCOMPARE(*desk.numbers()->lettering(), now);

        now.text = str("A\nb");
        QVERIFY(!shape.call(typed(shape, ""), ShapeNumbers::Rewritten{has, now, true}, why));
        QVERIFY(why.contains(str("line break")));

        // Stretched, a length along it is no longer one length.
        desk.run("transform.skew", {{str("objects"), desk.id()}, {str("x"), 20}});
        QCOMPARE(shown(*desk.numbers()), str("size - letter-spacing 10 distance - offset -"));
        QVERIFY(!desk.numbers()->whyOff().isEmpty());

        QJsonObject later = desk.object();
        later.insert(str("stored_kind"), str("curvetext"));
        QVERIFY(!ShapeNumbers::of(later, why));
        QVERIFY(why.contains(str("newer version")));
    }

    // ---- The review

    // The lengths of the two sides can differ in the last digit, as they do on macOS after some
    // turns.
    void nearlyTheSameScale() {
        Desk desk(kEllipse, str(R"(transform.scale {"x":1,"y":1.0000000000000004})"));
        const auto shape = *desk.numbers();
        QString why;
        const auto call = shape.call(typed(shape, "width 33.3 height 33.3"), {}, why);
        QVERIFY2(call, qPrintable(why));
        QCOMPARE(call->args.value(str("rx")), call->args.value(str("ry")));
        desk.change(*call);
        QCOMPARE(shown(*desk.numbers()), str("diameter 33.3"));
    }
    // Typed to equal sides it is a circle, whatever was done to it before.
    void equalSidesAreACircle() {
        int others = 0;
        int all = 0;
        for (int angle = 0; angle < 360; angle += 11)
            for (const char* scale : {"1", "1.1", "0.37", "3.3"}) {
                Desk desk(kEllipse, str(R"(transform.scale {"x":%1}|transform.rotate {"angle":%2})")
                                        .arg(str(scale))
                                        .arg(angle));
                const auto shape = *desk.numbers();
                QString why;
                const auto call = shape.call(typed(shape, "width 33.3 height 33.3"), {}, why);
                QVERIFY2(call, qPrintable(why));
                desk.change(*call);
                ++all;
                if (shown(*desk.numbers()) != u"diameter 33.3")
                    ++others;
            }
        QVERIFY2(others == 0, qPrintable(str("%1 of %2 are still ellipses").arg(others).arg(all)));
    }

    // Typing what is shown there, and back and forth, does not move the other numbers.
    void backAndForth() {
        for (const char* draw : {kRectangle, kEllipse, kStar, kPolygon}) {
            Desk desk(draw, str(R"(transform.scale {"x":1.7}|transform.mirror {"angle":17}|)"
                                R"(transform.rotate {"angle":41})"));
            const QString first = shown(*desk.numbers());
            for (int i = 0; i < 200; ++i) {
                const auto shape = *desk.numbers();
                const auto numbers = shape.numbers();
                Typed wanted(numbers.size());
                const std::size_t at = std::size_t(i / 2) % numbers.size();
                wanted[at] = std::round((*numbers[at].value + (i % 2 ? -1.0 : 1.0)) * 1e6) / 1e6;
                QString why;
                const auto call = shape.call(wanted, {}, why);
                QVERIFY2(call, qPrintable(why));
                desk.change(*call);
            }
            QCOMPARE(shown(*desk.numbers()), first);
        }
    }
};

HOBEL_TEST_MAIN(TestShownNumbers)
#include "tst_shown_numbers.moc"
