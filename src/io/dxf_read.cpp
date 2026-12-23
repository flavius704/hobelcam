// SPDX-License-Identifier: EUPL-1.2
#include "io/dxf_read.h"

#include "geom/number.h"
#include "geom/tolerance.h"
#include "io/code_pages.h"
#include "io/dxf_groups.h"
#include "io/dxf_shapes.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringDecoder>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace hobel::io {

namespace {

constexpr int kDeepestInsert = 32;
// So that a damaged file with a new kind of object on every line gives no endless report.
constexpr std::size_t kMostNotes = 200;
constexpr int kLongestName = 100; // in a note

// The number of the version from which on all text is UTF-8.
constexpr int kFirstUnicodeVersion = 1021;

struct Unit {
    int number; // of the header variable $INSUNITS
    double millimetres;
    const char* name;
};
// Units beyond a kilometre are left out: nobody means them, and nothing would fit.
constexpr double kSurveyFoot = 1200.0 / 3937.0 * 1000.0;
constexpr std::array kUnits{
    Unit{1, 25.4, "inches"},
    Unit{2, 304.8, "feet"},
    Unit{4, 1.0, "millimetres"},
    Unit{5, 10.0, "centimetres"},
    Unit{6, 1000.0, "metres"},
    Unit{7, 1e6, "kilometres"},
    Unit{8, 25.4e-6, "microinches"},
    Unit{9, 0.0254, "mils"},
    Unit{10, 914.4, "yards"},
    Unit{11, 1e-7, "angstroms"},
    Unit{12, 1e-6, "nanometres"},
    Unit{13, 1e-3, "microns"},
    Unit{14, 100.0, "decimetres"},
    Unit{15, 1e4, "decametres"},
    Unit{16, 1e5, "hectometres"},
    Unit{21, kSurveyFoot, "US survey feet"},
    Unit{22, kSurveyFoot / 12.0, "US survey inches"},
    Unit{23, kSurveyFoot * 3.0, "US survey yards"},
};

// The colours that DXF gives numbers. From 10 to 249 the tens are 24 hues around the colour
// circle; the last digit is a brightness, and odd ones are half as strong.
doc::Colour indexedColour(int index) {
    const auto grey = [](int level) {
        const auto value = static_cast<std::uint8_t>(level);
        return doc::Colour{value, value, value};
    };
    switch (index) {
    case 1:
        return {255, 0, 0};
    case 2:
        return {255, 255, 0};
    case 3:
        return {0, 255, 0};
    case 4:
        return {0, 255, 255};
    case 5:
        return {0, 0, 255};
    case 6:
        return {255, 0, 255};
    case 7: // white on a dark screen and black on paper. Sheets are light
        return {0, 0, 0};
    case 8:
        return grey(128);
    case 9:
        return grey(192);
    default:
        break;
    }
    if (index >= 250) {
        constexpr std::array kGreys{51, 91, 132, 173, 214, 255};
        return grey(kGreys[static_cast<std::size_t>(std::min(index, 255) - 250)]);
    }
    constexpr std::array kLevels{255, 165, 127, 76, 38};
    const int level = kLevels[static_cast<std::size_t>(index % 10 / 2)];
    const double weakest = index % 2 == 0 ? 0.0 : 0.5;
    const double hue = (index / 10 - 1) / 4.0; // 0 to 6 around the circle
    const auto channel = [&](double centre) {
        const double away = std::abs(std::remainder(hue - centre, 6.0));
        const double strength = std::clamp(2.0 - away, 0.0, 1.0);
        return static_cast<std::uint8_t>(level * (weakest + (1.0 - weakest) * strength));
    };
    return {channel(0.0), channel(2.0), channel(4.0)};
}

std::optional<doc::Colour> colourOf(const DxfColour& colour) {
    if (colour.rgb)
        return doc::Colour{static_cast<std::uint8_t>(*colour.rgb >> 16),
                           static_cast<std::uint8_t>((*colour.rgb >> 8) & 0xff),
                           static_cast<std::uint8_t>(*colour.rgb & 0xff)};
    if (colour.index)
        return indexedColour(*colour.index);
    return std::nullopt;
}

// A length for people, who need no more digits than these.
QString text(double value) {
    return QString::fromStdString(geom::formatNumber(QString::number(value, 'g', 6).toDouble()));
}

struct Text {
    const char* code;
    const char* one;
    const char* many;
};
// %1 is the count and %2 what it is about.
constexpr std::array kTexts{
    Text{"unsupported", "1 %2 object was left out, because this kind is not read.",
         "%1 %2 objects were left out, because this kind is not read."},
    Text{"invalid", "1 %2 object was left out, because its values are missing or impossible.",
         "%1 %2 objects were left out, because their values are missing or impossible."},
    Text{"hidden", "1 %2 object was left out, because it is hidden in the file.",
         "%1 %2 objects were left out, because they are hidden in the file."},
    Text{"paper_space", "1 %2 object was left out, because it is on a page for printing.",
         "%1 %2 objects were left out, because they are on a page for printing."},
    Text{"edge_on", "1 %2 object was left out, because it stands upright and is only an edge.",
         "%1 %2 objects were left out, because they stand upright and are only an edge."},
    Text{"vanished", "1 %2 object was left out, because it has no length.",
         "%1 %2 objects were left out, because they have no length."},
    Text{"too_far", "1 %2 object was left out, because it is too far away or too large.",
         "%1 %2 objects were left out, because they are too far away or too large."},
    Text{"missing_block", "1 copy of the block \"%2\" was left out, because the file lacks it.",
         "%1 copies of the block \"%2\" were left out, because the file lacks it."},
    Text{"external_block", "1 copy of \"%2\" was left out, because it is in another drawing.",
         "%1 copies of \"%2\" were left out, because it is in another drawing."},
    Text{"recursive_block",
         "1 copy of the block \"%2\" was left out, because it is nested too deep.",
         "%1 copies of the block \"%2\" were left out, because they are nested too deep."},
    Text{"tilted", "1 object does not lie flat. It was read as seen from above.",
         "%1 objects do not lie flat. They were read as seen from above."},
    Text{"heights", "1 object has a height or thickness, which is not kept.",
         "%1 objects have a height or thickness, which is not kept."},
    Text{"widths", "1 polyline has a width. Only its middle line was read.",
         "%1 polylines have a width. Only their middle lines were read."},
    Text{"colours", "1 object has a colour of its own and gets that of its layer.",
         "%1 objects have a colour of their own and get that of their layer."},
    Text{"tiny_pieces", "1 piece without a length was left out of an object.",
         "%1 pieces without a length were left out of objects."},
    Text{"open_ends", "1 open object ends where it begins. It was left open.",
         "%1 open objects end where they begin. They were left open."},
    Text{"other_units", "The file says its units are %2. Those you gave were used.", ""},
    Text{"code_page", "Names in the code page \"%2\" may have wrong letters.", ""},
    Text{"cut_short", "The file ends before its end. What came after is missing.", ""},
};

struct Block {
    Vec3 base;
    bool external = false;
    bool open = false; // being drawn, so an insert of it here is one in itself
    std::vector<DxfObject> objects;
};

bool isInReach(geom::Vec2 p) {
    return std::abs(p.x) <= doc::kLargestCoordinate && std::abs(p.y) <= doc::kLargestCoordinate;
}

// The control points count as well: a project file holds them, and numbers too large to
// reckon with can make the box of a curve look small.
bool isInReach(const geom::Contour& contour) {
    const geom::Bounds box = contour.bounds();
    return isInReach(box.min) && isInReach(box.max) &&
           std::ranges::all_of(contour.segments(), [](const geom::Segment& s) {
               return s.kind() != geom::Segment::Kind::Cubic ||
                      (isInReach(s.control1()) && isInReach(s.control2()));
           });
}

class Reader {
public:
    Reader(QByteArrayView file, const DxfOptions& options) : m_file(file), m_options(options) {}

