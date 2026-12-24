// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <map>
#include <random>
#include <set>

// docs/protocol.md, "Preconditions for edits".

using namespace hobel;
using namespace hobel::doc;
using hobel::test::emptyProject;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

constexpr ClientId kGui = 1;
constexpr ClientId kAgent = 2;

QJsonArray ids(const char* text) {
    QJsonArray all;
    for (const QString& id : str(text).split(u' ', Qt::SkipEmptyParts))
        all.append(id);
    return all;
}

// "accepted", "items_changed: v1 v2", or another code with the argument.
QString outcome(const Result<Reply>& result) {
    if (result)
        return str("accepted");
    const Error& error = result.error();
    if (error.code != str("items_changed"))
        return error.argument.isEmpty() ? error.code : error.code + str(" ") + error.argument;
    QStringList all;
    for (const QJsonValue& id : error.data[str("ids")].toArray())
        all << id.toString();
    if (error.data[str("total")].toInteger(-1) != all.size())
        return str("the total is wrong");
    return error.code + str(": ") + all.join(u' ');
}

// l1 Cut: v1, v2, v3 (group of v4 and of the group v5, which holds v6). l2 Mark: v7.
// l3 on the second sheet is empty.
Project sample() {
    Project p;
    p.name = str("Job");
    p.defaultSize = {600, 400};
    p.sheets = {sheet(str("s1"), str("Front"),
                      {layer(str("l1"), str("Cut"),
                             {square(str("v1"), 0, 0), square(str("v2"), 10, 0),
                              group(str("v3"), {square(str("v4"), 20, 0),
                                                group(str("v5"), {square(str("v6"), 30, 0)})})}),
                       layer(str("l2"), str("Mark"), {square(str("v7"), 0, 10)})}),
                sheet(str("s2"), str("Back"), {layer(str("l3"), str("Empty"))})};
    p.next = {3, 4, 8};
    return p;
}

Command testCommand(const char* name, std::vector<Field> arguments, CommandHandler run) {
    Command c;
    c.name = str(name);
    c.summary = str("For the tests.");
    c.effect = Command::Effect::Modifies;
    c.arguments = std::move(arguments);
    c.run = std::move(run);
    return c;
}

// The commands of the program, and edits none of them make yet.
const Registry& commands() {
    static const Registry registry = [] {
        Registry r;
        for (const auto add : {addStructureCommands, addDrawCommands, addQueryCommands,
                               addSelectionCommands, addTransformCommands, addArrangeCommands})
            if (!add(r))
                qFatal("A command group was refused.");
        std::vector<Command> own;
        // Another square in the place of any object, inside groups too.
        own.push_back(
            testCommand("test.replace", {Field::of(ValueType::Id, "id", "Object.").require()},
                        [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                            replaceObject(ctx.project(), square(a.text("id"), 99, 99));
                            return QJsonObject{};
                        }));
        own.push_back(
            testCommand("test.to-front", {Field::of(ValueType::Id, "id", "Object.").require()},
                        [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                            const auto place = findObject(ctx.project(), a.text("id"));
                            const Id into = place->group ? place->group->id : place->layer->id;
                            removeItem(ctx.project(), place->object->id);
                            insertObject(ctx.project(), into, 9999, place->object);
                            return QJsonObject{};
                        }));
        own.push_back(
            testCommand("test.random", {Field::integer("seed", "Seed.").require()},
                        [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                            std::mt19937 random(unsigned(a.integer("seed")));
                            test::randomEdit(ctx.project(), random);
                            return QJsonObject{};
                        }));
        own.push_back(testCommand("test.nothing", {},
                                  [](CommandContext&, const Arguments&) -> Result<QJsonObject> {
                                      return QJsonObject{};
                                  }));
        for (Command& c : own)
            if (!r.add(std::move(c)))
                qFatal("A test command was refused.");
        return r;
    }();
    return registry;
}

struct Clients {
    Session session{commands(), sample(), 7};

