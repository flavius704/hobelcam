// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "geom/compare.h"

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

// What both kinds of text have, from the arguments that are given. A draw command gives all.
template <typename Shape> Result<bool> readLettering(const Arguments& arguments, Shape& shape) {
    if (arguments.has("text")) {
        shape.text = arguments.text("text");
        if (const auto checked = checkText(shape.text); !checked)
            return checked;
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
            return checked;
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
    return true;
}

// The outline of a text, or why there is none, on the sheet.
Result<std::vector<Contour>> onSheet(Result<std::vector<Contour>> outline,
                                     const geom::Transform& toSheet) {
    if (!outline)
        return outline;
    if (outline.value().empty())
        return refusal("degenerate", QStringLiteral("The text has no visible letter."), {}, "text");
    std::vector<Contour> letters;
    letters.reserve(outline.value().size());
    for (const Contour& contour : outline.value())
        letters.push_back(contour.transformed(toSheet));
    return letters;
}

// The letters, or cancelled() if the call was given up meanwhile.
template <typename Outliner, typename Shape>
Result<std::vector<Contour>> made(const CommandContext& context, const Outliner& outliner,
                                  const Shape& shape) {
    bool isCancelled = false;
    auto letters = outliner(shape, [&] {
        isCancelled =
            isCancelled || !context.goesOn(std::nullopt, QStringLiteral("Making the letters"));
        return !isCancelled;
    });
    if (isCancelled)
        return CommandContext::cancelled();
    return letters;
}

Result<std::vector<Contour>> lettersOf(const CommandContext& context, const TextShape& shape,
                                       const geom::Transform& matrix,
                                       const TextOutliner& outliner) {
    return onSheet(made(context, outliner, shape),
                   geom::compose(matrix, geom::Transform::translation({shape.x, shape.y})));
}

} // namespace

Result<std::vector<Contour>> textOutline(const CommandContext& context, const Path& path,
                                         const TextOutliner& outliner,
                                         const CurveTextOutliner& curveOutliner) {
    if (const auto* text = std::get_if<TextShape>(&path.live))
        return lettersOf(context, *text, path.matrix, outliner);
    if (const auto* text = std::get_if<CurveTextShape>(&path.live))
        return onSheet(made(context, curveOutliner, *text), path.matrix);
    return refusal("not_a_text", QStringLiteral("The object is no text."));
}