    Imported read();

private:
    struct Section {
        QByteArrayView name;
        qint64 start = 0;
    };

    bool findSections();
    void readHeader(qint64 start);
    void readLayers(qint64 start);
    void readBlocks(qint64 start);
    void readObjects(qint64 start);
    // The object that starts with `record`, which becomes the first record after it.
    // Nothing for records that are no objects, such as the end of a polyline.
    std::optional<DxfObject> objectAt(DxfRecords& records, DxfRecord& record, bool& more);

    // False when a limit is passed, and then the error is set.
    bool draw(const DxfObject& object, const Placement& place, const QByteArray& insertLayer,
              int depth);
    bool drawInsert(const DxfInsert& insert, const Placement& place, const QByteArray& layer,
                    int depth);
    bool work(qint64 amount);
    bool stopAt(qint64 measured, qint64 allowed, const QString& of);

    ImportedLayer& layerNamed(const QByteArray& raw);
    QString decoded(QByteArrayView raw);
    void note(const char* code, const QString& what = {}, qint64 count = 1);
    void fail(const char* code, const QString& message, std::optional<qint64> offset = {});
    void finishNotes();

    QByteArrayView m_file;
    DxfOptions m_options;
    Imported m_result;
    std::vector<Section> m_sections;
    int m_version = 0;
    QByteArray m_page;
    std::optional<int> m_units;
    QHash<QString, Block> m_blocks;             // by blockKey()
    QHash<QByteArray, std::size_t> m_layers;    // by the bytes in the file
    QHash<QString, std::size_t> m_layersByName; // upper and lower case are the same
    QHash<std::pair<QString, QString>, std::size_t> m_notes;
    qint64 m_objects = 0;
    qint64 m_segments = 0;
    qint64 m_work = 0;
};

void Reader::note(const char* code, const QString& what, qint64 count) {
    if (count == 0)
        return;
    std::pair key(QString::fromLatin1(code), what.left(kLongestName));
    auto found = m_notes.constFind(key);
    if (found == m_notes.cend() && m_result.notes.size() >= kMostNotes) {
        key.second = QStringLiteral("other");
        found = m_notes.constFind(key);
    }
    if (found == m_notes.cend()) {
        m_result.notes.push_back({key.first, key.second, 0, {}});
        found = m_notes.insert(key, m_result.notes.size() - 1);
    }
    m_result.notes[*found].count += count;
}

void Reader::finishNotes() {
    for (ImportNote& note : m_result.notes) {
        const auto found = std::find_if(kTexts.begin(), kTexts.end(), [&](const Text& t) {
            return note.code == QLatin1StringView(t.code);
        });
        if (found == kTexts.end())
            continue;
        const bool one = note.count == 1 || found->many[0] == '\0';
        // The name comes last: one that contains "%1" must stay as it is.
        note.message = QString::fromLatin1(one ? found->one : found->many);
        if (!one)
            note.message.replace(QStringLiteral("%1"), QString::number(note.count));
        note.message.replace(QStringLiteral("%2"), note.what);
    }
}

void Reader::fail(const char* code, const QString& message, std::optional<qint64> offset) {
    m_result.error = FileError{QString::fromLatin1(code), message, {}};
    m_result.error->offset = offset;
}

bool Reader::stopAt(qint64 measured, qint64 allowed, const QString& of) {
    fail("limit", QStringLiteral("The drawing has more than %1 %2.").arg(allowed).arg(of));
    m_result.error->measured = measured;
    m_result.error->allowed = allowed;
    return false;
}

bool Reader::work(qint64 amount) {
    m_work += amount;
    return m_work <= m_options.mostWork ||
           stopAt(m_work, m_options.mostWork, QStringLiteral("lines, with all copies of blocks"));
}

// ---- Text

QString Reader::decoded(QByteArrayView raw) {
    QString result;
    const bool plain =
        std::all_of(raw.begin(), raw.end(), [](char c) { return static_cast<uchar>(c) < 0x80; });
    int page = 0;
    if (const qsizetype digits = m_page.lastIndexOf('_'); digits >= 0)
        page = dxfInteger(QByteArrayView(m_page).sliced(digits + 1)).value_or(0);
    else if (m_page.startsWith("dos") || m_page.startsWith("iso"))
        page =
            m_page.startsWith("dos") ? dxfInteger(QByteArrayView(m_page).sliced(3)).value_or(0) : 0;
    if (plain) {
        result = QString::fromLatin1(raw);
    } else {
        // Many programs write UTF-8 whatever the header says. Text of a page with one byte
        // to a character is hardly ever UTF-8 by chance.
        // Stateless, or a character cut off at the end would be waited for and not be an error.
        QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
        const QString asUtf8 = utf8.decode(raw);
        const bool wide = page == 932 || page == 936 || page == 949 || page == 950;
        if (m_version >= kFirstUnicodeVersion || (!utf8.hasError() && !wide)) {
            result = asUtf8;
        } else if (const auto fromPage = decodedFromPage(raw, page)) {
            result = *fromPage;
        } else {
            note("code_page", QString::fromLatin1(m_page));
            result = QString::fromLatin1(raw);
        }
    }
    // Characters outside the code page are written as \U+ and four digits.
    static const QRegularExpression escape(QStringLiteral("\\\\U\\+([0-9A-Fa-f]{4})"));
    qsizetype at = 0;
    QRegularExpressionMatch match;
    while ((at = result.indexOf(escape, at, &match)) >= 0) {
        result.replace(at, match.capturedLength(),
                       QChar(static_cast<char16_t>(match.capturedView(1).toUShort(nullptr, 16))));
        ++at;
    }
    result.replace(QStringLiteral("^ "), QStringLiteral("^"));
    for (QChar& c : result)
        if (c.category() == QChar::Other_Control)
            c = u' ';
    return result.trimmed();
}

// ---- Finding the parts

bool Reader::findSections() {
    if (m_file.startsWith("\xef\xbb\xbf"))
        m_file = m_file.sliced(3);
    if (m_file.startsWith("AutoCAD Binary DXF")) {
        fail("unsupported",
             QStringLiteral("This is a binary DXF file. Save it as ASCII DXF instead."));
        return false;
    }
    if (m_file.size() > 6 && m_file.startsWith("AC10") && m_file[6] == '\0') {
        fail("not_dxf", QStringLiteral("This is a DWG file. Save it as DXF instead."));
        return false;
    }
    DxfGroups groups(m_file);
    DxfGroup group;
    bool started = false;
    bool named = false; // the name of a section comes next
    bool ended = false;
    while (!ended && groups.next(group)) {
        if (group.code == 999)
            continue;
        const QByteArrayView value = group.value.trimmed();
        if (!started && (group.code != 0 || value != "SECTION"))
            break;
        started = true;
        if (named && group.code == 2)
            m_sections.push_back({value, groups.offset()});
        named = group.code == 0 && value == "SECTION";
        ended = group.code == 0 && value == "EOF";
    }
    if (!started) {
        fail("not_dxf", QStringLiteral("This is not a DXF file."));
        return false;
    }
    if (groups.failed()) {
        const QByteArrayView before = m_file.first(groups.offset());
        const qint64 line = before.count(before.contains('\n') ? '\n' : '\r') + 1;
        fail("damaged",
             QStringLiteral("Line %1 should be a number that says what follows.").arg(line),
             groups.offset());
        return false;
    }
    if (!ended)
        note("cut_short");
    return true;
}

void Reader::readHeader(qint64 start) {
    DxfGroups groups(m_file, start);
    DxfGroup group;
    QByteArrayView variable;
    while (groups.next(group) && group.code != 0) {
        if (group.code == 9)
            variable = group.value.trimmed();
        else if (variable == "$ACADVER" && group.value.trimmed().startsWith("AC"))
            m_version = dxfInteger(group.value.trimmed().sliced(2)).value_or(0);
        else if (variable == "$DWGCODEPAGE")
            m_page = group.value.trimmed().toByteArray().toLower();
        else if (variable == "$INSUNITS")
            m_units = dxfInteger(group.value);
    }
}

void Reader::readLayers(qint64 start) {
    DxfRecords records(m_file, start);
    DxfRecord record;
    while (records.next(record) && record.kind != "ENDSEC") {
        // The table itself is a record TABLE with the name LAYER.
        if (record.kind != "LAYER")
            continue;
        QByteArray name;
        int flags = 0;
        bool off = false;
        for (const DxfGroup& group : record.groups) {
            if (group.code == 2)
                name = group.value.trimmed().toByteArray();
            else if (group.code == 70)
                flags = dxfInteger(group.value).value_or(0);
            else if (group.code == 62)
                off = dxfInteger(group.value).value_or(0) < 0;
        }
        if (name.isEmpty())
            continue;
        ImportedLayer& layer = layerNamed(name);
        layer.colour = colourOf(dxfColour(record)).value_or(layer.colour);
        layer.visible = !off && (flags & 1) == 0;
        layer.locked = (flags & 4) != 0;
    }
}

std::optional<DxfObject> Reader::objectAt(DxfRecords& records, DxfRecord& record, bool& more) {
    if (record.kind == "SEQEND") {
        more = records.next(record);
        return std::nullopt;
    }
    if (record.kind != "POLYLINE") {
        DxfObject object = dxfObject(record);
        more = records.next(record);
        return object;
    }
    const DxfRecord start = record;
    std::vector<DxfRecord> vertices;
    while ((more = records.next(record)) && record.kind == "VERTEX")
        vertices.push_back(record);
    return dxfObject(start, vertices);
}

void Reader::readBlocks(qint64 start) {
    DxfRecords records(m_file, start);
    DxfRecord record;
    bool more = records.next(record);
    while (more && record.kind != "ENDSEC") {
        if (record.kind != "BLOCK") {
            more = records.next(record);
            continue;
        }
        Block block;
        QString name;
        for (const DxfGroup& group : record.groups) {
            if (group.code == 2)
                name = decoded(group.value).toCaseFolded();
            else if (group.code == 10)
                block.base.x = dxfNumber(group.value).value_or(0.0);
            else if (group.code == 20)
                block.base.y = dxfNumber(group.value).value_or(0.0);
            else if (group.code == 30)
                block.base.z = dxfNumber(group.value).value_or(0.0);
            else if (group.code == 70)
                block.external = (dxfInteger(group.value).value_or(0) & (4 | 8)) != 0;
        }
        // The first page is in the section of the objects, the others are blocks.
        const bool page = name.startsWith(u"*paper_space");
        more = records.next(record);
        while (more && record.kind != "ENDBLK" && record.kind != "ENDSEC" &&
               record.kind != "BLOCK") {
            auto object = objectAt(records, record, more);
            if (!object)
                continue;
            if (!page)
                block.objects.push_back(*std::move(object));
            else if (object->kind != "VIEWPORT")
                note("paper_space", QString::fromLatin1(object->kind));
        }
        if (!name.isEmpty() && !m_blocks.contains(name))
            m_blocks.insert(name, std::move(block));
    }
}

void Reader::readObjects(qint64 start) {
    DxfRecords records(m_file, start);
    DxfRecord record;
    const double scale = m_options.millimetresPerUnit.value_or(1.0);
    Placement toMillimetres;
    toMillimetres.x.x = toMillimetres.y.y = toMillimetres.z.z = scale;
    bool more = records.next(record);
    while (more && record.kind != "ENDSEC" && record.kind != "EOF") {
        const auto object = objectAt(records, record, more);
        if (object && !draw(*object, toMillimetres, "0", 0))
            return;
    }
}

// ---- Drawing

ImportedLayer& Reader::layerNamed(const QByteArray& raw) {
    if (const auto known = m_layers.constFind(raw); known != m_layers.cend())
        return m_result.layers[*known];
    const QString name = decoded(raw);
    const QString key = name.toCaseFolded();
    auto known = m_layersByName.constFind(key);
    if (known == m_layersByName.cend()) {
        m_result.layers.push_back({});
        m_result.layers.back().name = name;
        known = m_layersByName.insert(key, m_result.layers.size() - 1);
    }
    m_layers.insert(raw, *known);
    return m_result.layers[*known];
}

bool Reader::draw(const DxfObject& object, const Placement& place, const QByteArray& insertLayer,
                  int depth) {
    if (!work(object.weight))
        return false;
    const QString kind = QString::fromLatin1(object.kind);
    if (object.paper) {
        // The windows on such a page show the drawing and are not part of it.
        if (object.kind != "VIEWPORT")
            note("paper_space", kind);
        return true;
    }
    if (object.hidden) {
        note("hidden", kind);
        return true;
    }
    if (object.fault != DxfObject::Fault::None) {
        note(object.fault == DxfObject::Fault::Invalid ? "invalid" : "unsupported", kind);
        return true;
    }
    const QByteArray& layerName = object.layer == "0" ? insertLayer : object.layer;
    if (const auto* insert = std::get_if<DxfInsert>(&object.shape))
        return drawInsert(*insert, place, layerName, depth);

    const qint64 left = std::max<qint64>(m_options.mostSegments - m_segments, 0);
    DxfDrawn result = drawn(object.shape, place, static_cast<std::size_t>(left) + 1);
    switch (result.fault) {
    case DxfDrawn::Fault::Invalid:
        note("invalid", kind);
        return true;
    case DxfDrawn::Fault::EdgeOn:
        note("edge_on", kind);
        return true;
    case DxfDrawn::Fault::Vanished:
        note("vanished", kind);
        return true;
    case DxfDrawn::Fault::None:
        break;
    }
    geom::Contour& contour = *result.contour;
    const geom::Bounds box = contour.bounds();
    if (!isInReach(contour)) {
        note("too_far", kind);
        return true;
    }
    m_segments += static_cast<qint64>(contour.segments().size());
    if (++m_objects > m_options.mostObjects)
        return stopAt(m_objects, m_options.mostObjects, QStringLiteral("objects"));
    if (m_segments > m_options.mostSegments)
        return stopAt(m_segments, m_options.mostSegments, QStringLiteral("lines and curves"));

    ImportedLayer& layer = layerNamed(layerName);
    if (result.tilted)
        note("tilted");
    if (result.raised || object.thickness)
        note("heights");
    if (object.width)
        note("widths");
    if (const auto colour = colourOf(object.colour); colour && *colour != layer.colour)
        note("colours");
    note("tiny_pieces", {}, result.tinyPieces);
    if (!contour.closed() && contour.segments().size() > 1 &&
        geom::distance(contour.start(), contour.end()) <= geom::tol::kSamePoint)
        note("open_ends");
    m_result.bounds.include(box.min);
    m_result.bounds.include(box.max);
    ImportedObject imported;
    imported.contours.push_back(std::move(contour));
    layer.objects.push_back(std::move(imported));
    return true;
}

bool Reader::drawInsert(const DxfInsert& insert, const Placement& place, const QByteArray& layer,
                        int depth) {
    const qint64 copies = qint64(insert.columns) * insert.rows;
    const QString name = decoded(insert.block);
    const auto found = m_blocks.find(name.toCaseFolded());
    if (found == m_blocks.end()) {
        note("missing_block", name, copies);
        return true;
    }
    Block& block = *found;
    if (block.external) {
        note("external_block", name, copies);
        return true;
    }
    if (block.open || depth >= kDeepestInsert) {
        note("recursive_block", name, copies);
        return true;
    }
    // An empty block may have a billion copies.
    if (block.objects.empty())
        return true;
    Placement fromBase;
    fromBase.o = {-block.base.x, -block.base.y, -block.base.z};
    block.open = true;
    for (int row = 0; row < insert.rows; ++row) {
        for (int column = 0; column < insert.columns; ++column) {
            Placement copy = insert.place;
            copy.o = {copy.o.x + column * insert.column.x + row * insert.row.x,
                      copy.o.y + column * insert.column.y + row * insert.row.y,
                      copy.o.z + column * insert.column.z + row * insert.row.z};
            const Placement whole = compose(place, compose(copy, fromBase));
            for (const DxfObject& object : block.objects)
                if (!draw(object, whole, layer, depth + 1))
                    return false;
        }
    }
    block.open = false;
    return true;
}

Imported Reader::read() {
    if (m_file.size() > m_options.mostBytes) {
        stopAt(m_file.size(), m_options.mostBytes, QStringLiteral("bytes"));
        return std::move(m_result);
    }
    if (!findSections())
        return std::move(m_result);
    // Names need the header, and objects need the layers and blocks, in whatever order a
    // program wrote them.
    const auto each = [&](const char* name, auto&& read) {
        for (const Section& section : m_sections)
            if (section.name == name && !m_result.error)
                read(section.start);
    };
    each("HEADER", [&](qint64 start) { readHeader(start); });
    const auto unit = std::find_if(kUnits.begin(), kUnits.end(),
                                   [&](const Unit& u) { return m_units && u.number == *m_units; });
    const bool known = m_options.millimetresPerUnit || unit != kUnits.end();
    if (!m_options.millimetresPerUnit && unit != kUnits.end())
        m_options.millimetresPerUnit = unit->millimetres;
    else if (unit != kUnits.end() && *m_options.millimetresPerUnit != unit->millimetres)
        note("other_units", QString::fromLatin1(unit->name));
    each("TABLES", [&](qint64 start) { readLayers(start); });
    each("BLOCKS", [&](qint64 start) { readBlocks(start); });
    each("ENTITIES", [&](qint64 start) { readObjects(start); });

    finishNotes();
    // Without an object, the units make no difference.
    if (!m_result.error && !known && m_objects > 0) {
        const auto& box = m_result.bounds;
        fail("unknown_units",
             QStringLiteral("The file does not say what its units are. The drawing is %1 by %2 of "
                            "them large.")
                 .arg(text(box.width()), text(box.height())));
    }
    if (m_result.error)
        m_result.layers.clear();
    return std::move(m_result);
}

} // namespace

Imported readDxf(QByteArrayView file, const DxfOptions& options) {
    return Reader(file, options).read();
}

} // namespace hobel::io
