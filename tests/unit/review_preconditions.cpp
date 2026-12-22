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

// The review of M1-23, written from docs/protocol.md, "Preconditions for edits" and "GUI
// selection". Uses only the commands of the program.

using namespace hobel;
using namespace hobel::doc;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

constexpr ClientId kGui = 1;
constexpr ClientId kAgent = 2;
constexpr ClientId kOther = 3;

const Registry& commands() {
    static const Registry registry = [] {
        Registry r;
        for (const auto add : {addStructureCommands, addDrawCommands, addQueryCommands,
                               addSelectionCommands, addTransformCommands, addArrangeCommands})
            if (!add(r))
                qFatal("A command group was refused.");
        return r;
    }();
    return registry;
}

QJsonArray ids(const QString& text) {
    QJsonArray all;
    for (const QString& id : text.split(' ', Qt::SkipEmptyParts))
        all.append(id);
    return all;
}

QString joined(const QJsonValue& list) {
    QStringList all;
    for (const QJsonValue& id : list.toArray())
        all << id.toString();
    return all.join(' ');
}

QJsonObject step(const char* name, QJsonObject args) {
    return {{"name", name}, {"args", std::move(args)}};
}

// "ok", "items_changed v1 v2" or the code.
QString outcome(const Result<Reply>& result) {
    if (result)
        return "ok";
    const Error& error = result.error();
    if (error.code != "items_changed")
        return error.code;
    const QJsonArray listed = error.data["ids"].toArray();
    const qint64 total = error.data["total"].toInteger(-1);
    if (listed.size() != std::min<qint64>(total, 1024))
        return "bad total";
    return (error.code + ' ' + joined(listed)).trimmed();
}

// l1 Cut: v1, v2 (v3, v4 (v5, v6)), v7. l2 Mark: v8. l3 Back, on s2: v9. l4: empty.
Project sample() {
    Project p;
    p.name = "Job";
    p.defaultSize = {600, 400};
    p.sheets = {
        sheet("s1", "Front",
              {layer("l1", "Cut",
                     {square("v1", 0, 0),
                      group("v2", {square("v3", 10, 0),
                                   group("v4", {square("v5", 20, 0), square("v6", 30, 0)})}),
                      square("v7", 40, 0)}),
               layer("l2", "Mark", {square("v8", 0, 10)})}),
        sheet("s2", "Back", {layer("l3", "Back", {square("v9", 0, 0)}), layer("l4", "Empty")})};
    p.next = {3, 5, 10};
    return p;
}

struct Fixture {
    Session session{commands(), sample(), 100};

    QString run(ClientId client, const char* name, QJsonObject args = {}) {
        return outcome(session.run(name, args, Author::Mcp, client));
    }
    QString ask(ClientId client, qint64 since, const QString& items, const QString& contents = {}) {
        QJsonObject args{{"unchanged_since", since}, {"dry_run", true}};
        if (!items.isEmpty())
            args["unchanged_ids"] = ids(items);
        if (!contents.isEmpty())
            args["unchanged_contents"] = ids(contents);
        return run(client, "sheet.add", args);
    }
    QString selected() const {
        const auto& all = *session.selection();
        return QStringList(all.begin(), all.end()).join(' ') +
               QString(" @%1").arg(session.selectionGeneration());
    }
};

QJsonObject moving(const char* objects) {
    return {{"objects", objects}, {"by", QJsonArray{1, 0}}};
}

} // namespace

class ReviewPreconditions : public QObject {
    Q_OBJECT
private slots:
    void groupsInsideOut();
    void groupTakenApartAndBack();
    void sheetRemovedAndBack();
    void whoUndid();
    void emptyLayerFilledByOther();
    void orderOfRefusals();
    void refusalLeavesNothing();
    void fullLists();
    void bigSelection();
    void selectionFollowsBatch();
    void recovery();
    void historyKept();
    void againstReplies();
};

