// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/selector.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <random>

// References from a batch step to the ids of an earlier one (docs/protocol.md).

using namespace hobel;
using namespace hobel::doc;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) {
    return QString::fromUtf8(text);
}

QJsonObject step(const char* name, QJsonObject args = {}) {
    return {{str("name"), str(name)}, {str("args"), args}};
}

QJsonObject circle(const QString& on, double x = 10) {
    return step("draw.circle",
                {{str("on"), on}, {str("centre"), QJsonArray{x, 10}}, {str("radius"), 2}});
}

QJsonObject find(const char* objects) {
    return step("query.find", {{str("objects"), str(objects)}});
}

// Gives back the ids it got, to see what a list of them became.
Command echo() {
    Command command;
    command.name = str("test.echo");
    command.summary = str("Give back what came in.");
    command.arguments = {Field::of(ValueType::Id, "ids", "Ids.").many(1, 4),
                         Field::of(ValueType::Id, "pair", "Two ids or more.").many(2, 4),
                         Field::of(ValueType::Id, "one", "An id."), Field::text("text", "Text."),
                         Field::of(ValueType::Selector, "selectors", "Selectors.").many()};
    command.results = command.arguments;
    command.run = [](CommandContext&, const Arguments& a) -> Result<QJsonObject> {
        return a.json();
    };
    return command;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto& added :
             {addStructureCommands(made), addDrawCommands(made), addQueryCommands(made),
              addTransformCommands(made), addArrangeCommands(made), made.add(echo())})
            if (!added)
                qFatal("%s", qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1 "Front": l1 "Cut" (v1, and the group v2 of v3 and v4), l2 "Marks" empty.
// s2 "l1": l3 "s1" (v5), l4 "$cheap" (v6). The names are meant to confuse.
Project sample() {
    Project p;
    p.name = str("Sample");
    p.defaultSize = {300.0, 200.0};
    p.next = {3, 5, 7};
    p.sheets.push_back(
        sheet(str("s1"), str("Front"),
              {layer(str("l1"), str("Cut"),
                     {square(str("v1"), 0, 0),
                      group(str("v2"), {square(str("v3"), 5, 5), square(str("v4"), 7, 5)})}),
               layer(str("l2"), str("Marks"))}));
    p.sheets.push_back(sheet(str("s2"), str("l1"),
                             {layer(str("l3"), str("s1"), {square(str("v5"), 1, 1)}),
                              layer(str("l4"), str("$cheap"), {square(str("v6"), 1, 1)})}));
    return p;
}

Result<Reply> batch(Session& session, const QJsonArray& steps, bool dry = false) {
    return session.run(str("project.batch"), {{str("steps"), steps}, {str("dry_run"), dry}},
                       Author::Mcp);
}

QJsonObject resultOf(const Result<Reply>& reply, qsizetype step) {
    return reply.value().value.value(str("results")).toArray()[step].toObject();
}

QString idsIn(const QJsonObject& result, const char* field = "ids") {
    QStringList ids;
    for (const QJsonValue& id : result.value(str(field)).toArray())
        ids << id.toString();
    return ids.join(u' ');
}

} // namespace

#define ACCEPT(reply) QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message))

class TestReferences : public QObject {
    Q_OBJECT

private slots:
    // The example in docs/protocol.md, word for word.
    void protocolExample() {
        const QByteArray text =
            R"([{"name":"layer.add","args":{"sheet":"s1","name":"Holes"}},)"
            R"({"name":"draw.circle","args":{"on":"$0.id","centre":[20,20],"radius":3}},)"
            R"({"name":"transform.array","args":{"objects":"$1.id","kind":"grid","columns":4,)"
            R"("rows":1,"spacing":[10,10]}},)"
            R"({"name":"arrange.group","args":{"objects":"$1.id $2.ids"}}])";
        const QJsonArray steps = QJsonDocument::fromJson(text).array();
        QCOMPARE(steps.size(), 4);
        Session session(registry(), sample());
        const Project before = session.project();
        const auto dry = batch(session, steps, true);
        ACCEPT(dry);
        QVERIFY(sameContent(session.project(), before));
        QCOMPARE(session.revision(), 0);

        const auto done = batch(session, steps);
        ACCEPT(done);
        // The dry run reported the ids the real run then gave.
        QCOMPARE(dry.value().value, done.value().value);
        QCOMPARE(resultOf(done, 0).value(str("id")), QJsonValue(str("l5")));
        QCOMPARE(idsIn(resultOf(done, 2)), str("v8 v9 v10"));
        const auto made = findLayer(session.project(), str("l5"));
        QVERIFY(made);
        QCOMPARE(made->layer->objects.size(), std::size_t{1});
        QCOMPARE(made->layer->objects[0]->id, str("v11"));
        QCOMPARE(std::get<Group>(made->layer->objects[0]->content).children.size(), std::size_t{4});
        QCOMPARE(session.history().steps.size(), std::size_t{1});
        QVERIFY(session.run(str("project.undo"), {}, Author::Mcp));
        QVERIFY(!findLayer(session.project(), str("l5")));
    }

