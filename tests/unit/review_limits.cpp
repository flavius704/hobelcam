// SPDX-License-Identifier: EUPL-1.2
// Every kind of command that adds, in projects where what it adds just fits, or is one too much.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <vector>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::ContourBuilder;

namespace {

QString str(const char* text) { return QString::fromUtf8(text); }
QJsonArray xy(double x, double y) { return {x, y}; }

ObjectPtr leaf(const char* id, Contour contour, Live live = {}) {
    Path path;
    path.contours.push_back(std::move(contour));
    path.live = std::move(live);
    return std::make_shared<const Object>(Object{str(id), std::move(path), {}});
}

// As many boxes as the text has letters.
std::vector<Contour> boxes(const QString& text) {
    std::vector<Contour> all;
    for (qsizetype i = 0; i < text.size(); ++i)
        all.push_back(*geom::rectangleOutline({double(i) * 10, 300}, 5, 5, 0));
    return all;
}

const Registry& registry() {
    static const Registry made = [] {
        Registry r;
        const TextOutliner text = [](const TextShape& shape, const std::function<bool()>&)
            -> Result<std::vector<Contour>> { return boxes(shape.text); };
        const CurveTextOutliner onCurve = [](const CurveTextShape& shape,
                                             const std::function<bool()>&)
            -> Result<std::vector<Contour>> { return boxes(shape.text); };
        const DrawingReader reader = [](const CommandContext&,
                                        const ImportRequest&) -> Result<ImportedDrawing> {
            ImportedDrawing drawing;
            ImportedLayer layer;
            layer.name = str("Read");
            layer.objects = {{boxes(str("a"))}, {boxes(str("bc"))}};
            drawing.layers.push_back(std::move(layer));
            return drawing;
        };
        if (!(addStructureCommands(r) && addDrawCommands(r) && addTransformCommands(r) &&
              addArrangeCommands(r) && addShapeCommands(r) && addTextCommands(r, text) &&
              addCurveTextCommands(r, onCurve) && addImportCommand(r, reader)))
            qFatal("The commands do not follow the registry rules");
        return r;
    }();
    return made;
}

Project sample() {
    TextShape text;
    text.text = str("ab");
    text.family = str("F");
    text.em = 10;
    CurveTextShape curved{*ContourBuilder({0, 200}).lineTo({90, 200}).open()};
    curved.text = str("ab");
    curved.family = str("F");
    curved.em = 10;
    Object lettering{str("v9"), Path{boxes(str("ab")), text, {}, {}}, {}};
    Object along{str("v10"), Path{boxes(str("ab")), curved, {}, {}}, {}};
    Project p = test::emptyProject();
    p.sheets = {test::sheet(
        str("s1"), str("Front"),
        {test::layer(
            str("l1"), str("Cut"),
            {leaf("v1", *geom::rectangleOutline({10, 10}, 40, 20, 0),
                  RectangleShape{10, 10, 40, 20, 0}),
             leaf("v2", *ContourBuilder({40, 20}).arcTo({60, 20}, 1).arcTo({40, 20}, 1).close()),
             leaf("v3", *geom::polygonOutline({100, 100}, 10, 5, 0),
                  PolygonShape{100, 100, 10, 5, 0}),
             leaf("v4", *ContourBuilder({30, 0}).lineTo({30, 60}).open()),
             leaf("v5",
                  *ContourBuilder({150, 0}).lineTo({180, 0}).lineTo({180, 30}).lineTo({150, 30})
                       .open()),
             test::group(str("v6"), {leaf("v7", *ContourBuilder({0, 90}).lineTo({9, 90}).open()),
                                     leaf("v8", *ContourBuilder({0, 91}).lineTo({9, 91}).open())}),
             std::make_shared<const Object>(lettering),
             std::make_shared<const Object>(along)})})};
    p.next = {3, 3, 900000001};
    return p;
}

struct Count {
    qint64 objects = 0, segments = 0;
};
Count countOf(const std::vector<ObjectPtr>& objects) {
    Count all;
    for (const ObjectPtr& object : objects) {
        ++all.objects;
        if (const auto* group = std::get_if<Group>(&object->content)) {
            const Count more = countOf(group->children);
            all.objects += more.objects;
            all.segments += more.segments;
            continue;
        }
        const Path& path = std::get<Path>(object->content);
        for (const Contour& contour : path.contours)
            all.segments += qint64(contour.segments().size());
        if (const auto* text = std::get_if<CurveTextShape>(&path.live))
            all.segments += qint64(text->curve.segments().size());
    }
    return all;
}
Count countOf(const Project& p) {
    Count all;
    for (const SheetPtr& sheet : p.sheets)
        for (const LayerPtr& layer : sheet->layers) {
            const Count more = countOf(layer->objects);
            all.objects += more.objects;
            all.segments += more.segments;
        }
    return all;
}

ObjectPtr zigzag(qint64 lines) {
    ContourBuilder made({0, 0});
    for (qint64 i = 1; i <= lines; ++i)
        made.lineTo({double(i), double(i % 2)});
    return leaf("v900000000", *made.open());
}

// The sample with another sheet, whose one path is there so many times that this is the sum.
Project filled(qint64 objects, qint64 segments) {
    Project p = sample();
    const Count has = countOf(p);
    std::vector<ObjectPtr> many;
    if (objects > 0) {
        many.assign(std::size_t(objects - has.objects), zigzag(1));
    } else {
        const qint64 wanted = segments - has.segments;
        many.assign(std::size_t(wanted / 2000), zigzag(2000));
        if (wanted % 2000 > 0)
            many.push_back(zigzag(wanted % 2000));
    }
    p.sheets.push_back(test::sheet(str("s2"), str("Full"), {test::layer(str("l2"), str("Full"), many)}));
    return p;
}

QString codeOf(const Result<Reply>& reply) {
    return reply ? str("accepted") : reply.error().code;
}

} // namespace

