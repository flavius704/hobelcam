// SPDX-License-Identifier: EUPL-1.2
// Review of M1-28. A second writer, made from docs/hbl-format.md alone and as plain as
// possible, says what the bytes must be. The rest are the exact edges of the limits.
#include "doc/commands.h"
#include "doc/document.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "io/hbl_format.h"
#include "io/hbl_write.h"
#include "io/json.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QXmlStreamReader>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <random>

using namespace hobel;
using namespace hobel::io;

namespace {

const WriterInfo kWriter{QStringLiteral("Hobel\"CAM"), QStringLiteral("0.1.0")};

// ---- What the format says

QByteArray num(double value) {
    if (value == 0.0)
        return "0";
    char buffer[64];
    const auto end = std::to_chars(buffer, buffer + sizeof buffer, value).ptr;
    return QByteArray(buffer, end - buffer);
}

QByteArray quoted(const QString& text) {
    QByteArray out = "\"";
    for (const char32_t c : text.toUcs4()) {
        if (c == U'"' || c == U'\\')
            out += '\\';
        if (c < 0x20 || c == 0xFFFE || c == 0xFFFF)
            out += "\\u" + QByteArray::number(uint(c), 16).rightJustified(4, '0');
        else
            out += QString(QChar::fromUcs4(c)).toUtf8(); // fromUcs4 of QString drops U+FEFF
    }
    return out + '"';
}

QByteArray xml(const QByteArray& text) {
    QByteArray out;
    for (const char c : text) {
        if (c == '&')
            out += "&amp;";
        else if (c == '<')
            out += "&lt;";
        else if (c == '"')
            out += "&quot;";
        else if (c == '\t')
            out += "&#9;";
        else if (c == '\n')
            out += "&#10;";
        else if (c == '\r')
            out += "&#13;";
        else
            out += c;
    }
    return out;
}

QByteArray members(doc::Members unknown) {
    std::ranges::sort(unknown, {}, [](const doc::Member& m) { return m.name.toUtf8(); });
    QByteArray out;
    for (const doc::Member& member : unknown)
        out += ',' + quoted(member.name) + ':' + member.json;
    return out;
}

QByteArray attributes(const doc::Attributes& unknown) {
    std::map<QByteArray, QByteArray> prefixes;
    std::map<std::pair<QByteArray, QByteArray>, QByteArray> others;
    for (const doc::Attribute& a : unknown) {
        if (a.namespaceUri == QLatin1String(doc::kXmlnsNamespace)) {
            prefixes[a.name.toUtf8()] = a.value.toUtf8();
            continue;
        }
        if (!a.prefix.isEmpty() && a.prefix != u"h" && a.prefix != u"xml")
            prefixes[a.prefix.toUtf8()] = a.namespaceUri.toUtf8();
        const QByteArray prefix = a.prefix.isEmpty() ? QByteArray() : a.prefix.toUtf8() + ':';
        others[{a.namespaceUri.toUtf8(), a.name.toUtf8()}] =
            ' ' + prefix + a.name.toUtf8() + "=\"" + xml(a.value.toUtf8()) + '"';
    }
    QByteArray out;
    for (const auto& [prefix, uri] : prefixes)
        out += " xmlns:" + prefix + "=\"" + xml(uri) + '"';
    for (const auto& [name, text] : others)
        out += text;
    return out;
}

QByteArray colour(const doc::Colour& c) {
    const char* digits = "0123456789ABCDEF";
    QByteArray out = "#";
    for (const int part : {int(c.red), int(c.green), int(c.blue)}) {
        out += digits[part / 16];
        out += digits[part % 16];
    }
    return out;
}

QByteArray parameters(const doc::Path& path, QByteArray& kind) {
    QByteArray p;
    if (const auto* r = std::get_if<doc::RectangleShape>(&path.live)) {
        kind = "rectangle";
        p = "\"x\":" + num(r->x) + ",\"y\":" + num(r->y) + ",\"width\":" + num(r->width) +
            ",\"height\":" + num(r->height) + ",\"radius\":" + num(r->radius);
    } else if (const auto* e = std::get_if<doc::EllipseShape>(&path.live)) {
        kind = "ellipse";
        p = "\"cx\":" + num(e->cx) + ",\"cy\":" + num(e->cy) + ",\"rx\":" + num(e->rx) +
            ",\"ry\":" + num(e->ry);
    } else if (const auto* g = std::get_if<doc::PolygonShape>(&path.live)) {
        kind = "polygon";
        p = "\"cx\":" + num(g->cx) + ",\"cy\":" + num(g->cy) + ",\"radius\":" + num(g->radius) +
            ",\"vertices\":" + QByteArray::number(g->vertices) + ",\"angle\":" + num(g->angle);
    } else if (const auto* s = std::get_if<doc::StarShape>(&path.live)) {
        kind = "star";
        p = "\"cx\":" + num(s->cx) + ",\"cy\":" + num(s->cy) + ",\"outer\":" + num(s->outer) +
            ",\"inner\":" + num(s->inner) + ",\"tips\":" + QByteArray::number(s->tips) +
            ",\"angle\":" + num(s->angle);
    } else if (const auto* t = std::get_if<doc::TextShape>(&path.live)) {
        kind = "text";
        const char* align = t->align == doc::TextAlign::Left     ? "left"
                            : t->align == doc::TextAlign::Center ? "center"
                                                                 : "right";
        p = "\"text\":" + quoted(t->text) + ",\"family\":" + quoted(t->family) +
            ",\"style\":" + quoted(t->style) + ",\"weight\":" + QByteArray::number(t->weight) +
            ",\"italic\":" + (t->italic ? "true" : "false") + ",\"em\":" + num(t->em) +
            ",\"align\":\"" + align + "\",\"letter_spacing\":" + num(t->letterSpacing) +
            ",\"line_spacing\":" + num(t->lineSpacing) + ",\"x\":" + num(t->x) +
            ",\"y\":" + num(t->y);
    }
    const geom::Transform& m = path.matrix;
    return '{' + p + ",\"matrix\":[" + num(m.a) + ',' + num(m.b) + ',' + num(m.c) + ',' + num(m.d) +
           ',' + num(m.e) + ',' + num(m.f) + ']' + members(path.unknownParams) + '}';
}

QByteArray point(geom::Vec2 p) {
    return ' ' + num(p.x) + ' ' + num(p.y);
}

QByteArray object(const doc::Object& object, int depth) {
    const QByteArray indent(2 * depth, ' ');
    const QByteArray id = " id=\"" + object.id.toUtf8() + '"';
    if (const auto* group = std::get_if<doc::Group>(&object.content)) {
        QByteArray out = indent + "<g" + id + attributes(object.unknown) + ">\n";
        for (const doc::ObjectPtr& child : group->children)
            out += ::object(*child, depth + 1);
        return out + indent + "</g>\n";
    }
    const auto& path = std::get<doc::Path>(object.content);
    QByteArrayList contours;
    QByteArrayList bulges;
    for (const geom::Contour& contour : path.contours) {
        QByteArray d = 'M' + point(contour.start());
        for (const geom::Segment& s : contour.segments()) {
            if (s.kind() == geom::Segment::Kind::Cubic) {
                d += " C" + point(s.control1()) + point(s.control2()) + point(s.end());
            } else if (s.kind() == geom::Segment::Kind::Line) {
                d += " L" + point(s.end());
            } else {
                // The random arcs are all at most a half turn and none is flat.
                const double b = s.bulge();
                const double dx = s.end().x - s.start().x;
                const double dy = s.end().y - s.start().y;
                const double c = std::sqrt(dx * dx + dy * dy);
                const QByteArray r = num((c * (1 + b * b)) / (4 * std::abs(b)));
                d += " A " + r + ' ' + r + (b > 0 ? " 0 0 1" : " 0 0 0") + point(s.end());
                bulges << num(b);
            }
        }
        contours << (contour.closed() ? d + " Z" : d);
    }
    QByteArray out = indent + "<path" + id + " d=\"" + contours.join(' ') + '"';
    if (!bulges.isEmpty())
        out += " h:bulges=\"" + bulges.join(' ') + '"';
    if (path.live.index() != 0) {
        QByteArray kind;
        const QByteArray text = parameters(path, kind);
        out += " h:kind=\"" + kind + "\" h:params=\"" + xml(text) + '"';
    }
    return out + attributes(object.unknown) + "/>\n";
}

QByteArray size(const doc::Size& size) {
    return "\"size\":[" + num(size.width) + ',' + num(size.height) + ']';
}

std::vector<ZipEntry> expected(const doc::Project& project) {
    std::vector<ZipEntry> out;
    out.push_back({QStringLiteral("mimetype"), "application/x-hobelcam"});
    out.push_back({QStringLiteral("manifest.json"),
                   "{\"major\":1,\"minor\":" + QByteArray::number(qint64(project.minorVersion)) +
                       ",\"writer\":" + quoted(kWriter.name) + ",\"version\":" +
                       quoted(kWriter.version) + members(project.unknownManifest) + "}\n"});
    QByteArrayList ids;
    for (const doc::SheetPtr& sheet : project.sheets)
        ids << '"' + sheet->id.toUtf8() + '"';
    out.push_back({QStringLiteral("project.json"),
                   "{\"name\":" + quoted(project.name) + ",\"units\":\"" +
                       (project.units == doc::Units::Inches ? "in" : "mm") + "\"," +
                       size(project.defaultSize) + ",\"sheets\":[" + ids.join(',') +
                       "],\"next\":{\"s\":" + QByteArray::number(qint64(project.next.sheet)) +
                       ",\"l\":" + QByteArray::number(qint64(project.next.layer)) +
                       ",\"v\":" + QByteArray::number(qint64(project.next.object)) +
                       members(project.unknownNext) + '}' + members(project.unknown) + "}\n"});
    for (const doc::SheetPtr& sheet : project.sheets) {
        const QString folder = QStringLiteral("sheets/") + sheet->id;
        QByteArrayList layers;
        const QByteArray w = num(sheet->size.width);
        const QByteArray h = num(sheet->size.height);
        QByteArray svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:h=\"urn:hobelcam:1\" "
                         "width=\"" +
                         w + "mm\" height=\"" + h + "mm\" viewBox=\"0 0 " + w + ' ' + h + '"' +
                         attributes(sheet->rootAttributes) + ">\n  <g transform=\"translate(0 " +
                         h + ") scale(1 -1)\" fill=\"none\" stroke-width=\"0.1\"" +
                         attributes(sheet->wrapperAttributes) + ">\n";
        for (const doc::LayerPtr& layer : sheet->layers) {
            layers << "{\"id\":\"" + layer->id.toUtf8() + "\",\"name\":" + quoted(layer->name) +
                          ",\"colour\":\"" + colour(layer->colour) +
                          "\",\"visible\":" + (layer->visible ? "true" : "false") +
                          ",\"locked\":" + (layer->locked ? "true" : "false") +
                          members(layer->unknown) + '}';
            svg += "    <g id=\"" + layer->id.toUtf8() + "\" stroke=\"" + colour(layer->colour) +
                   '"' + (layer->visible ? "" : " display=\"none\"") +
                   attributes(layer->unknownAttributes);
            if (layer->objects.empty()) {
                svg += "/>\n";
                continue;
            }
            svg += ">\n";
            for (const doc::ObjectPtr& object : layer->objects)
                svg += ::object(*object, 3);
            svg += "    </g>\n";
        }
        svg += "  </g>\n</svg>\n";
        out.push_back({folder + QStringLiteral("/sheet.json"),
                       "{\"id\":\"" + sheet->id.toUtf8() + "\",\"name\":" + quoted(sheet->name) +
                           ',' + size(sheet->size) + ",\"active\":\"" +
                           sheet->activeLayer.toUtf8() + "\",\"layers\":[" + layers.join(',') +
                           ']' + members(sheet->unknown) + "}\n"});
        out.push_back({folder + QStringLiteral("/vectors.svg"), svg});
    }
    std::map<QByteArray, ZipEntry> extensions;
    for (const auto& [name, bytes] : project.extensions)
        extensions[name.toUtf8()] = {name, bytes};
    for (const auto& [name, entry] : extensions)
        out.push_back(entry);
    return out;
}

// ---- Random projects

class Random {
public:
    explicit Random(unsigned seed) : m_random(seed) {}

