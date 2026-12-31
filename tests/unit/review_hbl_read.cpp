// SPDX-License-Identifier: EUPL-1.2
// Tests of the reviewer of M1-29, written from docs/hbl-format.md.
#include "doc/commands.h"
#include "doc/session.h"
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QXmlStreamReader>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::io;

namespace {

using Entries = std::vector<ZipEntry>;
const WriterInfo kWriter{QStringLiteral("Review"), QStringLiteral("1")};
const char* const kSvg = "sheets/s1/vectors.svg";

QString str(const QByteArray& text) {
    return QString::fromUtf8(text);
}

QByteArray layerJson(const QByteArray& id) {
    return "{\"id\":\"" + id +
           "\",\"name\":\"\",\"colour\":\"#000000\",\"visible\":true,\"locked\":false}";
}
QByteArray sheetJson(const QByteArray& id, const QByteArray& layers, const QByteArray& active) {
    return "{\"id\":\"" + id + "\",\"name\":\"\",\"size\":[10,20],\"active\":\"" + active +
           "\",\"layers\":[" + layers + "]}\n";
}
// `inside` are the layers, `root` more attributes of the root.
QByteArray svg(const QByteArray& inside, const QByteArray& root = {}) {
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:h=\"urn:hobelcam:1\" width=\"10mm\" "
           "height=\"20mm\" viewBox=\"0 0 10 20\"" +
           root +
           ">\n  <g transform=\"translate(0 20) scale(1 -1)\" fill=\"none\" "
           "stroke-width=\"0.1\">\n" +
           inside + "  </g>\n</svg>\n";
}
QByteArray layer(const QByteArray& id, const QByteArray& objects, const QByteArray& more = {}) {
    return "    <g id=\"" + id + "\" stroke=\"#000000\"" + more + ">\n" + objects + "    </g>\n";
}

// Two sheets, s1 with the layers l1 and l2, s2 with l3.
Entries project(const QByteArray& first, const QByteArray& second = {},
                const QByteArray& next = "{\"s\":3,\"l\":4,\"v\":100}") {
    return {{str("mimetype"), "application/x-hobelcam"},
            {str("manifest.json"),
             "{\"major\":1,\"minor\":0,\"writer\":\"HobelCAM\",\"version\":\"0.1.0\"}\n"},
            {str("project.json"), "{\"name\":\"\",\"units\":\"mm\",\"size\":[10,20],"
                                  "\"sheets\":[\"s1\",\"s2\"],\"next\":" +
                                      next + "}\n"},
            {str("sheets/s1/sheet.json"),
             sheetJson("s1", layerJson("l1") + ',' + layerJson("l2"), "l1")},
            {str(kSvg), first},
            {str("sheets/s2/sheet.json"), sheetJson("s2", layerJson("l3"), "l3")},
            {str("sheets/s2/vectors.svg"),
             second.isEmpty() ? svg("    <g id=\"l3\" stroke=\"#000000\"/>\n") : second}};
}
Entries withObjects(const QByteArray& objects) {
    return project(svg(layer("l1", objects) + "    <g id=\"l2\" stroke=\"#000000\"/>\n"));
}
Entries withPath(const QByteArray& attributes) {
    return withObjects("<path id=\"v1\" " + attributes + "/>\n");
}

HblRead open(Entries entries) {
    return readHbl(std::move(entries), kWriter);
}
QString codeOf(const HblRead& read) {
    return read.error ? read.error->code : str("accepted");
}
const QByteArray& bytes(const Entries& entries, const QByteArray& name) {
    static const QByteArray none;
    const auto found = std::ranges::find(entries, str(name), &ZipEntry::name);
    return found == entries.end() ? none : found->bytes;
}
const doc::Path& path(const doc::Project& project, const char* id) {
    return std::get<doc::Path>(doc::findObject(project, str(id))->object->content);
}
QByteArray escaped(QByteArray json) {
    return json.replace('&', "&amp;").replace('"', "&quot;");
}

// What the prefix p means where the attribute "ref" is.
QString meaningOfRef(const QByteArray& text) {
    QXmlStreamReader xml(text);
    std::vector<QString> meanings{str("nothing")};
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            meanings.push_back(meanings.back());
            for (const auto& declaration : xml.namespaceDeclarations())
                if (declaration.prefix() == u"p")
                    meanings.back() = declaration.namespaceUri().toString();
            if (xml.attributes().hasAttribute(str("ref")))
                return meanings.back();
        } else if (token == QXmlStreamReader::EndElement) {
            meanings.pop_back();
        }
    }
    return str("no attribute");
}

// What the prefix before the colon means for each value of an attribute called "ref", in any
// namespace, by the value. Read by Qt, not by the code under test.
std::multimap<QString, QString> meanings(const QByteArray& text) {
    std::multimap<QString, QString> found;
    QXmlStreamReader xml(text);
    std::vector<std::map<QString, QString>> open(1);
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            open.push_back(open.back());
            for (const auto& declaration : xml.namespaceDeclarations())
                open.back()[declaration.prefix().toString()] =
                    declaration.namespaceUri().toString();
            for (const auto& attribute : xml.attributes())
                if (attribute.name() == u"ref") {
                    const QString value = attribute.value().toString();
                    const auto uri = open.back().find(value.section(u':', 0, 0));
                    found.emplace(value, attribute.namespaceUri().toString() + u' ' +
                                             (uri == open.back().end() ? str("?") : uri->second));
                }
        } else if (token == QXmlStreamReader::EndElement) {
            open.pop_back();
        }
    }
    if (xml.hasError())
        found.emplace(str("error"), xml.errorString());
    return found;
}

// The object v1 of `project` with other unknown attributes.
void changeObject(doc::Project& project, const doc::Attributes& attributes) {
    auto sheet = std::make_shared<doc::Sheet>(*project.sheets.front());
    auto layer = std::make_shared<doc::Layer>(*sheet->layers.front());
    auto object = std::make_shared<doc::Object>(*layer->objects.front());
    object->unknown = attributes;
    layer->objects.front() = object;
    sheet->layers.front() = layer;
    project.sheets.front() = sheet;
}
// The attributes on the root, wrapper and first layer, on v1 and on a new group around v1.
doc::Project withUnknown(doc::Project project, const doc::Attributes& attributes) {
    changeObject(project, attributes);
    auto sheet = std::make_shared<doc::Sheet>(*project.sheets.front());
    auto layer = std::make_shared<doc::Layer>(*sheet->layers.front());
    layer->objects.front() = std::make_shared<doc::Object>(
        doc::Object{str("v2"), doc::Group{{layer->objects.front()}}, attributes});
    layer->unknownAttributes = attributes;
    sheet->layers.front() = layer;
    sheet->rootAttributes = attributes;
    sheet->wrapperAttributes = attributes;
    project.sheets.front() = sheet;
    return project;
}

const doc::Registry& registry() {
    static const doc::Registry made = [] {
        doc::Registry commands;
        for (const auto add : {doc::addStructureCommands, doc::addDrawCommands,
                               doc::addTransformCommands, doc::addArrangeCommands})
            if (const auto added = add(commands); !added)
                qFatal("%s", qPrintable(added.error().message));
        return commands;
    }();
    return made;
}

} // namespace

class ReviewHblRead : public QObject {
    Q_OBJECT

private slots:
    // ---- XML