// A change deep inside counts for every group around it, a move of the group for all in it.
void ReviewPreconditions::groupsInsideOut() {
    Fixture f;
    QCOMPARE(f.run(kAgent, "transform.move", moving("v2")), "ok"); // 101
    QCOMPARE(f.ask(kGui, 100, "v1 v2 v3 v4 v5 v6 v7 v8 l1", "l1 l2"),
             "items_changed l1 v2 v3 v4 v5 v6");
    QCOMPARE(f.ask(kGui, 100, "l1 l2 v1", "l2 l3 l4"), "ok");
    QCOMPARE(f.ask(kAgent, 100, "v2 v5", "l1"), "ok");
    // The agent's own later change does not hide the GUI's earlier one.
    QCOMPARE(f.run(kGui, "transform.move", moving("v2")), "ok");   // 102
    QCOMPARE(f.run(kAgent, "transform.move", moving("v2")), "ok"); // 103
    QCOMPARE(f.run(kAgent, "transform.move", moving("v2")), "ok"); // 104
    QCOMPARE(f.ask(kAgent, 101, "v5"), "items_changed v5");
    QCOMPARE(f.ask(kAgent, 102, "v5"), "ok");
    QCOMPARE(f.ask(kGui, 103, "v5"), "items_changed v5");
    QCOMPARE(f.ask(kOther, 103, "v5"), "items_changed v5");
    QCOMPARE(f.ask(kOther, 104, "v5"), "ok");
}

void ReviewPreconditions::groupTakenApartAndBack() {
    Fixture f;
    QCOMPARE(f.run(kAgent, "arrange.ungroup", {{"objects", "v2"}}), "ok"); // 101
    QCOMPARE(f.ask(kGui, 100, "v1 v2 v3 v4 v5 v6"), "items_changed v2 v3 v4");
    QCOMPARE(f.ask(kGui, 101, "v2"), "items_changed v2"); // gone
    QCOMPARE(f.run(kAgent, "project.undo"), "ok");        // 102
    QCOMPARE(f.ask(kGui, 101, "v1 v2 v3 v4 v5 v6"), "items_changed v2 v3 v4");
    QCOMPARE(f.ask(kGui, 102, "v1 v2 v3 v4 v5 v6"), "ok");
    // Its author, too, may use it again.
    QCOMPARE(f.ask(kAgent, 100, "v1 v2 v3 v4 v5 v6", "l1 l2 l3 l4"), "ok");
}

void ReviewPreconditions::sheetRemovedAndBack() {
    Fixture f;
    QCOMPARE(f.run(kAgent, "sheet.remove", {{"id", "s2"}}), "ok"); // 101
    QCOMPARE(f.ask(kGui, 101, "l3 l4 v9 v8", "l2 l3 l4"), "items_changed l3 l4 v9");
    // Still a sheet's id, whether there is such a sheet or not.
    QCOMPARE(f.ask(kGui, 101, "s2"), "invalid_params");
    QCOMPARE(f.ask(kGui, 101, "l2", "s77"), "invalid_params");
    QCOMPARE(f.run(kGui, "project.undo"), "ok"); // 102
    QCOMPARE(f.ask(kGui, 100, "l3 l4 v9 v8"), "items_changed l3 l4 v9");
    QCOMPARE(f.ask(kGui, 101, "l3 l4 v9 v8", "l3 l4"), "ok");
    QCOMPARE(f.ask(kAgent, 101, "l3 l4 v9 v8"), "items_changed l3 l4 v9");
    // Layers that change their place, and sheets, are no change of anything listed.
    QCOMPARE(f.run(kAgent, "sheet.reorder", {{"id", "s2"}, {"position", 0}}), "ok");
    QCOMPARE(f.run(kAgent, "sheet.rename", {{"id", "s2"}, {"name", "B"}}), "ok");
    QCOMPARE(f.run(kAgent, "layer.reorder", {{"id", "l1"}, {"position", 1}}), "ok");
    QCOMPARE(f.session.revision(), 105);
    QCOMPARE(f.ask(kGui, 102, "l1 l2 l3 l4 v1 v9", "l1 l2 l3 l4"), "ok");
}

