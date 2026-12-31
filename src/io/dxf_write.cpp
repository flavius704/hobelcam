// SPDX-License-Identifier: EUPL-1.2
#include "io/dxf_write.h"

#include "geom/compare.h"
#include "geom/fit.h"
#include "geom/tolerance.h"
#include "io/dxf_colours.h"
#include "io/export_shapes.h"
#include "io/hbl_format.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace hobel::io {

namespace {

using geom::Segment;
using geom::Vec2;

// Of the bulge of an arc. One digit of it moves the arc by half that part of its chord.
constexpr int kBulgeDecimals = 15;

// Names may have 255 characters in the file, where one outside ASCII takes seven.
constexpr qsizetype kLongestName = 255;

struct LayerName {
    QByteArray text;
    bool changed = false;
};

// The names of the layers as the file has them, each once.
class LayerNames {
public:
    LayerName add(const QString& name);
    bool has(const QString& name) const { return m_taken.contains(name.toCaseFolded()); }

private:
    // Both case folded.
    QSet<QString> m_taken;
    QHash<QString, int> m_nextNumbers; // for a name that comes again
};

// The same characters without the ones DXF does not allow in a name.
QString allowedName(const QString& name) {
    static const QString forbidden = QStringLiteral("<>/\\\":;?*|,=`");
    QString result;
    result.reserve(name.size());
    for (qsizetype i = 0; i < name.size(); ++i) {
        const QChar c = name[i];
        // The format has codes of four digits only. Written as two of them, a character such as
        // an emoji becomes two broken ones in LibreCAD and stops the importer of Inkscape.
        if (c.isHighSurrogate() && i + 1 < name.size() && name[i + 1].isLowSurrogate()) {
            result += u'_';
            ++i;
        } else if (c.isSurrogate() || c.category() == QChar::Other_Control ||
                   forbidden.contains(c)) {
            result += u'_';
        } else {
            result += c;
        }
    }
    // Readers drop spaces at the ends.
    result = result.trimmed();
    return result.isEmpty() ? QStringLiteral("_") : result;
}

// As text of the file, which is ASCII.
QByteArray encoded(QStringView name) {
    QByteArray result;
    for (const QChar c : name) {
        if (c == u'^')
            result += "^ "; // alone it would start a control character
        else if (c.unicode() < 0x80)
            result += c.toLatin1();
        else
            result += "\\U+" + QByteArray::number(c.unicode(), 16).rightJustified(4, '0').toUpper();
    }
    return result;
}

LayerName LayerNames::add(const QString& name) {
    // The rest would be cut off anyway, one character at a time.
    const QString allowed = allowedName(name).left(kLongestName);
    int& next = m_nextNumbers[allowed.toCaseFolded()];
    for (int number = std::max(next, 1);; ++number) {
        const QString end = number == 1 ? QString() : u'_' + QString::number(number);
        QString start = allowed;
        while (encoded(start).size() + end.size() > kLongestName)
            start.chop(1);
        const QString tried = start.trimmed() + end;
        const QString key = tried.toCaseFolded();
        if (m_taken.contains(key))
            continue;
        m_taken.insert(key);
        next = number + 1;
        return {encoded(tried), tried != name};
    }
}

struct Vertex {
    Vec2 at;
    double bulge = 0.0; // of the arc from here to the next one
};

// Whether the curve covers nothing but the line between its ends. Drawing programs write many
// lines this way, and fitArcs() would leave a needless vertex in each.
bool isStraight(const Segment& cubic) {
    const Vec2 whole = cubic.end() - cubic.start();
    const double size = geom::length(whole);
    if (geom::isNothing(size))
        return false;
    for (const Vec2 control : {cubic.control1(), cubic.control2()}) {
        const Vec2 from = control - cubic.start();
        const double along = geom::dot(from, whole) / size;
        if (geom::isSomething(std::abs(geom::cross(whole, from)) / size) || along < 0.0 ||
            along > size)
            return false;
    }
    return true;
}

class Writer {
public:
    explicit Writer(const doc::Sheet& sheet) : m_sheet(sheet) {}

