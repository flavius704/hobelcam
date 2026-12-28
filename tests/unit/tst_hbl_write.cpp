// SPDX-License-Identifier: EUPL-1.2
#include "doc/document.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "io/hbl_format.h"
#include "io/hbl_write.h"
#include "support/test_main.h"

#include <QBuffer>
#include <QFile>
#include <QXmlStreamReader>

#include <cmath>
#include <functional>
#include <limits>
#include <random>

using namespace hobel;
using namespace hobel::io;

namespace {

const WriterInfo kWriter{QStringLiteral("HobelCAM"), QStringLiteral("0.1.0")};

doc::ObjectPtr object(const QString& id, doc::Path path, doc::Attributes unknown = {}) {
    return std::make_shared<const doc::Object>(
        doc::Object{id, std::move(path), std::move(unknown)});
}

doc::Path pathOf(std::vector<geom::Contour> contours) {
    doc::Path path;
    path.contours = std::move(contours);
    return path;
}

geom::Contour box(double x, double y, double width, double height) {
    return *geom::ContourBuilder({x, y})
                .lineTo({x + width, y})
                .lineTo({x + width, y + height})
                .lineTo({x, y + height})
                .close();
}

doc::Path live(doc::Live shape) {
    doc::Path path = pathOf({box(0, 0, 1, 1)});
    path.live = std::move(shape);
    return path;
}

// One sheet s1 of 600 x 400 mm with one layer l1 that holds the objects.
doc::Project projectWith(std::vector<doc::ObjectPtr> objects) {
    doc::Project project = test::emptyProject();
    project.next.object = 100;
    project.sheets = {test::sheet(
        QStringLiteral("s1"), QStringLiteral("Sheet 1"),
        {test::layer(QStringLiteral("l1"), QStringLiteral("Layer 1"), std::move(objects))})};
    return project;
}

template <typename Edit> void editSheet(doc::Project& project, Edit edit) {
    auto sheet = std::make_shared<doc::Sheet>(*project.sheets.front());
    edit(*sheet);
    project.sheets.front() = std::move(sheet);
}
template <typename Edit> void editLayer(doc::Project& project, Edit edit) {
    editSheet(project, [&](doc::Sheet& sheet) {
        auto layer = std::make_shared<doc::Layer>(*sheet.layers.front());
        edit(*layer);
        sheet.layers.front() = std::move(layer);
    });
}

QByteArray entry(const HblEntries& entries, const char* name) {
    for (const ZipEntry& entry : entries.entries)
        if (entry.name == QLatin1String(name))
            return entry.bytes;
    return {};
}

QStringList names(const HblEntries& entries) {
    QStringList names;
    for (const ZipEntry& entry : entries.entries)
        names << entry.name;
    return names;
}

// The line of vectors.svg with the id, without its indentation.
QByteArray lineOf(const HblEntries& entries, const char* id) {
    const QByteArray start = QByteArray(" id=\"") + id + '"';
    for (const QByteArray& line : entry(entries, "sheets/s1/vectors.svg").split('\n'))
        if (line.contains(start))
            return line.trimmed();
    return {};
}

QByteArray pathLine(doc::Path path, doc::Attributes unknown = {}) {
    const HblEntries entries = hblEntries(
        projectWith({object(QStringLiteral("v1"), std::move(path), std::move(unknown))}), kWriter);
    if (entries.error)
        return entries.error->code.toUtf8() + ": " + entries.error->message.toUtf8();
    return lineOf(entries, "v1");
}

QByteArray unescaped(QByteArray text) {
    return text.replace("&quot;", "\"")
        .replace("&lt;", "<")
        .replace("&#10;", "\n")
        .replace("&amp;", "&");
}

// The example of docs/hbl-format.md, but for its style.
doc::CurveTextShape halfRound() {
    doc::CurveTextShape shape{*geom::ContourBuilder({0, 0}).arcTo({100, 0}, -1.0).open()};
    shape.text = QStringLiteral("HOBEL");
    shape.family = QStringLiteral("Example");
    shape.em = 10;
    shape.align = doc::TextAlign::Center;
    shape.distance = 2;
    return shape;
}

doc::Attribute declaration(const char* prefix, const char* uri) {
    return {QLatin1String(doc::kXmlnsNamespace), QLatin1String(prefix), QLatin1String(uri)};
}

} // namespace