// Undo and redo belong to who asked, not to who made the step.
void ReviewPreconditions::whoUndid() {
    Fixture f;
    QCOMPARE(f.run(kGui, "transform.move", moving("v1")), "ok"); // 101
    QCOMPARE(f.run(kAgent, "project.undo"), "ok");               // 102
    QCOMPARE(f.ask(kGui, 101, "v1", "l1"), "items_changed l1 v1");
    QCOMPARE(f.ask(kAgent, 101, "v1", "l1"), "ok");
    QCOMPARE(f.ask(kAgent, 100, "v1"), "items_changed v1");
    QCOMPARE(f.run(kGui, "project.redo"), "ok"); // 103
    QCOMPARE(f.ask(kGui, 102, "v1"), "ok");
    QCOMPARE(f.ask(kGui, 101, "v1"), "items_changed v1");
    QCOMPARE(f.run(kGui, "layer.rename", {{"id", "l1"}, {"name", "New"}}), "ok"); // 104
    QCOMPARE(f.run(kAgent, "project.undo"), "ok");                                // 105
    QCOMPARE(f.ask(kGui, 104, "l1 v1", "l1"), "items_changed l1");
    QCOMPARE(f.ask(kGui, 104, "v1", "l1"), "ok");
    // With nothing left to redo, no revision and no change.
    QCOMPARE(f.run(kAgent, "transform.move", moving("v8")), "ok"); // 106
    QCOMPARE(f.run(kAgent, "project.redo"), "no_history");
    QCOMPARE(f.session.revision(), 106);
    QCOMPARE(f.ask(kGui, 105, "v1 l1", "l1"), "ok");
    // The controls go with undo as with any other edit.
    QCOMPARE(f.run(kGui, "project.undo", {{"unchanged_since", 105}, {"unchanged_ids", ids("v8")}}),
             "items_changed v8");
    QCOMPARE(f.session.revision(), 106);
}

// "Deleting a layer with its objects lists it in both."
void ReviewPreconditions::emptyLayerFilledByOther() {
    Fixture f;
    const QJsonObject remove{{"id", "l4"},
                             {"with_objects", true},
                             {"unchanged_since", 100},
                             {"unchanged_ids", ids("l4")},
                             {"unchanged_contents", ids("l4")}};
    const QJsonObject line{{"on", "l4"}, {"from", QJsonArray{0, 0}}, {"to", QJsonArray{1, 1}}};
    QCOMPARE(f.run(kAgent, "draw.line", line), "ok"); // 101, v10
    QCOMPARE(f.run(kGui, "layer.remove", remove), "items_changed l4");
    // Taken away again: it is as the GUI saw it, but it was changed.
    QCOMPARE(f.run(kAgent, "arrange.delete", {{"objects", "v10"}}), "ok"); // 102
    QCOMPARE(f.run(kGui, "layer.remove", remove), "items_changed l4");
    QCOMPARE(f.run(kAgent, "layer.remove", remove), "ok"); // 103
    QCOMPARE(f.run(kGui, "layer.remove", remove), "items_changed l4");
}

void ReviewPreconditions::orderOfRefusals() {
    Fixture f;
    QCOMPARE(f.run(kAgent, "transform.move", moving("v1")), "ok"); // 101
    const auto ask = [&](QJsonObject args) { return f.run(kGui, "transform.move", args); };
    QJsonObject args = moving("v99"); // the command's own refusal is the last
    args["unchanged_since"] = 100;
    args["unchanged_ids"] = ids("v1");
    args["unchanged_selection"] = 5;
    args["if_revision"] = 100;
    args["unchanged_contents"] = ids("v1");
    QCOMPARE(ask(args), "invalid_params");
    args.remove("unchanged_contents");
    QCOMPARE(ask(args), "revision_conflict");
    args["if_revision"] = 101;
    QCOMPARE(ask(args), "no_gui");
    f.session.setSelection(std::vector<Id>{});
    QCOMPARE(ask(args), "items_changed"); // no ids: the generation
    args["unchanged_selection"] = 0;
    QCOMPARE(ask(args), "items_changed v1");
    args["unchanged_since"] = 101;
    QCOMPARE(ask(args), "not_found");
    args["dry_run"] = true;
    QCOMPARE(ask(args), "not_found");
    args["unchanged_since"] = 102;
    QCOMPARE(ask(args), "invalid_params");
    // An empty selection has nothing that could have changed.
    QCOMPARE(f.run(kGui, "sheet.add",
                   {{"unchanged_since", 100}, {"unchanged_selection", 0}, {"dry_run", true}}),
             "ok");
}

