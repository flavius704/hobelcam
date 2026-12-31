// SPDX-License-Identifier: EUPL-1.2
#include "io/dxf_read.h"

#include "geom/compare.h"
#include "io/code_pages.h"
#include "io/dxf_colours.h"
#include "io/dxf_groups.h"
#include "io/dxf_shapes.h"
#include "io/import_builder.h"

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

std::optional<doc::Colour> colourOf(const DxfColour& colour) {
    if (colour.rgb)
        return doc::Colour{static_cast<std::uint8_t>(*colour.rgb >> 16),
                           static_cast<std::uint8_t>((*colour.rgb >> 8) & 0xff),
                           static_cast<std::uint8_t>(*colour.rgb & 0xff)};
    if (colour.index)
        return dxfIndexedColour(*colour.index);
    return std::nullopt;
}

constexpr std::array kTexts{
    ImportText{"paper_space", "1 %2 object was left out, because it is on a page for printing.",
               "%1 %2 objects were left out, because they are on a page for printing."},
    ImportText{"edge_on",
               "1 %2 object was left out, because it stands upright and is only an edge.",
               "%1 %2 objects were left out, because they stand upright and are only an edge."},
    ImportText{"missing_block",
               "1 copy of the block \"%2\" was left out, because the file lacks it.",
               "%1 copies of the block \"%2\" were left out, because the file lacks it."},
    ImportText{"external_block", "1 copy of \"%2\" was left out, because it is in another drawing.",
               "%1 copies of \"%2\" were left out, because it is in another drawing."},
    ImportText{"recursive_block",
               "1 copy of the block \"%2\" was left out, because it is nested too deep.",
               "%1 copies of the block \"%2\" were left out, because they are nested too deep."},
    ImportText{"tilted", "1 object does not lie flat. It was read as seen from above.",
               "%1 objects do not lie flat. They were read as seen from above."},
    ImportText{"heights", "1 object has a height or thickness, which is not kept.",
               "%1 objects have a height or thickness, which is not kept."},
    ImportText{"widths", "1 polyline has a width. Only its middle line was read.",
               "%1 polylines have a width. Only their middle lines were read."},
    ImportText{"code_page", "Names in the code page \"%2\" may have wrong letters.", ""},
};

struct Block {
    Vec3 base;
    bool external = false;
    bool open = false; // being drawn, so an insert of it here is one in itself
    std::vector<DxfObject> objects;
};

class Reader {
public:
    Reader(QByteArrayView file, const DxfOptions& options)
        : m_file(file), m_options(options),
          m_builder(kTexts, options.mostObjects, options.mostSegments) {}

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
    DxfRecords recordsFrom(qint64 start) const {
        return {m_file, start, static_cast<std::size_t>(m_options.mostGroups)};
    }
    // False at the end, and when a record is too long, and then the error is set.
    bool next(DxfRecords& records, DxfRecord& record);
    // One more of what is kept. False when there are too many, and then the error is set.
    bool keepOneMore();
    bool stopAtGroups();
    // The object that starts with `record`, which becomes the first record after it.
    // Nothing for records that are no objects, such as the end of a polyline.
    std::optional<DxfObject> objectAt(DxfRecords& records, DxfRecord& record, bool& more);

    // False when a limit is passed, and then the error is set.
    // Whether `object` cannot come in, and says so for all its copies at once.
    bool noteUnread(const DxfObject& object, qint64 copies);
    bool draw(const DxfObject& object, const Placement& place, const QByteArray& insertLayer,
              int depth);
    bool drawInsert(const DxfInsert& insert, const Placement& place, const QByteArray& layer,
                    int depth);
    bool work(qint64 amount);
    bool workOnNames(const DxfObject& object, const QByteArray& insertLayer);

    ImportedLayer& layerNamed(const QByteArray& raw);
    QString decoded(QByteArrayView raw);

