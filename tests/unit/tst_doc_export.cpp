// SPDX-License-Identifier: EUPL-1.2
// project.export: which objects go into the file, and under which format. The files themselves
// are in tst_file_writer.cpp; here the writer only notes what it is given.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <optional>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;
using namespace Qt::StringLiterals;

namespace {

struct FakeFile {
    std::vector<ImportNote> notes;
    std::optional<Error> refusal;
    int calls = 0;
    Sheet sheet;
    ExportRequest asked;
};

FakeFile& file() {
    static FakeFile f;
    return f;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        const auto writer = [](const CommandContext&, const Sheet& sheet,
                               const ExportRequest& request) -> Result<std::vector<ImportNote>> {
            ++file().calls;
            file().sheet = sheet;
            file().asked = request;
            if (file().refusal)
                return *file().refusal;
            return file().notes;
        };
        if (!addStructureCommands(made) || !addExportCommand(made, writer))
            qFatal("The commands do not fit together");
        return made;
    }();
    return r;
}

// s1: l1 "Cut" with v1 and the group g1 of v2 and v3, l2 "Hidden" with v4, l3 "Locked" with v5,
// l4 "Empty". s2: l5 "Cut" with v6.
Project sample() {
    Project p;
    p.name = u"Sample"_s;
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 6, 9};
    auto hidden = std::make_shared<Layer>(*layer(u"l2"_s, u"Hidden"_s, {square(u"v4"_s, 40, 0)}));
    hidden->visible = false;
    auto locked = std::make_shared<Layer>(*layer(u"l3"_s, u"Locked"_s, {square(u"v5"_s, 50, 0)}));
    locked->locked = true;
    p.sheets.push_back(
        sheet(u"s1"_s, u"Front"_s,
              {layer(u"l1"_s, u"Cut"_s,
                     {square(u"v1"_s, 0, 0),
                      group(u"v7"_s, {square(u"v2"_s, 10, 0), square(u"v3"_s, 20, 0)})}),
               hidden, locked, layer(u"l4"_s, u"Empty"_s)}));
    p.sheets.push_back(
        sheet(u"s2"_s, u"Back"_s, {layer(u"l5"_s, u"Cut"_s, {square(u"v6"_s, 0, 0)})}));
    return p;
}

