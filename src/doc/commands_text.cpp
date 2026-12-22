// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <algorithm>
#include <cmath>

namespace hobel::doc::detail {

namespace {

using geom::Contour;
using geom::Vec2;

// Outlining is slow enough for a long text to stall the host, and nobody engraves
// a book: a mistaken call should be refused rather than hang the project.
constexpr qsizetype kMostCharacters = 10000;

Error badText(const char* argument) {
    return refusal("invalid_format",
                   QStringLiteral("The text must not contain NUL, CR or a lone surrogate."),
                   QStringLiteral("Separate lines with LF alone."), argument);
}

// NUL and lone surrogates cannot be stored; a CR would reach the font as a letter
// instead of ending a line.
bool storableText(const QString& text, bool mayHaveCr) {
    return text.isValidUtf16() && !text.contains(QChar(u'\0')) &&
           (mayHaveCr || !text.contains(QChar(u'\r')));
}

Result<QJsonObject> drawText(CommandContext& context, const Arguments& arguments,
                             const TextOutliner& outliner) {
    const Vec2 at = arguments.pair("at");
    if (!(std::abs(at.x) <= kLargestCoordinate && std::abs(at.y) <= kLargestCoordinate))
        return refusal("out_of_range",
                       QStringLiteral("Coordinates can be at most %1 mm from the origin.")
                           .arg(kLargestCoordinate),
                       {}, "at");
    const QString text = arguments.text("text");
    if (!storableText(text, false))
        return badText("text");
    // Characters are Unicode code points, so a letter outside the BMP counts once.
    // The text is valid UTF-16 here, so every low surrogate ends a pair.
    const auto characters =
        std::count_if(text.begin(), text.end(), [](QChar c) { return !c.isLowSurrogate(); });
    if (characters > kMostCharacters)
        return refusal("out_of_range",
                       QStringLiteral("The text has %1 characters, more than %2.")
                           .arg(characters)
                           .arg(kMostCharacters),
                       QStringLiteral("Draw it in parts."), "text");
    const auto family = nameArgument(arguments, "family");
    if (!family)
        return family.error();
    const QString style = arguments.text("style");
    if (!storableText(style, true))
        return refusal("invalid_format",
                       QStringLiteral("A style name must not contain NUL or a lone surrogate."), {},
                       "style");
    // A locked layer is reported before anything about fonts, as for the other shapes.
    if (const auto layer = targetLayer(context.project(), arguments); !layer)
        return layer.error();

    const TextShape shape{text,
                          family.value(),
                          style,
                          static_cast<int>(arguments.integer("weight")),
                          arguments.boolean("italic"),
                          arguments.number("em"),
                          *alignNamed(arguments.text("align")),
                          arguments.number("letter_spacing"),
                          arguments.number("line_spacing"),
                          at.x,
                          at.y};
    auto outline = outliner(shape);
    if (!outline)
        return outline.error();
    if (outline.value().empty())
        return refusal("degenerate", QStringLiteral("The text has no visible letter."), {}, "text");
    Path path;
    const geom::Transform toAt = geom::Transform::translation(at);
    for (const Contour& contour : outline.value())
        path.contours.push_back(contour.transformed(toAt));
    path.live = shape;
    return putOnTop(context, arguments, std::move(path), "em");
}

} // namespace

std::vector<Command> textCommands(TextOutliner outliner) {
    std::vector<Command> all;
    all.push_back(drawCommand(
        "draw.text", "Draw text as the outlines of its letters.",
        {Field::text("text", "The text, lines separated by LF.").require(),
         Field::text("family", "An installed font family.").require(),
         Field::text("style", "A style of the family, such as \"Bold Condensed\". Empty: "
                              "the one weight and italic choose.")
             .orElse(QString()),
         Field::integer("weight", "From 1 to 1000: 400 is regular, 700 bold.")
             .from(1)
             .upTo(1000)
             .orElse(400),
         Field::boolean("italic", "Italic or oblique letters.").orElse(false),
         Field::number("em", "Height of the em square.")
             .mm()
             .above(0.0)
             .upTo(kLargestCoordinate)
             .require(),
         Field::choice("align",
                       "Which point of every line lies at x: its left end, its middle "
                       "or its right end.",
                       {alignName(TextAlign::Left), alignName(TextAlign::Center),
                        alignName(TextAlign::Right)})
             .orElse(alignName(TextAlign::Left)),
         Field::number("letter_spacing",
                       "Extra distance between neighbouring letters, as a multiple of em.")
             .from(-1.0)
             .upTo(10.0)
             .orElse(0.0),
         Field::number("line_spacing", "From one baseline to the next, as a multiple of em.")
             .above(0.0)
             .upTo(10.0)
             .orElse(1.2),
         Field::of(ValueType::Point, "at", "The anchor: x as align says, y on the first baseline.")
             .mm()
             .require()},
        [outliner = std::move(outliner)](CommandContext& context, const Arguments& arguments) {
            return drawText(context, arguments, outliner);
        },
        "A text object: it keeps its parameters, and its contours are the outline the "
        "installed font gives now, which stays even where the font is missing. A missing font, "
        "style or letter is refused, never replaced by another. Refused with degenerate if no "
        "letter is visible, or if rounding at the place would make a piece of the outline end "
        "where it starts, as a tiny text far from the origin can. The limit of 10000 counts "
        "characters, not UTF-16 units."));
    return all;
}

} // namespace hobel::doc::detail
