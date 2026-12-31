// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"
#include "geom/compare.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace hobel::doc::detail {

namespace {

constexpr int kSmallestPicture = 64;
constexpr int kLargestPicture = 4096;
// How much of its size is left free around a sheet, and around objects.
constexpr double kAroundSheet = 0.02;
constexpr double kAroundObjects = 0.1;
// Base64 makes 4 bytes of 3, and a frame of the protocol holds 8 MiB.
constexpr qsizetype kMostInResult = 5 << 20;

geom::Bounds widened(geom::Bounds bounds, double part) {
    // A point or a line has to become something that can be shown.
    const double more =
        std::max(part * std::max(bounds.width(), bounds.height()), geom::tol::kJoinGap);
    bounds.include(bounds.min - geom::Vec2{more, more});
    bounds.include(bounds.max + geom::Vec2{more, more});
    return bounds;
}

Result<geom::Bounds> aroundObjects(const CommandContext& context, const Arguments& arguments,
                                   const Sheet& sheet) {
    const QString argument = QStringLiteral("around");
    const auto selector = parseSelector(arguments.text("around"), argument);
    if (!selector)
        return selector.error();
    const auto places = resolve(context.project(), selector.value(), context.selection(), argument);
    if (!places)
        return places.error();
    geom::Bounds bounds;
    for (const ObjectPlace& place : places.value()) {
        if (place.sheet->id != sheet.id)
            return refusal("wrong_sheet",
                           QStringLiteral("Object %1 is on sheet %2, not on %3.")
                               .arg(place.object->id, place.sheet->id, sheet.id),
                           QStringLiteral("Add sheet=%1 to the filters.").arg(sheet.id), "around");
        bounds.include(objectBounds(*place.object));
    }
    if (bounds.empty())
        return refusal("not_found", QStringLiteral("The selector names no objects."), {}, "around");
    return widened(bounds, kAroundObjects);
}

Result<geom::Bounds> givenArea(const Arguments& arguments) {
    const geom::Vec2 min = arguments.pair("min");
    const geom::Vec2 max = arguments.pair("max");
    for (const char* name : {"min", "max"}) {
        const geom::Vec2 p = arguments.pair(name);
        if (std::max(std::abs(p.x), std::abs(p.y)) > kLargestCoordinate)
            return refusal("out_of_range",
                           QStringLiteral("Coordinates reach to %1 mm.").arg(kLargestCoordinate),
                           {}, name);
    }
    // 10.01 - 10 is a little less than 0.01.
    if (geom::isLess(max.x - min.x, geom::tol::kJoinGap) ||
        geom::isLess(max.y - min.y, geom::tol::kJoinGap))
        return refusal("out_of_range",
                       QStringLiteral("The part has to be at least %1 mm wide and high.")
                           .arg(geom::tol::kJoinGap),
                       QStringLiteral("min is its lower left corner and max its upper right one."),
                       "max");
    geom::Bounds area;
    area.include(min);
    area.include(max);
    return area;
}

Result<geom::Bounds> areaOf(const CommandContext& context, const Arguments& arguments,
                            const Sheet& sheet) {
    const bool hasMin = arguments.has("min");
    if (hasMin != arguments.has("max"))
        return refusal("missing_argument", QStringLiteral("min and max belong together."), {},
                       hasMin ? "max" : "min");
    if (arguments.has("around")) {
        if (hasMin)
            return refusal("invalid_format",
                           QStringLiteral("Either around says what to show, or min and max."), {},
                           "around");
        return aroundObjects(context, arguments, sheet);
    }
    if (hasMin)
        return givenArea(arguments);
    geom::Bounds whole;
    whole.include(geom::Vec2{0.0, 0.0});
    whole.include(geom::Vec2{sheet.size.width, sheet.size.height});
    return widened(whole, kAroundSheet);
}

QJsonArray pointJson(geom::Vec2 p) {
    return {p.x, p.y};
}

Result<QJsonObject> renderSheet(CommandContext& context, const Arguments& arguments,
                                const SheetPainter& painter, const FileWriter& files) {
    const auto sheet = sheetArgument(context.project(), arguments, "sheet");
    if (!sheet)
        return sheet.error();
    const auto area = areaOf(context, arguments, *sheet.value());
    if (!area)
        return area.error();
    const QString file = arguments.has("file") ? arguments.text("file") : QString();
    if (!file.isEmpty() && !file.endsWith(u".png", Qt::CaseInsensitive))
        return refusal("unknown_format", QStringLiteral("Pictures are PNG files."),
                       QStringLiteral("Let the name end with .png."), "file");

    const auto picture = painter(context, *sheet.value(),
                                 {area.value(), int(arguments.integer("pixels")),
                                  arguments.boolean("labels"), arguments.boolean("grid")});
    if (!picture)
        return picture.error();
    const SheetPicture& made = picture.value();
    QJsonObject result{{QStringLiteral("width"), made.width},
                       {QStringLiteral("height"), made.height},
                       {QStringLiteral("min"), pointJson(made.shown.min)},
                       {QStringLiteral("max"), pointJson(made.shown.max)},
                       {QStringLiteral("labels_left_out"), qint64(made.labelsLeftOut)}};
    if (!file.isEmpty()) {
        if (const auto written = files(context, made.png, {file, arguments.boolean("overwrite")});
            !written)
            return written.error();
        result.insert(QStringLiteral("file"), file);
    } else if (made.png.size() > kMostInResult) {
        return refusal("limit", QStringLiteral("The picture is too large for a result."),
                       QStringLiteral("Ask for fewer pixels, or name a file."), "pixels");
    } else {
        result.insert(QStringLiteral("image"), QString::fromLatin1(made.png.toBase64()));
    }
    return result;
}

} // namespace