    int below(int n) { return std::uniform_int_distribution<int>(0, n - 1)(m_random); }
    bool one(int n) { return below(n) == 0; }
    double between(double low, double high) {
        return std::uniform_real_distribution<double>(low, high)(m_random);
    }
    double coordinate() {
        switch (below(6)) {
        case 0:
            return -0.0;
        case 1:
            return below(200) - 100;
        case 2:
            return between(-1e9, 1e9);
        case 3:
            return between(-1e-9, 1e-9);
        case 4:
            return below(2) ? 1e9 : -1e9;
        default:
            return between(-2500, 2500);
        }
    }
    double length() { return std::max(1e-7, std::abs(coordinate())); }
    QString text() {
        static const std::vector<char32_t> characters = {
            U'a',   U'"',   U'\\',  U'/',   U'&',    U'<',    U'>',    U'\'',  U'\t',
            U'\n',  0x01,   0x1F,   0x7F,   0x85,    0xE9,    0x2028,  0xD7FF, 0xE000,
            0xFEFF, 0xFFFD, 0xFFFE, 0xFFFF, 0x10000, 0x1F600, 0x1FFFE, U' ',   0x10FFFF};
        std::u32string out;
        for (int i = below(8); i > 0; --i)
            out += characters[std::size_t(below(int(characters.size())))];
        return QString::fromStdU32String(out);
    }
    doc::Members unknown() {
        static const std::vector<QByteArray> values = {"null",
                                                       "1.50",
                                                       "-0",
                                                       "1E+2",
                                                       "[ 1 , 2 ]",
                                                       "{\"b\":\"\\u0041\\/\",\"a\":\"&<>\"}",
                                                       "\"\xC3\xA9\\n\"",
                                                       "123456789012345678901234567890",
                                                       "{\n\t\"x\" : [] }"};
        doc::Members out;
        while (one(2)) {
            const QString name = QStringLiteral("~") + text(); // never one of ours
            if (std::ranges::find(out, name, &doc::Member::name) == out.end())
                out.push_back({name, values[std::size_t(below(int(values.size())))]});
        }
        return out;
    }
    doc::Attributes attributes() {
        // The same prefix with another namespace on another element is allowed.
        const QString q = one(2) ? QStringLiteral("urn:q&\"<1") : QStringLiteral("urn:a");
        const QString value = QStringLiteral("\t\n\r&<>\"'\u00e9\U0001F600");
        const std::vector<doc::Attribute> all = {
            {{}, QStringLiteral("class"), value},
            {{}, QStringLiteral("Z"), {}},
            {q, QStringLiteral("b"), value, QStringLiteral("q")},
            {q, QStringLiteral("B"), {}, QStringLiteral("q")},
            {QStringLiteral("urn:z"), QStringLiteral("a"), {}, QStringLiteral("a.1")},
            {QStringLiteral("urn:hobelcam:1"), QStringLiteral("future"), value,
             QStringLiteral("h")},
            {QStringLiteral("urn:hobelcam:1"), QStringLiteral("other"), value,
             QStringLiteral("hob")},
            {QStringLiteral("http://www.w3.org/XML/1998/namespace"), QStringLiteral("space"),
             QStringLiteral("preserve"), QStringLiteral("xml")},
            {QStringLiteral("http://www.w3.org/2000/xmlns/"), QStringLiteral("alone"),
             QStringLiteral("urn:alone")},
            {QStringLiteral("http://www.w3.org/2000/xmlns/"), QStringLiteral("q"), q}};
        doc::Attributes out;
        for (const doc::Attribute& attribute : all)
            if (one(4))
                out.push_back(attribute);
        std::ranges::shuffle(out, m_random);
        return out;
    }
    geom::Contour contour() {
        geom::Vec2 at{coordinate(), coordinate()};
        geom::ContourBuilder builder(at);
        for (int i = 1 + below(5); i > 0; --i) {
            const geom::Vec2 end{at.x + between(1, 9), one(4) ? at.y : coordinate()};
            const bool inside = std::abs(end.x) <= 1e9;
            const geom::Vec2 to = inside ? end : geom::Vec2{0, end.y};
            if (one(3))
                builder.lineTo(to);
            else if (one(2))
                builder.arcTo(to, (one(2) ? 1 : -1) * (one(4) ? 1.0 : between(1e-6, 1)));
            else
                builder.cubicTo({coordinate(), coordinate()}, {coordinate(), coordinate()}, to);
            at = to;
        }
        return one(2) ? *builder.open() : *builder.close();
    }
    doc::Path path() {
        doc::Path path;
        for (int i = 1 + below(3); i > 0; --i)
            path.contours.push_back(contour());
        const double a = length();
        const double b = length();
        switch (below(8)) {
        case 0:
            path.live = doc::RectangleShape{coordinate(), coordinate(), a, b,
                                            one(2) ? 0.5 * std::min(a, b) : 0};
            break;
        case 1:
            path.live = doc::EllipseShape{coordinate(), coordinate(), a, b};
            break;
        case 2:
            path.live = doc::PolygonShape{coordinate(), coordinate(), a, one(2) ? 3 : 10000,
                                          between(-720, 720)};
            break;
        case 3:
            path.live = doc::StarShape{coordinate(), coordinate(),       a,
                                       0.5 * a,      one(2) ? 3 : 10000, between(-1e300, 1e300)};
            break;
        case 4: {
            doc::TextShape t;
            t.text = text();
            t.family = QStringLiteral("F") + text();
            t.style = text();
            t.weight = one(2) ? 1 : 1000;
            t.italic = one(2);
            t.em = a;
            t.align = one(3)   ? doc::TextAlign::Left
                      : one(2) ? doc::TextAlign::Center
                               : doc::TextAlign::Right;
            t.letterSpacing = one(2) ? -1 : 10;
            t.lineSpacing = one(2) ? 10 : 5e-324;
            t.x = coordinate();
            t.y = coordinate();
            path.live = t;
            break;
        }
        default:
            return path;
        }
        path.matrix = {between(1, 2), -0.0, between(-1, 1), -between(1, 2), coordinate(), 1e300};
        path.unknownParams = unknown();
        return path;
    }
    std::vector<doc::ObjectPtr> objects(doc::Project& project, int depth) {
        std::vector<doc::ObjectPtr> out;
        for (int i = (depth ? 1 : 0) + below(4); i > 0; --i) {
            doc::Object object;
            object.id = test::nextId(project, doc::IdKind::Object);
            if (depth < 4 && one(3))
                object.content = doc::Group{objects(project, depth + 1)};
            else
                object.content = path();
            object.unknown = attributes();
            out.push_back(std::make_shared<const doc::Object>(std::move(object)));
        }
        return out;
    }
    doc::Project project() {
        doc::Project project;
        project.name = text();
        project.units = one(2) ? doc::Units::Inches : doc::Units::Millimetres;
        project.defaultSize = {one(2) ? 1e6 : between(1, 3000), 5e-324};
        project.minorVersion = one(2) ? 0 : 9007199254740991;
        project.unknown = unknown();
        project.unknownNext = unknown();
        project.unknownManifest = unknown();
        for (int i = 1 + below(3); i > 0; --i) {
            doc::Sheet sheet;
            sheet.id = test::nextId(project, doc::IdKind::Sheet);
            sheet.name = text();
            sheet.size = {between(1, 3000), one(2) ? 1e6 : 0.1};
            for (int k = 1 + below(3); k > 0; --k) {
                doc::Layer layer;
                layer.id = test::nextId(project, doc::IdKind::Layer);
                layer.name = text();
                layer.colour = {std::uint8_t(below(256)), std::uint8_t(below(16)), 0};
                layer.visible = one(2);
                layer.locked = one(2);
                layer.unknown = unknown();
                layer.unknownAttributes = attributes();
                layer.objects = objects(project, 0);
                sheet.layers.push_back(std::make_shared<const doc::Layer>(std::move(layer)));
            }
            sheet.activeLayer = sheet.layers.back()->id;
            sheet.unknown = unknown();
            sheet.rootAttributes = attributes();
            sheet.wrapperAttributes = attributes();
            project.sheets.push_back(std::make_shared<const doc::Sheet>(std::move(sheet)));
        }
        std::ranges::reverse(project.sheets);
        for (const QString& name :
             {QStringLiteral("a/\uFFFD"), QStringLiteral("a/\U0001F600"), QStringLiteral("a/Z"),
              QStringLiteral("a/z"), QStringLiteral("tools.json"), QStringLiteral("a-b")})
            if (one(2))
                project.extensions[name] = "\0 \r\n" + name.toUtf8();
        return project;
    }

private:
    std::mt19937 m_random;
};

doc::ObjectPtr leaf(const char* id, geom::Contour contour) {
    doc::Path path;
    path.contours = {std::move(contour)};
    return std::make_shared<const doc::Object>(doc::Object{QLatin1String(id), std::move(path), {}});
}

doc::Project with(std::vector<doc::ObjectPtr> objects) {
    doc::Project project = test::emptyProject();
    project.next.object = 1000;
    project.sheets = {
        test::sheet(QStringLiteral("s1"), QStringLiteral("S"),
                    {test::layer(QStringLiteral("l1"), QStringLiteral("L"), std::move(objects))})};
    return project;
}

QByteArray svgOf(const doc::Project& project) {
    const HblEntries entries = hblEntries(project, kWriter);
    return entries.error ? entries.error->message.toUtf8() : entries.entries[4].bytes;
}

} // namespace