    Exported write();

private:
    void group(int code, const QByteArray& value);
    void group(int code, qint64 value) { group(code, QByteArray::number(value)); }
    void number(int code, double value, int decimals = kDecimals);
    void point(int code, Vec2 p) {
        number(code, p.x);
        number(code + 10, p.y);
    }
    void spacePoint(int code, Vec2 p, double z = 0.0) {
        point(code, p);
        number(code + 20, z);
    }
    void section(const char* name) {
        group(0, "SECTION");
        group(2, name);
    }
    QByteArray newHandle() { return QByteArray::number(m_nextHandle++, 16).toUpper(); }

    void header();
    QByteArray startTable(const char* name, qint64 entries);
    QByteArray entry(const char* type, const QByteArray& table, const char* subclass,
                     const QByteArray& name, int flags = 0);
    void layerEntry(const QByteArray& table, const QByteArray& name, int colour, int flags);
    void tables(const std::vector<QByteArray>& layerNames, bool layer0Missing);
    void blocks();
    void objects();
    void addNotes(std::vector<ImportNote>& notes) const;

    void startEntity(const char* type, const QByteArray& owner, const QByteArray& layer);
    void add(const doc::Object& object, const QByteArray& layer);
    void add(const geom::Contour& contour, const QByteArray& layer);
    static void addVertices(const Segment& segment, std::vector<Vertex>& vertices);

