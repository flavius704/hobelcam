// SPDX-License-Identifier: EUPL-1.2
#include "io/hbl_write.h"

#include "geom/compare.h"
#include "geom/number.h"
#include "geom/tolerance.h"
#include "io/hbl_format.h"
#include "io/json.h"

#include <QHash>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <type_traits>
#include <utility>

namespace hobel::io {

namespace {

struct Utf8Order {
    bool operator()(QStringView a, QStringView b) const { return utf8Less(a, b); }
};

// ---- JSON

// What is wrong with a member kept from a file, whose object is `depth` objects and arrays
// deep.
std::optional<QString> problemOf(const doc::Member& member, int depth) {
    const ParsedJson alone = parseJson(member.json);
    if (alone.error || alone.root.text() != member.json)
        return QStringLiteral("The value of the member \"%1\" is not JSON.").arg(member.name);
    if (parseJson(QByteArray(depth, '[') + member.json + QByteArray(depth, ']')).error)
        return QStringLiteral("The member \"%1\" is nested too deeply.").arg(member.name);
    return std::nullopt;
}

// Adds members this version does not know after the known ones, which `known` lists. The
// object they belong to is `depth` objects and arrays deep. Gives what is wrong with them.
std::optional<QString> addUnknown(JsonWriter& json, const doc::Members& unknown,
                                  std::initializer_list<const char*> known, int depth) {
    if (unknown.empty())
        return std::nullopt;
    std::map<QStringView, const QByteArray*, Utf8Order> sorted;
    for (const doc::Member& member : unknown) {
        const bool clash = std::ranges::any_of(
            known, [&](const char* name) { return member.name == QLatin1String(name); });
        if (clash || !sorted.emplace(member.name, &member.json).second)
            return QStringLiteral("The member \"%1\" is there twice.").arg(member.name);
        if (auto problem = problemOf(member, depth))
            return problem;
    }
    for (const auto& [name, value] : sorted)
        json.name(name).kept(*value);
    return std::nullopt;
}

struct JsonText {
    std::optional<FileError> error;
    QByteArray bytes;
};

JsonText finished(JsonWriter& json, const std::optional<QString>& problem, const QString& entry) {
    if (problem)
        return {invalidProject(*problem, entry), {}};
    std::optional<QByteArray> text = json.take();
    if (!text)
        return {invalidProject(QStringLiteral("A name is not valid Unicode."), entry), {}};
    *text += '\n';
    return {std::nullopt, *std::move(text)};
}

JsonWriter& addSize(JsonWriter& json, const doc::Size& size) {
    return json.name(u"size").beginArray().number(size.width).number(size.height).endArray();
}

JsonText manifestText(const doc::Project& project, const WriterInfo& writer) {
    const QString entry = QLatin1String(kManifestEntry);
    if (writer.name.isEmpty() || writer.version.isEmpty())
        return {
            invalidProject(QStringLiteral("The writing program has no name or version."), entry),
            {}};
    if (project.minorVersion < 0 || project.minorVersion > doc::kLastIdNumber)
        return {invalidProject(QStringLiteral("The minor version is out of range."), entry), {}};
    JsonWriter json;
    json.beginObject();
    json.name(u"major").integer(kMajorVersion);
    json.name(u"minor").integer(project.minorVersion);
    json.name(u"writer").string(writer.name);
    json.name(u"version").string(writer.version);
    const auto problem =
        addUnknown(json, project.unknownManifest, {"major", "minor", "writer", "version"}, 1);
    json.endObject();
    return finished(json, problem, entry);
}

JsonText projectText(const doc::Project& project) {
    const QString entry = QLatin1String(kProjectEntry);
    if (project.name.contains(QChar(u'\0')))
        return {
            invalidProject(QStringLiteral("The name of the project has a NUL character."), entry),
            {}};
    JsonWriter json;
    json.beginObject();
    json.name(u"name").string(project.name);
    json.name(u"units").string(project.units == doc::Units::Inches ? u"in" : u"mm");
    addSize(json, project.defaultSize);
    json.name(u"sheets").beginArray();
    for (const doc::SheetPtr& sheet : project.sheets)
        json.string(sheet->id);
    json.endArray();
    json.name(u"next").beginObject();
    json.name(u"s").integer(project.next.sheet);
    json.name(u"l").integer(project.next.layer);
    json.name(u"v").integer(project.next.object);
    auto problem = addUnknown(json, project.unknownNext, {"s", "l", "v"}, 2);
    json.endObject();
    if (!problem)
        problem = addUnknown(json, project.unknown, {"name", "units", "size", "sheets", "next"}, 1);
    json.endObject();
    return finished(json, problem, entry);
}

// The entry of a layer in sheet.json. Gives the problem, if the format cannot hold it.
std::optional<QString> addLayer(JsonWriter& json, const doc::Layer& layer) {
    if (layer.name.contains(QChar(u'\0')))
        return QStringLiteral("The name of %1 has a NUL character.").arg(layer.id);
    json.beginObject();
    json.name(u"id").string(layer.id);
    json.name(u"name").string(layer.name);
    json.name(u"colour").string(colourText(layer.colour));
    json.name(u"visible").boolean(layer.visible);
    json.name(u"locked").boolean(layer.locked);
    auto problem =
        addUnknown(json, layer.unknown, {"id", "name", "colour", "visible", "locked"}, 3);
    json.endObject();
    return problem;
}

JsonText sheetText(const doc::Sheet& sheet) {
    const QString entry = sheetEntry(sheet.id);
    const auto refusal = [&entry](const QString& problem, const doc::Id& id) {
        return JsonText{invalidProject(problem, entry, id), {}};
    };
    if (sheet.name.contains(QChar(u'\0')))
        return refusal(QStringLiteral("The name of %1 has a NUL character.").arg(sheet.id),
                       sheet.id);
    JsonWriter json;
    json.beginObject();
    json.name(u"id").string(sheet.id);
    json.name(u"name").string(sheet.name);
    addSize(json, sheet.size);
    json.name(u"active").string(sheet.activeLayer);
    json.name(u"layers").beginArray();
    for (const doc::LayerPtr& layer : sheet.layers)
        if (const auto problem = addLayer(json, *layer))
            return refusal(*problem, layer->id);
    json.endArray();
    if (const auto problem =
            addUnknown(json, sheet.unknown, {"id", "name", "size", "active", "layers"}, 1))
        return refusal(*problem, sheet.id);
    json.endObject();
    return finished(json, std::nullopt, entry);
}

// Contours as the attributes d and h:bulges have them.
class PathText {
public:
    explicit PathText(QByteArray& d) : m_out(d) {}

