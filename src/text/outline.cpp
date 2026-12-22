// SPDX-License-Identifier: EUPL-1.2
#include "text/outline.h"

#include "geom/boolean.h"

#include <QFont>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QPainterPath>
#include <QRawFont>
#include <QTextLayout>

#include <cmath>
#include <limits>

namespace hobel::text {

namespace {

// Fonts give their outlines in units of an em square. Read at a pixel size equal to
// that, without hinting, Qt hands them over unrounded. Smaller sizes round the
// points and the rounding adds up along a line of text.
QFont fontAt(const Style& style, int pixels) {
    QFont font(style.family);
    font.setPixelSize(pixels);
    font.setBold(style.bold);
    font.setItalic(style.italic);
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    font.setKerning(true);
    return font;
}

doc::Error refusal(const char* code, QString message, QString hint, const char* argument) {
    return {QString::fromLatin1(code), std::move(message), std::move(hint),
            QString::fromLatin1(argument)};
}

// Without font merging Qt still shapes every letter with this font. A letter the font
// does not have becomes glyph 0, the box. Spaces and line ends have no outline, and
// may be glyph 0 in some fonts.
QString missingLetters(const QString& text, const QList<QGlyphRun>& runs) {
    QString missing;
    for (const QGlyphRun& run : runs) {
        const auto glyphs = run.glyphIndexes();
        const auto places = run.stringIndexes();
        for (qsizetype i = 0; i < glyphs.size() && i < places.size(); ++i) {
            const qsizetype at = places[i];
            if (glyphs[i] != 0 || at < 0 || at >= text.size() || text[at].isSpace())
                continue;
            QString letter = text.mid(at, text[at].isHighSurrogate() ? 2 : 1);
            if (!missing.contains(letter))
                missing += letter;
        }
    }
    return missing;
}

class Converter {
public:
    Converter(double scale, double baseline) : m_scale(scale), m_baseline(baseline) {}

    // Qt closes every contour of a glyph with a line back to its start, so the
    // builder adds none. Lines of zero length are left to the union, which drops
    // everything shorter than the tolerance.
    // One builder for each contour, from its move to the next: an optional builder
    // reused across contours made GCC 15 at -O3 report its storage as maybe
    // uninitialized (M1-18).
    bool add(const QPainterPath& path) {
        const int count = path.elementCount();
        int i = 0;
        while (i < count) {
            const QPainterPath::Element start = path.elementAt(i);
            if (start.type != QPainterPath::MoveToElement)
                return false;
            geom::ContourBuilder builder(point(start));
            bool any = false;
            for (++i; i < count; ++i) {
                const QPainterPath::Element e = path.elementAt(i);
                if (e.type == QPainterPath::MoveToElement)
                    break;
                if (e.type == QPainterPath::LineToElement) {
                    builder.lineTo(point(e));
                } else if (e.type == QPainterPath::CurveToElement && i + 2 < count) {
                    builder.cubicTo(point(e), point(path.elementAt(i + 1)),
                                    point(path.elementAt(i + 2)));
                    i += 2;
                } else {
                    return false;
                }
                any = true;
            }
            if (any) {
                std::optional<geom::Contour> contour = builder.close();
                if (!contour)
                    return false;
                m_contours.push_back(*std::move(contour));
            }
        }
        return true;
    }

    std::vector<geom::Contour> take() { return std::move(m_contours); }

private:
    geom::Vec2 point(QPointF p) const { return {p.x() * m_scale, (m_baseline - p.y()) * m_scale}; }

    double m_scale;
    double m_baseline;
    std::vector<geom::Contour> m_contours;
};

} // namespace

doc::Result<Outline> outline(const QString& text, const Style& style) {
    if (!(style.size > 0.0) || !std::isfinite(style.size))
        return refusal("out_of_range",
                       QStringLiteral("The text size %1 is not a positive number.")
                           .arg(QString::number(style.size, 'g', 17)),
                       QStringLiteral("Give the height of the em square in mm."), "size");

    const QRawFont probe = QRawFont::fromFont(fontAt(style, 1000));
    const double units = probe.isValid() ? probe.unitsPerEm() : 0.0;
    // Pixel sizes are whole numbers. Fonts use 1000 or 2048 units, or other
    // whole numbers, so nothing is lost.
    if (!(units >= 1.0 && units <= std::numeric_limits<int>::max()))
        return refusal("font_not_found",
                       QStringLiteral("The font \"%1\" cannot be read.").arg(style.family),
                       QStringLiteral("Choose an installed font."), "family");
    const QFont font = fontAt(style, static_cast<int>(std::lround(units)));
    if (!QFontInfo(font).exactMatch())
        return refusal("font_not_found",
                       QStringLiteral("The font \"%1\"%2 is not installed.")
                           .arg(style.family, style.bold && style.italic
                                                  ? QStringLiteral(" bold italic")
                                              : style.bold   ? QStringLiteral(" bold")
                                              : style.italic ? QStringLiteral(" italic")
                                                             : QString()),
                       QStringLiteral("Choose an installed font and style."), "family");

    QString laidOut = text;
    laidOut.replace(QLatin1Char('\n'), QChar::LineSeparator);
    QTextLayout layout(laidOut, font);
    QTextOption option;
    option.setWrapMode(QTextOption::NoWrap);
    layout.setTextOption(option);
    const double spacing = QFontMetricsF(font).lineSpacing();
    double width = 0.0;
    double baseline = 0.0;
    layout.beginLayout();
    for (int number = 0;; ++number) {
        QTextLine line = layout.createLine();
        if (!line.isValid())
            break;
        line.setNumColumns(std::numeric_limits<int>::max());
        line.setPosition({0.0, number * spacing});
        if (number == 0)
            baseline = line.ascent();
        // The pen advance, without the overhang of the last glyph that
        // naturalTextWidth() adds, so that the next run can start at the width.
        width = std::max(width, line.horizontalAdvance());
    }
    layout.endLayout();

    const auto runs =
        layout.glyphRuns(-1, -1,
                         QTextLayout::RetrieveGlyphIndexes | QTextLayout::RetrieveGlyphPositions |
                             QTextLayout::RetrieveStringIndexes);
    if (const QString missing = missingLetters(laidOut, runs); !missing.isEmpty())
        return refusal("letters_missing",
                       QStringLiteral("The font \"%1\" has no %2.").arg(style.family, missing),
                       QStringLiteral("Choose a font that has these letters."), "text");

    const double scale = style.size / units;
    Converter converter(scale, baseline);
    for (const QGlyphRun& run : runs) {
        const QRawFont raw = run.rawFont();
        const auto glyphs = run.glyphIndexes();
        const auto positions = run.positions();
        for (qsizetype i = 0; i < glyphs.size(); ++i)
            if (!converter.add(raw.pathForGlyph(glyphs[i]).translated(positions[i])))
                return refusal("outline_failed",
                               QStringLiteral("A letter of the font \"%1\" has an unusable "
                                              "outline.")
                                   .arg(style.family),
                               QStringLiteral("Choose another font."), "family");
    }

    // Fonts fill by winding number. Contours of one letter, such as an ogonek on its
    // letter, and letters set close together may overlap.
    const std::optional<std::vector<geom::Contour>> united =
        geom::mergeOverlaps({converter.take(), geom::FillRule::NonZero});
    if (!united)
        return refusal(
            "outline_failed",
            QStringLiteral("The letters of the font \"%1\" could not be united.").arg(style.family),
            QStringLiteral("Try another font or size."), "family");
    return Outline{*united, width * scale};
}

} // namespace hobel::text
