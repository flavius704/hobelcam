// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-24, from docs/protocol.md, "References between batch steps".
#include "doc/commands.h"
#include "doc/references.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QHash>
#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <ctime>
#include <random>

using namespace hobel;
using namespace hobel::doc;
using namespace Qt::StringLiterals;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto& added :
             {addStructureCommands(made), addDrawCommands(made), addQueryCommands(made),
              addTransformCommands(made), addArrangeCommands(made)})
            if (!added)
                qFatal("%s", qPrintable(added.error().message));
        return made;
    }();
    return r;
}

QJsonObject step(const QString& name, const QJsonObject& args = {}) {
    return {{u"name"_s, name}, {u"args"_s, args}};
}

QJsonObject on(const QString& name, const QString& objects) {
    return step(name, {{u"objects"_s, objects}});
}

QJsonObject circle(const QString& place) {
    return step(u"draw.circle"_s,
                {{u"on"_s, place}, {u"centre"_s, QJsonArray{10, 10}}, {u"radius"_s, 2}});
}

// s1: l1 with `count` squares v1, v2, ... and l2 empty.
Project squares(int count) {
    Project p;
    p.name = u"Sample"_s;
    p.defaultSize = {300.0, 200.0};
    p.next = {2, 3, 1};
    std::vector<ObjectPtr> objects;
    for (int i = 0; i < count; ++i)
        objects.push_back(square(test::nextId(p, IdKind::Object), i, 0));
    p.sheets.push_back(
        sheet(u"s1"_s, u"Front"_s,
              {layer(u"l1"_s, u"Cut"_s, std::move(objects)), layer(u"l2"_s, u"Marks"_s)}));
    return p;
}

Result<Reply> batch(Session& session, const QJsonArray& steps, bool dry = false) {
    return session.run(u"project.batch"_s, {{u"steps"_s, steps}, {u"dry_run"_s, dry}}, Author::Mcp);
}

QJsonObject resultOf(const Result<Reply>& reply, qsizetype at) {
    return reply.value().value.value(u"results"_s).toArray()[at].toObject();
}

} // namespace

#define ACCEPT(reply) QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message))

class ReviewReferences : public QObject {
    Q_OBJECT

private slots:
    // "It always means the complete list, even where a reply shows only a part." A new
    // command with pages of ids that may be a step must be added here, with a case.
    void everyPagedListIsComplete() {
        QStringList paged;
        for (const Command* command : registry().all()) {
            const auto named = [](const char* name) {
                return [name](const Field& f) { return f.name == QLatin1StringView(name); };
            };
            const bool pages =
                std::any_of(command->arguments.begin(), command->arguments.end(), named("limit"));
            const bool ids =
                std::any_of(command->results.begin(), command->results.end(),
                            [](const Field& f) { return f.list && f.type == ValueType::Id; });
            if (pages && ids && canBeStep(*command))
                paged << command->name;
        }
        paged.sort();
        QCOMPARE(paged, (QStringList{u"query.children"_s, u"query.find"_s}));

        // More than the default page, and through a group made in the batch.
        Session session(registry(), squares(1500));
        const auto reply = batch(
            session, {on(u"query.find"_s, u"all"_s), on(u"arrange.group"_s, u"$0.ids"_s),
                      step(u"query.children"_s, {{u"object"_s, u"$1.id"_s}}),
                      on(u"arrange.ungroup"_s, u"$1.id"_s), on(u"query.measure"_s, u"$2.ids"_s),
                      on(u"query.find"_s, u"$2.ids.1499"_s)});
        ACCEPT(reply);
        QCOMPARE(resultOf(reply, 2).value(u"ids"_s).toArray().size(), 1024);
        QCOMPARE(resultOf(reply, 4).value(u"count"_s).toInt(), 1500);
        QCOMPARE(resultOf(reply, 5).value(u"ids"_s).toArray(), QJsonArray{u"v1500"_s});
    }

