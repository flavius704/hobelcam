// SPDX-License-Identifier: EUPL-1.2
// Checks that what a refusal of path.offset advises really helps in the case in which it is said,
// and that the boolean commands say what they said before.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <utility>
#include <vector>

using namespace hobel::doc;
using hobel::geom::Contour;
using hobel::geom::ContourBuilder;
using hobel::geom::Vec2;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        return made;
    }();
    return r;
}

ObjectPtr path(const char* id, std::vector<Contour> contours) {
    return std::make_shared<const Object>(
        Object{str(id), Path{std::move(contours), {}, {}, {}}, {}});
}

ObjectPtr group(const char* id, std::vector<ObjectPtr> children) {
    return std::make_shared<const Object>(Object{str(id), Group{std::move(children)}, {}});
}

Contour square(double x, double y, double size) {
    return *ContourBuilder({x, y})
                .lineTo({x + size, y})
                .lineTo({x + size, y + size})
                .lineTo({x, y + size})
                .close();
}

// Two lines with a corner to its left.
Contour hook(double x, double y) {
    return *ContourBuilder({x, y}).lineTo({x + 50.0, y}).lineTo({x + 50.0, y + 30.0}).open();
}

// v1 a square, v2 open, v3 both in one path, v4 a group of a square and an open one (v5, v6). Far
// from the origin, where coordinates are too coarse: v7 a square, v8 open.
Project sample() {
    const double far = 5e8;
    Project p;
    p.name = str("Offsets");
    p.defaultSize = {600.0, 400.0};
    p.next = {2, 2, 9};
    p.sheets = {
        sheet(str("s1"), str("Front"),
              {layer(str("l1"), str("Cut"),
                     {path("v1", {square(0, 0, 60)}), path("v2", {hook(100, 0)}),
                      path("v3", {square(200, 0, 60), hook(300, 0)}),
                      group("v4", {path("v5", {square(400, 0, 60)}), path("v6", {hook(500, 0)})}),
                      path("v7", {square(far, 0, 60)}), path("v8", {hook(far, 0)})})})};
    return p;
}

struct Drawing {
    Session session{registry(), sample()};
    Error error;
    QJsonObject value;

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        error = reply ? Error{} : reply.error();
        value = reply ? reply.value().value : QJsonObject{};
        return reply ? str("accepted") : error.code + u'@' + error.argument;
    }
    QString offset(const QString& objects, double distance, QJsonObject args = {}) {
        args[str("objects")] = objects;
        args[str("distance")] = distance;
        return run("path.offset", args);
    }
    qsizetype made() const { return value[str("ids")].toArray().size(); }
};

} // namespace

class ReviewOffsetHints : public QObject {
    Q_OBJECT

private slots:
    // Every choice of "lines" gives something, whatever else was asked for.
    void linesHelps_data() {
        QTest::addColumn<QString>("objects");
        for (const char* objects : {"v2", "v3", "v4", "v1 v2", "v1 v2 v3 v4"})
            QTest::newRow(objects) << str(objects);
    }
    void linesHelps() {
        QFETCH(QString, objects);
        const std::vector<QJsonObject> asked{
            {},
            {{str("side"), str("inwards")}},
            {{str("side"), str("both")}, {str("corners"), str("sharp")}},
            {{str("ends"), str("flat")}, {str("corners"), str("bevel")}}};
        for (const QJsonObject& before : asked)
            for (const double distance : {5.0, -5.0}) {
                if (distance < 0.0 && before.contains(str("side")))
                    continue;
                Drawing d;
                QCOMPARE(d.offset(objects, distance, before), str("open_contour@objects"));
                QVERIFY2(d.error.hint.contains(u"\"lines\"") &&
                             d.error.hint.contains(u"\"outline\"") &&
                             d.error.hint.contains(u"\"closed\""),
                         qPrintable(d.error.hint));
                for (const char* lines : {"left", "right", "both", "outline"}) {
                    QJsonObject args = before;
                    args[str("lines")] = str(lines);
                    QCOMPARE(d.offset(objects, distance, args), str("accepted"));
                    QVERIFY(d.made() > 0);
                    QCOMPARE(d.value[str("vanished")].toArray().size(), 0);
                    QCOMPARE(d.run("project.undo", {}), str("accepted"));
                }
            }
    }

    // The other way out that is named.
    void closedLeavesOut() {
        Drawing d;
        QCOMPARE(d.offset(str("v1 v2 v3 v4 closed"), 5.0), str("accepted"));
        QCOMPARE(d.made(), 1);
    }