    QString run(ClientId client, const char* name, QJsonObject args) {
        return outcome(
            session.run(str(name), args, client == kGui ? Author::Gui : Author::Mcp, client));
    }
    // Asks without changing anything.
    QString ask(ClientId client, std::int64_t since, const char* items, const char* contents = "") {
        QJsonObject args{{str("unchanged_since"), qint64(since)}};
        if (*items)
            args[str("unchanged_ids")] = ids(items);
        if (*contents)
            args[str("unchanged_contents")] = ids(contents);
        return run(client, "test.nothing", args);
    }
    QString move(ClientId client, const char* objects) {
        return run(client, "transform.move",
                   {{str("objects"), str(objects)}, {str("by"), QJsonArray{1, 0}}});
    }
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

// Everything about an item that counts, as text, so that two versions can be compared
// without the code under test.
using Signatures = std::map<Id, QString>;

QString signature(const Object& object, const Id& parent, Signatures& all) {
    QString text = object.id + str(" in ") + parent;
    if (const auto* g = std::get_if<Group>(&object.content)) {
        for (const ObjectPtr& child : g->children)
            text += str(" (") + signature(*child, object.id, all) + str(")");
    } else {
        for (const geom::Segment& s : std::get<Path>(object.content).contours.front().segments())
            text += str(" %1,%2").arg(s.start().x).arg(s.start().y);
    }
    all[object.id] = text;
    return text;
}

struct Snapshot {
    Signatures items;    // objects, and layers with their properties
    Signatures contents; // of layers
};

Snapshot snapshot(const Project& project) {
    Snapshot s;
    for (const SheetPtr& sheet : project.sheets)
        for (const LayerPtr& layer : sheet->layers) {
            s.items[layer->id] = layer->name + str(layer->visible ? " shown" : " hidden");
            QString& contents = s.contents[layer->id];
            for (const ObjectPtr& object : layer->objects)
                contents += str("(") + signature(*object, layer->id, s.items) + str(")");
        }
    return s;
}

} // namespace

class TestPreconditions : public QObject {
    Q_OBJECT
private slots:
    void otherObjectsDoNotMatter();
    void ownChangesDoNotCount();
    void groups();
    void layers();
    void deletedAndUndone();
    void batchesAndDryRuns();
    void withIfRevision();
    void selection();
    void selectionLosesObjects();
    void manyFailures();
    void badControls_data();
    void badControls();
    void afterRecovery();
    void againstModel();
    void movedAndReordered();
};

void TestPreconditions::otherObjectsDoNotMatter() {
    Clients c;
    ACCEPTED(c.move(kAgent, "v1")); // 8
    // The gesture began at 7.
    const QJsonObject gesture{{str("objects"), str("v2")},
                              {str("by"), QJsonArray{5, 0}},
                              {str("unchanged_since"), 7},
                              {str("unchanged_ids"), ids("v2")}};
    ACCEPTED(c.run(kGui, "transform.move", gesture)); // 9
    const auto refused = c.session.run(str("transform.move"),
                                       {{str("objects"), str("v1 v2")},
                                        {str("by"), QJsonArray{5, 0}},
                                        {str("unchanged_since"), 7},
                                        {str("unchanged_ids"), ids("v1 v2")}},
                                       Author::Gui, kGui);
    QCOMPARE(outcome(refused), str("items_changed: v1"));
    QCOMPARE(refused.error().message, str("v1 changed after revision 7."));
    QVERIFY(!refused.error().hint.isEmpty());
    QCOMPARE(c.session.revision(), 9);
    QVERIFY(!c.session.lastCommit());
    ACCEPTED(c.ask(kGui, 8, "v1 v2")); // seen by now
}