    QByteArray bulges;
    qint64 segments = 0; // commands written, without the M of each contour
    // Whether all coordinates are, as the format wants. If not, the text means nothing.
    bool isInRange = true;

    void add(const geom::Contour& contour, bool first) {
        m_out += first ? "M" : " M";
        point(contour.start());
        for (const geom::Segment& segment : contour.segments())
            add(segment);
        // The last segment of a closed contour ends at its start, as the format wants.
        if (contour.closed())
            m_out += " Z";
    }

private:
    void add(const geom::Segment& segment) {
        const geom::Vec2 end = segment.end();
        if (segment.kind() == geom::Segment::Kind::Cubic) {
            ++segments;
            m_out += " C";
            point(segment.control1());
            point(segment.control2());
            point(end);
            return;
        }
        if (segment.kind() == geom::Segment::Kind::Arc) {
            const double bulge = segment.bulge();
            if (std::abs(bulge) > 1.0) {
                const auto [before, after] = segment.split(0.5);
                add(before);
                add(after);
                return;
            }
            const StoredArc arc = storedArc(segment.start(), end, bulge);
            if (geom::isExactlyAtMost(geom::tol::kFlatArc, arc.rise) && std::isfinite(arc.radius)) {
                ++segments;
                const std::string radius = geom::formatNumber(arc.radius);
                m_out += " A ";
                m_out += radius;
                m_out += ' ';
                m_out += radius;
                m_out += bulge > 0.0 ? " 0 0 1" : " 0 0 0";
                point(end);
                if (!bulges.isEmpty())
                    bulges += ' ';
                bulges += geom::formatNumber(bulge);
                return;
            }
        }
        ++segments;
        m_out += " L";
        point(end);
    }
    void number(double value) {
        // Also false for what is not a number.
        if (!(std::abs(value) <= doc::kLargestCoordinate)) {
            isInRange = false;
            return;
        }
        m_out += ' ';
        m_out += geom::formatNumber(value);
    }
    void point(geom::Vec2 p) {
        number(p.x);
        number(p.y);
    }

    QByteArray& m_out;
};

QString farCoordinate() {
    return QStringLiteral("A coordinate is not between -%1 and %1 mm.")
        .arg(doc::kLargestCoordinate, 0, 'f', 0);
}

// The parameters of a live shape or text, before XML escaping.
class Parameters {
public:
    explicit Parameters(const doc::Path& path) { std::visit(*this, path.live); }

    // Of a curve among them.
    qint64 segments() const { return m_segments; }

    // Not for an ordinary path.
    std::optional<QString> finish(const doc::Path& path, QByteArray& text) {
        if (m_problem)
            return m_problem;
        if (const auto* unknown = std::get_if<doc::UnknownShape>(&path.live)) {
            for (const doc::Member& member : unknown->params) {
                if (auto problem = checkKept(member))
                    return problem;
                m_names.insert(member.name);
                if (unknown->hasMatrix && member.name == u"matrix")
                    matrix(path.matrix);
                else if (auto problem = problemOf(member, 1))
                    return problem;
                else
                    m_json.name(member.name).kept(member.json);
            }
        } else {
            matrix(path.matrix);
        }
        for (const doc::Member& member : path.unknownParams)
            if (auto problem = checkKept(member))
                return problem;
        if (auto problem = addUnknown(m_json, path.unknownParams, {}, 1))
            return problem;
        m_json.endObject();
        std::optional<QByteArray> result = m_json.take();
        if (!result)
            return QStringLiteral("A parameter is not valid Unicode or not a number.");
        text = *std::move(result);
        return std::nullopt;
    }