class TestHblWrite : public QObject {
    Q_OBJECT

private slots:
    // The complete example of docs/hbl-format.md.
    void formatExample() {
        doc::Project project;
        project.name = QStringLiteral("Sample");
        project.defaultSize = {100, 60};
        project.next = {2, 2, 5};
        const auto rounded = geom::ContourBuilder({10, 10})
                                 .lineTo({30, 10})
                                 .arcTo({30, 20}, 1.0)
                                 .lineTo({10, 20})
                                 .close();
        doc::Path rectangle = pathOf({box(40, 10, 20, 10)});
        rectangle.live = doc::RectangleShape{40, 10, 20, 10, 0};
        doc::Path text = pathOf({box(70, 10, 2, 8)});
        doc::TextShape shape;
        shape.text = QStringLiteral("I");
        shape.family = QStringLiteral("Example");
        shape.style = QStringLiteral("Regular");
        shape.em = 10;
        shape.x = 70;
        shape.y = 10;
        text.live = shape;
        doc::Layer layer;
        layer.id = QStringLiteral("l1");
        layer.name = QStringLiteral("Cut");
        layer.colour = {0x70, 0x40, 0x20};
        layer.objects = {
            test::group(QStringLiteral("v1"), {object(QStringLiteral("v2"), pathOf({*rounded})),
                                               object(QStringLiteral("v3"), rectangle)}),
            object(QStringLiteral("v4"), text)};
        doc::Sheet sheet;
        sheet.id = QStringLiteral("s1");
        sheet.name = QStringLiteral("Front");
        sheet.size = {100, 60};
        sheet.activeLayer = layer.id;
        sheet.layers = {std::make_shared<const doc::Layer>(layer)};
        project.sheets = {std::make_shared<const doc::Sheet>(sheet)};

        const HblEntries entries = hblEntries(project, kWriter);
        QVERIFY(!entries.error);
        const QStringList expected = {QStringLiteral("mimetype"), QStringLiteral("manifest.json"),
                                      QStringLiteral("project.json"),
                                      QStringLiteral("sheets/s1/sheet.json"),
                                      QStringLiteral("sheets/s1/vectors.svg")};
        QCOMPARE(names(entries), expected);
        for (const ZipEntry& entry : entries.entries) {
            QFile file(QStringLiteral(HOBEL_TEST_DATA "/hbl-example/") + entry.name);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(entry.bytes, file.readAll());
        }
        QBuffer archive;
        QVERIFY(archive.open(QIODevice::WriteOnly));
        QVERIFY(!writeZip(archive, entries.entries, hblLimits()));
    }

    void parametersOfEveryKind() {
        const auto parameters = [](const doc::Live& shape) {
            const QByteArray line = unescaped(pathLine(live(shape)));
            return line.sliced(std::max(qsizetype(0), line.indexOf(" h:kind")));
        };
        QCOMPARE(parameters(doc::RectangleShape{-1.5, 2, 30, 20, 10}),
                 " h:kind=\"rectangle\" h:params=\"{\"x\":-1.5,\"y\":2,\"width\":30,\"height\":20,"
                 "\"radius\":10,\"matrix\":[1,0,0,1,0,0]}\"/>");
        QCOMPARE(parameters(doc::EllipseShape{1, 2, 3, 4}),
                 " h:kind=\"ellipse\" h:params=\"{\"cx\":1,\"cy\":2,\"rx\":3,\"ry\":4,"
                 "\"matrix\":[1,0,0,1,0,0]}\"/>");
        QCOMPARE(parameters(doc::PolygonShape{1, 2, 3, 6, 90}),
                 " h:kind=\"polygon\" h:params=\"{\"cx\":1,\"cy\":2,\"radius\":3,\"vertices\":6,"
                 "\"angle\":90,\"matrix\":[1,0,0,1,0,0]}\"/>");
        QCOMPARE(parameters(doc::StarShape{1, 2, 4, 3, 5, -0.0}),
                 " h:kind=\"star\" h:params=\"{\"cx\":1,\"cy\":2,\"outer\":4,\"inner\":3,"
                 "\"tips\":5,\"angle\":0,\"matrix\":[1,0,0,1,0,0]}\"/>");
        doc::TextShape text;
        text.text = QStringLiteral("a<b\n&\u00e9");
        text.family = QStringLiteral("F");
        text.weight = 700;
        text.italic = true;
        text.em = 0.1;
        text.align = doc::TextAlign::Center;
        text.letterSpacing = -0.05;
        QCOMPARE(parameters(text),
                 " h:kind=\"text\" h:params=\"{\"text\":\"a<b\\u000a&\u00e9\",\"family\":\"F\","
                 "\"style\":\"\",\"weight\":700,\"italic\":true,\"em\":0.1,\"align\":\"center\","
                 "\"letter_spacing\":-0.05,\"line_spacing\":1.2,\"x\":0,\"y\":0,"
                 "\"matrix\":[1,0,0,1,0,0]}\"/>");
        // The example of the format's text along a curve.
        doc::CurveTextShape curved = halfRound();
        curved.style = QStringLiteral("Regular");
        QCOMPARE(parameters(curved),
                 " h:kind=\"curvetext\" h:params=\"{\"text\":\"HOBEL\",\"family\":\"Example\","
                 "\"style\":\"Regular\",\"weight\":400,\"italic\":false,\"em\":10,"
                 "\"align\":\"center\",\"letter_spacing\":0,"
                 "\"curve\":{\"d\":\"M 0 0 A 50 50 0 0 0 100 0\",\"bulges\":\"-1\"},"
                 "\"offset\":0,\"side\":\"left\",\"distance\":2,\"matrix\":[1,0,0,1,0,0]}\"/>");
    }