class ReviewLimits : public QObject {
    Q_OBJECT

private slots:
    // The batch goes over, comes back and goes over again: the last time counts.
    void namesTheStepOfABatch() {
        const auto step = [](const char* command, QJsonObject with) {
            return QJsonObject{{str("name"), str(command)}, {str("args"), with}};
        };
        const auto line = step(
            "draw.line", {{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}});
        const auto drop = step("arrange.delete", {{str("objects"), str("$0.id")}});
        const auto rename = step("layer.rename", {{str("id"), str("l1")}, {str("name"), str("a")}});
        Session session(registry(), filled(kMostObjects - 1, 0));
        const ProjectPtr start = session.version();
        const auto run = [&](const QJsonArray& steps) {
            return session.run(str("project.batch"), {{str("steps"), steps}}, Author::Mcp);
        };
        const auto refused = run({line, line, drop, rename, line, rename});
        QCOMPARE(codeOf(refused), str("out_of_range"));
        QCOMPARE(refused.error().step.value_or(-1), 4);
        QVERIFY(session.version() == start && !session.canUndo());

        const auto fits = run({line, line, drop, rename});
        QCOMPARE(codeOf(fits), str("accepted"));
        QCOMPARE(countOf(session.project()).objects, qint64(kMostObjects));
    }
    void justFits_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        const auto row = [](const char* name, QJsonObject args, const char* more = "") {
            QTest::addRow("%s%s", name, more) << str(name) << args;
        };
        const auto drawn = [&](const char* name, QJsonObject args) {
            args[str("on")] = str("l1");
            row(name, args);
        };
        const auto on = [](const char* objects, QJsonObject args = {}) {
            args[str("objects")] = str(objects);
            return args;
        };
        const QString name = str("name"), args = str("args"), radius = str("radius"),
                      by = str("by"), sheet = str("sheet"), object = str("object");
        drawn("draw.line", {{str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}});
        drawn("draw.arc", {{str("centre"), xy(0, 0)}, {radius, 9}, {str("sweep"), 300}});
        drawn("draw.circle", {{str("centre"), xy(0, 0)}, {radius, 9}});
        drawn("draw.ellipse", {{str("centre"), xy(0, 0)}, {str("radii"), xy(9, 5)}});
        drawn("draw.rectangle", {{str("corner"), xy(0, 0)}, {str("size"), xy(9, 5)}});
        drawn("draw.polygon", {{str("centre"), xy(0, 0)}, {radius, 9}, {str("vertices"), 7}});
        drawn("draw.star", {{str("centre"), xy(0, 0)}, {str("outer"), 9}, {str("inner"), 5},
                            {str("tips"), 7}});
        drawn("draw.text", {{str("text"), str("abc")}, {str("family"), str("F")}, {str("em"), 5},
                            {str("at"), xy(0, 0)}});
        drawn("draw.curvetext", {{str("text"), str("abc")}, {str("family"), str("F")},
                                 {str("em"), 5}, {str("along"), str("v5")}});
        row("arrange.copy", on("v6", {{by, xy(5, 5)}}));
        row("arrange.copy", on("v10", {{by, xy(5, 5)}}), " of a text along a curve");
        row("arrange.group", on("v1 v3"));
        row("transform.array", on("v1 v6", {{str("kind"), str("grid")}, {str("columns"), 3},
                                            {str("spacing"), xy(200, 0)}}));
        row("transform.scale", on("v2", {{str("x"), 2}, {str("y"), 0.5}}));
        row("transform.skew", on("v2", {{str("x"), 20}}));
        row("path.offset", on("v1", {{str("distance"), 2}}));
        row("path.split", {{object, str("v5")}, {str("at"), QJsonArray{QJsonValue(xy(165, 0))}}});
        row("path.break-apart", on("v1", {{str("into"), str("segments")}}));
        row("path.close", on("v5"));
        row("path.trim", {{object, str("v4")}, {str("at"), xy(30, 20)}});
        row("node.add", {{object, str("v5")}, {str("at"), xy(165, 0)}});
        row("corner.fillet", on("v1", {{radius, 2}}));
        row("corner.chamfer", on("v1", {{str("distance"), 2}}));
        row("corner.dogbone", on("v1", {{radius, 2}, {str("side"), str("inside")}}));
        row("sheet.duplicate", {{str("id"), str("s1")}});
        row("path.cut-leftover", {{sheet, str("s1")}, {str("distance"), 5}});
        row("path.chop-contour", {{sheet, str("s1")}, {str("per_x"), 1}, {str("per_y"), 0},
                                  {str("clearance"), 0}});
        row("shape.polygon", {{object, str("v3")}, {str("vertices"), 9}});
        row("shape.text", {{object, str("v9")}, {str("text"), str("abcd")}});
        row("shape.curvetext", {{object, str("v10")}, {str("text"), str("abcd")}});
        row("shape.curvetext", {{object, str("v10")}, {str("along"), str("v5")}},
            " with only a longer curve");
        row("project.import", {{sheet, str("s1")}, {str("file"), str("/a.dxf")}});
        const auto step = [&](const char* command, QJsonObject with) {
            return QJsonObject{{name, str(command)}, {args, with}};
        };
        row("project.batch",
            {{str("steps"),
              QJsonArray{step("arrange.copy", on("v1", {{by, xy(1, 1)}})),
                         step("arrange.copy", on("$0.ids", {{by, xy(1, 1)}}))}}});
    }
    void justFits() {
        QFETCH(const QString, name);
        QFETCH(const QJsonObject, args);
        Session free(registry(), sample());
        const Count before = countOf(free.project());
        const auto done = free.run(name, args, Author::Mcp);
        QVERIFY2(done, done ? "" : qPrintable(done.error().code + u' ' + done.error().message));
        const Count after = countOf(free.project());
        const Count more{after.objects - before.objects, after.segments - before.segments};
        QVERIFY2(more.objects > 0 || more.segments > 0, "it is no command that adds");

        const auto judge = [&](bool ofObjects, qint64 growth, qint64 most) -> QString {
            for (const qint64 over : {0, 1}) {
                const qint64 sum = most - growth + over;
                Session session(registry(), ofObjects ? filled(sum, 0) : filled(0, sum));
                const Count was = countOf(session.project());
                if ((ofObjects ? was.objects : was.segments) != sum)
                    return str("the test is wrong");
                const ProjectPtr start = session.version();
                QJsonObject dry = args;
                dry[str("dry_run")] = true;
                const auto tried = session.run(name, dry, Author::Mcp);
                const auto reply = session.run(name, args, Author::Mcp);
                const QString wanted = str(over ? "out_of_range" : "accepted");
                if (codeOf(reply) != wanted || codeOf(tried) != wanted)
                    return QStringLiteral("%1 over: %2, dry %3")
                        .arg(over)
                        .arg(codeOf(reply), codeOf(tried));
                if (over) {
                    if (session.version() != start || session.canUndo())
                        return str("refused, but changed something");
                    if (reply.error().message.isEmpty() || reply.error().hint.isEmpty())
                        return str("no word about it");
                    continue;
                }
                const Count is = countOf(session.project());
                if ((ofObjects ? is.objects : is.segments) != most)
                    return str("not at the limit");
                for (const char* back : {"project.undo", "project.redo"})
                    if (const auto moved = session.run(str(back), {}, Author::Mcp); !moved)
                        return str(back) + u": " + moved.error().message;
                const auto line = session.run(
                    str("draw.line"),
                    {{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(1, 1)}},
                    Author::Mcp);
                if (codeOf(line) != u"out_of_range")
                    return u"a line more: " + codeOf(line);
                for (const char* same : {"transform.move", "arrange.delete"}) {
                    QJsonObject with{{str("objects"), str("v6")}};
                    if (same[0] == 't')
                        with[str("by")] = xy(1, 0);
                    if (const auto less = session.run(str(same), with, Author::Mcp); !less)
                        return str(same) + u": " + less.error().message;
                }
            }
            return {};
        };
        if (more.objects > 0)
            QCOMPARE(judge(true, more.objects, kMostObjects), QString());
        if (more.segments > 0)
            QCOMPARE(judge(false, more.segments, kMostSegments), QString());
    }

    // Past the limit already: what lessens or keeps goes on, also one of the two at a time.
    void pastThem() {
        for (const bool ofObjects : {true, false}) {
            Session session(registry(), ofObjects ? filled(kMostObjects + 10, 0)
                                                  : filled(0, kMostSegments + 10));
            const auto code = [&](const char* name, const QJsonObject& args) {
                return codeOf(session.run(str(name), args, Author::Mcp));
            };
            const QString objects = str("objects");
            QCOMPARE(code("layer.rename", {{str("id"), str("l1")}, {str("name"), str("A")}}),
                     str("accepted"));
            QCOMPARE(code("layer.add", {{str("sheet"), str("s1")}}), str("accepted"));
            // One more object, and no segment.
            QCOMPARE(code("arrange.group", {{objects, str("v1 v3")}}),
                     ofObjects ? str("out_of_range") : str("accepted"));
            if (!ofObjects)
                QCOMPARE(code("project.undo", {}), str("accepted"));
            QCOMPARE(code("arrange.copy", {{objects, str("v4")}, {str("by"), xy(1, 1)}}),
                     str("out_of_range"));
            QCOMPARE(code("arrange.ungroup", {{objects, str("v6")}}), str("accepted"));
            QCOMPARE(code("arrange.delete", {{objects, str("v1")}}), str("accepted"));
            QCOMPARE(code("project.undo", {}), str("accepted"));
            QCOMPARE(code("project.redo", {}), str("accepted"));
            QCOMPARE(code("sheet.remove", {{str("id"), str("s2")}}), str("accepted"));
            QCOMPARE(code("arrange.copy", {{objects, str("v4")}, {str("by"), xy(1, 1)}}),
                     str("accepted"));
            QCOMPARE(code("project.undo", {}), str("accepted"));
            QCOMPARE(code("project.undo", {}), str("accepted")); // the full sheet is back
        }
    }

    // Past one limit there is still room up to the other, and not more (M4-39).
    void upToTheOtherLimit() {
        const auto both = [](qint64 objects, qint64 segments) {
            // Many small ones, and large ones for the segments that are left.
            const Count has = countOf(sample());
            const qint64 large = segments / 2000 + 1;
            const qint64 small = objects - has.objects - large;
            const qint64 left = segments - has.segments - small;
            std::vector<ObjectPtr> many(std::size_t(small), zigzag(1));
            many.insert(many.end(), std::size_t(large - 1), zigzag(left / large));
            many.push_back(zigzag(left - (large - 1) * (left / large)));
            Project p = sample();
            p.sheets.push_back(
                test::sheet(str("s2"), str("Full"), {test::layer(str("l2"), str("Full"), many)}));
            return p;
        };
        const auto copy = [](const char* id) {
            return QJsonObject{{str("objects"), str(id)}, {str("by"), xy(1, 1)}};
        };
        const auto corners = [](int count) {
            return QJsonObject{{str("object"), str("v3")}, {str("vertices"), count}};
        };
        {
            Session session(registry(), both(kMostObjects - 1, kMostSegments + 7));
            QCOMPARE(countOf(session.project()).objects, qint64(kMostObjects - 1));
            QCOMPARE(countOf(session.project()).segments, qint64(kMostSegments + 7));
            const auto run = [&](const char* name, const QJsonObject& args) {
                return session.run(str(name), args, Author::Mcp);
            };
            QCOMPARE(codeOf(run("arrange.group", {{str("objects"), str("v1 v3")}})),
                     str("accepted"));
            const auto more = run("arrange.group", {{str("objects"), str("v4 v5")}});
            QCOMPARE(codeOf(more), str("out_of_range"));
            QVERIFY2(more.error().message.contains(u"objects"), qPrintable(more.error().message));
            // Fewer segments and as many objects.
            QCOMPARE(codeOf(run("shape.polygon", corners(4))), str("accepted"));
            QCOMPARE(codeOf(run("shape.polygon", corners(5))), str("out_of_range"));
        }
        {
            Session session(registry(), both(kMostObjects + 7, kMostSegments - 2));
            const auto run = [&](const char* name, const QJsonObject& args) {
                return session.run(str(name), args, Author::Mcp);
            };
            QCOMPARE(codeOf(run("shape.polygon", corners(7))), str("accepted"));
            const auto more = run("shape.polygon", corners(8));
            QCOMPARE(codeOf(more), str("out_of_range"));
            QVERIFY2(more.error().message.contains(u"segments"), qPrintable(more.error().message));
            const auto one = run("arrange.copy", copy("v4"));
            QCOMPARE(codeOf(one), str("out_of_range"));
            QVERIFY2(one.error().message.contains(u"objects"), qPrintable(one.error().message));
            QVERIFY(!one.error().hint.contains(u"copies"));
            // Two objects less, then one more: still past it, and more than it was just now.
            QCOMPARE(codeOf(run("arrange.delete", {{str("objects"), str("v4 v5")}})),
                     str("accepted"));
            QCOMPARE(codeOf(run("arrange.group", {{str("objects"), str("v1 v3")}})),
                     str("out_of_range"));
        }
        {
            Session session(registry(), both(kMostObjects + 7, kMostSegments + 7));
            for (const char* id : {"v4", "v6"})
                QCOMPARE(codeOf(session.run(str("arrange.copy"), copy(id), Author::Mcp)),
                         str("out_of_range"));
            QCOMPARE(codeOf(session.run(str("arrange.ungroup"), {{str("objects"), str("v6")}},
                                        Author::Mcp)),
                     str("accepted"));
        }
    }
};

HOBEL_TEST_MAIN(ReviewLimits)
#include "review_limits.moc"
