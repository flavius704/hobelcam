// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <random>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) { return QString::fromLatin1(text); }

template <typename T> QString code(const Result<T>& result) {
    return result ? QStringLiteral("accepted") : result.error().code;
}

QString json(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        if (!addStructureCommands(made))
            qFatal("The structure commands do not follow the registry rules.");
        return made;
    }();
    return r;
}

// Nothing here survives being read into numbers and maps, and printed again.
const char* const kKeptText = "{\"b\":12345678901234567890, \"a\":[1.50e+0,-0]}";

// s1 "Front" (l1 with v1 and group v2 holding v3, l2 empty, l3 with v4, l1 active) and
// s2 "Back" (l4 with v5). Every level has some unknown data, which copies must keep.
Project sample() {
    Project p;
    p.name = str("Sample");
    p.defaultSize = {300.0, 200.0};
    p.next = {3, 5, 6};
    p.unknown = {{str("future"), kKeptText}};
    auto l1 = std::make_shared<Layer>(*layer(str("l1"), str("Cut"),
                                             {square(str("v1"), 0, 0),
                                              group(str("v2"), {square(str("v3"), 5, 5)})}));
    l1->unknown = {{str("speed"), "3.0"}};
    auto s1 = std::make_shared<Sheet>(
        *sheet(str("s1"), str("Front"),
               {l1, layer(str("l2"), str("Engrave")),
                layer(str("l3"), str("Mark"), {square(str("v4"), 9, 9)})}));
    s1->rootAttributes = {{str(kXmlnsNamespace), str("w"), str("urn:w")},
                          {str("urn:w"), str("zoom"), str("2.0"), str("w")}};
    s1->unknown = {{str("note"), "\"\\u0078\""}};
    p.sheets.push_back(s1);
    p.sheets.push_back(
        sheet(str("s2"), str("Back"), {layer(str("l4"), str("Cut"), {square(str("v5"), 1, 1)})}));
    return p;
}

QJsonObject call(const char* name, QJsonObject args = {}) {
    return {{str("name"), str(name)}, {str("args"), args}};
}

// Each sheet as "id:layer,layer*" with * after the active layer, for short comparisons.
QString outline(const Project& project) {
    QStringList sheets;
    for (const SheetPtr& s : project.sheets) {
        QStringList layers;
        for (const LayerPtr& l : s->layers)
            layers << l->id + (l->id == s->activeLayer ? str("*") : QString());
        sheets << s->id + u':' + layers.join(u',');
    }
    return sheets.join(u' ');
}

QString objectsOn(const Project& project, const char* layerId) {
    QStringList ids;
    for (const ObjectPtr& o : findLayer(project, str(layerId))->layer->objects)
        ids << o->id;
    return ids.join(u' ');
}

// Checks a command's own result against its declared results, the same way as its
// arguments are checked.
QString resultProblem(const QString& name, const QJsonObject& value) {
    Command asArguments = *registry().find(name);
    asArguments.arguments = asArguments.results;
    const auto checked = checkArguments(asArguments, value);
    return checked ? QString() : name + str(": ") + checked.error().message;
}

// Runs a call, checks the result against its declaration, and gives the value or
// the error code.
struct Run {
    Session& session;
    Result<Reply> operator()(const char* name, const QJsonObject& args = {}) const {
        auto reply = session.run(str(name), args, Author::Cli);
        if (reply) {
            const QString problem = resultProblem(str(name), reply.value().value);
            // QVERIFY needs a void function; this records the failure all the same.
            QTest::qVerify(problem.isEmpty(), "result matches declaration", qPrintable(problem),
                           __FILE__, __LINE__);
        }
        return reply;
    }
};

// The project with the counters of `other`, to compare what undo restores: ids are
// never given back.
Project withNext(Project project, const Project& other) {
    project.next = other.next;
    return project;
}

} // namespace

