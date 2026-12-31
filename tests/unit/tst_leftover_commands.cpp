// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addDrawCommands, addTransformCommands,
                               addArrangeCommands, addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1, 2500 x 1250, with l1 Parts and l2 Notes, and s2 with l3. Objects drawn count from v1.
Project blank() {
    Project p;
    p.name = str("Leftover");
    p.defaultSize = {2500.0, 1250.0};
    p.next = {3, 4, 1};
    p.sheets = {sheet(str("s1"), str("Front"),
                      {layer(str("l1"), str("Parts")), layer(str("l2"), str("Notes"))}),
                sheet(str("s2"), str("Back"), {layer(str("l3"), str("Parts"))})};
    for (SheetPtr& each : p.sheets) {
        auto sized = std::make_shared<Sheet>(*each);
        sized->size = p.defaultSize;
        each = std::move(sized);
    }
    return p;
}

struct Drawing {
    Session session{registry(), blank()};
    QJsonObject value;

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            value = {};
            return reply.error().code + u'@' + reply.error().argument;
        }
        value = reply.value().value;
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
    QString cut(double distance, bool mayTurn = false, const char* on = "s1") {
        return run(
            "path.cut-leftover",
            {{str("sheet"), str(on)}, {str("distance"), distance}, {str("allow_corner"), mayTurn}});
    }
    void rectangle(double x, double y, double width, double height, const char* on = "l1") {
        QCOMPARE(run("draw.rectangle", {{str("on"), str(on)},
                                        {str("corner"), QJsonArray{x, y}},
                                        {str("size"), QJsonArray{width, height}}}),
                 str("accepted"));
    }
    void line(const QJsonArray& points, const char* on) {
        QCOMPARE(run("draw.polyline", {{str("on"), str(on)}, {str("points"), points}}),
                 str("accepted"));
    }
    // "v2: 820,0 820,1250; ...", all on the layer with that name.
    QString drawn(const char* on = "Cut Leftover") const {
        QStringList all;
        for (const SheetPtr& each : session.project().sheets)
            for (const LayerPtr& one : each->layers)
                if (one->name == str(on))
                    for (const ObjectPtr& object : one->objects) {
                        QString text = object->id + u':';
                        const Path* path = std::get_if<Path>(&object->content);
                        const auto add = [&](geom::Vec2 p) {
                            text += QStringLiteral(" %1,%2").arg(p.x).arg(p.y);
                        };
                        add(path->contours.at(0).start());
                        for (const geom::Segment& s : path->contours.at(0).segments())
                            add(s.end());
                        all << text;
                    }
        return all.join(str("; "));
    }
    QString said(const char* name) const {
        const QJsonArray pair = value.value(str(name)).toArray();
        return pair.isEmpty()
                   ? value.value(str(name)).toVariant().toString()
                   : QStringLiteral("%1 %2").arg(pair[0].toDouble()).arg(pair[1].toDouble());
    }
};

QJsonArray at(double x, double y) {
    return {x, y};
}

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

} // namespace

class TestLeftoverCommands : public QObject {
    Q_OBJECT

private slots:
    void drawsTheLine() {
        Drawing d;
        d.rectangle(20, 20, 780, 1200);
        const Project before = d.session.project();
        ACCEPTED(d.cut(20));
        QCOMPARE(d.drawn(), str("v2: 820,0 820,1250"));
        QCOMPARE(d.said("id"), str("v2"));
        QCOMPARE(d.said("layer"), str("l4"));
        QCOMPARE(d.said("kept"), str("1680 1250"));
        QCOMPARE(d.said("at"), str("820 0"));
        QCOMPARE(d.said("all_free"), str("false"));
        QVERIFY(!d.value.contains(str("with_corner")));
        QVERIFY(!d.value.contains(str("removed")));
        // One step, with the layer in it.
        ACCEPTED(d.run("project.undo", {}));
        QCOMPARE(d.session.project().sheets, before.sheets);
        ACCEPTED(d.run("project.redo", {}));
        QCOMPARE(d.drawn(), str("v2: 820,0 820,1250"));
    }

