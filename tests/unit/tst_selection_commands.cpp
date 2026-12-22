// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

// docs/protocol.md, "GUI selection".

using namespace hobel;
using namespace hobel::doc;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

QJsonObject json(const char* text) {
    return QJsonDocument::fromJson(QByteArray(text)).object();
}

const Registry& commands() {
    static const Registry registry = [] {
        Registry r;
        for (const auto add : {addStructureCommands, addDrawCommands, addQueryCommands,
                               addSelectionCommands, addArrangeCommands})
            if (!add(r))
                qFatal("A command group was refused.");
        return r;
    }();
    return registry;
}

// v10 and v9 in drawing order, then the group v2 with v1 in it. v3 is on the second sheet.
Project sample() {
    Project p;
    p.name = str("Job");
    p.defaultSize = {600, 400};
    p.sheets = {
        sheet(str("s1"), str("Front"),
              {layer(str("l1"), str("Cut"),
                     {square(str("v10"), 0, 0), square(str("v9"), 10, 0),
                      group(str("v2"), {square(str("v1"), 20, 0)})})}),
        sheet(str("s2"), str("Back"), {layer(str("l2"), str("Mark"), {square(str("v3"), 0, 0)})})};
    p.next = {3, 3, 11};
    return p;
}

} // namespace

class TestSelectionCommands : public QObject {
    Q_OBJECT
private slots:
    void replies_data();
    void replies();
    void withoutGui();
    void pages();
    void leavesTheProjectAlone();
    void onlyReadsMaySelect();
};

// Every row starts with v3 selected, at generation 1.
void TestSelectionCommands::replies_data() {
    QTest::addColumn<QString>("name");
    QTest::addColumn<QJsonObject>("args");
    QTest::addColumn<QString>("expected"); // the value, or a code and its argument
    QTest::addColumn<int>("generation");
    const auto row = [](const char* title, const char* name, const char* args, const char* expected,
                        int generation) {
        QTest::newRow(title) << str(name) << json(args) << str(expected) << generation;
    };
    row("get", "selection.get", "{}", R"({"generation":1,"total":1,"offset":0,"ids":["v3"]})", 1);
    row("set", "selection.set", R"({"ids":["v9","v10","v2"]})",
        R"({"generation":2,"total":3,"offset":0,"ids":["v10","v2","v9"],
            "ignored":{"total":0,"ids":[]}})",
        2);
    row("clear", "selection.set", R"({"ids":[]})",
        R"({"generation":2,"total":0,"offset":0,"ids":[],"ignored":{"total":0,"ids":[]}})", 2);
    row("the same again", "selection.set", R"({"ids":["v3"]})",
        R"({"generation":1,"total":1,"offset":0,"ids":["v3"],"ignored":{"total":0,"ids":[]}})", 1);
    row("gone, grouped and no objects", "selection.set",
        R"({"ids":["v99","v1","v9","l1","s1","v98"]})",
        R"({"generation":2,"total":1,"offset":0,"ids":["v9"],
            "ignored":{"total":5,"ids":["l1","s1","v1","v98","v99"]}})",
        2);
    row("only ignored ones", "selection.set", R"({"ids":["v99"]})",
        R"({"generation":2,"total":0,"offset":0,"ids":[],"ignored":{"total":1,"ids":["v99"]}})", 2);
    row("select", "selection.set", R"({"select":"layer=Cut"})",
        R"({"generation":2,"total":3,"offset":0,"ids":["v10","v2","v9"]})", 2);
    row("select nothing", "selection.set", R"({"select":"layer=Cut size>100"})",
        R"({"generation":2,"total":0,"offset":0,"ids":[]})", 2);
    row("select what is selected", "selection.set", R"({"select":"selected"})",
        R"({"generation":1,"total":1,"offset":0,"ids":["v3"]})", 1);

    row("both", "selection.set", R"({"ids":["v9"],"select":"v9"})", "invalid_params select", 1);
    row("neither", "selection.set", "{}", "missing_argument ids", 1);
    row("twice", "selection.set", R"({"ids":["v9","v10","v9"]})", "invalid_params ids", 1);
    row("an unknown one twice", "selection.set", R"({"ids":["v99","v99"]})", "invalid_params ids",
        1);
    row("malformed", "selection.set", R"({"ids":["v9","v09"]})", "invalid_format ids", 1);
    row("not text", "selection.set", R"({"ids":["v9",9]})", "wrong_type ids", 1);
    row("unknown in select", "selection.set", R"({"select":"v9 v99"})", "not_found select", 1);
    row("grouped in select", "selection.set", R"({"select":"v1"})", "not_top_level select", 1);
    row("no revision", "selection.set", R"({"ids":["v9"],"if_revision":0})",
        "unknown_argument if_revision", 1);
    row("no dry run", "selection.set", R"({"ids":["v9"],"dry_run":true})",
        "unknown_argument dry_run", 1);
}

