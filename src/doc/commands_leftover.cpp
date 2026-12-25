// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "geom/leftover.h"

#include <algorithm>
#include <utility>
#include <variant>

namespace hobel::doc::detail {
namespace {

// The layer is known by this name, so that a second run finds the line of the first one.
constexpr QLatin1StringView kLayerName("Cut Leftover");
constexpr Colour kLayerColour{0, 128, 96};

// Whether this command can have drawn it: one line, or two with a right angle between them.
// Anything else that somebody put on the layer is theirs.
bool isOwnLine(const Object& object) {
    const Path* path = std::get_if<Path>(&object.content);
    if (!path || !std::holds_alternative<std::monostate>(path->live) || path->contours.size() != 1)
        return false;
    const geom::Contour& contour = path->contours.front();
    const auto& segments = contour.segments();
    if (contour.closed() || segments.size() > 2)
        return false;
    const auto isLevel = [](const geom::Segment& s) { return s.start().y == s.end().y; };
    const auto isUpright = [](const geom::Segment& s) { return s.start().x == s.end().x; };
    if (!std::ranges::all_of(segments, [&](const geom::Segment& s) {
            return s.kind() == geom::Segment::Kind::Line && isLevel(s) != isUpright(s);
        }))
        return false;
    return segments.size() == 1 || isLevel(segments[0]) != isLevel(segments[1]);
}

QJsonArray sides(const geom::Bounds& box) {
    return {box.width(), box.height()};
}

Result<QJsonObject> cutLeftover(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto found = sheetArgument(project, arguments, "sheet");
    if (!found)
        return found.error();
    const Sheet& sheet = *found.value();

    const Layer* own = nullptr;
    ObjectPtr before;              // the line of an earlier call
    std::vector<ObjectPtr> others; // on the same layer
    std::vector<geom::Contour> drawn;
    qint64 hidden = 0;
    for (const LayerPtr& layer : sheet.layers) {
        const bool isOwn = !own && layer->name == kLayerName;
        if (isOwn)
            own = layer.get();
        for (const ObjectPtr& object : layer->objects) {
            if (isOwn && isOwnLine(*object)) {
                if (!before)
                    before = object;
                continue;
            }
            if (isOwn)
                others.push_back(object);
            // The layer of the line is shown with it, so what else is on it counts in any case.
            if (!layer->visible && !isOwn) {
                ++hidden;
                continue;
            }
            eachPath(*object, [&](const Object&, const Path& path) {
                drawn.insert(drawn.end(), path.contours.begin(), path.contours.end());
            });
        }
    }

    const geom::Leftovers all = geom::leftovers(
        drawn, {{0.0, 0.0}, {sheet.size.width, sheet.size.height}}, arguments.number("distance"));
    const bool mayTurn = arguments.boolean("allow_corner");
    const auto& best = mayTurn && all.cornered ? all.cornered : all.straight;
    QJsonObject result{{QStringLiteral("all_free"), all.isAllFree},
                       {QStringLiteral("hidden"), hidden}};
    if (all.cornered && !mayTurn)
        result.insert(QStringLiteral("with_corner"), sides(all.cornered->kept));
    const auto locked = [&] {
        return refusal("locked", QStringLiteral("Layer %1 is locked.").arg(own->id),
                       QStringLiteral("Unlock it with layer.lock, or give it another name."),
                       "sheet");
    };
    if (!best) {
        // Nothing is drawn, so the layer stays hidden with what may be in the way.
        if (own && !own->visible && !others.empty() && !all.isAllFree)
            result.insert(QStringLiteral("unseen"), qint64(others.size()));
        // The old line would be taken for one that still keeps its distance.
        if (before) {
            if (own->locked)
                return locked();
            result.insert(QStringLiteral("removed"), before->id);
            replaceLayer(project,
                         edited(*own, [&](Layer& layer) { layer.objects = std::move(others); }));
        }
        return result;
    }

    geom::ContourBuilder line(best->line.front());
    for (std::size_t i = 1; i < best->line.size(); ++i)
        line.lineTo(best->line[i]);
    Path path;
    path.contours.push_back(*line.open());
    const bool isThere = before && own->visible && others.size() + 1 == own->objects.size() &&
                         std::get<Path>(before->content) == path;
    if (own && own->locked && !isThere)
        return locked();
    const auto pieces = [](const Path& of) {
        return qint64(of.contours.front().segments().size());
    };
    // Also an earlier line can get longer by a piece.
    const Totals added{before ? 0 : 1,
                       pieces(path) - (before ? pieces(std::get<Path>(before->content)) : 0)};
    if (added.objects > 0 || added.segments > 0)
        if (const auto room = roomFor(project, added, "sheet"); !room)
            return room.error();
    Object made;
    if (before) {
        made = *before;
    } else {
        const auto id = context.newId(IdKind::Object);
        if (!id)
            return id.error();
        made.id = id.value();
    }
    made.content = std::move(path);
    result.insert(QStringLiteral("id"), made.id);
    result.insert(QStringLiteral("kept"), sides(best->kept));
    result.insert(QStringLiteral("at"), json(best->kept.min));
    others.push_back(std::make_shared<const Object>(std::move(made)));

    if (own) {
        result.insert(QStringLiteral("layer"), own->id);
        if (isThere)
            return result;
        replaceLayer(project, edited(*own, [&](Layer& layer) {
                         layer.objects = std::move(others);
                         layer.visible = true; // whoever asks for a line wants to see it
                     }));
        return result;
    }
    auto layer = newLayer(context, kLayerName, kLayerColour);
    if (!layer)
        return layer.error();
    result.insert(QStringLiteral("layer"), layer.value()->id);
    replaceSheet(project, edited(sheet, [&](Sheet& s) {
                     s.layers.push_back(
                         edited(*layer.value(), [&](Layer& l) { l.objects = std::move(others); }));
                 }));
    return result;
}

} // namespace

Command cutLeftoverCommand() {
    Command command = declare(
        "path.cut-leftover", "Draw the line that cuts the largest unused rectangle off a sheet.",
        Command::Effect::Modifies,
        {Field::of(ValueType::Id, "sheet", "The sheet.").require(),
         Field::number("distance", "The line stays at least this far from everything drawn.")
             .mm()
             .from(0.0)
             .require(),
         Field::boolean("allow_corner",
                        "Allow one right angle in the line, if that keeps a larger rectangle.")
             .orElse(false)},
        {Field::of(ValueType::Id, "id", "The line. Left out if there is no such rectangle."),
         Field::of(ValueType::Id, "layer", "The layer that it is on."),
         Field::of(ValueType::Size, "kept",
                   "The rectangle that stays, up to the line. The cutter takes its part of it.")
             .mm(),
         Field::of(ValueType::Point, "at", "Its lower left corner.").mm(),
         Field::of(ValueType::Size, "with_corner",
                   "What a line with a corner would keep, if that is more and not allowed.")
             .mm(),
         Field::of(ValueType::Id, "removed",
                   "The line of an earlier call, if no line is drawn any more: there is no such "
                   "rectangle, or nothing has to be cut off."),
         Field::boolean("all_free", "Whether nothing on the sheet has to be cut off.").require(),
         Field::integer("hidden", "Objects on hidden layers, which do not count.").require(),
         Field::integer("unseen",
                        "Objects of others on the layer of the line, which count, if there is no "
                        "such rectangle and the layer stays hidden.")},
        cutLeftover);
    command.details = QStringLiteral(
        "Everything on visible layers counts, whatever is selected, and the size of the sheet is "
        "the usable area. The line is straight and runs along X or Y from one edge of the sheet to "
        "the opposite one, or with allow_corner to the one beside it. It is an open path on a "
        "layer named \"Cut Leftover\", which is made if there is none. A line that an earlier call "
        "drew there does not count as drawn, and is changed, or removed if no line is drawn "
        "any more. Anything else on that layer counts, even if it is hidden, as the layer is shown "
        "with the line. The distance is measured along X and Y. Refused with "
        "locked if that layer is locked and the line would change.");
    return command;
}

} // namespace hobel::doc::detail