    void whatTheyStandFor_data() {
        QTest::addColumn<QJsonArray>("before");
        QTest::addColumn<QString>("selector");
        QTest::addColumn<QString>("found");
        const auto row = [](const char* selector, const char* found, QJsonArray before) {
            QTest::newRow(selector) << before << str(selector) << str(found);
        };
        const QJsonArray all{find("all")};
        row("$0.ids", "v1 v2 v5 v6", all);
        row("$0.ids.0", "v1", all);
        row("$0.ids.3", "v6", all);
        row("  $0.ids.1\t v5 $0.ids.1", "v2 v5", all);
        row("$0.ids sheet=s2", "v5 v6", all);
        row("$1.ids $0.ids.0", "v1 v5", {find("v1"), find("v5")});
        row("$0.ids $0.ids closed $1.ids $1.ids.0 $0.ids", "v1 v5", {find("v1"), find("v5")});
        // An id, even where a sheet or layer has that name.
        const QJsonArray copied{step("sheet.duplicate", {{str("id"), str("s1")}})};
        row("sheet=$0.id", "v7 v8", copied);
        row("layer=$0.layers.0 kind=group", "v8", copied);
        row("layer=$0.layers.0 layer=l3", "v7 v8 v5", copied);
        // Quoted, it is a name.
        row("layer=\"$cheap\"", "v6", all);
    }
    void whatTheyStandFor() {
        QFETCH(QJsonArray, before);
        QFETCH(QString, selector);
        QFETCH(QString, found);
        for (const bool dry : {true, false}) {
            Session session(registry(), sample());
            before.append(step("query.find", {{str("objects"), selector}}));
            const auto reply = batch(session, before, dry);
            ACCEPT(reply);
            QCOMPARE(idsIn(resultOf(reply, before.size() - 1)), found);
            before.removeLast();
        }
    }

    // A list of ids takes a whole list in the place of one item. Nothing else is searched.
    void listsAndOtherTypes() {
        Session session(registry(), sample());
        const auto reply = batch(
            session,
            {find("v1 v5"),
             step("test.echo", {{str("ids"), QJsonArray{str("v9"), str("$0.ids"), str("$0.ids.0")}},
                                {str("one"), str("$0.ids.1")},
                                {str("text"), str("$0.ids")},
                                {str("selectors"), QJsonArray{str("$0.ids closed"), str("all"),
                                                              str("layer=\"$0.ids\"")}}}),
             // Through a step that passes on what it got.
             find("$1.ids.1 $1.one")});
        ACCEPT(reply);
        const QJsonObject echoed = resultOf(reply, 1);
        QCOMPARE(idsIn(echoed), str("v9 v1 v5 v1"));
        QCOMPARE(echoed.value(str("one")).toString(), str("v5"));
        QCOMPARE(echoed.value(str("text")).toString(), str("$0.ids"));
        QCOMPARE(echoed.value(str("selectors")).toArray(),
                 (QJsonArray{str("v1 v5 closed"), str("all"), str("layer=\"$0.ids\"")}));
        QCOMPARE(idsIn(resultOf(reply, 2)), str("v1 v5"));
    }

    // The length of a list is checked with the ids in place.
    void listLengths() {
        Session session(registry(), sample());
        const auto take = [](QJsonArray ids) { return step("test.echo", {{str("ids"), ids}}); };
        const QJsonValue all = str("$0.ids");
        QVERIFY(batch(session, {find("all"), take({all})}));
        const auto many = batch(session, {find("all"), take({all, str("v1")})});
        QVERIFY(!many);
        QCOMPARE(many.error().code, str("out_of_range"));
        QCOMPARE(many.error().step, std::optional<int>(1));
        QCOMPARE(many.error().argument, str("ids"));
        const QJsonValue one = str("$0.ids.0");
        QVERIFY(!batch(session, {find("all"), take({one, one, one, one, one})}));
        // One item as it is written, enough of them in the run or not.
        const auto pair = [](const QJsonValue& id) {
            return step("test.echo", {{str("pair"), QJsonArray{id}}});
        };
        QVERIFY(batch(session, {find("all"), pair(all)}));
        const auto few = batch(session, {find("all"), pair(one)});
        QVERIFY(!few);
        QCOMPARE(few.error().code, str("out_of_range"));
        QCOMPARE(few.error().argument, str("pair"));
        const auto written = batch(session, {pair(str("v1"))});
        QVERIFY(!written);
        QCOMPARE(written.error().code, str("out_of_range"));
    }