    void operator()(std::monostate) { m_json.beginObject(); }
    void operator()(const doc::UnknownShape&) { m_json.beginObject(); }
    void operator()(const doc::RectangleShape& shape) {
        m_json.beginObject();
        number(u"x", shape.x).number(u"y", shape.y);
        number(u"width", shape.width).number(u"height", shape.height);
        number(u"radius", shape.radius);
    }
    void operator()(const doc::EllipseShape& shape) {
        m_json.beginObject();
        number(u"cx", shape.cx).number(u"cy", shape.cy);
        number(u"rx", shape.rx).number(u"ry", shape.ry);
    }
    void operator()(const doc::PolygonShape& shape) {
        m_json.beginObject();
        number(u"cx", shape.cx).number(u"cy", shape.cy).number(u"radius", shape.radius);
        name(u"vertices").integer(shape.vertices);
        number(u"angle", shape.angle);
    }
    void operator()(const doc::StarShape& shape) {
        m_json.beginObject();
        number(u"cx", shape.cx).number(u"cy", shape.cy);
        number(u"outer", shape.outer).number(u"inner", shape.inner);
        name(u"tips").integer(shape.tips);
        number(u"angle", shape.angle);
    }
    void operator()(const doc::TextShape& shape) {
        m_json.beginObject();
        lettering(shape);
        number(u"line_spacing", shape.lineSpacing);
        number(u"x", shape.x).number(u"y", shape.y);
    }
    void operator()(const doc::CurveTextShape& shape) {
        m_json.beginObject();
        lettering(shape);
        name(u"curve").beginObject();
        QByteArray d;
        PathText curve(d);
        curve.add(shape.curve, true);
        m_segments = curve.segments;
        if (!curve.isInRange)
            m_problem = farCoordinate();
        m_json.name(u"d").string(QString::fromLatin1(d));
        if (!curve.bulges.isEmpty())
            m_json.name(u"bulges").string(QString::fromLatin1(curve.bulges));
        for (const doc::Member& member : shape.unknownCurve)
            if (!m_problem && !isXmlText(QString::fromUtf8(member.json)))
                m_problem = notXml(member);
        if (auto problem = addUnknown(m_json, shape.unknownCurve, {"d", "bulges"}, 2);
            problem && !m_problem)
            m_problem = problem;
        m_json.endObject();
        number(u"offset", shape.offset);
        name(u"side").string(doc::sideName(shape.side));
        number(u"distance", shape.distance);
    }

private:
    // What both kinds of text begin with.
    template <typename Shape> void lettering(const Shape& shape) {
        name(u"text").string(shape.text);
        name(u"family").string(shape.family);
        name(u"style").string(shape.style);
        name(u"weight").integer(shape.weight);
        name(u"italic").boolean(shape.italic);
        number(u"em", shape.em);
        name(u"align").string(doc::alignName(shape.align));
        number(u"letter_spacing", shape.letterSpacing);
    }
    void matrix(const geom::Transform& m) {
        name(u"matrix").beginArray();
        for (const double value : {m.a, m.b, m.c, m.d, m.e, m.f})
            m_json.number(value);
        m_json.endArray();
    }
    std::optional<QString> checkKept(const doc::Member& member) const {
        if (m_names.contains(member.name))
            return QStringLiteral("The member \"%1\" is there twice.").arg(member.name);
        // Strings of our own have escapes for what XML cannot hold.
        if (!isXmlText(QString::fromUtf8(member.json)))
            return notXml(member);
        return std::nullopt;
    }
    static QString notXml(const doc::Member& member) {
        return QStringLiteral("XML cannot hold the value of the member \"%1\".").arg(member.name);
    }
    JsonWriter& name(QStringView name) {
        m_names.insert(name.toString());
        return m_json.name(name);
    }
    Parameters& number(QStringView member, double value) {
        name(member).number(value);
        return *this;
    }

    JsonWriter m_json;
    QSet<QString> m_names;
    qint64 m_segments = 0;
    std::optional<QString> m_problem; // the first one so far
};

// ---- SVG

void escape(QByteArrayView value, QByteArray& out) {
    qsizetype plain = 0; // where what needs no escape began
    for (qsizetype i = 0; i < value.size(); ++i) {
        const char* escaped = nullptr;
        switch (value[i]) {
        case '&':
            escaped = "&amp;";
            break;
        case '<':
            escaped = "&lt;";
            break;
        case '"':
            escaped = "&quot;";
            break;
        case '\t':
            escaped = "&#9;";
            break;
        case '\n':
            escaped = "&#10;";
            break;
        case '\r':
            escaped = "&#13;";
            break;
        default:
            continue;
        }
        out += value.sliced(plain, i - plain);
        out += escaped;
        plain = i + 1;
    }
    out += value.sliced(plain);
}

// What was found out about long namespace URIs. One can be megabytes long and stand for every
// attribute of thousands of objects, so each is looked at once, however often it is used. Long
// is what takes much more room than its prefix does where a file uses it: many of a few
// hundred characters on many objects add up to minutes just the same.
class LongUris {
public:
    struct Uri {
        QString text;         // keeps the memory from being used again
        qsizetype number = 0; // the same for equal ones
        qint64 bytes = 0;     // escaped
        bool isXmlText = false;
    };

    static bool isLong(const QString& uri) { return uri.size() > 16; }

    const Uri& look(const QString& uri) {
        const auto known = m_byMemory.constFind(uri.constData());
        if (known != m_byMemory.cend() && known->text.size() == uri.size())
            return *known;
        QByteArray escaped;
        escape(uri.toUtf8(), escaped);
        auto number = m_numbers.constFind(uri);
        if (number == m_numbers.cend())
            number = m_numbers.insert(uri, m_numbers.size());
        return *m_byMemory.insert(uri.constData(),
                                  {uri, *number, escaped.size(), io::isXmlText(uri)});
    }

    bool isXmlText(const QString& uri) {
        return isLong(uri) ? look(uri).isXmlText : io::isXmlText(uri);
    }
    bool areEqual(const QString& a, const QString& b) {
        if (a.size() != b.size())
            return false;
        return isLong(a) ? number(a) == number(b) : a == b;
    }
    // An order for any URIs: the short ones by their characters, then the long ones by number.
    bool isBefore(const QString& a, const QString& b) {
        if (isLong(a) != isLong(b))
            return isLong(b);
        return isLong(a) ? number(a) < number(b) : a < b;
    }

private:
    // By value, because looking at another one can move what look() refers to.
    qsizetype number(const QString& uri) { return look(uri).number; }

    QHash<const QChar*, Uri> m_byMemory;
    QHash<QString, qsizetype> m_numbers;
};

constexpr int kIndentation = 2; // spaces for each level

// Writes the lines of vectors.svg to a buffer, or stops at the first thing the format
// cannot hold. The sizes come from the same lines, so they cannot differ.
class SvgLines {
public:
    enum class For {
        File,
        Clipboard, // with the attributes of isClipAttribute()
        Size,      // long namespace URIs are left out and only counted
    };

    SvgLines(QByteArray& out, LongUris& uris, For purpose)
        : m_out(out), m_uris(uris), m_isForSize(purpose == For::Size),
          m_isForClipboard(purpose == For::Clipboard) {}

    // Bytes that are missing in the buffer.
    qint64 leftOut() const { return m_leftOut; }

    const std::optional<FileError>& error() const { return m_error; }
    // Of all outlines and of the curves that text stands along.
    qint64 segments() const { return m_segments; }

