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
// "out_of_range" for a size that is not a positive finite number or a line that is too long to be
// set at once, and "outline_failed" if the font has pictures instead of outlines or the contours
// cannot be united.
doc::Result<Outline> outline(const QString& text, const Style& style);

// Some fonts have other letters for some languages, and by itself the system takes those of the
// language it is set to. The same text has to give the same contours everywhere, so every program
// that draws texts calls this once, right after its QGuiApplication and before there is another
// thread. If that one can load the theme of a desktop, it is too late by then: see
// src/shell/main.cpp.
void forgetLanguage();

struct FontName {
    QString family;
    // Empty for the one with the weight and the slant asked for.
    QString style;
};
// The font that is taken for this name, as the system lists it, or empty names if there is none.
// A font is found by all of its names, which can be in several languages. Capital letters in the
// family do not matter, and a maker may be left out: which one it is then depends on the style, or
// on the weight and the slant if that is empty.
FontName installedFont(const FontName& wanted, int weight, bool isItalic);

// Letters that lie on top of each other can take minutes, and nobody may want them any more before
// they are done. So this is asked again and again, and once it returns false the text is refused
// with "cancelled".
using GoesOn = std::function<bool()>;
inline bool toTheEnd() {
    return true;
}

// A doc::TextOutliner: the outline of a text object before x, y and the matrix.
// docs/hbl-format.md, "Text", says where every letter stands. A style name wins over
// weight and italic, which choose only if there is none. Refuses with "limit" letters that cross
// each other so often that they would take too much memory.
doc::Result<std::vector<geom::Contour>> outlineOf(const doc::TextShape& shape,
                                                  const GoesOn& goesOn = toTheEnd);

// A doc::CurveTextOutliner: the same for one line of text along a curve, before the matrix. The
// section "Text along a curve" of that file says where every letter stands. Refuses with
// "text_too_long" what does not fit on the curve, with `width` and `length` in mm as data and, on
// an open curve, how far the text reaches beyond its ends as `before` and `after`.
doc::Result<std::vector<geom::Contour>> outlineAlong(const doc::CurveTextShape& shape,
                                                     const GoesOn& goesOn = toTheEnd);

} // namespace hobel::text