class ReviewHblWrite : public QObject {
    Q_OBJECT

private slots:
    void sameBytesAsASecondWriter() {
        int leaves = 0;
        for (unsigned seed = 0; seed < 60; ++seed) {
            const doc::Project project = Random(seed).project();
            const HblEntries entries = hblEntries(project, kWriter);
            QVERIFY2(!entries.error,
                     entries.error ? qPrintable(entries.error->message) : "no error");
            const std::vector<ZipEntry> wanted = expected(project);
            QCOMPARE(entries.entries.size(), wanted.size());
            for (std::size_t i = 0; i < wanted.size(); ++i) {
                QCOMPARE(entries.entries[i].name, wanted[i].name);
                QCOMPARE(entries.entries[i].bytes, wanted[i].bytes);
            }
            leaves += int(test::objectIds(project).size());

            HblSizes sizes;
            QVERIFY(!sizes.check(project, kWriter));
            QCOMPARE(sizes.entries().size(), wanted.size());
            for (std::size_t i = 0; i < wanted.size(); ++i)
                QCOMPARE(sizes.entries()[i].size, wanted[i].bytes.size());
        }
        QVERIFY(leaves > 500); // the test tests something
    }

    // Two other parsers get back what went in.
    void otherParsersReadIt() {
        for (unsigned seed = 1000; seed < 1030; ++seed) {
            const doc::Project project = Random(seed).project();
            for (const ZipEntry& entry : hblEntries(project, kWriter).entries) {
                if (entry.name.endsWith(QStringLiteral(".json")) &&
                    !project.extensions.contains(entry.name)) {
                    QVERIFY(!parseJson(entry.bytes).error);
                    QVERIFY(QJsonDocument::fromJson(entry.bytes).isObject());
                }
                if (!entry.name.endsWith(QStringLiteral(".svg")))
                    continue;
                QXmlStreamReader reader(entry.bytes);
                while (!reader.atEnd()) {
                    if (reader.readNext() != QXmlStreamReader::StartElement)
                        continue;
                    const QString id = reader.attributes().value(QStringLiteral("id")).toString();
                    const auto place =
                        id.startsWith(u'v') ? doc::findObject(project, id) : std::nullopt;
                    if (!place)
                        continue;
                    for (const doc::Attribute& a : place->object->unknown)
                        if (a.namespaceUri != QLatin1String(doc::kXmlnsNamespace))
                            QCOMPARE(reader.attributes().value(a.namespaceUri, a.name), a.value);
                    const auto* path = std::get_if<doc::Path>(&place->object->content);
                    const auto* text = path ? std::get_if<doc::TextShape>(&path->live) : nullptr;
                    if (!text)
                        continue;
                    const ParsedJson json = parseJson(
                        reader.attributes()
                            .value(QLatin1String(kHobelNamespace), QStringLiteral("params"))
                            .toUtf8());
                    QVERIFY(!json.error);
                    QCOMPARE(json.root.members().front().second.string(), text->text);
                }
                QVERIFY2(!reader.hasError(), qPrintable(reader.errorString()));
            }
        }
    }