    void refusedMembersOfACurve() {
        for (const auto& [name, json] : std::vector<std::pair<const char*, QByteArray>>{
                 {"d", "1"},
                 {"bulges", "1"},
                 {"a", "1."},
                 {"a", "\"\xEF\xBF\xBF\""},
                 {"a", QByteArray(63, '[') + QByteArray(63, ']')}}) {
            doc::CurveTextShape shape = halfRound();
            shape.unknownCurve = {{QString::fromLatin1(name), json}};
            QVERIFY2(pathLine(live(shape)).startsWith("invalid_project"), json.constData());
        }
        doc::CurveTextShape shape = halfRound();
        shape.unknownCurve = {{QStringLiteral("a"), QByteArray(62, '[') + QByteArray(62, ']')}};
        QVERIFY(pathLine(live(shape)).startsWith("<path"));
    }

    void contours() {
        const auto line = geom::ContourBuilder({0, -0.0}).lineTo({0.1, 1e-7}).open();
        const auto cubic = geom::ContourBuilder({1, 2}).cubicTo({3, 4}, {5, 6}, {1, 2}).open();
        const auto arc = geom::ContourBuilder({0, 0}).arcTo({10, 0}, -0.5).open();
        QCOMPARE(pathLine(pathOf({*line, box(0, 0, 1, 1)})),
                 "<path id=\"v1\" d=\"M 0 0 L 0.1 1e-07 M 0 0 L 1 0 L 1 1 L 0 1 L 0 0 Z\"/>");
        // The ends meet, but nobody closed it.
        QCOMPARE(pathLine(pathOf({*cubic})), "<path id=\"v1\" d=\"M 1 2 C 3 4 5 6 1 2\"/>");
        // r = 10 (1 + 1/4) / (4 / 2)
        QCOMPARE(pathLine(pathOf({*arc, *arc})),
                 "<path id=\"v1\" d=\"M 0 0 A 6.25 6.25 0 0 0 10 0 M 0 0 A 6.25 6.25 0 0 0 10 0\" "
                 "h:bulges=\"-0.5 -0.5\"/>");
    }

    // The format has no arcs of more than a half turn.
    void largeArcsAreSplit() {
        const auto arc = geom::ContourBuilder({0, 0}).arcTo({10, 0}, 1e7).open();
        const QByteArray line = pathLine(pathOf({*arc}));
        QCOMPARE(line.count(" A "), 2);
        QCOMPARE(line.count(" 0 0 1 "), 2);
        const qsizetype at = line.indexOf("h:bulges=\"") + 10;
        const QList<QByteArray> bulges = line.sliced(at, line.lastIndexOf('"') - at).split(' ');
        QCOMPARE(bulges.size(), 2);
        for (const QByteArray& bulge : bulges) {
            QVERIFY(bulge.toDouble() <= 1.0);
            QVERIFY(bulge.toDouble() > 0.99);
        }
    }

    void hiddenAndEmpty() {
        doc::Project project = projectWith({});
        editLayer(project, [](doc::Layer& layer) {
            layer.visible = false;
            layer.locked = true;
            layer.colour = {0, 0xAB, 1};
        });
        const HblEntries entries = hblEntries(project, kWriter);
        QCOMPARE(lineOf(entries, "l1"), "<g id=\"l1\" stroke=\"#00AB01\" display=\"none\"/>");
        QVERIFY(entry(entries, "sheets/s1/sheet.json")
                    .contains("\"colour\":\"#00AB01\",\"visible\":false,\"locked\":true}]}\n"));
    }

