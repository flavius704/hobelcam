// SPDX-License-Identifier: EUPL-1.2
#include "io/wmf_read.h"

#include "geom/bounds.h"
#include "geom/compare.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "io/import_builder.h"

#include <QHash>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <numbers>
#include <queue>
#include <utility>
#include <vector>

namespace hobel::io {
namespace {

using geom::Segment;
using geom::Transform;
using geom::Vec2;

constexpr std::array kTexts{
    ImportText{"invisible", "1 %2 was left out, because it has neither a line nor a filling.",
               "%1 %2 objects were left out, because they have neither a line nor a filling."},
    ImportText{"clipped", "1 object shows perhaps only in part in the file. All of it was read.",
               "%1 objects show perhaps only in part in the file. All of them were read."},
    ImportText{
        "right_to_left",
        "The file is drawn from right to left, which was not looked at. The drawing may be a "
        "mirror image.",
        ""},
    ImportText{"dashed", "1 dashed line was read as a whole one.",
               "%1 dashed lines were read as whole ones."},
};

constexpr double kInch = 25.4;
constexpr qsizetype kPlaceable = 22; // bytes of the header with the size
constexpr qsizetype kHeader = 18;
constexpr qsizetype kOrder = 6; // bytes of an order without values
constexpr std::size_t kMostSaved = 10'000;
constexpr std::size_t kMostTools = 65'536; // that a number of 16 bits can name

// The low byte of the number of an order. The high one says how many values it has, and the
// specification asks readers not to rely on it.
enum class Order : quint8 {
    End = 0x00,
    SetMapMode = 0x03,
    SetRop2 = 0x04,
    SetWindowOrg = 0x0B,
    SetWindowExt = 0x0C,
    SetViewportOrg = 0x0D,
    SetViewportExt = 0x0E,
    OffsetWindowOrg = 0x0F,
    ScaleWindowExt = 0x10,
    OffsetViewportOrg = 0x11,
    ScaleViewportExt = 0x12,
    LineTo = 0x13,
    MoveTo = 0x14,
    ExcludeClipRect = 0x15,
    IntersectClipRect = 0x16,
    Arc = 0x17,
    Ellipse = 0x18,
    FloodFill = 0x19,
    Pie = 0x1A,
    Rectangle = 0x1B,
    RoundRect = 0x1C,
    PatBlt = 0x1D,
    SaveDc = 0x1E,
    SetPixel = 0x1F,
    OffsetClipRegion = 0x20,
    TextOut = 0x21,
    BitBlt = 0x22,
    StretchBlt = 0x23,
    Polygon = 0x24,
    Polyline = 0x25,
    RestoreDc = 0x27,
    FillRegion = 0x28,
    FrameRegion = 0x29,
    InvertRegion = 0x2A,
    PaintRegion = 0x2B,
    SelectClipRegion = 0x2C,
    SelectObject = 0x2D,
    Chord = 0x30,
    ExtTextOut = 0x32,
    SetDibToDevice = 0x33,
    SetLayout = 0x49,
    PolyPolygon = 0x38,
    DibBitBlt = 0x40,
    DibStretchBlt = 0x41,
    DibCreatePatternBrush = 0x42,
    StretchDib = 0x43,
    ExtFloodFill = 0x48,
    DeleteObject = 0xF0,
    CreatePalette = 0xF7,
    CreateBrush = 0xF8, // this and the two bitmaps are of Windows 2
    CreatePatternBrush = 0xF9,
    CreatePen = 0xFA,
    CreateFont = 0xFB,
    CreateBrushIndirect = 0xFC,
    CreateBitmapIndirect = 0xFD,
    CreateBitmap = 0xFE,
    CreateRegion = 0xFF,
};

const char* unreadKind(Order order) {
    switch (order) {
    case Order::TextOut:
    case Order::ExtTextOut:
        return "text";
    case Order::BitBlt:
    case Order::StretchBlt:
    case Order::SetDibToDevice:
    case Order::DibBitBlt:
    case Order::DibStretchBlt:
    case Order::StretchDib:
        return "picture";
    case Order::FloodFill:
    case Order::ExtFloodFill:
    case Order::PatBlt:
        return "filled area";
    case Order::FillRegion:
    case Order::FrameRegion:
    case Order::InvertRegion:
    case Order::PaintRegion:
        return "region";
    case Order::SetPixel:
        return "pixel";
    default:
        return nullptr;
    }
}

// Of what is read. Nothing for orders that do not draw.
const char* drawnKind(Order order) {
    switch (order) {
    case Order::Polygon:
    case Order::PolyPolygon:
        return "polygon";
    case Order::Polyline:
        return "polyline";
    case Order::Rectangle:
        return "rectangle";
    case Order::RoundRect:
        return "rounded rectangle";
    case Order::Ellipse:
        return "ellipse";
    case Order::Arc:
        return "arc";
    case Order::Pie:
        return "pie";
    case Order::Chord:
        return "chord";
    default:
        return nullptr;
    }
}

enum class MapMode : qint16 {
    Text = 1,
    LowMetric,
    HighMetric,
    LowEnglish,
    HighEnglish,
    Twips,
    Isotropic,
    Anisotropic,
};

struct FixedUnit {
    double millimetres;
    const char* name;
};
// Of the modes in which a unit has a size of its own. y goes up in them.
std::optional<FixedUnit> fixedUnit(MapMode mode) {
    switch (mode) {
    case MapMode::LowMetric:
        return FixedUnit{0.1, "0.1 mm"};
    case MapMode::HighMetric:
        return FixedUnit{0.01, "0.01 mm"};
    case MapMode::LowEnglish:
        return FixedUnit{kInch / 100.0, "1/100 inch"};
    case MapMode::HighEnglish:
        return FixedUnit{kInch / 1000.0, "1/1000 inch"};
    case MapMode::Twips:
        return FixedUnit{kInch / 1440.0, "1/1440 inch"};
    default:
        return std::nullopt;
    }
}

struct Pen {
    std::optional<doc::Colour> colour; // nothing for one that draws no line
    bool dashed = false;
};
struct Brush {
    std::optional<doc::Colour> colour;
};
struct Tool {
    enum class Kind { None, Pen, Brush, Region, Other };
    Kind kind = Kind::None;
    Pen pen;
    Brush brush;
};

// What saving and restoring brings back.
struct State {
    MapMode mode = MapMode::Anisotropic;
    Vec2 windowOrigin, viewportOrigin;
    Vec2 window{1.0, 1.0};
    std::optional<Vec2> viewport;
    Pen pen{doc::Colour{0, 0, 0}, false};
    Brush brush{doc::Colour{255, 255, 255}};
    Vec2 position; // in the coordinates of the file
    bool draws = true;
    std::optional<geom::Bounds> clip; // on the sheet
    bool hasOddClip = false;          // one that is not a rectangle
};

// The values of an order, 16 bits each.
class Values {
public:
    explicit Values(QByteArrayView bytes) : m_bytes(bytes) {}

