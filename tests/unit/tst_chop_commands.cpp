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
    p.name = str("Chop");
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
    QString chop(int perX, int perY, double clearance, const char* on = "s1") {
        return run("path.chop-contour", {{str("sheet"), str(on)},
                                         {str("per_x"), perX},
                                         {str("per_y"), perY},
                                         {str("clearance"), clearance}});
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
    QString drawn(const char* on = "Chop Contour") const {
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
        if (str(name) == u"ids") {
            QStringList ids;
            for (const QJsonValue& id : pair)
                ids << id.toString();
            return ids.join(u' ');
        }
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

class TestChopCommands : public QObject {
    Q_OBJECT

private slots:
    void drawsTheLines() {
        Drawing d;
        d.rectangle(100, 100, 1000, 1000);
        d.rectangle(1200, 100, 1000, 1000);
        const Project before = d.session.project();
        ACCEPTED(d.chop(1, 0, 20));
        QCOMPARE(d.drawn(), str("v3: 1150,0 1150,1250"));
        QCOMPARE(d.said("ids"), str("v3"));
        QCOMPARE(d.said("layer"), str("l4"));
        QCOMPARE(d.said("lines"), str("1"));
        for (const char* none : {"interrupted", "open_near", "removed", "hidden"})
            QCOMPARE(d.said(none), str("0"));
        QVERIFY(!d.value.contains(str("leftover")));
        // One step, with the layer in it.
        ACCEPTED(d.run("project.undo", {}));
        QCOMPARE(d.session.project().sheets, before.sheets);
        ACCEPTED(d.run("project.redo", {}));
        QCOMPARE(d.drawn(), str("v3: 1150,0 1150,1250"));
    }

    void anEmptySheet() {
        Drawing d;
        ACCEPTED(d.chop(3, 1, 10));
        QCOMPARE(d.drawn(), str("v1: 625,0 625,1250; v2: 1250,0 1250,1250; v3: 1875,0 1875,1250; "
                                "v4: 0,625 2500,625"));
        QCOMPARE(d.said("lines"), str("4"));
    }

    void replacesItsOwnLines() {
        Drawing d;
        ACCEPTED(d.chop(3, 0, 10));
        // The same once more is no step.
        const auto revision = d.session.revision();
        ACCEPTED(d.chop(3, 0, 10));
        QCOMPARE(d.session.revision(), revision);
        QCOMPARE(d.said("ids"), str("v1 v2 v3"));
        // Fewer, and the lines there were are not in the way.
        ACCEPTED(d.chop(0, 1, 10));
        QCOMPARE(d.drawn(), str("v1: 0,625 2500,625"));
        QCOMPARE(d.said("removed"), str("2"));
        ACCEPTED(d.chop(1, 1, 10));
        QCOMPARE(d.drawn(), str("v1: 1250,0 1250,1250; v4: 0,625 2500,625"));
        // None at all
        ACCEPTED(d.chop(0, 0, 10));
        QCOMPARE(d.drawn(), QString());
        QCOMPARE(d.said("removed"), str("2"));
        const auto empty = d.session.revision();
        ACCEPTED(d.chop(0, 0, 10));
        QCOMPARE(d.session.revision(), empty);
    }

    void noLinesMakeNoLayer() {
        Drawing d;
        ACCEPTED(d.chop(0, 0, 10));
        QCOMPARE(d.session.revision(), Drawing().session.revision());
        QVERIFY(!d.value.contains(str("layer")));
    }

    void whatOthersPutOnTheLayerStays() {
        Drawing d;
        ACCEPTED(d.chop(1, 0, 10));
        d.rectangle(1000, 500, 600, 200, "l4");
        ACCEPTED(d.chop(1, 0, 10));
        QVERIFY2(d.drawn().startsWith(str("v2: 1000,500 ")), qPrintable(d.drawn()));
        // It is a part like any other, and the line goes round it.
        QCOMPARE(d.said("ids"), str("v1"));
        QCOMPARE(d.said("interrupted"), str("0"));
        QVERIFY2(!d.drawn().contains(str("1250,0 1250,1250")), qPrintable(d.drawn()));
    }

    // An arc, and an object of two contours: neither is a line of an earlier call.
    void onlyStraightSingleLinesAreItsOwn() {
        Drawing d;
        ACCEPTED(d.chop(1, 0, 10));
        ACCEPTED(d.run("draw.arc", {{str("on"), str("l4")},
                                    {str("centre"), QJsonArray{150, 100}},
                                    {str("radius"), 50},
                                    {str("sweep"), 180}}));
        const QString before = d.drawn();
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.said("removed"), str("0"));
        QCOMPARE(d.session.project().sheets[0]->layers.back()->objects.size(), 2u);
        // Every other one is, also if it was drawn by hand.
        d.line({QJsonArray{100, 300}, QJsonArray{160, 330}}, "l4");
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.said("removed"), str("1"));
        QCOMPARE(d.session.project().sheets[0]->layers.back()->objects.size(), 2u);
    }

    void severalLinesInOnePathStay() {
        Drawing d;
        ACCEPTED(d.chop(1, 0, 10));
        d.line({QJsonArray{100, 300}, QJsonArray{160, 330}, QJsonArray{220, 300},
                QJsonArray{280, 330}},
               "l4");
        const QString id = d.session.project().sheets[0]->layers.back()->objects.back()->id;
        ACCEPTED(
            d.run("node.remove-segments", {{str("object"), id}, {str("segments"), QJsonArray{1}}}));
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.said("removed"), str("0"));
        QCOMPARE(d.session.project().sheets[0]->layers.back()->objects.size(), 2u);
    }

    // The lines were there first, and lead into what is to stay whole.
    void linesAcrossANewLeftover() {
        Drawing d;
        d.rectangle(20, 20, 600, 1100);
        ACCEPTED(d.chop(2, 1, 10));
        ACCEPTED(d.cut(20));
        QCOMPARE(d.said("chopped"), str("3"));
        // What nobody sees is not told.
        for (const LayerPtr& layer : d.session.project().sheets[0]->layers)
            if (layer->name == str("Chop Contour"))
                ACCEPTED(d.run("layer.show", {{str("id"), layer->id}, {str("visible"), false}}));
        ACCEPTED(d.cut(20));
        QVERIFY(!d.value.contains(str("chopped")));
        ACCEPTED(d.chop(2, 1, 10));
        ACCEPTED(d.cut(20));
        QVERIFY(!d.value.contains(str("chopped")));
    }

    void stops() {
        struct Watch final : RunWatch {
            bool isCancelled() const override { return asked > 5; }
            void progress(std::optional<double>, const QString&) override { ++asked; }
            std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
            int asked = 0;
        } watch;
        Drawing d;
        d.rectangle(1000, 500, 600, 200);
        const auto revision = d.session.revision();
        const auto reply = d.session.run(str("path.chop-contour"),
                                         {{str("sheet"), str("s1")},
                                          {str("per_x"), 2},
                                          {str("per_y"), 2},
                                          {str("clearance"), 10}},
                                         Author::Mcp, {}, &watch);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, str("cancelled"));
        QCOMPARE(d.session.revision(), revision);
    }

    void saysWhatIsInTheWay() {
        Drawing d;
        d.rectangle(100, 200, 2300, 100);
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.said("interrupted"), str("1"));
        QCOMPARE(d.drawn(), str("v2: 1250,0 1250,190; v3: 1250,310 1250,1250"));
    }

    void openOnesAreNoParts() {
        Drawing d;
        d.line({at(1000, 300), at(1500, 300), at(1500, 600)}, "l1");
        d.line({at(1259, 700), at(1400, 700)}, "l1"); // nearer than 10
        d.line({at(1261, 800), at(1400, 800)}, "l1"); // not
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.drawn(), str("v4: 1250,0 1250,1250"));
        QCOMPARE(d.said("open_near"), str("2"));
    }

    void hiddenAndLocked() {
        Drawing d;
        d.rectangle(1000, 200, 500, 100, "l1");
        d.rectangle(1000, 700, 500, 100, "l2");
        ACCEPTED(d.run("layer.show", {{str("id"), str("l1")}, {str("visible"), false}}));
        ACCEPTED(d.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}));
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.said("hidden"), str("2"));
        QCOMPARE(d.drawn(), str("v3: 1250,0 1250,1250"));
        // Locked parts count.
        ACCEPTED(d.run("layer.show", {{str("id"), str("l1")}, {str("visible"), true}}));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l1")}, {str("locked"), true}}));
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.said("hidden"), str("1"));
        QVERIFY(d.drawn() != str("v3: 1250,0 1250,1250"));
        // Its own layer is shown again, but not unlocked.
        ACCEPTED(d.run("layer.show", {{str("id"), str("l4")}, {str("visible"), false}}));
        ACCEPTED(d.chop(1, 0, 10));
        QVERIFY(d.session.project().sheets[0]->layers.back()->visible);
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l4")}, {str("locked"), true}}));
        QCOMPARE(d.chop(2, 0, 10), str("locked@sheet"));
        QCOMPARE(d.chop(0, 0, 10), str("locked@sheet"));
        // The same lines once more change nothing, so nothing has to be unlocked.
        const auto revision = d.session.revision();
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.session.revision(), revision);
    }

    // The layer is shown with the lines, so what others put on it is in their way.
    void itsHiddenLayer() {
        Drawing d;
        ACCEPTED(d.chop(1, 0, 10));
        d.rectangle(1000, 500, 600, 200, "l4");
        ACCEPTED(d.run("layer.show", {{str("id"), str("l4")}, {str("visible"), false}}));
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.said("hidden"), str("0"));
        QVERIFY2(!d.drawn().contains(str("1250,0 1250,1250")), qPrintable(d.drawn()));
        const auto revision = d.session.revision();
        ACCEPTED(d.chop(1, 0, 10));
        QCOMPARE(d.session.revision(), revision);
        // Without lines there is no reason to show it.
        ACCEPTED(d.run("layer.show", {{str("id"), str("l4")}, {str("visible"), false}}));
        ACCEPTED(d.chop(0, 0, 10));
        QVERIFY(!d.session.project().sheets[0]->layers.back()->visible);
    }

    void besideAStraightLeftover() {
        Drawing d;
        d.rectangle(100, 100, 360, 360);
        d.rectangle(520, 100, 380, 360);
        d.rectangle(100, 600, 800, 600);
        ACCEPTED(d.cut(100));
        QCOMPARE(d.drawn("Cut Leftover"), str("v4: 1000,0 1000,1250"));
        ACCEPTED(d.chop(0, 1, 20));
        QCOMPARE(d.said("leftover"), str("v4"));
        QCOMPARE(d.drawn(), str("v5: 0,530 1000,530"));
        // The lines do not count for the other command.
        ACCEPTED(d.cut(100));
        QCOMPARE(d.drawn("Cut Leftover"), str("v4: 1000,0 1000,1250"));
        QCOMPARE(d.said("kept"), str("1500 1250"));
        // With something in the rectangle nothing is kept.
        d.rectangle(1500, 100, 100, 100);
        ACCEPTED(d.chop(0, 1, 20));
        QVERIFY(!d.value.contains(str("leftover")));
        QVERIFY2(d.drawn().contains(str("2500,")), qPrintable(d.drawn()));
    }

    void besideAnLShapedLeftover() {
        Drawing d;
        d.rectangle(0, 0, 2400, 180);
        d.rectangle(0, 0, 180, 1200);
        ACCEPTED(d.cut(20, true));
        QCOMPARE(d.drawn("Cut Leftover"), str("v3: 200,1250 200,200 2500,200"));
        ACCEPTED(d.chop(0, 1, 5));
        QCOMPARE(d.said("leftover"), str("v3"));
        // No line is inside the rectangle that is kept.
        for (const SheetPtr& each : d.session.project().sheets)
            for (const LayerPtr& one : each->layers)
                if (one->name == str("Chop Contour"))
                    for (const ObjectPtr& object : one->objects) {
                        const geom::Bounds box =
                            std::get<Path>(object->content).contours[0].bounds();
                        QVERIFY(box.max.x <= 200.001 || box.max.y <= 200.001);
                    }
    }

    // A hidden line, or one of another sheet size, says nothing about the waste.
    void leftoverThatDoesNotCount() {
        Drawing d;
        d.rectangle(100, 100, 800, 250);
        ACCEPTED(d.cut(100, false));
        const QString line = d.drawn("Cut Leftover");
        QVERIFY2(line.startsWith(str("v2: 0,450 2500,450")), qPrintable(line));
        ACCEPTED(d.run("layer.show", {{str("id"), str("l4")}, {str("visible"), false}}));
        ACCEPTED(d.chop(0, 1, 20));
        QVERIFY(!d.value.contains(str("leftover")));
        QCOMPARE(d.said("hidden"), str("0"));
        QVERIFY2(d.drawn().contains(str("0,625 2500,625")), qPrintable(d.drawn()));
    }

    void insideGroups() {
        Drawing d;
        d.rectangle(100, 100, 1000, 1000);
        d.rectangle(1200, 100, 1000, 1000);
        ACCEPTED(d.run("arrange.group", {{str("objects"), str("v1 v2")}}));
        ACCEPTED(d.chop(1, 0, 20));
        QVERIFY2(d.drawn().endsWith(str(": 1150,0 1150,1250")), qPrintable(d.drawn()));
    }

    void onItsSheetOnly() {
        Drawing d;
        d.rectangle(1000, 200, 500, 500, "l1");
        ACCEPTED(d.chop(1, 0, 10, "s2"));
        QCOMPARE(d.drawn(), str("v2: 1250,0 1250,1250"));
    }

    void refuses() {
        Drawing d;
        QCOMPARE(d.chop(1, 1, -1), str("out_of_range@clearance"));
        QCOMPARE(d.chop(-1, 1, 1), str("out_of_range@per_x"));
        QCOMPARE(d.chop(1, 101, 1), str("out_of_range@per_y"));
        QCOMPARE(d.chop(1, 1, 1, "s9"), str("not_found@sheet"));
    }
};

HOBEL_TEST_MAIN(TestChopCommands)
#include "tst_chop_commands.moc"