    void openRoot(const doc::Sheet& sheet) {
        const std::string width = geom::formatNumber(sheet.size.width);
        const std::string height = geom::formatNumber(sheet.size.height);
        start("svg", SvgElement::Root, sheet.id);
        attribute("xmlns", kSvgNamespace);
        attribute("xmlns:h", kHobelNamespace);
        attribute("width", width + "mm");
        attribute("height", height + "mm");
        if (!m_isForClipboard)
            attribute("viewBox", "0 0 " + width + ' ' + height);
        unknown(sheet.rootAttributes);
        finish(false);
    }
    void openWrapper(const doc::Sheet& sheet) {
        start("g", SvgElement::Wrapper, sheet.id);
        const std::string scale =
            m_isForClipboard ? "scale(" + std::string(kClipScale) + ") " : std::string();
        attribute("transform",
                  scale + "translate(0 " + geom::formatNumber(sheet.size.height) + ") scale(1 -1)");
        attribute("fill", "none");
        attribute("stroke-width", "0.1");
        unknown(sheet.wrapperAttributes);
        finish(false);
    }
    void openLayer(const doc::Layer& layer) {
        start("g", SvgElement::Layer, layer.id);
        attribute("id", layer.id.toUtf8());
        attribute("stroke", colourText(layer.colour).toUtf8());
        if (!layer.visible)
            attribute("display", "none");
        if (m_isForClipboard)
            nameLayer(layer);
        else
            unknown(layer.unknownAttributes);
        finish(layer.objects.empty());
    }
    void openGroup(const doc::Object& group) {
        start("g", SvgElement::Group, group.id);
        attribute("id", group.id.toUtf8());
        if (m_isForClipboard)
            attribute("h:group", "1");
        unknown(group.unknown);
        finish(false);
    }
    void close(const char* element) {
        --m_depth;
        indent();
        m_out += "</";
        m_out += element;
        m_out += ">\n";
    }

    void path(const doc::Object& object, const doc::Path& path) {
        start("path", SvgElement::Path, object.id);
        attribute("id", object.id.toUtf8());

        beginValue("d");
        PathText outline(m_out);
        for (const geom::Contour& contour : path.contours)
            outline.add(contour, &contour == &path.contours.front());
        m_segments += outline.segments;
        if (!outline.isInRange)
            refuse(farCoordinate());
        const QByteArray d = m_isForClipboard && !std::holds_alternative<std::monostate>(path.live)
                                 ? m_out.sliced(m_value)
                                 : QByteArray();
        endValue(kLargestAttribute, "Bytes in the outline of an object");
        if (!outline.bulges.isEmpty()) {
            beginValue("h:bulges");
            m_out += outline.bulges;
            endValue(kLargestAttribute, "Bytes in the bulges of an object");
        }

        if (!std::holds_alternative<std::monostate>(path.live)) {
            QByteArray parameters;
            std::optional<QString> problem = parameterProblem(path);
            if (!problem) {
                Parameters written(path);
                problem = written.finish(path, parameters);
                m_segments += written.segments();
            }
            if (problem)
                refuse(*problem);
            const QByteArray kind = kindName(path.live).toUtf8();
            attribute("h:kind", kind);
            beginValue("h:params");
            escape(parameters, m_out);
            endValue(kLargestParameters, "Bytes in the parameters of an object");
            if (m_isForClipboard)
                attribute("h:check", pathCheck(d, outline.bulges, kind, parameters));
        } else if (!path.unknownParams.empty()) {
            refuse(QStringLiteral("An ordinary path has parameters."));
        }
        unknown(object.unknown);
        finish(true);
    }

    // The object and everything in it.
    void object(const doc::Object& object) {
        if (const auto* path = std::get_if<doc::Path>(&object.content)) {
            this->path(object, *path);
            return;
        }
        openGroup(object);
        for (const doc::ObjectPtr& child : std::get<doc::Group>(object.content).children)
            this->object(*child);
        close("g");
    }

    // Everything.
    void sheet(const doc::Sheet& sheet) {
        openRoot(sheet);
        openWrapper(sheet);
        for (const doc::LayerPtr& layer : sheet.layers) {
            openLayer(*layer);
            for (const doc::ObjectPtr& object : layer->objects)
                this->object(*object);
            if (!layer->objects.empty())
                close("g");
        }
        close("g");
        close("svg");
    }

private:
    // The first problem counts.
    void refuse(const QString& problem) {
        if (!m_error)
            m_error = invalidProject(problem, {}, m_id);
    }

    void indent() { m_out += QByteArray(qsizetype(kIndentation) * m_depth, ' '); }
    void start(const char* name, SvgElement element, const doc::Id& id) {
        m_element = element;
        m_id = id;
        m_attributes = 0;
        indent();
        m_out += '<';
        m_out += name;
    }
    void finish(bool empty) {
        if (m_attributes > kMostAttributes && !m_error)
            m_error =
                overLimit("Attributes of an element", m_attributes, kMostAttributes, {}, m_id);
        m_out += empty ? "/>\n" : ">\n";
        if (!empty)
            ++m_depth;
    }

    void beginValue(QByteArrayView name) {
        ++m_attributes;
        m_out += ' ';
        m_out += name;
        m_out += "=\"";
        m_value = m_out.size();
    }
    void endValue(qint64 allowed, const char* what, qint64 leftOut = 0) {
        const qint64 size = m_out.size() - m_value + leftOut;
        m_leftOut += leftOut;
        if (size > allowed && !m_error)
            m_error = overLimit(what, size, allowed, {}, m_id);
        m_out += '"';
    }
    void attribute(QByteArrayView name, QByteArrayView value) {
        beginValue(name);
        escape(value, m_out);
        endValue(kLargestAttribute, "Bytes in an attribute");
    }

    void declaration(const QString& prefix, const QString& uri) {
        const QByteArray name = "xmlns:" + prefix.toUtf8();
        if (!m_isForSize || !LongUris::isLong(uri))
            return attribute(name, uri.toUtf8());
        beginValue(name);
        endValue(kLargestAttribute, "Bytes in an attribute", m_uris.look(uri).bytes);
    }