    qsizetype count() const { return m_bytes.size() / 2; }
    quint16 word(qsizetype i) const { return qFromLittleEndian<quint16>(m_bytes.data() + 2 * i); }
    double number(qsizetype i) const { return static_cast<qint16>(word(i)); }
    // Most orders have y first.
    Vec2 yx(qsizetype i) const { return {number(i + 1), number(i)}; }
    Vec2 xy(qsizetype i) const { return {number(i), number(i + 1)}; }

private:
    QByteArrayView m_bytes;
};

doc::Colour colourAt(const Values& values, qsizetype i) {
    const quint16 low = values.word(i);
    const quint16 high = values.word(i + 1);
    constexpr int kPaletteIndex = 1;
    if (high >> 8 == kPaletteIndex)
        return {0, 0, 0};
    return {static_cast<quint8>(low & 0xFF), static_cast<quint8>(low >> 8),
            static_cast<quint8>(high & 0xFF)};
}

Vec2 absolute(Vec2 v) {
    return {std::abs(v.x), std::abs(v.y)};
}

bool isUsable(Vec2 extent) {
    return std::isnormal(extent.x) && std::isnormal(extent.y);
}

// Everything an order draws, on the sheet.
struct Drawing {
    const char* kind;
    std::vector<std::vector<Segment>> contours;
    bool closed = true;  // and so filled
    bool isLine = false; // never filled, even if it is closed
};

std::vector<Segment> straight(const std::vector<Vec2>& points, bool closed) {
    std::vector<Segment> segments;
    segments.reserve(points.size());
    for (std::size_t i = 1; i < points.size(); ++i)
        segments.push_back(Segment::line(points[i - 1], points[i]));
    if (closed && points.size() > 1 && points.front() != points.back())
        segments.push_back(Segment::line(points.back(), points.front()));
    return segments;
}

class Player {
public:
    Player(QByteArrayView file, const WmfOptions& options)
        : m_file(file), m_options(options),
          m_builder(kTexts, options.mostObjects, options.mostSegments) {}