    // Sizes kept through edits of decorated projects with a sheet, layer or object taken
    // from one version into the next.
    void keptSizesOfMovedParts() {
        std::mt19937 random(7);
        for (unsigned seed = 0; seed < 20; ++seed) {
            doc::Project project = Random(seed).project();
            HblSizes sizes;
            for (int step = 0; step < 25; ++step) {
                test::randomEdit(project, random);
                QVERIFY(!sizes.check(project, kWriter));
                const std::vector<ZipEntry> wanted = expected(project);
                QCOMPARE(sizes.entries().size(), wanted.size());
                for (std::size_t i = 0; i < wanted.size(); ++i) {
                    QCOMPARE(sizes.entries()[i].name, wanted[i].name);
                    QCOMPARE(sizes.entries()[i].size, wanted[i].bytes.size());
                }
                const HblEntries entries = hblEntries(project, kWriter, {}, sizes);
                QVERIFY(!entries.error);
                QCOMPARE(entries.entries, wanted);
            }
        }
    }

    void arcs() {
        // Just above a half turn: two arcs that meet on the circle. A half turn stays one.
        const auto d = [](double bulge) {
            const QByteArray svg = svgOf(
                with({leaf("v1", *geom::ContourBuilder({0, 0}).arcTo({0, 10}, bulge).open())}));
            return svg;
        };
        if (hobel::test::roundsToNearest()) // 5 exactly
            QVERIFY(d(-1).contains("d=\"M 0 0 A 5 5 0 0 0 0 10\" h:bulges=\"-1\"/>"));
        const QByteArray more = d(-std::nextafter(1.0, 2.0));
        QCOMPARE(more.count(" A "), 2);
        QVERIFY(!more.contains(" 0 0 1 "));
        // Above a half turn, over a chord of 6 with a rise of 4: by (3, -4), below the chord,
        // to the end. Both halves have the bulge tan(atan(4/3) / 2) = 1/2 and the radius 25/8.
        const QByteArray major = svgOf(
            with({leaf("v1", *geom::ContourBuilder({0, 0}).arcTo({6, 0}, 4.0 / 3.0).open())}));
        const QRegularExpressionMatch halves =
            QRegularExpression(
                QStringLiteral(
                    "d=\"M 0 0 A (\\S+) \\1 0 0 1 (\\S+) (\\S+) A (\\S+) \\4 0 0 1 6 0\" "
                    "h:bulges=\"(\\S+) (\\S+)\"/>"))
                .match(QString::fromUtf8(major));
        QVERIFY2(halves.hasMatch(), major.constData());
        const double wanted[] = {3.125, 3, -4, 3.125, 0.5, 0.5};
        for (int i = 0; i < 6; ++i)
            QVERIFY2(std::abs(halves.captured(i + 1).toDouble() - wanted[i]) < 1e-12,
                     major.constData());
        // Nearly a full turn: 50 mm across, from a gap of a millionth.
        const QByteArray most =
            svgOf(with({leaf("v1", *geom::ContourBuilder({0, 0}).arcTo({0, 1e-6}, 1e8).open())}));
        QCOMPARE(most.count(" A "), 2);
        // The point where this one is split is too far away for the format.
        QVERIFY(hblEntries(
                    with({leaf("v1", *geom::ContourBuilder({0, 0}).arcTo({0, 10}, 1e15).open())}),
                    kWriter)
                    .error);

        // A rise of exactly the limit is still an arc: 2 * 1e-9 / 2.
        const QByteArray flat =
            svgOf(with({leaf("v1", *geom::ContourBuilder({0, 0}).arcTo({2, 0}, 1e-9).open())}));
        QVERIFY2(flat.contains(" h:bulges=\"1e-09\"/>"), flat.constData());
        if (hobel::test::roundsToNearest())
            QVERIFY2(flat.contains("d=\"M 0 0 A 499999999.99999994 499999999.99999994 0 0 1 2 0\""),
                     flat.constData());
        const QByteArray line =
            svgOf(with({leaf("v1", *geom::ContourBuilder({0, 0}).arcTo({2, 0}, 9.9e-10).open())}));
        QVERIFY2(line.contains("d=\"M 0 0 L 2 0\"/>"), line.constData());

        // A closed contour of two half turns has no line of length zero before Z.
        const QByteArray circle = svgOf(with({leaf(
            "v1", *geom::ContourBuilder({0, 0}).arcTo({4, 0}, 1).arcTo({-0.0, -0.0}, 1).close())}));
        QVERIFY2(circle.contains("d=\"M 0 0 A 2 2 0 0 1 4 0 A 2 2 0 0 1 0 0 Z\" h:bulges=\"1 1\""),
                 circle.constData());
    }

