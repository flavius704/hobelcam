// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::io;
using geom::Segment;

namespace {

const WriterInfo kWriter{QStringLiteral("HobelCAM"), QStringLiteral("0.1.0")};
const char* const kSvg = "sheets/s1/vectors.svg";
const char* const kSheet = "sheets/s1/sheet.json";

QString str(const char* text) {
    return QString::fromUtf8(text);
}

QByteArray bytesOf(const QString& path) {
    QFile file(QStringLiteral(HOBEL_TEST_DATA "/") + path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

using Entries = std::vector<ZipEntry>;

// The complete example of docs/hbl-format.md.
const Entries& example() {
    static const Entries entries = [] {
        Entries made;
        for (const char* name : {"mimetype", "manifest.json", "project.json", kSheet, kSvg})
            made.push_back({str(name), bytesOf(str("hbl-example/") + str(name))});
        return made;
    }();
    return entries;
}

QByteArray& entry(Entries& entries, const char* name) {
    const auto found = std::ranges::find(entries, str(name), &ZipEntry::name);
    if (found == entries.end())
        qFatal("There is no entry %s", name);
    return found->bytes;
}

// The example with the one place of `from` in the entry replaced.
Entries changed(const char* name, const QByteArray& from, const QByteArray& to,
                Entries entries = example()) {
    QByteArray& bytes = entry(entries, name);
    if (bytes.count(from) != 1)
        qFatal("\"%s\" is not there once", from.constData());
    bytes.replace(from, to);
    return entries;
}

// The example with only one object, or with other lines in its layer.
Entries withObjects(const QByteArray& lines) {
    Entries entries = example();
    QByteArray& svg = entry(entries, kSvg);
    const qsizetype begin = svg.indexOf("      <g id=\"v1\"");
    svg = svg.first(begin) + lines + svg.sliced(svg.indexOf("    </g>\n  </g>\n</svg>"));
    return entries;
}
Entries withPath(const QByteArray& attributes) {
    return withObjects("      <path id=\"v1\" " + attributes + "/>\n");
}

HblRead open(Entries entries) {
    return readHbl(std::move(entries), kWriter);
}

QString codeOf(const HblRead& read) {
    return read.error ? read.error->code : QStringLiteral("accepted");
}

QStringList codes(const HblRead& read) {
    QStringList codes;
    for (const HblNote& note : read.notes)
        codes << note.code;
    return codes;
}

const doc::Path& path(const doc::Project& project, const char* id) {
    return std::get<doc::Path>(doc::findObject(project, str(id))->object->content);
}

QString saved(const doc::Project& project, HblRead& read, Entries& entries,
              const QByteArray& preview = {}) {
    HblEntries result = hblEntries(project, {str("Other"), str("9")}, preview, read.sizes);
    entries = std::move(result.entries);
    return result.error ? result.error->code + u": " + result.error->message : QString();
}

// XML attributes have no order.
bool alike(doc::Attributes a, doc::Attributes b) {
    for (doc::Attributes* list : {&a, &b})
        std::ranges::sort(*list, {}, [](const doc::Attribute& attribute) {
            return std::pair(attribute.namespaceUri, attribute.name);
        });
    return a == b;
}

// Where two projects differ, comparing objects by what they are and not by their address.
QString unlike(const doc::Object& a, const doc::Object& b) {
    if (a.id != b.id)
        return a.id + u" is not " + b.id;
    if (!alike(a.unknown, b.unknown))
        return a.id + u": attributes";
    if (a.content.index() != b.content.index())
        return a.id + u": group or path";
    if (const auto* one = std::get_if<doc::Path>(&a.content)) {
        const auto& other = std::get<doc::Path>(b.content);
        if (one->contours != other.contours)
            return a.id + u": contours";
        // Of an unknown shape Path::matrix counts, not the member it came from.
        const auto live = [](const doc::Path& path) {
            doc::Live copy = path.live;
            if (auto* unknown = std::get_if<doc::UnknownShape>(&copy);
                unknown && unknown->hasMatrix)
                std::ranges::find(unknown->params, str("matrix"), &doc::Member::name)->json = "";
            return copy;
        };
        if (live(*one) != live(other))
            return a.id + u": shape";
        return one->matrix == other.matrix && one->unknownParams == other.unknownParams
                   ? QString()
                   : a.id + u": matrix or parameters";
    }
    const auto& children = std::get<doc::Group>(a.content).children;
    const auto& others = std::get<doc::Group>(b.content).children;
    if (children.size() != others.size())
        return a.id + u": children";
    for (std::size_t i = 0; i < children.size(); ++i)
        if (const QString found = unlike(*children[i], *others[i]); !found.isEmpty())
            return found;
    return {};
}
QString unlike(const doc::Layer& a, const doc::Layer& b) {
    if (a.id != b.id || a.name != b.name || a.colour != b.colour || a.visible != b.visible ||
        a.locked != b.locked || a.unknown != b.unknown ||
        !alike(a.unknownAttributes, b.unknownAttributes) || a.objects.size() != b.objects.size())
        return a.id + u": layer";
    for (std::size_t i = 0; i < a.objects.size(); ++i)
        if (const QString found = unlike(*a.objects[i], *b.objects[i]); !found.isEmpty())
            return found;
    return {};
}
QString unlike(const doc::Sheet& a, const doc::Sheet& b) {
    if (a.id != b.id || a.name != b.name || a.size != b.size || a.activeLayer != b.activeLayer ||
        a.unknown != b.unknown || a.layers.size() != b.layers.size())
        return a.id + u": sheet";
    if (!alike(a.rootAttributes, b.rootAttributes) ||
        !alike(a.wrapperAttributes, b.wrapperAttributes))
        return a.id + u": attributes";
    for (std::size_t i = 0; i < a.layers.size(); ++i)
        if (const QString found = unlike(*a.layers[i], *b.layers[i]); !found.isEmpty())
            return found;
    return {};
}
QString unlike(const doc::Project& a, const doc::Project& b) {
    if (a.name != b.name || a.units != b.units || a.defaultSize != b.defaultSize ||
        a.next != b.next || a.sheets.size() != b.sheets.size())
        return QStringLiteral("project");
    if (a.minorVersion != b.minorVersion || a.unknown != b.unknown ||
        a.unknownNext != b.unknownNext || a.unknownManifest != b.unknownManifest ||
        a.extensions != b.extensions)
        return QStringLiteral("unknown parts");
    for (std::size_t i = 0; i < a.sheets.size(); ++i)
        if (const QString found = unlike(*a.sheets[i], *b.sheets[i]); !found.isEmpty())
            return found;
    return {};
}

const doc::Registry& registry() {
    static const doc::Registry made = [] {
        doc::Registry commands;
        for (const auto add :
             {doc::addStructureCommands, doc::addDrawCommands, doc::addQueryCommands,
              doc::addTransformCommands, doc::addArrangeCommands})
            if (const auto added = add(commands); !added)
                qFatal("%s", qPrintable(added.error().message));
        return commands;
    }();
    return made;
}

QByteArray png(quint32 width, quint32 height) {
    QByteArray bytes("\x89PNG\r\n\x1A\n\0\0\0\rIHDR", 16);
    for (const quint32 side : {width, height})
        for (int shift = 24; shift >= 0; shift -= 8)
            bytes += char(side >> shift & 0xFF);
    return bytes + QByteArray(20, 'x');
}

// h:params of a rectangle, already escaped.
QByteArray rectangle(const QByteArray& rest = "\"matrix\":[1,0,0,1,0,0]") {
    QByteArray json = "{\"x\":0,\"y\":0,\"width\":2,\"height\":1,\"radius\":0," + rest + "}";
    return json.replace('"', "&quot;");
}
const QByteArray kBox = "d=\"M 0 0 L 2 0 L 2 1 L 0 1 L 0 0 Z\"";
QByteArray shaped(const QByteArray& kind, const QByteArray& params) {
    return kBox + " h:kind=\"" + kind + "\" h:params=\"" + params + '"';
}
QByteArray escaped(QByteArray json) {
    return json.replace('&', "&amp;").replace('"', "&quot;");
}

} // namespace

class TestHblRead : public QObject {
    Q_OBJECT

private slots:
    void formatExample() {
        HblRead read = open(example());
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(!read.readOnly && read.notes.empty() && read.preview.isEmpty());
        const doc::Project& project = read.project;
        QVERIFY(doc::problems(project).isEmpty());
        QCOMPARE(project.name, str("Sample"));
        QVERIFY(project.units == doc::Units::Millimetres);
        QVERIFY((project.defaultSize == doc::Size{100, 60}));
        QVERIFY((project.next == doc::NextIds{2, 2, 5}));
        QCOMPARE(project.sheets.size(), std::size_t(1));
        const doc::Sheet& sheet = *project.sheets.front();
        QCOMPARE(sheet.name, str("Front"));
        QCOMPARE(sheet.activeLayer, str("l1"));
        const doc::Layer& layer = *sheet.layers.front();
        QCOMPARE(layer.name, str("Cut"));
        QVERIFY((layer.colour == doc::Colour{0x70, 0x40, 0x20}));
        QVERIFY(layer.visible && !layer.locked);
        QCOMPARE(layer.objects.size(), std::size_t(2));

        const doc::Path& rounded = path(project, "v2");
        QCOMPARE(rounded.contours.size(), std::size_t(1));
        const auto& pieces = rounded.contours.front().segments();
        QCOMPARE(pieces.size(), std::size_t(4));
        QVERIFY(rounded.contours.front().closed());
        QVERIFY(pieces[1].kind() == Segment::Kind::Arc);
        QCOMPARE(pieces[1].bulge(), 1.0);
        QVERIFY((path(project, "v3").live == doc::Live(doc::RectangleShape{40, 10, 20, 10, 0})));
        const auto text = std::get<doc::TextShape>(path(project, "v4").live);
        QCOMPARE(text.text, str("I"));
        QCOMPARE(text.family, str("Example"));
        QCOMPARE(text.style, str("Regular"));
        QCOMPARE(text.weight, 400);
        QCOMPARE(text.em, 10.0);
        QCOMPARE(text.lineSpacing, 1.2);
        QCOMPARE(text.x, 70.0);

        // Even another program keeps every byte of a project that nobody edited.
        Entries entries;
        QCOMPARE(saved(project, read, entries), QString());
        QVERIFY(entries == example());
    }

    // The example, packed again by other programs.
    void otherPrograms_data() {
        QTest::addColumn<QString>("name");
        for (const QString& name :
             QDir(QStringLiteral(HOBEL_TEST_DATA "/zip")).entryList(QDir::Files))
            QTest::newRow(qPrintable(name)) << name;
    }
    void otherPrograms() {
        QFETCH(QString, name);
        const Unzipped unzipped = readZip(bytesOf(str("zip/") + name), hblLimits());
        QVERIFY(!unzipped.error);
        HblRead read = open(unzipped.entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(!read.readOnly && read.notes.empty());
        doc::Project expected = open(example()).project;
        const bool jar = name == u"jar-manifest.hbl";
        QCOMPARE(read.project.extensions.size(), std::size_t(jar ? 1 : 0));
        expected.extensions = read.project.extensions;
        QCOMPARE(unlike(read.project, expected), QString());

        Entries entries;
        QCOMPARE(saved(read.project, read, entries), QString());
        QCOMPARE(entries.size(), unzipped.entries.size());
        for (const ZipEntry& kept : unzipped.entries)
            QVERIFY(std::ranges::find(entries, kept) != entries.end());
    }

    // Transform::inverse() gives up on it, but it is "finite and invertible".
    void squeezedMatrix() {
        const Entries entries =
            withPath(shaped("rectangle", rectangle("\"matrix\":[1,0,0,0.0000000000001,0,0]")));
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(!read.readOnly);
        const doc::Object* one = read.project.sheets.front()->layers.front()->objects.front().get();
        const auto& path = std::get<doc::Path>(one->content);
        QVERIFY(std::holds_alternative<doc::RectangleShape>(path.live));
        QCOMPARE(path.matrix.d, 1e-13);
        QVERIFY(!path.matrix.inverse());
        QVERIFY(!hblEntries(read.project, WriterInfo{str("t"), str("1")}).error);
    }

    // ---- Unknown things

    void unknownKind_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QByteArray>("params"); // with %1 for the matrix
        QTest::newRow("unknown kind") << str("spiral")
                                      << QByteArray("{\"turns\":3.0,\"b\":[1, {\"c\":1e2}],"
                                                    "\"matrix\":%1,\"a\":\"\\u0041\"}");
        QTest::newRow("unknown align")
            << str("text")
            << QByteArray("{\"text\":\"A\",\"family\":\"F\",\"style\":\"\",\"weight\":400,"
                          "\"italic\":false,\"em\":1.0,\"align\":\"justify\","
                          "\"letter_spacing\":0,\"line_spacing\":1.2,\"x\":0,\"y\":0,"
                          "\"matrix\":%1,\"wrap\":7}");
        const auto onCurve = [](const char* align, const char* side, const char* more) {
            return QByteArray("{\"text\":\"A\",\"family\":\"F\",\"style\":\"\",\"weight\":400,"
                              "\"italic\":false,\"em\":1.0,\"align\":\"") +
                   align +
                   "\",\"letter_spacing\":0,\"curve\":{\"d\":\"M 0 0 A 50.0 50 0 0 0 100 0\","
                   "\"bulges\":\"-1\"},\"offset\":0,\"side\":\"" +
                   side + "\",\"distance\":0,\"matrix\":%1" + more + "}";
        };
        QTest::newRow("unknown side")
            << str("curvetext") << onCurve("left", "above", ",\"wrap\":7.0");
        QTest::newRow("unknown align of text along a curve")
            << str("curvetext") << onCurve("justify", "left", "");
        QTest::newRow("unknown member")
            << str("rectangle")
            << QByteArray("{\"x\":0,\"y\":0,\"width\":2,\"height\":1,\"radius\":0,\"matrix\":%1,"
                          "\"bevel\":1.50}");
    }
    void unknownKind() {
        QFETCH(QString, kind);
        QFETCH(QByteArray, params);
        const auto withMatrix = [&](const char* matrix) {
            return escaped(QByteArray(params).replace("%1", matrix));
        };
        Entries entries =
            withPath(shaped(kind.toUtf8(), withMatrix("[1,0,0,1,0,0]")) + " later=\"1\"");
        entry(entries, "manifest.json").replace("\"minor\":0", "\"minor\":7, \"more\": [1, 2]");
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(!read.readOnly);
        QCOMPARE(codes(read), QStringList{str("unknown_kind")});
        QVERIFY(!read.notes.front().repair);
        QCOMPARE(read.notes.front().objects, std::vector<doc::Id>{str("v1")});
        QCOMPARE(read.project.minorVersion, 7);

        Entries again;
        QCOMPARE(saved(read.project, read, again), QString());
        QVERIFY(again == entries);

        // Every other member keeps its bytes when the object moves.
        doc::Session session(registry(), read.project);
        const auto run = [&](const char* name, const QJsonObject& arguments) {
            const auto result = session.run(str(name), arguments, doc::Author::Gui);
            return result ? QString() : result.error().code;
        };
        const QJsonObject all{{str("objects"), str("v1")}};
        QJsonObject move = all;
        move.insert(str("by"), QJsonArray{5, 0});
        QCOMPARE(run("transform.move", move), QString());
        QCOMPARE(saved(session.project(), read, again), QString());
        const QByteArray svg = entry(again, kSvg);
        QVERIFY2(svg.contains("d=\"M 5 0 L 7 0 L 7 1 L 5 1 L 5 0 Z\" h:kind=\"" + kind.toUtf8() +
                              "\" h:params=\"" + withMatrix("[1,0,0,1,5,0]") + "\" later=\"1\"/>"),
                 svg.constData());
        QCOMPARE(entry(again, "project.json"), entry(entries, "project.json"));
        QCOMPARE(entry(again, kSheet), entry(entries, kSheet));
        QCOMPARE(entry(again, "manifest.json"),
                 "{\"major\":1,\"minor\":7,\"writer\":\"Other\",\"version\":\"9\","
                 "\"more\":[1, 2]}\n");
        const HblRead moved = open(again);
        QCOMPARE(unlike(moved.project, session.project()), QString());

        QCOMPARE(run("arrange.convert-to-path", all), QString());
        QVERIFY(std::holds_alternative<std::monostate>(path(session.project(), "v1").live));
        QCOMPARE(saved(session.project(), read, again), QString());
        QVERIFY(!entry(again, kSvg).contains("h:kind"));
        QCOMPARE(run("arrange.delete", all), QString());
        QVERIFY(!doc::findObject(session.project(), str("v1")));
    }

    void unknownKindWithoutMatrix_data() {
        QTest::addColumn<QByteArray>("params");
        QTest::newRow("none") << QByteArray("{\"a\":1}");
        QTest::newRow("no list") << QByteArray("{\"matrix\":1}");
        QTest::newRow("too short") << QByteArray("{\"matrix\":[1,0,0,1,0]}");
        QTest::newRow("no inverse") << QByteArray("{\"matrix\":[1, 2,2,4,0,0]}");
        QTest::newRow("empty") << QByteArray("{}");
    }
    void unknownKindWithoutMatrix() {
        QFETCH(QByteArray, params);
        const Entries entries = withPath(shaped("spiral", escaped(params)));
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(!read.readOnly);
        doc::Session session(registry(), read.project);
        const auto moved = session.run(str("transform.move"),
                                       {{str("objects"), str("v1")}, {str("by"), QJsonArray{5, 0}}},
                                       doc::Author::Gui);
        QVERIFY(!moved);
        QCOMPARE(moved.error().code, str("unknown_kind"));
        QVERIFY(moved.error().hint.contains(str("arrange.convert-to-path")));
        // An edit of another object still keeps it.
        const auto drawn = session.run(str("draw.rectangle"),
                                       {{str("on"), str("l1")},
                                        {str("corner"), QJsonArray{0, 0}},
                                        {str("size"), QJsonArray{1, 1}}},
                                       doc::Author::Gui);
        QVERIFY2(drawn, drawn ? "" : qPrintable(drawn.error().message));
        Entries again;
        QCOMPARE(saved(session.project(), read, again), QString());
        QVERIFY(entry(again, kSvg).contains("h:params=\"" + escaped(params) + "\"/>"));
    }

    void unknownMembersAndAttributes() {
        Entries entries = example();
        entry(entries, "project.json") =
            "{\"zeta\":1.0,\"name\":\"S\",\"units\":\"in\",\"size\":[1e2,60.0],\"sheets\":[\"s1\"],"
            "\"next\":{\"s\":2,\"x\":[ 1 ],\"l\":2,\"v\":9},\"alpha\":{\"b\" : 1}}";
        entry(entries, kSheet) =
            "{\"id\":\"s1\",\"name\":\"F\",\"size\":[100,60],\"active\":\"l1\",\"new\":null,"
            "\"layers\":[{\"id\":\"l1\",\"name\":\"C\",\"colour\":\"#704020\",\"visible\":true,"
            "\"locked\":true,\"speed\":1.50}]}";
        QByteArray& svg = entry(entries, kSvg);
        svg.replace("viewBox=", "xmlns:o=\"urn:other\" xmlns:unused=\"urn:u\" version=\"1.1\" "
                                "o:a=\"&lt;1&#10;\" viewBox=");
        svg.replace("<g transform", "<g o:w=\"w\" transform");
        svg.replace("<g id=\"l1\"", "<g o:l=\"l\" id=\"l1\"");
        svg.replace("<g id=\"v1\"", "<g o:g=\"g\" id=\"v1\"");
        svg.replace("<path id=\"v2\"", "<path xmlns:q=\"urn:q\" q:p=\"p\" h:new=\"n\" id=\"v2\"");
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(read.notes.empty() && !read.readOnly);
        QVERIFY(read.project.units == doc::Units::Inches);
        QVERIFY((read.project.unknown ==
                 doc::Members{{str("alpha"), "{\"b\" : 1}"}, {str("zeta"), "1.0"}}));
        QVERIFY((read.project.unknownNext == doc::Members{{str("x"), "[ 1 ]"}}));
        const doc::Sheet& sheet = *read.project.sheets.front();
        QVERIFY((sheet.unknown == doc::Members{{str("new"), "null"}}));
        QVERIFY((sheet.layers.front()->unknown == doc::Members{{str("speed"), "1.50"}}));
        QVERIFY(sheet.layers.front()->locked);

        // Written again without the original bytes, everything is still there.
        const HblEntries fresh = hblEntries(read.project, kWriter);
        QVERIFY(!fresh.error);
        const HblRead again = open(fresh.entries);
        QCOMPARE(codeOf(again), str("accepted"));
        QVERIFY(again.notes.empty());
        const HblEntries twice = hblEntries(again.project, kWriter);
        QVERIFY(twice.entries == fresh.entries);
        Entries written = fresh.entries;
        for (const char* part :
             {" o:a=\"&lt;1&#10;\"", " o:w=\"w\"", " o:l=\"l\"", " o:g=\"g\"", " q:p=\"p\"",
              " h:new=\"n\"", " version=\"1.1\"", " xmlns:unused=\"urn:u\""})
            QVERIFY2(entry(written, kSvg).count(part) == 1, part);
    }

    // A value can hold prefixes, and moving the object must not change what they mean. So
    // the element has the declarations itself, but only those it needs.
    void prefixesInValues_data() {
        QTest::addColumn<QByteArray>("around"); // on the root
        QTest::addColumn<QByteArray>("own");    // on the path
        QTest::addColumn<QByteArray>("kept");   // on the path, as written again
        const auto row = [](const char* name, const char* around, const char* own,
                            const char* kept) {
            QTest::newRow(name) << QByteArray(around) << QByteArray(own) << QByteArray(kept);
        };
        const char* const p = " xmlns:p=\"urn:p\"";
        const char* const pq = " xmlns:p=\"urn:p\" xmlns:q=\"urn:q\"";
        row("one", p, " a=\"p:x\"", " xmlns:p=\"urn:p\" a=\"p:x\"");
        row("several", pq, " a=\"5-q:x/p:y[p:z]\"",
            " xmlns:p=\"urn:p\" xmlns:q=\"urn:q\" a=\"5-q:x/p:y[p:z]\"");
        row("in several values", pq, " a=\"q:x\" b=\"p:x\"",
            " xmlns:p=\"urn:p\" xmlns:q=\"urn:q\" a=\"q:x\" b=\"p:x\"");
        row("the innermost counts", p, " xmlns:p=\"urn:own\" a=\"p:x\"",
            " xmlns:p=\"urn:own\" a=\"p:x\"");
        row("a prefix of the attributes too", p, " p:a=\"p:x\"", " xmlns:p=\"urn:p\" p:a=\"p:x\"");
        row("a longer name", p, " a=\"pp:x p-:x p.p:x\"", " a=\"pp:x p-:x p.p:x\"");
        row("no colon", p, " a=\"p x\"", " a=\"p x\"");
        row("a space before the colon", p, " a=\"p :x\"", " a=\"p :x\"");
        row("not declared", p, " a=\"http://x\"", " a=\"http://x\"");
        row("a colon at the start", p, " a=\":p\"", " a=\":p\"");
        row("beyond ASCII", " xmlns:\u0117\U00010000=\"urn:p\"", " a=\"\u2192\u0117\U00010000:x\"",
            " xmlns:\u0117\U00010000=\"urn:p\" a=\"\u2192\u0117\U00010000:x\"");
        row("ours", p, " a=\"h:x xml:x\"", " a=\"h:x xml:x\"");
        row("another prefix for ours", " xmlns:o=\"urn:hobelcam:1\"", " a=\"o:x\"",
            " xmlns:o=\"urn:hobelcam:1\" a=\"o:x\"");
        row("in a known attribute", "", " xmlns:o=\"urn:hobelcam:1\" o:new=\"\" a=\"\"",
            " xmlns:o=\"urn:hobelcam:1\" a=\"\" o:new=\"\"");
    }
    void prefixesInValues() {
        QFETCH(QByteArray, around);
        QFETCH(QByteArray, own);
        QFETCH(QByteArray, kept);
        Entries entries = withPath("d=\"M 0 0 L 1 1\"" + own);
        entry(entries, kSvg).replace(" viewBox=", around + " viewBox=");
        const HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        const HblEntries fresh = hblEntries(read.project, kWriter);
        QVERIFY(!fresh.error);
        Entries written = fresh.entries;
        const QByteArray expected = "d=\"M 0 0 L 1 1\"" + kept + "/>";
        QVERIFY2(entry(written, kSvg).contains(expected), entry(written, kSvg).constData());
        const HblRead again = open(fresh.entries);
        QCOMPARE(codeOf(again), str("accepted"));
        QVERIFY(hblEntries(again.project, kWriter).entries == fresh.entries);
    }

    // The prefix for names of HobelCAM is only a habit.
    void otherPrefix() {
        Entries entries = example();
        QByteArray& svg = entry(entries, kSvg);
        svg.replace("xmlns:h=", "xmlns:hob=").replace(" h:", " hob:");
        svg.replace("<svg xmlns=", "<v:svg xmlns:v=").replace("</svg", "</v:svg");
        svg.replace("<g", "<v:g").replace("</g", "</v:g").replace("<path", "<v:path");
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(read.notes.empty());
        QVERIFY(path(read.project, "v3") == path(open(example()).project, "v3"));
        const HblRead again = open(hblEntries(read.project, kWriter).entries);
        QCOMPARE(codeOf(again), str("accepted"));
        QVERIFY(path(again.project, "v2") == path(read.project, "v2"));
    }

    void extensions() {
        Entries entries = example();
        entries.push_back({str("tools.json"), "{ \"a\": 1 }"});
        entries.push_back({str("sheets/s1/toolpaths.json"), QByteArray("\0\xFF", 2)});
        entries.push_back({str("sheets/s9/notes.txt"), "x"});
        entries.push_back({str("preview.png"), png(16, 16)});
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QCOMPARE(read.project.extensions.size(), std::size_t(3));
        QCOMPARE(read.preview, png(16, 16));
        Entries again;
        QCOMPARE(saved(read.project, read, again, png(1, 1)), QString());
        QCOMPARE(again.size(), entries.size());
        for (const ZipEntry& kept : entries)
            QVERIFY2(std::ranges::find(again, kept) != again.end(), qPrintable(kept.name));

        doc::Project edited = read.project;
        edited.name = str("Other");
        QCOMPARE(saved(edited, read, again, png(1, 1)), QString());
        for (const char* name : {"tools.json", "sheets/s1/toolpaths.json", "sheets/s9/notes.txt",
                                 kSvg, kSheet, "mimetype"})
            QCOMPARE(entry(again, name), entry(entries, name));
        QCOMPARE(entry(again, "preview.png"), png(1, 1));
        QVERIFY(entry(again, "manifest.json") != entry(entries, "manifest.json"));
    }

    // Files that other programs spelled their own way.
    void editsKeepOtherEntries() {
        Entries entries = changed("project.json", ",\"units\"", " ,\n \"units\"");
        entries = changed(kSheet, ",\"size\"", " , \"size\"", entries);
        entries = changed(kSvg, " width=", "\n  width=", entries);
        HblRead read = open(entries);
        QVERIFY(read.notes.empty());
        const auto keeps = [&](const doc::Project& edited) {
            Entries again;
            const QString error = saved(edited, read, again);
            QString kept = error;
            for (const char* name : {"manifest.json", "project.json", kSheet, kSvg})
                if (error.isEmpty())
                    kept += entry(again, name) == entry(entries, name) ? u'1' : u'0';
            return kept;
        };
        doc::Project edited = read.project;
        QCOMPARE(keeps(edited), str("1111"));
        edited.name = str("Other");
        QCOMPARE(keeps(edited), str("0011"));

        const auto withSheet = [&](auto edit) {
            doc::Project project = read.project;
            auto sheet = std::make_shared<doc::Sheet>(*project.sheets.front());
            edit(*sheet);
            project.sheets.front() = std::move(sheet);
            return project;
        };
        const auto withLayer = [&](auto edit) {
            return withSheet([&](doc::Sheet& sheet) {
                auto layer = std::make_shared<doc::Layer>(*sheet.layers.front());
                edit(*layer);
                sheet.layers.front() = std::move(layer);
            });
        };
        QCOMPARE(keeps(withSheet([](doc::Sheet&) {})), str("1111"));
        QCOMPARE(keeps(withSheet([](doc::Sheet& s) { s.name = str("x"); })), str("0101"));
        QCOMPARE(keeps(withSheet([](doc::Sheet& s) { s.size.width = 7; })), str("0100"));
        QCOMPARE(keeps(withLayer([](doc::Layer& l) { l.locked = true; })), str("0101"));
        QCOMPARE(keeps(withLayer([](doc::Layer& l) { l.name = str("x"); })), str("0101"));
        QCOMPARE(keeps(withLayer([](doc::Layer& l) { l.visible = false; })), str("0100"));
        QCOMPARE(keeps(withLayer([](doc::Layer& l) { l.colour.red = 1; })), str("0100"));
        QCOMPARE(keeps(withLayer([](doc::Layer& l) { l.objects.pop_back(); })), str("0110"));
        doc::Project extended = read.project;
        extended.extensions[str("a")] = "b";
        QCOMPARE(keeps(extended), str("0111"));
        QCOMPARE(keeps(read.project), str("1111")); // as after an undo
    }

    // ---- Repairs

    void repairsThePage_data() {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        const auto row = [](const char* name, const char* from, const char* to) {
            QTest::newRow(name) << QByteArray(from) << QByteArray(to);
        };
        row("width", "width=\"100mm\"", "width=\"101mm\"");
        row("no width", " width=\"100mm\"", "");
        row("width in cm", "width=\"100mm\"", "width=\"10cm\"");
        row("viewBox", "0 0 100 60", "0 0 100 61");
        row("longer viewBox", "0 0 100 60", "0 0 100 60 1");
        row("height in the flip", "translate(0 60)", "translate(0 -7.5)");
        row("fill", "fill=\"none\"", "fill=\"red\"");
        row("no fill", " fill=\"none\"", "");
        row("stroke width", "stroke-width=\"0.1\"", "stroke-width=\"1\"");
        row("colour", "#704020", "#704021");
        row("hidden", "<g id=\"l1\"", "<g display=\"none\" id=\"l1\"");
        row("shown", "<g id=\"l1\"", "<g display=\"inline\" id=\"l1\"");
    }
    void repairsThePage() {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        Entries entries = changed(kSvg, from, to);
        entries.push_back({str("preview.png"), png(1, 1)});
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QCOMPARE(codes(read), QStringList{str("repaired_page")});
        QVERIFY(read.notes.front().repair);
        QCOMPARE(read.notes.front().entry, str(kSvg));
        QCOMPARE(unlike(read.project, open(example()).project), QString());
        Entries again;
        QCOMPARE(saved(read.project, read, again), QString());
        Entries expected = example();
        QCOMPARE(entry(again, kSvg), entry(expected, kSvg));
        QCOMPARE(entry(again, kSheet), entry(expected, kSheet));
        QVERIFY(entry(again, "manifest.json").contains("\"Other\""));
        QCOMPARE(again.size(), expected.size()); // the old preview is gone
    }

    void acceptsOtherSpelling_data() {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        const auto row = [](const char* name, const char* from, const char* to) {
            QTest::newRow(name) << QByteArray(from) << QByteArray(to);
        };
        row("width", "width=\"100mm\"", "width=\"100.00mm\"");
        row("viewBox", "0 0 100 60", "0  0 1e2\t60");
        row("flip", "translate(0 60) scale(1 -1)", "translate( 0, 60 )scale(1,-1.0)");
        row("fill", "fill=\"none\"", "fill='none'");
        row("order of attributes", "<path id=\"v2\" d=\"M 10 10 L",
            "<path   id=\"v2\"\n d=\" M 10.0 1e1\nL");
        row("declaration", "<svg", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg");
        row("empty element", "&quot;:70,&quot;y&quot;:10,&quot;matrix&quot;:[1,0,0,1,0,0]}\"/>",
            "&quot;:70,&quot;y&quot;:10,&quot;matrix&quot;:[1,0,0,1,0,0]}\"></path>");
        row("order of members", "&quot;x&quot;:40,&quot;y&quot;:10",
            "&quot;y&quot;: 10 , &quot;\\u0078&quot;:4e1");
        row("line without its end", "L 10 20 L 10 10 Z", "L 10 20 Z");
    }
    void acceptsOtherSpelling() {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        const Entries entries = changed(kSvg, from, to);
        HblRead read = open(entries);
        QVERIFY2(!read.error, read.error ? qPrintable(read.error->message) : "");
        QVERIFY(read.notes.empty());
        QCOMPARE(unlike(read.project, open(example()).project), QString());
        Entries again;
        QCOMPARE(saved(read.project, read, again), QString());
        QVERIFY(again == entries);
    }

    void comments() {
        HblRead read = open(changed(kSvg, "<g id=\"l1\"", "<!-- a --><g id=\"l1\""));
        QCOMPARE(codes(read), QStringList{str("comments")});
        QVERIFY(!read.notes.front().repair);
        Entries again;
        QCOMPARE(saved(read.project, read, again), QString());
        QVERIFY(entry(again, kSvg).contains("<!-- a -->"));
    }

    void layerOrder() {
        Entries entries = changed("project.json", "\"l\":2", "\"l\":3");
        entries = changed(kSheet, "\"layers\":[",
                          "\"layers\":[{\"id\":\"l2\",\"name\":\"\",\"colour\":\"#000000\","
                          "\"visible\":false,\"locked\":false},",
                          entries);
        QByteArray second = "    <g id=\"l2\" stroke=\"#000000\" display=\"none\"/>\n";
        const Entries good =
            changed(kSvg, "    <g id=\"l1\"", second + "    <g id=\"l1\"", entries);
        const Entries other = changed(kSvg, "  </g>\n</svg>", second + "  </g>\n</svg>", entries);
        const HblRead expected = open(good);
        QCOMPARE(codeOf(expected), str("accepted"));
        QVERIFY(expected.notes.empty());
        const HblRead read = open(other);
        QCOMPARE(codes(read), QStringList{str("repaired_page")});
        QCOMPARE(unlike(read.project, expected.project), QString());
        QCOMPARE(read.project.sheets.front()->layers.front()->id, str("l2"));
    }

    // Arcs without good bulges come from their radii and flags.
    void arcsFromRadii_data() {
        QTest::addColumn<QByteArray>("attributes");
        QTest::addColumn<std::vector<double>>("bulges");
        using Bulges = std::vector<double>;
        const auto row = [](const char* name, const char* attributes, Bulges bulges) {
            QTest::newRow(name) << QByteArray(attributes) << bulges;
        };
        const double quarter = std::tan(std::numbers::pi / 8);
        row("none", "d=\"M 0 0 A 1 1 0 0 1 2 0\"", {1});
        row("clockwise", "d=\"M 0 0 A 1 1 0 0 0 2 0\"", {-1});
        row("quarter", "d=\"M 1 0 A 1 1 0 0 1 0 1\"", {quarter});
        row("three quarters", "d=\"M 1 0 A 1 1 0 1 0 0 1\"",
            {-std::tan(3 * std::numbers::pi / 16), -std::tan(3 * std::numbers::pi / 16)});
        row("radius too small", "d=\"M 0 0 A 0.5 0.5 0 1 1 2 0\"", {1});
        row("wrong count", "d=\"M 0 0 A 1 1 0 0 1 2 0\" h:bulges=\"1 1\"", {1});
        row("too few", "d=\"M 0 0 A 1 1 0 0 1 2 0 A 1 1 0 0 1 4 0\" h:bulges=\"1\"", {1, 1});
        row("wrong sign", "d=\"M 0 0 A 1 1 0 0 1 2 0\" h:bulges=\"-1\"", {1});
        row("wrong radius", "d=\"M 0 0 A 1 1 0 0 1 2 0\" h:bulges=\"0.5\"", {1});
        row("too large", "d=\"M 0 0 A 1 1 0 0 1 2 0\" h:bulges=\"1.5\"", {1});
        row("zero", "d=\"M 0 0 A 1 1 0 0 1 2 0\" h:bulges=\"0\"", {1});
        row("no number", "d=\"M 0 0 A 1 1 0 0 1 2 0\" h:bulges=\"a\"", {1});
        row("empty", "d=\"M 0 0 A 1 1 0 0 1 2 0\" h:bulges=\"\"", {1});
        row("bulge without an arc", "d=\"M 0 0 L 2 0\" h:bulges=\"1\"", {0});
        // One wrong bulge spoils them all.
        row("only the second", "d=\"M 0 0 A 1 1 0 0 1 2 0 A 1 1 0 0 1 4 0\" h:bulges=\"1 0.9\"",
            {1, 1});
        row("almost straight", "d=\"M 0 0 A 1e12 1e12 0 0 1 1 0\"", {0});
    }
    void arcsFromRadii() {
        QFETCH(QByteArray, attributes);
        QFETCH(std::vector<double>, bulges);
        HblRead read = open(withPath(attributes));
        QCOMPARE(codeOf(read), str("accepted"));
        QCOMPARE(codes(read), QStringList{str("repaired_arcs")});
        QVERIFY(read.notes.front().repair);
        QCOMPARE(read.notes.front().objects, std::vector<doc::Id>{str("v1")});
        const auto& pieces = path(read.project, "v1").contours.front().segments();
        QCOMPARE(pieces.size(), bulges.size());
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            const double bulge = pieces[i].kind() == Segment::Kind::Arc ? pieces[i].bulge() : 0.0;
            QVERIFY2(std::abs(bulge - bulges[i]) < 1e-12, qPrintable(QString::number(bulge)));
        }
        Entries again;
        QCOMPARE(saved(read.project, read, again), QString());
        const HblRead second = open(again);
        QVERIFY(second.notes.empty());
        QCOMPARE(unlike(second.project, read.project), QString());
    }

    // ---- Text along a curve

    static QByteArray curveText(const QByteArray& curve) {
        return shaped("curvetext",
                      escaped("{\"text\":\"A\",\"family\":\"F\",\"style\":\"\",\"weight\":400,"
                              "\"italic\":false,\"em\":1,\"align\":\"left\",\"letter_spacing\":0,"
                              "\"curve\":" +
                              curve +
                              ",\"offset\":0,\"side\":\"right\",\"distance\":-2,"
                              "\"matrix\":[1,0,0,1,0,0]}"));
    }

    // What a newer version keeps beside the curve stays, whatever else changes.
    void unknownOfACurve() {
        const QByteArray curve = "{\"d\":\"M 0 0 L 9 0\",\"a\":[1.0, 2],\"source\":\"\\u0041\"}";
        const Entries entries = withPath(curveText(curve));
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QCOMPARE(codes(read), QStringList{str("unknown_kind")});
        const doc::Path& one = path(read.project, "v1");
        QVERIFY(std::get<doc::CurveTextShape>(one.live).unknownCurve.size() == 2);
        QVERIFY(one.isFromNewer());
        Entries again;
        QCOMPARE(saved(read.project, read, again), QString());
        QVERIFY(again == entries);
        doc::Session session(registry(), read.project);
        QVERIFY(session.run(str("transform.move"),
                            {{str("objects"), str("v1")}, {str("by"), QJsonArray{5, 0}}},
                            doc::Author::Gui));
        QCOMPARE(saved(session.project(), read, again), QString());
        QVERIFY2(entry(again, kSvg).contains(escaped("\"curve\":" + curve)),
                 entry(again, kSvg).constData());
    }

    void arcsOfACurve_data() {
        QTest::addColumn<QByteArray>("curve");
        QTest::addColumn<bool>("isRepaired");
        const QByteArray d = "{\"d\":\"M 0 0 A 1 1 0 0 1 2 0\"";
        QTest::newRow("right") << QByteArray(d + ",\"bulges\":\"1\"}") << false;
        QTest::newRow("none") << QByteArray(d + '}') << true;
        QTest::newRow("empty") << QByteArray(d + ",\"bulges\":\"\"}") << true;
        QTest::newRow("wrong") << QByteArray(d + ",\"bulges\":\"-1\"}") << true;
        QTest::newRow("too many") << QByteArray(d + ",\"bulges\":\"1 1\"}") << true;
    }
    void arcsOfACurve() {
        QFETCH(QByteArray, curve);
        QFETCH(bool, isRepaired);
        HblRead read = open(withPath(curveText(curve)));
        QCOMPARE(codeOf(read), str("accepted"));
        QCOMPARE(codes(read), isRepaired ? QStringList{str("repaired_arcs")} : QStringList{});
        const auto& shape = std::get<doc::CurveTextShape>(path(read.project, "v1").live);
        QCOMPARE(shape.curve.segments().size(), std::size_t(1));
        QVERIFY(std::abs(shape.curve.segments().front().bulge() - 1.0) < 1e-12);
        QCOMPARE(shape.distance, -2.0);
        QVERIFY(shape.side == doc::CurveSide::Right);
        Entries again;
        QCOMPARE(saved(read.project, read, again), QString());
        const HblRead second = open(again);
        QVERIFY(second.notes.empty());
        QCOMPARE(unlike(second.project, read.project), QString());
    }

    void refusedCurves_data() {
        QTest::addColumn<QByteArray>("curve");
        QTest::newRow("no object") << QByteArray("\"M 0 0 L 1 0\"");
        QTest::newRow("no d") << QByteArray("{}");
        QTest::newRow("empty") << QByteArray("{\"d\":\"\"}");
        QTest::newRow("no path") << QByteArray("{\"d\":\"M 0 0 X 1 0\"}");
        QTest::newRow("two") << QByteArray("{\"d\":\"M 0 0 L 1 0 M 0 0 L 1 0\"}");
        QTest::newRow("no length") << QByteArray("{\"d\":\"M 1 0 L 1 0\"}");
        QTest::newRow("too far") << QByteArray("{\"d\":\"M 0 0 L 1.1e9 0\"}");
        QTest::newRow("bulges not text") << QByteArray("{\"d\":\"M 0 0 L 1 0\",\"bulges\":1}");
    }
    void refusedCurves() {
        QFETCH(QByteArray, curve);
        const HblRead read = open(withPath(curveText(curve)));
        QVERIFY(read.error);
        QCOMPARE(read.error->object, QStringLiteral("v1"));
    }

    // ---- Refusals

    void refuses_data() {
        QTest::addColumn<Entries>("entries");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("place");
        const auto row = [](const char* name, const Entries& entries, const char* code,
                            const char* place) {
            QTest::newRow(name) << entries << str(code) << str(place);
        };
        const auto without = [](const char* name) {
            Entries entries = example();
            std::erase_if(entries, [&](const ZipEntry& e) { return e.name == str(name); });
            return entries;
        };
        const char* const invalid = "invalid_project";
        row("nothing at all", {}, "not_hbl", "mimetype");
        row("no mimetype", without("mimetype"), "not_hbl", "mimetype");
        row("other mimetype", changed("mimetype", "hobel", "other"), "not_hbl", "mimetype");
        for (const char* name : {"manifest.json", "project.json", kSheet, kSvg}) {
            row(qPrintable(str("no ") + str(name)), without(name), invalid, name);
            Entries empty = example();
            entry(empty, name) = "";
            row(qPrintable(str("empty ") + str(name)), empty,
                str(name) == str(kSvg) ? "invalid_xml" : "invalid_json", name);
        }

        const auto json = [&](const char* name, const char* entry, const char* from, const char* to,
                              const char* code = "invalid_project") {
            row(name, changed(entry, from, to), code, entry);
        };
        json("major 0", "manifest.json", "\"major\":1", "\"major\":0");
        json("major is a fraction", "manifest.json", "\"major\":1", "\"major\":1.5");
        json("major is a string", "manifest.json", "\"major\":1", "\"major\":\"1\"");
        json("newer major", "manifest.json", "\"major\":1", "\"major\":2", "newer_version");
        json("negative minor", "manifest.json", "\"minor\":0", "\"minor\":-1");
        json("no writer", "manifest.json", "\"writer\"", "\"author\"");
        json("empty version", "manifest.json", "0.1.0", "");
        json("manifest is a list", "manifest.json", "{", "[", "invalid_json");
        json("name is a number", "project.json", "\"Sample\"", "1");
        json("NUL in a name", "project.json", "Sample", "a\\u0000");
        json("other units", "project.json", "\"mm\"", "\"cm\"");
        json("size 0", "project.json", "[100,60]", "[0,60]");
        json("size too large", "project.json", "[100,60]", "[100,1000000.1]");
        json("three sizes", "project.json", "[100,60]", "[100,60,1]");
        json("size below doubles", "project.json", "[100,60]", "[1e-400,60]");
        json("no sheets", "project.json", "[\"s1\"]", "[]");
        json("sheet twice", "project.json", "[\"s1\"]", "[\"s1\",\"s1\"]");
        json("sheet is no id", "project.json", "[\"s1\"]", "[\"../s1\"]");
        json("layer as a sheet", "project.json", "[\"s1\"]", "[\"l1\"]");
        json("sheet id not used yet", "project.json", "\"s\":2", "\"s\":1");
        row("layer id not used yet", changed("project.json", "\"l\":2", "\"l\":1"), invalid,
            kSheet);
        json("next is 0", "project.json", "\"v\":5", "\"v\":0");
        json("no next", "project.json", "\"next\"", "\"nest\"");
        json("member twice", "project.json", "\"units\"", "\"name\":\"\",\"units\"",
             "invalid_json");
        json("other sheet", kSheet, "\"id\":\"s1\"", "\"id\":\"s2\"");
        json("active layer missing", kSheet, "\"active\":\"l1\"", "\"active\":\"l2\"");
        json("no layers", kSheet, "\"layers\":[", "\"layers\":[],\"old\":[");
        json("layer is no object", kSheet, "\"layers\":[", "\"layers\":[1,");
        json("small letters in a colour", kSheet, "#704020", "#70402a");
        json("short colour", kSheet, "#704020", "#742");
        json("visible is a number", kSheet, "true", "1");
        json("NUL in a layer name", kSheet, "Cut", "\\u0000");

        const auto svg = [&](const char* name, const char* from, const char* to,
                             const char* code = "invalid_project") {
            row(name, changed(kSvg, from, to), code, kSvg);
        };
        svg("not SVG", "http://www.w3.org/2000/svg", "urn:a", "unsupported");
        svg("root in capitals", "<svg xmlns", "<SVG xmlns", "unsupported");
        svg("h for something else", "urn:hobelcam:1", "urn:hobelcam:2", "unsupported");
        svg("no flip", " transform=\"translate(0 60) scale(1 -1)\"", "", "unsupported");
        svg("other transform", "scale(1 -1)", "scale(2 -2)", "unsupported");
        svg("moved sideways", "translate(0 60)", "translate(1 60)", "unsupported");
        svg("transform of a layer", "<g id=\"l1\"", "<g transform=\"scale(1)\" id=\"l1\"",
            "unsupported");
        svg("transform of a group", "<g id=\"v1\"", "<g transform=\"scale(1)\" id=\"v1\"",
            "unsupported");
        svg("transform of a path", "<path id=\"v4\"", "<path transform=\"scale(1)\" id=\"v4\"",
            "unsupported");
        svg("unlisted layer", "id=\"l1\"", "id=\"l2\"");
        svg("layer without id", "id=\"l1\" ", "");
        svg("second wrapper", "</svg>", "<g/></svg>", "unsupported");
        svg("style sheet", "<g id=\"l1\"", "<style/><g id=\"l1\"", "unsupported");
        svg("rectangle element", "<g id=\"v1\"", "<rect/><g id=\"v1\"", "unsupported");
        svg("path among the layers", "<g id=\"l1\"",
            "<path id=\"v4\" d=\"M 0 0 L 1 1\"/><g id=\"l1\"", "unsupported");
        svg("path of another namespace", "<path id=\"v2\"", "<path xmlns=\"urn:a\" id=\"v2\"",
            "unsupported");
        svg("text", "<g id=\"v1\">", "<g id=\"v1\">a", "unsupported");
        svg("object without id", "id=\"v4\" ", "");
        svg("object id twice", "id=\"v4\"", "id=\"v3\"");
        svg("object id not used yet", "id=\"v4\"", "id=\"v5\"");
        svg("object with a layer id", "id=\"v4\"", "id=\"l4\"");
        svg("id with a zero", "id=\"v4\"", "id=\"v04\"");
        row("layer missing", changed(kSvg, "<g id=\"l1\"", "<g id=\"l1\" x=\"\"/><g id=\"l1\""),
            invalid, kSvg);

        const auto object = [&](const char* name, const QByteArray& lines,
                                const char* code = "invalid_project") {
            row(name, withObjects(lines), code, kSvg);
        };
        object("empty group", "<g id=\"v1\"/>");
        object("child of a path", "<path id=\"v1\" d=\"M 0 0 L 1 1\"><title/></path>",
               "unsupported");
        object("no outline", "<path id=\"v1\"/>");
        const auto outline = [&](const char* name, const char* d,
                                 const char* code = "invalid_project") {
            row(name, withPath(QByteArray("d=\"") + d + '"'), code, kSvg);
        };
        outline("empty outline", "");
        outline("only a point", "M 0 0");
        outline("closed point", "M 0 0 Z");
        outline("point before a contour", "M 0 0 M 1 1 L 2 2");
        outline("no M", "L 1 1");
        outline("no M after Z", "M 0 0 L 1 1 Z L 2 2");
        outline("ends early", "M 0 0 L 1");
        outline("word for a number", "M 0 0 L 1 a");
        outline("infinite", "M 0 0 L 1 inf");
        outline("not a number", "M 0 0 L 1 nan");
        outline("hexadecimal", "M 0 0 L 1 0x1");
        outline("too large for a double", "M 0 0 L 1 1e999");
        outline("beyond the range", "M 0 0 L 1 1000000001");
        outline("control point beyond the range", "M 0 0 C 0 0 2e9 0 1 1");
        outline("number too long",
                "M 0 0 L 1 1.00000000000000000000000000000000000000000000000000000000000000000001",
                "limit");
        outline("relative", "M 0 0 l 1 1", "unsupported");
        outline("quadratic", "M 0 0 Q 1 1 2 2", "unsupported");
        outline("commas", "M 0,0 L 1,1");
        outline("no spaces", "M0 0L1 1", "unsupported");
        outline("more points for one command", "M 0 0 L 1 1 2 2", "unsupported");
        outline("elliptic arc", "M 0 0 A 1 2 0 0 1 2 0", "unsupported");
        outline("rotated arc", "M 0 0 A 1 1 30 0 1 2 0", "unsupported");
        outline("radius 0", "M 0 0 A 0 0 0 0 1 2 0");
        outline("negative radius", "M 0 0 A -1 -1 0 0 1 2 0");
        outline("flag 2", "M 0 0 A 1 1 0 0 2 2 0");
        outline("arc to its start", "M 0 0 A 1 1 0 0 1 0 0");
        // Its square is endless, unless sums are rounded towards zero.
        if (hobel::test::roundsToNearest())
            outline("huge arc", "M 0 0 A 1e300 1e300 0 1 1 1 0");

        const auto params = [&](const char* name, const QByteArray& kind, const QByteArray& members,
                                const char* code = "invalid_project") {
            row(name, withPath(shaped(kind, escaped(members))), code, kSvg);
        };
        row("kind alone", withPath(kBox + " h:kind=\"rectangle\""), invalid, kSvg);
        row("parameters alone", withPath(kBox + " h:params=\"{}\""), invalid, kSvg);
        params("empty kind", "", "{\"matrix\":[1,0,0,1,0,0]}");
        params("parameters are a list", "rectangle", "[]");
        params("parameters of an unknown kind are a list", "spiral", "[]");
        params("parameters are not JSON", "rectangle", "{", "invalid_json");
        params("parameters are empty", "rectangle", "{}");
        const QByteArray good =
            "{\"x\":0,\"y\":0,\"width\":2,\"height\":1,\"radius\":0,\"matrix\":[1,0,0,1,0,0]}";
        const auto bad = [&](const char* name, const char* from, const char* to) {
            params(name, "rectangle", QByteArray(good).replace(from, to));
        };
        bad("no matrix", ",\"matrix\":[1,0,0,1,0,0]", "");
        bad("matrix without inverse", "[1,0,0,1,0,0]", "[1,0,0,0,0,0]");
        bad("short matrix", "[1,0,0,1,0,0]", "[1,0,0,1,0]");
        bad("matrix of strings", "[1,0,0,1,0,0]", "[1,0,0,1,0,\"0\"]");
        bad("width 0", "\"width\":2", "\"width\":0");
        bad("width is a string", "\"width\":2", "\"width\":\"2\"");
        bad("radius too large", "\"radius\":0", "\"radius\":0.6");
        params("fraction of a corner", "polygon",
               "{\"cx\":0,\"cy\":0,\"radius\":1,\"vertices\":3.5,\"angle\":0,"
               "\"matrix\":[1,0,0,1,0,0]}");
        params("too many tips", "star",
               "{\"cx\":0,\"cy\":0,\"outer\":2,\"inner\":1,\"tips\":4294967301,\"angle\":0,"
               "\"matrix\":[1,0,0,1,0,0]}");
        // An unknown align does not excuse the other members.
        params("text without a size", "text",
               "{\"text\":\"A\",\"family\":\"F\",\"style\":\"\",\"weight\":400,\"italic\":false,"
               "\"align\":\"justify\",\"letter_spacing\":0,\"line_spacing\":1.2,\"x\":0,\"y\":0,"
               "\"matrix\":[1,0,0,1,0,0]}");
        params("align is a number", "text",
               "{\"text\":\"A\",\"family\":\"F\",\"style\":\"\",\"weight\":400,\"italic\":false,"
               "\"em\":1,\"align\":1,\"letter_spacing\":0,\"line_spacing\":1.2,\"x\":0,\"y\":0,"
               "\"matrix\":[1,0,0,1,0,0]}");

        for (const char* name : {"sheets/s2/sheet.json", "sheets/s2/vectors.svg"}) {
            Entries entries = example();
            entries.push_back({str(name), "{}"});
            row(name, entries, invalid, name);
        }
    }
    void refuses() {
        QFETCH(Entries, entries);
        QFETCH(QString, code);
        QFETCH(QString, place);
        const HblRead read = open(entries);
        QCOMPARE(codeOf(read), code);
        QCOMPARE(read.error->entry, place);
        QVERIFY(!read.error->message.isEmpty());
        QVERIFY(read.project.sheets.empty() && read.notes.empty() && read.preview.isEmpty());
        QCOMPARE(read.newer.has_value(), code == u"newer_version");
    }

    void refusalsNameTheObject() {
        const HblRead read = open(changed(kSvg, "L 60 20", "L 60 x"));
        QCOMPARE(read.error->object, str("v3"));
        Entries entries = example();
        QCOMPARE(*read.error->offset, qint64(entry(entries, kSvg).indexOf("M 40 10 L")));
        const HblRead sheet = open(changed(kSheet, "true", "2"));
        QCOMPARE(sheet.error->object, str("l1"));
        QCOMPARE(*sheet.error->offset, qint64(entry(entries, kSheet).indexOf("true")));
    }

    void newerVersion() {
        Entries entries = changed("manifest.json", "\"major\":1", "\"major\":2");
        entries = changed("mimetype", "x", "x", entries);
        entry(entries, "project.json") = "?";
        entries.push_back({str("preview.png"), png(20, 10)});
        const HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("newer_version"));
        QCOMPARE(read.newer->major, 2);
        QCOMPARE(read.newer->writer, str("HobelCAM"));
        QCOMPARE(read.newer->version, str("0.1.0"));
        QCOMPARE(read.newer->preview, png(20, 10));
        // Whatever else it says.
        entry(entries, "manifest.json") = "{\"major\":3,\"writer\":[]}";
        entry(entries, "preview.png") = "x";
        const HblRead other = open(entries);
        QCOMPARE(codeOf(other), str("newer_version"));
        QVERIFY(other.newer->writer.isEmpty() && other.newer->preview.isEmpty());
    }

    void previews() {
        const auto accepted = [](const QByteArray& preview) {
            Entries entries = example();
            entries.push_back({str("preview.png"), preview});
            HblRead read = open(entries);
            Entries again;
            if (read.error || !saved(read.project, read, again).isEmpty() || again != entries)
                return str("broken");
            return read.preview.isEmpty() ? codes(read).join(u' ') : str("shown");
        };
        QCOMPARE(accepted(png(2048, 2048)), str("shown"));
        QCOMPARE(accepted(png(2049, 1)), str("invalid_preview"));
        QCOMPARE(accepted(png(1, 0)), str("invalid_preview"));
        QCOMPARE(accepted("GIF89a"), str("invalid_preview"));
        QCOMPARE(accepted(png(1, 1).first(20)), str("invalid_preview"));
        QCOMPARE(accepted({}), str("invalid_preview"));
    }

    void limits() {
        const auto groups = [](int depth) {
            QByteArray lines;
            for (int i = 1; i <= depth; ++i)
                lines += "<g id=\"v" + QByteArray::number(i) + "\">";
            lines += "<path id=\"v99\" d=\"M 0 0 L 1 1\"/>";
            for (int i = 1; i <= depth; ++i)
                lines += "</g>";
            return changed("project.json", "\"v\":5", "\"v\":100", withObjects(lines));
        };
        QCOMPARE(codeOf(open(groups(32))), str("accepted"));
        const HblRead deep = open(groups(33));
        QCOMPARE(codeOf(deep), str("limit"));
        QCOMPARE(deep.error->object, str("v33"));
        QCOMPARE(*deep.error->measured, 33);

        const auto params = [](qsizetype size) {
            const QByteArray begin = "{&quot;a&quot;:&quot;";
            const QByteArray end = "&quot;,&quot;matrix&quot;:[1,0,0,1,0,0]}";
            return withPath(
                shaped("spiral", begin + QByteArray(size - begin.size() - end.size(), 'x') + end));
        };
        QCOMPARE(codeOf(open(params(qsizetype(1) << 20))), str("accepted"));
        const HblRead large = open(params((qsizetype(1) << 20) + 1));
        QCOMPARE(codeOf(large), str("limit"));
        QCOMPARE(large.error->object, str("v1"));

        const auto number = [](qsizetype size) {
            return withPath("d=\"M 0 0 L 0." + QByteArray(size - 3, '0') + "1 1\"");
        };
        QCOMPARE(codeOf(open(number(64))), str("accepted"));
        const HblRead longer = open(number(65));
        QCOMPARE(codeOf(longer), str("limit"));
        QCOMPARE(longer.error->object, str("v1"));
        QCOMPARE(*longer.error->measured, 65);
        QCOMPARE(*longer.error->allowed, 64);

        QByteArray ids;
        for (int i = 1; i <= 1025; ++i)
            ids += ",\"s" + QByteArray::number(i) + '"';
        const HblRead sheets = open(changed("project.json", "\"s1\"", ids.sliced(1)));
        QCOMPARE(codeOf(sheets), str("limit"));
        QCOMPARE(*sheets.error->allowed, 1024);

        QByteArray layers;
        for (int i = 1; i <= 65537; ++i)
            layers += ",{\"id\":\"l" + QByteArray::number(i) +
                      "\",\"name\":\"\",\"colour\":\"#000000\",\"visible\":true,\"locked\":false}";
        Entries many = changed("project.json", "\"l\":2", "\"l\":70000");
        QByteArray& sheet = entry(many, kSheet);
        sheet =
            sheet.first(sheet.indexOf('[', sheet.indexOf("layers")) + 1) + layers.sliced(1) + "]}";
        QCOMPARE(codeOf(open(many)), str("limit"));
    }

    void mostObjectsAndSegments() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Millions of segments and objects take minutes under the sanitizer");
#endif
        // 16 MiB is not enough for 4,000,001 segments in one outline.
        QByteArray d = "d=\"M 0 0";
        for (int i = 0; i < 1000001; ++i)
            d += i % 2 ? " L 0 0" : " L 1 0";
        QByteArray lines;
        for (int i = 1; i <= 4; ++i)
            lines += "<path id=\"v" + QByteArray::number(i) + "\" " + d + "\"/>\n";
        const HblRead segments = open(withObjects(lines));
        QCOMPARE(codeOf(segments), str("limit"));
        QCOMPARE(segments.error->object, str("v4"));
        QCOMPARE(*segments.error->allowed, 4000000);

        lines.clear();
        for (int i = 1; i <= 1000001; ++i)
            lines += "<path id=\"v" + QByteArray::number(i) + "\" d=\"M 0 0 L 1 1\"/>\n";
        const HblRead objects =
            open(changed("project.json", "\"v\":5", "\"v\":2000000", withObjects(lines)));
        QCOMPARE(codeOf(objects), str("limit"));
        QCOMPARE(*objects.error->measured, 1000001);
    }