    QByteArrayView m_file;
    DxfOptions m_options;
    ImportBuilder m_builder;
    std::vector<Section> m_sections;
    int m_version = 0;
    QByteArray m_page;
    std::optional<int> m_units;
    QHash<QString, Block> m_blocks;             // by blockKey()
    QHash<QByteArray, std::size_t> m_layers;    // by the bytes in the file
    QHash<QString, std::size_t> m_layersByName; // upper and lower case are the same
    qint64 m_work = 0;
    qint64 m_kept = 0;
};

bool Reader::work(qint64 amount) {
    m_work += amount;
    return m_work <= m_options.mostWork ||
           m_builder.stopAt(m_work, m_options.mostWork,
                            QStringLiteral("lines, with all copies of blocks"));
}

// Names are looked up and noted for each copy, and one can be as long as the file.
bool Reader::workOnNames(const DxfObject& object, const QByteArray& insertLayer) {
    constexpr qsizetype kLettersPerWork = 32;
    qsizetype letters = object.kind.size() + object.layer.size() + insertLayer.size();
    if (const auto* insert = std::get_if<DxfInsert>(&object.shape))
        letters += 8 * insert->block.size(); // it is decoded and folded to find the block
    return work(letters / kLettersPerWork);
}

bool Reader::keepOneMore() {
    return ++m_kept <= m_options.mostKept ||
           m_builder.stopAt(m_kept, m_options.mostKept,
                            QStringLiteral("blocks, objects in them and layers"));
}

bool Reader::stopAtGroups() {
    return m_builder.stopAt(m_options.mostGroups + 1, m_options.mostGroups,
                            QStringLiteral("values in one object"));
}

bool Reader::next(DxfRecords& records, DxfRecord& record) {
    return records.next(record) || (records.isTooLong() && stopAtGroups());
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
            m_builder.note("code_page", QString::fromLatin1(m_page));
            result = QString::fromLatin1(raw);
        }
    }
    // Characters outside the code page are written as \U+ and four digits.
    static const QRegularExpression escape(QStringLiteral("\\\\U\\+([0-9A-Fa-f]{4})"));
    QString unescaped;
    qsizetype behind = 0;
    for (auto matches = escape.globalMatch(result); matches.hasNext();) {
        const QRegularExpressionMatch match = matches.next();
        unescaped += QStringView(result).sliced(behind, match.capturedStart() - behind);
        unescaped += QChar(static_cast<char16_t>(match.capturedView(1).toUShort(nullptr, 16)));
        behind = match.capturedEnd();
    }
    if (behind > 0)
        result = unescaped + QStringView(result).sliced(behind);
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
        m_builder.fail("unsupported",
                       QStringLiteral("This is a binary DXF file. Save it as ASCII DXF instead."));
        return false;
    }
    if (m_file.size() > 6 && m_file.startsWith("AC10") && m_file[6] == '\0') {
        m_builder.fail("not_dxf", QStringLiteral("This is a DWG file. Save it as DXF instead."));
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
        m_builder.fail("not_dxf", QStringLiteral("This is not a DXF file."));
        return false;
    }
    if (groups.failed()) {
        const QByteArrayView before = m_file.first(groups.offset());
        const qint64 line = before.count(before.contains('\n') ? '\n' : '\r') + 1;
        m_builder.fail(
            "damaged",
            QStringLiteral("Line %1 should be a number that says what follows.").arg(line),
            groups.offset());
        return false;
    }
    if (!ended)
        m_builder.note("cut_short");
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
    DxfRecords records = recordsFrom(start);
    DxfRecord record;
    while (next(records, record) && record.kind != "ENDSEC") {
        // The table itself is a record TABLE with the name LAYER.
        if (record.kind != "LAYER")
            continue;
        if (!keepOneMore())
            return;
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
        more = next(records, record);
        return std::nullopt;
    }
    if (record.kind != "POLYLINE") {
        DxfObject object = dxfObject(record);
        more = next(records, record);
        return object;
    }
    const DxfRecord start = record;
    std::vector<DxfRecord> vertices;
    auto groups = static_cast<qint64>(start.groups.size());
    while ((more = next(records, record)) && record.kind == "VERTEX") {
        // One more for the vertex itself, which may be empty.
        groups += static_cast<qint64>(record.groups.size()) + 1;
        if (groups > m_options.mostGroups) {
            more = stopAtGroups();
            return std::nullopt;
        }
        vertices.push_back(record);
    }
    return dxfObject(start, vertices);
}