void TestSelectionCommands::replies() {
    QFETCH(QString, name);
    QFETCH(QJsonObject, args);
    QFETCH(QString, expected);
    QFETCH(int, generation);
    Session session(commands(), sample());
    session.setSelection(std::vector<Id>{});
    QVERIFY(session.run(str("selection.set"), json(R"({"ids":["v3"]})"), Author::Gui));
    const auto result = session.run(name, args, Author::Mcp);
    if (expected.startsWith(u'{')) {
        QVERIFY2(result, result ? "" : qPrintable(result.error().message));
        QCOMPARE(result.value().value, QJsonDocument::fromJson(expected.toUtf8()).object());
    } else {
        QVERIFY(!result);
        QCOMPARE(result.error().code + u' ' + result.error().argument, expected);
        QCOMPARE(session.selection(), std::optional(std::vector<Id>{str("v3")}));
    }
    QCOMPARE(session.selectionGeneration(), generation);
}

void TestSelectionCommands::withoutGui() {
    Session session(commands(), sample());
    for (const auto& [name, args] :
         {std::pair("selection.get", "{}"), std::pair("selection.set", R"({"ids":["v9"]})"),
          std::pair("selection.set", R"({"select":"v9"})")}) {
        const auto result = session.run(str(name), json(args), Author::Cli);
        QVERIFY(!result);
        QCOMPARE(result.error().code, str("no_gui"));
    }
    QVERIFY(!session.selection());
    // A window that closes takes its selection along.
    session.setSelection(std::vector<Id>{});
    QVERIFY(session.run(str("selection.set"), json(R"({"ids":["v9"]})"), Author::Gui));
    session.setSelection(std::nullopt);
    QCOMPARE(session.run(str("selection.get"), {}, Author::Cli).error().code, str("no_gui"));
    session.setSelection(std::vector<Id>{});
    QCOMPARE(session.run(str("selection.get"), {}, Author::Cli).value().value,
             json(R"({"generation":0,"total":0,"offset":0,"ids":[]})"));
}