    void unknownMembers() {
        doc::Path path = live(doc::EllipseShape{0, 0, 1, 1});
        path.unknownParams = {{QStringLiteral("skew"), "1.50"}, {QStringLiteral("a"), "[ 1 ]"}};
        doc::Project project = projectWith({object(QStringLiteral("v1"), path)});
        editLayer(project, [](doc::Layer& layer) {
            layer.unknown = {{QStringLiteral("feed"), "{\"b\":1,\"a\":2}"}};
        });
        editSheet(project,
                  [](doc::Sheet& sheet) { sheet.unknown = {{QStringLiteral("z"), "null"}}; });
        project.minorVersion = 3;
        project.unknown = {{QStringLiteral("p"), "1e2"}};
        project.unknownNext = {{QStringLiteral("t"), "7"}};
        project.unknownManifest = {{QStringLiteral("m"), "\"\\u0041\""}};
        const HblEntries entries = hblEntries(project, kWriter);
        QVERIFY(!entries.error);
        QCOMPARE(entry(entries, "manifest.json"),
                 "{\"major\":1,\"minor\":3,\"writer\":\"HobelCAM\",\"version\":\"0.1.0\","
                 "\"m\":\"\\u0041\"}\n");
        QCOMPARE(entry(entries, "project.json"),
                 "{\"name\":\"Test\",\"units\":\"mm\",\"size\":[600,400],\"sheets\":[\"s1\"],"
                 "\"next\":{\"s\":2,\"l\":2,\"v\":100,\"t\":7},\"p\":1e2}\n");
        QCOMPARE(entry(entries, "sheets/s1/sheet.json"),
                 "{\"id\":\"s1\",\"name\":\"Sheet 1\",\"size\":[600,400],\"active\":\"l1\","
                 "\"layers\":[{\"id\":\"l1\",\"name\":\"Layer 1\",\"colour\":\"#0000FF\","
                 "\"visible\":true,\"locked\":false,\"feed\":{\"b\":1,\"a\":2}}],\"z\":null}\n");
        QVERIFY(unescaped(lineOf(entries, "v1"))
                    .endsWith("\"matrix\":[1,0,0,1,0,0],\"a\":[ 1 ],\"skew\":1.50}\"/>"));
    }

    void unknownAttributes() {
        const doc::Attributes attributes = {{QStringLiteral("urn:b"), QStringLiteral("x"),
                                             QStringLiteral("a&\"<>\t"), QStringLiteral("q")},
                                            {QStringLiteral("urn:a"), QStringLiteral("y"),
                                             QStringLiteral("2"), QStringLiteral("z")},
                                            {{}, QStringLiteral("class"), QStringLiteral("1")},
                                            {QStringLiteral("urn:hobelcam:1"),
                                             QStringLiteral("new"), QStringLiteral("3"),
                                             QStringLiteral("h")},
                                            declaration("q", "urn:b"),
                                            declaration("only", "urn:c")};
        const QByteArray expected =
            " xmlns:only=\"urn:c\" xmlns:q=\"urn:b\" xmlns:z=\"urn:a\" class=\"1\" z:y=\"2\" "
            "q:x=\"a&amp;&quot;&lt;>&#9;\" h:new=\"3\"";
        doc::Project project =
            projectWith({object(QStringLiteral("v1"), pathOf({box(0, 0, 1, 1)}), attributes)});
        editLayer(project, [&](doc::Layer& layer) { layer.unknownAttributes = attributes; });
        editSheet(project, [&](doc::Sheet& sheet) {
            sheet.rootAttributes = attributes;
            sheet.wrapperAttributes = attributes;
        });
        const HblEntries entries = hblEntries(project, kWriter);
        QVERIFY(!entries.error);
        const QByteArray svg = entry(entries, "sheets/s1/vectors.svg");
        QVERIFY(svg.contains(" viewBox=\"0 0 600 400\"" + expected + ">\n"));
        QVERIFY(svg.contains(" stroke-width=\"0.1\"" + expected + ">\n"));
        QVERIFY(svg.contains(" stroke=\"#0000FF\"" + expected + ">\n"));
        QVERIFY(svg.contains(" Z\"" + expected + "/>\n"));

        // Another reader sees the same names and values.
        QXmlStreamReader reader(svg);
        int elements = 0;
        while (!reader.atEnd()) {
            if (reader.readNext() != QXmlStreamReader::StartElement)
                continue;
            ++elements;
            for (const doc::Attribute& attribute : attributes)
                if (attribute.namespaceUri != QLatin1String(doc::kXmlnsNamespace))
                    QCOMPARE(reader.attributes().value(attribute.namespaceUri, attribute.name),
                             attribute.value);
        }
        QVERIFY2(!reader.hasError(), qPrintable(reader.errorString()));
        QCOMPARE(elements, 4);
    }