    void xmlTricks_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QString>("code");
        const auto row = [](const char* name, const QByteArray& text, const char* code) {
            QTest::newRow(name) << text << str(code);
        };
        const QByteArray good = svg(layer("l1", {}) + layer("l2", {}));
        const auto with = [&](const char* name, const char* from, const QByteArray& to,
                              const char* code) {
            QVERIFY(good.contains(from));
            QByteArray text = good;
            row(name, text.replace(text.indexOf(from), qsizetype(std::strlen(from)), to), code);
        };
        row("as it is", good, "accepted");
        row("document type", "<!DOCTYPE svg [<!ENTITY a \"b\">]>" + good, "unsupported");
        row("document type of a file", "<!DOCTYPE svg SYSTEM \"file:///etc/passwd\">" + good,
            "unsupported");
        row("instruction before", "<?xml-stylesheet href=\"a\"?>" + good, "unsupported");
        row("instruction after", good + "<?a?>", "unsupported");
        row("Latin-1", "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?>" + good, "unsupported");
        row("XML 1.1", "<?xml version=\"1.1\"?>" + good, "unsupported");
        row("second declaration", "<?xml version=\"1.0\"?><?xml version=\"1.0\"?>" + good,
            "unsupported");
        row("byte order mark", "\xEF\xBB\xBF" + good, "invalid_xml");
        row("second root", good + good, "invalid_xml");
        row("text after the root", good + "a", "invalid_xml");
        row("NUL after the root", good + QByteArray(1, '\0'), "invalid_xml");
        row("comment after the root", good + "<!-- a -->\n", "accepted");
        row("cut off", good.first(good.size() - 4), "invalid_xml");
        with("CDATA", "  <g transform", "<![CDATA[a]]><g transform", "unsupported");
        with("character reference as text", "  <g transform", "&#32;<g transform", "unsupported");
        const auto value = [&](const char* name, const QByteArray& text, const char* code) {
            with(name, "viewBox=", "a=\"" + text + "\" viewBox=", code);
        };
        value("own entity", "&a;", "invalid_xml");
        value("NUL reference", "&#0;", "invalid_xml");
        value("reference to U+FFFE", "&#xFFFE;", "invalid_xml");
        value("reference to a surrogate", "&#xD800;", "invalid_xml");
        value("reference beyond Unicode", "&#x110000;", "invalid_xml");
        value("reference that wraps round to A", "&#4294967361;", "invalid_xml");
        value("reference with a sign", "&#+65;", "invalid_xml");
        value("reference with capital X", "&#X41;", "invalid_xml");
        value("empty reference", "&#;", "invalid_xml");
        value("ampersand alone", "a & b", "invalid_xml");
        value("less than", "<", "invalid_xml");
        value("U+FFFF", "\xEF\xBF\xBF", "invalid_xml");
        value("overlong UTF-8", "\xC0\x80", "invalid_xml");
        value("surrogate in UTF-8", "\xED\xA0\x80", "invalid_xml");
        value("control character", "\x01", "invalid_xml");
        value("last characters", "\xEF\xBF\xBD\xF4\x8F\xBF\xBF", "accepted");
        with("attribute twice", "viewBox=", "a=\"\" a=\"\" viewBox=", "invalid_xml");
        with("attribute twice by its namespace", "viewBox=",
             "xmlns:p=\"urn:p\" xmlns:q=\"urn:p\" p:a=\"\" q:a=\"\" viewBox=", "invalid_xml");
        with("attribute without space", "\" viewBox=", "\"viewBox=", "invalid_xml");
        with("attribute without value", "viewBox=", "a viewBox=", "invalid_xml");
        with("prefix not declared", "viewBox=", "p:a=\"\" viewBox=", "invalid_xml");
        with("prefix declared as nothing", "viewBox=", "xmlns:p=\"\" viewBox=", "invalid_xml");
        with("other xml", "viewBox=", "xmlns:xml=\"urn:a\" viewBox=", "invalid_xml");
        with("xmlns declared", "viewBox=", "xmlns:xmlns=\"urn:a\" viewBox=", "invalid_xml");
        with("two colons", "viewBox=", "xmlns:p=\"urn:a\" p:a:b=\"\" viewBox=", "invalid_xml");
        with("comment with dashes", "  <g transform", "<!-- a -- b --><g transform", "invalid_xml");
        with("comment that ends at once", "  <g transform", "<!--><g transform", "invalid_xml");
        with("layers in no namespace", "<g id=\"l1\"", "<g xmlns=\"\" id=\"l1\"", "unsupported");
        with("crossed ends", "</svg>", "</g>", "invalid_xml");
    }
    void xmlTricks() {
        QFETCH(QByteArray, text);
        QFETCH(QString, code);
        const HblRead read = open(project(text));
        QCOMPARE(codeOf(read), code);
        if (!read.error)
            return;
        QCOMPARE(read.error->entry, str(kSvg));
        QVERIFY(read.error->offset && *read.error->offset >= 0 &&
                *read.error->offset <= text.size());
        QVERIFY(read.project.sheets.empty() && read.sizes.file() == nullptr);
    }

    void mostAttributes() {
        const auto with = [](int count) {
            QByteArray attributes = "d=\"M 0 0 L 1 1\"";
            for (int i = 2; i < count; ++i) // id and d are two
                attributes += " a" + QByteArray::number(i) + "=\"\"";
            return open(withPath(attributes));
        };
        QCOMPARE(codeOf(with(128)), str("accepted"));
        QVERIFY(!with(128).readOnly);
        const HblRead over = with(129);
        QCOMPARE(codeOf(over), str("limit"));
        QCOMPARE(*over.error->measured, 129);
        QCOMPARE(*over.error->allowed, 128);
    }

    // ---- Namespaces

    // A prefix means what the nearest element around it says.
    void nearestDeclaration() {
        const Entries entries =
            project(svg(layer("l1",
                              "<g id=\"v1\" xmlns:p=\"urn:b\" p:n=\"2\">"
                              "<path id=\"v2\" xmlns:p=\"urn:c\" p:n=\"3\" d=\"M 0 0 L 1 1\"/>"
                              "<path id=\"v3\" p:n=\"4\" d=\"M 0 0 L 1 1\"/></g>"
                              "<path id=\"v4\" p:n=\"5\" d=\"M 0 0 L 1 1\"/>",
                              " p:n=\"1\"") +
                            layer("l2", {}),
                        " xmlns:p=\"urn:a\""));
        const HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        const auto uri = [](const doc::Project& from, const char* id) {
            for (const auto& a : doc::findObject(from, str(id))->object->unknown)
                if (a.name == u"n")
                    return a.namespaceUri + u' ' + a.value;
            return QString();
        };
        const HblEntries fresh = hblEntries(read.project, kWriter);
        QVERIFY(!fresh.error);
        const HblRead again = open(fresh.entries);
        QCOMPARE(codeOf(again), str("accepted"));
        for (const doc::Project* from : {&read.project, &again.project}) {
            QCOMPARE(uri(*from, "v1"), str("urn:b 2"));
            QCOMPARE(uri(*from, "v2"), str("urn:c 3"));
            QCOMPARE(uri(*from, "v3"), str("urn:b 4"));
            QCOMPARE(uri(*from, "v4"), str("urn:a 5"));
        }
    }

    // "Preserve namespace bindings, expanded names and values, including on moves." Some
    // attributes, such as xpath, hold prefixes in their value.
    void prefixInsideAValue_data() {
        QTest::addColumn<Entries>("entries");
        QTest::addColumn<QString>("command");
        const QByteArray declared = " xmlns:p=\"urn:p\"";
        const QByteArray object = "<path id=\"v1\" ref=\"p:thing\" d=\"M 0 0 L 1 1\"/>";
        const QByteArray own = QByteArray(object).replace(" ref", declared + " ref");
        const QByteArray empty = layer("l2", {});
        const QByteArray fromRoot = svg(layer("l1", object) + empty, declared);
        const QByteArray fromLayer = svg(layer("l1", object, declared) + empty);
        const QByteArray fromGroup =
            svg(layer("l1", "<g id=\"v2\"" + declared + ">" + object + "</g>") + empty);
        const QByteArray other = svg(layer("l3", {}, " xmlns:p=\"urn:other\" p:a=\"\""));
        QTest::newRow("root, moved") << project(fromRoot) << str("transform.move");
        QTest::newRow("layer, moved") << project(fromLayer) << str("transform.move");
        QTest::newRow("group, moved") << project(fromGroup) << str("transform.move");
        QTest::newRow("own, copied")
            << project(svg(layer("l1", own) + empty)) << str("arrange.copy");
        QTest::newRow("own, copied to where p is another")
            << project(svg(layer("l1", own) + empty), other) << str("arrange.copy");
        QTest::newRow("own, for a known attribute too")
            << project(svg(layer("l1", "<path id=\"v1\" xmlns:p=\"urn:hobelcam:1\" "
                                       "ref=\"p:thing\" d=\"M 0 0 A 1 1 0 0 1 2 0\" "
                                       "p:bulges=\"1\"/>") +
                           empty))
            << str("transform.move");
        QTest::newRow("root, copied") << project(fromRoot) << str("arrange.copy");
        QTest::newRow("layer, copied") << project(fromLayer) << str("arrange.copy");
        QTest::newRow("layer, copied to where p is another")
            << project(fromLayer, other) << str("arrange.copy");
        QTest::newRow("group, ungrouped") << project(fromGroup) << str("arrange.ungroup");
    }
    void prefixInsideAValue() {
        QFETCH(Entries, entries);
        QFETCH(QString, command);
        const QString before = meaningOfRef(bytes(entries, kSvg));
        QVERIFY(before.startsWith(u"urn:"));
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        doc::Session session(registry(), read.project);
        const bool grouped = bytes(entries, kSvg).contains("\"v2\"");
        const bool copy = command == u"arrange.copy";
        QJsonObject arguments{{str("objects"), str(grouped ? "v2" : "v1")}};
        if (copy)
            arguments.insert(str("to"), str("l3"));
        if (command == u"transform.move")
            arguments.insert(str("by"), QJsonArray{1, 0});
        const auto done = session.run(command, arguments, doc::Author::Gui);
        QVERIFY2(done, done ? "" : qPrintable(done.error().message));
        const HblEntries saved = hblEntries(session.project(), kWriter, {}, read.sizes);
        QVERIFY(!saved.error);
        QCOMPARE(meaningOfRef(bytes(saved.entries, copy ? "sheets/s2/vectors.svg" : kSvg)), before);
    }

    // Declarations anywhere, and any commands that move objects: every value keeps the
    // meaning it had in the file.
    void meaningsAfterManyCommands() {
        std::mt19937 random(2);
        const auto below = [&](unsigned n) { return random() % n; };
        const char* const prefixes[] = {"p", "q", "pq"};
        const char* const uris[] = {"urn:1", "urn:2", "http://www.w3.org/2000/svg",
                                    "urn:hobelcam:1"};
#ifdef __SANITIZE_ADDRESS__
        const int rounds = 30; // 300 take minutes
#else
        const int rounds = 300;
#endif
        int edits = 0;
        for (int round = 0; round < rounds; ++round) {
            int id = 1;
            int value = 1;
            // Prefixes are always declared on the root, and often again further inside.
            const auto declare = [&](bool all) {
                QByteArray text;
                for (const char* prefix : prefixes)
                    if (all || below(3) == 0)
                        text += QByteArray(" xmlns:") + prefix + "=\"" + uris[below(4)] + '"';
                return text;
            };
            const auto refs = [&] {
                QByteArray text;
                if (below(3))
                    text += QByteArray(" ref=\"") + prefixes[below(3)] + ":n" +
                            QByteArray::number(value++) + '"';
                if (below(3) == 0)
                    text += QByteArray(" ") + prefixes[below(3)] + ":ref=\"" + prefixes[below(3)] +
                            ":n" + QByteArray::number(value++) + '"';
                return text;
            };
            std::function<QByteArray(int)> objects = [&](int depth) {
                QByteArray text;
                for (unsigned i = 0; i <= below(3); ++i) {
                    const QByteArray start =
                        " id=\"v" + QByteArray::number(id++) + '"' + declare(false) + refs();
                    if (depth < 3 && below(2))
                        text += "<g" + start + '>' + objects(depth + 1) + "</g>";
                    else
                        text += "<path" + start + " d=\"M 0 0 L 1 1\"/>";
                }
                return text;
            };
            const auto someLayer = [&](const char* name) {
                const QByteArray more = declare(false) + refs();
                return layer(name, objects(0), more);
            };
            const QByteArray l1 = someLayer("l1");
            const QByteArray l2 = someLayer("l2");
            const QByteArray l3 = someLayer("l3");
            const Entries entries = project(svg(l1 + l2, declare(true)), svg(l3, declare(true)),
                                            "{\"s\":3,\"l\":4,\"v\":100000}");
            const auto all = [](const Entries& from) {
                auto found = meanings(bytes(from, kSvg));
                found.merge(meanings(bytes(from, "sheets/s2/vectors.svg")));
                return found;
            };
            const auto before = all(entries);
            HblRead read = open(entries);
            QCOMPARE(codeOf(read), str("accepted"));
            QVERIFY(!read.readOnly);
            doc::Session session(registry(), read.project);
            for (int step = 0; step < 6; ++step) {
                std::vector<doc::ObjectPtr> top;
                for (const auto& sheet : session.project().sheets)
                    for (const auto& some : sheet->layers)
                        top.insert(top.end(), some->objects.begin(), some->objects.end());
                const doc::ObjectPtr one = top[below(unsigned(top.size()))];
                QJsonObject arguments{{str("objects"), one->id}};
                QString name = str("arrange.group");
                switch (below(4)) {
                case 0:
                    name = str("arrange.copy");
                    arguments.insert(str("to"), str("l" + QByteArray::number(1 + below(3))));
                    break;
                case 1:
                    if (std::holds_alternative<doc::Group>(one->content))
                        name = str("arrange.ungroup");
                    break;
                case 2:
                    name = str("transform.move");
                    arguments.insert(str("by"), QJsonArray{1, 0});
                    break;
                default:
                    break;
                }
                const auto done = session.run(name, arguments, doc::Author::Gui);
                QVERIFY2(done, done ? "" : qPrintable(done.error().message));
                ++edits;
            }
            const HblEntries saved = hblEntries(session.project(), kWriter, {}, read.sizes);
            QVERIFY(!saved.error);
            // Written, and read and written once more without the original bytes.
            const HblRead again = open(saved.entries);
            QCOMPARE(codeOf(again), str("accepted"));
            const HblEntries fresh = hblEntries(again.project, kWriter);
            QVERIFY(!fresh.error);
            for (const Entries* written : {&saved.entries, &fresh.entries})
                for (const auto& [text, meaning] : all(*written)) {
                    const auto was = before.find(text);
                    QVERIFY2(was != before.end(), qPrintable(text));
                    QCOMPARE(text + u' ' + meaning, text + u' ' + was->second);
                }
        }
        QCOMPARE(edits, 6 * rounds);
    }

    // A long URI on the root is written again for every object that needs it, in more bytes
    // than an entry may have. The file opens and is saved as it is, and only an edit is
    // refused.
    void longUriForManyObjects_data() {
        QTest::addColumn<QByteArray>("attribute");
        QTest::addColumn<int>("objects");
        // Writing the URI for each of the many would take longer than a test may.
        for (const int objects : {65, 40000}) {
            QTest::addRow("in values of %d", objects) << QByteArray(" a=\"p:\"") << objects;
            QTest::addRow("in names of %d", objects) << QByteArray(" p:a=\"\"") << objects;
        }
    }
    void longUriForManyObjects() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Counting 130 MiB several times takes minutes under the sanitizer");