void Reader::readBlocks(qint64 start) {
    DxfRecords records = recordsFrom(start);
    DxfRecord record;
    bool more = next(records, record);
    while (more && record.kind != "ENDSEC") {
        if (record.kind != "BLOCK") {
            more = next(records, record);
            continue;
        }
        if (!keepOneMore())
            return;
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
        more = next(records, record);
        while (more && record.kind != "ENDBLK" && record.kind != "ENDSEC" &&
               record.kind != "BLOCK") {
            auto object = objectAt(records, record, more);
            if (!object)
                continue;
            if (!page) {
                if (!keepOneMore())
                    return;
                block.objects.push_back(*std::move(object));
            } else if (object->kind != "VIEWPORT")
                m_builder.note("paper_space", QString::fromLatin1(object->kind));
        }
        if (!name.isEmpty() && !m_blocks.contains(name))
            m_blocks.insert(name, std::move(block));
    }
}

void Reader::readObjects(qint64 start) {
    DxfRecords records = recordsFrom(start);
    DxfRecord record;
    const double scale = m_options.millimetresPerUnit.value_or(1.0);
    Placement toMillimetres;
    toMillimetres.x.x = toMillimetres.y.y = toMillimetres.z.z = scale;
    bool more = next(records, record);
    while (more && record.kind != "ENDSEC" && record.kind != "EOF") {
        const auto object = objectAt(records, record, more);
        if (object && !draw(*object, toMillimetres, "0", 0))
            return;
    }
}

// ---- Drawing

ImportedLayer& Reader::layerNamed(const QByteArray& raw) {
    if (const auto known = m_layers.constFind(raw); known != m_layers.cend())
        return m_builder.layers()[*known];
    const QString name = decoded(raw);
    const QString key = name.toCaseFolded();
    auto known = m_layersByName.constFind(key);
    if (known == m_layersByName.cend()) {
        m_builder.layers().push_back({});
        m_builder.layers().back().name = name;
        known = m_layersByName.insert(key, m_builder.layers().size() - 1);
    }
    m_layers.insert(raw, *known);
    return m_builder.layers()[*known];
}

bool Reader::noteUnread(const DxfObject& object, qint64 copies) {
    const auto note = [&](const char* code) {
        m_builder.note(code, QString::fromLatin1(object.kind), copies);
        return true;
    };
    // The windows on a page for printing show the drawing and are not part of it.
    if (object.paper)
        return object.kind == "VIEWPORT" || note("paper_space");
    if (object.hidden)
        return note("hidden");
    if (object.fault != DxfObject::Fault::None)
        return note(object.fault == DxfObject::Fault::Invalid ? "invalid" : "unsupported");
    return false;
}