void ReviewPreconditions::refusalLeavesNothing() {
    Fixture f;
    f.session.setSelection(std::vector<Id>{});
    QCOMPARE(f.run(kGui, "selection.set", {{"ids", ids("v1 v2 v8")}}), "ok");
    QCOMPARE(f.run(kAgent, "transform.move", moving("v1")), "ok"); // 101
    const auto version = f.session.version();
    // The second step fails after the first one deleted what is selected.
    const QJsonArray steps{step("arrange.delete", {{"objects", "v1 v2"}}),
                           step("arrange.delete", {{"objects", "v1"}})};
    QCOMPARE(f.run(kAgent, "project.batch", {{"steps", steps}}), "not_found");
    QCOMPARE(f.run(kAgent, "project.batch", {{"steps", QJsonArray{steps[0]}}, {"dry_run", true}}),
             "ok");
    QCOMPARE(f.run(kGui, "arrange.delete",
                   {{"objects", "v1 v8"}, {"unchanged_since", 100}, {"unchanged_ids", ids("v1")}}),
             "items_changed v1");
    QVERIFY(!f.session.lastCommit());
    QCOMPARE(f.session.version(), version);
    QCOMPARE(f.session.revision(), 101);
    QCOMPARE(f.selected(), "v1 v2 v8 @1");
    QCOMPARE(f.ask(kGui, 100, "v2 v3 v8", "l2"), "ok");
    QCOMPARE(f.ask(kGui, 101, "v1", "l1"), "ok");
    // A no-op: the layer has this name already.
    QCOMPARE(f.run(kAgent, "layer.rename", {{"id", "l1"}, {"name", "Cut"}}), "ok");
    QCOMPARE(f.session.revision(), 101);
    QCOMPARE(f.ask(kGui, 100, "l1"), "ok");
}

// Both lists full, everything in them failing, and none counted twice.
void ReviewPreconditions::fullLists() {
    Fixture f;
    QJsonArray gone;
    for (int i = 100; i < 1124; ++i)
        gone.append(QString("l%1").arg(i));
    QJsonArray objects;
    for (int i = 100; i < 1124; ++i)
        objects.append(QString("v%1").arg(i));
    const auto total = [&](const QJsonArray& items, const QJsonArray& contents) {
        const auto refused = f.session.run(
            "sheet.add",
            {{"unchanged_since", 100}, {"unchanged_ids", items}, {"unchanged_contents", contents}},
            Author::Gui, kGui);
        if (outcome(refused).startsWith("items_changed"))
            return refused.error().data["total"].toInteger();
        return qint64(-1);
    };
    QCOMPARE(total(objects, gone), 2048);
    QCOMPARE(total(gone, gone), 1024);
    const auto refused = f.session.run(
        "sheet.add",
        {{"unchanged_since", 100}, {"unchanged_ids", objects}, {"unchanged_contents", gone}},
        Author::Gui, kGui);
    const QJsonArray listed = refused.error().data["ids"].toArray();
    QCOMPARE(listed.size(), 1024);
    QCOMPARE(listed.first().toString(), "l100");
    QVERIFY(listed.last().toString().startsWith('l')); // ASCII order: all layers come first
    QVERIFY(!refused.error().message.contains(QChar(0xa0)));
    QVERIFY(refused.error().message.contains("2048"));
    QCOMPARE(f.session.revision(), 100);
}