Result<Reply> run(Session& session, const QJsonObject& more = {}) {
    QJsonObject args{{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/files/sign.svg"_s}};
    for (auto it = more.begin(); it != more.end(); ++it)
        args.insert(it.key(), it.value());
    return session.run(u"project.export"_s, args, Author::Mcp);
}

// "l1: v1 v7; l2: v4", what the writer was given.
QString given() {
    QStringList all;
    for (const LayerPtr& l : file().sheet.layers) {
        QStringList ids;
        for (const ObjectPtr& object : l->objects)
            ids << object->id;
        all << l->id + u": "_s + ids.join(u' ');
    }
    return all.join(u"; "_s);
}

} // namespace

class TestDocExport : public QObject {
    Q_OBJECT

private slots:
    void init() { file() = {}; }

    void declaration() {
        Registry plain;
        const auto refused = addExportCommand(plain, {});
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, u"internal_error");
        const Command* command = registry().find(u"project.export"_s);
        QVERIFY(command);
        QCOMPARE(command->effect, Command::Effect::Reads);
        // It would write before a later step can fail.
        QVERIFY(!canBeStep(*command));
    }

    void wholeSheet() {
        file().notes = {{u"outlines"_s, u"text"_s, 3, u"Only the outlines."_s}};
        Session session(registry(), sample());
        const Project before = session.project();
        const auto reply = run(session);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        QCOMPARE(file().sheet.id, u"s1");
        QVERIFY(file().sheet.layers == before.sheets[0]->layers);
        QCOMPARE(file().asked.file, u"/files/sign.svg");
        QCOMPARE(file().asked.format, u"svg");
        QVERIFY(!file().asked.mayOverwrite);
        QCOMPARE(reply.value().value,
                 (QJsonObject{
                     {u"file"_s, u"/files/sign.svg"_s},
                     {u"format"_s, u"svg"_s},
                     {u"total"_s, 4},
                     {u"notes"_s, QJsonArray{QJsonObject{{u"code"_s, u"outlines"_s},
                                                         {u"what"_s, u"text"_s},
                                                         {u"count"_s, 3},
                                                         {u"message"_s, u"Only the outlines."_s}}}},
                     {u"notes_total"_s, 1}}));
        QVERIFY(session.project().sheets == before.sheets);
        QCOMPARE(session.revision(), 0);
    }

    void chosen_data() {
        QTest::addColumn<QString>("objects");
        QTest::addColumn<QString>("expected");
        QTest::newRow("one") << u"v1"_s << u"l1: v1"_s;
        QTest::newRow("in the order of the sheet") << u"v5 v7 v1"_s << u"l1: v1 v7; l3: v5"_s;
        QTest::newRow("hidden") << u"layer=Hidden"_s << u"l2: v4"_s;
        QTest::newRow("filter") << u"sheet=s1"_s << u"l1: v1 v7; l2: v4; l3: v5"_s;
    }
    void chosen() {
        QFETCH(const QString, objects);
        QFETCH(const QString, expected);
        Session session(registry(), sample());
        const auto reply = run(session, {{u"objects"_s, objects}});
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        QCOMPARE(given(), expected);
        // All else is that of the sheet.
        const Sheet& whole = *session.project().sheets[0];
        QCOMPARE(file().sheet.id, whole.id);
        QCOMPARE(file().sheet.name, whole.name);
        QVERIFY(file().sheet.size == whole.size);
        for (const LayerPtr& l : file().sheet.layers) {
            const LayerPtr& was = whole.layers[std::size_t(l->id.back().digitValue() - 1)];
            QCOMPARE(l->name, was->name);
            QCOMPARE(l->visible, was->visible);
            QCOMPARE(l->locked, was->locked);
            QCOMPARE(l->colour, was->colour);
        }
    }

    void formats_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("format");
        QTest::addColumn<QString>("expected");
        QTest::newRow("svg") << u"/a.svg"_s << QString() << u"svg"_s;
        QTest::newRow("dxf") << u"/a.dxf"_s << QString() << u"dxf"_s;
        QTest::newRow("capitals") << u"/A.DXF"_s << QString() << u"dxf"_s;
        QTest::newRow("last ending") << u"/a.svg.dxf"_s << QString() << u"dxf"_s;
        QTest::newRow("said") << u"/a.txt"_s << u"dxf"_s << u"dxf"_s;
        QTest::newRow("said otherwise") << u"/a.svg"_s << u"dxf"_s << u"dxf"_s;
        QTest::newRow("other ending") << u"/a.svgz"_s << QString() << QString();
        QTest::newRow("no ending") << u"/svg"_s << QString() << QString();
    }
    void formats() {
        QFETCH(const QString, name);
        QFETCH(const QString, format);
        QFETCH(const QString, expected);
        Session session(registry(), sample());
        QJsonObject more{{u"file"_s, name}, {u"overwrite"_s, true}};
        if (!format.isEmpty())
            more.insert(u"format"_s, format);
        const auto reply = run(session, more);
        QCOMPARE(bool(reply), !expected.isEmpty());
        QCOMPARE(file().calls, reply ? 1 : 0);
        if (!reply) {
            QCOMPARE(reply.error().code, u"unknown_format");
            QCOMPARE(reply.error().argument, u"file");
            QVERIFY(!reply.error().hint.isEmpty());
            return;
        }
        QCOMPARE(file().asked.format, expected);
        QVERIFY(file().asked.mayOverwrite);
        QCOMPARE(reply.value().value.value(u"format"_s).toString(), expected);
    }

    void refused_data() {
        QTest::addColumn<QJsonObject>("more");
        QTest::addColumn<QString>("expected");
        const auto objects = [](const char* selector) {
            return QJsonObject{{u"objects"_s, QLatin1String(selector)}};
        };
        QTest::newRow("no such sheet")
            << QJsonObject{{u"sheet"_s, u"s9"_s}} << u"not_found sheet"_s;
        QTest::newRow("no such object") << objects("v99") << u"not_found objects"_s;
        QTest::newRow("no objects") << objects("layer=Empty") << u"not_found objects"_s;
        QTest::newRow("on another sheet") << objects("v1 v6") << u"wrong_sheet objects"_s;
        QTest::newRow("on all sheets") << objects("all") << u"wrong_sheet objects"_s;
        QTest::newRow("in a group") << objects("v2") << u"not_top_level objects"_s;
        QTest::newRow("format") << QJsonObject{{u"format"_s, u"dwg"_s}}
                                << u"invalid_choice format"_s;
    }
    void refused() {
        QFETCH(const QJsonObject, more);
        QFETCH(const QString, expected);
        Session session(registry(), sample());
        const auto reply = run(session, more);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code + u' ' + reply.error().argument, expected);
        QCOMPARE(file().calls, 0);
    }

    void refusalOfTheWriter() {
        file().refusal = Error{u"already_exists"_s, u"It is there."_s, u"Look."_s, u"file"_s};
        Session session(registry(), sample());
        const auto reply = run(session);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"already_exists");
        QCOMPARE(reply.error().message, u"It is there.");
        QCOMPARE(reply.error().hint, u"Look.");
        QCOMPARE(reply.error().argument, u"file");
    }

    void manyNotes() {
        file().notes.assign(1030, {u"names"_s, u"a"_s, 1, u"Changed."_s});
        Session session(registry(), sample());
        const auto reply = run(session);
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"notes"_s).toArray().size(), 1024);
        QCOMPARE(reply.value().value.value(u"notes_total"_s).toInt(), 1030);
    }
};

HOBEL_TEST_MAIN(TestDocExport)
#include "tst_doc_export.moc"