    void refusedAttributes_data() {
        QTest::addColumn<QString>("uri");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("prefix");
        QTest::addColumn<QString>("value");
        const QString xmlns = QLatin1String(doc::kXmlnsNamespace);
        const QString ours = QLatin1String(kHobelNamespace);
        const QString one = QStringLiteral("1");
        const QString p = QStringLiteral("p");
        const QString h = QStringLiteral("h");
        const QString urn = QStringLiteral("urn:x");
        QTest::newRow("known") << QString() << QStringLiteral("d") << QString() << one;
        QTest::newRow("known h") << ours << QStringLiteral("kind") << h << one;
        QTest::newRow("known, other prefix") << ours << QStringLiteral("kind") << p << one;
        QTest::newRow("no name") << QString() << QString() << QString() << one;
        QTest::newRow("bad name") << QString() << QStringLiteral("a b") << QString() << one;
        QTest::newRow("digit first") << QString() << QStringLiteral("1a") << QString() << one;
        QTest::newRow("colon") << QString() << QStringLiteral("a:b") << QString() << one;
        QTest::newRow("xmlns") << QString() << QStringLiteral("xmlns") << QString() << urn;
        QTest::newRow("prefix without uri") << QString() << QStringLiteral("a") << p << one;
        QTest::newRow("uri without prefix") << urn << QStringLiteral("a") << QString() << one;
        QTest::newRow("bad prefix") << urn << QStringLiteral("a") << QStringLiteral("p q") << one;
        QTest::newRow("our prefix") << urn << QStringLiteral("a") << h << one;
        QTest::newRow("xml prefix") << urn << QStringLiteral("a") << QStringLiteral("xml") << one;
        QTest::newRow("control") << QString() << QStringLiteral("a") << QString()
                                 << QString(QChar(1));
        QTest::newRow("noncharacter")
            << QString() << QStringLiteral("a") << QString() << QString(QChar(0xFFFE));
        QTest::newRow("surrogate")
            << QString() << QStringLiteral("a") << QString() << QString(QChar(0xD800));
        QTest::newRow("declares default") << xmlns << QString() << QString() << urn;
        QTest::newRow("declares nothing") << xmlns << p << QString() << QString();
        QTest::newRow("declares h") << xmlns << h << QString() << urn;
        QTest::newRow("declares xml") << xmlns << QStringLiteral("xml") << QString() << urn;
    }
    void refusedAttributes() {
        QFETCH(QString, uri);
        QFETCH(QString, name);
        QFETCH(QString, prefix);
        QFETCH(QString, value);
        const HblEntries entries =
            hblEntries(projectWith({object(QStringLiteral("v7"), pathOf({box(0, 0, 1, 1)}),
                                           {{uri, name, value, prefix}})}),
                       kWriter);
        QVERIFY(entries.error);
        QCOMPARE(entries.error->code, QStringLiteral("invalid_project"));
        QCOMPARE(entries.error->entry, QStringLiteral("sheets/s1/vectors.svg"));
        QCOMPARE(entries.error->object, QStringLiteral("v7"));
        QVERIFY(entries.entries.empty());
    }

    void conflictingAttributes() {
        const auto refused = [](const doc::Attributes& attributes) {
            return pathLine(pathOf({box(0, 0, 1, 1)}), attributes).startsWith("invalid_project");
        };
        const doc::Attribute a{
            QStringLiteral("urn:a"), QStringLiteral("x"), {}, QStringLiteral("p")};
        doc::Attribute b = a;
        QVERIFY(refused({a, b}));
        b.prefix = QStringLiteral("q"); // still the same attribute
        QVERIFY(refused({a, b}));
        b = a;
        b.namespaceUri = QStringLiteral("urn:b"); // one prefix, two namespaces
        QVERIFY(refused({a, b}));
        QVERIFY(refused({a, declaration("p", "urn:b")}));
        QVERIFY(refused({declaration("p", "urn:b"), declaration("p", "urn:b")}));
        QVERIFY(!refused({a, declaration("p", "urn:a")}));
    }