    // For Inkscape, which shows a group as a layer then, and for pasting, which makes the layer
    // again where there is none of that name.
    void nameLayer(const doc::Layer& layer) {
        JsonWriter json;
        const std::optional<QString> problem = addLayer(json, layer);
        const JsonText entry = finished(json, problem, {});
        if (entry.error)
            return refuse(entry.error->message);
        doc::Attributes attributes;
        for (const doc::Attribute& attribute : layer.unknownAttributes)
            if (!isClipAttribute(SvgElement::Layer, attribute.namespaceUri, attribute.name))
                attributes.push_back(attribute);
        const QString uri = QLatin1String(kInkscapeNamespace);
        // The prefix can mean something else in a layer that came from elsewhere.
        QString prefix = QStringLiteral("inkscape");
        const auto isTaken = [&](const doc::Attribute& attribute) {
            return attribute.namespaceUri == QLatin1String(doc::kXmlnsNamespace)
                       ? attribute.name == prefix && attribute.value != uri
                       : attribute.prefix == prefix && attribute.namespaceUri != uri;
        };
        while (std::ranges::any_of(attributes, isTaken))
            prefix += u'_';
        attributes.push_back({uri, QStringLiteral("groupmode"), QStringLiteral("layer"), prefix});
        attributes.push_back({uri, QStringLiteral("label"), layerLabel(layer.name), prefix});
        attributes.push_back({QLatin1String(kHobelNamespace), QStringLiteral("layer"),
                              QString::fromUtf8(entry.bytes.trimmed()), QStringLiteral("h")});
        m_isNaming = true;
        unknown(attributes);
        m_isNaming = false;
    }

    // For a file the order in it, by the bytes of UTF-8. For a size any order will do.
    bool isBefore(const doc::Attribute& a, const doc::Attribute& b) {
        if (m_uris.areEqual(a.namespaceUri, b.namespaceUri))
            return utf8Less(a.name, b.name);
        return m_isForSize ? m_uris.isBefore(a.namespaceUri, b.namespaceUri)
                           : utf8Less(a.namespaceUri, b.namespaceUri);
    }

    // Every element declares the prefixes that its own unknown attributes use, even if an
    // element around it does too, so that moving it elsewhere loses no meaning.
    void unknown(const doc::Attributes& attributes) {
        if (attributes.empty())
            return;
        std::map<QString, QString, Utf8Order> declarations; // URI by prefix
        std::vector<const doc::Attribute*> others;
        for (const doc::Attribute& attribute : attributes) {
            // What is shown here must not be hidden where it is pasted.
            if (m_isForClipboard && isLookAttribute(attribute.namespaceUri, attribute.name))
                continue;
            // Only from other SVG that got into a project. Ours are the right ones.
            if (m_isForClipboard && !m_isNaming &&
                isClipAttribute(m_element, attribute.namespaceUri, attribute.name))
                continue;
            // The value of a declaration is a URI.
            const bool declares = attribute.namespaceUri == QLatin1String(doc::kXmlnsNamespace);
            if (!isXmlName(attribute.name) ||
                !(declares ? m_uris.isXmlText(attribute.value) : isXmlText(attribute.value)))
                return refuse(
                    QStringLiteral("XML cannot hold the attribute \"%1\".").arg(attribute.name));
            if (!declares) {
                others.push_back(&attribute);
                continue;
            }
            if (!canDeclare(attribute.name, attribute.value) ||
                (m_element == SvgElement::Root && attribute.name == u"h") ||
                !declarations.emplace(attribute.name, attribute.value).second)
                return refuse(QStringLiteral("The namespace prefix \"%1\" cannot be declared.")
                                  .arg(attribute.name));
        }
        std::ranges::sort(others, [this](const doc::Attribute* a, const doc::Attribute* b) {
            return isBefore(*a, *b);
        });
        const doc::Attribute* before = nullptr;
        for (const doc::Attribute* attribute : others) {
            const bool twice = before && before->name == attribute->name &&
                               m_uris.areEqual(before->namespaceUri, attribute->namespaceUri);
            if (twice || isKnownAttribute(m_element, attribute->namespaceUri, attribute->name))
                return refuse(
                    QStringLiteral("The attribute \"%1\" is there twice.").arg(attribute->name));
            before = attribute;
            if (!canUsePrefix(*attribute, declarations))
                return refuse(QStringLiteral("The namespace of the attribute \"%1\" does not fit "
                                             "its prefix.")
                                  .arg(attribute->name));
        }
        for (const auto& [prefix, uri] : declarations)
            declaration(prefix, uri);
        for (const doc::Attribute* attribute : others) {
            const QString name = attribute->prefix.isEmpty()
                                     ? attribute->name
                                     : attribute->prefix + u':' + attribute->name;
            this->attribute(name.toUtf8(), attribute->value.toUtf8());
        }
    }

    // By the rules of "Namespaces in XML 1.0", and "h" is ours everywhere.
    bool canDeclare(const QString& prefix, const QString& uri) {
        return isXmlName(prefix) && prefix != u"xml" && prefix != u"xmlns" && !uri.isEmpty() &&
               m_uris.isXmlText(uri) && uri != QLatin1String(kXmlNamespace) &&
               uri != QLatin1String(doc::kXmlnsNamespace) &&
               (prefix != u"h" || uri == QLatin1String(kHobelNamespace));
    }
    // Adds the declaration the prefix needs.
    bool canUsePrefix(const doc::Attribute& attribute,
                      std::map<QString, QString, Utf8Order>& declarations) {
        const QString& uri = attribute.namespaceUri;
        if (uri.isEmpty() || attribute.prefix.isEmpty())
            return uri.isEmpty() && attribute.prefix.isEmpty() && attribute.name != u"xmlns";
        if (attribute.prefix == u"xml")
            return uri == QLatin1String(kXmlNamespace);
        if (attribute.prefix == u"h")
            return uri == QLatin1String(kHobelNamespace);
        return canDeclare(attribute.prefix, uri) &&
               m_uris.areEqual(declarations.try_emplace(attribute.prefix, uri).first->second, uri);
    }