namespace {

Result<QJsonObject> drawText(CommandContext& context, const Arguments& arguments,
                             const TextOutliner& outliner) {
    const Vec2 at = arguments.pair("at");
    if (!storable(at))
        return refusal("out_of_range",
                       QStringLiteral("Coordinates can be at most %1 mm from the origin.")
                           .arg(kLargestCoordinate),
                       {}, "at");
    TextShape shape;
    if (const auto read = readLettering(arguments, shape); !read)
        return read.error();
    shape.lineSpacing = arguments.number("line_spacing");
    shape.x = at.x;
    shape.y = at.y;
    // A locked layer is reported before anything about fonts, as for the other shapes.
    if (const auto layer = targetLayer(context.project(), arguments); !layer)
        return layer.error();

    auto letters = lettersOf(context, shape, {}, outliner);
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
    if (const auto read = readLettering(arguments, shape); !read)
        return read.error();
    if (arguments.has("line_spacing"))
        shape.lineSpacing = arguments.number("line_spacing");
    if (path.live == Live(shape))
        return changeShape(context, place.value(), shape, path.contours, "em");
    auto letters = lettersOf(context, shape, path.matrix, outliner);
    if (!letters)
        return letters.error();
    return changeShape(context, place.value(), shape, std::move(letters).value(), "em");
}

// ---- Along a curve

// The contour that "along" and "contour" name, on the sheet. Errors name "along" or "contour".
Result<Contour> namedCurve(const Project& project, const Arguments& arguments) {
    const Id id = arguments.text("along");
    const auto place = findObject(project, id);
    if (!place)
        return refusal("not_found", QStringLiteral("There is no object %1.").arg(id), {}, "along");
    if (std::holds_alternative<Group>(place->object->content))
        return refusal("not_a_path", QStringLiteral("Object %1 is a group.").arg(id),
                       QStringLiteral("Name a path in it; query.children lists them."), "along");
    const std::vector<Contour>& contours = contoursOf(*place->object);
    if (!arguments.has("contour") && contours.size() != 1)
        return refusal("missing_argument",
                       QStringLiteral("Object %1 has %2 contours. Say which one.")
                           .arg(id)
                           .arg(contours.size()),
                       QStringLiteral("They count from 0, as query.segments gives them."),
                       "contour");
    std::size_t which = 0;
    if (arguments.has("contour")) {
        const auto position = positionArgument(arguments, "contour", contours.size());
        if (!position)
            return position.error();
        which = position.value();
    }
    return contours[which];
}

// The curve as a text can keep it, mapped by `toLocal`.
Result<Contour> keptCurve(const Contour& curve, const geom::Transform& toLocal) {
    std::vector<geom::Segment> segments;
    const Contour local = curve.transformed(toLocal);
    for (const geom::Segment& segment : local.segments()) {
        // Letters pass over them, and an arc between two equal points cannot be stored.
        if (geom::isExactly(segment.length(), 0.0))
            continue;
        // The format has no larger arcs than half circles.
        if (segment.kind() == geom::Segment::Kind::Arc &&
            geom::isExactlyLess(1.0, std::abs(segment.bulge()))) {
            const auto [before, after] = segment.split(0.5);
            segments.push_back(before);
            segments.push_back(after);
        } else {
            segments.push_back(segment);
        }
    }
    if (segments.empty())
        return refusal("degenerate", QStringLiteral("The curve has no length."),
                       QStringLiteral("Choose another curve."), "along");
    if (segments.size() > kMostCurveSegments)
        return refusal("out_of_range",
                       QStringLiteral("The curve has %1 segments, more than %2.")
                           .arg(segments.size())
                           .arg(kMostCurveSegments),
                       QStringLiteral("Choose a simpler curve."), "along");
    const auto kept = Contour::fromSegments(std::move(segments), local.closed());
    if (!kept)
        return refusal("out_of_range", QStringLiteral("The curve is too large for the text."), {},
                       "along");
    if (const auto checked = storableOutline({*kept}, "along"); !checked)
        return checked.error();
    return *kept;
}

Result<bool> readPlace(const Arguments& arguments, CurveTextShape& shape) {
    if (shape.text.contains(u'\n'))
        return refusal("invalid_format", QStringLiteral("Text along a curve has only one line."),
                       QStringLiteral("Draw a text for each line, at another distance."), "text");
    if (arguments.has("offset"))
        shape.offset = arguments.number("offset");
    if (arguments.has("side"))
        shape.side = *sideNamed(arguments.text("side"));
    if (arguments.has("distance"))
        shape.distance = arguments.number("distance");
    return true;
}

Result<QJsonObject> drawCurveText(CommandContext& context, const Arguments& arguments,
                                  const CurveTextOutliner& outliner) {
    if (const auto layer = targetLayer(context.project(), arguments); !layer)
        return layer.error();
    const auto named = namedCurve(context.project(), arguments);
    if (!named)
        return named.error();
    const auto curve = keptCurve(named.value(), {});
    if (!curve)
        return curve.error();
    CurveTextShape shape{curve.value()};
    if (const auto read = readLettering(arguments, shape); !read)
        return read.error();
    if (const auto read = readPlace(arguments, shape); !read)
        return read.error();
    auto letters = onSheet(made(context, outliner, shape), {});
    if (!letters)
        return letters.error();
    Path path;
    path.contours = std::move(letters).value();
    path.live = std::move(shape);
    return putOnTop(context, arguments, std::move(path), "em");
}

Result<QJsonObject> changeCurveText(CommandContext& context, const Arguments& arguments,
                                    const CurveTextOutliner& outliner) {
    if (arguments.has("contour") && !arguments.has("along"))
        return refusal("missing_argument", QStringLiteral("Of which object is this a contour?"),
                       QStringLiteral("Give along too."), "along");
    if (const auto any =
            anyGiven(arguments, {"text", "family", "style", "weight", "italic", "em", "align",
                                 "letter_spacing", "along", "offset", "side", "distance"});
        !any)
        return any.error();
    const auto place = editableShape<CurveTextShape>(context.project(), arguments);
    if (!place)
        return place.error();
    const Path& path = std::get<Path>(place.value().object->content);
    CurveTextShape shape = std::get<CurveTextShape>(path.live);
    if (arguments.has("along")) {
        const auto named = namedCurve(context.project(), arguments);
        if (!named)
            return named.error();
        const auto toLocal = path.matrix.inverse();
        if (!toLocal)
            return refusal("degenerate",
                           QStringLiteral("Object %1 is squeezed too much to be put on a curve.")
                               .arg(place.value().object->id),
                           QStringLiteral("Draw a new text."), "object");
        const auto curve = keptCurve(named.value(), *toLocal);
        if (!curve)
            return curve.error();
        shape.curve = curve.value();
    }
    if (const auto read = readLettering(arguments, shape); !read)
        return read.error();
    if (const auto read = readPlace(arguments, shape); !read)
        return read.error();
    if (path.live == Live(shape))
        return changeShape(context, place.value(), shape, path.contours, "em");
    auto letters = onSheet(made(context, outliner, shape), path.matrix);
    if (!letters) {
        Error error = letters.error();
        // It did fit, so it is something given now that made it too long.
        if (error.code == u"text_too_long" && !arguments.has(error.argument.toLatin1()))
            for (const char* given : {"along", "text", "em", "letter_spacing", "family", "style",
                                      "weight", "italic", "align", "offset"})
                if (arguments.has(given)) {
                    error.argument = QString::fromLatin1(given);
                    break;
                }
        return error;
    }
    return changeShape(context, place.value(), shape, std::move(letters).value(), "em");
}

} // namespace