void TestPreconditions::ownChangesDoNotCount() {
    Clients c;
    ACCEPTED(c.move(kGui, "v1")); // 8
    ACCEPTED(c.move(kGui, "v1")); // 9
    ACCEPTED(c.ask(kGui, 7, "v1"));
    QCOMPARE(c.ask(kAgent, 8, "v1"), str("items_changed: v1"));
    ACCEPTED(c.ask(kAgent, 9, "v1"));
    // The agent's change stays in sight after the GUI's own next one.
    ACCEPTED(c.move(kAgent, "v1")); // 10
    ACCEPTED(c.move(kGui, "v1"));   // 11
    QCOMPARE(c.ask(kGui, 9, "v1"), str("items_changed: v1"));
    ACCEPTED(c.ask(kGui, 10, "v1"));
    QCOMPARE(c.ask(kAgent, 10, "v1"), str("items_changed: v1"));
    // A third one changed nothing itself.
    QCOMPARE(c.ask(3, 10, "v1"), str("items_changed: v1"));
    // The role is not the connection: another agent is another client.
    ACCEPTED(
        c.run(3, "transform.move", {{str("objects"), str("v2")}, {str("by"), QJsonArray{1, 0}}}));
    QCOMPARE(c.ask(kAgent, 11, "v2"), str("items_changed: v2"));
}

void TestPreconditions::groups() {
    Clients c;
    ACCEPTED(c.run(kAgent, "test.replace", {{str("id"), str("v6")}})); // 8
    QCOMPARE(c.ask(kGui, 7, "v1 v2 v3 v4 v5 v6 v7 l1 l2", "l1 l2"),
             str("items_changed: l1 v3 v5 v6"));
    ACCEPTED(c.run(kAgent, "arrange.ungroup", {{str("objects"), str("v3")}})); // 9
    // v4 and v5 moved to the layer, v6 stayed in v5.
    QCOMPARE(c.ask(kGui, 8, "v1 v2 v3 v4 v5 v6 v7"), str("items_changed: v3 v4 v5"));
    ACCEPTED(c.run(kAgent, "arrange.group", {{str("objects"), str("v1 v2")}})); // 10, v8
    QCOMPARE(c.ask(kGui, 9, "v1 v2 v4 v5 v6 v7 v8"), str("items_changed: v1 v2 v8"));
}

void TestPreconditions::layers() {
    Clients c;
    ACCEPTED(c.run(kAgent, "draw.line",
                   {{str("on"), str("l1")},
                    {str("from"), QJsonArray{0, 0}},
                    {str("to"), QJsonArray{1, 1}}})); // 8
    ACCEPTED(c.ask(kGui, 7, "l1 l2 l3 v1", "l2 l3"));
    QCOMPARE(c.ask(kGui, 7, "l1 l2 l3", "l1 l2 l3"), str("items_changed: l1"));
    ACCEPTED(c.run(kAgent, "layer.rename", {{str("id"), str("l2")}, {str("name"), str("M")}})); // 9
    QCOMPARE(c.ask(kGui, 8, "l1 l2"), str("items_changed: l2"));
    ACCEPTED(c.ask(kGui, 8, "l1", "l1 l2"));
    ACCEPTED(c.run(kAgent, "layer.show", {{str("id"), str("l2")}, {str("visible"), false}})); // 10
    QCOMPARE(c.ask(kGui, 9, "l1 l2"), str("items_changed: l2"));
    ACCEPTED(c.run(kAgent, "layer.lock", {{str("id"), str("l2")}, {str("locked"), true}})); // 11
    QCOMPARE(c.ask(kGui, 10, "l1 l2"), str("items_changed: l2"));
    ACCEPTED(c.run(kAgent, "layer.colour",
                   {{str("id"), str("l2")}, {str("colour"), str("#123456")}})); // 12
    QCOMPARE(c.ask(kGui, 11, "l1 l2"), str("items_changed: l2"));
    // Its place among the layers does not count, and being active neither.
    ACCEPTED(c.run(kAgent, "layer.reorder", {{str("id"), str("l2")}, {str("position"), 0}})); // 13
    ACCEPTED(c.run(kAgent, "layer.set-active", {{str("id"), str("l2")}}));                    // 14
    QCOMPARE(c.session.revision(), 14);
    ACCEPTED(c.ask(kGui, 12, "l1 l2 l3", "l1 l2 l3"));
    // The order of the objects on it does.
    ACCEPTED(c.run(kAgent, "test.to-front", {{str("id"), str("v1")}})); // 15
    QCOMPARE(c.ask(kGui, 14, "v1 v2 l1", "l1 l2"), str("items_changed: l1"));
    // Both ends of a move between layers.
    ACCEPTED(c.run(kAgent, "layer.lock", {{str("id"), str("l2")}, {str("locked"), false}})); // 16
    ACCEPTED(
        c.run(kAgent, "layer.merge", {{str("id"), str("l1")}, {str("into"), str("l2")}})); // 17
    QCOMPARE(c.ask(kGui, 16, "l2 l3", "l2 l3"), str("items_changed: l2"));
    QCOMPARE(c.ask(kGui, 16, "l1"), str("items_changed: l1"));
    QCOMPARE(c.ask(kGui, 16, "l3", "l1"), str("items_changed: l1"));
}