// More than 1024, the case unchanged_selection is for.
void ReviewPreconditions::bigSelection() {
    Project p = test::emptyProject();
    std::vector<ObjectPtr> objects;
    for (int i = 1; i <= 1200; ++i)
        objects.push_back(square(QString("v%1").arg(i), i, 0));
    p.sheets = {sheet("s1", "S", {layer("l1", "L", std::move(objects))})};
    p.next.object = 1201;
    Session s(commands(), std::move(p));
    s.setSelection(std::vector<Id>{});
    const auto run = [&](ClientId client, const char* name, QJsonObject args) {
        return outcome(s.run(name, args, Author::Mcp, client));
    };
    QCOMPARE(run(kGui, "selection.set", {{"select", "all"}}), "ok");
    QJsonObject gesture = moving("selected");
    gesture["unchanged_since"] = 0;
    gesture["unchanged_selection"] = 1;
    QCOMPARE(run(kGui, "transform.move", gesture), "ok"); // 1
    QCOMPARE(run(kGui, "transform.move", gesture), "ok"); // 2, its own change does not count
    QCOMPARE(run(kAgent, "transform.move", moving("v1199")), "ok"); // 3
    QCOMPARE(run(kGui, "transform.move", gesture), "items_changed v1199");
    gesture["unchanged_since"] = 3;
    QCOMPARE(run(kGui, "transform.move", gesture), "ok"); // 4
    // Pages of one generation, while another client deletes in between.
    const auto page = [&](int offset, int generation) {
        return s.run("selection.get", {{"offset", offset}, {"generation", generation}}, Author::Gui,
                     kGui);
    };
    QCOMPARE(page(0, 1).value().value["ids"].toArray().size(), 1024);
    QCOMPARE(run(kAgent, "arrange.delete", {{"objects", "v1 v2 v3"}}), "ok"); // 5
    QCOMPARE(s.selectionGeneration(), 2); // three objects, one change
    QCOMPARE(outcome(page(1024, 1)), "selection_changed");
    QCOMPARE(page(1024, 2).value().value["ids"].toArray().size(), 173);
    QCOMPARE(page(1197, 2).value().value["ids"].toArray().size(), 0);
    QVERIFY(!page(1198, 2));
    // The gesture's selection is another one now.
    QCOMPARE(run(kGui, "transform.move", gesture), "items_changed");
}

// One commit counts once, and what a batch deletes and makes anew stays out.
void ReviewPreconditions::selectionFollowsBatch() {
    Fixture f;
    f.session.setSelection(std::vector<Id>{});
    QCOMPARE(f.run(kGui, "selection.set", {{"ids", ids("v1 v7 v8 v9")}}), "ok");
    const QJsonArray steps{step("arrange.group", {{"objects", "v1 v7"}}),
                           step("arrange.delete", {{"objects", "v8"}}),
                           step("transform.move", moving("selected"))};
    QCOMPARE(f.run(kAgent, "project.batch", {{"steps", steps}}), "ok"); // 101
    QCOMPARE(f.selected(), "v9 @2");
    QCOMPARE(f.ask(kGui, 100, "v9"), "items_changed v9"); // moved as `selected`
    // Grouped and ungrouped in one batch: still top-level, nothing vanished.
    QCOMPARE(f.run(kGui, "selection.set", {{"ids", ids("v9")}}), "ok");
    QCOMPARE(f.selected(), "v9 @2");
    const QJsonArray around{step("arrange.group", {{"objects", "v9"}}),
                            step("arrange.ungroup", {{"objects", "v11"}})};
    QCOMPARE(f.run(kAgent, "project.batch", {{"steps", around}}), "ok");
    QCOMPARE(f.selected(), "v9 @2");
    // Undo of the grouping deletes the group, which was selected.
    QCOMPARE(f.run(kGui, "selection.set", {{"ids", ids("v10 v9")}}), "ok");
    QCOMPARE(f.selected(), "v10 v9 @3");
    while (f.session.canUndo())
        QCOMPARE(f.run(kAgent, "project.undo"), "ok");
    QCOMPARE(f.selected(), "v9 @4");
    // Moved to another layer: still selected.
    QCOMPARE(f.run(kGui, "selection.set", {{"ids", ids("v1 v2")}}), "ok");
    QCOMPARE(f.run(kAgent, "layer.merge", {{"id", "l1"}, {"into", "l2"}}), "ok");
    QCOMPARE(f.selected(), "v1 v2 @5");
}

