// SPDX-License-Identifier: EUPL-1.2
#pragma once

// Selectors name objects without a mouse. One is terms with spaces between them:
//
//   v12                    the object with this id
//   all, selected          every object, those selected in the window
//   open, closed           with an open contour, with closed ones only
//   sheet=S, layer=L       on the one with this id, or on any with this name
//   kind=K                 path, group, rectangle, ellipse, circle, polygon, star, text,
//                          curvetext, unknown
//   width<N height<N size<N   by the bounds in mm, size is the larger one; also <= > >=
//   inside=X0,Y0,X1,Y1     with bounds inside this box
//
// A value with spaces is quoted, as in layer="Holes 2", with \" and \\ inside.
//
// Ids and `selected` give the objects to start with, every object if there are none. Terms
// of sheet=, layer= or kind= each mean any of those named, all else has to hold together.
// Only top-level objects are meant, in document order, each once.

#include "doc/document.h"
#include "doc/result.h"
#include "geom/bounds.h"

#include <QString>

#include <optional>
#include <vector>

namespace hobel::doc {

// Unknown: a live shape of a kind that a newer version made.
enum class ObjectKind {
    Path,
    Group,
    Rectangle,
    Ellipse,
    Circle,
    Polygon,
    Star,
    Text,
    CurveText,
    Unknown
};

// A sheet or layer as a selector names it. A bare well-formed id of the right kind
// is an id; anything else, quoted ids included, is an exact name. So an id always
// names the one item, even when another is named like it.
struct SheetOrLayer {
    QString text;
    bool isId = false;
    friend bool operator==(const SheetOrLayer&, const SheetOrLayer&) = default;
};

// What a selector says, after parsing. Each list is kept in the order written,
// without repeats.
struct Selector {
    std::vector<Id> ids;
    bool selected = false;
    std::vector<SheetOrLayer> sheets; // any of them
    std::vector<SheetOrLayer> layers; // any of them
    std::vector<ObjectKind> kinds; // any of them
    bool open = false;             // has an open contour
    bool closed = false;           // all its contours are closed

    struct Limit {
        enum class Measure { Width, Height, Size } measure = Measure::Width;
        enum class Compare { Less, AtMost, More, AtLeast } compare = Compare::Less;
        double value = 0.0;
        friend bool operator==(const Limit&, const Limit&) = default;
    };
    std::vector<Limit> limits;       // all of them
    std::vector<geom::Bounds> boxes; // inside all of them

    friend bool operator==(const Selector&, const Selector&) = default;
};

// invalid_format, naming the term, if the text does not follow the grammar.
// `argument` names the selector argument in errors.
Result<Selector> parseSelector(const QString& text, const QString& argument = {});

// Where a selector refers to a batch step instead of naming an id: as an id term, or as
// the bare value of sheet= or layer=. Only a batch step may hold one, which is replaced
// before the selector is parsed.
struct SelectorReference {
    qsizetype at = 0; // in the text, with the $
    qsizetype size = 0;
    std::optional<IdKind> kind; // of sheet= and layer=; none for an id term
};

// All of them, in order. invalid_format, as from parseSelector(), if the text cannot be
// split into terms.
Result<std::vector<SelectorReference>> selectorReferences(const QString& text,
                                                          const QString& argument = {});

// Text that parses back to the same selector; "all" for one that filters nothing.
QString selectorText(const Selector& selector);

// Whether an object is of this kind. Circles are ellipses too.
bool isKind(const Object& object, ObjectKind kind);
// The most specific kind of an object: a circle rather than an ellipse.
ObjectKind objectKind(const Object& object);
// The name the selector uses for a kind, such as "rectangle".
QString kindName(ObjectKind kind);
// Of all its contours, its children's included. Empty for an object without any.
geom::Bounds objectBounds(const Object& object);
// Whether any contour of it, or of its children, is open.
bool hasOpenContour(const Object& object);

// The top-level objects a selector names, in document order. `selection` is the GUI
// selection, or null without a GUI session. Refuses an id or name that is not there
// (not_found) or is in a group (not_top_level), and `selected` without a window (no_gui).
// `argument` names the selector argument in errors.
Result<std::vector<ObjectPlace>> resolve(const Project& project, const Selector& selector,
                                         const std::vector<Id>* selection, const QString& argument);

} // namespace hobel::doc