void TestPreconditions::deletedAndUndone() {
    Clients c;
    ACCEPTED(c.run(kAgent, "arrange.delete", {{str("objects"), str("v1")}})); // 8
    QCOMPARE(c.ask(kGui, 7, "v1 v2"), str("items_changed: v1"));
    // Gone is gone, whoever deleted it and whatever was seen.
    QCOMPARE(c.session
                 .run(str("test.nothing"),
                      {{str("unchanged_since"), 8}, {str("unchanged_ids"), ids("v1")}}, Author::Gui,
                      kGui)
                 .error()
                 .message,
             str("There is no v1 in the project."));
    QCOMPARE(c.ask(kGui, 8, "v1"), str("items_changed: v1"));
    QCOMPARE(c.ask(kAgent, 7, "v1"), str("items_changed: v1"));
    QCOMPARE(c.ask(kAgent, 7, "v99", "l99"), str("items_changed: l99 v99"));

    // The undo is the GUI's change, the deletion was the agent's.
    ACCEPTED(c.run(kGui, "project.undo", {})); // 9
    QCOMPARE(c.ask(kGui, 7, "v1", "l1"), str("items_changed: l1 v1"));
    ACCEPTED(c.ask(kGui, 8, "v1", "l1"));
    QCOMPARE(c.ask(kAgent, 8, "v1", "l1"), str("items_changed: l1 v1"));
    ACCEPTED(c.run(kAgent, "project.redo", {})); // 10
    ACCEPTED(c.run(kAgent, "project.undo", {})); // 11
    QCOMPARE(c.ask(kGui, 9, "v1 v2"), str("items_changed: v1"));
    QCOMPARE(c.ask(kAgent, 7, "v1"), str("items_changed: v1"));
    ACCEPTED(c.ask(kAgent, 9, "v1"));

    // An empty layer that was removed and is back.
    ACCEPTED(c.run(kAgent, "layer.add", {{str("sheet"), str("s2")}})); // 12, l4
    ACCEPTED(c.run(kAgent, "layer.remove", {{str("id"), str("l3")}})); // 13
    ACCEPTED(c.run(kAgent, "project.undo", {}));                       // 14
    QCOMPARE(c.ask(kGui, 12, "l3 l4"), str("items_changed: l3"));
    ACCEPTED(c.ask(kGui, 14, "l3 l4"));
}