#endif
        QFETCH(QByteArray, attribute);
        QFETCH(int, objects);
        QByteArray paths;
        for (int i = 1; i <= objects; ++i)
            paths += "<path id=\"v" + QByteArray::number(i) + "\" d=\"M 0 0 L 1 1\"" + attribute +
                     "/>\n";
        const Entries entries = project(svg(layer("l1", paths) + layer("l2", {}),
                                            " xmlns:p=\"" + QByteArray(2 << 20, 'u') + '"'),
                                        {}, "{\"s\":3,\"l\":4,\"v\":50000}");
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(!read.readOnly);
        const HblEntries same = hblEntries(read.project, kWriter, {}, read.sizes);
        QVERIFY(!same.error);
        QVERIFY(bytes(same.entries, kSvg) == bytes(entries, kSvg));

        doc::Session session(registry(), read.project);
        QVERIFY(session.run(str("transform.move"),
                            {{str("objects"), str("v1")}, {str("by"), QJsonArray{1, 0}}},
                            doc::Author::Gui));
        const auto refused = read.sizes.check(session.project(), kWriter);
        QVERIFY(refused);
        QCOMPARE(refused->code, str("limit"));

        // With less in it, everything has its proper size again.
        QStringList most;
        for (int i = 4; i <= objects; ++i)
            most.append(QStringLiteral("v%1").arg(i));
        const auto less = session.run(str("arrange.delete"), {{str("objects"), most.join(u' ')}},
                                      doc::Author::Gui);
        QVERIFY2(less, less ? "" : qPrintable(less.error().message));
        QVERIFY(!read.sizes.check(session.project(), kWriter));
        const HblEntries rest = hblEntries(session.project(), kWriter, {});
        QVERIFY(!rest.error);
        const auto size = std::ranges::find(read.sizes.entries(), str(kSvg), &ZipSize::name);
        QCOMPARE(size->size, qint64(bytes(rest.entries, kSvg).size()));
    }

    // Objects and segments count to the last one, also in a sheet that is known to be too
    // large before.
    void totalsBehindTheLargestEntry() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Counting 130 MiB takes minutes under the sanitizer");
#endif
        const QByteArray large = "<path id=\"v1\" d=\"M 0 0 L 1 1\" a=\"p:\"/>\n";
        HblRead read = open(project(svg(layer("l1", large) + layer("l2", {}),
                                        " xmlns:p=\"" + QByteArray(8 << 20, 'u') + '"')));
        QCOMPARE(codeOf(read), str("accepted"));
        doc::Sheet sheet = *read.project.sheets.front();
        doc::Layer filled = *sheet.layers.front();
        const doc::ObjectPtr first = filled.objects.front();
        geom::ContourBuilder line({0, 0});
        for (int i = 1; i <= 1000; ++i)
            line.lineTo({double(i), double(i % 2)});
        const auto more = std::make_shared<const doc::Object>(
            doc::Object{str("v2"), doc::Path{{*line.open()}, {}, {}, {}}, {}});
        filled.objects.assign(17, first);
        filled.objects.insert(filled.objects.end(), 4000, more);
        sheet.layers.front() = std::make_shared<const doc::Layer>(filled);
        read.project.sheets.front() = std::make_shared<const doc::Sheet>(sheet);
        const auto refused = HblSizes().check(read.project, kWriter);
        QVERIFY(refused);
        QCOMPARE(refused->allowed.value_or(0), qint64(doc::kMostSegments));
        QCOMPARE(refused->measured.value_or(0), qint64(4000 * 1000 + 17));
    }

    // The curve that a text runs along counts too, unless the text is from a newer version and
    // kept as it was written.
    void segmentsOfCurves() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Reading four million segments three times takes minutes under the sanitizer");
