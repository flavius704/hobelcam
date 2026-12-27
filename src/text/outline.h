// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "doc/result.h"
#include "geom/contour.h"

#include <QString>

#include <functional>
#include <vector>

namespace hobel::text {

struct Style {
    QString family;
    // Height of the em square in mm.
    double size = 10.0;
    bool bold = false;
    bool italic = false;
};

// Text as contours that neither overlap nor cross each other, each with the inside
// on its left, so even-odd fill and fill by winding number give the same letters.
// The first baseline lies on the x axis and starts at the origin. Y points up, and
// every next line lies one line spacing of the font lower.
struct Outline {
    std::vector<geom::Contour> contours;
    // Advance of the longest line.
    double width = 0.0;
};

// Needs a QGuiApplication, on any thread. Refuses rather than replaces anything:
// "font_not_found" if the family or style is not installed, "letters_missing" if the
// font lacks a letter, "invalid_format" for a control character other than LF,
// "out_of_range" for a size that is not a positive finite number, and "outline_failed" if
// the font has pictures instead of outlines or the contours cannot be united.
doc::Result<Outline> outline(const QString& text, const Style& style);

// The family that is taken for this name as the system lists it, or nothing if there is none.
// Capital letters do not matter, and a maker may be left out: which one it is then depends on
// the style, or on the weight and the slant if that is empty.
QString installedFamily(const QString& wanted, const QString& style, int weight, bool isItalic);

// A doc::TextOutliner: the outline of a text object before x, y and the matrix.
// docs/hbl-format.md, "Text", says where every letter stands. A style name wins over
// weight and italic, which choose only if there is none.
doc::Result<std::vector<geom::Contour>> outlineOf(const doc::TextShape& shape);

// The same, for letters that nobody may want any more before they are done: those that lie on top
// of each other can take minutes. `goesOn` is asked again and again, and once it returns false the
// text is refused with "cancelled".
doc::Result<std::vector<geom::Contour>> outlineWhile(const std::function<bool()>& goesOn,
                                                     const doc::TextShape& shape);

} // namespace hobel::text
