// SPDX-License-Identifier: EUPL-1.2
// project.import: where the content of a file goes. The files themselves are in
// tst_file_reader.cpp; here the reader gives what a test has prepared.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <optional>

using namespace hobel;
using namespace hobel::doc;
using geom::Vec2;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;
using namespace Qt::StringLiterals;

namespace {

struct FakeFile {
    ImportedDrawing drawing;
    std::optional<Error> refusal;
    int calls = 0;
    ImportRequest asked;
};

FakeFile& file() {
    static FakeFile f;
    return f;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (auto* add : {addStructureCommands, addArrangeCommands, addTransformCommands})
            if (!add(made))
                qFatal("The commands do not fit together");
        const auto reader = [](const CommandContext&,
                               const ImportRequest& request) -> Result<ImportedDrawing> {
            ++file().calls;
            file().asked = request;
            if (file().refusal)
                return *file().refusal;
            return file().drawing;
        };
        if (!addImportCommand(made, reader))
            qFatal("The commands do not fit together");
        return made;
    }();
    return r;
}

ImportedObject box(double x, double y) {
    return {{*geom::rectangleOutline({x, y}, 2, 1, 0)}};
}

ImportedLayer fileLayer(const QString& name, std::vector<ImportedObject> objects) {
    ImportedLayer made;
    made.name = name;
    made.colour = {255, 0, 0};
    made.objects = std::move(objects);
    return made;
}

void prepare(std::vector<ImportedLayer> layers) {
    file() = {};
    for (const ImportedLayer& l : layers)
        for (const ImportedObject& object : l.objects)
            for (const geom::Contour& contour : object.contours)
                file().drawing.bounds.include(contour.bounds());
    file().drawing.layers = std::move(layers);
}

// s1 with l1 "Cut" holding v1 and l2 "Holes", which is locked. s2 with l3 "Pocket" holding v2.
Project sample() {
    Project p;
    p.name = u"Sample"_s;
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 4, 3};
    auto holes = std::make_shared<Layer>(*layer(u"l2"_s, u"Holes"_s));
    holes->locked = true;
    p.sheets.push_back(
        sheet(u"s1"_s, u"Front"_s, {layer(u"l1"_s, u"Cut"_s, {square(u"v1"_s, 0, 0)}), holes}));
    p.sheets.push_back(
        sheet(u"s2"_s, u"Back"_s, {layer(u"l3"_s, u"Pocket"_s, {square(u"v2"_s, 0, 0)})}));
    return p;
}

// "l1 Cut: v1; l2 Holes: ", bottom to top.
QString layersOf(const Session& session, qsizetype sheetIndex = 0) {
    QStringList all;
    for (const LayerPtr& l : session.project().sheets.at(std::size_t(sheetIndex))->layers) {
        QStringList ids;
        for (const ObjectPtr& object : l->objects)
            ids << object->id;
        all << l->id + u' ' + l->name + u": "_s + ids.join(u' ');
    }
    return all.join(u"; "_s);
}