    QByteArray& m_out;
    LongUris& m_uris;
    const bool m_isForSize;
    const bool m_isForClipboard;
    bool m_isNaming = false; // the attributes of isClipAttribute() are ours
    qint64 m_leftOut = 0;
    std::optional<FileError> m_error;
    qint64 m_segments = 0;
    int m_depth = 0;

    // The element being written.
    SvgElement m_element = SvgElement::Root;
    doc::Id m_id;
    qint64 m_attributes = 0;
    qsizetype m_value = 0; // where the value of the current attribute began
};

// ---- Sizes

// Of some lines of vectors.svg as they are without any indentation around them, so that
// they need no new count when what they belong to moves.
struct Count {
    qint64 bytes = 0;
    qint64 lines = 0;
    qint64 objects = 0;
    qint64 segments = 0;
    int groups = 0; // how deep they are nested

    qint64 bytesAt(int depth) const { return bytes + kIndentation * depth * lines; }
    void addInside(const Count& inner) {
        bytes += inner.bytesAt(1);
        lines += inner.lines;
        objects += inner.objects;
        segments += inner.segments;
        groups = std::max(groups, inner.groups);
    }
};

// What was counted: the item itself, which keeps its address from being used again, and
// for containers what is in them.
struct ObjectSize;
using ObjectSizes = std::shared_ptr<const std::vector<ObjectSize>>;
struct ObjectSize {
    doc::ObjectPtr item;
    Count count;
    ObjectSizes inside;
};
struct LayerSize {
    doc::LayerPtr item;
    Count count;
    ObjectSizes inside;
};
using LayerSizes = std::shared_ptr<const std::vector<LayerSize>>;
struct SheetSize {
    doc::SheetPtr item;
    Count count; // of vectors.svg
    qint64 json = 0;
    LayerSizes inside;
};

// Sizes for `items` in their order, from `before` where an item is the same, and from
// `measure`, which also gets what was known about the item with the same id or null.
// Stops at the first item that it gives no size for.
template <typename Size, typename Item, typename Measure>
bool update(const std::vector<Item>& items, const std::vector<Size>* before,
            std::vector<Size>& after, Measure measure) {
    // Most changes leave the beginning and the end of a long list alone.
    const std::size_t old = before ? before->size() : 0;
    const std::size_t common = std::min(old, items.size());
    std::size_t head = 0;
    while (head < common && (*before)[head].item == items[head])
        ++head;
    std::size_t tail = 0;
    while (tail < common - head && (*before)[old - 1 - tail].item == items[items.size() - 1 - tail])
        ++tail;
    QHash<QString, const Size*> byId;
    if (head + tail < items.size())
        for (std::size_t i = head; i < old - tail; ++i)
            byId.insert((*before)[i].item->id, &(*before)[i]);

    after.reserve(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i < head) {
            after.push_back((*before)[i]);
            continue;
        }
        if (items.size() - i <= tail) {
            after.push_back((*before)[old - (items.size() - i)]);
            continue;
        }
        const Size* known = byId.value(items[i]->id);
        if (known && known->item == items[i]) {
            after.push_back(*known);
            continue;
        }
        std::optional<Size> size = measure(items[i], known);
        if (!size)
            return false;
        after.push_back(*std::move(size));
    }
    return true;
}

// Counts what is new. The first error stays.
class Counter {
public:
    std::optional<FileError> error;

    std::optional<SheetSize> sheet(const doc::SheetPtr& sheet, const SheetSize* known) {
        const JsonText json = sheetText(*sheet);
        if (json.error)
            return fail(*json.error);
        SheetSize size{sheet, {}, json.bytes.size(), {}};
        const auto lines = [&](SvgLines& svg) {
            svg.openRoot(*sheet);
            svg.openWrapper(*sheet);
            svg.close("g");
            svg.close("svg");
        };
        std::vector<LayerSize> layers;
        if (!count(lines, 4, size.count) ||
            !update(sheet->layers, known ? known->inside.get() : nullptr, layers,
                    [this](const auto& item, const auto* old) { return layer(item, old); })) {
            error->entry = vectorsEntry(sheet->id);
            return std::nullopt;
        }
        Count inside;
        for (const LayerSize& layer : layers)
            inside.addInside(layer.count);
        size.count.addInside(inside);
        size.inside = std::make_shared<const std::vector<LayerSize>>(std::move(layers));
        return size;
    }

private:
    std::nullopt_t fail(FileError problem) {
        error = std::move(problem);
        return std::nullopt;
    }

    // Adds what `write` writes, which is `lines` lines and no objects.
    template <typename Write> bool count(Write write, qint64 lines, Count& count) {
        m_buffer.resize(0); // keeps the memory
        SvgLines svg(m_buffer, m_uris, SvgLines::For::Size);
        write(svg);
        if (svg.error()) {
            error = svg.error();
            return false;
        }
        count.bytes += m_buffer.size() + svg.leftOut();
        count.lines += lines;
        count.segments += svg.segments();
        return true;
    }

    // Adds the objects in a layer or group.
    bool objects(const std::vector<doc::ObjectPtr>& objects, const ObjectSizes& known, Count& count,
                 ObjectSizes& inside) {
        std::vector<ObjectSize> sizes;
        if (!update(objects, known.get(), sizes,
                    [this](const auto& item, const auto* old) { return object(item, old); }))
            return false;
        for (const ObjectSize& size : sizes)
            count.addInside(size.count);
        inside = std::make_shared<const std::vector<ObjectSize>>(std::move(sizes));
        return true;
    }

