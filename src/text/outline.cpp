// SPDX-License-Identifier: EUPL-1.2
#include "text/outline.h"

#include "geom/boolean.h"

#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QPainterPath>
#include <QRawFont>
#include <QTextLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <tuple>

namespace hobel::text {

namespace {

// Which of the installed fonts is meant. A style that is not empty decides alone.
struct Face {
    QString family;
    QString style;
    int weight = 400;
    bool italic = false;
};

struct Font {
    QFont font; // at a pixel size of one em, so that positions are in units of the font
    double units = 0.0;
    bool hasPictures = false;
};

// How the letters are set, as multiples of em.
struct Setting {
    doc::TextAlign align = doc::TextAlign::Left;
    double letterSpacing = 0.0;
    std::optional<double> lineSpacing; // none: what the font asks for
};

// Fonts give their outlines in units of an em square. Read at a pixel size equal to
// that, without hinting, Qt hands them over unrounded. Smaller sizes round the
// points and the rounding adds up along a line of text.
QFont fontAt(const Face& face, int pixels) {
    // As a list, since QFont would split one name at its commas and take any of the parts.
    QFont font(QStringList{face.family});
    font.setPixelSize(pixels);
    if (face.style.isEmpty()) {
        font.setWeight(static_cast<QFont::Weight>(std::clamp(face.weight, 1, 1000)));
        font.setItalic(face.italic);
    } else {
        font.setStyleName(face.style);
    }
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    font.setKerning(true);
    return font;
}

doc::Error refusal(const char* code, QString message, QString hint, const char* argument) {
    return {QString::fromLatin1(code), std::move(message), std::move(hint),
            QString::fromLatin1(argument)};
}

// Where several makers have a family of the same name, Qt adds the maker to it, as in
// "C059 [UKWN]". Without one, any of them is meant.
bool isFamily(const QString& found, const QString& wanted) {
    if (found.compare(wanted, Qt::CaseInsensitive) == 0)
        return true;
    const qsizetype maker = found.endsWith(u']') ? found.lastIndexOf(QStringLiteral(" [")) : -1;
    return maker > 0 && found.first(maker).compare(wanted, Qt::CaseInsensitive) == 0;
}

QString stylesOf(const QString& family) {
    constexpr qsizetype kMostNamed = 24;
    // A family may have dozens of styles. Those named with the fewest words, such as
    // "Regular" and "Bold", are the ones most wanted.
    std::vector<std::tuple<qsizetype, int, QString>> styles;
    for (const QString& style : QFontDatabase::styles(family))
        styles.emplace_back(style.count(u' '), QFontDatabase::weight(family, style), style);
    std::sort(styles.begin(), styles.end());
    QStringList names;
    for (const auto& [spaces, weight, style] : styles)
        names << QStringLiteral("%1 (%2)").arg(style).arg(weight);
    const qsizetype more = names.size() - kMostNamed;
    QString all = names.first(std::min(names.size(), kMostNamed)).join(QStringLiteral(", "));
    if (more > 0)
        all += QStringLiteral(" and %1 more").arg(more);
    return QStringLiteral("Installed styles, with their weights: %1.").arg(all);
}

// Units per em. For a font of pictures QRawFont::unitsPerEm() gives another number, and 0
// once the outline of a letter was asked for, so the font's own table comes first. It holds
// the number in bytes 18 and 19, the high one first.
double unitsOf(const QRawFont& font) {
    const QByteArray head = font.fontTable("head");
    if (head.size() < 20)
        return font.unitsPerEm();
    return 256.0 * static_cast<unsigned char>(head[18]) + static_cast<unsigned char>(head[19]);
}

// Whether the font itself says that it has this family and style. A font can have several names:
// "DejaVu Sans", "Condensed" is "DejaVu Sans Condensed", "Book" as well. The system lists both,
// but tells only one of them of the font it has taken.
bool isNamed(const QRawFont& font, const QString& family, const QString& style) {
    const QByteArray table = font.fontTable("name");
    const auto number = [&table](qsizetype at) -> qsizetype {
        if (at + 2 > table.size())
            return 0;
        return 256 * static_cast<unsigned char>(table[at]) +
               static_cast<unsigned char>(table[at + 1]);
    };
    // Family and style by the numbers of their kinds: for programs that know four styles in a
    // family, for all others, and by weight, width and slope alone.
    constexpr std::array<std::pair<qsizetype, qsizetype>, 3> kKinds{{{1, 2}, {16, 17}, {21, 22}}};
    std::array<std::pair<bool, bool>, kKinds.size()> fits{};
    const qsizetype count = number(2);
    const qsizetype texts = number(4);
    for (qsizetype i = 0; i < count; ++i) {
        const qsizetype record = 6 + 12 * i;
        const qsizetype platform = number(record);
        const qsizetype kind = number(record + 6);
        const QByteArrayView bytes =
            QByteArrayView(table).mid(texts + number(record + 10), number(record + 8));
        // Unicode and Windows write two bytes for each character, the high one first. Those of
        // the old Macintosh are in both as well.
        if (platform != 0 && platform != 3)
            continue;
        QString name;
        for (qsizetype k = 0; k + 1 < bytes.size(); k += 2)
            name += QChar(static_cast<char16_t>(256 * static_cast<unsigned char>(bytes[k]) +
                                                static_cast<unsigned char>(bytes[k + 1])));
        for (std::size_t k = 0; k < kKinds.size(); ++k) {
            if (kind == kKinds[k].first && isFamily(family, name))
                fits[k].first = true;
            // Some end with a space, which the system lists as it is or without.
            if (kind == kKinds[k].second && name.trimmed() == style.trimmed())
                fits[k].second = true;
        }
    }
    return std::ranges::any_of(fits, [](const auto& fit) { return fit.first && fit.second; });
}

doc::Result<Font> find(const Face& face) {
    const auto unreadable = [&] {
        return refusal("font_not_found",
                       QStringLiteral("The font \"%1\" cannot be read.").arg(face.family),
                       QStringLiteral("Choose an installed font."), "family");
    };
    const QRawFont probe = QRawFont::fromFont(fontAt(face, 1000));
    const double units = probe.isValid() ? unitsOf(probe) : 0.0;
    // Pixel sizes are whole numbers. Fonts use 1000 or 2048 units, or other
    // whole numbers, so nothing is lost.
    if (!(units >= 1.0 && units <= std::numeric_limits<int>::max()))
        return unreadable();
    const QFont font = fontAt(face, static_cast<int>(std::lround(units)));

    // QFontInfo::exactMatch() is no help: it wants the weight to fit even if a style name
    // was given, and the maker to be part of the family.
    const QFontInfo info(font);
    if (!isFamily(info.family(), face.family))
        return refusal("font_not_found",
                       QStringLiteral("The font \"%1\" is not installed.").arg(face.family),
                       QStringLiteral("Choose an installed font. The system would take \"%1\" "
                                      "instead.")
                           .arg(info.family()),
                       "family");
    if (!face.style.isEmpty()) {
        if (info.styleName() != face.style && !isNamed(probe, face.family, face.style))
            return refusal(
                "font_not_found",
                QStringLiteral("The font \"%1\" has no style \"%2\".").arg(face.family, face.style),
                stylesOf(face.family), "style");
    } else if (info.weight() != face.weight) {
        return refusal(
            "font_not_found",
            QStringLiteral("The font \"%1\" has no weight %2.").arg(face.family).arg(face.weight),
            stylesOf(face.family), "weight");
    } else if ((info.style() != QFont::StyleNormal) != face.italic) {
        return refusal("font_not_found",
                       face.italic ? QStringLiteral("The font \"%1\" has no italic of weight %2.")
                                         .arg(face.family)
                                         .arg(face.weight)
                                   : QStringLiteral("The font \"%1\" has weight %2 only as italic.")
                                         .arg(face.family)
                                         .arg(face.weight),
                       stylesOf(face.family), "italic");
    }
    return Font{font, units,
                !probe.fontTable("CBDT").isEmpty() || !probe.fontTable("sbix").isEmpty()};
}

// Characters that only say how their neighbours are set: the format characters without the
// signs that enclose a number, which are drawn, and with the grapheme joiner and the
// variation selectors.
bool isInvisible(char32_t c) {
    const bool isDrawn = (c >= 0x0600 && c <= 0x0605) || c == 0x06DD || c == 0x070F ||
                         c == 0x0890 || c == 0x0891 || c == 0x08E2 || c == 0x110BD || c == 0x110CD;
    return (QChar::category(c) == QChar::Other_Format && !isDrawn) || c == 0x034F ||
           (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0100 && c <= 0xE01EF);
}

bool isBlank(char32_t c) {
    return QChar::isSpace(c) || isInvisible(c);
}

QString nameOf(QStringView letter) {
    QString name;
    for (const char32_t c : letter.toUcs4()) {
        if (isInvisible(c))
            continue;
        if (QChar::isSpace(c) || !QChar::isPrint(c))
            name +=
                QStringLiteral("U+%1").arg(static_cast<uint>(c), 4, 16, QLatin1Char('0')).toUpper();
        else
            name += QString::fromUcs4(&c, 1);
    }
    return name;
}

// Nothing a font could set, and a line separator would start a line that LF does not.
std::optional<doc::Error> controlCharacter(const QString& text) {
    for (const QChar c : text) {
        const QChar::Category category = c.category();
        if (c == u'\n' || (category != QChar::Other_Control && category != QChar::Separator_Line &&
                           category != QChar::Separator_Paragraph))
            continue;
        return refusal("invalid_format",
                       QStringLiteral("The text contains the control character %1.")
                           .arg(nameOf(QStringView(&c, 1))),
                       QStringLiteral("Separate lines with LF alone, and use spaces for a tab."),
                       "text");
    }
    return std::nullopt;
}

// One line of text as Qt sets it, in units of the font, from x = 0 to the right.
class Line {
public:
    Line(const QString& text, const QFont& font) : m_text(text), m_layout(text, font) {
        QTextOption option;
        option.setWrapMode(QTextOption::NoWrap);
        m_layout.setTextOption(option);
        m_layout.beginLayout();
        m_line = m_layout.createLine();
        m_line.setNumColumns(std::numeric_limits<int>::max());
        m_line.setPosition({0.0, 0.0});
        m_layout.endLayout();
        m_runs = m_line.glyphRuns(-1, -1, kEverything);
        for (const QGlyphRun& run : m_runs)
            for (const qsizetype start : run.stringIndexes())
                m_starts.push_back(start);
        std::sort(m_starts.begin(), m_starts.end());
        m_starts.erase(std::unique(m_starts.begin(), m_starts.end()), m_starts.end());
    }

