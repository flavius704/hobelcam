// SPDX-License-Identifier: EUPL-1.2
#include "shell/draw_tool.h"

#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "shell/camera.h"
#include "shell/number_text.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QSettings>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace hobel::shell {
namespace {

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

struct Say {
    Q_DECLARE_TR_FUNCTIONS(hobel::shell::Drawing)
};

using Kind = PathField::Kind;
using Range = PathField::Range;
using Unit = PathField::Unit;
using Shape = DrawTool::Shape;

constexpr double kMostVertices = 10000.0; // docs/hbl-format.md

constexpr PathField place(const char* name, const char* label) {
    return {.kind = Kind::Number,
            .name = name,
            .argument = name,
            .label = label,
            .range = Range::Any,
            .isRemembered = false};
}
constexpr PathField size(const char* name, const char* label, double usual,
                         const char* tip = nullptr) {
    return {.kind = Kind::Number,
            .name = name,
            .argument = name,
            .label = label,
            .tip = tip,
            .usual = usual};
}
constexpr PathField degrees(double usual, bool isRemembered) {
    return {.kind = Kind::Number,
            .name = "angle",
            .argument = "angle",
            .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Angle:"),
            .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                     "Counter-clockwise. 0 points to the right, 90 up."),
            .unit = Unit::Degrees,
            .range = Range::Any,
            .usual = usual,
            .isRemembered = isRemembered};
}