    std::optional<LayerSize> layer(const doc::LayerPtr& layer, const LayerSize* known) {
        LayerSize size{layer, {}, {}};
        const bool empty = layer->objects.empty();
        const auto lines = [&](SvgLines& svg) {
            svg.openLayer(*layer);
            if (!empty)
                svg.close("g");
        };
        if (!count(lines, empty ? 1 : 2, size.count) ||
            !objects(layer->objects, known ? known->inside : nullptr, size.count, size.inside))
            return std::nullopt;
        if (size.count.groups > doc::kDeepestGroup)
            for (const ObjectSize& object : *size.inside)
                if (object.count.groups > doc::kDeepestGroup)
                    return fail(overLimit("Depth of nested groups", object.count.groups,
                                          doc::kDeepestGroup, {}, object.item->id));
        return size;
    }

    std::optional<ObjectSize> object(const doc::ObjectPtr& object, const ObjectSize* known) {
        ObjectSize size{object, {}, {}};
        size.count.objects = 1;
        if (const auto* path = std::get_if<doc::Path>(&object->content)) {
            if (!count([&](SvgLines& svg) { svg.path(*object, *path); }, 1, size.count))
                return std::nullopt;
            return size;
        }
        const auto lines = [&](SvgLines& svg) {
            svg.openGroup(*object);
            svg.close("g");
        };
        if (!count(lines, 2, size.count) ||
            !objects(std::get<doc::Group>(object->content).children,
                     known ? known->inside : nullptr, size.count, size.inside))
            return std::nullopt;
        ++size.count.groups;
        return size;
    }

    QByteArray m_buffer;
    LongUris m_uris;
};

std::vector<QString> extensionNames(const doc::Project& project) {
    std::vector<QString> names;
    names.reserve(project.extensions.size());
    for (const auto& [name, bytes] : project.extensions)
        names.push_back(name);
    std::ranges::sort(names, utf8Less);
    return names;
}

// ---- Kept bytes

// Equal, but without comparing hundreds of megabytes that are the same memory.
bool sameBytes(const QByteArray& a, const QByteArray& b) {
    return a.size() == b.size() && (a.constData() == b.constData() || a == b);
}

bool sameExtensions(const doc::Project& a, const doc::Project& b) {
    return std::ranges::equal(a.extensions, b.extensions, [](const auto& x, const auto& y) {
        return x.first == y.first && sameBytes(x.second, y.second);
    });
}

bool sameProjectEntry(const doc::Project& a, const doc::Project& b) {
    return a.name == b.name && a.units == b.units && a.defaultSize == b.defaultSize &&
           a.next == b.next && a.unknown == b.unknown && a.unknownNext == b.unknownNext &&
           std::ranges::equal(
               a.sheets, b.sheets, {}, [](const auto& sheet) { return sheet->id; },
               [](const auto& sheet) { return sheet->id; });
}

bool sameSheetEntry(const doc::Sheet& a, const doc::Sheet& b) {
    return a.id == b.id && a.name == b.name && a.size == b.size && a.activeLayer == b.activeLayer &&
           a.unknown == b.unknown &&
           std::ranges::equal(a.layers, b.layers, [](const auto& x, const auto& y) {
               return x == y || (x->id == y->id && x->name == y->name && x->colour == y->colour &&
                                 x->visible == y->visible && x->locked == y->locked &&
                                 x->unknown == y->unknown);
           });
}

// Objects never change, so the same objects have the same lines. Equal copies count as
// changed, which only costs the original spelling of what somebody edited.
bool sameVectorsEntry(const doc::Sheet& a, const doc::Sheet& b) {
    return a.id == b.id && a.size == b.size && a.rootAttributes == b.rootAttributes &&
           a.wrapperAttributes == b.wrapperAttributes &&
           std::ranges::equal(a.layers, b.layers, [](const auto& x, const auto& y) {
               return x == y ||
                      (x->id == y->id && x->colour == y->colour && x->visible == y->visible &&
                       x->objects == y->objects && x->unknownAttributes == y->unknownAttributes);
           });
}

// The entries of `file` that a save of `project` keeps, by name.
class KeptEntries {
public:
    KeptEntries(const HblFile* file, const doc::Project& project) {
        if (!file)
            return;
        QHash<QString, const QByteArray*> entries;
        for (const ZipEntry& entry : file->entries)
            entries.insert(entry.name, &entry.bytes);
        bool all = true; // so far
        const auto keep = [&](const QString& name, bool same) {
            const QByteArray* bytes = same ? entries.value(name) : nullptr;
            if (bytes)
                m_kept.insert(name, bytes);
            all = all && bytes;
        };
        const doc::Project& before = file->project;
        keep(QLatin1String(kProjectEntry), sameProjectEntry(before, project));
        QHash<QString, const doc::Sheet*> sheets;
        for (const doc::SheetPtr& sheet : before.sheets)
            sheets.insert(sheet->id, sheet.get());
        for (const doc::SheetPtr& sheet : project.sheets) {
            const doc::Sheet* old = sheets.value(sheet->id);
            const bool same = old == sheet.get();
            keep(sheetEntry(sheet->id), same || (old && sameSheetEntry(*old, *sheet)));
            keep(vectorsEntry(sheet->id), same || (old && sameVectorsEntry(*old, *sheet)));
        }
        // The manifest names the program that made the last edit, and the preview shows the
        // project after it.
        if (all && before.minorVersion == project.minorVersion &&
            before.unknownManifest == project.unknownManifest && sameExtensions(before, project)) {
            keep(QLatin1String(kManifestEntry), true);
            m_all = all;
            if (const QByteArray* preview = entries.value(QLatin1String(kPreviewEntry)))
                m_kept.insert(QLatin1String(kPreviewEntry), preview);
        }
    }

    // Null if the entry has to be written.
    const QByteArray* find(const QString& name) const { return m_kept.value(name); }
    // Whether nothing at all changed, so that the preview, or having none, stays too.
    bool all() const { return m_all; }

private:
    QHash<QString, const QByteArray*> m_kept;
    bool m_all = false;
};

} // namespace

struct HblSizes::State {
    std::vector<SheetSize> sheets;
    std::vector<ZipSize> entries;
    std::shared_ptr<const HblFile> file;
};