void TestPreconditions::batchesAndDryRuns() {
    Clients c;
    const auto step = [](const char* name, QJsonObject args) {
        return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
    };
    const QJsonObject by{{str("objects"), str("v1")}, {str("by"), QJsonArray{1, 0}}};
    const QJsonObject back{{str("objects"), str("v1")}, {str("by"), QJsonArray{-1, 0}}};
    const QJsonObject other{{str("objects"), str("v2")}, {str("by"), QJsonArray{1, 0}}};
    // One net change: v1 is where it was.
    ACCEPTED(
        c.run(kAgent, "project.batch",
              {{str("steps"), QJsonArray{step("transform.move", by), step("transform.move", back),
                                         step("transform.move", other)}}})); // 8
    QCOMPARE(c.ask(kGui, 7, "v1 v2"), str("items_changed: v2"));

    // Refused as a whole, before the first step.
    QJsonObject batch{{str("steps"), QJsonArray{step("transform.move", by)}},
                      {str("unchanged_since"), 7},
                      {str("unchanged_ids"), ids("v2")}};
    const auto refused = c.session.run(str("project.batch"), batch, Author::Gui, kGui);
    QCOMPARE(outcome(refused), str("items_changed: v2"));
    QVERIFY(!refused.error().step);
    QJsonObject inside = by;
    inside[str("unchanged_since")] = 8;
    QCOMPARE(
        c.run(kGui, "project.batch", {{str("steps"), QJsonArray{step("transform.move", inside)}}}),
        str("unknown_argument unchanged_since"));

    // A preview is checked too, and changes nothing for anybody.
    batch[str("dry_run")] = true;
    QCOMPARE(c.run(kGui, "project.batch", batch), str("items_changed: v2"));
    batch.remove(str("unchanged_since"));
    batch.remove(str("unchanged_ids"));
    ACCEPTED(c.run(kGui, "project.batch", batch));
    QCOMPARE(c.session.revision(), 8);
    ACCEPTED(c.ask(kAgent, 7, "v1"));
    // Nor does a command that is refused.
    QCOMPARE(c.run(kGui, "transform.move",
                   {{str("objects"), str("v1 v99")}, {str("by"), QJsonArray{1, 0}}}),
             str("not_found objects"));
    ACCEPTED(c.ask(kAgent, 7, "v1"));
}

void TestPreconditions::withIfRevision() {
    Clients c;
    ACCEPTED(c.move(kAgent, "v1")); // 8
    QJsonObject args{{str("objects"), str("v2")},
                     {str("by"), QJsonArray{1, 0}},
                     {str("if_revision"), 7},
                     {str("unchanged_since"), 7},
                     {str("unchanged_ids"), ids("v2")}};
    QCOMPARE(c.run(kGui, "transform.move", args), str("revision_conflict"));
    args[str("if_revision")] = 8;
    args[str("unchanged_ids")] = ids("v1 v2");
    QCOMPARE(c.run(kGui, "transform.move", args), str("items_changed: v1"));
    args[str("unchanged_ids")] = ids("v2");
    ACCEPTED(c.run(kGui, "transform.move", args));
}

void TestPreconditions::selection() {
    Clients c;
    const auto ask = [&](int since, int generation) {
        return c.run(kGui, "test.nothing",
                     {{str("unchanged_since"), since}, {str("unchanged_selection"), generation}});
    };
    QCOMPARE(ask(7, 0), str("no_gui"));
    c.session.setSelection(std::vector<Id>{});
    ACCEPTED(ask(7, 0));
    ACCEPTED(c.run(kGui, "selection.set", {{str("ids"), ids("v1 v3")}}));
    QCOMPARE(c.session.selectionGeneration(), 1);
    ACCEPTED(c.move(kAgent, "v2")); // 8
    ACCEPTED(ask(7, 1));
    ACCEPTED(c.run(kAgent, "test.replace", {{str("id"), str("v6")}})); // 9
    QCOMPARE(ask(7, 1), str("items_changed: v3"));
    ACCEPTED(ask(9, 1));
    // Together with ids, each failing item once.
    QCOMPARE(c.run(kGui, "test.nothing",
                   {{str("unchanged_since"), 7},
                    {str("unchanged_selection"), 1},
                    {str("unchanged_ids"), ids("v2 v3")}}),
             str("items_changed: v2 v3"));

    // Another generation comes first, without ids.
    ACCEPTED(c.run(kAgent, "selection.set", {{str("ids"), ids("v1 v2 v3")}}));
    const auto other = c.session.run(str("test.nothing"),
                                     {{str("unchanged_since"), 7},
                                      {str("unchanged_selection"), 1},
                                      {str("unchanged_ids"), ids("v3")}},
                                     Author::Gui, kGui);
    QCOMPARE(outcome(other), str("items_changed: "));
    QCOMPARE(other.error().data[str("total")], QJsonValue(0));
    QCOMPARE(c.session.revision(), 9);
}