    // It opens, but there is no room for the parts that saving has to add.
    void readOnly() {
        Entries entries = example();
        for (int i = 0; i < 4; ++i)
            entries.push_back({str("big%1").arg(i), QByteArray(qsizetype(128) << 20, 'x')});
        const HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(read.readOnly);
        QCOMPARE(read.readOnly->code, str("limit"));
        QVERIFY(!read.project.sheets.empty());
    }

    // ---- Everything together

    // Any project comes back as it was, and so do its bytes.
    void roundTrip() {
        std::mt19937 random(11);
        const auto real = [&](double limit) {
            return std::uniform_real_distribution(-limit, limit)(random);
        };
        const auto contour = [&] {
            std::vector<Segment> pieces;
            geom::Vec2 at{real(1000), real(1000)};
            const geom::Vec2 start = at;
            const int count = 1 + int(random() % 6);
            for (int i = 0; i < count; ++i) {
                const geom::Vec2 to{real(1000), real(1e6)};
                switch (random() % 3) {
                case 0:
                    pieces.push_back(Segment::line(at, to));
                    break;
                case 1:
                    pieces.push_back(Segment::arc(at, to, real(1)));
                    break;
                default:
                    pieces.push_back(
                        Segment::cubic(at, {real(10), real(1e-5)}, {real(1e8), real(1)}, to));
                }
                at = to;
            }
            const bool closed = random() % 2;
            if (closed)
                pieces.push_back(Segment::line(at, start));
            return *geom::Contour::fromSegments(std::move(pieces), closed);
        };
        const auto text = [&] {
            const QStringList parts{str("a"), str("\"<&>'"),           str("\n\t"),    str("\\"),
                                    str(" "), str("\xF0\x9F\x98\x80"), str("\xC3\xA4")};
            QString made;
            for (auto i = random() % 5; i > 0; --i)
                made += parts[qsizetype(random() % std::size_t(parts.size()))];
            return made;
        };
        const auto newShape = [&]() -> doc::Live {
            const double size = 1.0 + std::abs(real(50));
            switch (random() % 7) {
            case 0:
                return doc::RectangleShape{real(9), real(9), size, size, 0.5 * size};
            case 1:
                return doc::EllipseShape{real(9), real(9), size, 1.0};
            case 2:
                return doc::PolygonShape{real(9), real(9), size, 3 + int(random() % 9), real(360)};
            case 3:
                return doc::StarShape{real(9), real(9), 2 * size, size, 5, real(360)};
            case 4: {
                doc::TextShape shape;
                shape.text = text();
                shape.family = u'F' + text();
                shape.style = text();
                shape.em = size;
                shape.align = random() % 2 ? doc::TextAlign::Center : doc::TextAlign::Right;
                shape.letterSpacing = std::abs(real(1));
                return shape;
            }
            case 5:
                return doc::UnknownShape{
                    str("spiral"),
                    {{str("z"), "[1, 2.0]"}, {str("matrix"), "[1,0,0,1,0,0]"}, {str("a"), "\"&\""}},
                    true};
            default:
                return {};
            }
        };
        for (int round = 0; round < 60; ++round) {
            doc::Project project = test::emptyProject();
            HblRead read;
            for (int step = 0; step < 30; ++step) {
                test::randomEdit(project, random);
                const auto ids = test::objectIds(project);
                if (!ids.empty() && random() % 2) {
                    auto object = *doc::findObject(project, ids[random() % ids.size()])->object;
                    if (auto* path = std::get_if<doc::Path>(&object.content)) {
                        path->contours.assign(1 + random() % 2, contour());
                        path->live = newShape();
                        const bool live = !std::holds_alternative<std::monostate>(path->live);
                        path->matrix = live ? geom::Transform{1.5, real(1), 0, 2, real(100), 0}
                                            : geom::Transform{};
                        path->unknownParams.clear();
                        if (live && !std::holds_alternative<doc::UnknownShape>(path->live) &&
                            random() % 4 == 0)
                            path->unknownParams = {{str("new"), "{\"a\" : \"<\"}"}};
                    }
                    object.unknown = {{QString(), str("note"), text(), {}}};
                    if (random() % 2)
                        object.unknown.push_back({str("urn:x"), str("y"), text(), str("p")});
                    doc::replaceObject(project, std::make_shared<const doc::Object>(object));
                }
            }
            const HblEntries first = hblEntries(project, kWriter);
            QVERIFY2(!first.error, first.error ? qPrintable(first.error->message) : "");
            read = open(first.entries);
            QVERIFY2(!read.error, read.error ? qPrintable(read.error->message) : "");
            QVERIFY(!read.readOnly);
            QVERIFY(std::ranges::none_of(read.notes, &HblNote::repair));
            QCOMPARE(unlike(read.project, project), QString());
            const HblEntries second = hblEntries(read.project, kWriter);
            QVERIFY(second.entries == first.entries);

            // Edits after opening, saved with the bytes that were kept.
            doc::Project edited = read.project;
            for (int step = 0; step < 3; ++step)
                test::randomEdit(edited, random);
            const HblEntries kept = hblEntries(edited, kWriter, {}, read.sizes);
            QVERIFY(!kept.error);
            QVERIFY(kept.entries == hblEntries(edited, kWriter).entries);
        }
    }