    void changesItsOwnLine() {
        Drawing d;
        d.rectangle(0, 0, 500, 500);
        ACCEPTED(d.cut(10));
        QCOMPARE(d.drawn(), str("v2: 510,0 510,1250"));
        // The same once more is no step.
        const auto revision = d.session.revision();
        ACCEPTED(d.cut(10));
        QCOMPARE(d.session.revision(), revision);
        QCOMPARE(d.said("id"), str("v2"));
        // The line is not a part, wherever the parts are by now.
        d.rectangle(600, 0, 200, 200);
        ACCEPTED(d.cut(30));
        QCOMPARE(d.drawn(), str("v2: 830,0 830,1250"));
        ACCEPTED(d.cut(30, true));
        QCOMPARE(d.drawn(), str("v2: 830,0 830,1250"));

        // Nothing can be kept any more, so the old line would be wrong.
        d.rectangle(0, 0, 2500, 1250);
        ACCEPTED(d.cut(30));
        QCOMPARE(d.drawn(), QString());
        QCOMPARE(d.said("removed"), str("v2"));
        QVERIFY(!d.value.contains(str("id")));
        ACCEPTED(d.run("project.undo", {}));
        QCOMPARE(d.drawn(), str("v2: 830,0 830,1250"));
    }

    // Turned, a line is upright but for its last digits, and still the line to replace.
    void knowsItsTurnedLine() {
        for (const double angle : {90.0, -90.0, 180.0, 270.0, 30.0}) {
            Drawing d;
            d.rectangle(0, 0, 500, 500);
            ACCEPTED(d.cut(10));
            const QString line = d.said("id");
            for (const double turn : {angle, angle > 0.0 ? 360.0 - angle : -angle})
                ACCEPTED(d.run("transform.rotate", {{str("objects"), line},
                                                    {str("angle"), turn},
                                                    {str("about"), at(1234.5, 321.7)}}));
            ACCEPTED(d.cut(20));
            QCOMPARE(d.said("id"), line);
            QCOMPARE(d.drawn(), line + str(": 520,0 520,1250"));
        }
    }