bool Reader::draw(const DxfObject& object, const Placement& place, const QByteArray& insertLayer,
                  int depth) {
    if (!work(object.weight) || !workOnNames(object, insertLayer))
        return false;
    if (noteUnread(object, 1))
        return true;
    const QString kind = QString::fromLatin1(object.kind);
    const QByteArray& layerName = object.layer == "0" ? insertLayer : object.layer;
    if (const auto* insert = std::get_if<DxfInsert>(&object.shape))
        return drawInsert(*insert, place, layerName, depth);

    DxfDrawn result =
        drawn(object.shape, place, static_cast<std::size_t>(m_builder.segmentsLeft()) + 1);
    switch (result.fault) {
    case DxfDrawn::Fault::Invalid:
        m_builder.note("invalid", kind);
        return true;
    case DxfDrawn::Fault::EdgeOn:
        m_builder.note("edge_on", kind);
        return true;
    case DxfDrawn::Fault::Vanished:
        m_builder.note("vanished", kind);
        return true;
    case DxfDrawn::Fault::None:
        break;
    }
    std::vector<geom::Contour> contours;
    contours.push_back(*std::move(result.contour));
    switch (m_builder.add(layerNamed(layerName), kind, std::move(contours), result.tinyPieces,
                          colourOf(object.colour))) {
    case ImportBuilder::Added::Stopped:
        return false;
    case ImportBuilder::Added::LeftOut:
        return true;
    case ImportBuilder::Added::Yes:
        break;
    }
    if (result.tilted)
        m_builder.note("tilted");
    if (result.raised || object.thickness)
        m_builder.note("heights");
    if (object.width)
        m_builder.note("widths");
    return true;
}

bool Reader::drawInsert(const DxfInsert& insert, const Placement& place, const QByteArray& layer,
                        int depth) {
    const qint64 copies = qint64(insert.columns) * insert.rows;
    const QString name = decoded(insert.block);
    const auto found = m_blocks.find(name.toCaseFolded());
    if (found == m_blocks.end()) {
        m_builder.note("missing_block", name, copies);
        return true;
    }
    Block& block = *found;
    if (block.external) {
        m_builder.note("external_block", name, copies);
        return true;
    }
    if (block.open || depth >= kDeepestInsert) {
        m_builder.note("recursive_block", name, copies);
        return true;
    }
    // A block with nothing to draw may have a billion copies.
    std::vector<const DxfObject*> drawn;
    for (const DxfObject& object : block.objects) {
        if (!noteUnread(object, copies))
            drawn.push_back(&object);
        else if (!work(object.weight) || !workOnNames(object, layer))
            return false;
    }
    if (drawn.empty())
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
            for (const DxfObject* object : drawn)
                if (!draw(*object, whole, layer, depth + 1))
                    return false;
        }
    }
    block.open = false;
    return true;
}

Imported Reader::read() {
    if (m_file.size() > m_options.mostBytes) {
        m_builder.stopAt(m_file.size(), m_options.mostBytes, QStringLiteral("bytes"));
        return m_builder.take();
    }
    if (!findSections())
        return m_builder.take();
    // Names need the header, and objects need the layers and blocks, in whatever order a
    // program wrote them.
    const auto each = [&](const char* name, auto&& read) {
        for (const Section& section : m_sections)
            if (section.name == name && !m_builder.failed())
                read(section.start);
    };
    each("HEADER", [&](qint64 start) { readHeader(start); });
    const auto unit = std::find_if(kUnits.begin(), kUnits.end(),
                                   [&](const Unit& u) { return m_units && u.number == *m_units; });
    const bool known = m_options.millimetresPerUnit || unit != kUnits.end();
    if (!m_options.millimetresPerUnit && unit != kUnits.end())
        m_options.millimetresPerUnit = unit->millimetres;
    else if (unit != kUnits.end() &&
             !geom::isExactly(*m_options.millimetresPerUnit, unit->millimetres))
        m_builder.note("other_units", QString::fromLatin1(unit->name));
    each("TABLES", [&](qint64 start) { readLayers(start); });
    each("BLOCKS", [&](qint64 start) { readBlocks(start); });
    each("ENTITIES", [&](qint64 start) { readObjects(start); });

    // Without an object, the units make no difference.
    if (!m_builder.failed() && !known && m_builder.objects() > 0) {
        const auto& box = m_builder.bounds();
        m_builder.fail(
            "unknown_units",
            QStringLiteral("The file does not say what its units are. The drawing is %1 by %2 of "
                           "them large.")
                .arg(roundedText(box.width()), roundedText(box.height())));
    }
    return m_builder.take();
}

} // namespace

Imported readDxf(QByteArrayView file, const DxfOptions& options) {
    return Reader(file, options).read();
}

} // namespace hobel::io