    // The largest entry and archive that fit, and one byte more.
    void byteLimits() {
        const auto refusal = [](const std::optional<FileError>& error) {
            return error ? error->entry + u' ' + error->code + u' ' +
                               QString::number(error->measured.value_or(-1)) + u' ' +
                               QString::number(error->allowed.value_or(-1))
                         : QString();
        };
        constexpr qint64 mib = 1 << 20;
        const auto measure = [](const doc::Project& project, const char* name) {
            HblSizes sizes;
            const auto error = sizes.check(project, kWriter);
            for (const ZipSize& entry : sizes.entries())
                if (!error && entry.name == QLatin1String(name))
                    return entry.size;
            return qint64(-1);
        };

        // JSON entries, and the smaller manifest. "\u0001" counts as six.
        doc::Project project = with({});
        project.name.clear();
        const qint64 plain = measure(project, "project.json");
        project.name = QString(qsizetype(8 * mib - plain - 6), u'x') + QChar(1);
        QCOMPARE(measure(project, "project.json"), 8 * mib);
        project.name += u'x';
        QCOMPARE(refusal(HblSizes().check(project, kWriter)),
                 QStringLiteral("project.json limit 8388609 8388608"));

        project = with({});
        const qint64 manifest = measure(project, "manifest.json");
        project.unknownManifest = {{QStringLiteral("m"), "\"\""}};
        const qint64 member = measure(project, "manifest.json");
        QCOMPARE(member, manifest + 7);
        project.unknownManifest.front().json = '"' + QByteArray(65536 - member, 'x') + '"';
        QCOMPARE(measure(project, "manifest.json"), 65536);
        project.unknownManifest.front().json = '"' + QByteArray(65537 - member, 'x') + '"';
        QCOMPARE(refusal(HblSizes().check(project, kWriter)),
                 QStringLiteral("manifest.json limit 65537 65536"));

        const auto noted = [&](qsizetype length) {
            doc::Project result = with({});
            auto sheet = std::make_shared<doc::Sheet>(*result.sheets.front());
            sheet->unknown = {{QStringLiteral("m"), '"' + QByteArray(length, 'x') + '"'}};
            result.sheets = {sheet};
            return result;
        };
        const qint64 sheetJson = measure(noted(0), "sheets/s1/sheet.json");
        QCOMPARE(measure(noted(qsizetype(8 * mib - sheetJson)), "sheets/s1/sheet.json"), 8 * mib);
        QCOMPARE(refusal(HblSizes().check(noted(qsizetype(8 * mib - sheetJson + 1)), kWriter)),
                 QStringLiteral("sheets/s1/sheet.json limit 8388609 8388608"));

        // vectors.svg, from attributes of 16 MiB each, which is their own limit.
        doc::Attribute big{{}, QStringLiteral("a"), QString(qsizetype(16 * mib), u'x')};
        const auto tagged = [&](qsizetype last, int bigOnes = 7) {
            doc::Project result = with({});
            auto sheet = std::make_shared<doc::Sheet>(*result.sheets.front());
            for (int i = 0; i < bigOnes; ++i) {
                big.name = QStringLiteral("a%1").arg(i);
                sheet->rootAttributes.push_back(big);
            }
            sheet->rootAttributes.push_back({{}, QStringLiteral("a7"), QString(last, u'x')});
            result.sheets = {sheet};
            return result;
        };
#ifndef __SANITIZE_ADDRESS__ // where this alone takes a minute
        // Seven times ` a0=""` and what is in them, without writing them all once more.
        const qint64 rest = measure(tagged(0, 0), "sheets/s1/vectors.svg") + 7 * (6 + 16 * mib);
        QCOMPARE(measure(tagged(qsizetype(128 * mib - rest)), "sheets/s1/vectors.svg"), 128 * mib);
        QCOMPARE(refusal(HblSizes().check(tagged(qsizetype(128 * mib - rest + 1)), kWriter)),
                 QStringLiteral("sheets/s1/vectors.svg limit 134217729 134217728"));
#endif
        big.value += u'x';
        QCOMPARE(refusal(HblSizes().check(tagged(0, 1), kWriter)),
                 QStringLiteral("sheets/s1/vectors.svg limit 16777217 16777216"));

        // The archive with 30 + 46 bytes and two names for each entry and 22 at the end.
        project = with({});
        HblSizes sizes;
        QVERIFY(!sizes.check(project, kWriter));
        qint64 archive = 22;
        for (const ZipSize& entry : sizes.entries())
            archive += 76 + 2 * entry.name.size() + entry.size;
        const QByteArray most(qsizetype(128 * mib), 'x'); // shared by all
        for (const char* name : {"a", "b", "c"})
            project.extensions[QLatin1String(name)] = most;
        archive += 3 * (78 + 128 * mib) + 78;
        project.extensions[QStringLiteral("d")] =
            QByteArray::fromRawData(most.constData(), qsizetype(512 * mib - archive));
        QVERIFY(!HblSizes().check(project, kWriter));
        project.extensions[QStringLiteral("d")] =
            QByteArray::fromRawData(most.constData(), qsizetype(512 * mib - archive + 1));
        QCOMPARE(refusal(HblSizes().check(project, kWriter)),
                 QStringLiteral(" limit 536870913 536870912"));
    }