    // Every single id a structure command reports, in every kind of place that takes it.
    void reportedByStructureCommands() {
        for (const bool dry : {true, false}) {
            Session session(registry(), squares(2));
            const auto reply =
                batch(session,
                      {step(u"sheet.add"_s, {{u"name"_s, u"New"_s}}), circle(u"$0.id"_s),
                       circle(u"$0.layer"_s), on(u"query.find"_s, u"layer=$0.layer sheet=$0.id"_s),
                       step(u"sheet.duplicate"_s, {{u"id"_s, u"$0.id"_s}}),
                       on(u"query.find"_s, u"sheet=$4.id"_s), circle(u"$4.layers.0"_s),
                       step(u"arrange.copy"_s,
                            {{u"objects"_s, u"$3.ids $5.ids.0"_s}, {u"to"_s, u"$4.layers.0"_s}}),
                       step(u"sheet.remove"_s, {{u"id"_s, u"$0.id"_s}}),
                       on(u"query.find"_s, u"$7.ids $6.id"_s)},
                      dry);
            ACCEPT(reply);
            QCOMPARE(resultOf(reply, 3).value(u"ids"_s).toArray(), (QJsonArray{u"v3"_s, u"v4"_s}));
            QCOMPARE(resultOf(reply, 9).value(u"total"_s).toInt(), 4);
        }
    }

    // A sheet or layer that is gone is not found, also when another has its id for a name.
    void deletedPlaceIsNoName() {
        for (const bool dry : {true, false}) {
            Session session(registry(), squares(2));
            const auto reply =
                batch(session,
                      {step(u"layer.add"_s, {{u"sheet"_s, u"s1"_s}}),
                       step(u"layer.remove"_s, {{u"id"_s, u"$0.id"_s}}),
                       step(u"layer.rename"_s, {{u"id"_s, u"l1"_s}, {u"name"_s, u"l3"_s}}),
                       on(u"query.find"_s, u"layer=$0.id"_s)},
                      dry);
            QVERIFY(!reply);
            QCOMPARE(reply.error().code, u"not_found"_s);
            QCOMPARE(reply.error().step, std::optional<int>(3));
            QCOMPARE(reply.error().argument, u"objects"_s);
        }
    }

    // A failure found in the run takes back what the steps did, the ids included, and
    // a successful one is undone and redone as a whole.
    void failureAndUndo() {
        Session session(registry(), squares(3));
        const ProjectPtr start = session.version();
        for (int i = 0; i < 3; ++i) {
            const auto bad = batch(session, {circle(u"l2"_s), on(u"arrange.copy"_s, u"$0.id"_s),
                                             on(u"arrange.delete"_s, u"$1.ids.1"_s)});
            QVERIFY(!bad);
            QCOMPARE(bad.error().code, u"empty_reference"_s);
            QCOMPARE(bad.error().step, std::optional<int>(2));
            QCOMPARE(session.version(), start);
            QCOMPARE(session.revision(), 0);
        }
        const QJsonArray good{circle(u"l2"_s), on(u"arrange.copy"_s, u"$0.id"_s),
                              on(u"arrange.delete"_s, u"$0.id"_s)};
        const auto dry = batch(session, good, true);
        const auto done = batch(session, good);
        ACCEPT(dry);
        ACCEPT(done);
        QCOMPARE(done.value().value, dry.value().value);
        // v4 came and went within the batch.
        QCOMPARE(done.value().changes.created, std::vector<Id>{u"v5"_s});
        QVERIFY(done.value().changes.deleted.empty());
        const ProjectPtr after = session.version();
        QVERIFY(session.run(u"project.undo"_s, {}, Author::Gui));
        QCOMPARE(session.project().sheets, start->sheets); // the ids stay used
        QVERIFY(session.run(u"project.redo"_s, {}, Author::Gui));
        QCOMPARE(session.project().sheets, after->sheets);
    }