    void refused_data() {
        QTest::addColumn<QJsonObject>("bad");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("argument");
        const auto row = [](const char* tag, const char* code, const char* argument,
                            const QJsonObject& bad) {
            QTest::newRow(tag) << bad << str(code) << str(argument);
        };
        const auto on = [](const char* reference) { return circle(str(reference)); };
        // Badly written. Steps 0 to 2 are layer.add, query.find of nothing and of v1 v5.
        for (const char* text : {"$",          "$0",         "$0.",       "$.id",       "$x.id",
                                 "$-0.id",     "$+0.id",     "$00.id",    "$ 0.id",     "$0.5.id",
                                 "$0.id.",     "$2.ids.x",   "$2.ids.-1", "$2.ids.+1",  "$2.ids.01",
                                 "$2.ids.0.0", "$2.ids.1e0", "$$0.id",    "$\u0660.id", "$2..0"}) {
            row(qPrintable(str("id ") + str(text)), "invalid_reference", "on", on(text));
            if (!str(text).contains(u' ')) {
                row(qPrintable(str("term ") + str(text)), "invalid_reference", "objects",
                    find(text));
                row(qPrintable(str("layer=") + str(text)), "invalid_reference", "objects",
                    find(qPrintable(str("closed layer=") + str(text))));
            }
        }
        // Not an earlier step.
        row("itself", "invalid_reference", "on", on("$3.id"));
        row("a later step", "invalid_reference", "on", on("$4.id"));
        row("no such step", "invalid_reference", "on", on("$99999999999999999999.id"));
        // Not a field with ids that the command declares.
        row("unknown field", "invalid_reference", "on", on("$0.ids"));
        row("other type", "invalid_reference", "on", on("$2.total"));
        row("argument", "invalid_reference", "on", on("$0.sheet"));
        for (const char* common : {"$0.created", "$0.created.0", "$0.changed", "$0.deleted"})
            row(common, "invalid_reference", "objects", find(common));
        // A list for one id, and an index on one id.
        row("list for an id", "invalid_reference", "on", on("$2.ids"));
        row("list for a sheet", "invalid_reference", "objects", find("sheet=$2.ids"));
        row("list for a layer", "invalid_reference", "objects", find("v1 layer=$2.ids"));
        row("index on an id", "invalid_reference", "on", on("$0.id.0"));
        // Found out in the run.
        row("empty list", "empty_reference", "objects", find("$1.ids"));
        row("empty list with others", "empty_reference", "objects", find("v1 $1.ids"));
        row("index in an empty list", "empty_reference", "on", on("$1.ids.0"));
        row("index past the end", "empty_reference", "objects", find("$2.ids.2"));
        row("index far too large", "empty_reference", "objects",
            find("$2.ids.99999999999999999999"));
        row("absent field", "empty_reference", "objects", find("$3.one"));
        // The command's own refusals, for an id of the wrong kind.
        row("object to draw on", "not_found", "on", on("$2.ids.0"));
        row("layer as an object", "invalid_format", "objects", find("$0.id"));
        // Written into the selector these would be names.
        row("layer for a sheet", "not_found", "objects", find("sheet=$0.id"));
        row("object for a layer", "not_found", "objects", find("layer=$2.ids.0"));
        // Where a selector takes no reference.
        row("kind", "invalid_format", "objects", find("kind=$0.id"));
        row("width", "invalid_format", "objects", find("width<$0.id"));
        row("sheet<", "invalid_format", "objects", find("sheet<$0.id"));
    }
    void refused() {
        QFETCH(QJsonObject, bad);
        QFETCH(QString, code);
        QFETCH(QString, argument);
        const bool absent = QString::fromLatin1(QTest::currentDataTag()) == u"absent field";
        QJsonArray steps{step("layer.add", {{str("sheet"), str("s1")}}), find("layer=l2"),
                         find("v1 v5")};
        if (absent)
            steps.append(step("test.echo"));
        steps.append(bad);
        for (const bool dry : {true, false}) {
            Session session(registry(), sample());
            const ProjectPtr before = session.version();
            const auto reply = batch(session, steps, dry);
            QVERIFY(!reply);
            QCOMPARE(reply.error().code, code);
            QCOMPARE(reply.error().step, std::optional<int>(absent ? 4 : 3));
            QCOMPARE(reply.error().argument, argument);
            QCOMPARE(session.version(), before);
            QCOMPARE(session.revision(), 0);
        }
        // What the steps do not decide is refused before any of them runs: by the check
        // that comes first, which has no project.
        const Command& command = *registry().find(str("project.batch"));
        const auto checked = registry().check(command, {{str("steps"), steps}});
        QCOMPARE(!checked, code == u"invalid_reference");
        if (!checked)
            QCOMPARE(checked.error().step, std::optional<int>(3));
    }