    // Counts at their limit are allowed.
    void countsAtTheLimit() {
        doc::Project project = with({});
        project.sheets.resize(1024, project.sheets.front());
        // The same entry again is all that is wrong.
        auto error = HblSizes().check(project, kWriter);
        QVERIFY(error && error->code != QStringLiteral("limit"));

        project = with({});
        auto sheet = std::make_shared<doc::Sheet>(*project.sheets.front());
        sheet->layers.resize(65536, sheet->layers.front());
        project.sheets = {sheet};
        error = HblSizes().check(project, kWriter);
        QVERIFY(!error || error->entry.endsWith(QStringLiteral("sheet.json")));

        project = with({});
        for (int i = 0; i < 4091; ++i)
            project.extensions[QStringLiteral("e%1").arg(i)];
        QVERIFY(!HblSizes().check(project, kWriter));
    }

    // The deepest unknown members: 64 levels, counted from the top of the entry.
    void depthAtTheLimit() {
        const auto nested = [](int levels) {
            return doc::Members{
                {QStringLiteral("m"), QByteArray(levels, '[') + QByteArray(levels, ']')}};
        };
        const auto refused = [](const doc::Project& project) {
            const auto error = HblSizes().check(project, kWriter);
            return error.has_value();
        };
        doc::Project project = with({});
        project.unknown = nested(63);
        project.unknownNext = nested(62);
        project.unknownManifest = nested(63);
        QVERIFY(!refused(project));
        project.unknown = nested(64);
        QVERIFY(refused(project));
        project.unknown = {};
        project.unknownNext = nested(63);
        QVERIFY(refused(project));
        project.unknownNext = {};
        project.unknownManifest = nested(64);
        QVERIFY(refused(project));

        // Of a sheet, and of a layer: { "layers": [ { "m": ...
        const auto inSheet = [&](int ofSheet, int ofLayer) {
            doc::Project result = with({});
            auto sheet = std::make_shared<doc::Sheet>(*result.sheets.front());
            auto layer = std::make_shared<doc::Layer>(*sheet->layers.front());
            sheet->unknown = nested(ofSheet);
            layer->unknown = nested(ofLayer);
            sheet->layers.front() = layer;
            result.sheets = {sheet};
            return result;
        };
        QVERIFY(!refused(inSheet(63, 61)));
        QVERIFY(refused(inSheet(64, 1)));
        QVERIFY(refused(inSheet(1, 62)));
    }