#endif
        constexpr int kSegments = 5000;
        constexpr int kTexts = int(doc::kMostSegments) / kSegments;
        QByteArray d = "M 0 0";
        for (int i = 1; i <= kSegments; ++i)
            d += " L " + QByteArray::number(i) + ' ' + QByteArray::number(i % 2);
        const auto texts = [&d](int count, const char* align) {
            const QByteArray params =
                QByteArray("{&quot;text&quot;:&quot;A&quot;,&quot;family&quot;:&quot;F&quot;,"
                           "&quot;style&quot;:&quot;&quot;,&quot;weight&quot;:400,"
                           "&quot;italic&quot;:false,&quot;em&quot;:1,&quot;align&quot;:&quot;") +
                align +
                "&quot;,&quot;letter_spacing&quot;:0,&quot;curve&quot;:{&quot;d&quot;:&quot;" + d +
                "&quot;},&quot;offset&quot;:0,&quot;side&quot;:&quot;left&quot;,"
                "&quot;distance&quot;:0,&quot;matrix&quot;:[1,0,0,1,0,0]}";
            QByteArray all;
            for (int i = 1; i <= count; ++i)
                all += "<path id=\"v" + QByteArray::number(i) +
                       "\" d=\"M 0 0 L 1 1\" h:kind=\"curvetext\" h:params=\"" + params + "\"/>\n";
            return project(svg(layer("l1", all) + layer("l2", {})), {},
                           "{\"s\":3,\"l\":4,\"v\":2000}");
        };
        const auto refusedAt = [](const std::optional<FileError>& error, qint64 measured) {
            return error && error->code == u"limit" &&
                   error->allowed.value_or(0) == qint64(doc::kMostSegments) &&
                   error->measured.value_or(0) == measured;
        };
        // Each text has one segment of its own as well.
        const HblRead tooMany = open(texts(kTexts, "left"));
        QVERIFY2(refusedAt(tooMany.error, qint64(doc::kMostSegments) + kTexts) ||
                     refusedAt(tooMany.error, qint64(doc::kMostSegments) + 1),
                 qPrintable(codeOf(tooMany)));
        const HblRead newer = open(texts(kTexts, "justify"));
        QCOMPARE(codeOf(newer), str("accepted"));
        QVERIFY(!HblSizes().check(newer.project, kWriter));

        HblRead some = open(texts(2, "left"));
        QCOMPARE(codeOf(some), str("accepted"));
        doc::Sheet sheet = *some.project.sheets.front();
        doc::Layer filled = *sheet.layers.front();
        const doc::ObjectPtr text = filled.objects.front();
        const auto refusal = [&](int count) {
            filled.objects.assign(std::size_t(count), text);
            sheet.layers.front() = std::make_shared<const doc::Layer>(filled);
            some.project.sheets.front() = std::make_shared<const doc::Sheet>(sheet);
            return HblSizes().check(some.project, kWriter);
        };
        QVERIFY(!refusal(kTexts - 1));
        QVERIFY(refusedAt(refusal(kTexts), qint64(doc::kMostSegments) + kTexts));
    }

    // By the reviewer of M1-43. What is counted after edits on both sides of the limit is what
    // a count from nothing says and what is written, also after taking an edit back.
    void sizesAroundTheLimit() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Counting 130 MiB several times takes minutes under the sanitizer");
#endif
        QByteArray paths;
        for (int i = 1; i <= 200; ++i)
            paths += "<path id=\"v" + QByteArray::number(i) + "\" d=\"M 0 0 L 1 1\" a=\"p:\"/>\n";
        const Entries entries = project(svg(layer("l1", paths) + layer("l2", {}),
                                            " xmlns:p=\"" + QByteArray(1 << 20, 'u') + '"'),
                                        {}, "{\"s\":3,\"l\":4,\"v\":300}");
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(!read.readOnly);
        const auto leave = [](doc::Session& session, int count) {
            QStringList rest;
            for (int i = count + 1; i <= 200; ++i)
                rest.append(QStringLiteral("v%1").arg(i));
            return bool(session.run(str("arrange.delete"), {{str("objects"), rest.join(u' ')}},
                                    doc::Author::Gui));
        };
        const auto sizeOf = [](const HblSizes& sizes) {
            const auto size = std::ranges::find(sizes.entries(), str(kSvg), &ZipSize::name);
            return size == sizes.entries().end() ? -1 : size->size;
        };
        const qint64 original = sizeOf(read.sizes);
        QCOMPARE(original, qint64(bytes(entries, kSvg).size()));
        // The root has the URI once as well, so 126 more fit and 127 do not.
        std::map<int, qint64> measured;
        for (const int count : {128, 127, 126, 125, 1}) {
            doc::Session session(registry(), read.project);
            QVERIFY(leave(session, count));
            HblSizes anew;
            const auto refused = read.sizes.check(session.project(), kWriter);
            const auto alsoRefused = anew.check(session.project(), kWriter);
            QCOMPARE(bool(refused), count > 126);
            QCOMPARE(bool(alsoRefused), count > 126);
            if (refused) {
                QCOMPARE(refused->code, str("limit"));
                QVERIFY(refused->measured.value_or(0) > refused->allowed.value_or(0));
                measured[count] = refused->measured.value_or(0);
                QCOMPARE(alsoRefused->measured.value_or(0), measured[count]);
            } else {
                measured[count] = sizeOf(read.sizes);
                QCOMPARE(sizeOf(read.sizes), sizeOf(anew));
                const HblEntries made = hblEntries(session.project(), kWriter, {});
                QVERIFY(!made.error);
                QCOMPARE(sizeOf(read.sizes), qint64(bytes(made.entries, kSvg).size()));
            }
            // What undo goes back to.
            QVERIFY(!read.sizes.check(read.project, kWriter));
            QCOMPARE(sizeOf(read.sizes), original);
        }
        // A refusal names the real size: each of these objects takes as much as the one before.
        const qint64 each = measured[126] - measured[125];
        QVERIFY(each > (1 << 20));
        QCOMPARE(measured[127] - measured[126], each);
        QCOMPARE(measured[128] - measured[127], each);
        const HblEntries same = hblEntries(read.project, kWriter, {}, read.sizes);
        QVERIFY(!same.error);
        QVERIFY(bytes(same.entries, kSvg) == bytes(entries, kSvg));
    }

    // An object that cannot be written, behind more than a sheet may hold. The file
    // must never be written wrong, whatever else is done.
    void problemBehindTheLimit() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Counting 130 MiB several times takes minutes under the sanitizer");
