// SPDX-License-Identifier: EUPL-1.2
// Every kind of command that adds, in projects where what it adds just fits, or is one too much.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QTest>

#include <array>
#include <optional>
#include <random>
#include <utility>
#include <vector>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::ContourBuilder;

namespace {

// How often the random batches have to end in each way, so that they say something. With
// sanitizers there is a third of the rounds, and so a third is asked for.
constexpr int kEnough = hobel::test::kIsSanitized ? 1 : 5;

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

// Many small objects, and large ones for the segments that are left.
Project filledBoth(qint64 objects, qint64 segments) {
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
}

QString codeOf(const Result<Reply>& reply) {
    return reply ? str("accepted") : reply.error().code;
}

} // namespace

class ReviewLimits : public QObject {
    Q_OBJECT

    // What each batch says against running its beginnings one by one: the step named is the
    // last one from which on every beginning is refused.
    static void blamesAsBeginningsDo(unsigned seed) {
        std::mt19937 dice(seed);
        const auto pick = [&](int of) { return int(dice() % unsigned(of)); };
        const auto step = [](const char* command, QJsonObject with) {
            return QJsonObject{{str("name"), str(command)}, {str("args"), with}};
        };
        QMap<int, int> blamed;
        int accepted = 0;
        for (int round = 0; round < (hobel::test::kIsSanitized ? 7 : 20); ++round) {
            QJsonArray steps;
            std::vector<int> made; // steps whose objects are still there
            const int count = 3 + pick(6);
            for (int i = 0; i < count; ++i) {
                const int kind = pick(6);
                const QString last =
                    made.empty() ? QString() : QStringLiteral("$%1.id").arg(made.back());
                if (kind == 0 && !made.empty()) {
                    steps.append(step("arrange.delete", {{str("objects"), last}}));
                    made.pop_back();
                } else if (kind == 1) {
                    steps.append(step("layer.rename",
                                      {{str("id"), str("l1")}, {str("name"), QString::number(i)}}));
                } else if (kind == 2) {
                    // This one asks for room itself, so it can be refused at once.
                    steps.append(step("shape.polygon", {{str("object"), str("v3")},
                                                        {str("vertices"), 3 + pick(4)}}));
                } else {
                    steps.append(kind == 3
                                     ? step("draw.line", {{str("on"), str("l1")},
                                                          {str("from"), xy(0, 0)},
                                                          {str("to"), xy(5, 5)}})
                                     : step("draw.polygon", {{str("on"), str("l1")},
                                                             {str("centre"), xy(0, 0)},
                                                             {str("radius"), 9},
                                                             {str("vertices"), 3 + pick(3)}}));
                    made.push_back(i);
                }
            }
            const bool ofObjects = pick(2) == 0;
            const Project full =
                ofObjects ? filled(kMostObjects - pick(3), 0) : filled(0, kMostSegments - pick(9));
            Session session(registry(), full);
            const ProjectPtr start = session.version();
            const auto run = [&](const QJsonArray& some, bool dry) {
                QJsonObject args{{str("steps"), some}};
                if (dry)
                    args[str("dry_run")] = true;
                return session.run(str("project.batch"), args, Author::Mcp);
            };
            int wanted = -1;
            QJsonArray some;
            for (int i = 0; i < count; ++i) {
                some.append(steps[i]);
                const auto tried = run(some, true);
                QVERIFY2(tried || tried.error().code == u"out_of_range",
                         tried ? "" : qPrintable(tried.error().message));
                if (tried)
                    wanted = -1;
                else if (wanted < 0)
                    wanted = i;
            }
            const auto reply = run(steps, false);
            if (wanted < 0) {
                QCOMPARE(codeOf(reply), str("accepted"));
                ++accepted;
                continue;
            }
            QCOMPARE(codeOf(reply), str("out_of_range"));
            QCOMPARE(reply.error().step.value_or(-1), wanted);
            QVERIFY(!reply.error().hint.isEmpty());
            QVERIFY(session.version() == start && !session.canUndo() && session.revision() == 0);
            ++blamed[wanted];
        }
        QString said;
        for (auto it = blamed.cbegin(); it != blamed.cend(); ++it)
            said += QStringLiteral("step %1: %2, ").arg(it.key()).arg(it.value());
        qInfo("%d accepted; %s", accepted, qPrintable(said));
        // A third of the batches, so a third of what all of them have to bring.
        QVERIFY(accepted > kEnough / 3 && blamed.size() > (hobel::test::kIsSanitized ? 1 : 3));
    }