    // Quotes, tails and neighbours of a reference in a selector.
    void selectorText_data() {
        QTest::addColumn<QString>("selector");
        QTest::addColumn<QString>("code"); // empty if accepted
        QTest::newRow("quoted bare term") << u"\"$0.ids\""_s << u"invalid_format"_s;
        QTest::newRow("tail after a quote") << u"layer=\"Cut\"$0.ids"_s << u"invalid_format"_s;
        QTest::newRow("head before") << u"v1$0.ids"_s << u"invalid_format"_s;
        QTest::newRow("quote inside") << u"$0.\"ids\""_s << u"invalid_format"_s;
        QTest::newRow("comparison after") << u"$0.ids<3"_s << u"invalid_reference"_s;
        QTest::newRow("comma") << u"$0.ids,v1"_s << u"invalid_reference"_s;
        QTest::newRow("newline") << u"$0.ids\nv1"_s << u"invalid_reference"_s;
        QTest::newRow("upper case") << u"$0.IDS"_s << u"invalid_reference"_s;
        QTest::newRow("fullwidth digit") << u"$\uFF10.ids"_s << u"invalid_reference"_s;
        QTest::newRow("2^64") << u"$18446744073709551616.ids"_s << u"invalid_reference"_s;
        QTest::newRow("2^32") << u"$4294967296.ids"_s << u"invalid_reference"_s;
        QTest::newRow("index 2^32") << u"$0.ids.4294967296"_s << u"empty_reference"_s;
        QTest::newRow("index 2^64") << u"$0.ids.18446744073709551616"_s << u"empty_reference"_s;
        QTest::newRow("escaped quote before") << u"layer=\"\\\"$0.ids\" $0.ids"_s << u"not_found"_s;
        QTest::newRow("tabs") << u"\t$0.ids\t\t$0.ids.0\t"_s << QString();
        QTest::newRow("after a quoted name") << u"layer=\"Cut\" $0.ids closed"_s << QString();
        QTest::newRow("with all") << u"all $0.ids"_s << u"invalid_format"_s;
    }
    void selectorText() {
        QFETCH(QString, selector);
        QFETCH(QString, code);
        Session session(registry(), squares(3));
        const auto reply =
            batch(session, {on(u"query.find"_s, u"all"_s), on(u"query.find"_s, selector)});
        if (code.isEmpty()) {
            ACCEPT(reply);
            QCOMPARE(resultOf(reply, 1).value(u"total"_s).toInt(), 3);
            return;
        }
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, code);
        QCOMPARE(reply.error().step, std::optional<int>(1));
        QCOMPARE(reply.error().argument, u"objects"_s);
    }

    // The largest batch, each step referring to the one before.
    void longChain() {
        Session session(registry(), squares(1));
        QJsonArray steps{circle(u"l2"_s)};
        for (int i = 1; i < 1024; ++i)
            steps.append(on(u"arrange.copy"_s,
                            u'$' + QString::number(i - 1) + (i == 1 ? u".id"_s : u".ids.0"_s)));
        const auto reply = batch(session, steps);
        ACCEPT(reply);
        QCOMPARE(resultOf(reply, 1023).value(u"ids"_s).toArray(), QJsonArray{u"v1025"_s});
        QCOMPARE(session.history().steps.size(), std::size_t{1});
    }

    // Finding 1: a reference to a long list is the way to use it in the next step, so its
    // time must not grow with the square of the length. Eight times the ids took about a
    // hundred times as long when this was written.
    void timeOfLongLists() {
        const auto seconds = [](int count) {
            double least = 1e9;
            // Three runs, as others use the processor too, but none more once it is slow.
            for (int run = 0; run < 3 && (run == 0 || least < 1.0); ++run) {
                Session session(registry(), squares(count));
                const std::clock_t start = std::clock();
                if (!batch(session,
                           {on(u"query.find"_s, u"all"_s), on(u"query.measure"_s, u"$0.ids"_s)}))
                    return -1.0;
                least = std::min(least, double(std::clock() - start) / CLOCKS_PER_SEC);
            }
            return least;
        };
        const double few = seconds(1000);
        const double many = seconds(8000);
        QVERIFY(few > 0.0 && many > 0.0);
        qInfo("1000 ids: %.4f s, 8000 ids: %.4f s", few, many);
        QVERIFY2(many < 30.0 * few, "the time grows faster than the number of ids");
    }

    // Finding 2: the same list named again adds nothing to a selector, but a short text
    // could make one of any length. Refusing it would do as well.
    void repeatedLists() {
        QJsonArray ids;
        for (int i = 1; i <= 1000; ++i)
            ids.append(u'v' + QString::number(i));
        const Command& find = *registry().find(u"query.find"_s);
        const auto replaced = replaceReferences(find, {{u"objects"_s, u"$0.ids "_s.repeated(200)}},
                                                {QJsonObject{{u"ids"_s, ids}}});
        if (!replaced)
            return;
        const qsizetype length = replaced.value().value(u"objects"_s).toString().size();
        QVERIFY2(length < 10'000, qPrintable(u"%1 characters"_s.arg(length)));
    }

    // Leaving out repeated ids and finding all ids in one pass must not show: the same
    // objects in the same order, or the same refusal that names the first bad id, as when
    // every reference is written out in full. What to expect is worked out here by itself.
    void repeatsChangeNothing() {
        // Ids that do not follow the document order, and groups in groups.
        Project p;
        p.name = u"Sample"_s;
        p.defaultSize = {300.0, 200.0};
        p.next = {3, 4, 14};
        p.sheets.push_back(sheet(u"s1"_s, u"Front"_s,
                                 {layer(u"l1"_s, u"Cut"_s,
                                        {square(u"v8"_s, 0, 0),
                                         group(u"v2"_s, {square(u"v3"_s, 5, 0),
                                                         group(u"v4"_s, {square(u"v5"_s, 9, 0)})}),
                                         square(u"v6"_s, 20, 0)}),
                                  layer(u"l2"_s, u"Marks"_s, {square(u"v1"_s, 0, 0)})}));
        p.sheets.push_back(
            sheet(u"s2"_s, u"Back"_s,
                  {layer(u"l3"_s, u"Cut"_s,
                         {square(u"v7"_s, 0, 0), group(u"v9"_s, {square(u"v10"_s, 3, 0)})})}));
        Session session(registry(), p);
        const QStringList top{u"v8"_s, u"v2"_s, u"v6"_s, u"v1"_s, u"v7"_s, u"v9"_s};
        const QHash<QString, QString> parent{
            {u"v3"_s, u"v2"_s}, {u"v4"_s, u"v2"_s}, {u"v5"_s, u"v4"_s}, {u"v10"_s, u"v9"_s}};
        const QStringList bad{u"v3"_s, u"v4"_s, u"v5"_s, u"v10"_s, u"v11"_s, u"v12"_s, u"v99"_s};
        const Command& find = *registry().find(u"query.find"_s);

        std::mt19937 random(24);
        const auto below = [&](qsizetype n) { return qsizetype(random() % quint32(n)); };
        int accepted = 0;
        int inside = 0;
        int missing = 0;
        for (int round = 0; round < 3000; ++round) {
            const bool sound = below(2) == 0;
            const auto anyId = [&] {
                return sound || below(6) ? top[below(top.size())] : bad[below(bad.size())];
            };
            std::vector<QJsonObject> results;
            for (int i = 0; i < 3; ++i) {
                QJsonArray ids;
                for (qsizetype n = 1 + below(5); n > 0; --n)
                    ids.append(anyId());
                results.push_back({{u"ids"_s, ids}});
            }
            QString text;
            QStringList given;
            for (qsizetype n = 1 + below(8); n > 0; --n) {
                const qsizetype at = below(3);
                const QJsonArray ids = results[std::size_t(at)].value(u"ids"_s).toArray();
                text += below(4) ? u" "_s : u" \t "_s;
                switch (below(3)) {
                case 0: {
                    given << anyId();
                    text += given.last();
                    break;
                }
                case 1: {
                    const qsizetype index = below(ids.size());
                    given << ids[index].toString();
                    text += u"$%1.ids.%2"_s.arg(at).arg(index);
                    break;
                }
                default:
                    for (const QJsonValue& id : ids)
                        given << id.toString();
                    text += u"$%1.ids"_s.arg(at);
                }
            }
            const auto replaced = replaceReferences(find, {{u"objects"_s, text}}, results);
            QVERIFY(replaced);
            const auto reply = session.run(u"query.find"_s, replaced.value(), Author::Mcp);
            const auto full =
                session.run(u"query.find"_s, {{u"objects"_s, given.join(u' ')}}, Author::Mcp);
            const auto wrong = std::find_if(given.begin(), given.end(),
                                            [&](const QString& id) { return !top.contains(id); });
            const QByteArray shown = (text + u" -> " + given.join(u' ')).toUtf8();
            QCOMPARE(bool(reply), bool(full));
            if (wrong == given.end()) {
                QJsonArray expected;
                for (const QString& id : top)
                    if (given.contains(id))
                        expected.append(id);
                QVERIFY2(reply, shown.constData());
                QVERIFY2(reply.value().value.value(u"ids"_s).toArray() == expected,
                         shown.constData());
                QCOMPARE(reply.value().value, full.value().value);
                ++accepted;
                continue;
            }
            QVERIFY2(!reply, shown.constData());
            QCOMPARE(reply.error(), full.error());
            if (parent.contains(*wrong)) {
                QCOMPARE(reply.error().code, u"not_top_level"_s);
                QCOMPARE(reply.error().message, u"The object %1 is inside the group %2."_s.arg(
                                                    *wrong, parent.value(*wrong)));
                ++inside;
            } else {
                QCOMPARE(reply.error().code, u"not_found"_s);
                QCOMPARE(reply.error().message, u"There is no object %1."_s.arg(*wrong));
                ++missing;
            }
            QCOMPARE(reply.error().argument, u"objects"_s);
        }
        QVERIFY(accepted > 300 && inside > 100 && missing > 100);
    }

    // What stands beside repeated references: empty lists stay a refusal wherever they are,
    // and an id left out as an object is not left out behind sheet= and layer=.
    void besideRepeats_data() {
        QTest::addColumn<QString>("selector");
        QTest::addColumn<QString>("expected"); // the text, or the code of the refusal
        const auto row = [](const char* selector, const char* expected) {
            QTest::newRow(selector)
                << QString::fromLatin1(selector) << QString::fromLatin1(expected);
        };
        // $0.ids: v1 v2, $1.ids: none, $2.id: l3, $3.id: s2, $4 without id
        row("$0.ids $0.ids $1.ids", "empty_reference");
        row("$1.ids $0.ids", "empty_reference");
        row("$0.ids $1.ids.0 $0.ids", "empty_reference");
        row("$0.ids $0.ids.2", "empty_reference");
        row("$0.ids.0 $0.ids.0 $4.id", "empty_reference");
        row("layer=$2.id $0.ids layer=$2.id", "layer=l3 v1 v2 layer=l3");
        row("$2.id layer=$2.id", "l3 layer=l3"); // the term l3 is refused when it is read
        row("sheet=$3.id sheet=$3.id $0.ids.1 $0.ids", "sheet=s2 sheet=s2 v2 v1");
        row("$0.ids layer=\"$0.ids\" $0.ids", "v1 v2 layer=\"$0.ids\"");
        row("$0.ids sheet=$2.id", "not_found");
    }
    void besideRepeats() {
        QFETCH(QString, selector);
        QFETCH(QString, expected);
        const std::vector<QJsonObject> results{{{u"ids"_s, QJsonArray{u"v1"_s, u"v2"_s}}},
                                               {{u"ids"_s, QJsonArray{}}},
                                               {{u"id"_s, u"l3"_s}},
                                               {{u"id"_s, u"s2"_s}},
                                               {}};
        const auto replaced = replaceReferences(*registry().find(u"query.find"_s),
                                                {{u"objects"_s, selector}}, results);
        QCOMPARE(replaced ? replaced.value().value(u"objects"_s).toString().simplified()
                          : replaced.error().code,
                 expected);
    }

    // Every place in a very long text costs little, also with ids that lists share.
    void manyRepeats() {
        const Command& find = *registry().find(u"query.find"_s);
        QJsonArray ids;
        for (int i = 1; i <= 1000; ++i)
            ids.append(u'v' + QString::number(i));
        const std::vector<QJsonObject> results(50, QJsonObject{{u"ids"_s, ids}});
        QString text;
        for (std::size_t i = 0; i < results.size(); ++i)
            text += u"$%1.ids "_s.arg(i);
        for (int i = 0; i < 1000; ++i)
            text += u"$7.ids.%1 "_s.arg(i);
        text += u"$0.ids "_s.repeated(100'000);
        const std::clock_t start = std::clock();
        const auto replaced = replaceReferences(find, {{u"objects"_s, text}}, results);
        const double seconds = double(std::clock() - start) / CLOCKS_PER_SEC;
        QVERIFY(replaced);
        qInfo("%.3f s", seconds);
        QCOMPARE(replaced.value().value(u"objects"_s).toString().simplified().count(u' '), 999);
        QVERIFY2(seconds < 20.0, "each repeat looks at the whole list again");
    }
};

HOBEL_TEST_MAIN(ReviewReferences)
#include "review_references.moc"