    Imported play();

private:
    struct Record {
        qsizetype offset;
        Order order;
        Values values;
    };
    enum class Next { Order, End, Damaged };
    Next next(qsizetype& at, Record& record) const;

    bool readHeaders();
    void findPage();
    bool carryOut(const Record& record);
    bool changeState(const Record& record);
    bool draw(const Record& record);

    Transform toSheet();
    bool add(Drawing&& drawing);
    bool finishLine();
    std::optional<Drawing> polygon(Order order, const Values& values);
    std::optional<Drawing> polygons(const Values& values);
    std::optional<Drawing> roundShape(Order order, const Values& values);
    void intersectClip(const geom::Bounds& box);
    void addTool(Tool tool);
    bool damaged(qsizetype offset);
    bool invalid(const char* kind) {
        m_builder.note("invalid", QString::fromLatin1(kind));
        return true;
    }

    QByteArrayView m_file;
    const WmfOptions& m_options;
    ImportBuilder m_builder;

    qsizetype m_firstOrder = 0;
    std::optional<double> m_perInch; // units, out of the header
    double m_unit = 1.0;             // mm for one unit of the viewport
    bool m_isUnitKnown = false;
    bool m_usedUnit = false;
    std::optional<Vec2> m_page; // size of the viewport if no order sets one
    double m_bottom = 0.0;      // y of the lower edge of the page in the viewport