namespace {

Field weightField() {
    return Field::integer("weight", "From 1 to 1000: 400 is regular, 700 bold.").from(1).upTo(1000);
}
Field italicField() {
    return Field::boolean("italic", "Italic or oblique letters.");
}
Field emField() {
    return Field::number("em", "Height of the em square.").mm().above(0.0).upTo(kLargestCoordinate);
}
Field alignField(const char* summary) {
    return Field::choice(
        "align", summary,
        {alignName(TextAlign::Left), alignName(TextAlign::Center), alignName(TextAlign::Right)});
}
Field letterSpacingField() {
    return Field::number("letter_spacing",
                         "Extra distance between neighbouring letters, as a multiple of em.")
        .from(-1.0)
        .upTo(10.0);
}

} // namespace

std::vector<Command> textCommands(TextOutliner outliner) {
    const auto align = [] {
        return alignField("Which point of every line lies at x: its left end, its middle "
                          "or its right end.");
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
         Field::text("family",
                     "An installed font family. Any name of the font will do, in any language.")
             .require(),
         Field::text("style", "A style of the family, such as \"Bold Condensed\". Empty: "
                              "the one weight and italic choose.")
             .orElse(QString()),
         weightField().orElse(400), italicField().orElse(false), emField().require(),
         align().orElse(alignName(TextAlign::Left)), letterSpacingField().orElse(0.0),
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
        "characters, not UTF-16 units. A line can have at most 4096 of those units."));
    all.push_back(shapeCommand(
        "shape.text", "Change a text, its font or its numbers.",
        {Field::text("text", "The text, lines separated by LF."),
         Field::text("family",
                     "An installed font family. Any name of the font will do, in any language."),
         Field::text("style", "A style of the family. Empty: weight and italic choose."),
         weightField(), italicField(), emField(), align(), letterSpacingField(), lineSpacing()},
        [outliner = std::move(outliner)](CommandContext& context, const Arguments& arguments) {
            return changeText(context, arguments, outliner);
        },
        "The anchor stays. A weight or italic without a style empties the style, which would "
        "decide alone. The letters are made again with the font that is installed now, so a "
        "text whose font is missing takes no change without another family. Refused like "
        "draw.text."));
    return all;
}