    // Damaged files are refused, or open to a sound project that can be saved and opened.
    void damage() {
        std::mt19937 random(5);
        Entries good =
            withObjects("<g id=\"v1\"><path id=\"v2\" d=\"M 1 0 A 1 1 0 0 1 0 1 L 0 0 Z\" "
                        "h:bulges=\"0.41421356237309503\"/></g>"
                        "<path id=\"v3\" " +
                        shaped("rectangle", rectangle()) +
                        "/>"
                        "<path id=\"v4\" " +
                        shaped("spiral", rectangle("\"b\":[1,2]")) + " a=\"b\"/>");
        const QByteArray pieces = "0123456789.-+eE \"'<>/=&;:,{}[]MLCAZhvsl#\n";
        int opened = 0;
        for (int round = 0; round < 30000; ++round) {
            Entries entries = good;
            for (int i = 0; i < 1 + round % 3; ++i) {
                QByteArray& bytes = entries[1 + random() % (entries.size() - 1)].bytes;
                const auto at = qsizetype(random() % std::size_t(bytes.size()));
                const char piece = pieces[qsizetype(random() % std::size_t(pieces.size()))];
                switch (random() % 4) {
                case 0:
                    bytes[at] = piece;
                    break;
                case 1:
                    bytes.insert(at, piece);
                    break;
                case 2:
                    bytes.remove(at, qsizetype(1 + random() % 8));
                    break;
                default: // a part twice
                    bytes.insert(at, bytes.sliced(at, std::min(qsizetype(random() % 60),
                                                               bytes.size() - at)));
                }
                if (bytes.isEmpty())
                    bytes = "x";
            }
            HblRead read = open(entries);
            if (read.error) {
                QVERIFY(!read.error->entry.isEmpty() && !read.error->message.isEmpty());
                continue;
            }
            ++opened;
            QVERIFY(doc::problems(read.project).isEmpty());
            QVERIFY(!read.readOnly);
            const HblEntries fresh = hblEntries(read.project, kWriter);
            QVERIFY2(!fresh.error, fresh.error ? qPrintable(fresh.error->message) : "");
            const HblRead again = open(fresh.entries);
            QVERIFY2(!again.error, again.error ? qPrintable(again.error->message) : "");
            QVERIFY(std::ranges::none_of(again.notes, &HblNote::repair));
            QCOMPARE(unlike(again.project, read.project), QString());
        }
        QVERIFY(opened > 1000);
    }
};

HOBEL_TEST_MAIN(TestHblRead)
#include "tst_hbl_read.moc"