    // The boolean commands have no "lines".
    void booleanAsBefore() {
        const QString open = str("Close it, or leave it out by adding the term \"closed\" to the "
                                 "selector.");
        const QString sound = str("Take fewer of them at once, move them closer to the origin, or "
                                  "move one of them a little if edges nearly coincide.");
        Drawing d;
        for (const char* name : {"boolean.union", "boolean.intersect"}) {
            QCOMPARE(d.run(name, {{str("objects"), str("v1 v2")}}), str("open_contour@objects"));
            QCOMPARE(d.error.hint, open);
            QCOMPARE(d.error.message, str("Object v2 has an open contour, which has no inside."));
            QCOMPARE(d.run(name, {{str("objects"), str("v1 v7")}}), str("not_computable@objects"));
            QCOMPARE(d.error.hint, sound);
            QCOMPARE(d.error.message, str("No sound outline could be made from these shapes."));
        }
        QCOMPARE(
            d.run("boolean.subtract", {{str("objects"), str("v1")}, {str("cutters"), str("v2")}}),
            str("open_contour@cutters"));
        QCOMPARE(d.error.hint, open);
        QCOMPARE(
            d.run("boolean.subtract", {{str("objects"), str("v2")}, {str("cutters"), str("v1")}}),
            str("open_contour@objects"));
        QCOMPARE(d.error.hint, open);
        QCOMPARE(
            d.run("boolean.subtract", {{str("objects"), str("v7")}, {str("cutters"), str("v1")}}),
            str("not_computable@objects"));
        QCOMPARE(d.error.hint, sound);
    }

    // Too far for a sound outline: a smaller distance gives one.
    void smallerHelps_data() {
        QTest::addColumn<QString>("objects");
        QTest::addColumn<double>("distance");
        QTest::addColumn<QJsonObject>("args");
        QTest::addColumn<QString>("said");
        const auto row = [](const char* name, const char* objects, double distance,
                            const QJsonObject& args, const char* said) {
            QTest::newRow(name) << str(objects) << distance << args << str(said);
        };
        row("outwards", "v1", 1e9, {}, "1e+09");
        row("inwards", "v1", -1e9, {}, "-1e+09");
        row("inwards by the side", "v1", 1e9, {{str("side"), str("inwards")}}, "1e+09");
        row("both", "v1", 300000000.5, {{str("side"), str("both")}}, "3e+08");
        row("sharp", "v1", 1234567890.5, {{str("corners"), str("sharp")}}, "1.23457e+09");
        row("left", "v2", 1e9, {{str("lines"), str("left")}}, "1e+09");
        row("right", "v2", 1e9, {{str("lines"), str("right")}}, "1e+09");
        row("both sides", "v2", 1e9, {{str("lines"), str("both")}}, "1e+09");
        row("outline", "v2", 1e9, {{str("lines"), str("outline")}}, "1e+09");
        row("mixed", "v3", 1e9, {{str("lines"), str("left")}}, "1e+09");
    }
    void smallerHelps() {
        QFETCH(QString, objects);
        QFETCH(double, distance);
        QFETCH(QJsonObject, args);
        QFETCH(QString, said);
        Drawing d;
        QCOMPARE(d.offset(objects, distance, args), str("not_computable@distance"));
        QCOMPARE(d.error.message,
                 str("No sound outline could be made at %1 mm from these shapes.").arg(said));
        QVERIFY2(d.error.hint.contains(u"smaller distance"), qPrintable(d.error.hint));
        QCOMPARE(d.offset(objects, distance > 0.0 ? 5.0 : -5.0, args), str("accepted"));
        QVERIFY(d.made() > 0);
    }

    // So far away that no distance helps, only moving it closer does, and the hint has to say so.
    void farAway_data() {
        QTest::addColumn<QString>("objects");
        QTest::addColumn<QString>("lines");
        QTest::newRow("closed") << str("v7") << str("left");
        for (const char* lines : {"left", "right", "both", "outline"})
            QTest::newRow(qPrintable(str("open, %1").arg(str(lines)))) << str("v8") << str(lines);
    }
    void farAway() {
        QFETCH(QString, objects);
        QFETCH(QString, lines);
        const QJsonObject args{{str("lines"), lines}};
        Drawing d;
        for (const double distance : {5.0, 0.1, 0.001}) {
            const QString refused = d.offset(objects, distance, args);
            QVERIFY2(refused.startsWith(u"not_computable@"), qPrintable(refused));
        }
        QVERIFY2(d.error.hint.contains(u"closer to the origin"),
                 qPrintable(d.error.argument + u": " + d.error.message + u' ' + d.error.hint));
    }
};

HOBEL_TEST_MAIN(ReviewOffsetHints)
#include "review_offset_hints.moc"