void ReviewPreconditions::recovery() {
    Fixture f;
    std::vector<Commit> journal;
    const auto commit = [&](const char* name, QJsonObject args) {
        QCOMPARE(f.run(kAgent, name, args), "ok");
        journal.push_back(*f.session.lastCommit());
    };
    commit("transform.move", moving("v1"));
    commit("arrange.delete", {{"objects", "v8"}});
    commit("project.undo", {});
    Fixture r;
    for (const Commit& c : journal)
        QVERIFY(r.session.replay(c));
    QCOMPARE(r.session.revision(), 103);
    QCOMPARE(r.ask(kGui, 102, "v1"), "invalid_params");
    QCOMPARE(r.ask(kGui, 103, "v1 v8 l2", "l1 l2"), "ok");
    // A journal entry that does not fit changes nothing.
    QVERIFY(!r.session.replay(journal[0]));
    QCOMPARE(r.ask(kGui, 103, "v1"), "ok");
    // Redo of a step from before the crash.
    QCOMPARE(r.run(kAgent, "project.redo"), "ok"); // 104
    QCOMPARE(r.ask(kGui, 103, "v8 v1", "l1 l2"), "items_changed l2 v8");
    QCOMPARE(r.run(kAgent, "project.undo"), "ok"); // 105
    QCOMPARE(r.ask(kGui, 104, "v8"), "items_changed v8");
    QCOMPARE(r.ask(kAgent, 103, "v8"), "ok");
}

// Dropping the steps that could be redone does not drop who changed what.
void ReviewPreconditions::historyKept() {
    Fixture f;
    QCOMPARE(f.run(kAgent, "draw.line",
                   {{"on", "l2"}, {"from", QJsonArray{0, 0}}, {"to", QJsonArray{1, 1}}}),
             "ok");                                              // 101, v10
    QCOMPARE(f.run(kGui, "project.undo"), "ok");                 // 102
    QCOMPARE(f.run(kGui, "transform.move", moving("v1")), "ok"); // 103
    QCOMPARE(f.ask(kGui, 100, "v8", "l2"), "items_changed l2");
    QCOMPARE(f.ask(kAgent, 101, "v8", "l2"), "items_changed l2");
    QCOMPARE(f.ask(kGui, 103, "v10"), "items_changed v10"); // gone for good
}

