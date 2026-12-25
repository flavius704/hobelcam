// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "geom/chop.h"

#include <algorithm>
#include <utility>
#include <variant>

namespace hobel::doc::detail {
namespace {

constexpr Colour kLayerColour{192, 96, 0};

// Enough for pieces of 25 mm on the usual sheet.
constexpr double kMostChops = 100.0;

struct Drawn {
    std::vector<ObjectPtr> before; // the lines of an earlier call
    std::vector<ObjectPtr> others; // on the same layer
    std::vector<geom::Contour> contours;
    const Object* leftover = nullptr;
    qint64 hidden = 0;
};

Drawn drawnOn(const Sheet& sheet) {
    Drawn found;
    const Layer* own = ownLayer(sheet, kChopLayer);
    const Layer* leftovers = ownLayer(sheet, kLeftoverLayer);
    for (const LayerPtr& layer : sheet.layers)
        for (const ObjectPtr& object : layer->objects) {
            if (layer.get() == own) {
                if (isChopLine(*object)) {
                    found.before.push_back(object);
                    continue;
                }
                found.others.push_back(object);
            }
            if (layer.get() == leftovers && isLeftoverLine(*object)) {
                if (layer->visible && !found.leftover)
                    found.leftover = object.get();
                continue;
            }
            // The layer of the lines is shown with them, so what else is on it counts in any case.
            if (!layer->visible && layer.get() != own) {
                ++found.hidden;
                continue;
            }
            eachPath(*object, [&](const Object&, const Path& path) {
                found.contours.insert(found.contours.end(), path.contours.begin(),
                                      path.contours.end());
            });
        }
    return found;
}

std::vector<geom::Vec2> pointsOf(const Object& line) {
    const geom::Contour& contour = std::get<Path>(line.content).contours.front();
    std::vector<geom::Vec2> points{contour.start()};
    for (const geom::Segment& segment : contour.segments())
        points.push_back(segment.end());
    return points;
}

Result<QJsonObject> chopContour(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto found = sheetArgument(project, arguments, "sheet");
    if (!found)
        return found.error();
    const Sheet& sheet = *found.value();
    const Layer* own = ownLayer(sheet, kChopLayer);
    Drawn drawn = drawnOn(sheet);

    const geom::Bounds whole{{0.0, 0.0}, {sheet.size.width, sheet.size.height}};
    geom::Waste waste{whole, std::nullopt};
    QJsonObject result{{QStringLiteral("hidden"), drawn.hidden}};
    if (drawn.leftover)
        if (const auto beside =
                geom::wasteBeside(pointsOf(*drawn.leftover), whole, drawn.contours)) {
            waste = *beside;
            result.insert(QStringLiteral("leftover"), drawn.leftover->id);
        }
    const double clearance = arguments.number("clearance");
    bool isCancelled = false;
    const std::vector<geom::ChopLine> lines = geom::chopLines(
        drawn.contours, waste.area, waste.kept,
        {int(arguments.integer("per_x")), int(arguments.integer("per_y")), clearance},
        [&](double done) {
            isCancelled = isCancelled || !context.goesOn(done, QStringLiteral("Drawing lines"));
            return !isCancelled;
        });
    if (isCancelled)
        return CommandContext::cancelled();

    std::vector<Path> paths;
    Totals added;
    for (const geom::ChopLine& line : lines)
        for (const std::vector<geom::Vec2>& piece : line.pieces) {
            geom::ContourBuilder builder(piece.front());
            for (std::size_t i = 1; i < piece.size(); ++i)
                builder.lineTo(piece[i]);
            Path path;
            path.contours.push_back(*builder.open());
            added.segments += std::int64_t(path.contours.front().segments().size());
            paths.push_back(std::move(path));
        }
    added.objects = std::int64_t(paths.size()) - std::int64_t(drawn.before.size());
    for (const ObjectPtr& old : drawn.before)
        added.segments -= totals(*old).segments;
    if (const auto room = roomFor(project, added, "sheet"); !room)
        return room.error();

    std::vector<ObjectPtr> now = std::move(drawn.others);
    QJsonArray ids;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        Object made;
        if (i < drawn.before.size()) {
            const ObjectPtr& old = drawn.before[i];
            if (std::get<Path>(old->content) == paths[i]) {
                ids.append(old->id);
                now.push_back(old);
                continue;
            }
            made = *old;
        } else {
            const auto id = context.newId(IdKind::Object);
            if (!id)
                return id.error();
            made.id = id.value();
        }
        made.content = std::move(paths[i]);
        ids.append(made.id);
        now.push_back(std::make_shared<const Object>(std::move(made)));
    }
    result.insert(QStringLiteral("ids"), ids);
    result.insert(QStringLiteral("lines"), qint64(lines.size()));
    result.insert(QStringLiteral("interrupted"),
                  qint64(std::ranges::count_if(
                      lines, [](const geom::ChopLine& line) { return line.isInterrupted; })));
    result.insert(QStringLiteral("open_near"),
                  qint64(geom::openOnesNear(lines, drawn.contours, clearance)));
    result.insert(QStringLiteral("removed"),
                  qint64(drawn.before.size() - std::min(drawn.before.size(), paths.size())));