    // The id of one kind can be the name of another. A reference never means that name.
    void idsThatAreNames() {
        Project named = sample();
        auto sheet = std::make_shared<Sheet>(*named.sheets[0]);
        sheet->name = str("l3");
        auto first = std::make_shared<Layer>(*sheet->layers[0]);
        first->name = str("v5");
        sheet->layers[0] = first;
        named.sheets[0] = sheet;
        Session session(registry(), named);
        for (const auto& [term, id] : {std::pair{"sheet=", "l3"}, std::pair{"layer=", "v5"}}) {
            QVERIFY(batch(session, {find(qPrintable(str(term) + str(id)))}));
            const auto reply = batch(session, {step("test.echo", {{str("one"), str(id)}}),
                                               find(qPrintable(str(term) + str("$0.one")))});
            QVERIFY2(!reply, term);
            QCOMPARE(reply.error().code, str("not_found"));
            QCOMPARE(reply.error().step, std::optional<int>(1));
        }
    }

    // Seen before a step that would be refused in the run.
    void refusedBeforeAnyStep() {
        Session session(registry(), sample());
        const auto reply = batch(session, {find("v99"), circle(str("$0.id"))});
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, str("invalid_reference"));
        QCOMPARE(reply.error().step, std::optional<int>(1));
    }

    void outsideABatch() {
        Session session(registry(), sample());
        for (const char* selector :
             {"$0.id", "$0.ids.1", "layer=$0.id", "layer=$cheap", "sheet=$", "v1 $x"}) {
            const auto reply =
                session.run(str("query.find"), {{str("objects"), str(selector)}}, Author::Cli);
            QVERIFY2(!reply, selector);
            QCOMPARE(reply.error().code, str("invalid_format"));
            QCOMPARE(reply.error().argument, str("objects"));
        }
        const auto on = session.run(str("layer.add"), {{str("sheet"), str("$0.id")}}, Author::Cli);
        QVERIFY(!on);
        QCOMPARE(on.error().code, str("invalid_format"));
        // The controls belong to the whole batch, so there is no step they could mean.
        const auto controls = session.run(str("project.batch"),
                                          {{str("steps"), QJsonArray{find("all")}},
                                           {str("unchanged_since"), 0},
                                           {str("unchanged_ids"), QJsonArray{str("$0.ids")}}},
                                          Author::Cli);
        QVERIFY(!controls);
        QCOMPARE(controls.error().code, str("invalid_format"));
    }

    // Names that start with $ are written in quotes, so that they stay names.
    void namesWithDollar() {
        for (const char* name : {"$cheap", "$0.id", "$", "$ 5 oak", "5$"}) {
            Selector selector;
            selector.sheets.push_back({str(name)});
            selector.layers.push_back({str(name)});
            const QString text = selectorText(selector);
            const auto parsed = parseSelector(text);
            ACCEPT(parsed);
            QCOMPARE(parsed.value(), selector);
            QCOMPARE(selectorReferences(text).value().size(), std::size_t{0});
        }
    }

    // A page of a list is what the reply shows; the reference means all of it.
    void completeLists() {
        Project p = sample();
        std::vector<ObjectPtr> squares;
        std::vector<ObjectPtr> children;
        for (int i = 0; i < 3000; ++i) {
            squares.push_back(square(test::nextId(p, IdKind::Object), i, 0));
            children.push_back(square(test::nextId(p, IdKind::Object), i, 5));
        }
        const Id big = test::nextId(p, IdKind::Object);
        squares.push_back(group(big, std::move(children)));
        auto s = std::make_shared<Sheet>(*p.sheets[0]);
        auto l = std::make_shared<Layer>(*s->layers[1]);
        l->objects = std::move(squares);
        s->layers[1] = l;
        p.sheets[0] = s;
        Session session(registry(), p);

        const auto page = [](const char* name, const char* argument, const QString& value) {
            return step(name, {{str(argument), value}, {str("offset"), 5}, {str("limit"), 2}});
        };
        const auto count = [](const Result<Reply>& reply, qsizetype at) {
            return resultOf(reply, at).value(str("total")).toInt();
        };
        const auto all = batch(session, {page("query.find", "objects", str("layer=l2")),
                                         find("$0.ids"), find("$0.ids.0 $0.ids.2999")});
        ACCEPT(all);
        QCOMPARE(resultOf(all, 0).value(str("ids")).toArray().size(), 2);
        QCOMPARE(count(all, 1), 3001);
        QCOMPARE(idsIn(resultOf(all, 2)), str("v7 v6005"));

        // The children of a group, in the same batch that ungroups it.
        const auto inside = batch(
            session, {page("query.children", "object", big),
                      step("arrange.ungroup", {{str("objects"), big}}),
                      step("arrange.delete", {{str("objects"), str("$0.ids")}}), find("layer=l2")});
        ACCEPT(inside);
        QCOMPARE(resultOf(inside, 0).value(str("ids")).toArray().size(), 2);
        QCOMPARE(resultOf(inside, 2).value(str("removed")).toInt(), 3000);
        QCOMPARE(count(inside, 3), 3000);
    }

    // An item an earlier step made and another removed is gone for the third.
    void deletedInBetween() {
        Session session(registry(), sample());
        const auto reply = batch(session, {circle(str("l2")),
                                           step("arrange.delete", {{str("objects"), str("$0.id")}}),
                                           find("$0.id")});
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, str("not_found"));
        QCOMPARE(reply.error().step, std::optional<int>(2));
    }

    // Random batches do the same as with the ids written out by hand.
    void sameAsWrittenOut() {
        std::mt19937 random(24);
        const auto below = [&](qsizetype n) { return qsizetype(random() % std::uint32_t(n)); };
        int referred = 0;
        for (int round = 0; round < 300; ++round) {
            QJsonArray steps;
            QStringList objects; // references to objects that are there and on layer l2
            for (qsizetype i = 0; i < 12; ++i) {
                const QString dollar = u'$' + QString::number(i);
                const qsizetype kind = objects.isEmpty() ? 0 : below(4);
                QStringList some;
                for (qsizetype n = 1 + below(3); n > 0 && !objects.isEmpty(); --n)
                    some << objects[below(objects.size())];
                const QJsonObject chosen{{str("objects"), some.join(u' ')}};
                if (kind == 0) {
                    steps.append(circle(str("l2"), double(below(100))));
                    objects << dollar + str(".id");
                } else if (kind == 1) {
                    steps.append(step("arrange.copy", chosen));
                    objects << dollar + str(".ids") << dollar + str(".ids.0");
                } else if (kind == 2) {
                    steps.append(step("query.find",
                                      {{str("objects"), some.join(u' ')}, {str("limit"), 1024}}));
                    objects << dollar + str(".ids");
                } else {
                    QJsonObject move = chosen;
                    move.insert(str("by"), QJsonArray{double(below(9)), 1});
                    steps.append(step("transform.move", move));
                }
            }
            Session session(registry(), sample());
            const auto reply = batch(session, steps);
            ACCEPT(reply);

            QJsonArray literal;
            for (const QJsonValue& value : std::as_const(steps)) {
                QJsonObject call = value.toObject();
                QJsonObject args = call.value(str("args")).toObject();
                if (args.contains(str("objects"))) {
                    QStringList terms;
                    for (const QString& term : args.value(str("objects")).toString().split(u' ')) {
                        const QStringList parts = term.mid(1).split(u'.');
                        const QJsonValue ids = resultOf(reply, parts[0].toInt()).value(parts[1]);
                        ++referred;
                        if (ids.isString())
                            terms << ids.toString();
                        else if (parts.size() == 3)
                            terms << ids.toArray()[parts[2].toInt()].toString();
                        else
                            for (const QJsonValue& id : ids.toArray())
                                terms << id.toString();
                    }
                    args.insert(str("objects"), terms.join(u' '));
                    call.insert(str("args"), args);
                }
                literal.append(call);
            }
            Session other(registry(), sample());
            const auto same = batch(other, literal);
            ACCEPT(same);
            QCOMPARE(same.value().value, reply.value().value);
            QVERIFY(sameContent(other.project(), session.project()));
        }
        QVERIFY(referred > 1000);
    }
};

HOBEL_TEST_MAIN(TestReferences)
#include "tst_references.moc"