    void refusedMembers_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("json");
        QTest::newRow("known") << QStringLiteral("rx") << QByteArray("1");
        QTest::newRow("matrix") << QStringLiteral("matrix") << QByteArray("1");
        QTest::newRow("empty") << QStringLiteral("a") << QByteArray();
        QTest::newRow("not JSON") << QStringLiteral("a") << QByteArray("1.");
        QTest::newRow("two values") << QStringLiteral("a") << QByteArray("1,\"b\":2");
        QTest::newRow("closes") << QStringLiteral("a") << QByteArray("1],[2");
        QTest::newRow("space around") << QStringLiteral("a") << QByteArray(" 1");
        QTest::newRow("not for XML") << QStringLiteral("a") << QByteArray("\"\xEF\xBF\xBF\"");
        QTest::newRow("too deep") << QStringLiteral("a")
                                  << QByteArray(QByteArray(64, '[') + QByteArray(64, ']'));
    }
    void refusedMembers() {
        QFETCH(QString, name);
        QFETCH(QByteArray, json);
        doc::Path path = live(doc::EllipseShape{0, 0, 1, 1});
        path.unknownParams = {{name, json}};
        QVERIFY(pathLine(path).startsWith("invalid_project"));
        path.unknownParams = {{QStringLiteral("a"), QByteArray(63, '[') + QByteArray(63, ']')}};
        QVERIFY(pathLine(path).startsWith("<path"));
    }

    void refusedValues_data() {
        QTest::addColumn<std::function<void(doc::Path&)>>("edit");
        const auto row = [](const char* name, std::function<void(doc::Path&)> edit) {
            QTest::newRow(name) << std::move(edit);
        };
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double infinity = std::numeric_limits<double>::infinity();
        const auto shape = [&row](const char* name, doc::Live live) {
            row(name, [live](doc::Path& path) { path.live = live; });
        };
        shape("width 0", doc::RectangleShape{0, 0, 0, 1, 0});
        shape("width too large", doc::RectangleShape{0, 0, 1.1e9, 1, 0});
        shape("radius", doc::RectangleShape{0, 0, 2, 1, 0.6});
        shape("radius below 0", doc::RectangleShape{0, 0, 2, 1, -0.1});
        shape("x", doc::RectangleShape{nan, 0, 2, 1, 0});
        shape("rx", doc::EllipseShape{0, 0, -1, 1});
        shape("cy", doc::EllipseShape{0, infinity, 1, 1});
        shape("vertices", doc::PolygonShape{0, 0, 1, 2, 0});
        shape("many vertices", doc::PolygonShape{0, 0, 1, 10001, 0});
        shape("angle", doc::PolygonShape{0, 0, 1, 3, nan});
        shape("inner", doc::StarShape{0, 0, 1, 1, 5, 0});
        shape("tips", doc::StarShape{0, 0, 2, 1, 2, 0});
        const auto text = [&shape](const char* name, const auto& edit) {
            doc::TextShape valid;
            valid.text = QStringLiteral("a");
            valid.family = QStringLiteral("F");
            valid.em = 1;
            edit(valid);
            shape(name, valid);
        };
        text("CR", [](doc::TextShape& t) { t.text = QStringLiteral("a\r\n"); });
        text("surrogate", [](doc::TextShape& t) { t.text = QString(QChar(0xDC00)); });
        text("family", [](doc::TextShape& t) { t.family.clear(); });
        text("weight", [](doc::TextShape& t) { t.weight = 1001; });
        text("em", [](doc::TextShape& t) { t.em = 0; });
        text("letter spacing", [](doc::TextShape& t) { t.letterSpacing = -1.1; });
        text("line spacing", [](doc::TextShape& t) { t.lineSpacing = 0; });
        text("y", [](doc::TextShape& t) { t.y = 1.1e9; });
        const auto curved = [&shape](const char* name, const auto& edit) {
            doc::CurveTextShape valid = halfRound();
            edit(valid);
            shape(name, valid);
        };
        using OnCurve = doc::CurveTextShape;
        curved("two lines", [](OnCurve& t) { t.text = QStringLiteral("a\nb"); });
        curved("no family", [](OnCurve& t) { t.family.clear(); });
        curved("offset", [nan](OnCurve& t) { t.offset = nan; });
        curved("distance", [](OnCurve& t) { t.distance = -1.1e9; });
        curved("far curve", [](OnCurve& t) {
            t.curve = *geom::ContourBuilder({0, 0}).lineTo({1.1e9, 0}).open();
        });
        curved("no curve",
               [](OnCurve& t) { t.curve = *geom::ContourBuilder({1, 0}).lineTo({1, 0}).open(); });
        row("flat matrix", [](doc::Path& path) {
            path.live = doc::EllipseShape{0, 0, 1, 1};
            path.matrix = {1, 1, 1, 1, 0, 0};
        });
        row("matrix", [nan](doc::Path& path) {
            path.live = doc::EllipseShape{0, 0, 1, 1};
            path.matrix.e = nan;
        });
        row("parameters of nothing",
            [](doc::Path& path) { path.unknownParams = {{QStringLiteral("a"), "1"}}; });
        row("coordinate", [](doc::Path& path) { path.contours = {box(1e9, 0, 1, 1)}; });
        row("control point", [](doc::Path& path) {
            path.contours = {
                *geom::ContourBuilder({0, 0}).cubicTo({0, -1.1e9}, {0, 0}, {1, 1}).open()};
        });
    }
    void refusedValues() {
        QFETCH(std::function<void(doc::Path&)>, edit);
        doc::Path path = pathOf({box(0, 0, 1, 1)});
        edit(path);
        const doc::Project project = projectWith({object(QStringLiteral("v3"), path)});
        const HblEntries entries = hblEntries(project, kWriter);
        QVERIFY(entries.error);
        QCOMPARE(entries.error->code, QStringLiteral("invalid_project"));
        QCOMPARE(entries.error->object, QStringLiteral("v3"));
        QCOMPARE(HblSizes().check(project, kWriter), entries.error);
    }

    void refusedNames() {
        const auto refused = [](const auto& edit) {
            doc::Project project = projectWith({});
            edit(project);
            const HblEntries entries = hblEntries(project, kWriter);
            return entries.error && entries.error->code == QStringLiteral("invalid_project");
        };
        const QString nul = QStringLiteral("a") + QChar(u'\0');
        const QString half = QString(QChar(0xD800));
        for (const QString& bad : {nul, half}) {
            QVERIFY(refused([&](doc::Project& p) { p.name = bad; }));
            QVERIFY(refused(
                [&](doc::Project& p) { editSheet(p, [&](doc::Sheet& s) { s.name = bad; }); }));
            QVERIFY(refused(
                [&](doc::Project& p) { editLayer(p, [&](doc::Layer& l) { l.name = bad; }); }));
        }
        QVERIFY(refused([](doc::Project& p) { p.next.object = 0; })); // of problems()
        QVERIFY(refused([](doc::Project& p) { p.minorVersion = -1; }));
        QVERIFY(refused([](doc::Project& p) { p.extensions[QStringLiteral("preview.png")]; }));
        QVERIFY(hblEntries(projectWith({}), {QStringLiteral("HobelCAM"), {}}).error);
    }

    void extensions() {
        doc::Project project = projectWith({});
        // Above U+FFFF, so after U+FF5E by bytes and before it by UTF-16 units.
        const QString high = QStringLiteral("x/\U0001F600");
        const QString wide = QStringLiteral("x/\uFF5E");
        project.extensions = {{high, "1"},
                              {wide, "2"},
                              {QStringLiteral("tools.json"), "{ }"},
                              {QStringLiteral("sheets/s1/toolpaths.json"), "3"}};
        const HblEntries entries = hblEntries(project, kWriter, "image");
        QVERIFY(!entries.error);
        const QStringList expected = {QStringLiteral("preview.png"),
                                      QStringLiteral("sheets/s1/toolpaths.json"),
                                      QStringLiteral("tools.json"), wide, high};
        QCOMPARE(names(entries).sliced(5), expected);
        QCOMPARE(entry(entries, "tools.json"), "{ }");

        for (const char* taken : {"mimetype", "project.json", "sheets/s1/vectors.svg", "../a"}) {
            doc::Project clash = project;
            clash.extensions[QLatin1String(taken)] = "x";
            const HblEntries refused = hblEntries(clash, kWriter);
            QVERIFY(refused.error);
            QCOMPARE(refused.error->entry, QLatin1String(taken));
        }
    }

    // It must not stop anybody from saving.
    void previewWithoutRoom() {
        const doc::Project project = projectWith({});
        const QByteArray fits(8 << 20, 'x');
        QCOMPARE(entry(hblEntries(project, kWriter, fits), "preview.png"), fits);
        const HblEntries without = hblEntries(project, kWriter, fits + 'x');
        QVERIFY(!without.error);
        QCOMPARE(without.entries.size(), std::size_t(5));
    }

    void limits() {
        const auto expect = [](const std::optional<FileError>& error, qint64 measured,
                               qint64 allowed, const char* object, const char* entry) {
            QVERIFY(error);
            QCOMPARE(error->code, QStringLiteral("limit"));
            QCOMPARE(error->measured, measured);
            QCOMPARE(error->allowed, allowed);
            QCOMPARE(error->object, QLatin1String(object));
            QCOMPARE(error->entry, QLatin1String(entry));
        };
        const auto check = [](const doc::Project& project) {
            return HblSizes().check(project, kWriter);
        };
        const char* const vectors = "sheets/s1/vectors.svg";

        // check() needs no different ids, so one item can stand for many.
        doc::Project sheets = projectWith({});
        sheets.sheets.resize(1025, sheets.sheets.front());
        expect(check(sheets), 1025, 1024, "", "");

        doc::Project layers = projectWith({});
        editSheet(layers, [](doc::Sheet& s) { s.layers.resize(65537, s.layers.front()); });
        expect(check(layers), 65537, 65536, "", "");

        doc::ObjectPtr nested = test::square(QStringLiteral("v50"), 0, 0);
        for (int i = 1; i <= 32; ++i)
            nested = test::group(QStringLiteral("v%1").arg(i), {nested});
        QVERIFY(!check(projectWith({nested})));
        nested = test::group(QStringLiteral("v33"), {nested});
        expect(check(projectWith({nested})), 33, 32, "v33", vectors);

        // The path itself has two.
        doc::Attributes attributes;
        for (int i = 0; i < 126; ++i)
            attributes.push_back({{}, QStringLiteral("a%1").arg(i), {}});
        const auto withAttributes = [&] {
            return check(
                projectWith({object(QStringLiteral("v1"), pathOf({box(0, 0, 1, 1)}), attributes)}));
        };
        QVERIFY(!withAttributes());
        attributes.push_back({{}, QStringLiteral("b"), {}});
        expect(withAttributes(), 129, 128, "v1", vectors);

        // Bytes count after escaping: a line break is \u000a in JSON, a quote \&quot;.
        doc::TextShape text;
        text.family = QStringLiteral("F");
        text.em = 1;
        const auto withText = [&](qsizetype length) {
            text.text = QString(length, u'x');
            return check(projectWith({object(QStringLiteral("v1"), live(text))}));
        };
        const auto one = withText(1 << 20);
        QVERIFY(one);
        const qint64 rest = *one->measured - (1 << 20);
        QVERIFY(!withText((1 << 20) - rest));
        expect(withText((1 << 20) - rest + 1), (1 << 20) + 1, 1 << 20, "v1", vectors);

        doc::Project name = projectWith({});
        name.name = QString(8 << 20, u'x');
        const auto tooLong = check(name);
        QVERIFY(tooLong);
        QCOMPARE(tooLong->entry, QStringLiteral("project.json"));
        QCOMPARE(tooLong->allowed, 8 << 20);

        doc::Project extensions = projectWith({});
        for (int i = 0; i < 4092; ++i)
            extensions.extensions[QStringLiteral("e%1").arg(i)];
        expect(check(extensions), 4097, 4096, "", "");
    }

    // The example of the format: after M 0 0, commands of 93 bytes fit 180400 times.
    void longestOutline() {
        const double fourteen = -1234567.12345; // characters
        const double fifteen = -1234567.123456;
        std::vector<geom::Segment> segments;
        geom::Vec2 at{0, 0};
        while (segments.size() < 180400) {
            segments.push_back(geom::Segment::cubic(at, {fourteen, fourteen}, {fourteen, fourteen},
                                                    {fourteen, fifteen}));
            at = segments.back().end();
        }
        const auto check = [&segments] {
            const auto contour = geom::Contour::fromSegments(segments, false);
            return HblSizes().check(projectWith({object(QStringLiteral("v1"), pathOf({*contour}))}),
                                    kWriter);
        };
        QVERIFY(!check());
        segments.push_back(
            geom::Segment::cubic(at, {fourteen, fourteen}, {fourteen, fourteen}, at));
        const auto refused = check();
        QVERIFY(refused);
        QCOMPARE(refused->measured, 5 + 180401 * 93);
        QCOMPARE(refused->allowed, 16 << 20);
        QCOMPARE(refused->object, QStringLiteral("v1"));
    }

    void mostObjectsAndSegments() {
        const doc::ObjectPtr small = test::square(QStringLiteral("v1"), 0, 0);
        HblSizes sizes;
        QVERIFY(!sizes.check(projectWith(std::vector(1000000, small)), kWriter));
        const auto objects = sizes.check(projectWith(std::vector(1000001, small)), kWriter);
        QVERIFY(objects);
        QCOMPARE(objects->measured, 1000001);
        QCOMPARE(objects->allowed, 1000000);

        // 1000 closed squares of 4 segments: the closing lines count.
        const doc::ObjectPtr large =
            object(QStringLiteral("v1"), pathOf(std::vector(1000, box(0, 0, 1, 1))));
        std::vector<doc::ObjectPtr> many(1000, large);
        QVERIFY(!sizes.check(projectWith(many), kWriter));
        many.push_back(small);
        const auto segments = sizes.check(projectWith(many), kWriter);
        QVERIFY(segments);
        QCOMPARE(segments->measured, 4000004);
        QCOMPARE(segments->allowed, 4000000);
    }

    // What check() remembers gives the sizes that a new count and the entries themselves
    // give, through edits, refused checks and going back.
    void sizesFollowEdits() {
        std::mt19937 random(28);
        for (int run = 0; run < 20; ++run) {
            doc::Project project = test::emptyProject();
            std::vector<doc::Project> versions;
            HblSizes sizes;
            for (int step = 0; step < 60; ++step) {
                if (!versions.empty() && random() % 8 == 0) {
                    const doc::NextIds next = project.next;
                    project = versions[random() % versions.size()];
                    project.next = next;
                } else {
                    test::randomEdit(project, random);
                }
                if (random() % 8 == 0) {
                    doc::Project refused = project;
                    refused.name = QString(QChar(0xD800));
                    QVERIFY(sizes.check(refused, kWriter));
                }
                versions.push_back(project);
                QVERIFY(!sizes.check(project, kWriter));
                const HblEntries entries = hblEntries(project, kWriter);
                QVERIFY(!entries.error);
                QCOMPARE(sizes.entries().size(), entries.entries.size());
                for (std::size_t i = 0; i < entries.entries.size(); ++i) {
                    QCOMPARE(sizes.entries()[i].name, entries.entries[i].name);
                    QCOMPARE(sizes.entries()[i].size, entries.entries[i].bytes.size());
                }
            }
        }
    }
};

HOBEL_TEST_MAIN(TestHblWrite)
#include "tst_hbl_write.moc"