    const doc::Sheet& m_sheet;
    QByteArray m_out;
    quint64 m_nextHandle = 1;
    QByteArray m_modelSpace; // handles of the two block records
    QByteArray m_paperSpace;
    geom::Bounds m_box;
    std::map<QString, qint64> m_outlines; // by kind
    qint64 m_parts = 0;
    qint64 m_groups = 0;
    qint64 m_curves = 0;
    qint64 m_names = 0;
    qint64 m_colours = 0;
};

void Writer::group(int code, const QByteArray& value) {
    m_out += QByteArray::number(code).rightJustified(3);
    m_out += "\r\n";
    m_out += value;
    m_out += "\r\n";
}

void Writer::number(int code, double value, int decimals) {
    QByteArray text = decimalText(value, decimals);
    // Some programs take a number without a point for an integer.
    if (!text.contains('.'))
        text += ".0";
    group(code, text);
}

Exported Writer::write() {
    LayerNames names;
    std::vector<QByteArray> layerNames;
    for (const doc::LayerPtr& layer : m_sheet.layers) {
        LayerName name = names.add(layer->name);
        m_names += name.changed ? 1 : 0;
        layerNames.push_back(std::move(name.text));
    }
    tables(layerNames, !names.has(QStringLiteral("0")));
    blocks();
    section("ENTITIES");
    for (std::size_t i = 0; i < layerNames.size(); ++i)
        for (const doc::ObjectPtr& object : m_sheet.layers[i]->objects)
            add(*object, layerNames[i]);
    group(0, "ENDSEC");
    objects();
    group(0, "EOF");

    // The header comes first, but says what only the rest can tell.
    const QByteArray rest = std::exchange(m_out, {});
    header();
    Exported result;
    result.bytes = std::move(m_out);
    result.bytes += rest;
    addNotes(result.notes);
    return result;
}

void Writer::addNotes(std::vector<ImportNote>& notes) const {
    for (const auto& [kind, count] : m_outlines)
        notes.push_back(
            {QStringLiteral("outlines"), kind, count,
             QStringLiteral("Objects of the kind \"%1\" are in the file as outlines.").arg(kind)});
    const auto note = [&](const char* code, qint64 count, const char* message) {
        if (count > 0)
            notes.push_back({QString::fromLatin1(code), {}, count, QString::fromLatin1(message)});
    };
    note("parts", m_parts,
         "Some objects have several outlines. In the file, each outline is an object.");
    note("groups", m_groups, "The objects of groups are in the file without the groups.");
    note("curves", m_curves, "Curves are in the file as arcs, within 0.001 mm.");
    note("names", m_names,
         "Some layers have another name in the file: DXF does not allow every character, nor two "
         "names that differ only in upper and lower case.");
    note("colours", m_colours,
         "Some layers have the nearest of the 255 colours that the file can hold.");
}

void Writer::header() {
    const Vec2 corner{m_sheet.size.width, m_sheet.size.height};
    section("HEADER");
    const auto variable = [&](const char* name) { group(9, name); };
    variable("$ACADVER");
    group(1, "AC1015");
    variable("$DWGCODEPAGE");
    group(3, "ANSI_1252");
    variable("$EXTMIN");
    spacePoint(10, m_box.empty() ? Vec2{} : m_box.min);
    variable("$EXTMAX");
    spacePoint(10, m_box.empty() ? corner : m_box.max);
    variable("$LIMMIN");
    point(10, {});
    variable("$LIMMAX");
    point(10, corner);
    variable("$HANDSEED");
    group(5, newHandle());
    variable("$INSUNITS"); // millimetres
    group(70, 4);
    variable("$MEASUREMENT"); // metric
    group(70, 1);
    variable("$EXTNAMES"); // layer names may have spaces and up to 255 characters
    group(290, 1);
    group(0, "ENDSEC");
    section("CLASSES");
    group(0, "ENDSEC");
}

// Gives the handle of the table, which its entries refer to.
QByteArray Writer::startTable(const char* name, qint64 entries) {
    group(0, "TABLE");
    group(2, name);
    const QByteArray handle = newHandle();
    group(5, handle);
    group(330, "0");
    group(100, "AcDbSymbolTable");
    group(70, entries);
    return handle;
}

// Gives its handle.
QByteArray Writer::entry(const char* type, const QByteArray& table, const char* subclass,
                         const QByteArray& name, int flags) {
    const QByteArray handle = newHandle();
    group(0, type);
    // The only kind of object whose handle has another code.
    group(qstrcmp(type, "DIMSTYLE") == 0 ? 105 : 5, handle);
    group(330, table);
    group(100, "AcDbSymbolTableRecord");
    group(100, subclass);
    group(2, name);
    group(70, flags);
    return handle;
}

void Writer::layerEntry(const QByteArray& table, const QByteArray& name, int colour, int flags) {
    entry("LAYER", table, "AcDbLayerTableRecord", name, flags);
    group(62, colour);
    group(6, "Continuous");
}

// All nine tables of AutoCAD 2000, with no more in them than what is always there.
void Writer::tables(const std::vector<QByteArray>& layerNames, bool layer0Missing) {
    section("TABLES");
    const doc::Size size = m_sheet.size;
    QByteArray table = startTable("VPORT", 1);
    entry("VPORT", table, "AcDbViewportTableRecord", "*Active");
    // Shows the whole sheet from above, on a screen half as wide again as it is high.
    constexpr double kAspect = 1.5;
    point(10, {});
    point(11, {1, 1});
    point(12, {0.5 * size.width, 0.5 * size.height});
    point(13, {});
    point(14, {10, 10});
    point(15, {10, 10});
    spacePoint(16, {}, 1);
    spacePoint(17, {});
    number(40, std::max(size.height, size.width / kAspect));
    number(41, kAspect);
    number(42, 50);
    group(0, "ENDTAB");

    table = startTable("LTYPE", 3);
    for (const char* const name : {"ByBlock", "ByLayer", "Continuous"}) {
        entry("LTYPE", table, "AcDbLinetypeTableRecord", name);
        group(3, "");
        group(72, 65);
        group(73, 0);
        number(40, 0);
    }
    group(0, "ENDTAB");

    table = startTable("LAYER", std::ssize(layerNames) + (layer0Missing ? 1 : 0));
    if (layer0Missing)
        layerEntry(table, "0", 7, 0);
    for (std::size_t i = 0; i < layerNames.size(); ++i) {
        const doc::Layer& layer = *m_sheet.layers[i];
        const int colour = nearestDxfColour(layer.colour);
        if (dxfIndexedColour(colour) != layer.colour)
            ++m_colours;
        layerEntry(table, layerNames[i], layer.visible ? colour : -colour, layer.locked ? 4 : 0);
    }
    group(0, "ENDTAB");

    table = startTable("STYLE", 1);
    const QByteArray textStyle = entry("STYLE", table, "AcDbTextStyleTableRecord", "Standard");
    number(40, 0);
    number(41, 1);
    number(50, 0);
    group(71, 0);
    number(42, 2.5);
    group(3, "txt");
    group(4, "");
    group(0, "ENDTAB");

    for (const char* const name : {"VIEW", "UCS"}) {
        startTable(name, 0);
        group(0, "ENDTAB");
    }

    table = startTable("APPID", 1);
    entry("APPID", table, "AcDbRegAppTableRecord", "ACAD");
    group(0, "ENDTAB");

    table = startTable("DIMSTYLE", 1);
    group(100, "AcDbDimStyleTable");
    entry("DIMSTYLE", table, "AcDbDimStyleTableRecord", "Standard");
    group(340, textStyle);
    group(0, "ENDTAB");

    table = startTable("BLOCK_RECORD", 2);
    for (const bool model : {true, false}) {
        QByteArray& handle = model ? m_modelSpace : m_paperSpace;
        handle = newHandle();
        group(0, "BLOCK_RECORD");
        group(5, handle);
        group(330, table);
        group(100, "AcDbSymbolTableRecord");
        group(100, "AcDbBlockTableRecord");
        group(2, model ? "*Model_Space" : "*Paper_Space");
        group(340, "0");
    }
    group(0, "ENDTAB");
    group(0, "ENDSEC");
}

// What is drawn belongs to a block of its own, which is always there and empty here.
void Writer::blocks() {
    section("BLOCKS");
    for (const bool model : {true, false}) {
        const QByteArray name = model ? "*Model_Space" : "*Paper_Space";
        const QByteArray& owner = model ? m_modelSpace : m_paperSpace;
        startEntity("BLOCK", owner, "0");
        group(100, "AcDbBlockBegin");
        group(2, name);
        group(70, 0);
        spacePoint(10, {});
        group(3, name);
        group(1, "");
        startEntity("ENDBLK", owner, "0");
        group(100, "AcDbBlockEnd");
    }
    group(0, "ENDSEC");
}

// The dictionary all others hang from, and the one of the groups.
void Writer::objects() {
    section("OBJECTS");
    const QByteArray root = newHandle();
    const QByteArray groups = newHandle();
    const auto dictionary = [&](const QByteArray& handle, const QByteArray& owner) {
        group(0, "DICTIONARY");
        group(5, handle);
        group(330, owner);
        group(100, "AcDbDictionary");
        group(281, 1);
    };
    dictionary(root, "0");
    group(3, "ACAD_GROUP");
    group(350, groups);
    dictionary(groups, root);
    group(0, "ENDSEC");
}

void Writer::startEntity(const char* type, const QByteArray& owner, const QByteArray& layer) {
    group(0, type);
    group(5, newHandle());
    group(330, owner);
    group(100, "AcDbEntity");
    group(8, layer);
}

void Writer::add(const doc::Object& object, const QByteArray& layer) {
    if (const auto* group = std::get_if<doc::Group>(&object.content)) {
        ++m_groups;
        for (const doc::ObjectPtr& child : group->children)
            add(*child, layer);
        return;
    }
    const auto& path = std::get<doc::Path>(object.content);
    if (std::holds_alternative<doc::TextShape>(path.live) ||
        std::holds_alternative<doc::CurveTextShape>(path.live) ||
        std::holds_alternative<doc::UnknownShape>(path.live))
        ++m_outlines[kindName(path.live)];
    else if (path.contours.size() > 1)
        ++m_parts;
    bool curves = false;
    for (const geom::Contour& contour : path.contours) {
        add(contour, layer);
        curves = curves || std::ranges::any_of(contour.segments(), [](const Segment& s) {
                     return s.kind() == Segment::Kind::Cubic;
                 });
    }
    m_curves += curves ? 1 : 0;
}

void Writer::add(const geom::Contour& contour, const QByteArray& layer) {
    m_box.include(contour.bounds());
    if (const auto circle = wholeCircle(contour); circle && roundedLength(circle->radius) > 0.0) {
        startEntity("CIRCLE", m_modelSpace, layer);
        group(100, "AcDbCircle");
        spacePoint(10, circle->centre);
        number(40, circle->radius);
        return;
    }

    std::vector<Vertex> vertices;
    for (const Segment& segment : contour.segments())
        addVertices(segment, vertices);
    if (!contour.closed())
        vertices.push_back({contour.end()});
    for (Vertex& vertex : vertices)
        vertex.at = roundedPoint(vertex.at);
    // Points that rounding puts on each other would be lines without a length.
    std::vector<Vertex> kept;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const bool last = i + 1 == vertices.size();
        const Vec2 next = vertices[last ? 0 : i + 1].at;
        if ((last && !contour.closed()) || vertices[i].at != next)
            kept.push_back(vertices[i]);
    }
    // Except that nothing at all is left of an outline.
    while (kept.size() < 2)
        kept.push_back({vertices.front().at});