struct Run {
    Session& session;
    Result<Reply> operator()(QJsonObject more = {}) const {
        QJsonObject args{{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/files/sign.v2.dxf"_s}};
        for (auto it = more.begin(); it != more.end(); ++it)
            args.insert(it.key(), it.value());
        auto reply = session.run(u"project.import"_s, args, Author::Mcp);
        const QString unsound = problems(session.project()).join(u'\n');
        QTest::qVerify(unsound.isEmpty(), "problems() is empty", qPrintable(unsound), __FILE__,
                       __LINE__);
        return reply;
    }
};

struct Watch final : RunWatch {
    int stopAfter = 1000;
    mutable int asked = 0;
    std::vector<double> fractions;
    bool isCancelled() const override { return ++asked > stopAfter; }
    void progress(std::optional<double> fraction, const QString&) override {
        fractions.push_back(fraction.value_or(-1));
    }
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

} // namespace

class TestDocImport : public QObject {
    Q_OBJECT

private slots:
    void declaration() {
        Registry plain;
        const auto refused = addImportCommand(plain, {});
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, u"internal_error");
        const Command* command = registry().find(u"project.import"_s);
        QVERIFY(command);
        QCOMPARE(command->effect, Command::Effect::Modifies);
    }

    void newLayersOnTop() {
        ImportedLayer hidden = fileLayer(u"Grooves"_s, {box(10, 20), box(-3, 5)});
        hidden.visible = false;
        ImportedLayer locked = fileLayer(u"Notes"_s, {box(1, 1)});
        locked.locked = true;
        locked.colour = {1, 2, 3};
        prepare({hidden, fileLayer(u"Empty"_s, {}), locked});
        file().drawing.notes = {{u"unsupported"_s, u"HATCH"_s, 3, u"Left out."_s}};

        Session session(registry(), sample());
        const Project before = session.project();
        const auto reply = Run{session}();
        QVERIFY(reply);
        QCOMPARE(layersOf(session),
                 u"l1 Cut: v1; l2 Holes: ; l4 Grooves: v3 v4; l5 Empty: ; l6 Notes: v5");
        QCOMPARE(layersOf(session, 1), u"l3 Pocket: v2");
        const auto& layers = session.project().sheets[0]->layers;
        QVERIFY(!layers[2]->visible && !layers[2]->locked);
        QVERIFY(layers[3]->visible && !layers[3]->locked);
        QVERIFY(layers[4]->visible && layers[4]->locked);
        QCOMPARE(layers[2]->colour, (Colour{255, 0, 0}));
        QCOMPARE(layers[4]->colour, (Colour{1, 2, 3}));
        QCOMPARE(session.project().sheets[0]->activeLayer, u"l1");
        const Path& path = std::get<Path>(layers[2]->objects[1]->content);
        QCOMPARE(path.contours, box(-3, 5).contours);
        QVERIFY(std::holds_alternative<std::monostate>(path.live));

        const auto line = [](const char* id, const char* name, int objects) {
            return QJsonObject{{u"id"_s, QLatin1String(id)},
                               {u"name"_s, QLatin1String(name)},
                               {u"new"_s, true},
                               {u"objects"_s, objects}};
        };
        QCOMPARE(
            reply.value().value,
            (QJsonObject{{u"total"_s, 3},
                         {u"ids"_s, QJsonArray{u"v3"_s, u"v4"_s, u"v5"_s}},
                         {u"layers"_s, QJsonArray{line("l4", "Grooves", 2), line("l5", "Empty", 0),
                                                  line("l6", "Notes", 1)}},
                         {u"layers_total"_s, 3},
                         {u"notes"_s, QJsonArray{QJsonObject{{u"code"_s, u"unsupported"_s},
                                                             {u"what"_s, u"HATCH"_s},
                                                             {u"count"_s, 3},
                                                             {u"message"_s, u"Left out."_s}}}},
                         {u"notes_total"_s, 1},
                         {u"takes_layers_by"_s, false},
                         {u"min"_s, QJsonArray{-3, 1}},
                         {u"max"_s, QJsonArray{12, 21}}}));

        QVERIFY(session.run(u"project.undo"_s, {}, Author::Mcp));
        QCOMPARE(layersOf(session), u"l1 Cut: v1; l2 Holes: ");
        QVERIFY(session.project().sheets == before.sheets);
    }

    void sameLayers_data() {
        QTest::addColumn<QStringList>("names");
        QTest::addColumn<QJsonObject>("more");
        QTest::addColumn<QString>("expected");
        const QJsonObject asNew{{u"same_layers"_s, u"new"_s}};
        QTest::newRow("merged") << QStringList{u"Top"_s, u"Cut"_s} << QJsonObject{}
                                << u"l1 Cut: v1 v4; l2 Holes: ; l4 Top: v3"_s;
        QTest::newRow("merged by word")
            << QStringList{u"Cut"_s} << QJsonObject{{u"same_layers"_s, u"merge"_s}}
            << u"l1 Cut: v1 v3; l2 Holes: "_s;
        QTest::newRow("new") << QStringList{u"Cut"_s} << asNew
                             << u"l1 Cut: v1; l2 Holes: ; l4 Cut: v3"_s;
        QTest::newRow("new beside a locked one")
            << QStringList{u"Holes"_s} << asNew << u"l1 Cut: v1; l2 Holes: ; l4 Holes: v3"_s;
        QTest::newRow("twice in the file") << QStringList{u"Cut"_s, u"Cut"_s} << QJsonObject{}
                                           << u"l1 Cut: v1 v3 v4; l2 Holes: "_s;
        // Two layers of the file stay two.
        QTest::newRow("twice in the file only")
            << QStringList{u"Top"_s, u"Top"_s} << QJsonObject{}
            << u"l1 Cut: v1; l2 Holes: ; l4 Top: v3; l5 Top: v4"_s;
        QTest::newRow("only nearly the same")
            << QStringList{u"cut"_s, u"Cut "_s} << QJsonObject{}
            << u"l1 Cut: v1; l2 Holes: ; l4 cut: v3; l5 Cut : v4"_s;
        QTest::newRow("on another sheet") << QStringList{u"Pocket"_s} << QJsonObject{}
                                          << u"l1 Cut: v1; l2 Holes: ; l4 Pocket: v3"_s;
        QTest::newRow("without a name")
            << QStringList{u""_s} << QJsonObject{}
            << u"l1 Cut: v1; l2 Holes: ; l4 sign.v2: v3"_s;
        QTest::newRow("without a name in a file without one")
            << QStringList{u""_s} << QJsonObject{{u"file"_s, u"/files/.dxf"_s}}
            << u"l1 Cut: v1; l2 Holes: ; l4 .dxf: v3"_s;
        QTest::newRow("a file called like a layer")
            << QStringList{u""_s} << QJsonObject{{u"file"_s, u"/files/Cut.dxf"_s}}
            << u"l1 Cut: v1 v3; l2 Holes: "_s;
        QTest::newRow("characters that no name can have")
            << QStringList{u"a"_s + QChar(0) + QChar(0xd83d) + u"b\U0001F600"_s} << QJsonObject{}
            << u"l1 Cut: v1; l2 Holes: ; l4 a\ufffd\ufffdb\U0001F600: v3"_s;
    }
    void sameLayers() {
        QFETCH(const QStringList, names);
        QFETCH(const QJsonObject, more);
        QFETCH(const QString, expected);
        std::vector<ImportedLayer> layers;
        for (const QString& name : names) {
            layers.push_back(fileLayer(name, {box(1, 1)}));
            layers.back().visible = false;
        }
        prepare(layers);
        Session session(registry(), sample());
        const auto reply = Run{session}(more);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        QCOMPARE(layersOf(session), expected);
        // What the sheet had stays as it was.
        const Layer& cut = *session.project().sheets[0]->layers[0];
        QVERIFY(cut.visible);
        QCOMPARE(cut.colour, (Colour{0, 0, 255}));
        for (const QJsonValue& line : reply.value().value.value(u"layers"_s).toArray())
            QCOMPARE(line[u"new"_s].toBool(), line[u"id"_s].toString() != u"l1");
    }

    void upperOfTwoLayers() {
        Project p = sample();
        p.sheets[1] = sheet(u"s2"_s, u"Back"_s,
                            {layer(u"l3"_s, u"Pocket"_s, {square(u"v2"_s, 0, 0)}),
                             layer(u"l4"_s, u"Pocket"_s), layer(u"l5"_s, u"Top"_s)});
        p.next.layer = 6;
        prepare({fileLayer(u"Pocket"_s, {box(0, 0)})});
        Session session(registry(), p);
        QVERIFY(Run{session}({{u"sheet"_s, u"s2"_s}}));
        QCOMPARE(layersOf(session, 1), u"l3 Pocket: v2; l4 Pocket: v3; l5 Top: ");
        QCOMPARE(layersOf(session, 0), u"l1 Cut: v1; l2 Holes: ");
    }

    void lockedLayer() {
        prepare({fileLayer(u"Cut"_s, {box(0, 0)}), fileLayer(u"Holes"_s, {box(0, 0)})});
        Session session(registry(), sample());
        const auto refused = Run{session}();
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, u"locked");
        QCOMPARE(refused.error().argument, u"file");
        QVERIFY(refused.error().message.contains(u"l2"));
        QVERIFY(refused.error().hint.contains(u"same_layers"));
        QCOMPARE(layersOf(session), u"l1 Cut: v1; l2 Holes: ");
        QCOMPARE(session.revision(), 0);
        // Nothing would change on it.
        prepare({fileLayer(u"Cut"_s, {box(0, 0)}), fileLayer(u"Holes"_s, {})});
        QVERIFY(Run{session}());
        QCOMPARE(layersOf(session), u"l1 Cut: v1 v3; l2 Holes: ");
    }

