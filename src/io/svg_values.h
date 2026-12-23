// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/transform.h"

#include <QStringView>

#include <optional>

// The values in the attributes and styles of SVG files.
namespace hobel::io {

// Goes through a text of numbers, as in path data: "M10-5.5.5" is M, 10, -5.5 and .5.
class SvgScanner {
public:
    explicit SvgScanner(QStringView text) : m_text(text) {}

    bool atEnd() const { return m_at >= m_text.size(); }
    QChar peek() const { return atEnd() ? QChar() : m_text[m_at]; }
    void skip() { ++m_at; }
    void skipSpace();
    void skipSpaceAndComma(); // at most one comma
    bool take(QChar wanted);  // after space
    // Stays where it is if there is none.
    std::optional<double> number();
    std::optional<bool> flag();
    QStringView letters();

private:
    QStringView m_text;
    qsizetype m_at = 0;
};

struct SvgLength {
    enum class Unit {
        User,     // no unit, or px
        Physical, // the value is in millimetres
        Percent,
    };
    double value = 0;
    Unit unit = Unit::User;

    // In user units.
    double of(double whole) const;
};
// Nothing for text that is not a length, and for units that depend on a font.
std::optional<SvgLength> svgLength(QStringView text);

// A pixel of a file that gives its size in millimetres.
inline constexpr double kSvgPixel = 25.4 / 96;

struct SvgBox {
    double x = 0, y = 0, width = 0, height = 0;
};
std::optional<SvgBox> svgViewBox(QStringView text); // nothing without an area

// What maps `box` to `view`, by the attribute preserveAspectRatio.
geom::Transform svgFit(const SvgBox& box, const SvgBox& view, QStringView preserveAspectRatio);

// The attribute and the CSS property. Empty text and "none" leave everything where it is.
std::optional<geom::Transform> svgTransform(QStringView text);

struct SvgPaint {
    enum class Kind {
        None,
        Colour,
        Current, // the property "color"
        Unknown, // a gradient, or a colour not known here. It is seen
    };
    Kind kind = Kind::None;
    doc::Colour colour;
    friend bool operator==(const SvgPaint&, const SvgPaint&) = default;
};
std::optional<SvgPaint> svgPaint(QStringView text);

} // namespace hobel::io