std::vector<Command> curveTextCommands(CurveTextOutliner outliner) {
    const auto along = [] {
        return Field::of(ValueType::Id, "along",
                         "The path to stand on. The text keeps a copy of it.");
    };
    const auto contour = [] {
        return Field::integer("contour", "Which contour of that path, from 0. Needed only if it "
                                         "has several.")
            .from(0);
    };
    const auto align = [] {
        return alignField("On an open curve the text begins at its start, sits in its middle or "
                          "ends at its end. On a closed one that is all about its start point.");
    };
    const auto offset = [] {
        return Field::number("offset", "How far the text moves on along the curve, in the "
                                       "direction it reads.")
            .mm()
            .from(-kLargestCoordinate)
            .upTo(kLargestCoordinate);
    };
    const auto side = [] {
        return Field::choice("side",
                             "The side of the curve, seen along its direction. On the right the "
                             "text reads against that direction.",
                             {sideName(CurveSide::Left), sideName(CurveSide::Right)});
    };
    const auto distance = [] {
        return Field::number("distance", "From the curve to the baseline. Below zero the baseline "
                                         "is across the curve.")
            .mm()
            .from(-kLargestCoordinate)
            .upTo(kLargestCoordinate);
    };
    std::vector<Command> all;
    all.push_back(drawCommand(
        "draw.curvetext", "Draw one line of text along a curve.",
        {Field::text("text", "The text, without a line break.").require(),
         Field::text("family",
                     "An installed font family. Any name of the font will do, in any language.")
             .require(),
         Field::text("style", "A style of the family, such as \"Bold Condensed\". Empty: "
                              "the one weight and italic choose.")
             .orElse(QString()),
         weightField().orElse(400), italicField().orElse(false), emField().require(),
         align().orElse(alignName(TextAlign::Left)), letterSpacingField().orElse(0.0),
         along().require(), contour(), offset().orElse(0.0),
         side().orElse(sideName(CurveSide::Left)), distance().orElse(0.0)},
        [outliner](CommandContext& context, const Arguments& arguments) {
            return drawCurveText(context, arguments, outliner);
        },
        "Letters are turned and not bent, each with the middle of its width on the curve. The "
        "path stays as it is and is not linked: changing or deleting it does not change the "
        "text. It may be on a locked layer. A text that does not fit is refused with "
        "text_too_long, with its width, the length of the curve and, on an open curve, how far "
        "it reaches before and after it, all in mm. The curve can have at most 5000 segments. "
        "Refused like draw.text for the rest."));
    all.push_back(shapeCommand(
        "shape.curvetext", "Change a text along a curve, its font, its curve or its place on it.",
        {Field::text("text", "The text, without a line break."),
         Field::text("family",
                     "An installed font family. Any name of the font will do, in any language."),
         Field::text("style", "A style of the family. Empty: weight and italic choose."),
         weightField(), italicField(), emField(), align(), letterSpacingField(), along(), contour(),
         offset(), side(), distance()},
        [outliner = std::move(outliner)](CommandContext& context, const Arguments& arguments) {
            return changeCurveText(context, arguments, outliner);
        },
        "Without along it stays on the curve it has, which moved and turned with it. Sizes and "
        "distances are those before its matrix, as query.get gives them; a new curve is taken as "
        "it is on the sheet. A weight or italic without a style empties the style, which would "
        "decide alone. Refused like draw.curvetext."));
    return all;
}

} // namespace hobel::doc::detail