constexpr PathField kLeft =
    place("x", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Lower left corner X:"));
constexpr PathField kMiddle = place("x", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Middle X:"));
constexpr PathField kNext = place("x", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Point X:"));
constexpr PathField kY = place("y", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Y:"));
constexpr PathField kWidth =
    size("width", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Width:"), 100.0);
constexpr PathField kHeight =
    size("height", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Height:"), 50.0);

// Not remembered: one that is too large for the next rectangle would be in its way.
constexpr PathField kRectangle[] = {
    kLeft,
    kY,
    kWidth,
    kHeight,
    {.kind = Kind::Number,
     .name = "radius",
     .argument = "radius",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Corner radius:"),
     .range = Range::NotNegative,
     .isRemembered = false}};
constexpr PathField kCircle[] = {
    kMiddle, kY, size("diameter", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Diameter:"), 20.0)};
constexpr PathField kArc[] = {
    place("x", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Start X:")),
    kY,
    place("end-x", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "End X:")),
    place("end-y", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Y:")),
    {.kind = Kind::Number,
     .name = "radius",
     .argument = "radius",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Radius:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "The mouse says to which side it bends. Without the mouse it goes "
                              "the short way, counter-clockwise."),
     .isRemembered = false}};
// Where they are in kArc.
constexpr std::size_t kEndX = 2;
constexpr std::size_t kEndY = 3;
constexpr std::size_t kArcRadius = 4;
// In mm. The command takes a centre and angles, and with a larger radius their last digits would
// move the ends by more than tol::kSamePoint.
constexpr double kLargestArc = 1e8;
constexpr PathField kEllipse[] = {kMiddle, kY, kWidth, kHeight};
constexpr PathField kPolygon[] = {
    kMiddle,
    kY,
    size("radius", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Radius:"), 50.0,
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From the middle to a corner.")),
    {.kind = Kind::Whole,
     .name = "vertices",
     .argument = "vertices",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Corners:"),
     .unit = Unit::None,
     .range = Range::Between,
     .least = 3.0,
     .most = kMostVertices,
     .usual = 6.0},
    degrees(90.0, true)};
constexpr PathField kStar[] = {
    kMiddle,
    kY,
    size("radius", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Radius:"), 50.0,
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From the middle to a tip.")),
    {.kind = Kind::Number,
     .name = "inner",
     .argument = "inner",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Inner radius:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "From the middle to between two tips, as a part of the radius."),
     .unit = Unit::Percent,
     .range = Range::Between,
     .least = 1.0,
     .most = 99.0,
     .usual = 40.0},
    {.kind = Kind::Whole,
     .name = "tips",
     .argument = "tips",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Tips:"),
     .unit = Unit::None,
     .range = Range::Between,
     .least = 3.0,
     .most = kMostVertices,
     .usual = 5.0},
    degrees(90.0, true)};
constexpr PathField kText[] = {
    {.kind = Kind::Number,
     .name = "x",
     .argument = "x",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "X:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "Where the lines begin, have their middle or end, as they are "
                              "aligned."),
     .range = Range::Any,
     .isRemembered = false},
    {.kind = Kind::Number,
     .name = "y",
     .argument = "y",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Y:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Where the first line stands."),
     .range = Range::Any,
     .isRemembered = false},
    size("size", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Size:"), 50.0,
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Of the font. Capital letters have about 70 % of this height.")),
    {.kind = Kind::Number,
     .name = "letter-spacing",
     .argument = "letter_spacing",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Between letters:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "More distance than the font gives, as a part of the size. Below 0 "
                              "they come closer."),
     .unit = Unit::Percent,
     .range = Range::Between,
     .least = -100.0,
     .most = 1000.0},
    {.kind = Kind::Number,
     .name = "line-spacing",
     .argument = "line_spacing",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From line to line:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "As a part of the size."),
     .unit = Unit::Percent,
     .range = Range::Between,
     .least = 1.0,
     .most = 1000.0,
     .usual = 120.0}};
// Where they are in kText.
constexpr std::size_t kTextSize = 2;
constexpr std::size_t kLetterSpacing = 3;
constexpr std::size_t kLineSpacing = 4;
constexpr PathField kCurveText[] = {
    kText[kTextSize],
    kText[kLetterSpacing],
    {.kind = Kind::Number,
     .name = "distance",
     .argument = "distance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From the line:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "How far the letters stand away from it. Below 0 they reach over "
                              "it."),
     .range = Range::Any,
     .isRemembered = false},
    {.kind = Kind::Number,
     .name = "offset",
     .argument = "offset",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Along it:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "How far to move the text on, in the direction in which it is read. "
                              "Below 0 it goes back."),
     .range = Range::Any,
     .isRemembered = false}};
// Where they are in kCurveText.
constexpr std::size_t kCurveTextSize = 0;
constexpr std::size_t kCurveLetterSpacing = 1;
constexpr std::size_t kDistance = 2;
constexpr std::size_t kOffset = 3;
constexpr PathField kPoints[] = {
    kNext,
    kY,
    {.kind = Kind::Number,
     .name = "length",
     .argument = "length",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Length:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From the last point to this one."),
     .isRemembered = false},
    degrees(0.0, false)};
// Where they are in kPoints.
constexpr std::size_t kLength = 2;
constexpr std::size_t kAngle = 3;

constexpr DrawTool kTools[] = {
    {Shape::Rectangle, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "&Rectangle"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing", "Drag from corner to corner, or type the numbers."),
     "rectangle", kRectangle, 2},
    {Shape::Circle, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "&Circle"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing", "Drag from the middle, or type the numbers."),
     "circle", kCircle, 1},
    {Shape::Arc, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "&Arc"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing",
                       "Click the start and the end, then pull the bend and click again. "
                       "Backspace takes back the end."),
     "arc", kArc, 3},
    {Shape::Ellipse, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "&Ellipse"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing", "Drag from the middle, or type the numbers."),
     "ellipse", kEllipse, 2},
    {Shape::Polygon, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "&Polygon"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing", "Drag from the middle, or type the numbers."),
     "polygon", kPolygon, 1},
    {Shape::Star, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "S&tar"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing", "Drag from the middle, or type the numbers."),
     "star", kStar, 1},
    {Shape::Text, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "Te&xt"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing",
                       "Write the text and click where it goes, or type the place."),
     "text", kText, 1},
    {Shape::Line, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "&Line"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing",
                       "Click point after point. Return or a double click ends the line, a click "
                       "on the first point closes it, Backspace takes back a point."),
     "line", kPoints, 2},
    {Shape::Curve, QT_TRANSLATE_NOOP("hobel::shell::Drawing", "C&urve"),
     QT_TRANSLATE_NOOP("hobel::shell::Drawing",
                       "Click for a corner, drag for a bend. Return or a double click ends the "
                       "curve, a click on the first point closes it, Backspace takes back a "
                       "point."),
     "curve", kPoints, 2},
};
// With the name of the other one, as both have the same size and letters the next time.
constexpr DrawTool kAlongTool{
    Shape::CurveText,
    QT_TRANSLATE_NOOP("hobel::shell::Drawing", "Text Along a Line"),
    QT_TRANSLATE_NOOP(
        "hobel::shell::Drawing",
        "Write the text and point at the outline that it goes along. A click places it, "
        "and so does Return in a number."),
    "text",
    kCurveText,
    0};

// Where a press puts a point: on a round number, or on what it snapped to.
geom::Vec2 placeOf(const Drawing::Pointer& pointer) {
    return {roundedTo(pointer.at.x, pointer.perMm), roundedTo(pointer.at.y, pointer.perMm)};
}

bool isSame(geom::Vec2 a, geom::Vec2 b) {
    return geom::distance(a, b) <= geom::tol::kSamePoint;
}

bool isBent(geom::Vec2 handle) {
    return handle != geom::Vec2{};
}

QJsonArray point(geom::Vec2 at) {
    return {at.x, at.y};
}

QString settingOf(const DrawTool& tool, const PathField& field) {
    return text("draw/") + text(tool.name) + u'-' + text(field.name);
}

} // namespace

std::span<const DrawTool> drawTools() {
    return kTools;
}

const DrawTool& textTool(bool isAlong) {
    return isAlong ? kAlongTool : *std::ranges::find(kTools, Shape::Text, &DrawTool::shape);
}

std::vector<double> rememberedNumbers(const DrawTool& tool) {
    std::vector<double> numbers;
    for (const PathField& field : tool.fields) {
        double number = field.usual;
        if (field.isRemembered) {
            // Someone may have changed the file.
            bool isNumber = false;
            const double last = QSettings().value(settingOf(tool, field)).toDouble(&isNumber);
            if (isNumber && fits(last, field))
                number = last;
        }
        numbers.push_back(number);
    }
    return numbers;
}

void rememberNumbers(const DrawTool& tool, const std::vector<double>& numbers) {
    QSettings settings;
    for (std::size_t i = 0; i < tool.fields.size(); ++i)
        if (tool.fields[i].isRemembered)
            settings.setValue(settingOf(tool, tool.fields[i]), numbers[i]);
}

Drawing::Drawing(const DrawTool& tool, std::vector<double> numbers)
    : m_tool(&tool), m_numbers(std::move(numbers)), m_held(tool.fields.size(), Held::No),
      m_cameTyped(tool.fields.size(), false), m_before(m_numbers) {
    m_numbers.resize(tool.fields.size());
}

// ---- Numbers

bool Drawing::isOfUse(std::size_t field) const {
    return !m_tool->hasPoints() || field < kLength || !m_nodes.empty();
}

std::size_t Drawing::nextNumber() const {
    if (m_isEndSet)
        return kArcRadius;
    if (isAlong())
        return kCurveTextSize;
    return isOfUse(2) ? 2 : 0;
}

void Drawing::type(std::size_t field, std::optional<double> number) {
    m_held[field] = number && fits(*number, m_tool->fields[field]) ? Held::Typed : Held::Wrong;
    if (m_held[field] == Held::Typed)
        m_numbers[field] = *number;
    if (m_tool->hasPoints()) {
        // A point is said in one way or in the other.
        const std::size_t other = field < kLength ? kLength : 0;
        m_held[other] = m_held[other + 1] = Held::No;
    } else if (m_anchor && m_held[field] == Held::Typed && field < 2) {
        (field == 0 ? m_anchor->x : m_anchor->y) = *number;
    }
    // Nothing is left for the mouse to say about the end.
    if (m_tool->shape == Shape::Arc && m_anchor && m_held[kEndX] == Held::Typed &&
        m_held[kEndY] == Held::Typed)
        m_isEndSet = true;
    if (followsPointer())
        follow();
}

void Drawing::typeAsIn(const Drawing& other) {
    for (std::size_t i = 0; i < m_held.size(); ++i) {
        if (other.m_held[i] == Held::No)
            continue;
        m_held[i] = other.m_held[i];
        m_numbers[i] = other.m_numbers[i];
        m_cameTyped[i] = false;
    }
}

void Drawing::takeBack(std::size_t field, double shown) {
    if (m_cameTyped[field]) {
        type(field, shown);
        return;
    }
    const bool isChosenEnd =
        m_tool->shape == Shape::Arc && m_isEndSet && (field == kEndX || field == kEndY);
    // The end of an arc that was typed is chosen, as with a click, and the mouse is at the bend.
    m_held[field] = isChosenEnd && !m_placedEnd ? Held::Typed : Held::No;
    m_numbers[field] = shown;
    if (isChosenEnd && m_placedEnd)
        m_numbers[field] = field == kEndX ? m_placedEnd->x : m_placedEnd->y;
    // Not what was shown: a rectangle shows its lower left corner, which may be another one.
    if (m_anchor && field < 2) {
        double& at = field == 0 ? m_anchor->x : m_anchor->y;
        at = field == 0 ? m_placed.x : m_placed.y;
        m_numbers[field] = at;
    }
    if (followsPointer())
        follow();
}

double Drawing::number(std::size_t field, double fromMouse) {
    if (m_held[field] == Held::No)
        m_numbers[field] = fromMouse;
    return m_numbers[field];
}

bool Drawing::has(Held held) const {
    return std::ranges::find(m_held, held) != m_held.end();
}

void Drawing::release() {
    std::ranges::fill(m_held, Held::No);
    m_cameTyped.assign(m_held.size(), false);
}

// ---- The mouse

void Drawing::moveTo(const Pointer& pointer) {
    m_pointer = pointer;
    if (followsPointer())
        follow();
}

void Drawing::pointerLeft() {
    if (!m_tool->isText())
        return;
    m_pointer.reset();
    if (isAlong())
        return; // the line stays, so that the numbers can be tried on it
    // Or the last place at the edge of the picture would be taken for a chosen one.
    number(0, 0.0);
    number(1, 0.0);
}

void Drawing::begin(const Pointer& pointer) {
    m_before = m_numbers;
    m_placed = placeOf(pointer);
    const double x = number(0, m_placed.x);
    const double y = number(1, m_placed.y);
    m_anchor = {x, y};
}

void Drawing::follow() {
    if (m_tool->hasPoints())
        return followPoint();
    if (!m_pointer)
        return;
    if (m_tool->shape == Shape::Arc)
        return followArc();
    if (isAlong()) {
        if (m_pointer->line)
            m_line = m_pointer->line;
        return;
    }
    const double perMm = m_pointer->perMm;
    if (m_tool->shape == Shape::Text) {
        number(0, roundedTo(m_pointer->at.x, perMm));
        number(1, roundedTo(m_pointer->at.y, perMm));
        return;
    }
    // The size is what gets a round number, as it is the size that people care for.
    const geom::Vec2 way = m_pointer->at - *m_anchor;
    const double width = roundedTo(std::abs(way.x), perMm);
    const double height = roundedTo(std::abs(way.y), perMm);
    const double radius = roundedTo(geom::length(way), perMm);
    switch (m_tool->shape) {
    case Shape::Rectangle: {
        const double w = number(2, width);
        const double h = number(3, height);
        number(0, way.x < 0.0 ? m_anchor->x - w : m_anchor->x);
        number(1, way.y < 0.0 ? m_anchor->y - h : m_anchor->y);
        break;
    }
    case Shape::Circle:
        number(2, 2.0 * radius);
        break;
    case Shape::Ellipse:
        number(2, 2.0 * width);
        number(3, 2.0 * height);
        break;
    case Shape::Polygon:
    case Shape::Star:
        number(2, radius);
        break;
    case Shape::Text:
    case Shape::CurveText:
    case Shape::Arc:
    case Shape::Line:
    case Shape::Curve:
        break;
    }
}

void Drawing::followArc() {
    // The bend too, or a part of a pixel beside the end would say where it goes.
    const geom::Vec2 to = placeOf(*m_pointer);
    if (!m_isEndSet) {
        number(kEndX, to.x);
        number(kEndY, to.y);
        return;
    }
    const geom::Vec2 end{m_numbers[kEndX], m_numbers[kEndY]};
    const geom::Vec2 first = to - place();
    const geom::Vec2 second = end - to;
    // The way over the mouse turns by half of what the arc through it turns.
    const double half = std::atan2(geom::cross(first, second), geom::dot(first, second));
    const double chord = geom::distance(place(), end);
    const double radius = 0.5 * chord / std::abs(std::sin(half));
    // On the line through both ends, or so near that there is no arc. One with a typed radius does
    // not jump to another side for that.
    if (!(radius <= kLargestArc)) {
        if (m_held[kArcRadius] != Held::Typed)
            m_bend.reset();
        return;
    }
    m_bend = Bend{half > 0.0, std::abs(half) > 0.5 * std::numbers::pi};
    roundRadius(std::max(radius, 0.5 * chord));
}

// Near half a circle, a little more radius is a lot less bend. So it is rounded only as far as the
// arc stays under the mouse.
void Drawing::roundRadius(double radius) {
    constexpr double kFinest = 1e4;
    const double perMm = m_pointer->perMm;
    const double least =
        0.5 * geom::distance(place(), geom::Vec2{m_numbers[kEndX], m_numbers[kEndY]});
    for (double finer = 1.0; perMm > 0.0 && finer <= kFinest; finer *= 10.0) {
        // Half a circle must not become less than one.
        number(kArcRadius, std::max(roundedTo(radius, finer * perMm), least));
        const auto made = arc();
        if (!made ||
            std::abs(geom::distance(made->centre, m_pointer->at) - made->radius) * perMm <= 1.0)
            return;
    }
    number(kArcRadius, radius);
}

void Drawing::followPoint() {
    const bool isByLength = m_held[kLength] != Held::No || m_held[kAngle] != Held::No;
    const geom::Vec2 to = m_pointer ? m_pointer->at : place();
    const double perMm = m_pointer ? m_pointer->perMm : 0.0;
    const auto turnOf = [](geom::Vec2 way) {
        return std::atan2(way.y, way.x) * 180.0 / std::numbers::pi;
    };
    if (m_nodes.empty()) {
        number(0, roundedTo(to.x, perMm));
        number(1, roundedTo(to.y, perMm));
        return;
    }
    const geom::Vec2 from = m_nodes.back().at;
    if (isByLength) {
        // Without the mouse the one that is not typed stays as it is shown.
        if (m_pointer) {
            number(kLength, roundedTo(geom::distance(from, to), perMm));
            number(kAngle, turnOf(to - from));
        }
        const geom::Vec2 end =
            from + m_numbers[kLength] * geom::directionDegrees(m_numbers[kAngle]);
        m_numbers[0] = end.x;
        m_numbers[1] = end.y;
        return;
    }
    number(0, roundedTo(to.x, perMm));
    number(1, roundedTo(to.y, perMm));
    m_numbers[kLength] = geom::distance(from, place());
    m_numbers[kAngle] = turnOf(place() - from);
}

bool Drawing::press(const Pointer& pointer) {
    m_pointer = pointer;
    m_canBend = false;
    if (m_tool->hasPoints()) {
        if (m_nodes.empty())
            m_before = m_numbers;
        followPoint();
        return add(place());
    }
    if (m_tool->shape == Shape::Arc)
        return pressArc();
    if (m_tool->isText()) {
        follow();
        return true;
    }
    if (isBegun()) {
        follow();
        return true;
    }
    begin(pointer);
    follow();
    const auto sizes = std::span(m_held).subspan(2, m_tool->sizes);
    return std::ranges::all_of(sizes, [](Held held) { return held == Held::Typed; });
}

bool Drawing::pressArc() {
    if (!isBegun()) {
        begin(*m_pointer);
        m_isEndSet = m_held[kEndX] == Held::Typed && m_held[kEndY] == Held::Typed;
        follow();
        return false;
    }
    follow();
    if (m_isEndSet)
        return true;
    m_isEndSet = !has(Held::Wrong) && !isSame(place(), {m_numbers[kEndX], m_numbers[kEndY]});
    if (m_isEndSet)
        m_placedEnd = placeOf(*m_pointer);
    return false;
}

bool Drawing::addPoint() {
    if (!m_tool->hasPoints() || has(Held::Wrong))
        return false;
    if (m_nodes.empty())
        m_before = m_numbers;
    // From here on the mouse is somewhere else than what the numbers say.
    m_pointer.reset();
    if (!m_nodes.empty())
        followPoint();
    return add(place());
}

bool Drawing::add(geom::Vec2 point) {
    if (has(Held::Wrong))
        return false;
    if (!m_nodes.empty() && isSame(point, m_nodes.front().at)) {
        // Back to the start of a single line is no way to go on.
        m_isClosed = canClose();
        m_isClosed = m_isClosed && call();
        return m_isClosed;
    }
    m_canBend = true;
    if (!m_nodes.empty() && isSame(point, m_nodes.back().at))
        return false;
    m_nodes.push_back({point, {}});
    release();
    return false;
}

bool Drawing::canClose() const {
    if (m_nodes.size() > 2)
        return true;
    return m_nodes.size() == 2 && (isBent(m_nodes[0].handle) || isBent(m_nodes[1].handle));
}

void Drawing::pull(const Pointer& pointer) {
    if (m_tool->shape != Shape::Curve || m_nodes.empty() || !m_canBend)
        return;
    const geom::Vec2 way = pointer.at - m_nodes.back().at;
    m_nodes.back().handle = {roundedTo(way.x, pointer.perMm), roundedTo(way.y, pointer.perMm)};
}

bool Drawing::takeBackPoint() {
    if (!isBegun())
        return false;
    if (m_isEndSet) {
        m_isEndSet = false;
        m_placedEnd.reset();
        m_bend.reset();
        for (const std::size_t field : {kEndX, kEndY, kArcRadius}) {
            m_held[field] = Held::No;
            m_cameTyped[field] = false;
        }
        follow();
        return true;
    }
    if (m_anchor || m_nodes.size() == 1)
        return giveUp();
    m_nodes.pop_back();
    follow();
    return true;
}

bool Drawing::giveUp() {
    if (!isBegun() && !isAnyTyped())
        return false;
    if (isBegun())
        m_numbers = m_before;
    release();
    m_anchor.reset();
    m_isEndSet = false;
    m_placedEnd.reset();
    m_bend.reset();
    m_nodes.clear();
    if (followsPointer())
        follow();
    return true;
}

// ---- A text

void Drawing::write(const Lettering& lettering) {
    m_lettering = lettering;
    if (!hasText())
        m_letters.reset();
}

bool Drawing::hasText() const {
    return m_tool->isText() && !m_lettering.text.trimmed().isEmpty();
}

bool Drawing::hasWork() const {
    return hasText() || m_isEndSet || m_nodes.size() > 1;
}

geom::Vec2 Drawing::place() const {
    return isAlong() ? geom::Vec2{} : geom::Vec2{m_numbers[0], m_numbers[1]};
}

doc::TextShape Drawing::textShape() const {
    doc::TextShape shape{.text = m_lettering.text,
                         .family = m_lettering.family,
                         .style = m_lettering.style,
                         .weight = m_lettering.weight,
                         .italic = m_lettering.isItalic,
                         .em = m_numbers[isAlong() ? kCurveTextSize : kTextSize],
                         .align = m_lettering.align,
                         .letterSpacing =
                             m_numbers[isAlong() ? kCurveLetterSpacing : kLetterSpacing] / 100.0};
    if (!isAlong())
        shape.lineSpacing = m_numbers[kLineSpacing] / 100.0;
    return shape;
}

Wording Drawing::wording() const {
    Wording all(textShape());
    if (isAlong() && m_line)
        all.along = AlongLine{**m_line, m_numbers[kOffset], m_lettering.side, m_numbers[kDistance]};
    return all;
}

bool Drawing::hasLettersOfLine() const {
    if (!isAlong())
        return true;
    return m_line && m_letters && m_letters->of.along && m_letters->of.along->line == **m_line;
}

std::optional<Wording> Drawing::lettersWanted() const {
    if (!hasText() || has(Held::Wrong) ||
        doc::charactersIn(m_lettering.text) > doc::kMostTextCharacters)
        return std::nullopt;
    // The host refuses a line of more segments, and one in a group.
    if (isAlong() && (!m_line || isLineInGroup() || m_lettering.text.contains(u'\n') ||
                      (**m_line).segments().size() > doc::kMostCurveSegments))
        return std::nullopt;
    Wording wanted = wording();
    if (m_letters && m_letters->of == wanted)
        return std::nullopt;
    return wanted;
}

void Drawing::setLine(std::optional<SheetIndex::Outline> line) {
    m_line = std::move(line);
}

void Drawing::setGroup(std::optional<doc::Id> group) {
    m_group = std::move(group);
}

void Drawing::setLetters(std::shared_ptr<const Letters> letters) {
    if (hasText())
        m_letters = std::move(letters);
}

std::optional<PlacedLetters> Drawing::letters() const {
    if (!hasText() || has(Held::Wrong) || !m_letters || m_letters->contours.empty() ||
        !hasLettersOfLine() || isLineInGroup())
        return std::nullopt;
    return PlacedLetters{m_letters, place()};
}

std::optional<DrawCall> Drawing::textCall() const {
    if (!hasText() || !why().isEmpty() || (isAlong() && !m_line))
        return std::nullopt;
    const doc::TextShape all = textShape();
    DrawCall call{.command = text(isAlong() ? "draw.curvetext" : "draw.text"),
                  .args = {{text("text"), all.text},
                           {text("family"), all.family},
                           {text("style"), all.style},
                           {text("weight"), all.weight},
                           {text("italic"), all.italic},
                           {text("em"), all.em},
                           {text("align"), doc::alignName(all.align)},
                           {text("letter_spacing"), all.letterSpacing}},
                  .letters = letters()};
    if (isAlong()) {
        call.args.insert(text("along"), m_line->drawable->id);
        call.args.insert(text("contour"), static_cast<qint64>(m_line->contour));
        call.args.insert(text("offset"), m_numbers[kOffset]);
        call.args.insert(text("side"), doc::sideName(m_lettering.side));
        call.args.insert(text("distance"), m_numbers[kDistance]);
    } else {
        call.args.insert(text("line_spacing"), all.lineSpacing);
        call.args.insert(text("at"), point(place()));
    }
    return call;
}

// ---- Points

std::optional<geom::Vec2> Drawing::firstPoint() const {
    return m_nodes.empty() ? std::nullopt : std::optional(m_nodes.front().at);
}

std::optional<geom::Vec2> Drawing::closesAt() const {
    return canClose() ? std::optional(m_nodes.front().at) : std::nullopt;
}

bool Drawing::hasTypedPoint() const {
    return m_tool->hasPoints() && has(Held::Typed);
}

// ---- What comes of it

std::optional<geom::Contour> Drawing::path(std::vector<Node> nodes) const {
    if (nodes.size() < 2)
        return std::nullopt;
    if (m_isClosed)
        nodes.push_back(nodes.front());
    geom::ContourBuilder builder(nodes.front().at);
    for (std::size_t i = 1; i < nodes.size(); ++i) {
        const Node& from = nodes[i - 1];
        const Node& to = nodes[i];
        if (m_tool->shape == Shape::Line)
            builder.lineTo(to.at);
        else if (!isBent(from.handle) && !isBent(to.handle))
            // Straight, and at an even speed.
            builder.cubicTo(from.at + (to.at - from.at) / 3.0, to.at - (to.at - from.at) / 3.0,
                            to.at);
        else
            builder.cubicTo(from.at + from.handle, to.at - to.handle, to.at);
    }
    return m_isClosed ? builder.close() : builder.open();
}

bool Drawing::hasArcEnd() const {
    return isBegun() || m_bendBefore || m_held[kEndX] == Held::Typed ||
           m_held[kEndY] == Held::Typed;
}

std::optional<Drawing::Bend> Drawing::bend() const {
    if (m_bend)
        return m_bend;
    if (m_held[kArcRadius] == Held::Typed)
        return Bend{};
    return isBegun() ? std::nullopt : m_bendBefore;
}

std::optional<Drawing::Arc> Drawing::arc() const {
    const auto bent = bend();
    if (!hasArcEnd() || !bent)
        return std::nullopt;
    const geom::Vec2 way = geom::Vec2{m_numbers[kEndX], m_numbers[kEndY]} - place();
    const double half = 0.5 * geom::length(way);
    // Half a circle that was typed with fewer digits than it has is still one.
    const double radius = std::max(m_numbers[kArcRadius], half);
    if (2.0 * half <= geom::tol::kSamePoint ||
        radius > m_numbers[kArcRadius] + geom::tol::kSamePoint)
        return std::nullopt;
    const double side = bent->isLeft ? 1.0 : -1.0;
    // From the middle between the ends to the centre, which is on the other side of the long way.
    const double off = (bent->isLong ? -1.0 : 1.0) * std::sqrt((radius - half) * (radius + half));
    const geom::Vec2 fromCentre =
        -0.5 * way - (side * off / (2.0 * half)) * geom::perpendicular(way);
    constexpr double kDegrees = 180.0 / std::numbers::pi;
    return Arc{place() - fromCentre, radius, std::atan2(fromCentre.y, fromCentre.x) * kDegrees,
               side * 2.0 * std::atan2(half, off) * kDegrees};
}

std::optional<geom::Contour> Drawing::arcOutline() const {
    if (const auto made = arc())
        return geom::arcPath(made->centre, made->radius, made->start, made->sweep);
    const geom::Vec2 end{m_numbers[kEndX], m_numbers[kEndY]};
    if (!hasArcEnd() || isSame(place(), end))
        return std::nullopt;
    // Where it goes, until it bends.
    return geom::ContourBuilder(place()).lineTo(end).open();
}

std::optional<geom::Contour> Drawing::shape() const {
    const std::vector<double>& n = m_numbers;
    const auto whole = [&](std::size_t i) { return static_cast<int>(n[i]); };
    switch (m_tool->shape) {
    case Shape::Rectangle:
        // One that is still too small for its corners is shown as it can be, and why() tells.
        return geom::rectangleOutline(place(), n[2], n[3],
                                      std::min(n[4], 0.5 * std::min(n[2], n[3])));
    case Shape::Circle:
        return geom::ellipseOutline(place(), 0.5 * n[2], 0.5 * n[2]);
    case Shape::Arc:
        return arcOutline();
    case Shape::Ellipse:
        return geom::ellipseOutline(place(), 0.5 * n[2], 0.5 * n[3]);
    case Shape::Polygon:
        return geom::polygonOutline(place(), n[2], whole(3), n[4]);
    case Shape::Star:
        return geom::starOutline(place(), n[2], n[2] * n[3] / 100.0, whole(4), n[5]);
    case Shape::Text:
    case Shape::CurveText:
    case Shape::Line:
    case Shape::Curve:
        break;
    }
    return std::nullopt;
}

std::optional<geom::Contour> Drawing::outline() const {
    const bool isAnyTyped = has(Held::Typed);
    if ((!isBegun() && !isAnyTyped) || has(Held::Wrong))
        return std::nullopt;
    if (!m_tool->hasPoints())
        return shape();
    std::vector<Node> nodes = m_nodes;
    if (!m_isClosed && !nodes.empty() && (m_pointer || isAnyTyped) &&
        !isSame(nodes.back().at, place()))
        nodes.push_back({place(), {}});
    return path(std::move(nodes));
}

std::optional<std::pair<geom::Vec2, geom::Vec2>> Drawing::handle() const {
    if (m_nodes.empty() || !isBent(m_nodes.back().handle))
        return std::nullopt;
    const Node& last = m_nodes.back();
    return std::pair(last.at - last.handle, last.at + last.handle);
}

QString Drawing::sizeText() const {
    const std::vector<double>& n = m_numbers;
    switch (m_tool->shape) {
    case Shape::Rectangle:
    case Shape::Ellipse:
        return Say::tr("%1 \u00d7 %2 mm").arg(lengthText(n[2]), lengthText(n[3]));
    case Shape::Circle:
        return Say::tr("\u2300 %1 mm").arg(lengthText(n[2]));
    case Shape::Arc:
        return arc() ? Say::tr("R %1 mm").arg(lengthText(n[kArcRadius]))
                     : Say::tr("%1 mm").arg(
                           lengthText(geom::distance(place(), {n[kEndX], n[kEndY]})));
    case Shape::Polygon:
    case Shape::Star:
        return Say::tr("R %1 mm").arg(lengthText(n[2]));
    case Shape::Text:
        // Not beside a pointer that is not there.
        return m_pointer && letters() ? Say::tr("%1 \u00d7 %2 mm")
                                            .arg(lengthText(m_letters->bounds.width()),
                                                 lengthText(m_letters->bounds.height()))
                                      : QString();
    case Shape::CurveText:
        return {}; // the box around it says nothing about how long it is
    case Shape::Line:
    case Shape::Curve:
        break;
    }
    return m_nodes.empty()
               ? QString()
               : Say::tr("%1 mm, %2\u00b0").arg(lengthText(n[kLength]), lengthText(n[kAngle]));
}

QString Drawing::why() const {
    for (std::size_t i = 0; i < m_held.size(); ++i)
        if (m_held[i] == Held::Wrong)
            return toolText(m_tool->fields[i].label) + u' ' + whatItNeeds(m_tool->fields[i]);
    if (m_tool->shape == Shape::Rectangle &&
        m_numbers[4] > 0.5 * std::min(m_numbers[2], m_numbers[3]) + geom::tol::kSamePoint)
        return Say::tr("The corner radius can be at most half of the shorter side.");
    // Also one that was given up and still stands there, once something else is typed.
    if (m_tool->shape == Shape::Arc && has(Held::Typed) && bend() &&
        m_numbers[kArcRadius] > kLargestArc)
        return Say::tr("The radius can be at most %1 mm.").arg(lengthText(kLargestArc));
    if (m_tool->shape == Shape::Arc && has(Held::Typed) && bend() && hasArcEnd() &&
        !isSame(place(), {m_numbers[kEndX], m_numbers[kEndY]}) && !arc())
        return Say::tr("The radius has to be at least half of the distance between the ends.");
    if (!hasText())
        return {};
    if (doc::charactersIn(m_lettering.text) > doc::kMostTextCharacters)
        return Say::tr("The text can have at most %1 characters. Draw it in parts.")
            .arg(doc::kMostTextCharacters);
    if (isAlong() && m_lettering.text.contains(u'\n'))
        return Say::tr("A text along a line cannot have a line break.");
    if (isAlong() && !m_line)
        return {};
    if (isAlong() && isLineInGroup())
        return Say::tr("This line is in a group. Ungroup it to write along the line.");
    if (isAlong() && (**m_line).segments().size() > doc::kMostCurveSegments)
        return Say::tr("This line has more than %1 segments. Choose a simpler one.")
            .arg(doc::kMostCurveSegments);
    if (!m_letters || !hasLettersOfLine() || m_letters->of != wording())
        return {}; // nobody knows yet
    if (m_letters->contours.empty() && m_letters->refused.isEmpty())
        return Say::tr("The text has no visible letter.");
    return m_letters->refused;
}

std::optional<DrawCall> Drawing::call() const {
    if (m_tool->isText())
        return textCall();
    if ((!isBegun() && !has(Held::Typed)) || !why().isEmpty())
        return std::nullopt;
    const std::vector<double>& n = m_numbers;
    if (m_tool->hasPoints()) {
        const auto made = path(m_nodes);
        if (!made)
            return std::nullopt;
        if (m_tool->shape == Shape::Line && m_nodes.size() == 2)
            return DrawCall{
                text("draw.line"),
                {{text("from"), point(m_nodes[0].at)}, {text("to"), point(m_nodes[1].at)}},
                *made};
        // Not in braces: some compilers take a list of one list for a copy of that list.
        QJsonArray points;
        points.append(point(made->start()));
        const bool isCurve = m_tool->shape == Shape::Curve;
        for (const geom::Segment& segment : made->segments()) {
            if (isCurve) {
                points.append(point(segment.control1()));
                points.append(point(segment.control2()));
            }
            points.append(point(segment.end()));
        }
        return DrawCall{isCurve ? text("draw.curve") : text("draw.polyline"),
                        {{text("points"), points}, {text("closed"), m_isClosed}},
                        *made};
    }
    if (m_tool->shape == Shape::Arc) {
        const auto bent = arc();
        const auto made = arcOutline();
        if (!bent || !made)
            return std::nullopt;
        return DrawCall{text("draw.arc"),
                        {{text("centre"), point(bent->centre)},
                         {text("radius"), bent->radius},
                         {text("start"), bent->start},
                         {text("sweep"), bent->sweep}},
                        *made};
    }
    // Too small to be anything, as after a click without a drag.
    for (std::size_t i = 2; i < 2 + m_tool->sizes; ++i)
        if (!fits(n[i], m_tool->fields[i]))
            return std::nullopt;
    const auto made = shape();
    if (!made)
        return std::nullopt;
    const QJsonArray at = point(place());
    switch (m_tool->shape) {
    case Shape::Rectangle:
        return DrawCall{text("draw.rectangle"),
                        {{text("corner"), at},
                         {text("size"), QJsonArray{n[2], n[3]}},
                         // Sides from two places may be a last digit too short for half of them.
                         {text("radius"), std::min(n[4], 0.5 * std::min(n[2], n[3]))}},
                        *made};
    case Shape::Circle:
        return DrawCall{
            text("draw.circle"), {{text("centre"), at}, {text("radius"), 0.5 * n[2]}}, *made};
    case Shape::Ellipse:
        return DrawCall{text("draw.ellipse"),
                        {{text("centre"), at}, {text("radii"), QJsonArray{0.5 * n[2], 0.5 * n[3]}}},
                        *made};
    case Shape::Polygon:
        return DrawCall{text("draw.polygon"),
                        {{text("centre"), at},
                         {text("radius"), n[2]},
                         {text("vertices"), static_cast<int>(n[3])},
                         {text("angle"), n[4]}},
                        *made};
    case Shape::Star:
        return DrawCall{text("draw.star"),
                        {{text("centre"), at},
                         {text("outer"), n[2]},
                         {text("inner"), n[2] * n[3] / 100.0},
                         {text("tips"), static_cast<int>(n[4])},
                         {text("angle"), n[5]}},
                        *made};
    case Shape::Text:
    case Shape::CurveText:
    case Shape::Arc:
    case Shape::Line:
    case Shape::Curve:
        break;
    }
    return std::nullopt;
}

void Drawing::made() {
    if (m_tool->shape == Shape::Arc)
        m_bendBefore = bend();
    m_isClosed = false;
    m_anchor.reset();
    m_isEndSet = false;
    m_placedEnd.reset();
    m_bend.reset();
    m_nodes.clear();
    m_lettering.text.clear(); // or a second click would make it twice
    m_letters.reset();
    release();
}

std::optional<Drawing> Drawing::ifRefused() const {
    if (m_anchor && !m_isEndSet)
        return std::nullopt;
    Drawing again = *this;
    again.m_isClosed = false; // a click on the first point closes it again
    // Its fields are written anew, and what is undone in them leads back to these numbers.
    if (m_anchor)
        again.m_placed = *m_anchor;
    if (m_placedEnd)
        again.m_placedEnd = {m_numbers[kEndX], m_numbers[kEndY]};
    // Not for points: they are said in one of two ways, and an undone number of one way must not
    // come back beside those of the other.
    if (!m_tool->hasPoints())
        for (std::size_t i = 0; i < m_held.size(); ++i)
            again.m_cameTyped[i] = m_held[i] == Held::Typed;
    return again;
}

} // namespace hobel::shell