    void cornersAtTheLimit() {
        const auto refused = [](const doc::Live& live) {
            doc::Path path;
            path.contours = {*geom::ContourBuilder({0, 0}).lineTo({1, 0}).lineTo({1, 1}).close()};
            path.live = live;
            return HblSizes()
                .check(with({std::make_shared<const doc::Object>(
                           doc::Object{QStringLiteral("v1"), path, {}})}),
                       kWriter)
                .has_value();
        };
        for (const int count : {3, 10000}) {
            QVERIFY(!refused(doc::PolygonShape{0, 0, 1, count, 0}));
            QVERIFY(!refused(doc::StarShape{0, 0, 2, 1, count, 0}));
        }
        for (const int count : {2, 10001}) {
            QVERIFY(refused(doc::PolygonShape{0, 0, 1, count, 0}));
            QVERIFY(refused(doc::StarShape{0, 0, 2, 1, count, 0}));
        }
        QVERIFY(refused(doc::StarShape{0, 0, 1, 1, 5, 0}));
    }

    // "Finite and invertible" is all the format asks of a matrix. The commands keep one that
    // Transform::inverse() finds too badly conditioned (flattens() in commands_transform.cpp),
    // so a project that holds one must stay savable.
    void squeezedMatrix() {
        doc::Path path;
        path.contours = {*geom::ContourBuilder({0, 0}).lineTo({1, 0}).lineTo({1, 1e-5}).close()};
        path.live = doc::RectangleShape{0, 0, 1, 1e8, 0};
        path.matrix = {1, 0, 0, 1e-13, 0, 0};
        const doc::Project project = with(
            {std::make_shared<const doc::Object>(doc::Object{QStringLiteral("v1"), path, {}})});
        QVERIFY(doc::problems(project).isEmpty());
        const auto error = HblSizes().check(project, kWriter);
        QVERIFY2(!error, error ? qPrintable(error->code + u": " + error->message) : "");
        QCOMPARE(hblEntries(project, kWriter).entries, expected(project));
    }