    if (own) {
        result.insert(QStringLiteral("layer"), own->id);
        const bool isThere = (own->visible || ids.isEmpty()) && now == own->objects;
        if (isThere)
            return result;
        if (own->locked)
            return refusal("locked", QStringLiteral("Layer %1 is locked.").arg(own->id),
                           QStringLiteral("Unlock it with layer.lock, or give it another name."),
                           "sheet");
        replaceLayer(project, edited(*own, [&](Layer& layer) {
                         layer.objects = std::move(now);
                         // Whoever asks for lines wants to see them.
                         layer.visible = layer.visible || !ids.isEmpty();
                     }));
        return result;
    }
    if (paths.empty())
        return result;
    auto layer = newLayer(context, kChopLayer, kLayerColour);
    if (!layer)
        return layer.error();
    result.insert(QStringLiteral("layer"), layer.value()->id);
    replaceSheet(project, edited(sheet, [&](Sheet& s) {
                     s.layers.push_back(
                         edited(*layer.value(), [&](Layer& l) { l.objects = std::move(now); }));
                 }));
    return result;
}

} // namespace

Command chopContourCommand() {
    Command command = declare(
        "path.chop-contour",
        "Draw lines between the parts of a sheet that cut the waste into pieces.",
        Command::Effect::Modifies,
        {Field::of(ValueType::Id, "sheet", "The sheet.").require(),
         Field::integer("per_x", "Lines side by side along X. Two make three columns.")
             .from(0.0)
             .upTo(kMostChops)
             .require(),
         Field::integer("per_y", "Lines one above the other along Y. One makes two rows.")
             .from(0.0)
             .upTo(kMostChops)
             .require(),
         Field::number("clearance", "No line comes nearer than this to any part.")
             .mm()
             .from(0.0)
             .require()},
        {Field::of(ValueType::Id, "ids", "The pieces of all lines.").many().require(),
         Field::of(ValueType::Id, "layer", "The layer that they are on."),
         Field::integer("lines", "How many lines there are, also those of which nothing is left.")
             .require(),
         Field::integer("interrupted",
                        "How many of them had to stop at a part, so that the waste may still hang "
                        "together there.")
             .require(),
         Field::integer("open_near",
                        "Open contours that a line crosses or comes nearer to than the clearance.")
             .require(),
         Field::integer("removed", "Pieces of an earlier call that are not needed any more.")
             .require(),
         Field::of(ValueType::Id, "leftover",
                   "The line of path.cut-leftover, if only the waste beside it was cut up."),
         Field::integer("hidden", "Objects on hidden layers, which do not count.").require()},
        chopContour);
    command.details = QStringLiteral(
        "Everything on visible layers counts, whatever is selected. A part is a closed contour "
        "that lies in no other one, with everything in it. Open contours are no parts. The size of "
        "the sheet is the usable area. Each line looks for a way near its place that keeps the "
        "clearance, in the middle between the parts on its two sides, and stops at a part only if "
        "there is no such way or a very long one. The lines are open paths on a layer named \"Chop "
        "Contour\", which is made if there is none. Every open path of straight lines on that "
        "layer is taken for a line of an earlier call and replaced, also one that was edited or "
        "drawn there by hand. To keep such a line, put it on another layer. What path.cut-leftover "
        "keeps is not cut up, "
        "as long as nothing is drawn in it. Refused with locked if the layer is locked and the "
        "lines would change.");
    return command;
}

} // namespace hobel::doc::detail
