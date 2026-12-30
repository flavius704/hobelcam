// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for the memory that undo keeps: what every command leaves in the lists of a
// document, and that going back and forth finds each version as it was.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

using namespace hobel;
using namespace hobel::doc;
using geom::Vec2;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        if (!addStructureCommands(made) || !addDrawCommands(made) || !addTransformCommands(made) ||
            !addArrangeCommands(made) || !addShapeCommands(made))
            qFatal("The commands do not follow the registry rules.");
        return made;
    }();
    return r;
}

struct Step {
    const char* name;
    const char* args;
};

// The objects are numbered from v1 in the order they are drawn.
const Step kSteps[] = {
    {"draw.rectangle", R"({"on":"l1","corner":[0,0],"size":[5,5]})"},      // v1
    {"draw.rectangle", R"({"on":"l1","corner":[10,0],"size":[5,5]})"},     // v2
    {"draw.rectangle", R"({"on":"l1","corner":[20,0],"size":[5,5]})"},     // v3
    {"draw.rectangle", R"({"on":"l1","corner":[30,0],"size":[5,5]})"},     // v4
    {"draw.rectangle", R"({"on":"l1","corner":[40,0],"size":[5,5]})"},     // v5
    {"draw.line", R"({"on":"l1","from":[0,50],"to":[10,50]})"},            // v6
    {"draw.line", R"({"on":"l1","from":[10,50],"to":[10,60]})"},           // v7
    {"draw.circle", R"({"on":"l1","centre":[80,80],"radius":4})"},         // v8
    {"draw.circle", R"({"on":"l1","centre":[83,80],"radius":4})"},         // v9
    {"draw.circle", R"({"on":"l1","centre":[100,100],"radius":4})"},       // v10
    {"draw.circle", R"({"on":"l1","centre":[110,100],"radius":4})"},       // v11
    {"draw.circle", R"({"on":"l1","centre":[120,100],"radius":4})"},       // v12
    {"draw.circle", R"({"on":"l1","centre":[130,100],"radius":4})"},       // v13
    {"draw.circle", R"({"on":"l1","centre":[140,100],"radius":4})"},       // v14
    {"draw.rectangle", R"({"on":"l1","corner":[100,90],"size":[20,20]})"}, // v15
    {"arrange.group", R"({"objects":"v1 v2 v3 v4 v5 v6 v7"})"},            // v16
    {"arrange.group", R"({"objects":"v10 v11 v12 v13 v14"})"},             // v17
    {"transform.move", R"({"objects":"v16","by":[1,1]})"},
    {"arrange.copy", R"({"objects":"v16"})"},
    {"arrange.convert-to-path", R"({"objects":"v16"})"},
    {"path.join", R"({"objects":"v16"})"},
    {"path.split", R"({"object":"v2","at":[[12,1],[14,6]]})"},
    {"draw.line", R"({"on":"l1","from":[23,-5],"to":[23,15]})"},
    {"path.trim", R"({"object":"v3","at":[22,1]})"},
    {"boolean.subtract", R"({"objects":"v17","cutters":"v15"})"},
    {"arrange.reorder", R"({"objects":"v16","to":"front"})"},
    {"boolean.union", R"({"objects":"v8 v9"})"},
    {"transform.array", R"({"objects":"v17","kind":"grid","columns":3,"spacing":[60,0]})"},
    {"arrange.ungroup", R"({"objects":"v16"})"},
    {"sheet.duplicate", R"({"id":"s1"})"},
    {"layer.add", R"({"sheet":"s1","name":"Holes"})"},
    {"layer.move-objects", R"({"objects":"v1 v2","to":"l3"})"},
    {"arrange.delete", R"({"objects":"v3"})"},
};

std::vector<ObjectPtr> everything(const Project& project) {
    std::vector<ObjectPtr> all;
    for (const auto& sheet : project.sheets)
        for (const auto& layer : sheet->layers)
            all.insert(all.end(), layer->objects.begin(), layer->objects.end());
    return all;
}

} // namespace

