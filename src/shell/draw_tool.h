// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/bounds.h"
#include "geom/contour.h"
#include "geom/vec2.h"
#include "shell/path_tools.h"
#include "shell/sheet_index.h"

#include <QJsonObject>
#include <QString>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace hobel::shell {

// What draws a new object. All that the window knows about it is here and in Drawing.
struct DrawTool {
    enum class Shape {
        Rectangle,
        Circle,
        Arc,
        Ellipse,
        Polygon,
        Star,
        Text,
        CurveText,
        Line,
        Curve
    };
    Shape shape;
    const char* title; // these two not translated yet
    const char* hint;  // how the mouse does it
    const char* name;  // in the settings
    // The first two are the place, except along a line. After them come those that the mouse
    // gives too.
    std::span<const PathField> fields;
    std::size_t sizes;

    // Point after point, until someone says that it is enough.
    bool hasPoints() const { return shape == Shape::Line || shape == Shape::Curve; }
    bool isText() const { return shape == Shape::Text || shape == Shape::CurveText; }
};

// Those that have a button.
std::span<const DrawTool> drawTools();
// The other way to place a text: on an outline that is there already. Whoever has the text tool
// can change to it and back.
const DrawTool& textTool(bool isAlong);

// The numbers of the last time, or the usual ones.
std::vector<double> rememberedNumbers(const DrawTool& tool);
void rememberNumbers(const DrawTool& tool, const std::vector<double>& numbers);

// What a text says and how its letters look. The size and the spacing are numbers of the tool.
struct Lettering {
    QString text; // lines separated by LF
    QString family = {};
    QString style = {};
    int weight = 400; // these two are those of the style
    bool isItalic = false;
    doc::TextAlign align = doc::TextAlign::Left;
    doc::CurveSide side = doc::CurveSide::Left; // only along a line

    friend bool operator==(const Lettering&, const Lettering&) = default;
};

// Where a text along a line stands.
struct AlongLine {
    geom::Contour line;
    double offset = 0.0;
    doc::CurveSide side = doc::CurveSide::Left;
    double distance = 0.0;
    friend bool operator==(const AlongLine&, const AlongLine&) = default;
};
// What letters are made of: a text at the origin, or one line of it where it stands. That has no
// use for the distance between lines.
struct Wording : doc::TextShape {
    std::optional<AlongLine> along;
    Wording() = default;
    // Every text at the origin is one of these.
    Wording(doc::TextShape words) : doc::TextShape(std::move(words)) {}
    friend bool operator==(const Wording&, const Wording&) = default;
};

// The outlines of a text, or why there are none.
struct Letters {
    Wording of;
    std::vector<geom::Contour> contours;
    geom::Bounds bounds;
    QString refused;
};
struct PlacedLetters {
    std::shared_ptr<const Letters> letters;
    geom::Vec2 at;
};

// A command, without the layer to draw on.
struct DrawCall {
    QString command;
    QJsonObject args;
    // What it will look like: one of these, or nothing if the letters are not made yet.
    std::optional<geom::Contour> outline = {};
    std::optional<PlacedLetters> letters = {};
};

// One new object on its way. The mouse and typed numbers make it together: a typed number holds
// until the object is made, and the mouse gives the others.
class Drawing {
public:
    Drawing(const DrawTool& tool, std::vector<double> numbers);

    const DrawTool& tool() const { return *m_tool; }
    const std::vector<double>& numbers() const { return m_numbers; }
    // The number is as the person typed it, and must stay so.
    bool isTyped(std::size_t field) const { return m_held[field] != Held::No; }
    bool isWrong(std::size_t field) const { return m_held[field] == Held::Wrong; }
    bool isAnyTyped() const { return has(Held::Typed) || has(Held::Wrong); }
    // Length and angle mean nothing before there is a point to go on from.
    bool isOfUse(std::size_t field) const;
    // Where a digit goes that is typed without choosing a field: how large, or else where.
    std::size_t nextNumber() const;
    // Nothing if what was typed is not what the field needs.
    void type(std::size_t field, std::optional<double> number);
    // What was typed for another one of the same tool.
    void typeAsIn(const Drawing& other);
    // What was typed was taken back, down to this number that it showed before. The mouse has it,
    // unless it came back typed from a refusal: then it is typed again.
    void takeBack(std::size_t field, double shown);

    struct Pointer {
        geom::Vec2 at;
        // Steps in a mm to round to, or 0 for a place that is meant exactly.
        double perMm = 0.0;
        std::optional<SheetIndex::Outline> line = {}; // under it, for a text along one
    };
    // There is a first point, and the rest follows the mouse.
    bool isBegun() const { return m_anchor || !m_nodes.empty(); }
    // A text does so from the start.
    bool followsPointer() const { return isBegun() || m_tool->isText(); }
    void moveTo(const Pointer& pointer);
    // A text goes back to where it was before the mouse came. Anything else waits for it.
    void pointerLeft();
    // These two say whether the object is complete now.
    bool press(const Pointer& pointer);
    bool addPoint(); // the one that the numbers say
    bool hasPointer() const { return m_pointer.has_value(); }
    // Bends the curve at the point that was pressed, if it is the last one now.
    void pull(const Pointer& pointer);
    // Or the end of an arc. False if there is none.
    bool takeBackPoint();
    // Nothing is begun and nothing typed any more. False if that was so already.
    bool giveUp();

