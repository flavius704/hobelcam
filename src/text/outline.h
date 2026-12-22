// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/result.h"
#include "geom/contour.h"

#include <QString>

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

// Needs a QGuiApplication. Refuses rather than replaces anything: "font_not_found"
// if the family or style is not installed, "letters_missing" if the font lacks a
// letter, "out_of_range" for a size that is not a positive finite number, and
// "outline_failed" if the contours cannot be united.
doc::Result<Outline> outline(const QString& text, const Style& style);

} // namespace hobel::text