    static void rowsThatJustFit(int part) {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        int count = 0;
        const auto row = [&](const char* name, QJsonObject args, const char* more = "") {
            if (count++ % 4 == part)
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
    static void judgeWhatJustFits() {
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
    // In four parts for the time they take.
    void justFits_data() { rowsThatJustFit(0); }
    void justFits() { judgeWhatJustFits(); }
    void justFits2_data() { rowsThatJustFit(1); }
    void justFits2() { judgeWhatJustFits(); }
    void justFits3_data() { rowsThatJustFit(2); }
    void justFits3() { judgeWhatJustFits(); }
    void justFits4_data() { rowsThatJustFit(3); }
    void justFits4() { judgeWhatJustFits(); }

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

    // ---- Which step of a batch made too much (M4-41)

    // By chance, and in three parts for the time they take.
    void blamesLikeItsBeginnings() { blamesAsBeginningsDo(41); }
    void blamesLikeItsBeginnings2() { blamesAsBeginningsDo(42); }
    void blamesLikeItsBeginnings3() { blamesAsBeginningsDo(43); }

    // The limit the refusal speaks of is what the step named went over, not another one that a
    // later step made good.
    void blamesForItsOwnLimit() {
        const auto step = [](const char* command, QJsonObject with) {
            return QJsonObject{{str("name"), str(command)}, {str("args"), with}};
        };
        const auto line = step(
            "draw.line", {{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}});
        // Room for two objects, and for no segment.
        const Count has = countOf(sample());
        const qint64 large = 1999, small = kMostObjects - 2 - has.objects - large;
        const qint64 left = kMostSegments - has.segments - small;
        std::vector<ObjectPtr> many(std::size_t(small), zigzag(1));
        many.insert(many.end(), std::size_t(large - 1), zigzag(left / large));
        Object last = *zigzag(left - (large - 1) * (left / large));
        last.id = str("v899999999");
        many.push_back(std::make_shared<const Object>(std::move(last)));
        Project p = sample();
        p.sheets.push_back(
            test::sheet(str("s2"), str("Full"), {test::layer(str("l2"), str("Full"), many)}));
        Session session(registry(), std::move(p));
        QCOMPARE(countOf(session.project()).objects, qint64(kMostObjects - 2));
        QCOMPARE(countOf(session.project()).segments, qint64(kMostSegments));
        // 0: too many segments. 3: too many objects. 5: only the objects are left.
        const auto reply = session.run(
            str("project.batch"),
            {{str("steps"),
              QJsonArray{line,
                         step("layer.rename", {{str("id"), str("l1")}, {str("name"), str("A")}}),
                         line, line, line,
                         step("arrange.delete", {{str("objects"), str("v899999999")}})}}},
            Author::Mcp);
        QCOMPARE(codeOf(reply), str("out_of_range"));
        QVERIFY2(reply.error().message.contains(u"objects"), qPrintable(reply.error().message));
        QCOMPARE(reply.error().step.value_or(-1), 3);
    }

    // A step that asks for room before it makes anything is not to blame if an earlier one took it.
    void blamesWhoTookTheRoom() {
        const auto step = [](const char* command, QJsonObject with) {
            return QJsonObject{{str("name"), str(command)}, {str("args"), with}};
        };
        const auto line = step(
            "draw.line", {{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}});
        const auto name = step("layer.rename", {{str("id"), str("l1")}, {str("name"), str("A")}});
        const auto copies =
            step("arrange.copy", {{str("objects"), str("v1")}, {str("by"), xy(1, 1)}});
        const auto blamed = [&](const QJsonArray& steps, int room) {
            Session session(registry(), filled(kMostObjects - room, 0));
            const ProjectPtr start = session.version();
            const auto reply =
                session.run(str("project.batch"), {{str("steps"), steps}}, Author::Mcp);
            if (codeOf(reply) != u"out_of_range" || session.version() != start)
                return std::pair(-2, QString());
            return std::pair(reply.error().step.value_or(-1), reply.error().argument);
        };
        QCOMPARE(blamed({name, line, name, copies}, 0), std::pair(1, QString()));
        QCOMPARE(blamed({name, line, name, copies}, 1), std::pair(3, str("objects")));
        QCOMPARE(blamed({line, copies}, 0), std::pair(0, QString()));
        QCOMPARE(blamed({copies}, 0), std::pair(0, str("objects")));
    }

    // With one step there is nothing to look for, so it is not run again.
    void looksOnlyAmongSeveral() {
        struct Watch : RunWatch {
            int looks = 0;
            bool isCancelled() const override { return false; }
            void progress(std::optional<double> fraction, const QString&) override {
                looks += !fraction;
            }
            std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
        };
        const auto line = QJsonObject{
            {str("name"), str("draw.line")},
            {str("args"),
             QJsonObject{{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}}}};
        for (const int steps : {1, 2}) {
            Session session(registry(), filled(kMostObjects, 0));
            Watch watch;
            const auto reply = session.run(
                str("project.batch"),
                {{str("steps"), steps == 1 ? QJsonArray{line} : QJsonArray{line, line}}},
                Author::Mcp, 0, &watch);
            QCOMPARE(codeOf(reply), str("out_of_range"));
            QCOMPARE(reply.error().step.value_or(-1), 0);
            QCOMPARE(watch.looks, steps == 1 ? 0 : 2);
        }
    }

    // Given up at any question, also while it looks for the step: nothing has changed, and what
    // comes next gets the ids it would have had.
    void givenUpWhileLooking() {
        struct Watch : RunWatch {
            int left = 0;
            mutable int asked = 0;
            std::vector<std::optional<double>> fractions;
            QStringList messages;
            bool isCancelled() const override { return ++asked > left; }
            void progress(std::optional<double> fraction, const QString& message) override {
                fractions.push_back(fraction);
                messages << message;
            }
            std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
        };
        const auto line = QJsonObject{
            {str("name"), str("draw.line")},
            {str("args"),
             QJsonObject{{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}}}};
        const QJsonObject args{{str("steps"), QJsonArray{line, line, line, line}}};
        Session session(registry(), filled(kMostObjects - 2, 0));
        const ProjectPtr start = session.version();
        Watch whole;
        whole.left = 1 << 20;
        const auto refused = session.run(str("project.batch"), args, Author::Mcp, 0, &whole);
        QCOMPARE(codeOf(refused), str("out_of_range"));
        QCOMPARE(refused.error().step.value_or(-1), 2);
        // It never goes back: what comes second has no fraction.
        double last = 0;
        bool isOpen = false;
        for (const auto& fraction : whole.fractions) {
            QVERIFY(!isOpen || !fraction);
            isOpen = !fraction;
            QVERIFY(!fraction || *fraction >= last);
            last = fraction.value_or(last);
        }
        QVERIFY(isOpen);
        qInfo("%d questions; %s", whole.asked, qPrintable(whole.messages.join(u" | ")));
        for (int left = 0; left < whole.asked; ++left) {
            Watch watch;
            watch.left = left;
            const auto reply = session.run(str("project.batch"), args, Author::Mcp, 0, &watch);
            QCOMPARE(codeOf(reply), str("cancelled"));
            QCOMPARE(watch.asked, left + 1);
            QVERIFY(session.version() == start && !session.canUndo());
        }
        const auto fits = session.run(str("project.batch"),
                                      {{str("steps"), QJsonArray{line, line}}}, Author::Mcp);
        QCOMPARE(codeOf(fits), str("accepted"));
        QCOMPARE(fits.value().changes.created,
                 (std::vector<Id>{str("v900000001"), str("v900000002")}));
    }

    // A refusal in the middle of the history: Redo is still there. And the unchanged_ arguments
    // are looked at before anything runs.
    void leavesTheHistory() {
        const auto line = QJsonObject{
            {str("name"), str("draw.line")},
            {str("args"),
             QJsonObject{{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}}}};
        Session session(registry(), filled(kMostObjects - 1, 0));
        const auto run = [&](const char* name, const QJsonObject& args) {
            return session.run(str(name), args, Author::Mcp);
        };
        QCOMPARE(codeOf(run("layer.rename", {{str("id"), str("l1")}, {str("name"), str("A")}})),
                 str("accepted"));
        QCOMPARE(codeOf(run("project.undo", {})), str("accepted"));
        const auto revision = session.revision();
        QJsonObject args{{str("steps"), QJsonArray{line, line}}};
        QCOMPARE(run("project.batch", args).error().step.value_or(-1), 1);
        QVERIFY(session.canRedo() && session.revision() == revision);
        args[str("unchanged_since")] = qint64(revision);
        args[str("unchanged_ids")] = QJsonArray{str("v1")};
        QCOMPARE(codeOf(run("project.batch", args)), str("out_of_range"));
        args[str("if_revision")] = qint64(revision) + 5;
        const auto other = run("project.batch", args);
        QVERIFY(!other && other.error().code != u"out_of_range" && !other.error().step);
        QCOMPARE(codeOf(run("project.redo", {})), str("accepted"));
        // Past the limit already, only what adds is blamed.
        Session past(registry(), filled(kMostObjects + 5, 0));
        const auto drop = QJsonObject{{str("name"), str("arrange.delete")},
                                      {str("args"), QJsonObject{{str("objects"), str("v4 v5")}}}};
        const auto reply =
            past.run(str("project.batch"),
                     {{str("steps"), QJsonArray{drop, line, line, line, line}}}, Author::Mcp);
        QCOMPARE(codeOf(reply), str("out_of_range"));
        QCOMPARE(reply.error().step.value_or(-1), 3);
    }

    // A file is read again to find the step. It may be another one by then, or gone.
    void readsAgain() {
        int reads = 0;
        int most = 3;
        int inSecond = 1;
        Registry r;
        QVERIFY(addDrawCommands(r) && addStructureCommands(r) &&
                addImportCommand(
                    r, [&](const CommandContext&, const ImportRequest&) -> Result<ImportedDrawing> {
                        if (++reads > most)
                            return Error{
                                str("cannot_read"), str("The file is gone."), {}, str("file")};
                        ImportedDrawing drawing;
                        ImportedLayer layer;
                        layer.name = str("Read");
                        const int objects = reads == 2 ? inSecond : 1;
                        for (int i = 0; i < objects; ++i)
                            layer.objects.push_back({boxes(str("a"))});
                        drawing.layers.push_back(std::move(layer));
                        return drawing;
                    }));
        const auto line = QJsonObject{
            {str("name"), str("draw.line")},
            {str("args"),
             QJsonObject{{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}}}};
        const auto read = QJsonObject{
            {str("name"), str("project.import")},
            {str("args"), QJsonObject{{str("sheet"), str("s1")}, {str("file"), str("/a.dxf")}}}};
        const QJsonObject args{{str("steps"), QJsonArray{read, line, line}}};
        for (const int may : {2, 1}) {
            Session session(r, filled(kMostObjects - 2, 0));
            const ProjectPtr start = session.version();
            reads = 0;
            most = may;
            const auto reply = session.run(str("project.batch"), args, Author::Mcp);
            qInfo("%d reads: %s at %d", reads, qPrintable(codeOf(reply)),
                  reply.error().step.value_or(-1));
            QCOMPARE(reads, 2);
            QVERIFY(!reply && session.version() == start);
            QCOMPARE(reply.error().step.value_or(-1), may == 2 ? 2 : 0);
        }
        // With one object more in it the line before the right one would be blamed. With two more
        // it does not fit any longer, which is then what is wrong.
        most = 2;
        for (const int objects : {2, 3}) {
            inSecond = objects;
            reads = 0;
            Session changed(r, filled(kMostObjects - 2, 0));
            const auto reply = changed.run(str("project.batch"), args, Author::Mcp);
            QCOMPARE(codeOf(reply), str("out_of_range"));
            QCOMPARE(reply.error().step, objects == 2 ? std::nullopt : std::optional(0));
        }
    }

    // How long it takes, for the review.
    void takes() {
        const auto line = QJsonObject{
            {str("name"), str("draw.line")},
            {str("args"),
             QJsonObject{{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}}}};
        for (const int count : {1, 100, 1000}) {
            if (hobel::test::kIsSanitized && count != 100)
                continue;
            QJsonArray steps;
            for (int i = 0; i < count; ++i)
                steps.append(line);
            for (const int over : {0, 1}) {
                Session session(registry(), filled(kMostObjects - count + over, 0));
                QElapsedTimer clock;
                clock.start();
                const auto reply =
                    session.run(str("project.batch"), {{str("steps"), steps}}, Author::Mcp);
                qInfo("%d steps, %s: %lld ms", count, qPrintable(codeOf(reply)),
                      static_cast<long long>(clock.elapsed()));
                QCOMPARE(codeOf(reply), str(over ? "out_of_range" : "accepted"));
                if (over)
                    QCOMPARE(reply.error().step.value_or(-1), count - 1);
            }
        }
    }

    // ---- The step named for each limit (M4-42)

    // Against sums done here, without running any step: random batches around both limits, also in
    // projects that are past one or both before.
    void blamesByTheSums() {
        std::mt19937 dice(42);
        const auto pick = [&](int of) { return int(dice() % unsigned(of)); };
        const auto step = [](const char* command, QJsonObject with) {
            return QJsonObject{{str("name"), str(command)}, {str("args"), with}};
        };
        struct Sum {
            std::array<qint64, 2> n{}; // objects, segments
        };
        const std::array<qint64, 2> most{kMostObjects, kMostSegments};
        const auto past = [&](std::size_t of, const Sum& were, const Sum& now) {
            return now.n[of] > most[of] && now.n[of] > were.n[of];
        };
        int accepted = 0, atTheEnd = 0, byItself = 0, forEarlier = 0;
        for (int round = 0; round < (hobel::test::kIsSanitized ? 50 : 150); ++round) {
            const Sum were{{kMostObjects - 5 + pick(9), kMostSegments - 12 + pick(18)}};
            Sum now = were;
            QJsonArray steps;
            std::vector<Sum> after;
            std::vector<std::pair<int, Sum>> made; // what steps made that is still there
            int corners = 5;                       // of v3
            std::optional<std::pair<std::size_t, std::size_t>> noRoom; // the step and the limit
            const int count = 1 + pick(9);
            for (int i = 0; i < count; ++i) {
                Sum more;
                bool asks = false;
                const int kind = pick(8);
                if (kind == 0 && !made.empty()) {
                    const auto [at, had] = made.back();
                    made.pop_back();
                    steps.append(step("arrange.delete",
                                      {{str("objects"), QStringLiteral("$%1.id").arg(at)}}));
                    more = {{-had.n[0], -had.n[1]}};
                } else if (kind == 1) {
                    steps.append(step("layer.rename",
                                      {{str("id"), str("l1")}, {str("name"), QString::number(i)}}));
                } else if (kind == 2) {
                    const int wanted = 3 + pick(8);
                    steps.append(step("shape.polygon",
                                      {{str("object"), str("v3")}, {str("vertices"), wanted}}));
                    more.n[1] = wanted - std::exchange(corners, wanted);
                    asks = true;
                } else if (kind == 3) {
                    steps.append(
                        step("arrange.copy", {{str("objects"), str("v6")}, {str("by"), xy(1, 1)}}));
                    more = {{3, 2}};
                    asks = true;
                } else if (kind == 4) {
                    steps.append(step("project.import",
                                      {{str("sheet"), str("s1")}, {str("file"), str("/a.dxf")}}));
                    more = {{2, 12}};
                    asks = true;
                } else {
                    const int sides = kind == 5 ? 1 : 3 + pick(5);
                    steps.append(sides == 1 ? step("draw.line", {{str("on"), str("l1")},
                                                                 {str("from"), xy(0, 0)},
                                                                 {str("to"), xy(5, 5)}})
                                            : step("draw.polygon", {{str("on"), str("l1")},
                                                                    {str("centre"), xy(0, 0)},
                                                                    {str("radius"), 9},
                                                                    {str("vertices"), sides}}));
                    more = {{1, sides}};
                    made.emplace_back(i, more);
                }
                if (noRoom)
                    continue; // the rest is never run
                const Sum next{{now.n[0] + more.n[0], now.n[1] + more.n[1]}};
                for (const std::size_t of : {std::size_t(0), std::size_t(1)})
                    if (asks && !noRoom && past(of, now, next))
                        noRoom = std::pair(std::size_t(i), of);
                if (!noRoom) {
                    now = next;
                    after.push_back(now);
                }
            }
            std::optional<std::size_t> limit;
            if (noRoom)
                limit = noRoom->second;
            else if (past(0, were, now))
                limit = 0;
            else if (past(1, were, now))
                limit = 1;

            Session session(registry(), filledBoth(were.n[0], were.n[1]));
            const ProjectPtr start = session.version();
            const auto reply =
                session.run(str("project.batch"), {{str("steps"), steps}}, Author::Mcp);
            const QByteArray what = QJsonDocument(steps).toJson(QJsonDocument::Compact) + " from " +
                                    QByteArray::number(were.n[0]) + ' ' +
                                    QByteArray::number(were.n[1]);
            if (!limit) {
                QVERIFY2(reply, what);
                const Count has = countOf(session.project());
                QCOMPARE(has.objects, now.n[0]);
                QCOMPARE(has.segments, now.n[1]);
                ++accepted;
                continue;
            }
            QVERIFY2(codeOf(reply) == u"out_of_range", what);
            int wanted = -1;
            if (past(*limit, were, now)) {
                bool wasPast = false;
                for (std::size_t i = 0; i < after.size(); ++i) {
                    const bool isPast = past(*limit, were, after[i]);
                    if (isPast && !wasPast)
                        wanted = int(i);
                    wasPast = isPast;
                }
                ++(noRoom ? forEarlier : atTheEnd);
                // The sum it speaks of is the one that was reached.
                QVERIFY2(reply.error().message.contains(QString::number(now.n[*limit])), what);
                QVERIFY2(reply.error().argument.isEmpty(), what);
            } else {
                wanted = int(noRoom->first);
                ++byItself;
                QVERIFY2(!reply.error().argument.isEmpty(), what);
            }
            QVERIFY2(reply.error().message.contains(*limit == 0 ? u"objects" : u"segments"), what);
            QVERIFY2(reply.error().step == wanted,
                     what + ": step " + QByteArray::number(reply.error().step.value_or(-1)) +
                         " instead of " + QByteArray::number(wanted));
            QVERIFY(session.version() == start && !session.canUndo() && session.revision() == 0);
        }
        qInfo("%d accepted, refused: %d at the end, %d without room, %d for an earlier one",
              accepted, atTheEnd, byItself, forEarlier);
        QVERIFY(accepted > kEnough && atTheEnd > kEnough && byItself > kEnough &&
                forEarlier > kEnough);
    }

    // The same with a step that finds no room after another one took it, given up at any question.
    void givenUpAfterNoRoom() {
        struct Watch : RunWatch {
            int left = 1 << 20;
            mutable int asked = 0;
            int looks = 0;
            std::vector<std::optional<double>> fractions;
            bool isCancelled() const override { return ++asked > left; }
            void progress(std::optional<double> fraction, const QString&) override {
                fractions.push_back(fraction);
                looks += !fraction;
            }
            std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
        };
        const auto step = [](const char* command, QJsonObject with) {
            return QJsonObject{{str("name"), str(command)}, {str("args"), with}};
        };
        const auto line = step(
            "draw.line", {{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}});
        const auto name = step("layer.rename", {{str("id"), str("l1")}, {str("name"), str("B")}});
        const auto copy =
            step("arrange.copy", {{str("objects"), str("v1")}, {str("by"), xy(1, 1)}});
        Session session(registry(), filled(kMostObjects - 1, 0));
        session.setSelection(std::vector<Id>{str("v2")});
        const auto run = [&](const char* command, const QJsonObject& args, Watch* watch = nullptr) {
            return session.run(str(command), args, Author::Mcp, 0, watch);
        };
        QCOMPARE(codeOf(run("layer.rename", {{str("id"), str("l1")}, {str("name"), str("A")}})),
                 str("accepted"));
        QCOMPARE(codeOf(run("project.undo", {})), str("accepted"));
        const ProjectPtr start = session.version();
        const auto revision = session.revision();
        const auto isAsBefore = [&] {
            return session.version() == start && session.revision() == revision &&
                   session.canRedo() && !session.canUndo();
        };
        QJsonObject args{{str("steps"), QJsonArray{line, name, line, name, copy, name}}};
        Watch whole;
        const auto refused = run("project.batch", args, &whole);
        QCOMPARE(codeOf(refused), str("out_of_range"));
        QCOMPARE(refused.error().step.value_or(-1), 2);
        QVERIFY(isAsBefore());
        // Only the steps before the one without room are looked at.
        QCOMPARE(whole.looks, 4);
        double last = 0;
        bool isOpen = false;
        for (const auto& fraction : whole.fractions) {
            QVERIFY(!isOpen || !fraction);
            isOpen = !fraction;
            QVERIFY(!fraction || *fraction >= last);
            last = fraction.value_or(last);
        }
        for (int left = 0; left < whole.asked; ++left) {
            Watch watch;
            watch.left = left;
            QCOMPARE(codeOf(run("project.batch", args, &watch)), str("cancelled"));
            QCOMPARE(watch.asked, left + 1);
            QVERIFY(isAsBefore());
        }
        args[str("dry_run")] = true;
        const auto dry = run("project.batch", args);
        QVERIFY(!dry && dry.error() == refused.error() && isAsBefore());
        // A batch in the batch is refused before anything runs, also where there is no room.
        const auto nested = run(
            "project.batch",
            {{str("steps"),
              QJsonArray{line, line, step("project.batch", {{str("steps"), QJsonArray{line}}})}}});
        QCOMPARE(codeOf(nested), str("not_in_batch"));
        QCOMPARE(nested.error().step.value_or(-1), 2);
        QCOMPARE(codeOf(run("project.redo", {})), str("accepted"));
        const auto fits = run("project.batch", {{str("steps"), QJsonArray{line, name}}});
        QCOMPARE(codeOf(fits), str("accepted"));
        QCOMPARE(fits.value().changes.created, (std::vector<Id>{str("v900000001")}));
    }

    // Files that are others by the time they are read again. Never a step that did not take the
    // room, and nothing changes.
    void filesThatChange() {
        QMap<QString, QList<int>> has; // the objects at each reading, -1 for no file
        QMap<QString, int> reads;
        Registry r;
        QVERIFY(addDrawCommands(r) && addStructureCommands(r) && addArrangeCommands(r) &&
                addImportCommand(
                    r,
                    [&](const CommandContext&,
                        const ImportRequest& request) -> Result<ImportedDrawing> {
                        const int objects = has[request.file].value(reads[request.file]++);
                        if (objects < 0)
                            return Error{
                                str("cannot_read"), str("The file is gone."), {}, str("file")};
                        ImportedDrawing drawing;
                        ImportedLayer layer;
                        layer.name = str("Read");
                        for (int i = 0; i < objects; ++i)
                            layer.objects.push_back({boxes(str("a"))});
                        drawing.layers.push_back(std::move(layer));
                        return drawing;
                    }));
        const auto step = [](const char* command, QJsonObject with) {
            return QJsonObject{{str("name"), str(command)}, {str("args"), with}};
        };
        const auto line = step(
            "draw.line", {{str("on"), str("l1")}, {str("from"), xy(0, 0)}, {str("to"), xy(5, 5)}});
        const auto copy =
            step("arrange.copy", {{str("objects"), str("v1")}, {str("by"), xy(1, 1)}});
        const auto read = [&](const char* file) {
            return step("project.import", {{str("sheet"), str("s1")}, {str("file"), str(file)}});
        };
        struct Case {
            int room;
            QJsonArray steps;
            QMap<QString, QList<int>> has;
            const char* code;
            std::optional<int> step;
        };
        const std::vector<Case> cases{
            // As it was.
            {2, {read("/a"), line, line, line, copy}, {{str("/a"), {1, 1}}}, "out_of_range", 2},
            // Smaller, so that a later line goes over. Larger, so that an earlier one does.
            {2, {read("/a"), line, line, line, copy}, {{str("/a"), {1, 0}}}, "out_of_range", {}},
            {2, {read("/a"), line, line, line, copy}, {{str("/a"), {1, 2}}}, "out_of_range", {}},
            {2, {read("/a"), line, line}, {{str("/a"), {1, 0}}}, "out_of_range", {}},
            // Not there any more, or without room itself.
            {2, {read("/a"), line, line, copy}, {{str("/a"), {1, -1}}}, "cannot_read", 0},
            {2, {read("/a"), line, line, copy}, {{str("/a"), {1, 3}}}, "out_of_range", 0},
            // The one without room is not read again.
            {1, {line, line, read("/a")}, {{str("/a"), {1, -1}}}, "out_of_range", 1},
            {1, {line, read("/a")}, {{str("/a"), {1, -1}}}, "out_of_range", 1},
        };
        for (const Case& each : cases) {
            has = each.has;
            reads.clear();
            Session session(r, filled(kMostObjects - each.room, 0));
            const ProjectPtr start = session.version();
            const auto reply =
                session.run(str("project.batch"), {{str("steps"), each.steps}}, Author::Mcp);
            const auto at = int(&each - cases.data());
            QVERIFY2(codeOf(reply) == str(each.code), qPrintable(QString::number(at)));
            QVERIFY2(reply.error().step == each.step, qPrintable(QString::number(at)));
            QVERIFY(session.version() == start && !session.canUndo());
        }
    }
};

HOBEL_PARTS_TEST_MAIN(ReviewLimits)
#include "review_limits.moc"