    // The border is where a determinant in binary64 is still a finite number other than zero.
    void matrixBorders() {
        // They lie where a product becomes zero or infinite.
        if (!hobel::test::roundsToNearest())
            QSKIP("only for sums rounded to the nearest number");
        const auto live = [](const geom::Transform& matrix) {
            doc::Path path;
            path.contours = {*geom::ContourBuilder({0, 0}).lineTo({1, 0}).lineTo({1, 1}).close()};
            path.live = doc::RectangleShape{0, 0, 1, 1, 0};
            path.matrix = matrix;
            return with(
                {std::make_shared<const doc::Object>(doc::Object{QStringLiteral("v1"), path, {}})});
        };
        constexpr double least = std::numeric_limits<double>::denorm_min();
        constexpr double most = std::numeric_limits<double>::max();
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        constexpr double endless = std::numeric_limits<double>::infinity();
        const geom::Transform kept[] = {
            {1, 0, 0, -1e-13, 0, 0},       // mirrored
            {0, 1e-13, 1, 0, 0, 0},        // mirrored about a diagonal
            {-1, 0, 0, 1e-300, 5, 6},      //
            {least, 0, 0, 1, 0, 0},        // the smallest determinant there is
            {1, 0, 0, -least, 0, 0},       //
            {1e-160, 0, 0, 1e-160, 0, 0},  // a denormal product
            {1e154, 0, 0, -1e154, 0, 0},   // nearly too large
            {most, 0, 0, 1, most, -most},  //
            {1, 1, 1, 1 + 0x1p-52, 0, 0}}; // as near to singular as numbers near 1 get
        for (const geom::Transform& matrix : kept) {
            const doc::Project project = live(matrix);
            const auto error = HblSizes().check(project, kWriter);
            QVERIFY2(!error, qPrintable(error ? error->message : QString()));
            QCOMPARE(hblEntries(project, kWriter).entries, expected(project));
        }
        const geom::Transform refused[] = {
            {0, 0, 0, 0, 0, 0},
            {1, 2, 2, 4, 0, 0},
            {1, 0, 0, -0.0, 0, 0},
            {1e-170, 0, 0, 1e-170, 0, 0},       // the product is zero
            {1e160, 0, 0, 1e160, 0, 0},         // or infinite
            {0, 1e160, 1e160, 0, 0, 0},         // minus infinite
            {1e160, 1e160, 1e160, 1e160, 0, 0}, // infinite less infinite
            {1, 0, 0, 1, none, 0},
            {1, 0, 0, 1, 0, endless}};
        for (const geom::Transform& matrix : refused) {
            const auto error = HblSizes().check(live(matrix), kWriter);
            QVERIFY(error);
            QCOMPARE(error->code, QStringLiteral("invalid_project"));
            QCOMPARE(error->object, QStringLiteral("v1"));
            QVERIFY(hblEntries(live(matrix), kWriter).entries.empty());
        }
    }

    // What the commands make of a matrix that can be saved can be saved again.
    void commandsKeepMatricesSavable() {
        doc::Registry registry;
        QVERIFY(doc::addTransformCommands(registry));
        std::mt19937 random(28);
        const auto pick = [&](std::initializer_list<double> values) {
            return *(values.begin() + random() % values.size());
        };
        int accepted = 0;
        int refused = 0;
        int squeezed = 0;
        for (int i = 0; i < 1500; ++i) {
            doc::Path path;
            path.contours = {
                *geom::ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).close()};
            path.live = doc::RectangleShape{0, 0, 1, 1, 0};
            const auto entry = [&] {
                return pick({0, 1, -1, 1e-13, -3e-13, 0x1p-60, 1e-155, 1e-310, 1e150, -1e153, 0.7});
            };
            path.matrix = {entry(), entry(), entry(), entry(), 0, 0};
            const doc::Project project = with(
                {std::make_shared<const doc::Object>(doc::Object{QStringLiteral("v1"), path, {}})});
            if (HblSizes().check(project, kWriter))
                continue;
            doc::Session session(registry, project);
            for (int step = 0; step < 6; ++step) {
                const QJsonArray origin{0, 0};
                const bool scale = random() % 2 == 0;
                const QJsonObject arguments =
                    scale ? QJsonObject{{QStringLiteral("objects"), QStringLiteral("v1")},
                                        {QStringLiteral("x"), pick({-1, 0.001, 0.5, 3, 1000})},
                                        {QStringLiteral("y"), pick({-1, 0.001, 0.5, 3, 1000})},
                                        {QStringLiteral("about"), origin}}
                          : QJsonObject{{QStringLiteral("objects"), QStringLiteral("v1")},
                                        {QStringLiteral("angle"), pick({45, 90, 13.7, 180})},
                                        {QStringLiteral("about"), origin}};
                const auto done = session.run(scale ? QStringLiteral("transform.scale")
                                                    : QStringLiteral("transform.rotate"),
                                              arguments, doc::Author::Cli);
                if (!done) {
                    const QString code = done.error().code;
                    QVERIFY2(code == QStringLiteral("degenerate") ||
                                 code == QStringLiteral("out_of_range"),
                             qPrintable(code + u": " + done.error().message));
                }
                ++(done ? accepted : refused);
                const auto error = HblSizes().check(*session.version(), kWriter);
                QVERIFY2(!error, qPrintable(error ? error->message : QString()));
                const auto& now = std::get<doc::Path>(
                    session.version()->sheets.front()->layers.front()->objects.front()->content);
                squeezed += !now.matrix.inverse();
            }
        }
        QVERIFY2(accepted > 1000 && refused > 100 && squeezed > 1000,
                 qPrintable(QStringLiteral("%1 %2 %3").arg(accepted).arg(refused).arg(squeezed)));
    }

    // A header or a caller may count on these codes.
    void codesOfRefusals() {
        doc::Project project = with({});
        project.extensions[QStringLiteral("sheets/s1/sheet.json")] = "x";
        const auto error = HblSizes().check(project, kWriter);
        QVERIFY(error);
        QCOMPARE(error->entry, QStringLiteral("sheets/s1/sheet.json"));
    }

    // Everything goes into an archive that reads back as the same entries.
    void throughTheArchive() {
        for (unsigned seed = 0; seed < 20; ++seed) {
            const HblEntries entries = hblEntries(Random(seed).project(), kWriter, "png");
            QBuffer archive;
            QVERIFY(archive.open(QIODevice::WriteOnly));
            QVERIFY(!writeZip(archive, entries.entries, hblLimits()));
            const Unzipped back = readZip(archive.data(), hblLimits());
            QVERIFY(!back.error);
            QCOMPARE(back.entries, entries.entries);
        }
    }
};

HOBEL_TEST_MAIN(ReviewHblWrite)
#include "review_hbl_write.moc"