    const QList<QGlyphRun>& runs() const { return m_runs; }
    double baseline() const { return m_line.ascent(); }
    // Of the pen, without the overhang of the last glyph that naturalTextWidth() adds, so
    // that the next text can start there.
    double advance() const { return m_line.horizontalAdvance(); }

    // What the font sets as one unit, with its accents: the glyphs of a letter all have
    // the index of its first character.
    std::size_t letterAt(qsizetype start) const {
        return static_cast<std::size_t>(std::lower_bound(m_starts.begin(), m_starts.end(), start) -
                                        m_starts.begin());
    }
    std::size_t letters() const { return m_starts.size(); }
    QStringView letter(std::size_t which) const {
        return QStringView(m_text).sliced(m_starts[which], sizeOf(which));
    }

    struct Place {
        double left = 0.0;
        double advance = 0.0;
        std::size_t letter = 0;
    };
    // The letters from left to right, whichever way each is read. Nothing if they do not
    // cover the line without a gap.
    std::optional<std::vector<Place>> places() const {
        std::vector<Place> all;
        for (std::size_t i = 0; i < letters(); ++i) {
            // The rectangle of a run that the layout makes covers the advances, kerning
            // included. Cursor positions would not do: where the direction changes they
            // belong to the neighbour.
            const auto runs = m_line.glyphRuns(static_cast<int>(m_starts[i]),
                                               static_cast<int>(sizeOf(i)), kEverything);
            if (runs.isEmpty())
                return std::nullopt;
            QRectF box = runs.front().boundingRect();
            for (const QGlyphRun& run : runs) {
                const QRectF more = run.boundingRect();
                const double right = std::max(box.right(), more.right());
                box.setLeft(std::min(box.left(), more.left()));
                box.setRight(right);
            }
            all.push_back({box.left(), box.width(), i});
        }
        std::sort(all.begin(), all.end(), [](const Place& a, const Place& b) {
            return std::pair(a.left, a.advance) < std::pair(b.left, b.advance);
        });
        // Fonts say nothing finer than one unit.
        constexpr double kUnit = 1.0;
        double end = 0.0;
        for (const Place& place : all) {
            if (std::abs(place.left - end) >= kUnit)
                return std::nullopt;
            end = place.left + place.advance;
        }
        if (std::abs(end - advance()) >= kUnit)
            return std::nullopt;
        std::erase_if(all, [&](const Place& place) {
            const auto characters = letter(place.letter).toUcs4();
            return place.advance == 0.0 &&
                   std::all_of(characters.begin(), characters.end(), isInvisible);
        });
        return all;
    }

private:
    static constexpr QTextLayout::GlyphRunRetrievalFlags kEverything =
        QTextLayout::RetrieveGlyphIndexes | QTextLayout::RetrieveGlyphPositions |
        QTextLayout::RetrieveStringIndexes;