    startEntity("LWPOLYLINE", m_modelSpace, layer);
    group(100, "AcDbPolyline");
    group(90, std::ssize(kept));
    group(70, contour.closed() ? 1 : 0);
    number(43, 0);
    for (const Vertex& vertex : kept) {
        point(10, vertex.at);
        if (!geom::isExactly(vertex.bulge, 0.0))
            number(42, vertex.bulge, kBulgeDecimals);
    }
}

// The start of the segment, and points on the way if it takes several arcs.
void Writer::addVertices(const Segment& segment, std::vector<Vertex>& vertices) {
    switch (segment.kind()) {
    case Segment::Kind::Line:
        vertices.push_back({segment.start()});
        break;
    case Segment::Kind::Arc: {
        const double half = 0.5 * geom::distance(segment.start(), segment.end());
        const double bulge = segment.bulge();
        // The nearer an arc is to a full turn, the further its centre moves with the last
        // digit of its ends.
        if (geom::isSomething((std::abs(bulge) - 1.0) * half)) {
            const auto [first, second] = segment.split(0.5);
            vertices.push_back({first.start(), first.bulge()});
            vertices.push_back({second.start(), second.bulge()});
        } else {
            const bool flat = geom::isNothing(std::abs(bulge) * half);
            vertices.push_back({segment.start(), flat ? 0.0 : bulge});
        }
        break;
    }
    case Segment::Kind::Cubic: {
        if (isStraight(segment)) {
            vertices.push_back({segment.start()});
            break;
        }
        // By itself: fitArcs() would also put arcs in place of lines.
        const auto alone = geom::Contour::fromSegments({segment}, false);
        const auto arcs =
            alone ? std::optional(geom::fitArcs(*alone, geom::tol::kCurve)) : std::nullopt;
        if (!arcs) {
            vertices.push_back({segment.start()});
            break;
        }
        for (const Segment& part : arcs->segments()) {
            if (part.kind() == Segment::Kind::Cubic) // too small to matter
                vertices.push_back({part.start()});
            else
                addVertices(part, vertices);
        }
        break;
    }
    }
}

} // namespace

Exported writeDxf(const doc::Sheet& sheet) {
    return Writer(sheet).write();
}

} // namespace hobel::io