    State m_state;
    std::vector<State> m_saved;
    std::vector<Tool> m_tools;
    std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<>> m_freeTools;
    std::vector<Vec2> m_line; // the points of a stroke that may still go on, on the sheet
    QHash<QString, std::size_t> m_layers;
};

Player::Next Player::next(qsizetype& at, Record& record) const {
    const qsizetype left = m_file.size() - at;
    if (left < kOrder)
        return Next::End;
    const char* const start = m_file.data() + at;
    const qint64 bytes = 2 * qint64(qFromLittleEndian<quint32>(start));
    if (bytes < kOrder)
        return Next::Damaged;
    if (bytes > left)
        return Next::End;
    record = {at, static_cast<Order>(static_cast<quint8>(start[4])),
              Values(m_file.sliced(at + kOrder, bytes - kOrder))};
    at += bytes;
    return Next::Order;
}

bool hasPlaceable(QByteArrayView file) {
    return file.startsWith("\xD7\xCD\xC6\x9A");
}

bool hasHeader(QByteArrayView file) {
    if (file.size() < kHeader)
        return false;
    const Values words(file.first(kHeader));
    const quint16 version = words.word(2);
    return (words.word(0) == 1 || words.word(0) == 2) && words.word(1) == kHeader / 2 &&
           (version == 0x0100 || version == 0x0300);
}

bool Player::damaged(qsizetype offset) {
    m_builder.fail("damaged", QStringLiteral("The file is damaged."), offset);
    return false;
}

bool Player::readHeaders() {
    if (!looksLikeWmf(m_file)) {
        m_builder.fail("not_wmf", QStringLiteral("This is not a WMF file."));
        return false;
    }
    if (hasPlaceable(m_file)) {
        if (m_file.size() < kPlaceable || !hasHeader(m_file.sliced(kPlaceable)))
            return damaged(std::min(m_file.size(), kPlaceable));
        // After the key and a number without a meaning: left, top, right, bottom and the units
        // of an inch. The sum after them is wrong in too many files to go by it.
        const Values words(m_file.first(kPlaceable));
        const Vec2 corner = words.xy(3);
        const Vec2 size = words.xy(5) - corner;
        if (isUsable(size)) {
            m_page = absolute(size);
            m_state.windowOrigin = corner;
            m_state.window = size;
        }
        if (words.word(7) != 0)
            m_perInch = words.word(7);
        m_firstOrder = kPlaceable;
    }
    m_firstOrder += kHeader;
    return true;
}

// The program that shows the file decides how large the window is, so the first one is taken as
// it is if there is no header with the size.
void Player::findPage() {
    std::optional<Vec2> window, viewport;
    qsizetype at = m_firstOrder;
    Record record{0, Order::End, Values({})};
    while (next(at, record) == Next::Order && record.order != Order::End) {
        const bool isWindow = record.order == Order::SetWindowExt;
        if ((!isWindow && record.order != Order::SetViewportExt) || record.values.count() < 2)
            continue;
        std::optional<Vec2>& size = isWindow ? window : viewport;
        if (const Vec2 extent = record.values.yx(0); !size && isUsable(extent))
            size = absolute(extent);
        if (viewport && (window || m_page))
            break;
    }
    if (!m_page)
        m_page = window;
    m_bottom = viewport ? viewport->y : m_page ? m_page->y : 0.0;
}

Transform Player::toSheet() {
    const auto fixed = fixedUnit(m_state.mode);
    Vec2 scale{1.0, 1.0};
    if (fixed) {
        const double own = m_options.millimetresPerUnit.value_or(fixed->millimetres);
        scale = {own / m_unit, -own / m_unit};
    } else if (m_state.mode != MapMode::Text) {
        const Vec2 viewport = m_state.viewport.value_or(m_page.value_or(Vec2{1.0, 1.0}));
        scale = {viewport.x / m_state.window.x, viewport.y / m_state.window.y};
        if (m_state.mode == MapMode::Isotropic) {
            const double least = std::min(std::abs(scale.x), std::abs(scale.y));
            scale = {std::copysign(least, scale.x), std::copysign(least, scale.y)};
        }
    }
    const Vec2 origin{m_state.viewportOrigin.x - m_state.windowOrigin.x * scale.x,
                      m_state.viewportOrigin.y - m_state.windowOrigin.y * scale.y};
    return {scale.x * m_unit,
            0.0,
            0.0,
            -scale.y * m_unit,
            origin.x * m_unit,
            (m_bottom - origin.y) * m_unit};
}

bool Player::add(Drawing&& drawing) {
    const QString kind = QString::fromLatin1(drawing.kind);
    const std::optional<doc::Colour> line = m_state.pen.colour;
    const std::optional<doc::Colour> filling =
        drawing.closed && !drawing.isLine ? m_state.brush.colour : std::nullopt;
    if (!m_state.draws || (!line && !filling)) {
        m_builder.note("invisible", kind);
        return true;
    }
    std::vector<geom::Contour> contours;
    contours.reserve(drawing.contours.size());
    qint64 tinyPieces = 0;
    geom::Bounds box;
    for (const std::vector<Segment>& segments : drawing.contours) {
        CleanContour clean = cleanContour(segments, drawing.closed);
        tinyPieces += clean.tinyPieces;
        if (clean.contour) {
            box.include(clean.contour->bounds());
            contours.push_back(std::move(*clean.contour));
        } else if (!clean.vanished) {
            return invalid(drawing.kind);
        }
    }
    if (contours.empty()) {
        m_builder.note("vanished", kind);
        return true;
    }
    if (const auto fixed = fixedUnit(m_state.mode); !fixed)
        m_usedUnit = true;
    else if (m_options.millimetresPerUnit)
        m_builder.note("other_units", QString::fromLatin1(fixed->name));

    const doc::Colour colour = line ? *line : *filling;
    QString name = colourName(colour);
    if (!line)
        name += QStringLiteral(" filled");
    const auto known = m_layers.constFind(name);
    const std::size_t which = known != m_layers.cend() ? *known : m_builder.layers().size();
    if (known == m_layers.cend()) {
        ImportedLayer& layer = m_builder.layers().emplace_back();
        layer.name = name;
        layer.colour = colour;
        m_layers.insert(name, which);
    }
    switch (
        m_builder.add(m_builder.layers()[which], kind, std::move(contours), tinyPieces, colour)) {
    case ImportBuilder::Added::Stopped:
        return false;
    case ImportBuilder::Added::LeftOut:
        return true;
    case ImportBuilder::Added::Yes:
        break;
    }
    const auto isOutside = [&](const geom::Bounds& clip) {
        return geom::isLess(box.min.x, clip.min.x) || geom::isLess(box.min.y, clip.min.y) ||
               geom::isMore(box.max.x, clip.max.x) || geom::isMore(box.max.y, clip.max.y);
    };
    if (m_state.hasOddClip || (m_state.clip && isOutside(*m_state.clip)))
        m_builder.note("clipped");
    if (line && m_state.pen.dashed)
        m_builder.note("dashed");
    return true;
}

bool Player::finishLine() {
    if (m_line.empty())
        return true;
    const std::vector<Vec2> points = std::exchange(m_line, {});
    return add({"line", {straight(points, false)}, false});
}

void Player::intersectClip(const geom::Bounds& box) {
    if (!m_state.clip) {
        m_state.clip = box;
        return;
    }
    geom::Bounds& clip = *m_state.clip;
    clip.min = {std::max(clip.min.x, box.min.x), std::max(clip.min.y, box.min.y)};
    clip.max = {std::min(clip.max.x, box.max.x), std::min(clip.max.y, box.max.y)};
}

// Orders name a tool by its number, and a new one gets the lowest that is free.
void Player::addTool(Tool tool) {
    if (!m_freeTools.empty()) {
        m_tools[m_freeTools.top()] = tool;
        m_freeTools.pop();
    } else if (m_tools.size() < kMostTools) {
        m_tools.push_back(tool);
    }
}

// False if the file is damaged there.
bool Player::changeState(const Record& record) {
    const Values& values = record.values;
    const auto hasAtLeast = [&](qsizetype count) {
        return values.count() >= count || damaged(record.offset);
    };
    // Windows takes no notice of sizes in the modes that have a scale of their own.
    const bool takesSizes =
        m_state.mode == MapMode::Isotropic || m_state.mode == MapMode::Anisotropic;
    const auto scaled = [&](Vec2 extent) {
        // Divisor and factor for y, then the same for x.
        const Vec2 result{extent.x * values.number(3) / values.number(2),
                          extent.y * values.number(1) / values.number(0)};
        return takesSizes && isUsable(result) ? result : extent;
    };
    switch (record.order) {
    case Order::SetMapMode:
        if (!hasAtLeast(1))
            return false;
        if (values.word(0) >= 1 && values.word(0) <= 8)
            m_state.mode = static_cast<MapMode>(values.word(0));
        return true;
    case Order::SetLayout:
        if (!hasAtLeast(1))
            return false;
        if (values.word(0) & 1)
            m_builder.note("right_to_left");
        return true;
    case Order::SetRop2: {
        constexpr int kLeaveAsItIs = 11;
        if (!hasAtLeast(1))
            return false;
        m_state.draws = values.word(0) != kLeaveAsItIs;
        return true;
    }
    case Order::SetWindowOrg:
        if (!hasAtLeast(2))
            return false;
        m_state.windowOrigin = values.yx(0);
        return true;
    case Order::SetViewportOrg:
        if (!hasAtLeast(2))
            return false;
        m_state.viewportOrigin = values.yx(0);
        return true;
    case Order::OffsetWindowOrg:
        if (!hasAtLeast(2))
            return false;
        m_state.windowOrigin = m_state.windowOrigin + values.yx(0);
        return true;
    case Order::OffsetViewportOrg:
        if (!hasAtLeast(2))
            return false;
        m_state.viewportOrigin = m_state.viewportOrigin + values.yx(0);
        return true;
    case Order::SetWindowExt:
        if (!hasAtLeast(2))
            return false;
        if (takesSizes && isUsable(values.yx(0)))
            m_state.window = values.yx(0);
        return true;
    case Order::SetViewportExt:
        if (!hasAtLeast(2))
            return false;
        if (takesSizes && isUsable(values.yx(0)))
            m_state.viewport = values.yx(0);
        return true;
    case Order::ScaleWindowExt:
        if (!hasAtLeast(4))
            return false;
        m_state.window = scaled(m_state.window);
        return true;
    case Order::ScaleViewportExt:
        if (!hasAtLeast(4))
            return false;
        m_state.viewport = scaled(m_state.viewport.value_or(m_page.value_or(Vec2{1.0, 1.0})));
        return true;
    case Order::MoveTo:
        if (!hasAtLeast(2))
            return false;
        m_state.position = values.yx(0);
        return true;
    case Order::SaveDc:
        if (m_saved.size() >= kMostSaved)
            return m_builder.stopAt(static_cast<qint64>(m_saved.size()) + 1,
                                    static_cast<qint64>(kMostSaved),
                                    QStringLiteral("saved states"));
        m_saved.push_back(m_state);
        return true;
    case Order::RestoreDc: {
        if (!hasAtLeast(1))
            return false;
        // Below 0 counts from the last one, and above from the first.
        const auto which = static_cast<qint64>(values.number(0));
        const auto saved = static_cast<qint64>(m_saved.size());
        const qint64 index = which < 0 ? saved + which : which - 1;
        if (index >= 0 && index < saved) {
            m_state = m_saved[static_cast<std::size_t>(index)];
            m_saved.resize(static_cast<std::size_t>(index));
        }
        return true;
    }
    case Order::IntersectClipRect: {
        if (!hasAtLeast(4))
            return false;
        const Transform map = toSheet();
        geom::Bounds box;
        box.include(map(values.yx(0)));
        box.include(map(values.yx(2)));
        intersectClip(box);
        return true;
    }
    case Order::ExcludeClipRect:
        m_state.hasOddClip = true;
        return true;
    case Order::OffsetClipRegion:
        if (!hasAtLeast(2))
            return false;
        if (m_state.clip) {
            const Vec2 by = toSheet().applyToVector(values.yx(0));
            m_state.clip->min = m_state.clip->min + by;
            m_state.clip->max = m_state.clip->max + by;
        }
        return true;
    case Order::SelectClipRegion: {
        if (!hasAtLeast(1))
            return false;
        // It takes the place of the one before. Without a region, nothing is clipped.
        const std::size_t index = values.word(0);
        m_state.clip.reset();
        m_state.hasOddClip = index < m_tools.size() && m_tools[index].kind == Tool::Kind::Region;
        return true;
    }
    case Order::SelectObject: {
        if (!hasAtLeast(1))
            return false;
        const std::size_t index = values.word(0);
        if (index >= m_tools.size())
            return true;
        const Tool& tool = m_tools[index];
        if (tool.kind == Tool::Kind::Pen)
            m_state.pen = tool.pen;
        else if (tool.kind == Tool::Kind::Brush)
            m_state.brush = tool.brush;
        else if (tool.kind == Tool::Kind::Region) {
            m_state.clip.reset();
            m_state.hasOddClip = true;
        }
        return true;
    }
    case Order::DeleteObject: {
        if (!hasAtLeast(1))
            return false;
        const std::size_t index = values.word(0);
        if (index < m_tools.size() && m_tools[index].kind != Tool::Kind::None) {
            m_tools[index] = {};
            m_freeTools.push(index);
        }
        return true;
    }
    case Order::CreatePen: {
        if (!hasAtLeast(5)) // style, two for the width, two for the colour
            return false;
        constexpr int kStyles = 0x0F;
        constexpr int kLastDashed = 4;
        constexpr int kNone = 5;
        const int style = values.word(0) & kStyles;
        Tool tool{Tool::Kind::Pen, {}, {}};
        if (style != kNone)
            tool.pen = {colourAt(values, 3), style >= 1 && style <= kLastDashed};
        addTool(tool);
        return true;
    }
    case Order::CreateBrushIndirect: {
        if (!hasAtLeast(3))
            return false;
        constexpr int kNone = 1;
        Tool tool{Tool::Kind::Brush, {}, {}};
        if (values.word(0) != kNone)
            tool.brush.colour = colourAt(values, 1);
        addTool(tool);
        return true;
    }
    case Order::CreateBrush:
    case Order::CreatePatternBrush:
    case Order::DibCreatePatternBrush:
        addTool({Tool::Kind::Brush, {}, {doc::Colour{0, 0, 0}}});
        return true;
    case Order::CreateRegion:
        addTool({Tool::Kind::Region, {}, {}});
        return true;
    case Order::CreatePalette:
    case Order::CreateFont:
    case Order::CreateBitmap:
    case Order::CreateBitmapIndirect:
        addTool({Tool::Kind::Other, {}, {}});
        return true;
    default:
        return true; // nothing that changes a vector
    }
}

std::optional<Drawing> Player::polygon(Order order, const Values& values) {
    const qsizetype count = values.count() > 0 ? values.word(0) : 0;
    if (count == 0 || values.count() < 1 + 2 * count)
        return std::nullopt;
    const Transform map = toSheet();
    std::vector<Vec2> points;
    points.reserve(static_cast<std::size_t>(count));
    for (qsizetype i = 0; i < count; ++i)
        points.push_back(map(values.xy(1 + 2 * i)));
    const bool closed = order == Order::Polygon;
    return Drawing{drawnKind(order), {straight(points, closed)}, closed};
}

std::optional<Drawing> Player::polygons(const Values& values) {
    const qsizetype count = values.count() > 0 ? values.word(0) : 0;
    if (count == 0 || values.count() < 1 + count)
        return std::nullopt;
    qsizetype points = 0;
    for (qsizetype i = 0; i < count; ++i)
        points += values.word(1 + i);
    if (values.count() < 1 + count + 2 * points)
        return std::nullopt;
    const Transform map = toSheet();
    Drawing drawing{drawnKind(Order::PolyPolygon), {}, true};
    drawing.contours.reserve(static_cast<std::size_t>(count));
    qsizetype at = 1 + count;
    for (qsizetype i = 0; i < count; ++i) {
        std::vector<Vec2> outline;
        outline.reserve(values.word(1 + i));
        for (int left = values.word(1 + i); left > 0; --left, at += 2)
            outline.push_back(map(values.xy(at)));
        drawing.contours.push_back(straight(outline, true));
    }
    return drawing;
}

// What has a box for its size.
std::optional<Drawing> Player::roundShape(Order order, const Values& values) {
    const Transform map = toSheet();
    // The box is always last: bottom, right, top, left.
    const qsizetype box = order == Order::Ellipse || order == Order::Rectangle ? 0
                          : order == Order::RoundRect                          ? 2
                                                                               : 4;
    Drawing drawing{drawnKind(order), {}, order != Order::Arc};
    if (values.count() < box + 4)
        return std::nullopt;
    const Vec2 one = map(values.yx(box));
    const Vec2 other = map(values.yx(box + 2));
    const Vec2 size = absolute(map.applyToVector(values.yx(box) - values.yx(box + 2)));
    if (!std::isfinite(size.x) || !std::isfinite(size.y))
        return std::nullopt;
    // Windows draws nothing in an empty box either.
    if (geom::isNothing(std::min(size.x, size.y)))
        return drawing;
    const auto take = [&](const std::optional<geom::Contour>& contour) {
        if (contour)
            drawing.contours.push_back(contour->segments());
        return contour ? std::optional(std::move(drawing)) : std::nullopt;
    };

    if (order == Order::Rectangle || order == Order::RoundRect) {
        const Vec2 corner{std::min(one.x, other.x), std::min(one.y, other.y)};
        Vec2 round;
        if (order == Order::RoundRect)
            round = absolute(map.applyToVector(values.yx(0))) * 0.5;
        round = {std::min(round.x, size.x / 2.0), std::min(round.y, size.y / 2.0)};
        if (geom::isNothing(std::min(round.x, round.y)))
            return take(geom::rectangleOutline(corner, size.x, size.y, 0.0));
        // Made so high that the corners are circles, and then brought to its height.
        const double stretch = round.y / round.x;
        const double height = size.y / stretch;
        const auto made = geom::rectangleOutline({}, size.x, height,
                                                 std::min({round.x, size.x / 2.0, height / 2.0}));
        if (!made)
            return std::nullopt;
        return take(made->transformed({1.0, 0.0, 0.0, stretch, corner.x, corner.y}));
    }

    const Vec2 radii = size * 0.5;
    const Vec2 centre = (one + other) * 0.5;
    // A circle of the true size is mapped, not one of radius 1: tolerances are lengths.
    const double radius = std::max(radii.x, radii.y);
    const Transform stretch{radii.x / radius, 0.0, 0.0, radii.y / radius, centre.x, centre.y};
    double start = 0.0;
    double sweep = 360.0;
    if (order != Order::Ellipse) {
        // The ends are where lines from the centre through two points cross the ellipse. It goes
        // against the clock as it is seen, even if the file has y upwards.
        const auto angleOf = [&](qsizetype i) {
            const Vec2 to = map(values.yx(i)) - centre;
            return std::atan2(to.y / radii.y, to.x / radii.x) * 180.0 / std::numbers::pi;
        };
        start = angleOf(2);
        // Both points on one line from the centre mean the whole ellipse. Worked out from different
        // points, the two angles can differ in the last digit.
        const double turn = angleOf(0) - start;
        const double degree = std::numbers::pi / 180.0;
        const bool isSameWay =
            geom::isNothing(std::abs(std::remainder(turn, 360.0)) * degree, geom::tol::kSameWay);
        sweep = isSameWay ? 360.0 : std::fmod(turn + 720.0, 360.0);
    }
    if (order == Order::Ellipse || geom::isExactly(sweep, 360.0)) {
        drawing.closed = true;
        drawing.isLine = order == Order::Arc;
        return take(geom::ellipseOutline({}, radius, radius, stretch));
    }
    const auto arc = geom::arcPath({}, radius, start, sweep);
    if (!arc)
        return std::nullopt;
    std::vector<Segment> segments = arc->transformed(stretch).segments();
    const Vec2 first = segments.front().start();
    const Vec2 last = segments.back().end();
    if (order == Order::Pie) {
        segments.push_back(Segment::line(last, centre));
        segments.push_back(Segment::line(centre, first));
    } else if (order == Order::Chord) {
        segments.push_back(Segment::line(last, first));
    }
    drawing.contours.push_back(std::move(segments));
    return drawing;
}

bool Player::draw(const Record& record) {
    const char* const kind = drawnKind(record.order);
    if (!kind)
        return true;
    std::optional<Drawing> drawing;
    if (record.order == Order::Polygon || record.order == Order::Polyline)
        drawing = polygon(record.order, record.values);
    else if (record.order == Order::PolyPolygon)
        drawing = polygons(record.values);
    else
        drawing = roundShape(record.order, record.values);
    return drawing ? add(std::move(*drawing)) : invalid(kind);
}

bool Player::carryOut(const Record& record) {
    if (record.order == Order::LineTo) {
        if (record.values.count() < 2)
            return invalid("line");
        const Transform map = toSheet();
        if (m_line.empty())
            m_line.push_back(map(m_state.position));
        m_state.position = record.values.yx(0);
        m_line.push_back(map(m_state.position));
        // add() would tell, but only after all lines were gathered.
        return static_cast<qint64>(m_line.size()) - 1 <= m_builder.segmentsLeft() || finishLine();
    }
    if (!finishLine())
        return false;
    if (const char* const kind = unreadKind(record.order)) {
        m_builder.note("unsupported", QString::fromLatin1(kind));
        return true;
    }
    return changeState(record) && draw(record);
}

Imported Player::play() {
    if (m_file.size() > m_options.mostBytes) {
        m_builder.stopAt(m_file.size(), m_options.mostBytes, QStringLiteral("bytes"));
        return m_builder.take();
    }
    if (!readHeaders())
        return m_builder.take();
    findPage();
    m_isUnitKnown = m_options.millimetresPerUnit || m_perInch;
    if (m_options.millimetresPerUnit) {
        m_unit = *m_options.millimetresPerUnit;
        if (m_perInch)
            m_builder.note("other_units",
                           QStringLiteral("1/%1 inch").arg(QString::number(*m_perInch)));
    } else if (m_perInch) {
        m_unit = kInch / *m_perInch;
    }

    qsizetype at = m_firstOrder;
    Record record{0, Order::End, Values({})};
    for (;;) {
        const Next found = next(at, record);
        if (found == Next::Damaged) {
            damaged(at);
            return m_builder.take();
        }
        if (found == Next::Order && record.order != Order::End) {
            if (!carryOut(record))
                return m_builder.take();
            continue;
        }
        if (found == Next::End)
            m_builder.note("cut_short");
        break;
    }
    if (!finishLine())
        return m_builder.take();
    if (m_usedUnit && !m_isUnitKnown) {
        const geom::Bounds& bounds = m_builder.bounds();
        m_builder.fail("unknown_units",
                       QStringLiteral("The file does not say how large it is. The drawing is %1 "
                                      "by %2 of its units large.")
                           .arg(roundedText(bounds.width()), roundedText(bounds.height())));
    }
    return m_builder.take();
}

} // namespace

bool looksLikeWmf(QByteArrayView file) {
    return hasPlaceable(file) || hasHeader(file);
}

Imported readWmf(QByteArrayView file, const WmfOptions& options) {
    return Player(file, options).play();
}

} // namespace hobel::io