    qsizetype sizeOf(std::size_t which) const {
        return (which + 1 < m_starts.size() ? m_starts[which + 1] : m_text.size()) -
               m_starts[which];
    }

    QString m_text;
    QTextLayout m_layout;
    QTextLine m_line;
    QList<QGlyphRun> m_runs;
    std::vector<qsizetype> m_starts;
};

class Converter {
public:
    explicit Converter(double scale) : m_scale(scale) {}

    // Qt closes every contour of a glyph with a line back to its start, so the
    // builder adds none. Lines of zero length are left to the union, which drops
    // everything shorter than the tolerance.
    // One builder for each contour, from its move to the next: an optional builder
    // reused across contours made GCC 15 at -O3 report its storage as maybe
    // uninitialized (M1-18).
    // origin: where the origin of the path goes, in mm.
    bool add(const QPainterPath& path, geom::Vec2 origin) {
        m_origin = origin;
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
    geom::Vec2 point(QPointF p) const {
        return {m_origin.x + p.x() * m_scale, m_origin.y - p.y() * m_scale};
    }

    double m_scale;
    geom::Vec2 m_origin;
    std::vector<geom::Contour> m_contours;
};

// How far every letter of a line moves, and the range their advances then cover.
struct Spread {
    std::vector<double> shifts;
    double left = 0.0;
    double right = 0.0;
};

std::optional<Spread> spread(const Line& line, double gap) {
    Spread result{std::vector<double>(line.letters(), 0.0), 0.0, line.advance()};
    if (gap == 0.0)
        return result;
    const auto places = line.places();
    if (!places)
        return std::nullopt;
    double shift = 0.0;
    for (const Line::Place& place : *places) {
        const double left = place.left + shift;
        const double right = left + place.advance;
        // With a gap below zero the last letter can be the leftmost.
        result.left = shift == 0.0 ? left : std::min(result.left, left);
        result.right = shift == 0.0 ? right : std::max(result.right, right);
        result.shifts[place.letter] = shift;
        shift += gap;
    }
    return result;
}

double startOf(const Spread& line, doc::TextAlign align) {
    switch (align) {
    case doc::TextAlign::Left:
        return line.left;
    case doc::TextAlign::Center:
        return (line.left + line.right) / 2.0;
    case doc::TextAlign::Right:
        return line.right;
    }
    return line.left;
}

doc::Result<Outline> outlineAs(const QString& text, const Face& face, double size,
                               const Setting& setting, const std::function<bool()>& goesOn) {
    if (!qobject_cast<const QGuiApplication*>(QCoreApplication::instance()))
        return refusal("internal_error", QStringLiteral("Fonts need a QGuiApplication."), {},
                       "family");
    if (const auto error = controlCharacter(text))
        return *error;
    const auto found = find(face);
    if (!found)
        return found.error();
    const auto& [font, units, hasPictures] = found.value();
    const auto failed = [&](const char* message) {
        return refusal("outline_failed", QString::fromLatin1(message).arg(face.family),
                       QStringLiteral("Choose another font."), "family");
    };

    const auto cancelled = [] {
        return refusal("cancelled", QStringLiteral("The letters were not finished."), {}, "text");
    };

    const double scale = size / units;
    const double step = setting.lineSpacing ? *setting.lineSpacing * size
                                            : QFontMetricsF(font).lineSpacing() * scale;
    Converter converter(scale);
    QStringList missing;
    double width = 0.0;
    int number = 0;
    // One layout for each, as every line has a reading direction of its own.
    for (const QString& content : text.split(u'\n')) {
        if (!goesOn())
            return cancelled();
        const double baseline = -step * number++;
        const Line line(content, font);
        const auto spaced = spread(line, setting.letterSpacing * units);
        if (!spaced)
            return failed("The letters of the font \"%1\" cannot be told apart to space them.");
        width = std::max(width, spaced->right - spaced->left);
        const double start = startOf(*spaced, setting.align);
        for (const QGlyphRun& run : line.runs()) {
            const QRawFont raw = run.rawFont();
            const auto glyphs = run.glyphIndexes();
            const auto positions = run.positions();
            const auto starts = run.stringIndexes();
            for (qsizetype i = 0; i < glyphs.size(); ++i) {
                const std::size_t which = line.letterAt(starts[i]);
                const QStringView letter = line.letter(which);
                // Without font merging a letter the font lacks becomes glyph 0, the box.
                if (glyphs[i] == 0) {
                    if (const QString name = nameOf(letter);
                        !name.isEmpty() && !missing.contains(name))
                        missing << name;
                    continue;
                }
                const QPainterPath path = raw.pathForGlyph(glyphs[i]);
                if (path.isEmpty() && hasPictures) {
                    const auto characters = letter.toUcs4();
                    if (!std::all_of(characters.begin(), characters.end(), isBlank))
                        return failed("The font \"%1\" has pictures instead of outlines.");
                }
                const geom::Vec2 origin{(positions[i].x() + spaced->shifts[which] - start) * scale,
                                        baseline + (line.baseline() - positions[i].y()) * scale};
                if (!converter.add(path, origin))
                    return failed("A letter of the font \"%1\" has an unusable outline.");
            }
        }
    }
    if (!missing.isEmpty())
        return refusal("letters_missing",
                       QStringLiteral("The font \"%1\" has no %2.")
                           .arg(face.family, missing.join(QStringLiteral(", "))),
                       QStringLiteral("Choose a font that has these letters."), "text");

    // Fonts fill by winding number. Contours of one letter, such as an ogonek on its
    // letter, and letters set close together may overlap.
    std::optional<std::vector<geom::Contour>> united = geom::mergeOverlaps(
        {converter.take(), geom::FillRule::NonZero}, [&](double) { return goesOn(); });
    if (!goesOn())
        return cancelled();
    if (!united)
        return refusal(
            "outline_failed",
            QStringLiteral("The letters of the font \"%1\" could not be united.").arg(face.family),
            QStringLiteral("Try another font or size."), "family");
    return Outline{*std::move(united), width * scale};
}

bool isSize(double size) {
    return size > 0.0 && std::isfinite(size);
}

doc::Error badSize(double size, const char* argument) {
    return refusal("out_of_range",
                   QStringLiteral("The text size %1 is not a positive number.")
                       .arg(QString::number(size, 'g', 17)),
                   QStringLiteral("Give the height of the em square in mm."), argument);
}

} // namespace

QString installedFamily(const QString& wanted, const QString& style, int weight, bool isItalic) {
    const QString found = QFontInfo(fontAt({wanted, style, weight, isItalic}, 1000)).family();
    return isFamily(found, wanted) ? found : QString();
}

doc::Result<Outline> outline(const QString& text, const Style& style) {
    if (!isSize(style.size))
        return badSize(style.size, "size");
    return outlineAs(text, {style.family, {}, style.bold ? 700 : 400, style.italic}, style.size, {},
                     [] { return true; });
}

doc::Result<std::vector<geom::Contour>> outlineOf(const doc::TextShape& shape) {
    return outlineWhile([] { return true; }, shape);
}

doc::Result<std::vector<geom::Contour>> outlineWhile(const std::function<bool()>& goesOn,
                                                     const doc::TextShape& shape) {
    if (!isSize(shape.em))
        return badSize(shape.em, "em");
    auto made = outlineAs(shape.text, {shape.family, shape.style, shape.weight, shape.italic},
                          shape.em, {shape.align, shape.letterSpacing, shape.lineSpacing}, goesOn);
    if (!made)
        return made.error();
    return std::move(made).value().contours;
}

} // namespace hobel::text