class ReviewManySteps : public QObject {
    Q_OBJECT
private slots:
    void noCommandLeavesRoomToSpare();
    void insideGroups_data();
    void insideGroups();
};

void ReviewManySteps::noCommandLeavesRoomToSpare() {
    Session session(registry(), test::emptyProject());
    std::vector<std::vector<ObjectPtr>> were{everything(session.project())};
    std::vector<std::vector<Id>> ids{test::objectIds(session.project())};
    QStringList left;
    for (const Step& step : kSteps) {
        const auto args = QJsonDocument::fromJson(step.args).object();
        const auto reply = session.run(str(step.name), args, Author::Gui, 1);
        if (!reply) {
            left += QStringLiteral("%1 refused: %2").arg(str(step.name), reply.error().message);
            continue;
        }
        if (session.history().steps.size() + 1 == were.size())
            left += str(step.name) + str(" did nothing");
        else {
            were.push_back(everything(session.project()));
            ids.push_back(test::objectIds(session.project()));
        }
        if (const std::size_t room = test::roomToSpare(session.project()); room > 0)
            left += QStringLiteral("%1 left room for %2").arg(str(step.name)).arg(room);
    }
    // Each version is there again, with the very same objects.
    for (std::size_t i = were.size() - 1; i-- > 0;) {
        QVERIFY(session.run(str("project.undo"), {}, Author::Gui, 1));
        QVERIFY(everything(session.project()) == were[i]);
        QCOMPARE(test::objectIds(session.project()), ids[i]);
    }
    for (std::size_t i = 1; i < were.size(); ++i) {
        QVERIFY(session.run(str("project.redo"), {}, Author::Gui, 1));
        QVERIFY(everything(session.project()) == were[i]);
    }
    QVERIFY2(left.isEmpty(), qPrintable(left.join(str("\n"))));
}

// Each command alone, on groups three deep, so that nothing an earlier one left hides behind it.
void ReviewManySteps::insideGroups_data() {
    QTest::addColumn<QString>("command");
    QTest::addColumn<QString>("args");
    const auto row = [](const char* name, const char* command, const char* args) {
        QTest::newRow(name) << str(command) << str(args);
    };
    row("group", "arrange.group", R"({"objects":"v1 v20"})");
    row("group two inside", "arrange.group", R"({"objects":"v1 v9"})");
    row("ungroup", "arrange.ungroup", R"({"objects":"v20"})");
    row("copy", "arrange.copy", R"({"objects":"v20"})");
    row("array", "transform.array",
        R"({"objects":"v20","kind":"grid","columns":3,"spacing":[90,0]})");
    row("convert", "arrange.convert-to-path", R"({"objects":"all"})");
    row("delete outside", "arrange.delete", R"({"objects":"v1"})");
    row("delete all but one", "arrange.delete", R"({"objects":"v1 v9"})");
    row("move", "transform.move", R"({"objects":"v20","by":[1,1]})");
    row("union", "boolean.union", R"({"objects":"v20"})");
    row("subtract", "boolean.subtract", R"({"objects":"v20","cutters":"v1"})");
    row("subtract all of a group", "boolean.subtract", R"({"objects":"v20","cutters":"v9"})");
    row("intersect", "boolean.intersect", R"({"objects":"v20 v9"})");
    row("break apart", "path.break-apart", R"({"objects":"v20","into":"segments"})");
    row("join", "path.join", R"({"objects":"v20"})");
    row("close", "path.close", R"({"objects":"v20"})");
    row("split outer", "path.split", R"({"object":"v2","at":[[12,0],[14,5]]})");
    row("split deep", "path.split", R"({"object":"v7","at":[[52,0],[54,5]]})");
    row("split many", "path.split",
        R"({"object":"v4","at":[[31,0],[32,0],[33,0],[34,0],[35,1],[35,2],[35,3],[31,5]]})");
    row("trim", "path.trim", R"({"object":"v3","at":[15.5,0]})");
    row("trim deep line", "path.trim", R"({"object":"v8","at":[52,-1]})");
    row("extend", "path.extend", R"({"object":"v12","at":[20,50]})");
    row("doubled", "path.remove-doubled", R"({"objects":"v20"})");
    row("offset", "path.offset", R"({"objects":"v20","distance":1})");
    row("simplify", "path.simplify", R"({"objects":"v20"})");
    row("fillet", "corner.fillet", R"({"objects":"v20","radius":0.5})");
    row("node", "node.add", R"({"object":"v7","at":[52,0]})");
    row("node removed", "node.remove-segments", R"({"object":"v7","segments":[0,2]})");
    row("sheet", "sheet.duplicate", R"({"id":"s1"})");
    row("chop", "path.chop-contour", R"({"sheet":"s1","per_x":1,"per_y":1,"clearance":1})");
    row("leftover", "path.cut-leftover", R"({"sheet":"s1","distance":5})");
}