#endif
        QByteArray paths;
        for (int i = 1; i <= 140; ++i)
            paths += "<path id=\"v" + QByteArray::number(i) + "\" d=\"M 0 0 L 1 1\" a=\"p:\"/>\n";
        QByteArray many;
        for (int i = 0; i < 126; ++i)
            many += " a" + QByteArray::number(i) + "=\"p:x\"";
        paths += "<path id=\"v141\" d=\"M 0 0 L 1 1\"" + many + "/>\n";
        const Entries entries = project(svg(layer("l1", paths) + layer("l2", {}),
                                            " xmlns:p=\"" + QByteArray(1 << 20, 'u') + '"'),
                                        {}, "{\"s\":3,\"l\":4,\"v\":300}");
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(read.readOnly);
        QCOMPARE(read.readOnly->object, str("v141"));
        doc::Session session(registry(), read.project);
        QStringList most;
        for (int i = 1; i <= 140; ++i)
            most.append(QStringLiteral("v%1").arg(i));
        QVERIFY(session.run(str("arrange.delete"), {{str("objects"), most.join(u' ')}},
                            doc::Author::Gui));
        const auto refused = read.sizes.check(session.project(), kWriter);
        QVERIFY(refused);
        QCOMPARE(refused->object, str("v141"));
        const HblEntries same = hblEntries(read.project, kWriter, {}, read.sizes);
        if (!same.error)
            QVERIFY(bytes(same.entries, kSvg) == bytes(entries, kSvg));
    }

    // By the reviewer of M1-43, as the next three. Two attributes of one name in one namespace
    // are found in whatever order they and others come. A long namespace ("z…", seen first), a
    // short one and another long one ("a…") must not go round in a circle when sorted.
    void theSameAttributeTwiceBetweenLongNamespaces() {
        const HblRead read = open(withPath("d=\"M 0 0 L 1 1\""));
        QCOMPARE(codeOf(read), str("accepted"));
        const std::vector<QString> uris{QString(300, u'z'), str("m"), QString(300, u'a')};
        std::mt19937 random(43);
        int missed = 0;
        for (int round = 0; round < 500; ++round) {
            doc::Attributes attributes;
            for (int i = 0; i < 12; ++i) {
                const int uri = int(random() % 3);
                attributes.push_back({uris[std::size_t(uri)],
                                      QStringLiteral("a%1").arg(i),
                                      {},
                                      QStringLiteral("p%1").arg(uri)});
            }
            attributes.push_back(attributes[random() % attributes.size()]);
            std::ranges::shuffle(attributes, random);
            const doc::Project project = withUnknown(read.project, attributes);
            const auto refused = HblSizes().check(project, kWriter);
            if (refused) {
                QCOMPARE(refused->code, str("invalid_project"));
                continue;
            }
            if (!missed++) { // what a save writes then
                const HblEntries made = hblEntries(project, kWriter, {});
                const HblRead again = open(made.entries);
                qInfo("Written without an error: %s. Read again: %s, attributes of v1: %lld of 13",
                      made.error ? "no" : "yes", qPrintable(codeOf(again)),
                      static_cast<long long>(
                          again.error
                              ? -1
                              : std::ssize(
                                    doc::findObject(again.project, str("v1"))->object->unknown)));
            }
        }
        QCOMPARE(missed, 0);
    }

    // The same with any number of attributes and namespaces of any length, also none. Without
    // the second one all are accepted and written.
    void theSameAttributeTwiceAmongAnyNamespaces() {
        const HblRead read = open(withPath("d=\"M 0 0 L 1 1\""));
        QCOMPARE(codeOf(read), str("accepted"));
        std::mt19937 random(45);
        for (int round = 0; round < 1500; ++round) {
            std::vector<QString> uris{QString()};
            for (int i = int(random() % 12); i >= 0; --i) {
                const int length = std::array{1, 2, 15, 16, 17, 18, 40, 300}[random() % 8];
                const QString uri =
                    QString(length, QChar(char16_t('a' + random() % 26))) + QString::number(i);
                uris.push_back(uri);
                uris.push_back(QString(uri.constData(), uri.size())); // equal in other memory
            }
            doc::Attributes attributes;
            const int count = 1 + int(random() % 90);
            for (int i = 0; i < count; ++i) {
                const std::size_t uri = random() % uris.size();
                attributes.push_back({uris[uri],
                                      QStringLiteral("a%1").arg(i),
                                      {},
                                      uri ? QStringLiteral("p%1").arg(uri) : QString()});
            }
            std::ranges::shuffle(attributes, random);
            const doc::Project good = withUnknown(read.project, attributes);
            const auto refused = HblSizes().check(good, kWriter);
            QVERIFY2(!refused, qPrintable(refused ? refused->message : QString()));
            QVERIFY(!hblEntries(good, kWriter, {}).error);

            attributes.push_back(attributes[random() % attributes.size()]);
            std::ranges::shuffle(attributes, random);
            const doc::Project bad = withUnknown(read.project, attributes);
            const auto twice = HblSizes().check(bad, kWriter);
            QVERIFY2(twice, qPrintable(QStringLiteral("round %1").arg(round)));
            QCOMPARE(twice->code, str("invalid_project"));
            const HblEntries made = hblEntries(bad, kWriter, {});
            QVERIFY(made.error);
            QVERIFY(made.entries.empty());
        }
    }

    // What is counted is what is written, and the attributes are in the order of the format.
    void countedAndWrittenWithAnyNamespace() {
        const HblRead read = open(withPath("d=\"M 0 0 L 1 1\""));
        QCOMPARE(codeOf(read), str("accepted"));
        const std::vector<QString> letters{str("u"),
                                           str("&"),
                                           str("<"),
                                           str(">"),
                                           str("\""),
                                           str("'"),
                                           str("\t"),
                                           str("\n"),
                                           str("\r"),
                                           str("\xC3\xA9"),
                                           str("\xE2\x82\xAC"),
                                           str("\xF0\x9F\x98\x80"),
                                           str("\xEF\xBF\xBD")};
        std::mt19937 random(44);
        for (int round = 0; round < 100; ++round) {
            std::vector<QString> uris;
            for (int i = 0; i < 6; ++i) {
                const int length = std::array{1, 15, 16, 17, 18, 64, 65, 256, 1000}[random() % 9];
                QString uri;
                while (uri.size() < length)
                    uri += letters[random() % letters.size()];
                uris.push_back(uri);
                if (random() % 2) // equal in other memory
                    uris.push_back(QString(uri.constData(), uri.size()));
                if (random() % 2) { // differs only at the end
                    uri.chop(uri.back().isLowSurrogate() ? 2 : 1);
                    uris.push_back(uri + u'x');
                }
            }
            doc::Attributes attributes;
            for (int i = 0; i < 40; ++i) {
                const std::size_t uri = random() % uris.size();
                const QString prefix = QStringLiteral("p%1").arg(uri);
                attributes.push_back(
                    {uris[uri], QStringLiteral("a%1").arg(i), str("p0:<&"), prefix});
                if (i == int(uri)) // also one that is declared by itself
                    attributes.push_back({str(doc::kXmlnsNamespace), prefix, uris[uri], {}});
            }
            attributes.push_back({str(doc::kXmlnsNamespace), str("alone"), uris[0], {}});
            std::ranges::shuffle(attributes, random);
            const doc::Project project = withUnknown(read.project, attributes);
            HblSizes sizes;
            const auto refused = sizes.check(project, kWriter);
            QVERIFY2(!refused, qPrintable(refused ? refused->message : QString()));
            const HblEntries made = hblEntries(project, kWriter, {});
            QVERIFY(!made.error);
            const QByteArray text = bytes(made.entries, kSvg);
            const auto size = std::ranges::find(sizes.entries(), str(kSvg), &ZipSize::name);
            QCOMPARE(size->size, qint64(text.size()));

            // Read by Qt: all elements have them, in order, in the right namespace.
            std::vector<std::pair<QByteArray, QByteArray>> expected;
            for (const doc::Attribute& attribute : attributes)
                if (attribute.namespaceUri != QLatin1String(doc::kXmlnsNamespace))
                    expected.emplace_back(attribute.namespaceUri.toUtf8(), attribute.name.toUtf8());
            std::ranges::sort(expected);
            QXmlStreamReader xml(text);
            int elements = 0;
            while (!xml.atEnd()) {
                if (xml.readNext() != QXmlStreamReader::StartElement)
                    continue;
                std::vector<std::pair<QByteArray, QByteArray>> found;
                for (const auto& attribute : xml.attributes())
                    if (attribute.name().startsWith(u'a'))
                        found.emplace_back(attribute.namespaceUri().toUtf8(),
                                           attribute.name().toUtf8());
                if (found.empty())
                    continue;
                ++elements;
                QVERIFY(found == expected);
            }
            QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));
            QCOMPARE(elements, 5); // root, wrapper, layer, group and path
            const HblRead again = open(made.entries);
            QCOMPARE(codeOf(again), str("accepted"));
            const HblEntries same = hblEntries(again.project, kWriter, {});
            QVERIFY(bytes(same.entries, kSvg) == text);
        }
    }

    // 16 MiB for an attribute, as it is written, also for the namespace of a prefix.
    void longestNamespace() {
        const HblRead read = open(withPath("d=\"M 0 0 L 1 1\""));
        const qsizetype most = 16 << 20;
        struct Case {
            QString letter;
            int bytes;
        };
        for (const Case& c : {Case{str("u"), 1}, Case{str("&"), 5}, Case{str("\xE2\x82\xAC"), 3}})
            for (const bool over : {false, true}) {
                const qsizetype count = most / c.bytes + (over ? 1 : 0);
                doc::Project project = read.project;
                changeObject(project, {{c.letter.repeated(count), str("a"), {}, str("p")}});
                HblSizes sizes;
                const auto refused = sizes.check(project, kWriter);
                QCOMPARE(bool(refused), over);
                if (over) {
                    QCOMPARE(refused->code, str("limit"));
                    QCOMPARE(refused->object, str("v1"));
                    QCOMPARE(refused->allowed.value_or(0), qint64(most));
                    QCOMPARE(refused->measured.value_or(0), qint64(count * c.bytes));
                    continue;
                }
                const HblEntries made = hblEntries(project, kWriter, {});
                QVERIFY(!made.error);
                const auto size = std::ranges::find(sizes.entries(), str(kSvg), &ZipSize::name);
                QCOMPARE(size->size, qint64(bytes(made.entries, kSvg).size()));
            }
    }

    // To measure how long it takes to open a file with a URI of 1 MiB in each of REVIEW_SHEETS
    // sheets, used by REVIEW_OBJECTS objects with REVIEW_NAMES names each. At a62ddea 1 150 1
    // takes 1 s, 8 150 1 takes 8 s, 1 10 120 takes 8 s and 4 10 120 takes 41 s.
    void manySheetsWithLongNamespaces() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Takes minutes under the sanitizer");