void TestPreconditions::selectionLosesObjects() {
    Clients c;
    const auto selected = [&] {
        const auto& all = *c.session.selection();
        return QStringList(all.begin(), all.end()).join(u' ') +
               str(" @%1").arg(c.session.selectionGeneration());
    };
    c.session.setSelection(std::vector<Id>{});
    ACCEPTED(c.run(kGui, "selection.set", {{str("select"), str("layer=Cut")}}));
    QCOMPARE(selected(), str("v1 v2 v3 @1"));
    ACCEPTED(c.move(kAgent, "v1"));
    QCOMPARE(selected(), str("v1 v2 v3 @1"));
    // A preview takes nothing out.
    ACCEPTED(
        c.run(kAgent, "arrange.delete", {{str("objects"), str("v1")}, {str("dry_run"), true}}));
    QCOMPARE(selected(), str("v1 v2 v3 @1"));
    ACCEPTED(c.run(kAgent, "arrange.delete", {{str("objects"), str("v1")}}));
    QCOMPARE(selected(), str("v2 v3 @2"));
    // Undo brings the object back, but not into the selection.
    ACCEPTED(c.run(kAgent, "project.undo", {}));
    QCOMPARE(selected(), str("v2 v3 @2"));
    // In a group they are no longer top-level objects. Two at once are one change.
    ACCEPTED(c.run(kAgent, "arrange.group", {{str("objects"), str("v2 v3")}}));
    QCOMPARE(selected(), str(" @3"));
    ACCEPTED(c.run(kGui, "selection.set", {{str("select"), str("v8 v1")}}));
    QCOMPARE(selected(), str("v1 v8 @4"));
    ACCEPTED(c.run(kGui, "project.undo", {}));
    QCOMPARE(selected(), str("v1 @5"));
    ACCEPTED(c.run(kAgent, "layer.remove", {{str("id"), str("l1")}, {str("with_objects"), true}}));
    QCOMPARE(selected(), str(" @6"));
}

void TestPreconditions::manyFailures() {
    Project p = emptyProject();
    std::vector<ObjectPtr> objects;
    for (int i = 1; i <= 1500; ++i)
        objects.push_back(square(str("v%1").arg(i), i, 0));
    p.sheets = {sheet(str("s1"), str("S"), {layer(str("l1"), str("L"), std::move(objects))})};
    p.next.object = 1501;
    Session session(commands(), std::move(p));
    session.setSelection(std::vector<Id>{});
    const auto set =
        session.run(str("selection.set"), {{str("select"), str("all")}}, Author::Gui, kGui);
    QVERIFY(set);
    QVERIFY(session.run(str("transform.move"),
                        {{str("objects"), str("all")}, {str("by"), QJsonArray{1, 0}}}, Author::Mcp,
                        kAgent));
    const auto refused = session.run(str("transform.move"),
                                     {{str("objects"), str("selected")},
                                      {str("by"), QJsonArray{1, 0}},
                                      {str("unchanged_since"), 0},
                                      {str("unchanged_selection"), 1}},
                                     Author::Gui, kGui);
    QVERIFY(!refused);
    QCOMPARE(refused.error().code, str("items_changed"));
    QCOMPARE(refused.error().data[str("total")], QJsonValue(1500));
    QCOMPARE(refused.error().message, str("1500 items changed after revision 0 or are gone."));
    const QJsonArray listed = refused.error().data[str("ids")].toArray();
    QCOMPARE(listed.size(), 1024);
    QCOMPARE(listed[0].toString(), str("v1"));
    QCOMPARE(listed[1].toString(), str("v10"));
    QCOMPARE(listed[2].toString(), str("v100"));
    QCOMPARE(listed[3].toString(), str("v1000"));
}

