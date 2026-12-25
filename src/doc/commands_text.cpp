// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <algorithm>
#include <cmath>

namespace hobel::doc::detail {

namespace {

using geom::Contour;
using geom::Vec2;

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

Result<bool> checkText(const QString& text) {
    if (!storableText(text, false))
        return badText("text");
    const qsizetype characters = charactersIn(text);
    if (characters > kMostTextCharacters)
        return refusal("out_of_range",
                       QStringLiteral("The text has %1 characters, more than %2.")
                           .arg(characters)
                           .arg(kMostTextCharacters),
                       QStringLiteral("Draw it in parts."), "text");
    return true;
}

Result<bool> checkStyle(const QString& style) {
    if (!storableText(style, true))
        return refusal("invalid_format",
                       QStringLiteral("A style name must not contain NUL or a lone surrogate."), {},
                       "style");
    return true;
}

// On the sheet.
Result<std::vector<Contour>> lettersOf(const TextShape& shape, const geom::Transform& matrix,
                                       const TextOutliner& outliner) {
    auto outline = outliner(shape);
    if (!outline)
        return outline.error();
    if (outline.value().empty())
        return refusal("degenerate", QStringLiteral("The text has no visible letter."), {}, "text");
    const geom::Transform toSheet =
        geom::compose(matrix, geom::Transform::translation({shape.x, shape.y}));
    std::vector<Contour> letters;
    letters.reserve(outline.value().size());
    for (const Contour& contour : outline.value())
        letters.push_back(contour.transformed(toSheet));
    return letters;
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
    if (const auto checked = checkText(text); !checked)
        return checked.error();
    const auto family = nameArgument(arguments, "family");
    if (!family)
        return family.error();
    const QString style = arguments.text("style");
    if (const auto checked = checkStyle(style); !checked)
        return checked.error();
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
    auto letters = lettersOf(shape, {}, outliner);
    if (!letters)
        return letters.error();
    Path path;
    path.contours = std::move(letters).value();
    path.live = shape;
    return putOnTop(context, arguments, std::move(path), "em");
}

Result<QJsonObject> changeText(CommandContext& context, const Arguments& arguments,
                               const TextOutliner& outliner) {
    if (const auto any = anyGiven(arguments, {"text", "family", "style", "weight", "italic", "em",
                                              "align", "letter_spacing", "line_spacing"});
        !any)
        return any.error();
    const auto place = editableShape<TextShape>(context.project(), arguments);
    if (!place)
        return place.error();
    const Path& path = std::get<Path>(place.value().object->content);
    TextShape shape = std::get<TextShape>(path.live);
    if (arguments.has("text")) {
        shape.text = arguments.text("text");
        if (const auto checked = checkText(shape.text); !checked)
            return checked.error();
    }
    if (arguments.has("family")) {
        const auto family = nameArgument(arguments, "family");
        if (!family)
            return family.error();
        shape.family = family.value();
    }
    // A style decides alone, so another weight would do nothing behind one.
    if (arguments.has("weight") || arguments.has("italic"))
        shape.style.clear();
    if (arguments.has("style")) {
        shape.style = arguments.text("style");
        if (const auto checked = checkStyle(shape.style); !checked)
            return checked.error();
    }
    if (arguments.has("weight"))
        shape.weight = static_cast<int>(arguments.integer("weight"));
    if (arguments.has("italic"))
        shape.italic = arguments.boolean("italic");
    if (arguments.has("em"))
        shape.em = arguments.number("em");
    if (arguments.has("align"))
        shape.align = *alignNamed(arguments.text("align"));
    if (arguments.has("letter_spacing"))
        shape.letterSpacing = arguments.number("letter_spacing");
    if (arguments.has("line_spacing"))
        shape.lineSpacing = arguments.number("line_spacing");
    if (path.live == Live(shape))
        return changeShape(context, place.value(), shape, path.contours, "em");
    auto letters = lettersOf(shape, path.matrix, outliner);
    if (!letters)
        return letters.error();
    return changeShape(context, place.value(), shape, std::move(letters).value(), "em");
}

} // namespace

std::vector<Command> textCommands(TextOutliner outliner) {
    const auto weight = [] {
        return Field::integer("weight", "From 1 to 1000: 400 is regular, 700 bold.")
            .from(1)
            .upTo(1000);
    };
    const auto align = [] {
        return Field::choice("align",
                             "Which point of every line lies at x: its left end, its middle "
                             "or its right end.",
                             {alignName(TextAlign::Left), alignName(TextAlign::Center),
                              alignName(TextAlign::Right)});
    };
    const auto em = [] {
        return Field::number("em", "Height of the em square.")
            .mm()
            .above(0.0)
            .upTo(kLargestCoordinate);
    };
    const auto letterSpacing = [] {
        return Field::number("letter_spacing",
                             "Extra distance between neighbouring letters, as a multiple of em.")
            .from(-1.0)
            .upTo(10.0);
    };
    const auto lineSpacing = [] {
        return Field::number("line_spacing", "From one baseline to the next, as a multiple of em.")
            .above(0.0)
            .upTo(10.0);
    };
    std::vector<Command> all;
    all.push_back(drawCommand(
        "draw.text", "Draw text as the outlines of its letters.",
        {Field::text("text", "The text, lines separated by LF.").require(),
         Field::text("family", "An installed font family.").require(),
         Field::text("style", "A style of the family, such as \"Bold Condensed\". Empty: "
                              "the one weight and italic choose.")
             .orElse(QString()),
         weight().orElse(400), Field::boolean("italic", "Italic or oblique letters.").orElse(false),
         em().require(), align().orElse(alignName(TextAlign::Left)), letterSpacing().orElse(0.0),
         lineSpacing().orElse(1.2),
         Field::of(ValueType::Point, "at", "The anchor: x as align says, y on the first baseline.")
             .mm()
             .require()},
        [outliner](CommandContext& context, const Arguments& arguments) {
            return drawText(context, arguments, outliner);
        },
        "A text object: it keeps its parameters, and its contours are the outline the "
        "installed font gives now, which stays even where the font is missing. A missing font, "
        "style or letter is refused, never replaced by another. Refused with degenerate if no "
        "letter is visible, or if rounding at the place would make a piece of the outline end "
        "where it starts, as a tiny text far from the origin can. The limit of 10000 counts "
        "characters, not UTF-16 units."));
    all.push_back(shapeCommand(
        "shape.text", "Change a text, its font or its numbers.",
        {Field::text("text", "The text, lines separated by LF."),
         Field::text("family", "An installed font family."),
         Field::text("style", "A style of the family. Empty: weight and italic choose."), weight(),
         Field::boolean("italic", "Italic or oblique letters."), em(), align(), letterSpacing(),
         lineSpacing()},
        [outliner = std::move(outliner)](CommandContext& context, const Arguments& arguments) {
            return changeText(context, arguments, outliner);
        },
        "The anchor stays. A weight or italic without a style empties the style, which would "
        "decide alone. The letters are made again with the font that is installed now, so a "
        "text whose font is missing takes no change without another family. Refused like "
        "draw.text."));
    return all;
}

} // namespace hobel::doc::detail