    void turnsIfAllowed() {
        Drawing d;
        d.rectangle(0, 0, 490, 1250);
        d.rectangle(0, 0, 2000, 240);
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("kept"), str("490 1250"));
        QCOMPARE(d.said("with_corner"), str("2000 1000"));
        ACCEPTED(d.cut(10, true));
        QCOMPARE(d.drawn(), str("v3: 500,1250 500,250 2500,250"));
        QCOMPARE(d.said("kept"), str("2000 1000"));
        QVERIFY(!d.value.contains(str("with_corner")));
        ACCEPTED(d.cut(10));
        QCOMPARE(d.drawn(), str("v3: 2010,0 2010,1250"));
    }

    void drawsNothing() {
        Drawing d;
        d.rectangle(0, 0, 100, 100, "l3");
        const auto revision = d.session.revision();
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("all_free"), str("true"));
        QCOMPARE(d.session.revision(), revision);
        QCOMPARE(d.session.project().sheets[0]->layers.size(), std::size_t(2));

        d.rectangle(0, 0, 490, 1250);
        d.rectangle(0, 0, 2500, 240);
        const auto before = d.session.revision();
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("all_free"), str("false"));
        QCOMPARE(d.said("with_corner"), str("2000 1000"));
        QVERIFY(!d.value.contains(str("id")));
        QCOMPARE(d.session.revision(), before);
    }

    void countsWhatIsVisible() {
        Drawing d;
        d.rectangle(0, 0, 100, 100);
        d.rectangle(300, 0, 100, 1000, "l2");
        d.line({at(700, 0), at(800, 50), at(720, 90)}, "l2");
        ACCEPTED(d.cut(10));
        QCOMPARE(d.drawn(), str("v4: 810,0 810,1250"));
        QCOMPARE(d.said("hidden"), str("0"));
        ACCEPTED(d.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}));
        ACCEPTED(d.cut(10));
        QCOMPARE(d.drawn(), str("v4: 110,0 110,1250"));
        QCOMPARE(d.said("hidden"), str("2"));
        // A locked layer is in the way as any other.
        ACCEPTED(d.run("layer.show", {{str("id"), str("l2")}, {str("visible"), true}}));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l2")}, {str("locked"), true}}));
        ACCEPTED(d.cut(10));
        QCOMPARE(d.drawn(), str("v4: 810,0 810,1250"));
    }

    void opensGroups() {
        Drawing d;
        d.rectangle(0, 0, 100, 100);
        d.rectangle(300, 0, 100, 1000);
        ACCEPTED(d.run("arrange.group", {{str("objects"), str("v1 v2")}}));
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("at"), str("410 0"));
    }

    // What somebody else puts on that layer stays, and is in the way.
    void leavesOthersOnItsLayer() {
        Drawing d;
        d.rectangle(0, 0, 100, 100);
        ACCEPTED(d.cut(10));
        d.rectangle(1000, 0, 100, 1000, "l4");
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("at"), str("1110 0"));
        QCOMPARE(d.drawn(),
                 str("v3: 1000,0 1100,0 1100,1000 1000,1000 1000,0; v2: 1110,0 1110,1250"));
        // Two lines of its own become one.
        d.line({at(5, 0), at(5, 1250)}, "l4");
        ACCEPTED(d.cut(10));
        QCOMPARE(d.drawn(),
                 str("v3: 1000,0 1100,0 1100,1000 1000,1000 1000,0; v2: 1110,0 1110,1250"));
    }

    // What a newer version wrote about the line is still there when the line moves.
    void keepsWhatItDoesNotKnow() {
        Drawing first;
        first.rectangle(0, 0, 100, 100);
        ACCEPTED(first.cut(10));
        Project project = first.session.project();
        const Layer& own = *findLayer(project, str("l4"))->layer;
        Object line = *own.objects.at(0);
        line.unknown.push_back({str("urn:other"), str("mark"), str("7")});
        QVERIFY(replaceObject(project, std::make_shared<const Object>(line)));
        Session session(registry(), project);
        QVERIFY(session.run(str("path.cut-leftover"),
                            {{str("sheet"), str("s1")}, {str("distance"), 50}}, Author::Mcp));
        const Object& moved = *findObject(session.project(), str("v2"))->object;
        QCOMPARE(moved.unknown, line.unknown);
        QVERIFY(std::get<Path>(moved.content) != std::get<Path>(line.content));
    }

    void itsLayer() {
        Drawing d;
        d.rectangle(0, 0, 100, 100);
        ACCEPTED(d.cut(10));
        ACCEPTED(d.run("layer.show", {{str("id"), str("l4")}, {str("visible"), false}}));
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("hidden"), str("0"));
        QVERIFY(findLayer(d.session.project(), str("l4"))->layer->visible);
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l4")}, {str("locked"), true}}));
        QCOMPARE(d.cut(20), str("locked@sheet"));
        // It is right already, so nothing has to be unlocked.
        const auto revision = d.session.revision();
        ACCEPTED(d.cut(10));
        QCOMPARE(d.session.revision(), revision);
        // Taking it away is a change.
        QCOMPARE(d.cut(3000), str("locked@sheet"));
        // Each sheet has one of its own.
        d.rectangle(0, 0, 100, 100, "l3");
        ACCEPTED(d.cut(10, false, "s2"));
        QCOMPARE(d.said("layer"), str("l5"));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l4")}, {str("locked"), false}}));
        ACCEPTED(d.run("layer.rename", {{str("id"), str("l4")}, {str("name"), str("Mine")}}));
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("layer"), str("l6"));
        QCOMPARE(d.said("at"),
                 str("120 0")); // the line on the renamed layer is a line like any other
    }

    // What is in the way is told, if the layer it is on stays hidden.
    void tellsWhatIsInTheWayUnseen() {
        Drawing d;
        d.rectangle(0, 0, 100, 100);
        ACCEPTED(d.cut(10));
        d.rectangle(0, 0, 2500, 1250, "l4");
        ACCEPTED(d.cut(3000));
        QVERIFY(!d.value.contains(str("unseen"))); // the layer is shown
        ACCEPTED(d.run("layer.show", {{str("id"), str("l4")}, {str("visible"), false}}));
        ACCEPTED(d.cut(10));
        QVERIFY(!d.value.contains(str("id")));
        QCOMPARE(d.said("unseen"), str("1"));
        // Beside the sheet it is in nobody's way.
        ACCEPTED(d.run("transform.move",
                       {{str("objects"), str("v1 v3")}, {str("by"), QJsonArray{5000, 0}}}));
        ACCEPTED(d.cut(10));
        QCOMPARE(d.said("all_free"), str("true"));
        QVERIFY(!d.value.contains(str("unseen")));
        QVERIFY(!findLayer(d.session.project(), str("l4"))->layer->visible);
    }

    void refuses() {
        Drawing d;
        QCOMPARE(d.cut(-1), str("out_of_range@distance"));
        QCOMPARE(d.cut(10, false, "s9"), str("not_found@sheet"));
        QCOMPARE(d.cut(10, false, "l1"), str("not_found@sheet"));
    }
};

HOBEL_TEST_MAIN(TestLeftoverCommands)
#include "tst_leftover_commands.moc"