// Random commands of the program by three clients, singly, in batches, refused and as dry
// runs. What should fail is told from the lists in the replies, as the protocol words it,
// and from the versions before and after.
void ReviewPreconditions::againstReplies() {
    std::mt19937 random(23);
    struct Made {
        ClientId client = 0;
        std::set<Id> items;
        std::set<Id> contents;
    };
    int accepted = 0;
    int refused = 0;
    int pruned = 0;
    std::map<QString, int> used;
    for (int round = 0; round < 12; ++round) {
        Session s(commands(), sample(), 3);
        s.setSelection(std::vector<Id>{});
        std::vector<Made> made; // made[i] is revision 4 + i
        std::set<Id> known;
        std::set<Id> layers;
        for (int turn = 0; turn < 60; ++turn) {
            const ClientId client = 1 + ClientId(random() % 3);
            const ProjectPtr before = s.version();
            std::vector<Id> top;
            for (const SheetPtr& sh : before->sheets)
                for (const LayerPtr& l : sh->layers)
                    for (const ObjectPtr& o : l->objects)
                        top.push_back(o->id);
            const std::vector<Id> onLayers = test::layerIds(*before);
            const auto object = [&] { return top.empty() ? Id("v1") : top[random() % top.size()]; };
            const auto someLayer = [&] { return onLayers[random() % onLayers.size()]; };
            const auto someSheet = [&] {
                return before->sheets[random() % before->sheets.size()]->id;
            };
            const auto edit = [&]() -> QJsonObject {
                const QString pair = object() + ' ' + object();
                switch (random() % 17) {
                case 0:
                    return step("transform.move", {{"objects", pair}, {"by", QJsonArray{1, 2}}});
                case 1:
                case 2:
                    return step("arrange.group", {{"objects", pair}});
                case 3:
                    return step("arrange.ungroup", {{"objects", object()}});
                case 4:
                    return step("arrange.delete", {{"objects", object()}});
                case 5:
                    return step("arrange.copy", {{"objects", object()}, {"to", someLayer()}});
                case 6:
                    return step("layer.merge", {{"id", someLayer()}, {"into", someLayer()}});
                case 7:
                    return step("layer.remove", {{"id", someLayer()}, {"with_objects", true}});
                case 8:
                    return step("layer.add", {{"sheet", someSheet()}});
                case 9:
                    return step("layer.rename",
                                {{"id", someLayer()}, {"name", QString::number(random() % 5)}});
                case 10:
                    return step("layer.show",
                                {{"id", someLayer()}, {"visible", random() % 2 == 0}});
                case 11:
                    return step("layer.reorder", {{"id", someLayer()}, {"position", 0}});
                case 12:
                    return step("sheet.duplicate", {{"id", someSheet()}});
                case 13:
                    return step("sheet.remove", {{"id", someSheet()}});
                case 14:
                    return step("draw.line", {{"on", someLayer()},
                                              {"from", QJsonArray{0, 0}},
                                              {"to", QJsonArray{3, 4}}});
                case 15:
                    return step("layer.set-active", {{"id", someLayer()}});
                default:
                    return step("transform.move", {{"objects", "all"}, {"by", QJsonArray{1, 0}}});
                }
            };
            QString name;
            QJsonObject args;
            const auto kind = random() % 10;
            if (kind < 2) {
                name = "project.undo";
            } else if (kind < 4) {
                name = "project.redo";
            } else if (kind < 6) {
                name = "project.batch";
                args = {{"steps", QJsonArray{edit(), edit()}}};
            } else {
                const QJsonObject one = edit();
                name = one["name"].toString();
                args = one["args"].toObject();
            }
            if (random() % 8 == 0)
                args["dry_run"] = true;
            if (random() % 3 == 0) {
                QStringList chosen{object(), object()};
                chosen.removeDuplicates();
                QCOMPARE(outcome(s.run("selection.set", {{"ids", ids(chosen.join(' '))}},
                                       Author::Gui, kGui)),
                         "ok");
            }
            const auto selection = *s.selection();
            const auto generation = s.selectionGeneration();
            const auto revision = s.revision();
            const auto reply = s.run(name, args, Author::Mcp, client);
            const ProjectPtr after = s.version();
            if (!s.lastCommit()) {
                QCOMPARE(s.revision(), revision);
                QCOMPARE(after, before);
                QCOMPARE(*s.selection(), selection);
                QCOMPARE(s.selectionGeneration(), generation);
            } else {
                QVERIFY(reply);
                ++used[name];
                QCOMPARE(s.revision(), revision + 1);
                Made now;
                now.client = client;
                std::set<Id> listed;
                for (const auto* list :
                     {&reply.value().changes.created, &reply.value().changes.changed,
                      &reply.value().changes.deleted})
                    listed.insert(list->begin(), list->end());
                for (const Id& id : listed)
                    if (id.startsWith('v'))
                        now.items.insert(id);
                std::map<Id, std::pair<LayerPtr, LayerPtr>> pairs;
                std::set<Id> topNow;
                for (const bool later : {false, true})
                    for (const SheetPtr& sh : (later ? after : before)->sheets)
                        for (const LayerPtr& l : sh->layers) {
                            (later ? pairs[l->id].second : pairs[l->id].first) = l;
                            const std::function<bool(const ObjectPtr&)> touched =
                                [&](const ObjectPtr& o) {
                                    bool any = listed.contains(o->id);
                                    if (const auto* g = std::get_if<Group>(&o->content))
                                        for (const ObjectPtr& child : g->children)
                                            any = touched(child) || any;
                                    if (any)
                                        now.items.insert(o->id);
                                    return any;
                                };
                            for (const ObjectPtr& o : l->objects) {
                                if (touched(o))
                                    now.contents.insert(l->id);
                                if (later)
                                    topNow.insert(o->id);
                            }
                        }
                for (const auto& [id, both] : pairs) {
                    const auto& [a, b] = both;
                    if (!a || !b || a->name != b->name || a->visible != b->visible ||
                        a->locked != b->locked || a->colour != b->colour)
                        now.items.insert(id);
                    std::vector<Id> was;
                    std::vector<Id> is;
                    if (a)
                        for (const ObjectPtr& o : a->objects)
                            was.push_back(o->id);
                    if (b)
                        for (const ObjectPtr& o : b->objects)
                            is.push_back(o->id);
                    if (was != is)
                        now.contents.insert(id);
                    layers.insert(id);
                }
                known.insert(now.items.begin(), now.items.end());
                made.push_back(std::move(now));
                std::vector<Id> left;
                for (const Id& id : selection)
                    if (topNow.contains(id))
                        left.push_back(id);
                QCOMPARE(*s.selection(), left);
                QCOMPARE(s.selectionGeneration(), generation + (left == selection ? 0 : 1));
                pruned += left == selection ? 0 : 1;
            }

            const ClientId asking = 1 + ClientId(random() % 3);
            const std::size_t since = random() % (made.size() + 1);
            std::set<Id> present;
            for (const Id& id : test::objectIds(*after))
                present.insert(id);
            for (const Id& id : test::layerIds(*after))
                present.insert(id);
            const auto expected = [&](const std::set<Id>& asked, std::set<Id> Made::* part) {
                QStringList failing;
                for (const Id& id : asked) {
                    bool fails = part != nullptr && !present.contains(id);
                    for (std::size_t r = since; r < made.size(); ++r)
                        fails = fails || (made[r].client != asking && (made[r].*part).contains(id));
                    if (fails)
                        failing << id;
                }
                return failing.isEmpty() ? QString("ok") : "items_changed " + failing.join(' ');
            };
            const auto ask = [&](const char* control, const QJsonValue& value) {
                return outcome(s.run(
                    "sheet.add",
                    {{"unchanged_since", qint64(3 + since)}, {control, value}, {"dry_run", true}},
                    Author::Mcp, asking));
            };
            const auto list = [](const std::set<Id>& all) {
                QJsonArray array;
                for (const Id& id : all)
                    array.append(id);
                return array;
            };
            if (!known.empty() && known.size() <= 1024) {
                const QString own = expected(known, &Made::items);
                QCOMPARE(ask("unchanged_ids", list(known)), own);
                ++(own == "ok" ? accepted : refused);
            }
            if (!layers.empty())
                QCOMPARE(ask("unchanged_contents", list(layers)),
                         expected(layers, &Made::contents));
            QCOMPARE(ask("unchanged_selection", qint64(s.selectionGeneration())),
                     expected({s.selection()->begin(), s.selection()->end()}, &Made::items));
        }
    }
    QVERIFY(refused > 200);
    QVERIFY(pruned > 10);
    for (const char* name :
         {"project.undo", "project.redo", "project.batch", "arrange.group", "arrange.ungroup",
          "layer.merge", "layer.remove", "sheet.remove", "sheet.duplicate"})
        QVERIFY2(used[name] > 0, name);
    qInfo("%d accepted, %d refused, %d times the selection lost objects", accepted, refused,
          pruned);
}

HOBEL_TEST_MAIN(ReviewPreconditions)
#include "review_preconditions.moc"