#endif
        const int sheets = qEnvironmentVariableIntValue("REVIEW_SHEETS");
        if (!sheets)
            QSKIP("Only to measure.");
        QByteArray ids;
        Entries entries = project({});
        entries.resize(3);
        QByteArray names;
        for (int i = 0; i < qEnvironmentVariableIntValue("REVIEW_NAMES"); ++i)
            names += " p:a" + QByteArray::number(i) + "=\"\"";
        int next = 1;
        for (int i = 1; i <= sheets; ++i) {
            const QByteArray n = QByteArray::number(i);
            QByteArray paths;
            for (int k = 0; k < qEnvironmentVariableIntValue("REVIEW_OBJECTS"); ++k)
                paths += "<path id=\"v" + QByteArray::number(next++) + "\" d=\"M 0 0 L 1 1\"" +
                         names + "/>\n";
            ids += (i > 1 ? ",\"s" : "\"s") + n + '"';
            entries.push_back({str("sheets/s" + n + "/sheet.json"),
                               sheetJson("s" + n, layerJson("l" + n), "l" + n)});
            entries.push_back(
                {str("sheets/s" + n + "/vectors.svg"),
                 svg(layer("l" + n, paths), " xmlns:p=\"" + QByteArray(1 << 20, 'u') + '"')});
        }
        entries[2].bytes = "{\"name\":\"\",\"units\":\"mm\",\"size\":[10,20],\"sheets\":[" + ids +
                           "],\"next\":{\"s\":2000,\"l\":2000,\"v\":1000000}}\n";
        QElapsedTimer timer;
        timer.start();
        const HblRead read = open(entries);
        const qint64 both = timer.restart();
        (void)HblSizes().check(read.project, kWriter);
        qInfo("%d sheets: %lld ms to open, %lld of it to count, %s, read only: %s", sheets,
              static_cast<long long>(both), static_cast<long long>(timer.elapsed()),
              qPrintable(read.error ? read.error->message : str("accepted")),
              read.readOnly ? qPrintable(read.readOnly->message) : "no");
    }

    // To measure the same for 120 namespaces of REVIEW_SHORT_LENGTH characters (256 if not set),
    // with 5 bytes for each character in the file. Each of REVIEW_SHORT_OBJECTS objects in one
    // sheet names them all in a value. With REVIEW_SHORT_OWN=1 each object declares them itself,
    // so that no two have the memory of a namespace in common.
    void manyObjectsWithShorterNamespaces() {
#ifdef __SANITIZE_ADDRESS__
        QSKIP("Takes minutes under the sanitizer");
#endif
        const int objects = qEnvironmentVariableIntValue("REVIEW_SHORT_OBJECTS");
        if (!objects)
            QSKIP("Only to measure.");
        const int length = qEnvironmentVariableIntValue("REVIEW_SHORT_LENGTH");
        const bool own = qEnvironmentVariableIntValue("REVIEW_SHORT_OWN") != 0;
        QByteArray declarations;
        QByteArray value;
        for (int i = 0; i < 120; ++i) {
            const QByteArray prefix{1, char('A' + i % 26)};
            const QByteArray name = prefix + QByteArray::number(i / 26);
            declarations += " xmlns:" + name + "=\"" +
                            QByteArray(own ? "u" : "&amp;").repeated(length ? length : 256) + '"';
            value += name + ": ";
        }
        QByteArray paths;
        for (int i = 1; i <= objects; ++i)
            paths += "<path id=\"v" + QByteArray::number(i) + "\" d=\"M 0 0 L 1 1\"" +
                     (own ? declarations : QByteArray()) + " a=\"" + value + "\"/>\n";
        const QByteArray text =
            svg(layer("l1", paths) + layer("l2", {}), own ? QByteArray() : declarations);
        const qint64 size = text.size();
        QElapsedTimer timer;
        timer.start();
        const HblRead read = open(project(text, {}, "{\"s\":3,\"l\":4,\"v\":1000000}"));
        const qint64 both = timer.restart();
        (void)HblSizes().check(read.project, kWriter);
        qInfo("%lld bytes: %lld ms to open, %lld of it to count, %s, read only: %s",
              static_cast<long long>(size), static_cast<long long>(both),
              static_cast<long long>(timer.elapsed()),
              qPrintable(read.error ? read.error->message : str("accepted")),
              read.readOnly ? qPrintable(read.readOnly->message) : "no");
    }

    // The declaration that a value needs is one attribute more when it is written.
    void declarationOverTheAttributeLimit() {
        for (const int unknown : {125, 126}) { // besides id and d
            QByteArray more;
            for (int i = 0; i < unknown; ++i)
                more += " a" + QByteArray::number(i) + "=\"p:x\"";
            const Entries entries = project(svg(
                layer("l1", "<path id=\"v1\" d=\"M 0 0 L 1 1\"" + more + "/>\n") + layer("l2", {}),
                " xmlns:p=\"urn:1\""));
            const HblRead read = open(entries);
            QCOMPARE(codeOf(read), str("accepted"));
            QCOMPARE(read.readOnly.has_value(), unknown == 126);
            if (read.readOnly) {
                QCOMPARE(read.readOnly->code, str("limit"));
                QCOMPARE(read.readOnly->object, str("v1"));
            }
        }
    }

    // ---- Arcs

    // The points on an arc whose centre and radius are known before it is written.
    void arcsAgainstTheirCircle() {
        std::mt19937 random(29);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        for (int round = 0; round < 1000; ++round) {
            const geom::Vec2 centre{200 * unit(random) - 100, 200 * unit(random) - 100};
            const double radius = std::pow(10.0, 4 * unit(random) - 2);
            const double begin = 2 * std::numbers::pi * unit(random);
            const double sweep =
                (0.01 + 1.97 * unit(random)) * std::numbers::pi * (random() % 2 ? 1.0 : -1.0);
            const auto at = [&](double t) {
                const double angle = begin + t * sweep;
                return geom::Vec2{centre.x + radius * std::cos(angle),
                                  centre.y + radius * std::sin(angle)};
            };
            const auto number = [](double value) { return QByteArray::number(value, 'g', 17); };
            const geom::Vec2 from = at(0);
            const geom::Vec2 to = at(1);
            const QByteArray d = "M " + number(from.x) + ' ' + number(from.y) + " A " +
                                 number(radius) + ' ' + number(radius) + " 0 " +
                                 (std::abs(sweep) > std::numbers::pi ? "1 " : "0 ") +
                                 (sweep > 0 ? "1 " : "0 ") + number(to.x) + ' ' + number(to.y);
            const HblRead read = open(withPath("d=\"" + d + '"'));
            QVERIFY2(!read.error, d.constData());
            QCOMPARE(read.notes.size(), std::size_t(1));
            QCOMPARE(read.notes.front().code, str("repaired_arcs"));
            const auto& pieces = path(read.project, "v1").contours.front().segments();
            QCOMPARE(pieces.size(), std::size_t(std::abs(sweep) > std::numbers::pi ? 2 : 1));
            QVERIFY(pieces.front().start() == from && pieces.back().end() == to);
            const geom::Vec2 middle =
                pieces.size() == 2 ? pieces.front().end() : pieces.front().pointAt(0.5);
            // Near a half circle the radius says little about the middle.
            const double off = std::hypot(middle.x - at(0.5).x, middle.y - at(0.5).y);
            QVERIFY2(off < 1e-5 * radius + 1e-9, d + " is off by " + number(off));
            for (const geom::Segment& piece : pieces)
                QVERIFY(piece.kind() == geom::Segment::Kind::Arc && std::abs(piece.bulge()) <= 1);
        }
    }

    // The radii fit the bulge of the quarter, the flag asks for the other three.
    void largeFlagAgainstTheBulge() {
        if (!hobel::test::roundsToNearest())
            QSKIP("the radius worked out here is compared to the last digit");
        const double b = std::tan(std::numbers::pi / 8);
        const double c = std::sqrt(2.0);
        const QByteArray r = QByteArray::number((c * (1 + b * b)) / (4 * b), 'g', 17);
        const auto pieces = [&](const char* flags) {
            const HblRead read =
                open(withPath("d=\"M 1 0 A " + r + ' ' + r + " 0 " + flags + " 0 1\" h:bulges=\"" +
                              QByteArray::number(b, 'g', 17) + '"'));
            return std::pair(read.notes.size(),
                             path(read.project, "v1").contours.front().segments().size());
        };
        QCOMPARE(pieces("0 1"), std::pair(std::size_t(0), std::size_t(1)));
        QCOMPARE(pieces("1 1"), std::pair(std::size_t(1), std::size_t(2)));
        QCOMPARE(pieces("0 0"), std::pair(std::size_t(1), std::size_t(1)));
    }

    // A flat arc becomes a line, which is a repair even when its bulge was right.
    void flatArcWithItsBulge() {
        const Entries entries = withPath("d=\"M 0 0 A 2500000000 2500000000 0 0 1 1 0\" "
                                         "h:bulges=\"1e-10\"");
        HblRead read = open(entries);
        QCOMPARE(codeOf(read), str("accepted"));
        QVERIFY(path(read.project, "v1").contours.front().segments().front().kind() ==
                geom::Segment::Kind::Line);
        QCOMPARE(read.notes.size(), std::size_t(1));
        QCOMPARE(read.notes.front().code, str("repaired_arcs"));
        const HblEntries saved = hblEntries(read.project, kWriter, {}, read.sizes);
        QVERIFY(bytes(saved.entries, kSvg).contains("d=\"M 0 0 L 1 0\"/>"));
    }

    // ---- Ids and references

    void ids_data() {
        QTest::addColumn<Entries>("entries");
        QTest::addColumn<QString>("code");
        const QByteArray one = "<path id=\"v1\" d=\"M 0 0 L 1 1\"/>";
        const QByteArray layers = layer("l1", {}) + layer("l2", {});
        QTest::newRow("object on two sheets")
            << project(svg(layer("l1", one) + layer("l2", {})), svg(layer("l3", one)))
            << str("invalid_project");
        QTest::newRow("object on two layers")
            << project(svg(layer("l1", one) + layer("l2", one))) << str("invalid_project");
        QTest::newRow("object as its own group")
            << project(svg(layer("l1", "<g id=\"v1\">" + one + "</g>") + layer("l2", {})))
            << str("invalid_project");
        QTest::newRow("layer of another sheet")
            << project(svg(layers + layer("l3", {}))) << str("invalid_project");
        QTest::newRow("last layer missing")
            << project(svg(layer("l1", {}))) << str("invalid_project");
        QTest::newRow("largest numbers")
            << project(svg(layer("l1", QByteArray(one).replace("v1", "v9007199254740990")) +
                           layer("l2", {})),
                       {}, "{\"s\":3,\"l\":4,\"v\":9007199254740991}")
            << str("accepted");
        QTest::newRow("counter too large")
            << project(svg(layers), {}, "{\"s\":3,\"l\":4,\"v\":9007199254740992}")
            << str("invalid_project");
        QTest::newRow("counter as a fraction")
            << project(svg(layers), {}, "{\"s\":3,\"l\":4,\"v\":100.0}") << str("invalid_project");
        Entries twice = project(svg(layers));
        twice[5].bytes.replace("l3", "l2");
        twice[6].bytes.replace("l3", "l2");
        QTest::newRow("layer on two sheets") << twice << str("invalid_project");
    }
    void ids() {
        QFETCH(Entries, entries);
        QFETCH(QString, code);
        QCOMPARE(codeOf(open(entries)), code);
    }

    // ---- Outlines, numbers and versions

    void outlines_data() {
        QTest::addColumn<QByteArray>("d");
        QTest::addColumn<QString>("code");
        const auto row = [](const char* name, const QByteArray& d, const char* code) {
            QTest::newRow(name) << d << str(code);
        };
        const auto number = [&](const char* name, const QByteArray& x, const char* code) {
            row(name, "M 0 0 L " + x + " 1", code);
        };
        number("shortest", ".5", "accepted");
        number("exponent", "1E-3", "accepted");
        number("largest coordinate", "-1000000000", "accepted");
        number("beyond the largest", "1000000000.0000002", "invalid_project");
        number("64 bytes", "0." + QByteArray(61, '0') + "1", "accepted");
        number("65 bytes", "0." + QByteArray(62, '0') + "1", "limit");
        number("overflow", "1e999", "invalid_project");
        number("hexadecimal", "0x10", "invalid_project");
        number("NaN", "nan", "invalid_project");
        number("infinite", "inf", "invalid_project");
        number("comma for a point", "1,5 2", "invalid_project");
        number("Arabic digit", "\xD9\xA1", "invalid_project");
        row("empty", "", "invalid_project");
        row("only a start", "M 0 0", "invalid_project");
        row("start twice", "M 0 0 M 1 1 L 2 2", "invalid_project");
        row("no start", "L 1 1", "invalid_project");
        row("relative", "M 0 0 l 1 1", "invalid_project");
        row("horizontal", "M 0 0 H 1", "invalid_project");
        row("quadratic", "M 0 0 Q 1 1 2 0", "invalid_project");
        row("lower case end", "M 0 0 L 1 1 L 0 1 z", "invalid_project");
        row("line after the end", "M 0 0 L 1 1 L 0 1 Z L 2 2", "invalid_project");
        row("coordinate missing", "M 0 0 L 1", "invalid_project");
        row("arc with two radii", "M 0 0 A 1 2 0 0 1 2 0", "invalid_project");
        row("arc turned", "M 0 0 A 1 1 5 0 1 2 0", "invalid_project");
        row("arc without a radius", "M 0 0 A 0 0 0 0 1 2 0", "invalid_project");
        row("arc with radius below zero", "M 0 0 A -1 -1 0 0 1 2 0", "invalid_project");
        row("arc with flag 2", "M 0 0 A 1 1 0 2 1 2 0", "invalid_project");
        row("arc to its start", "M 0 0 A 1 1 0 0 1 0 0", "invalid_project");
    }
    void outlines() {
        QFETCH(QByteArray, d);
        QFETCH(QString, code);
        // Syntax outside the subset is "unsupported drawing syntax", wrong data another code.
        QString got = codeOf(open(withPath("d=\"" + d + '"')));
        if (got == u"unsupported" && code != u"accepted")
            got = str("invalid_project");
        QCOMPARE(got, code);
    }

    // Wherever it is in the outline, and also when there are bulges.
    void longNumbers() {
        const QByteArray longest = "0." + QByteArray(61, '0') + "1";
        const QByteArray over = "0." + QByteArray(62, '0') + "1";
        for (const char* d : {"M % 0 L 1 1", "M 0 0 L 1 %", "M 0 0 C 1 % 1 1 2 0",
                              "M 0 0 A 1 1 % 0 1 2 0", "M 0 0 A 1 1 0 0 1 2 %"})
            for (const char* more : {"", " h:bulges=\"1\"", " h:bulges=\"x\""}) {
                const auto with = [&](const QByteArray& number) {
                    return open(withPath("d=\"" + QByteArray(d).replace("%", number) + '"' + more));
                };
                const HblRead read = with(over);
                QVERIFY2(codeOf(read) == u"limit", d);
                QCOMPARE(read.error->object, str("v1"));
                QCOMPARE(*read.error->measured, 65);
                QCOMPARE(*read.error->allowed, 64);
                // A rotated arc is another problem.
                if (!QByteArray(d).contains("A 1 1 %"))
                    QCOMPARE(codeOf(with(longest)), str("accepted"));
            }
    }

    // "finite and invertible"
    void matrices_data() {
        QTest::addColumn<QByteArray>("matrix");
        QTest::addColumn<QString>("code");
        QTest::newRow("squeezed") << QByteArray("1,0,0,1e-13,0,0") << str("accepted");
        QTest::newRow("squeezed slanting")
            << QByteArray("1,1,1,1.0000000000001,5,5") << str("accepted");
        QTest::newRow("mirrored and tiny")
            << QByteArray("-1e-100,0,0,1e-100,0,0") << str("accepted");
        QTest::newRow("nothing left of y") << QByteArray("1,0,0,0,0,0") << str("invalid_project");
        QTest::newRow("a line") << QByteArray("1,2,2,4,0,0") << str("invalid_project");
        QTest::newRow("all zero") << QByteArray("0,0,0,0,0,0") << str("invalid_project");
    }
    void matrices() {
        QFETCH(QByteArray, matrix);
        QFETCH(QString, code);
        HblRead read = open(withPath(
            "d=\"M 0 0 L 1 0\" h:kind=\"ellipse\" h:params=\"" +
            escaped("{\"cx\":0,\"cy\":0,\"rx\":1,\"ry\":1,\"matrix\":[" + matrix + "]}") + '"'));
        QCOMPARE(codeOf(read), code);
        if (read.error)
            return;
        QVERIFY(!read.readOnly);
        // It can be moved, saved and opened again.
        doc::Session session(registry(), read.project);
        const auto moved = session.run(
            str("transform.move"), {{str("objects"), str("v1")}, {str("by"), QJsonArray{0.1, 0.3}}},
            doc::Author::Gui);
        QVERIFY2(moved, moved ? "" : qPrintable(moved.error().message));
        const HblEntries saved = hblEntries(session.project(), kWriter, {}, read.sizes);
        QVERIFY(!saved.error);
        const HblRead again = open(saved.entries);
        QCOMPARE(codeOf(again), str("accepted"));
        QVERIFY(path(again.project, "v1") == path(session.project(), "v1"));
    }

    void versions_data() {
        QTest::addColumn<QByteArray>("version");
        QTest::addColumn<QString>("code");
        QTest::newRow("later minor") << QByteArray("\"major\":1,\"minor\":99") << str("accepted");
        QTest::newRow("later major")
            << QByteArray("\"major\":2,\"minor\":0") << str("newer_version");
        QTest::newRow("major 0") << QByteArray("\"major\":0,\"minor\":9") << str("invalid_project");
        QTest::newRow("major as text")
            << QByteArray("\"major\":\"1\",\"minor\":0") << str("invalid_project");
        QTest::newRow("minor below zero")
            << QByteArray("\"major\":1,\"minor\":-1") << str("invalid_project");
        QTest::newRow("no minor") << QByteArray("\"major\":1") << str("invalid_project");
    }
    void versions() {
        QFETCH(QByteArray, version);
        QFETCH(QString, code);
        Entries entries = withPath("d=\"M 0 0 L 1 1\"");
        entries[1].bytes.replace("\"major\":1,\"minor\":0", version);
        const HblRead read = open(entries);
        QCOMPARE(codeOf(read), code);
        QCOMPARE(read.newer.has_value(), code == u"newer_version");
        if (read.error)
            return;
        const HblEntries fresh = hblEntries(read.project, kWriter);
        QVERIFY(bytes(fresh.entries, "manifest.json").contains(version));
    }

    // ---- Parameters

    void parameters_data() {
        QTest::addColumn<QByteArray>("kind");
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("outcome"); // a code, or "known" or "unknown"
        const auto row = [](const char* name, const char* kind, const QByteArray& json,
                            const char* outcome) {
            QTest::newRow(name) << QByteArray(kind) << json << str(outcome);
        };
        const QByteArray matrix = "\"matrix\":[1,0,0,1,0,0]";
        const QByteArray text = "{\"text\":\"A\",\"family\":\"F\",\"style\":\"\",\"weight\":400,"
                                "\"italic\":false,\"em\":1,\"align\":\"left\",\"letter_spacing\":0,"
                                "\"line_spacing\":1.2,\"x\":0,\"y\":0," +
                                matrix + "}";
        const auto other = [&](const char* name, const char* from, const char* to,
                               const char* outcome) {
            row(name, "text", QByteArray(text).replace(from, to), outcome);
        };
        row("text", "text", text, "known");
        other("weight 1000", "400", "1000", "known");
        other("weight 1001", "400", "1001", "invalid_project");
        other("weight 0", "400", "0", "invalid_project");
        other("weight with a fraction", "400", "400.5", "invalid_project");
        other("letters overlap", "\"letter_spacing\":0", "\"letter_spacing\":-1", "known");
        other("letters too close", "\"letter_spacing\":0", "\"letter_spacing\":-1.01",
              "invalid_project");
        other("lines on each other", "1.2", "0", "invalid_project");
        other("carriage return", "\"A\"", "\"A\\r\"", "invalid_project");
        other("lone surrogate", "\"A\"", "\"\\ud800\"", "invalid_json");
        other("noncharacter", "\"A\"", "\"\\uffff\"", "known");
        other("no family", "\"F\"", "\"\"", "invalid_project");
        other("null", "\"F\"", "null", "invalid_project");
        other("member twice", "\"x\":0", "\"x\":0,\"\\u0078\":0", "invalid_json");
        other("unknown member twice", "\"x\":0", "\"x\":0,\"b\":0,\"b\":0", "invalid_json");
        other("new align, bad weight", "\"left\",\"letter_spacing\":0",
              "\"new\",\"letter_spacing\":11", "invalid_project");
        other("new align", "left", "Left", "unknown");
        other("new member", "0]}", "0],\"shape\":1.50}", "unknown");
        row("kind in capitals", "Rectangle", "{" + matrix + "}", "unknown");
        row("polygon with 2", "polygon",
            "{\"cx\":0,\"cy\":0,\"radius\":1,\"vertices\":2,\"angle\":0," + matrix + "}",
            "invalid_project");
        row("polygon with 10000", "polygon",
            "{\"cx\":0,\"cy\":0,\"radius\":1,\"vertices\":10000,\"angle\":0," + matrix + "}",
            "known");
        row("star turned inside out", "star",
            "{\"cx\":0,\"cy\":0,\"outer\":1,\"inner\":1,\"tips\":5,\"angle\":0," + matrix + "}",
            "invalid_project");
        row("matrix of NaN", "ellipse",
            "{\"cx\":0,\"cy\":0,\"rx\":1,\"ry\":1,\"matrix\":[NaN,0,0,1,0,0]}", "invalid_json");
        row("matrix too large", "ellipse",
            "{\"cx\":0,\"cy\":0,\"rx\":1,\"ry\":1,\"matrix\":[1e999,0,0,1,0,0]}",
            "invalid_project");
    }
    void parameters() {
        QFETCH(QByteArray, kind);
        QFETCH(QByteArray, json);
        QFETCH(QString, outcome);
        const Entries entries =
            withPath("d=\"M 0 0 L 1 0\" h:kind=\"" + kind + "\" h:params=\"" + escaped(json) + '"');
        HblRead read = open(entries);
        if (outcome != u"known" && outcome != u"unknown") {
            QCOMPARE(codeOf(read), outcome);
            QCOMPARE(read.error->object, str("v1"));
            return;
        }
        QCOMPARE(codeOf(read), str("accepted"));
        QCOMPARE(read.notes.size(), std::size_t(outcome == u"unknown"));
        // Written without the original bytes, the parameters are those of the file.
        const HblEntries fresh = hblEntries(read.project, kWriter);
        QVERIFY(!fresh.error);
        QVERIFY2(bytes(fresh.entries, kSvg).contains("h:params=\"" + escaped(json) + '"'),
                 bytes(fresh.entries, kSvg).constData());
        QVERIFY(path(open(fresh.entries).project, "v1") == path(read.project, "v1"));
    }

    // ---- Saving

    // An undo gives back the bytes of the file, a repair never does.
    void undoAfterOpening() {
        Entries entries = withPath("d=\"M 0.0 0 L 1.50 1e0\"");
        entries.push_back({str("tools.json"), "{ }"});
        HblRead read = open(entries);
        doc::Session session(registry(), read.project);
        QVERIFY(session.run(str("transform.move"),
                            {{str("objects"), str("v1")}, {str("by"), QJsonArray{1, 0}}},
                            doc::Author::Gui));
        const HblEntries moved = hblEntries(session.project(), kWriter, {}, read.sizes);
        QVERIFY(bytes(moved.entries, kSvg).contains("M 1 0 L 2.5 1"));
        QCOMPARE(bytes(moved.entries, "tools.json"), QByteArray("{ }"));
        QVERIFY(hblEntries(read.project, kWriter, {}, read.sizes).entries == entries);

        const Entries bad = withPath("d=\"M 0 0 A 1 1 0 0 1 2 0\"");
        HblRead repaired = open(bad);
        const HblEntries saved = hblEntries(repaired.project, kWriter, {}, repaired.sizes);
        QVERIFY(bytes(saved.entries, kSvg).contains("h:bulges=\"1\""));
        QCOMPARE(bytes(saved.entries, "project.json"), bytes(bad, "project.json"));
        QVERIFY(bytes(saved.entries, "manifest.json").contains("Review"));
    }

    // ---- Damage

    // Archives with wrong bytes anywhere, from the container to the project.
    void damagedArchives() {
        const Entries good =
            withObjects("<g id=\"v1\"><path id=\"v2\" d=\"M 0 0 A 1 1 0 0 1 2 0 Z\" "
                        "h:bulges=\"1\"/></g><path id=\"v3\" xmlns:p=\"urn:p\" p:a=\"&#9;\" "
                        "d=\"M 0 0 C 1 1 2 2 3 3\" h:kind=\"new\" h:params=\"{}\"/>");
        QByteArray whole;
        QBuffer buffer(&whole);
        QVERIFY(buffer.open(QIODevice::WriteOnly) && !writeZip(buffer, good, hblLimits()));
        std::mt19937 random(7);
        for (int round = 0; round < 5000; ++round) {
            QByteArray archive = whole;
            for (int i = 0; i <= round % 3; ++i) {
                const auto at = qsizetype(random() % std::size_t(archive.size()));
                if (random() % 8 == 0)
                    archive.truncate(at + 1);
                else
                    archive[at] = char(random());
            }
            Unzipped unzipped = readZip(archive, hblLimits());
            if (unzipped.error)
                continue;
            const HblRead read = open(std::move(unzipped.entries));
            QVERIFY(read.error || doc::problems(read.project).isEmpty());
        }
        // Without the checksums in the way: any bytes for any entry.
        for (int round = 0; round < 5000; ++round) {
            Entries entries = good;
            QByteArray& text = entries[1 + random() % (entries.size() - 1)].bytes;
            const auto at = qsizetype(random() % std::size_t(text.size()));
            if (random() % 4 == 0)
                text.truncate(at);
            else
                text[at] = char(random());
            const HblRead read = open(entries);
            if (read.error)
                QVERIFY(!read.error->offset ||
                        (*read.error->offset >= 0 && *read.error->offset <= text.size()));
        }
    }
};

HOBEL_TEST_MAIN(ReviewHblRead)
#include "review_hbl_read.moc"