void TestSelectionCommands::pages() {
    Project p = hobel::test::emptyProject();
    std::vector<ObjectPtr> objects;
    QStringList sorted;
    for (int i = 1; i <= 2500; ++i) {
        objects.push_back(square(str("v%1").arg(i), i, 0));
        sorted << objects.back()->id;
    }
    sorted.sort();
    p.sheets = {sheet(str("s1"), str("S"), {layer(str("l1"), str("L"), std::move(objects))})};
    p.next.object = 2501;
    Session session(commands(), std::move(p));
    session.setSelection(std::vector<Id>{});
    const auto set = session.run(str("selection.set"), json(R"({"select":"all"})"), Author::Gui);
    QVERIFY(set);
    QCOMPARE(set.value().value, session.run(str("selection.get"), {}, Author::Gui).value().value);

    QStringList read;
    int count = 0;
    while (read.size() < 2500) {
        const auto page =
            session.run(str("selection.get"),
                        {{str("offset"), read.size()}, {str("generation"), 1}}, Author::Mcp);
        QVERIFY(page);
        QCOMPARE(page.value().value[str("total")], QJsonValue(2500));
        QCOMPARE(page.value().value[str("offset")], QJsonValue(read.size()));
        const QJsonArray ids = page.value().value[str("ids")].toArray();
        QVERIFY(!ids.isEmpty() && ids.size() <= 1024);
        for (const QJsonValue& id : ids)
            read << id.toString();
        ++count;
    }
    QCOMPARE(count, 3);
    QCOMPARE(read, sorted);

    const auto ask = [&](const char* args) {
        const auto page = session.run(str("selection.get"), json(args), Author::Mcp);
        return page ? page.value().value[str("ids")].toArray().size() : -1;
    };
    QCOMPARE(ask(R"({"limit":7})"), 7);
    QCOMPARE(ask(R"({"offset":2499,"limit":7})"), 1);
    QCOMPARE(ask(R"({"offset":2500})"), 0);
    QCOMPARE(ask(R"({"offset":2501})"), -1);
    QCOMPARE(ask(R"({"limit":0})"), -1);
    QCOMPARE(ask(R"({"limit":1025})"), -1);

    // One object fewer, and the rest of the pages would not fit the first.
    QVERIFY(session.run(str("arrange.delete"), json(R"({"objects":"v7"})"), Author::Cli));
    const auto stale =
        session.run(str("selection.get"), json(R"({"offset":1024,"generation":1})"), Author::Mcp);
    QVERIFY(!stale);
    QCOMPARE(stale.error().code, str("selection_changed"));
    QCOMPARE(session.run(str("selection.get"), json(R"({"generation":2})"), Author::Mcp)
                 .value()
                 .value[str("total")],
             QJsonValue(2499));
}

void TestSelectionCommands::leavesTheProjectAlone() {
    Session session(commands(), sample(), 5);
    session.setSelection(std::vector<Id>{});
    QVERIFY(session.run(str("layer.rename"), json(R"({"id":"l1","name":"A"})"), Author::Cli));
    QVERIFY(session.run(str("project.undo"), {}, Author::Cli));
    const auto set = session.run(str("selection.set"), json(R"({"ids":["v9"]})"), Author::Gui);
    QVERIFY(set);
    QCOMPARE(session.revision(), 7);
    QVERIFY(!session.lastCommit());
    QVERIFY(session.canRedo());
    // Other commands use it at once.
    QVERIFY(session.run(str("arrange.delete"), json(R"({"objects":"selected"})"), Author::Mcp));
    QVERIFY(!findObject(session.project(), str("v9")));
    QCOMPARE(session.selection(), std::optional(std::vector<Id>{}));
    for (const char* name : {"selection.set", "selection.get"}) {
        const auto step = session.run(
            str("project.batch"),
            {{str("steps"),
              QJsonArray{QJsonObject{{str("name"), str(name)}, {str("args"), QJsonObject{}}}}}},
            Author::Cli);
        QVERIFY(!step);
        QCOMPARE(step.error().step, std::optional(0));
    }
}

// A command that changes the project and the selection could not be refused as a whole.
void TestSelectionCommands::onlyReadsMaySelect() {
    Registry registry;
    Command both;
    both.name = str("test.both");
    both.summary = str("Changes both.");
    both.effect = Command::Effect::Modifies;
    both.run = [](CommandContext& context, const Arguments&) -> Result<QJsonObject> {
        context.project().name = str("Other");
        if (const auto done = context.select({str("v9")}); !done)
            return done.error();
        return QJsonObject{};
    };
    QVERIFY(registry.add(std::move(both)));
    Session session(registry, sample());
    session.setSelection(std::vector<Id>{});
    const auto result = session.run(str("test.both"), {}, Author::Cli);
    QVERIFY(!result);
    QCOMPARE(result.error().code, str("internal_error"));
    QCOMPARE(session.revision(), 0);
    QCOMPARE(session.project().name, str("Job"));
    QCOMPARE(session.selection(), std::optional(std::vector<Id>{}));
}

HOBEL_TEST_MAIN(TestSelectionCommands)
#include "tst_selection_commands.moc"