void ReviewManySteps::insideGroups() {
    // Booleans take closed contours alone.
    QFETCH(QString, command);
    const bool allClosed = command.startsWith(str("boolean.")) || command == str("path.offset");
    const auto line = [&](const char* id, std::vector<Vec2> points) {
        Path path;
        std::vector<geom::Segment> pieces;
        for (std::size_t i = 1; i < points.size(); ++i)
            pieces.push_back(geom::Segment::line(points[i - 1], points[i]));
        path.contours.push_back(*geom::Contour::fromSegments(std::move(pieces), false));
        return allClosed ? test::square(str(id), points[0].x, points[0].y + 100.0)
                         : std::make_shared<const Object>(Object{str(id), std::move(path), {}});
    };
    const auto square = [](const char* id, double x) { return test::square(str(id), x, 0.0, 5.0); };
    Object live = *square("v5", 33.0);
    std::get<Path>(live.content).live = RectangleShape{33.0, 0.0, 5.0, 5.0, 0.0};
    const ObjectPtr deepest =
        test::group(str("v40"), {square("v7", 50.0), line("v8", {{52.0, -2.0}, {52.0, 9.0}})});
    const ObjectPtr inner =
        test::group(str("v30"), {square("v4", 30.0), std::make_shared<const Object>(live),
                                 square("v6", 30.0), line("v12", {{20.0, 50.0}, {30.0, 50.0}}),
                                 line("v13", {{30.0, 50.0}, {30.0, 60.0}}), deepest});
    const ObjectPtr outer =
        test::group(str("v20"), {square("v2", 10.0), square("v3", 13.0),
                                 line("v10", {{0.0, 50.0}, {8.0, 50.0}, {8.0, 60.0}}),
                                 line("v11", {{10.0, 45.0}, {10.0, 55.0}, {10.0, 60.0}}), inner});
    Project project = test::emptyProject();
    project.next = {2, 2, 100};
    project.sheets = {test::sheet(
        str("s1"), str("Sheet 1"),
        {test::layer(str("l1"), str("Layer 1"),
                     {square("v1", 11.0), test::square(str("v9"), 32.0, -1.0, 7.0), outer})})};
    QCOMPARE(test::roomToSpare(project), std::size_t{0});

    QFETCH(QString, args);
    Session session(registry(), project);
    const auto before = everything(session.project());
    const auto reply =
        session.run(command, QJsonDocument::fromJson(args.toUtf8()).object(), Author::Gui, 1);
    QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
    QCOMPARE(session.history().steps.size(), 1);
    QCOMPARE(test::roomToSpare(session.project()), std::size_t{0});
    const auto after = everything(session.project());
    QVERIFY(session.run(str("project.undo"), {}, Author::Gui, 1));
    QVERIFY(everything(session.project()) == before);
    QVERIFY(session.run(str("project.redo"), {}, Author::Gui, 1));
    QVERIFY(everything(session.project()) == after);
    QCOMPARE(test::roomToSpare(session.project()), std::size_t{0});
}

HOBEL_TEST_MAIN(ReviewManySteps)
#include "review_many_steps.moc"