HblSizes::HblSizes() : m_state(std::make_unique<State>()) {}
HblSizes::~HblSizes() = default;
HblSizes::HblSizes(HblSizes&&) noexcept = default;
HblSizes& HblSizes::operator=(HblSizes&&) noexcept = default;

const std::vector<ZipSize>& HblSizes::entries() const {
    return m_state->entries;
}

void HblSizes::setFile(std::shared_ptr<const HblFile> file) {
    m_state->file = std::move(file);
}

const std::shared_ptr<const HblFile>& HblSizes::file() const {
    return m_state->file;
}

std::optional<FileError> HblSizes::check(const doc::Project& project, const WriterInfo& writer) {
    // Before anything large is counted.
    if (qint64(project.sheets.size()) > kMostSheets)
        return overLimit("Sheets", qint64(project.sheets.size()), kMostSheets);
    qint64 layers = 0;
    for (const doc::SheetPtr& sheet : project.sheets)
        layers += qint64(sheet->layers.size());
    if (layers > doc::kMostLayers)
        return overLimit("Layers", layers, doc::kMostLayers);

    const JsonText manifest = manifestText(project, writer);
    if (manifest.error)
        return manifest.error;
    const JsonText own = projectText(project);
    if (own.error)
        return own.error;

    // Counts what the writer would print, also for an entry whose bytes are kept. So a file
    // that is within the limits only by a shorter spelling opens, but cannot be saved.
    State next;
    next.file = m_state->file;
    Counter counter;
    if (!update(project.sheets, &m_state->sheets, next.sheets,
                [&](const auto& item, const auto* old) { return counter.sheet(item, old); }))
        return counter.error;

    Count total;
    next.entries = {{QLatin1String(kMimetypeEntry), qint64(sizeof kMimetype) - 1},
                    {QLatin1String(kManifestEntry), manifest.bytes.size()},
                    {QLatin1String(kProjectEntry), own.bytes.size()}};
    for (const SheetSize& sheet : next.sheets) {
        total.addInside(sheet.count);
        next.entries.push_back({sheetEntry(sheet.item->id), sheet.json});
        next.entries.push_back({vectorsEntry(sheet.item->id), sheet.count.bytes});
    }
    if (total.objects > doc::kMostObjects)
        return overLimit("Objects", total.objects, doc::kMostObjects);
    if (total.segments > doc::kMostSegments)
        return overLimit("Segments", total.segments, doc::kMostSegments);
    const KeptEntries kept(next.file.get(), project);
    for (ZipSize& entry : next.entries)
        if (const QByteArray* bytes = kept.find(entry.name))
            entry.size = bytes->size();
    if (const QByteArray* bytes = kept.find(QLatin1String(kPreviewEntry)))
        next.entries.push_back({QLatin1String(kPreviewEntry), bytes->size()});
    for (const QString& name : extensionNames(project)) {
        if (name == QLatin1String(kPreviewEntry))
            return invalidProject(QStringLiteral("The preview cannot be an unknown entry."), name);
        next.entries.push_back({name, project.extensions.at(name).size()});
    }
    if (auto problem = checkZip(next.entries, hblLimits()))
        return problem;
    *m_state = std::move(next);
    return std::nullopt;
}

HblEntries hblEntries(const doc::Project& project, const WriterInfo& writer,
                      const QByteArray& preview) {
    HblSizes sizes;
    return hblEntries(project, writer, preview, sizes);
}

HblEntries hblEntries(const doc::Project& project, const WriterInfo& writer,
                      const QByteArray& preview, HblSizes& sizes) {
    if (const QStringList problems = doc::problems(project); !problems.isEmpty())
        return {invalidProject(problems.front()), {}};
    if (auto error = sizes.check(project, writer))
        return {std::move(error), {}};

    const KeptEntries kept(sizes.file().get(), project);
    HblEntries result;
    LongUris uris;
    const auto add = [&](const QString& name, QByteArray bytes) {
        result.entries.push_back({name, std::move(bytes)});
    };
    const auto addKept = [&](const QString& name) {
        const QByteArray* bytes = kept.find(name);
        if (bytes)
            add(name, *bytes);
        return bytes != nullptr;
    };
    add(QLatin1String(kMimetypeEntry), kMimetype);
    if (!addKept(QLatin1String(kManifestEntry)))
        add(QLatin1String(kManifestEntry), manifestText(project, writer).bytes);
    if (!addKept(QLatin1String(kProjectEntry)))
        add(QLatin1String(kProjectEntry), projectText(project).bytes);
    for (const doc::SheetPtr& sheet : project.sheets) {
        if (!addKept(sheetEntry(sheet->id)))
            add(sheetEntry(sheet->id), sheetText(*sheet).bytes);
        const QString name = vectorsEntry(sheet->id);
        if (addKept(name))
            continue;
        const auto size = std::ranges::find(sizes.entries(), name, &ZipSize::name);
        QByteArray svg;
        svg.reserve(size->size);
        SvgLines lines(svg, uris, SvgLines::For::File);
        lines.sheet(*sheet);
        // The sizes were counted without this, so it should not happen. If it does, the file
        // would lack something.
        if (lines.error())
            return {lines.error(), {}};
        add(name, std::move(svg));
    }
    if (kept.all()) {
        addKept(QLatin1String(kPreviewEntry));
    } else if (!preview.isEmpty()) {
        std::vector<ZipSize> with = sizes.entries();
        with.push_back({QLatin1String(kPreviewEntry), preview.size()});
        if (!checkZip(with, hblLimits()))
            add(QLatin1String(kPreviewEntry), preview);
    }
    for (const QString& name : extensionNames(project))
        add(name, project.extensions.at(name));
    return result;
}

ClipSvg clipSvg(const doc::Sheet& sheet) {
    ClipSvg made;
    LongUris uris;
    SvgLines lines(made.bytes, uris, SvgLines::For::Clipboard);
    lines.sheet(sheet);
    if (lines.error())
        return {lines.error(), {}};
    return made;
}

} // namespace hobel::io