void TestPreconditions::badControls_data() {
    QTest::addColumn<QJsonObject>("args");
    QTest::addColumn<QString>("expected");
    const auto row = [](const char* name, QJsonObject args, const char* expected) {
        QTest::newRow(name) << args << str(expected);
    };
    const QString since = str("unchanged_since");
    const QString items = str("unchanged_ids");
    const QString contents = str("unchanged_contents");
    const QString chosen = str("unchanged_selection");
    row("since alone", {{since, 8}}, "invalid_params unchanged_since");
    row("ids alone", {{items, ids("v1")}}, "invalid_params unchanged_since");
    row("contents alone", {{contents, ids("l1")}}, "invalid_params unchanged_since");
    row("selection alone", {{chosen, 0}}, "invalid_params unchanged_since");
    row("the current revision", {{since, 9}, {items, ids("v1")}}, "accepted");
    row("a later one", {{since, 10}, {items, ids("v1")}}, "invalid_params unchanged_since");
    row("the loaded one", {{since, 7}, {items, ids("v2")}}, "accepted");
    row("an earlier one", {{since, 6}, {items, ids("v2")}}, "invalid_params unchanged_since");
    row("a negative one", {{since, -1}, {items, ids("v2")}}, "out_of_range unchanged_since");
    row("a sheet", {{since, 9}, {items, ids("v1 s1")}}, "invalid_params unchanged_ids");
    row("contents of a sheet", {{since, 9}, {contents, ids("s1")}},
        "invalid_params unchanged_contents");
    row("contents of an object", {{since, 9}, {contents, ids("l1 v3")}},
        "invalid_params unchanged_contents");
    row("twice", {{since, 9}, {items, ids("v1 v2 v1")}}, "invalid_params unchanged_ids");
    row("contents twice", {{since, 9}, {contents, ids("l1 l1")}},
        "invalid_params unchanged_contents");
    row("in both", {{since, 9}, {items, ids("l1")}, {contents, ids("l1")}}, "accepted");
    row("no id", {{since, 9}, {items, ids("v01")}}, "invalid_format unchanged_ids");
    row("an empty list", {{since, 9}, {items, QJsonArray{}}}, "out_of_range unchanged_ids");
    // What makes no sense is said before what is merely old.
    row("a sheet and an old revision", {{since, 9}, {items, ids("s1")}, {str("if_revision"), 7}},
        "invalid_params unchanged_ids");
    QJsonArray many;
    for (int i = 1; i <= 1025; ++i)
        many.append(str("v%1").arg(i));
    row("too many", {{since, 9}, {items, many}}, "out_of_range unchanged_ids");
}

void TestPreconditions::badControls() {
    QFETCH(QJsonObject, args);
    QFETCH(QString, expected);
    Clients c;
    ACCEPTED(c.move(kAgent, "v1")); // 8
    ACCEPTED(c.move(kAgent, "v1")); // 9
    QCOMPARE(c.run(kGui, "test.nothing", args), expected);
    // A reading command has none of them.
    if (args.contains(str("unchanged_since")))
        QCOMPARE(c.session.run(str("project.info"), args, Author::Gui, kGui).error().code,
                 str("unknown_argument"));
}

void TestPreconditions::afterRecovery() {
    Clients c;
    ACCEPTED(c.move(kAgent, "v1"));
    const Commit first = *c.session.lastCommit();
    ACCEPTED(c.run(kAgent, "project.undo", {}));
    const Commit second = *c.session.lastCommit();

    Clients r;
    QVERIFY(r.session.replay(first));
    QVERIFY(r.session.replay(second));
    QCOMPARE(r.session.revision(), 9);
    ACCEPTED(r.ask(kGui, 9, "v1"));
    QCOMPARE(r.ask(kGui, 8, "v1"), str("invalid_params unchanged_since"));
    ACCEPTED(r.move(kAgent, "v1"));
    QCOMPARE(r.ask(kGui, 9, "v1"), str("items_changed: v1"));

    Session checkpoint(commands(), r.session.history());
    QCOMPARE(
        outcome(checkpoint.run(str("test.nothing"),
                               {{str("unchanged_since"), 9}, {str("unchanged_ids"), ids("v1")}},
                               Author::Gui, kGui)),
        str("invalid_params unchanged_since"));
}