    // Only for a text. It stays what it is until it is made, whatever is given up.
    void write(const Lettering& lettering);
    const Lettering& lettering() const { return m_lettering; }
    bool hasText() const; // not only spaces
    // Someone would miss it: more than a first point, or a text that stands nowhere yet.
    bool hasWork() const;
    // What somebody has to make the letters of, as that takes long. Until then the last ones show.
    std::optional<Wording> lettersWanted() const;
    void setLetters(std::shared_ptr<const Letters> letters);
    std::optional<PlacedLetters> letters() const;
    // The outline that it goes along: the last one that the pointer was over.
    const std::optional<SheetIndex::Outline>& line() const { return m_line; }
    // What has become of it in the sheet of now.
    void setLine(std::optional<SheetIndex::Outline> line);
    // The object that is known to be a group. No text goes along a line in it.
    void setGroup(std::optional<doc::Id> group);
    const std::optional<doc::Id>& group() const { return m_group; }

    // Both ends of an arc are there. Its bend takes a press of its own.
    bool isEndSet() const { return m_isEndSet; }
    std::size_t pointCount() const { return m_nodes.size(); }
    std::optional<geom::Vec2> firstPoint() const; // of several
    // The same, if a click there would close it.
    std::optional<geom::Vec2> closesAt() const;
    // Whether something typed waits to become a point.
    bool hasTypedPoint() const;

    // What there would be if it ended here. Nothing if that is nothing, or if nobody has begun or
    // typed anything: a size from the last time alone is not meant to become an object.
    std::optional<geom::Contour> outline() const;
    // The line from the last point of a curve along which it is bent there.
    std::optional<std::pair<geom::Vec2, geom::Vec2>> handle() const;
    QString sizeText() const;

    // Nothing if it is not complete or not possible, or if outline() shows nothing. Why is empty if
    // there is only something missing yet.
    std::optional<DrawCall> call() const;
    QString why() const;
    // It is made. The numbers stay for the next one, but no longer hold.
    void made();
    // Before made(): where to go on if that is refused, so that no point and no typed number is
    // lost. Nothing if it is easily done again: a shape that was dragged.
    std::optional<Drawing> ifRefused() const;

private:
    enum class Held { No, Typed, Wrong };
    // The curve comes in against the handle and leaves along it.
    struct Node {
        geom::Vec2 at;
        geom::Vec2 handle;
    };

    void begin(const Pointer& pointer);
    void follow();
    void followPoint();
    void followArc();
    bool pressArc();
    // The four arcs of a radius between two points.
    struct Bend {
        bool isLeft = true; // counter-clockwise from the start
        bool isLong = false;
    };
    struct Arc {
        geom::Vec2 centre;
        double radius, start, sweep; // degrees
    };
    void roundRadius(double radius);
    bool hasArcEnd() const; // which may still follow the mouse
    std::optional<Bend> bend() const;
    // Nothing if there is no bend yet, or no such arc.
    std::optional<Arc> arc() const;
    std::optional<geom::Contour> arcOutline() const;
    double number(std::size_t field, double fromMouse); // the typed one if there is one
    geom::Vec2 place() const;                           // the origin for a text along a line
    bool add(geom::Vec2 point);
    bool canClose() const;
    bool has(Held held) const;
    void release();                   // what was typed
    bool isAlong() const { return m_tool->shape == DrawTool::Shape::CurveText; }
    bool isLineInGroup() const { return m_line && m_line->drawable->id == m_group; }
    doc::TextShape textShape() const; // at the origin
    Wording wording() const;          // with the line, which may be long
    bool hasLettersOfLine() const;    // and not of the line that the pointer was over before
    std::optional<DrawCall> textCall() const;
    std::optional<geom::Contour> path(std::vector<Node> nodes) const;
    std::optional<geom::Contour> shape() const;

    const DrawTool* m_tool;
    std::vector<double> m_numbers;
    std::vector<Held> m_held;
    std::vector<bool> m_cameTyped; // fields that ifRefused() gave back with a typed number
    std::vector<double> m_before;  // numbers, when it was begun
    std::optional<geom::Vec2> m_anchor;
    geom::Vec2 m_placed; // where the mouse began it, also if other numbers were typed
    std::optional<Pointer> m_pointer;
    std::vector<Node> m_nodes;
    bool m_isEndSet = false;               // of an arc
    std::optional<geom::Vec2> m_placedEnd; // where a click set it, also if other numbers were typed
    std::optional<Bend> m_bend;            // as the mouse says
    std::optional<Bend> m_bendBefore; // of the last arc, which may be made again somewhere else
    Lettering m_lettering;
    std::optional<SheetIndex::Outline> m_line;
    std::optional<doc::Id> m_group;
    std::shared_ptr<const Letters> m_letters; // may be those of what it was before
    bool m_isClosed = false;
    bool m_canBend = false; // the last press was on the last point
};

} // namespace hobel::shell