    void place() {
        prepare({fileLayer(u"A"_s, {box(10, 50), box(30, 20)})});
        Session session(registry(), sample());
        const auto reply = Run{session}({{u"at"_s, QJsonArray{-5, 0}}});
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"min"_s), QJsonValue(QJsonArray{-5, 0}));
        QCOMPARE(reply.value().value.value(u"max"_s), QJsonValue(QJsonArray{17, 31}));
        const auto& objects = session.project().sheets[0]->layers[2]->objects;
        QCOMPARE(std::get<Path>(objects[0]->content).contours, box(-5, 30).contours);
        QCOMPARE(std::get<Path>(objects[1]->content).contours, box(15, 0).contours);

        const auto refused = Run{session}({{u"at"_s, QJsonArray{1e9, 0}}});
        QVERIFY(!refused);
        QCOMPARE(refused.error().argument, u"at");
    }

    void nothingInTheFile() {
        prepare({});
        Session session(registry(), sample());
        const auto reply = Run{session}({{u"at"_s, QJsonArray{5, 5}}});
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"total"_s).toInt(-1), 0);
        QVERIFY(!reply.value().value.contains(u"min"_s));
        QCOMPARE(layersOf(session), u"l1 Cut: v1; l2 Holes: ");
        // Nor is there anything to undo.
        QVERIFY(reply.value().changes.changed.empty());
        QCOMPARE(reply.value().revision, 0);
    }

    void units_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<double>("millimetres");
        QTest::newRow("mm") << u"mm"_s << 1.0;
        QTest::newRow("cm") << u"cm"_s << 10.0;
        QTest::newRow("m") << u"m"_s << 1000.0;
        QTest::newRow("inch") << u"inch"_s << 25.4;
        QTest::newRow("foot") << u"foot"_s << 304.8;
        QTest::newRow("point") << u"point"_s << 25.4 / 72;
        QTest::newRow("pixel") << u"pixel"_s << 25.4 / 96;
    }
    void units() {
        QFETCH(const QString, name);
        QFETCH(const double, millimetres);
        prepare({});
        Session session(registry(), sample());
        QVERIFY(Run{session}());
        QCOMPARE(file().asked.file, u"/files/sign.v2.dxf");
        QVERIFY(!file().asked.millimetresPerUnit);
        QVERIFY(Run{session}({{u"units"_s, name}}));
        QCOMPARE(file().asked.millimetresPerUnit, std::optional(millimetres));
        QVERIFY(!Run{session}({{u"units"_s, u"yard"_s}}));
    }

    void pages() {
        prepare({fileLayer(u"A"_s, {box(0, 0)})});
        Session session(registry(), sample());
        const auto plain = Run{session}();
        QVERIFY(plain);
        QVERIFY(!plain.value().value.contains(u"pages"_s));
        QCOMPARE(plain.value().value.value(u"takes_layers_by"_s), QJsonValue(false));
        QVERIFY(!file().asked.page);
        QVERIFY(!file().asked.layersByColour);

        file().drawing.pageCount = 12;
        file().drawing.canSortByColour = true;
        const auto reply = Run{session}({{u"page"_s, 7}, {u"layers_by"_s, u"colour"_s}});
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"pages"_s), QJsonValue(12));
        QCOMPARE(reply.value().value.value(u"takes_layers_by"_s), QJsonValue(true));
        QCOMPARE(file().asked.page, std::optional<qint64>(7));
        QVERIFY(file().asked.layersByColour);
        QVERIFY(Run{session}({{u"layers_by"_s, u"file"_s}}));
        QVERIFY(!file().asked.layersByColour);

        const int calls = file().calls;
        const auto refused = [&](const QString& name, const QJsonValue& value) {
            const auto answer = Run{session}({{name, value}});
            return answer ? u"done"_s : answer.error().code + u' ' + answer.error().argument;
        };
        QCOMPARE(refused(u"page"_s, 0), u"out_of_range page");
        QCOMPARE(refused(u"page"_s, 1.5), u"wrong_type page");
        QCOMPARE(refused(u"layers_by"_s, u"width"_s), u"invalid_choice layers_by");
        QCOMPARE(file().calls, calls);
    }

    void refusals() {
        prepare({});
        Session session(registry(), sample());
        const auto noSheet = Run{session}({{u"sheet"_s, u"s9"_s}});
        QVERIFY(!noSheet);
        QCOMPARE(noSheet.error().argument, u"sheet");
        QCOMPARE(file().calls, 0); // reading can take long

        file().refusal = Error{u"unknown_units"_s, u"Which?"_s, u"Pass units."_s, u"units"_s};
        file().refusal->data = {{u"min"_s, QJsonArray{1, 2}}};
        const auto refused = Run{session}();
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, u"unknown_units");
        QCOMPARE(refused.error().message, u"Which?");
        QCOMPARE(refused.error().hint, u"Pass units.");
        QCOMPARE(refused.error().argument, u"units");
        QCOMPARE(refused.error().data, file().refusal->data);
        QCOMPARE(session.revision(), 0);
    }

    // The project's limits count what it has already.
    void noRoom() {
        geom::ContourBuilder zigzag({0, 0});
        for (int i = 1; i <= 2000; ++i)
            zigzag.lineTo({double(i), double(i % 2)});
        Path path;
        path.contours.push_back(*zigzag.open());
        Project p = sample();
        // One object in many places, which only takes the memory of one.
        const auto object = std::make_shared<const Object>(Object{u"v1"_s, std::move(path), {}});
        // Exactly full, so what is imported makes the difference.
        p.sheets[0] = sheet(u"s1"_s, u"Front"_s, {layer(u"l1"_s, u"Cut"_s)});
        p.sheets[1] = sheet(u"s2"_s, u"Back"_s,
                            {layer(u"l3"_s, u"Pocket"_s,
                                   std::vector<ObjectPtr>(std::size_t(kMostSegments / 2000),
                                                          object))});
        prepare({fileLayer(u"A"_s, {box(0, 0)})});
        Session session(registry(), p);
        const auto refused =
            session.run(u"project.import"_s, {{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/a.dxf"_s}},
                        Author::Mcp);
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, u"out_of_range");
        QCOMPARE(refused.error().argument, u"file");
        QCOMPARE(refused.error().hint, u"Import it into a project of its own.");
    }

    // A file may hold more layers than a project can. The two layers on s1 and the one on s2
    // count, and those the file has in common with the sheet do not when they are merged.
    void tooManyLayers_data() {
        QTest::addColumn<int>("others"); // besides "Cut"
        QTest::addColumn<QString>("sameLayers");
        QTest::addColumn<bool>("isRefused");
        const int room = int(kMostLayers) - 3;
        QTest::newRow("full") << room - 1 << u"new"_s << false;
        QTest::newRow("one too many") << room << u"new"_s << true;
        QTest::newRow("full, one merged") << room << u"merge"_s << false;
        QTest::newRow("one too many, one merged") << room + 1 << u"merge"_s << true;
    }
    void tooManyLayers() {
        QFETCH(const int, others);
        QFETCH(const QString, sameLayers);
        QFETCH(const bool, isRefused);
        std::vector<ImportedLayer> layers{fileLayer(u"Cut"_s, {box(0, 0)})};
        for (int i = 0; i < others; ++i)
            layers.push_back(fileLayer(u"n%1"_s.arg(i), {}));
        prepare(std::move(layers));
        Session session(registry(), sample());
        const auto reply = session.run(
            u"project.import"_s,
            {{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/a.dxf"_s}, {u"same_layers"_s, sameLayers}},
            Author::Mcp);
        QCOMPARE(!reply, isRefused);
        const auto& sheets = session.project().sheets;
        const std::size_t all = sheets[0]->layers.size() + sheets[1]->layers.size();
        QCOMPARE(all, isRefused ? std::size_t(3) : std::size_t(kMostLayers));
        if (isRefused) {
            QCOMPARE(reply.error().code, u"out_of_range");
            QCOMPARE(reply.error().argument, u"file");
        }
    }

    // The result shows the first 1024, and a later step of a batch means all of them.
    void longLists() {
        std::vector<ImportedLayer> layers;
        for (int i = 0; i < 1030; ++i)
            layers.push_back(fileLayer(u"L%1"_s.arg(i), {box(i, 0)}));
        prepare(layers);
        file().drawing.notes.assign(1025, {u"unsupported"_s, u"X"_s, 1, u"Left out."_s});
        Session session(registry(), sample());
        const QJsonObject import{
            {u"name"_s, u"project.import"_s},
            {u"args"_s, QJsonObject{{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/a.dxf"_s}}}};
        const QJsonObject move{
            {u"name"_s, u"transform.move"_s},
            {u"args"_s, QJsonObject{{u"objects"_s, u"$0.ids"_s}, {u"by"_s, QJsonArray{0, 7}}}}};
        const auto reply = session.run(
            u"project.batch"_s, {{u"steps"_s, QJsonArray{import, move}}}, Author::Mcp);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        const QJsonValue result = reply.value().value.value(u"results"_s)[0];
        const auto sizeOf = [&](const char* name) {
            return result[QLatin1String(name)].toArray().size();
        };
        QCOMPARE(sizeOf("ids"), 1024);
        QCOMPARE(sizeOf("layers"), 1024);
        QCOMPARE(sizeOf("notes"), 1024);
        QCOMPARE(result[u"total"_s].toInt(), 1030);
        QCOMPARE(result[u"layers_total"_s].toInt(), 1030);
        QCOMPARE(result[u"notes_total"_s].toInt(), 1025);
        const auto& placed = session.project().sheets[0]->layers;
        QCOMPARE(placed.size(), std::size_t(1032));
        for (const std::size_t i : {std::size_t(2), std::size_t(1031)}) {
            const auto& path = std::get<Path>(placed[i]->objects[0]->content);
            QCOMPARE(path.contours[0].bounds().min.y, 7.0);
        }
    }

    void cancelled() {
        prepare({fileLayer(u"A"_s, std::vector<ImportedObject>(10000, box(0, 0)))});
        const QJsonObject args{{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/a.dxf"_s}};
        Session session(registry(), sample());
        Watch watch;
        QVERIFY(session.run(u"project.import"_s, args, Author::Mcp, 1, &watch));
        QCOMPARE(watch.fractions.size(), std::size_t(3));
        for (int i = 0; i < 3; ++i)
            QVERIFY(std::abs(watch.fractions[std::size_t(i)] - 0.4096 * i) < 1e-9);
        watch = {};
        watch.stopAfter = 1;
        const auto stopped = session.run(u"project.import"_s, args, Author::Mcp, 1, &watch);
        QVERIFY(!stopped);
        QCOMPARE(stopped.error().code, CommandContext::cancelled().code);
        QCOMPARE(session.revision(), 1);
    }
};

HOBEL_TEST_MAIN(TestDocImport)
#include "tst_doc_import.moc"