// Random edits, undo and redo by three clients, against a list of what every revision
// looked like.
void TestPreconditions::againstModel() {
    std::mt19937 random(20261222);
    int refusals = 0;
    int acceptances = 0;
    for (int run = 0; run < 60; ++run) {
        Session session(commands(), sample(), 5);
        struct Revision {
            ClientId client = 0;
            Snapshot after;
        };
        std::vector<Revision> all{{0, snapshot(session.project())}}; // all[i] is revision 5 + i
        std::set<Id> items;
        std::set<Id> layers;
        const auto collect = [&] {
            for (const auto& [id, text] : all.back().after.items)
                items.insert(id);
            for (const auto& [id, text] : all.back().after.contents)
                layers.insert(id);
        };
        collect();
        for (int i = 0; i < 40; ++i) {
            const ClientId client = 1 + ClientId(random() % 3);
            const auto kind = random() % 10;
            const QString name = kind == 0 && session.canRedo()  ? str("project.redo")
                                 : kind < 3 && session.canUndo() ? str("project.undo")
                                                                 : str("test.random");
            QJsonObject args;
            if (name == str("test.random"))
                args[str("seed")] = qint64(random() % 1000000);
            QVERIFY(session.run(name, args, Author::Mcp, client));
            if (session.lastCommit())
                all.push_back({client, snapshot(session.project())});
            QCOMPARE(session.revision(), 4 + qint64(all.size()));
            collect();

            const ClientId asking = 1 + ClientId(random() % 3);
            const std::size_t since = random() % all.size();
            const auto expected = [&](const std::set<Id>& ids, Signatures Snapshot::* part) {
                QStringList failing;
                for (const Id& id : ids) {
                    bool fails = !(all.back().after.*part).contains(id);
                    for (std::size_t r = since + 1; r < all.size(); ++r) {
                        const Signatures& before = all[r - 1].after.*part;
                        const Signatures& after = all[r].after.*part;
                        const auto was = before.find(id);
                        const auto is = after.find(id);
                        const bool same = (was == before.end()) == (is == after.end()) &&
                                          (was == before.end() || was->second == is->second);
                        // An empty layer that comes or goes had no contents to change.
                        const bool nothing = part == &Snapshot::contents &&
                                             (was == before.end() || was->second.isEmpty()) &&
                                             (is == after.end() || is->second.isEmpty());
                        fails = fails || (all[r].client != asking && !same && !nothing);
                    }
                    if (fails)
                        failing << id;
                }
                return failing.isEmpty() ? str("accepted")
                                         : str("items_changed: ") + failing.join(u' ');
            };
            const auto ask = [&](const char* control, const std::set<Id>& ids) {
                QJsonArray list;
                for (const Id& id : ids)
                    list.append(id);
                return outcome(
                    session.run(str("test.nothing"),
                                {{str("unchanged_since"), qint64(5 + since)}, {str(control), list}},
                                Author::Mcp, asking));
            };
            const QString own = expected(items, &Snapshot::items);
            QCOMPARE(ask("unchanged_ids", items), own);
            QCOMPARE(ask("unchanged_contents", layers), expected(layers, &Snapshot::contents));
            ++(own == str("accepted") ? acceptances : refusals);
        }
    }
    QVERIFY(refusals > 200);
    QVERIFY(acceptances > 20);
}

// An object on another layer has changed, one with another place on its layer has not. The layers'
// contents have in both cases.
void TestPreconditions::movedAndReordered() {
    Clients c;
    const auto before = c.session.revision();
    ACCEPTED(
        c.run(kAgent, "layer.move-objects", {{str("objects"), str("v3")}, {str("to"), str("l2")}}));
    QCOMPARE(c.ask(kGui, before, "v1 v2 v3 v4 v5 v6 v7 l1 l2"), str("items_changed: v3"));
    QCOMPARE(c.ask(kGui, before, "", "l1 l2 l3"), str("items_changed: l1 l2"));
    const auto between = c.session.revision();
    ACCEPTED(
        c.run(kAgent, "arrange.reorder", {{str("objects"), str("v3")}, {str("to"), str("back")}}));
    ACCEPTED(c.ask(kGui, between, "v3 v7 l1 l2", "l1"));
    QCOMPARE(c.ask(kGui, between, "", "l2"), str("items_changed: l2"));
}

HOBEL_TEST_MAIN(TestPreconditions)
#include "tst_preconditions.moc"