Command renderCommand(SheetPainter painter, FileWriter files) {
    Command command = declare(
        "view.render", "Draw a sheet, or a part of it, as a PNG picture.", Command::Effect::Reads,
        {Field::of(ValueType::Id, "sheet", "The sheet.").require(),
         Field::of(ValueType::Selector, "around",
                   "Show only the part of the sheet where these objects are: ids, selected, or "
                   "filters such as \"layer=Cut\"."),
         Field::of(ValueType::Point, "min",
                   "Show only a part of the sheet: its lower left corner. Needs max.")
             .mm(),
         Field::of(ValueType::Point, "max", "The upper right corner of that part.").mm(),
         Field::integer("pixels", "The longer side of the picture.")
             .from(kSmallestPicture)
             .upTo(kLargestPicture)
             .orElse(1024),
         Field::boolean("labels", "Write the ids beside the objects.").orElse(false),
         Field::boolean("grid", "Draw a grid with coordinates in mm.").orElse(false),
         Field::of(ValueType::OutputFile, "file",
                   "The .png file to write. Without it the picture is in the result."),
         Field::boolean("overwrite",
                        "Replace the file if it exists. Only if the person asked for it.")
             .orElse(false)},
        {Field::text("file", "The file that was written."),
         Field::text("image", "The PNG file as Base64, if none was written."),
         Field::integer("width", "Of the picture, in pixels.").require(),
         Field::integer("height", "Of the picture, in pixels.").require(),
         Field::of(ValueType::Point, "min", "The place at the lower left corner of the picture.")
             .mm()
             .require(),
         Field::of(ValueType::Point, "max", "The place at its upper right corner.").mm().require(),
         Field::integer("labels_left_out", "How many ids had no room.").require()},
        [painter = std::move(painter), files = std::move(files)](CommandContext& context,
                                                                 const Arguments& arguments) {
            return renderSheet(context, arguments, painter, files);
        });
    command.details = QStringLiteral(
        "Contours are lines in the colours of their layers, and hidden layers are left out. "
        "Objects smaller than a pixel are dots. Members of groups have no labels. For a closer "
        "look, show a smaller part. The project does not change.");
    return command;
}

} // namespace hobel::doc::detail