class TestStructureCommands : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        const auto all = registry().all();
        QStringList names;
        for (const Command* c : all) {
            names << c->name;
            QCOMPARE(declarationProblems(*c).join(u'\n'), QString());
        }
        QCOMPARE(names.join(u' '),
                 str("layer.add layer.colour layer.lock layer.merge layer.move-objects "
                     "layer.remove layer.rename layer.reorder layer.set-active layer.show "
                     "project.batch project.history "
                     "project.info project.redo project.undo sheet.add sheet.duplicate "
                     "sheet.remove sheet.rename sheet.reorder sheet.resize"));
        // History moves and listings are whole-session actions, not parts of a change.
        QStringList notInBatch;
        for (const Command* c : all)
            if (!c->allowedInBatch)
                notInBatch << c->name;
        QCOMPARE(notInBatch.join(u' '), str("project.history project.redo project.undo"));
        Registry twice = registry();
        QCOMPARE(code(addStructureCommands(twice)), str("bad_declaration"));
    }

    // Only the host can run them, but everybody can look them up.
    void fileCommands() {
        Registry files;
        QVERIFY(addFileCommands(files));
        QStringList names;
        Session session(files, sample());
        for (const Command* c : files.all()) {
            names << c->name;
            QCOMPARE(declarationProblems(*c).join(u'\n'), QString());
            QVERIFY(!c->allowedInBatch);
            QCOMPARE(c->effect, Command::Effect::Reads);
            const bool isFirst = c->name == u"project.open" || c->name == u"project.new" ||
                                 c->name == u"project.recover";
            QCOMPARE(c->scope, isFirst ? Command::Scope::Program : Command::Scope::Project);
            const QJsonObject args = c->name == u"project.save-as"
                                         ? QJsonObject{{str("path"), str("/tmp/a.hbl")}}
                                         : QJsonObject();
            QCOMPARE(code(session.run(c->name, args, Author::Gui)), str("not_allowed"));
        }
        QCOMPARE(names.join(u' '),
                 str("project.close project.new project.open project.recover project.save "
                     "project.save-as"));
        QCOMPARE(session.revision(), 0);
    }

    void newProjects() {
        Registry files;
        QVERIFY(addFileCommands(files));
        const Command& command = *files.find(str("project.new"));
        const auto size = [&](const QJsonObject& given) {
            const auto checked = files.check(command, given);
            return checked ? std::optional(newProjectSize(checked.value())) : std::nullopt;
        };
        QVERIFY(size({}) == Size(2500.0, 1250.0));
        QVERIFY(size({{str("size"), QJsonArray{0.5, 1e6}}}) == Size(0.5, 1e6));
        for (const QJsonArray& bad :
             {QJsonArray{0, 10}, QJsonArray{10, -1}, QJsonArray{10, 1.1e6}, QJsonArray{10}})
            QVERIFY(!size({{str("size"), bad}}));

        // Its counters must be past the ids in use.
        Registry all = registry();
        QVERIFY(addDrawCommands(all));
        Session session(all, newProject(str("Doors"), {600.0, 400.0}));
        QCOMPARE(session.project().name, str("Doors"));
        QCOMPARE(outline(session.project()), str("s1:l1*"));
        QVERIFY(session.run(str("sheet.add"), {}, Author::Gui));
        QCOMPARE(outline(session.project()), str("s1:l1* s2:l2*"));
        QCOMPARE(session.project().sheets[1]->size, (Size{600.0, 400.0}));
        const auto drawn = session.run(
            str("draw.circle"),
            {{str("on"), str("l1")}, {str("centre"), QJsonArray{50, 50}}, {str("radius"), 10}},
            Author::Gui);
        QVERIFY(drawn);
        QCOMPARE(drawn.value().changes.created, std::vector<Id>{str("v1")});
    }

    void info() {
        Session session(registry(), sample());
        const auto reply = Run{session}("project.info");
        QVERIFY(reply);
        QVERIFY(!reply.value().modifies);
        const QJsonObject value = reply.value().value;
        QCOMPARE(value.value(str("name")).toString(), str("Sample"));
        QCOMPARE(value.value(str("units")).toString(), str("mm"));
        QCOMPARE(value.value(str("size")).toArray(), (QJsonArray{300.0, 200.0}));
        const QJsonArray sheets = value.value(str("sheets")).toArray();
        QCOMPARE(sheets.size(), 2);
        QCOMPARE(json(sheets[1].toObject()),
                 str("{\"active\":\"l4\",\"id\":\"s2\",\"layers\":[{\"colour\":\"#0000FF\","
                     "\"id\":\"l4\",\"locked\":false,\"name\":\"Cut\",\"objects\":1,"
                     "\"visible\":true}],\"name\":\"Back\",\"size\":[600,400]}"));
        QCOMPARE(sheets[0].toObject().value(str("layers")).toArray()[0].toObject().value(
                     str("objects")),
                 QJsonValue(2));

        Project inches = sample();
        inches.units = Units::Inches;
        Session other(registry(), inches);
        QCOMPARE(Run{other}("project.info").value().value.value(str("units")).toString(),
                 str("in"));
    }

    void historyUndoRedo() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        // With nothing done yet, most likely because each command opens the project by itself.
        const auto hint = [&](const char* name) {
            const auto refused = run(name);
            return refused ? QString() : refused.error().hint;
        };
        QCOMPARE(code(run("project.undo")), str("no_history"));
        QVERIFY(hint("project.undo").contains(str("hobel batch")));
        QVERIFY(hint("project.redo").contains(str("dry_run")));
        QVERIFY(run("sheet.rename", {{str("id"), str("s1")}, {str("name"), str("Top")}}));
        QVERIFY(run("layer.add", {{str("sheet"), str("s2")}}));
        auto history = run("project.history");
        QVERIFY(history);
        QCOMPARE(json(history.value().value),
                 str("{\"cursor\":2,\"steps\":[{\"author\":\"cli\",\"command\":\"sheet."
                     "rename\"},{\"author\":\"cli\",\"command\":\"layer.add\"}]}"));
        auto undone = run("project.undo");
        QVERIFY(undone);
        QCOMPARE(undone.value().value.value(str("step")).toString(), str("layer.add"));
        QCOMPARE(undone.value().revision, 3);
        QCOMPARE(undone.value().changes.deleted, std::vector<Id>{str("l5")});
        undone = run("project.undo");
        QVERIFY(undone);
        QCOMPARE(undone.value().value.value(str("step")).toString(), str("sheet.rename"));
        QCOMPARE(code(run("project.undo")), str("no_history"));
        QVERIFY(!hint("project.undo").isEmpty() && !hint("project.undo").contains(str("batch")));
        QVERIFY(sameContent(session.project(), withNext(before, session.project())));
        QCOMPARE(session.project().next.layer, 6); // l5 is not given out again
        const auto redone = run("project.redo");
        QVERIFY(redone);
        QCOMPARE(redone.value().value.value(str("step")).toString(), str("sheet.rename"));
        QCOMPARE(findSheet(session.project(), str("s1"))->name, str("Top"));
        history = run("project.history");
        QCOMPARE(history.value().value.value(str("cursor")), QJsonValue(1));
        QVERIFY(run("project.redo"));
        QCOMPARE(code(run("project.redo")), str("no_history"));
        QVERIFY(!hint("project.redo").isEmpty() && !hint("project.redo").contains(str("batch")));
    }

    void batch() {
        Session session(registry(), sample());
        const Run run{session};
        const auto done = run(
            "project.batch",
            {{str("steps"),
              QJsonArray{call("sheet.add", {{str("name"), str("New")}}),
                         call("layer.add", {{str("sheet"), str("s3")}, {str("name"), str("Two")}}),
                         call("project.info")}}});
        QVERIFY(done);
        QCOMPARE(done.value().revision, 1);
        QCOMPARE(session.history().steps.size(), std::size_t{1});
        const QJsonArray results = done.value().value.value(str("results")).toArray();
        QCOMPARE(json(results[0].toObject()), str("{\"id\":\"s3\",\"layer\":\"l5\"}"));
        QCOMPARE(json(results[1].toObject()), str("{\"id\":\"l6\"}"));
        QCOMPARE(results[2].toObject().value(str("sheets")).toArray().size(), 3);
        QCOMPARE(outline(session.project()), str("s1:l1*,l2,l3 s2:l4* s3:l5*,l6"));
        QCOMPARE(done.value().changes.created, (std::vector<Id>{str("l5"), str("l6"), str("s3")}));

        const Project before = session.project();
        const auto refused = run(
            "project.batch",
            {{str("steps"), QJsonArray{call("sheet.remove", {{str("id"), str("s3")}}),
                                       call("layer.remove", {{str("id"), str("l5")}})}}});
        QCOMPARE(code(refused), str("not_found"));
        QCOMPARE(refused.error().step, std::optional<int>(1));
        QVERIFY(sameContent(session.project(), before));
        QCOMPARE(session.revision(), 1);

        for (const char* inside : {"project.undo", "project.redo", "project.history"}) {
            const auto nested = run("project.batch", {{str("steps"), QJsonArray{call(inside)}}});
            QCOMPARE(code(nested), str("not_in_batch"));
        }
        QCOMPARE(code(run("project.batch", {{str("steps"), QJsonArray{}}})), str("out_of_range"));

        const auto dry = run("project.batch", {{str("steps"), QJsonArray{call("sheet.add")}},
                                               {str("dry_run"), true}});
        QVERIFY(dry);
        QCOMPARE(session.revision(), 1);
        QVERIFY(sameContent(session.project(), before));
    }

    void sheetAdd() {
        Session session(registry(), sample());
        const Run run{session};
        auto added = run("sheet.add");
        QVERIFY(added);
        QCOMPARE(json(added.value().value), str("{\"id\":\"s3\",\"layer\":\"l5\"}"));
        const Sheet* s3 = findSheet(session.project(), str("s3"));
        QCOMPARE(s3->name, str("Sheet 1"));
        QCOMPARE(s3->size, (Size{300.0, 200.0}));
        QCOMPARE(s3->layers.size(), std::size_t{1});
        QCOMPARE(s3->layers[0]->name, str("Layer 1"));
        QCOMPARE(s3->layers[0]->colour, (Colour{0, 0, 0}));
        QVERIFY(s3->layers[0]->visible);
        QVERIFY(!s3->layers[0]->locked);
        QCOMPARE(outline(session.project()), str("s1:l1*,l2,l3 s2:l4* s3:l5*"));

        added = run("sheet.add", {{str("name"), str("Lid")},
                                  {str("size"), QJsonArray{10.5, 1000000}},
                                  {str("position"), 0}});
        QVERIFY(added);
        QCOMPARE(outline(session.project()), str("s4:l6* s1:l1*,l2,l3 s2:l4* s3:l5*"));
        QCOMPARE(findSheet(session.project(), str("s4"))->size, (Size{10.5, 1e6}));
        QVERIFY(run("sheet.add", {{str("position"), 4}}));
        QCOMPARE(findSheet(session.project(), str("s5"))->name, str("Sheet 2"));
        QCOMPARE(session.project().sheets.back()->id, str("s5"));
        QCOMPARE(problems(session.project()).join(u'\n'), QString());

        const Project before = session.project();
        QCOMPARE(code(run("sheet.add", {{str("position"), 6}})), str("out_of_range"));
        QCOMPARE(code(run("sheet.add", {{str("position"), -1}})), str("out_of_range"));
        QCOMPARE(code(run("sheet.add", {{str("name"), str("")}})), str("invalid_format"));
        QCOMPARE(code(run("sheet.add", {{str("name"), QString(QChar(u'\0'))}})),
                 str("invalid_format"));
        QCOMPARE(code(run("sheet.add", {{str("size"), QJsonArray{0, 5}}})), str("out_of_range"));
        QCOMPARE(code(run("sheet.add", {{str("size"), QJsonArray{5, 1000000.5}}})),
                 str("out_of_range"));
        QVERIFY(sameContent(session.project(), before));
    }

    void sheetDuplicate() {
        Session session(registry(), sample());
        const Run run{session};
        const auto copied = run("sheet.duplicate", {{str("id"), str("s1")}});
        QVERIFY(copied);
        QCOMPARE(json(copied.value().value),
                 str("{\"id\":\"s3\",\"layers\":[\"l5\",\"l6\",\"l7\"]}"));
        const Project& p = session.project();
        QCOMPARE(outline(p), str("s1:l1*,l2,l3 s3:l5*,l6,l7 s2:l4*"));
        const Sheet& copy = *findSheet(p, str("s3"));
        const Sheet& original = *findSheet(p, str("s1"));
        QCOMPARE(copy.name, str("Front copy 1"));
        QCOMPARE(copy.size, original.size);
        QCOMPARE(copy.unknown, original.unknown);
        QCOMPARE(copy.rootAttributes, original.rootAttributes);
        QCOMPARE(copy.layers[0]->unknown, original.layers[0]->unknown);
        QCOMPARE(copy.layers[0]->name, str("Cut"));
        QCOMPARE(objectsOn(p, "l5"), str("v6 v7"));
        QCOMPARE(objectsOn(p, "l7"), str("v9"));
        const auto inner = findObject(p, str("v8"));
        QVERIFY(inner);
        QCOMPARE(inner->group->id, str("v7"));
        QVERIFY(std::get<Path>(inner->object->content) ==
                std::get<Path>(findObject(p, str("v3"))->object->content));
        QCOMPARE(p.next, (NextIds{4, 8, 10}));
        QCOMPARE(problems(p).join(u'\n'), QString());
        // The original is the same object: only the sheet list around it changed.
        QCOMPARE(copied.value().changes.changed, std::vector<Id>{});

        QVERIFY(run("sheet.duplicate", {{str("id"), str("s1")}}));
        QCOMPARE(findSheet(session.project(), str("s4"))->name, str("Front copy 2"));
        QVERIFY(run("sheet.duplicate",
                    {{str("id"), str("s2")}, {str("name"), str("B")}, {str("position"), 0}}));
        QCOMPARE(session.project().sheets.front()->name, str("B"));

        QCOMPARE(code(run("sheet.duplicate", {{str("id"), str("s9")}})), str("not_found"));
        QCOMPARE(code(run("sheet.duplicate", {{str("id"), str("l1")}})), str("not_found"));
        QCOMPARE(code(run("sheet.duplicate", {{str("id"), str("s1")}, {str("position"), 9}})),
                 str("out_of_range"));
    }

    void sheetRemoveRenameResizeReorder() {
        Session session(registry(), sample());
        const Run run{session};
        auto removed = run("sheet.remove", {{str("id"), str("s1")}});
        QVERIFY(removed);
        QCOMPARE(removed.value().changes.deleted,
                 (std::vector<Id>{str("l1"), str("l2"), str("l3"), str("s1"), str("v1"),
                                  str("v2"), str("v3"), str("v4")}));
        QCOMPARE(code(run("sheet.remove", {{str("id"), str("s2")}})), str("last_sheet"));
        QCOMPARE(code(run("sheet.remove", {{str("id"), str("s1")}})), str("not_found"));
        QVERIFY(run("project.undo"));

        QVERIFY(run("sheet.rename", {{str("id"), str("s2")}, {str("name"), str("Rear ⟂")}}));
        QCOMPARE(findSheet(session.project(), str("s2"))->name, str("Rear ⟂"));
        QCOMPARE(code(run("sheet.rename", {{str("id"), str("s2")}})), str("missing_argument"));
        QCOMPARE(code(run("sheet.rename", {{str("id"), str("s2")}, {str("name"), str("")}})),
                 str("invalid_format"));

        QVERIFY(run("sheet.resize", {{str("id"), str("s1")}, {str("size"), QJsonArray{1, 2}}}));
        QCOMPARE(findSheet(session.project(), str("s1"))->size, (Size{1, 2}));
        QCOMPARE(code(run("sheet.resize", {{str("id"), str("s1")}, {str("size"), QJsonArray{1}}})),
                 str("wrong_type"));

        QVERIFY(run("sheet.reorder", {{str("id"), str("s1")}, {str("position"), 1}}));
        QCOMPARE(outline(session.project()), str("s2:l4* s1:l1*,l2,l3"));
        const auto same = run("sheet.reorder", {{str("id"), str("s1")}, {str("position"), 1}});
        QVERIFY(same);
        QCOMPARE(same.value().revision, session.revision()); // nothing to do: no step
        QCOMPARE(code(run("sheet.reorder", {{str("id"), str("s1")}, {str("position"), 2}})),
                 str("out_of_range"));
    }

    void layerAdd() {
        Session session(registry(), sample());
        const Run run{session};
        auto added = run("layer.add", {{str("sheet"), str("s1")}});
        QVERIFY(added);
        QCOMPARE(json(added.value().value), str("{\"id\":\"l5\"}"));
        const Layer& l5 = *findLayer(session.project(), str("l5"))->layer;
        QCOMPARE(l5.name, str("Layer 1"));
        QCOMPARE(outline(session.project()), str("s1:l1*,l2,l3,l5 s2:l4*"));
        QVERIFY(run("layer.add", {{str("sheet"), str("s1")},
                                  {str("name"), str("Pocket")},
                                  {str("colour"), str("#a0b1c2")},
                                  {str("position"), 0}}));
        const Layer& l6 = *findLayer(session.project(), str("l6"))->layer;
        QCOMPARE(l6.colour, (Colour{0xA0, 0xB1, 0xC2}));
        QCOMPARE(l6.name, str("Pocket"));
        QCOMPARE(outline(session.project()), str("s1:l6,l1*,l2,l3,l5 s2:l4*"));
        QVERIFY(run("layer.add", {{str("sheet"), str("s1")}}));
        QCOMPARE(findLayer(session.project(), str("l7"))->layer->name, str("Layer 2"));

        QCOMPARE(code(run("layer.add", {{str("sheet"), str("l1")}})), str("not_found"));
        QCOMPARE(code(run("layer.add", {{str("sheet"), str("s1")}, {str("position"), 7}})),
                 str("out_of_range"));
        QCOMPARE(code(run("layer.add", {{str("sheet"), str("s1")}, {str("colour"), str("red")}})),
                 str("invalid_format"));
        QCOMPARE(code(run("layer.add", {})), str("missing_argument"));
    }

    void layerRemove() {
        Session session(registry(), sample());
        const Run run{session};
        QCOMPARE(code(run("layer.remove", {{str("id"), str("l4")}})), str("last_layer"));
        QCOMPARE(code(run("layer.remove", {{str("id"), str("l3")}})), str("not_empty"));
        QVERIFY(run("layer.remove", {{str("id"), str("l2")}}));
        QCOMPARE(outline(session.project()), str("s1:l1*,l3 s2:l4*"));
        // The bottom layer was active: the one above takes over.
        auto removed = run("layer.remove", {{str("id"), str("l1")}, {str("with_objects"), true}});
        QVERIFY(removed);
        QCOMPARE(outline(session.project()), str("s1:l3* s2:l4*"));
        QCOMPARE(removed.value().changes.deleted,
                 (std::vector<Id>{str("l1"), str("v1"), str("v2"), str("v3")}));
        QCOMPARE(removed.value().changes.changed, std::vector<Id>{str("s1")});
        QVERIFY(run("project.undo"));
        QVERIFY(run("project.undo"));

        // Otherwise the one below.
        QVERIFY(run("layer.set-active", {{str("id"), str("l3")}}));
        QVERIFY(run("layer.lock", {{str("id"), str("l3")}}));
        QCOMPARE(code(run("layer.remove", {{str("id"), str("l3")}, {str("with_objects"), true}})),
                 str("locked"));
        QVERIFY(run("layer.lock", {{str("id"), str("l2")}}));
        QVERIFY(run("layer.set-active", {{str("id"), str("l2")}}));
        QVERIFY(run("layer.remove", {{str("id"), str("l2")}})); // empty, so the lock is no matter
        QCOMPARE(outline(session.project()), str("s1:l1*,l3 s2:l4*"));
        QCOMPARE(code(run("layer.remove", {{str("id"), str("s1")}})), str("not_found"));
    }

    void layerProperties() {
        Session session(registry(), sample());
        const Run run{session};
        const auto l1 = [&session] { return *findLayer(session.project(), str("l1"))->layer; };
        QVERIFY(run("layer.rename", {{str("id"), str("l1")}, {str("name"), str("Outline")}}));
        QCOMPARE(l1().name, str("Outline"));
        QCOMPARE(l1().objects.size(), std::size_t{2});
        QCOMPARE(l1().unknown, (Members{{str("speed"), "3.0"}}));
        QVERIFY(run("layer.colour", {{str("id"), str("l1")}, {str("colour"), str("#00ff7f")}}));
        QCOMPARE(l1().colour, (Colour{0, 255, 127}));
        const auto info = run("project.info");
        QCOMPARE(info.value().value[str("sheets")][0][str("layers")][0][str("colour")].toString(),
                 str("#00FF7F"));
        auto shown = run("layer.show", {{str("id"), str("l1")}, {str("visible"), false}});
        QVERIFY(shown);
        QCOMPARE(shown.value().changes.changed, std::vector<Id>{str("l1")});
        QVERIFY(!l1().visible);
        QVERIFY(run("layer.show", {{str("id"), str("l1")}}));
        QVERIFY(l1().visible);
        QVERIFY(run("layer.lock", {{str("id"), str("l1")}}));
        QVERIFY(l1().locked);
        // Properties of a locked layer still change.
        QVERIFY(run("layer.rename", {{str("id"), str("l1")}, {str("name"), str("Locked")}}));
        QVERIFY(run("layer.lock", {{str("id"), str("l1")}, {str("locked"), false}}));
        QVERIFY(!l1().locked);
        const auto again = run("layer.lock", {{str("id"), str("l1")}, {str("locked"), false}});
        QVERIFY(again);
        QCOMPARE(again.value().revision, session.revision());
        QCOMPARE(session.history().steps.size(), std::size_t{7});

        QVERIFY(run("layer.reorder", {{str("id"), str("l1")}, {str("position"), 2}}));
        QCOMPARE(outline(session.project()), str("s1:l2,l3,l1* s2:l4*"));
        QVERIFY(run("layer.reorder", {{str("id"), str("l3")}, {str("position"), 0}}));
        QCOMPARE(outline(session.project()), str("s1:l3,l2,l1* s2:l4*"));
        QCOMPARE(code(run("layer.reorder", {{str("id"), str("l3")}, {str("position"), 3}})),
                 str("out_of_range"));
        QVERIFY(run("layer.set-active", {{str("id"), str("l2")}}));
        QCOMPARE(outline(session.project()), str("s1:l3,l2*,l1 s2:l4*"));
        QCOMPARE(code(run("layer.set-active", {{str("id"), str("v1")}})), str("not_found"));
        QCOMPARE(code(run("layer.colour", {{str("id"), str("l1")}, {str("colour"), str("#12345")}})),
                 str("invalid_format"));
    }

    void layerMerge() {
        Session session(registry(), sample());
        const Run run{session};
        const auto merged = run("layer.merge", {{str("id"), str("l1")}, {str("into"), str("l3")}});
        QVERIFY(merged);
        QCOMPARE(outline(session.project()), str("s1:l2,l3* s2:l4*"));
        QCOMPARE(objectsOn(session.project(), "l3"), str("v4 v1 v2"));
        QCOMPARE(findObject(session.project(), str("v3"))->layer->id, str("l3"));
        QCOMPARE(merged.value().changes.deleted, std::vector<Id>{str("l1")});
        // Moved objects are reported as changed: the journal records their new place.
        QCOMPARE(merged.value().changes.changed,
                 (std::vector<Id>{str("l3"), str("s1"), str("v1"), str("v2")}));
        QVERIFY(run("project.undo"));
        QVERIFY(run("layer.merge", {{str("id"), str("l3")}, {str("into"), str("l1")}}));
        QCOMPARE(objectsOn(session.project(), "l1"), str("v1 v2 v4"));
        QCOMPARE(test::roomToSpare(session.project()), std::size_t(0));
        QVERIFY(run("project.undo"));

        QCOMPARE(code(run("layer.merge", {{str("id"), str("l1")}, {str("into"), str("l1")}})),
                 str("same_layer"));
        QCOMPARE(code(run("layer.merge", {{str("id"), str("l1")}, {str("into"), str("l4")}})),
                 str("other_sheet"));
        QCOMPARE(code(run("layer.merge", {{str("id"), str("l1")}, {str("into"), str("l9")}})),
                 str("not_found"));
        QVERIFY(run("layer.lock", {{str("id"), str("l2")}}));
        QCOMPARE(code(run("layer.merge", {{str("id"), str("l1")}, {str("into"), str("l2")}})),
                 str("locked"));
        // Nothing leaves or joins a locked layer when the merged one is empty.
        QVERIFY(run("layer.merge", {{str("id"), str("l2")}, {str("into"), str("l1")}}));
        QCOMPARE(outline(session.project()), str("s1:l1*,l3 s2:l4*"));
        QVERIFY(run("layer.lock", {{str("id"), str("l3")}}));
        QCOMPARE(code(run("layer.merge", {{str("id"), str("l3")}, {str("into"), str("l1")}})),
                 str("locked"));
    }

    // Every refusal leaves the document, the counters and the revision as they were.
    void refusalsChangeNothing() {
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(run("layer.lock", {{str("id"), str("l3")}}));
        const Project before = session.project();
        const std::int64_t revision = session.revision();
        const std::vector<std::pair<const char*, QJsonObject>> refused = {
            {"sheet.add", {{str("name"), str("")}}},
            {"sheet.add", {{str("position"), 3}}},
            {"sheet.duplicate", {{str("id"), str("s1")}, {str("name"), str("")}}},
            {"sheet.duplicate", {{str("id"), str("s1")}, {str("position"), 3}}},
            {"sheet.remove", {{str("id"), str("v1")}}},
            {"sheet.rename", {{str("id"), str("s7")}, {str("name"), str("x")}}},
            {"sheet.resize", {{str("id"), str("s1")}, {str("size"), QJsonArray{-1, 2}}}},
            {"sheet.reorder", {{str("id"), str("s1")}, {str("position"), 2}}},
            {"layer.add", {{str("sheet"), str("s1")}, {str("name"), str("")}}},
            {"layer.add", {{str("sheet"), str("s3")}}},
            {"layer.remove", {{str("id"), str("l4")}}},
            {"layer.remove", {{str("id"), str("l1")}}},
            {"layer.remove", {{str("id"), str("l3")}, {str("with_objects"), true}}},
            {"layer.rename", {{str("id"), str("l1")}, {str("name"), str("")}}},
            {"layer.colour", {{str("id"), str("l8")}, {str("colour"), str("#000000")}}},
            {"layer.show", {{str("id"), str("s1")}}},
            {"layer.lock", {{str("id"), str("x")}}},
            {"layer.reorder", {{str("id"), str("l1")}, {str("position"), 3}}},
            {"layer.set-active", {{str("id"), str("l9")}}},
            {"layer.merge", {{str("id"), str("l3")}, {str("into"), str("l1")}}},
            {"layer.merge", {{str("id"), str("l1")}, {str("into"), str("l4")}}},
            {"project.redo", {}},
            {"project.batch",
             {{str("steps"), QJsonArray{call("sheet.add"), call("layer.add", {{str("sheet"),
                                                                            str("s9")}})}}}},
        };
        for (const auto& [name, args] : refused) {
            const auto reply = run(name, args);
            QVERIFY2(!reply, name);
            QVERIFY2(sameContent(session.project(), before), name);
            QCOMPARE(session.revision(), revision);
            QVERIFY(!session.lastCommit());
        }
    }

    // Each change, undone, gives back the project as it was apart from the counters, and
    // redone gives back the change.
    void undoRestores() {
        const std::vector<std::pair<const char*, QJsonObject>> changes = {
            {"sheet.add", {}},
            {"sheet.duplicate", {{str("id"), str("s1")}}},
            {"sheet.remove", {{str("id"), str("s2")}}},
            {"sheet.rename", {{str("id"), str("s1")}, {str("name"), str("x")}}},
            {"sheet.resize", {{str("id"), str("s1")}, {str("size"), QJsonArray{3, 4}}}},
            {"sheet.reorder", {{str("id"), str("s2")}, {str("position"), 0}}},
            {"layer.add", {{str("sheet"), str("s1")}, {str("position"), 1}}},
            {"layer.remove", {{str("id"), str("l1")}, {str("with_objects"), true}}},
            {"layer.rename", {{str("id"), str("l2")}, {str("name"), str("y")}}},
            {"layer.colour", {{str("id"), str("l2")}, {str("colour"), str("#FFFFFF")}}},
            {"layer.show", {{str("id"), str("l2")}, {str("visible"), false}}},
            {"layer.lock", {{str("id"), str("l2")}}},
            {"layer.reorder", {{str("id"), str("l3")}, {str("position"), 0}}},
            {"layer.set-active", {{str("id"), str("l3")}}},
            {"layer.merge", {{str("id"), str("l1")}, {str("into"), str("l2")}}},
            {"project.batch",
             {{str("steps"), QJsonArray{call("layer.merge", {{str("id"), str("l3")},
                                                             {str("into"), str("l1")}}),
                                        call("sheet.remove", {{str("id"), str("s2")}})}}}},
        };
        for (const auto& [name, args] : changes) {
            Session session(registry(), sample());
            const Run run{session};
            const Project before = session.project();
            QVERIFY2(run(name, args), name);
            QCOMPARE(session.revision(), 1);
            const Project after = session.project();
            QVERIFY2(problems(after).isEmpty(), name);
            QVERIFY(run("project.undo"));
            QVERIFY2(sameContent(session.project(), withNext(before, after)), name);
            QVERIFY(run("project.redo"));
            QVERIFY2(sameContent(session.project(), after), name);
        }
    }

    // Random calls, right and wrong, in random order: the project stays sound, results
    // match their declarations, refusals change nothing, and undoing everything gives
    // back the start.
    void randomSequences() {
        std::mt19937 random(20261222);
        const auto pick = [&random](qsizetype count) {
            return std::uniform_int_distribution<qsizetype>(0, count - 1)(random);
        };
        const char* const commands[] = {"sheet.add",    "sheet.duplicate", "sheet.remove",
                                        "sheet.rename", "sheet.resize",    "sheet.reorder",
                                        "layer.add",    "layer.remove",    "layer.rename",
                                        "layer.colour", "layer.show",      "layer.lock",
                                        "layer.reorder", "layer.set-active", "layer.merge"};
        const auto anyId = [&](const Project& p, IdKind kind) {
            QStringList ids;
            for (const SheetPtr& s : p.sheets) {
                if (kind == IdKind::Sheet)
                    ids << s->id;
                for (const LayerPtr& l : s->layers)
                    if (kind == IdKind::Layer)
                        ids << l->id;
            }
            if (pick(12) == 0)
                return pick(2) == 0 ? str("v1") : str("l99");
            return ids[pick(ids.size())];
        };
        const auto argumentsFor = [&](const char* name, const Project& p) {
            QJsonObject a;
            const QString n = str(name);
            const bool onSheet = n.startsWith(str("sheet."));
            if (n == str("layer.add"))
                a[str("sheet")] = anyId(p, IdKind::Sheet);
            else if (n != str("sheet.add"))
                a[str("id")] = anyId(p, onSheet ? IdKind::Sheet : IdKind::Layer);
            if (n.endsWith(str(".rename")) || (n.endsWith(str(".add")) && pick(2)))
                a[str("name")] = pick(8) == 0 ? QString() : str("N") + QString::number(pick(3));
            if (n.endsWith(str("reorder")) || (n.endsWith(str(".add")) && pick(2)) ||
                (n == str("sheet.duplicate") && pick(2)))
                a[str("position")] = pick(5);
            if (n == str("sheet.resize") || (n == str("sheet.add") && pick(2)))
                a[str("size")] = QJsonArray{double(pick(4)), 50.0};
            if (n == str("layer.colour") || (n == str("layer.add") && pick(2)))
                a[str("colour")] = pick(2) ? str("#12AB9F") : str("#ffffff");
            if (n == str("layer.show"))
                a[str("visible")] = pick(2) == 0;
            if (n == str("layer.lock"))
                a[str("locked")] = pick(2) == 0;
            if (n == str("layer.remove"))
                a[str("with_objects")] = pick(2) == 0;
            if (n == str("layer.merge"))
                a[str("into")] = anyId(p, IdKind::Layer);
            return a;
        };

        int accepted = 0;
        for (int round = 0; round < 30; ++round) {
            Session session(registry(), sample());
            const Run run{session};
            const Project start = session.project();
            for (int i = 0; i < 40; ++i) {
                const Project before = session.project();
                const std::int64_t revision = session.revision();
                const int kind = int(pick(10));
                Result<Reply> reply = Error{};
                QString what;
                if (kind == 0) {
                    what = str("project.undo");
                    reply = run("project.undo");
                } else if (kind == 1) {
                    what = str("project.redo");
                    reply = run("project.redo");
                } else if (kind == 2) {
                    QJsonArray steps;
                    Project ahead = before; // ids for later steps; may be stale, which is fine
                    for (qsizetype s = 0, n = 1 + pick(3); s < n; ++s) {
                        const char* name = commands[pick(std::size(commands))];
                        steps.append(call(name, argumentsFor(name, ahead)));
                    }
                    what = json(QJsonObject{{str("steps"), steps}});
                    reply = run("project.batch", {{str("steps"), steps}});
                } else {
                    const char* name = commands[pick(std::size(commands))];
                    const QJsonObject args = argumentsFor(name, before);
                    what = str(name) + u' ' + json(args);
                    reply = run(name, args);
                }
                const QString problems_ = problems(session.project()).join(u'\n');
                QVERIFY2(problems_.isEmpty(), qPrintable(what + u'\n' + problems_));
                if (reply) {
                    ++accepted;
                    QCOMPARE(reply.value().revision, session.revision());
                } else {
                    QVERIFY2(sameContent(session.project(), before), qPrintable(what));
                    QCOMPARE(session.revision(), revision);
                }
            }
            const Project end = session.project();
            const ProjectPtr newest = session.history().versions.back();
            while (session.canUndo())
                QVERIFY(run("project.undo"));
            QVERIFY(sameContent(session.project(), withNext(start, end)));
            while (session.canRedo())
                QVERIFY(run("project.redo"));
            QVERIFY(sameContent(session.project(), withNext(*newest, end)));
        }
        // The calls must not be refused so often that the test proves little.
        QVERIFY2(accepted > 30 * 40 / 3, qPrintable(QString::number(accepted)));
    }
};

HOBEL_TEST_MAIN(TestStructureCommands)
#include "tst_structure_commands.moc"
