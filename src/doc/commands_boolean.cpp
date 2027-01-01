// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include "geom/boolean.h"
#include "geom/compare.h"
#include "geom/offset.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>

namespace hobel::doc::detail {

void collectPaths(const ObjectPtr& object, std::vector<ObjectPtr>& paths) {
    if (const auto* group = std::get_if<Group>(&object->content)) {
        for (const ObjectPtr& child : group->children)
            collectPaths(child, paths);
    } else {
        paths.push_back(object);
    }
}

bool storable(geom::Vec2 p) {
    return geom::isExactlyAtMost(std::abs(p.x), kLargestCoordinate) &&
           geom::isExactlyAtMost(std::abs(p.y), kLargestCoordinate);
}

bool storable(const geom::Segment& segment) {
    if (!storable(segment.start()) || !storable(segment.end()))
        return false;
    // Control points are stored as they are, so they have to be in range too.
    return segment.kind() != geom::Segment::Kind::Cubic ||
           (storable(segment.control1()) && storable(segment.control2()));
}

Result<bool> storableContours(const std::vector<geom::Contour>& contours, const Id& id) {
    // Points first: from one that is no number the box can come out as anything.
    const auto isStorable = [](const geom::Contour& contour) {
        const geom::Bounds bounds = contour.bounds();
        return std::ranges::all_of(contour.segments(),
                                   [](const geom::Segment& s) { return storable(s); }) &&
               (bounds.empty() || (storable(bounds.min) && storable(bounds.max)));
    };
    if (!std::ranges::all_of(contours, isStorable))
        return refusal("out_of_range",
                       QStringLiteral("Object %1 would reach beyond %2 mm from the origin, the "
                                      "largest coordinate a project can store.")
                           .arg(id)
                           .arg(kLargestCoordinate),
                       {}, "objects");
    return true;
}

Result<ObjectPtr> withPaths(const ObjectPtr& object, const PathEdit& make) {
    if (const auto* group = std::get_if<Group>(&object->content)) {
        Group changed;
        for (const ObjectPtr& child : group->children) {
            auto made = withPaths(child, make);
            if (!made)
                return made;
            if (made.value())
                changed.children.push_back(std::move(made).value());
        }
        if (changed.children == group->children)
            return object;
        if (changed.children.empty())
            return ObjectPtr();
        changed.children.shrink_to_fit(); // undo keeps it
        auto copy = std::make_shared<Object>(*object);
        copy->content = std::move(changed);
        return ObjectPtr(std::move(copy));
    }
    auto contours = make(*object);
    if (!contours)
        return contours.error();
    if (!contours.value())
        return object;
    if (contours.value()->empty())
        return ObjectPtr();
    if (const auto fits = storableContours(*contours.value(), object->id); !fits)
        return fits.error();
    auto copy = std::make_shared<Object>(*object);
    copy->content = Path{*std::move(contours).value(), {}, {}, {}};
    return ObjectPtr(std::move(copy));
}

namespace {

using geom::BooleanOperation;
using geom::Contour;
using geom::FillRule;
using geom::Region;

constexpr auto kModifies = Command::Effect::Modifies;

Error notComputable(const char* argument) {
    return refusal("not_computable",
                   QStringLiteral("No sound outline could be made from these shapes."),
                   QStringLiteral("Take fewer of them at once, move them closer to the origin, or "
                                  "move one of them a little if edges nearly coincide."),
                   argument);
}

Error noOutlineAt(double distance) {
    return refusal(
        "not_computable",
        QStringLiteral("No sound outline could be made at %1 mm from these shapes.").arg(distance),
        QStringLiteral("Take a smaller distance or fewer shapes at once, move them closer to the "
                       "origin, or move one of them a little if edges nearly coincide."),
        "distance");
}

// What is thinner than can be cut, in an area that is merged.
enum class Thin {
    Dropped, // the area has no overlaps then, and means the same under both rules
    Kept     // only for geom::offset, which merges what it is given and keeps away from it
};

// The area the objects cover together, each path by itself with the even-odd rule. Open contours
// are refused, or put into `lines` if it is given.
Result<Region> areaOf(Work& work, Stretch stretch, const std::vector<ObjectPtr>& objects,
                      const char* argument, Thin thin = Thin::Dropped,
                      std::vector<Contour>* lines = nullptr) {
    std::vector<ObjectPtr> paths;
    for (const ObjectPtr& object : objects)
        collectPaths(object, paths);
    // Each by itself, then all of them together.
    const Stretch alone = paths.size() > 1 ? stretch.part(0.0, 0.4) : stretch;
    Region all{{}, FillRule::NonZero};
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const ObjectPtr& object = paths[i];
        const Stretch here = alone.step(i, paths.size());
        if (!work.goesOn(here.from))
            return CommandContext::cancelled();
        std::vector<Contour> closed;
        for (const Contour& contour : std::get<Path>(object->content).contours)
            if (contour.closed())
                closed.push_back(contour);
            else if (lines)
                lines->push_back(contour);
            else
                return refusal("open_contour",
                               QStringLiteral("Object %1 has an open contour, which has no inside.")
                                   .arg(object->id),
                               QStringLiteral("Close it, or leave it out by adding the term "
                                              "\"closed\" to the selector."),
                               argument);
        if (thin == Thin::Kept && paths.size() == 1)
            return Region{std::move(closed), FillRule::EvenOdd};
        std::vector<Contour> slivers;
        const Region drawn{std::move(closed), FillRule::EvenOdd};
        auto merged = thin == Thin::Kept ? geom::mergeOverlaps(drawn, slivers, work.during(here))
                                         : geom::mergeOverlaps(drawn, work.during(here));
        if (!merged)
            return work.failed(notComputable(argument));
        std::ranges::move(*merged, std::back_inserter(all.contours));
        std::ranges::move(slivers, std::back_inserter(all.contours));
    }
    // Each path now winds once around what it covers and never backwards, so what the sum winds
    // around at all is what any of them covers.
    if (paths.size() > 1 && thin == Thin::Dropped) {
        auto merged = geom::mergeOverlaps(all, work.during(stretch.part(0.4, 1.0)));
        if (!merged)
            return work.failed(notComputable(argument));
        all.contours = *std::move(merged);
    }
    return all;
}

Error nothingChosen(const char* argument) {
    return refusal("not_found", QStringLiteral("The selector names no objects."), {}, argument);
}

// Refused with other_sheet unless all are on one sheet.
Result<bool> onOneSheet(const std::vector<ObjectPlace>& places, const Sheet& sheet,
                        const char* argument) {
    for (const ObjectPlace& place : places)
        if (place.sheet != &sheet)
            return refusal("other_sheet",
                           QStringLiteral("Object %1 is on sheet %2, and others are on sheet %3.")
                               .arg(place.object->id, place.sheet->id, sheet.id),
                           QStringLiteral("Take the objects of one sheet, for example by adding "
                                          "\"sheet=%1\".")
                               .arg(sheet.id),
                           argument);
    return true;
}

std::vector<ObjectPtr> objectsOf(const std::vector<ObjectPlace>& places) {
    std::vector<ObjectPtr> all;
    for (const ObjectPlace& place : places)
        all.push_back(place.object);
    return all;
}

std::size_t pathsIn(const ObjectPtr& object) {
    std::vector<ObjectPtr> paths;
    collectPaths(object, paths);
    return paths.size();
}

std::int64_t segmentsOf(const std::vector<Contour>& contours) {
    std::int64_t count = 0;
    for (const Contour& contour : contours)
        count += std::int64_t(contour.segments().size());
    return count;
}

// Makes the lowest object this path and removes the others.
Result<QJsonObject> mergeInto(CommandContext& context, const std::vector<ObjectPlace>& places,
                              std::vector<Contour> contours) {
    const ObjectPtr lowest = places.front().object;
    if (contours.empty())
        return refusal("nothing_left", QStringLiteral("These objects would leave no area."), {},
                       "objects");
    if (const auto fits = storableContours(contours, lowest->id); !fits)
        return fits.error();
    std::int64_t before = 0;
    for (const ObjectPlace& place : places)
        before += totals(*place.object).segments;
    if (const auto room = roomFor(context.project(), {0, segmentsOf(contours) - before}, "objects");
        !room)
        return room.error();
    auto merged = std::make_shared<Object>(*lowest);
    merged->content = Path{std::move(contours), {}, {}, {}};
    Replacements by;
    by.reserve(qsizetype(places.size()));
    for (const ObjectPlace& place : places)
        by.insert(place.object->id, {});
    by.insert(lowest->id, {std::move(merged)});
    replaceObjects(context.project(), by);
    return QJsonObject{{QStringLiteral("id"), lowest->id}};
}

Result<QJsonObject> unite(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    if (places.value().empty())
        return nothingChosen("objects");
    if (const auto one = onOneSheet(places.value(), *places.value().front().sheet, "objects"); !one)
        return one.error();
    Work work(context, QStringLiteral("Merging"));
    auto area = areaOf(work, {}, objectsOf(places.value()), "objects");
    if (!area)
        return area.error();
    return mergeInto(context, places.value(), std::move(area).value().contours);
}

Result<QJsonObject> intersect(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    if (places.value().size() < 2)
        return refusal("out_of_range",
                       QStringLiteral("The selector names %1 of the at least 2 objects this needs.")
                           .arg(places.value().size()),
                       {}, "objects");
    if (const auto one = onOneSheet(places.value(), *places.value().front().sheet, "objects"); !one)
        return one.error();
    Work work(context, QStringLiteral("Intersecting"));
    Region common;
    for (std::size_t i = 0; i < places.value().size(); ++i) {
        const Stretch here = Stretch().step(i, places.value().size());
        auto area = areaOf(work, here.part(0.0, 0.5), {places.value()[i].object}, "objects");
        if (!area)
            return area.error();
        if (i == 0) {
            common = std::move(area).value();
            continue;
        }
        auto smaller = geom::combine(BooleanOperation::Intersection, common, area.value(),
                                     work.during(here.part(0.5, 1.0)));
        if (!smaller)
            return work.failed(notComputable("objects"));
        common.contours = *std::move(smaller);
    }
    return mergeInto(context, places.value(), std::move(common.contours));
}

geom::Bounds boundsOf(const std::vector<Contour>& contours) {
    geom::Bounds all;
    for (const Contour& contour : contours)
        all.include(contour.bounds());
    return all;
}

// The contours of an area that can matter for an object: one whose box does not reach the
// object winds round none of its points. With all of them for every object, many small parts
// and as many cutters would take hours.
class NearContours {
public:
    explicit NearContours(const Region& area) : m_rule(area.rule) {
        for (const Contour& contour : area.contours) {
            const geom::Bounds box = contour.bounds();
            m_widest = std::max(m_widest, box.width());
            m_contours.push_back({box, &contour});
        }
        std::stable_sort(m_contours.begin(), m_contours.end(),
                         [](const Boxed& a, const Boxed& b) { return a.box.min.x < b.box.min.x; });
    }

    Region at(const geom::Bounds& box) const {
        Region reaching{{}, m_rule};
        if (box.empty())
            return reaching;
        const double apart = geom::tol::kJoinGap;
        auto next = std::lower_bound(
            m_contours.begin(), m_contours.end(), box.min.x - apart - m_widest,
            [](const Boxed& contour, double left) { return contour.box.min.x < left; });
        for (; next != m_contours.end() && geom::isAtMost(next->box.min.x, box.max.x, apart);
             ++next)
            if (!geom::areApart(next->box, box, apart))
                reaching.contours.push_back(*next->contour);
        return reaching;
    }

private:
    struct Boxed {
        geom::Bounds box;
        const Contour* contour;
    };
    std::vector<Boxed> m_contours; // from left to right
    double m_widest = 0.0;
    FillRule m_rule;
};

Result<QJsonObject> subtract(CommandContext& context, const Arguments& arguments) {
    const bool keep = arguments.boolean("keep_cutters");
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    const auto cutters = keep ? chosenObjects(context, arguments, "cutters")
                              : editableObjects(context, arguments, "cutters");
    if (!cutters)
        return cutters.error();
    if (places.value().empty())
        return nothingChosen("objects");
    if (cutters.value().empty())
        return nothingChosen("cutters");
    const Sheet& sheet = *places.value().front().sheet;
    for (const auto& [chosen, name] :
         {std::pair{&places.value(), "objects"}, std::pair{&cutters.value(), "cutters"}})
        if (const auto one = onOneSheet(*chosen, sheet, name); !one)
            return one.error();
    for (const ObjectPlace& cutter : cutters.value())
        for (const ObjectPlace& place : places.value())
            if (cutter.object == place.object)
                return refusal(
                    "out_of_range",
                    QStringLiteral("Object %1 cannot be cut by itself.").arg(cutter.object->id),
                    QStringLiteral("Name it in objects or in cutters, not in both."), "cutters");

    Work work(context, QStringLiteral("Subtracting"));
    const auto taken = areaOf(work, {0.0, 0.3}, objectsOf(cutters.value()), "cutters");
    if (!taken)
        return taken.error();
    const NearContours cutting(taken.value());
    std::int64_t more = 0;
    Replacements by;
    qint64 changed = 0;
    qint64 removed = 0;
    for (std::size_t i = 0; i < places.value().size(); ++i) {
        const ObjectPlace& place = places.value()[i];
        const Stretch whole = Stretch{0.3, 1.0}.step(i, places.value().size());
        const std::size_t paths = pathsIn(place.object);
        std::size_t path = 0;
        auto made = withPaths(
            place.object, [&](const Object& object) -> Result<std::optional<std::vector<Contour>>> {
                const Stretch here = whole.step(path++, paths);
                const auto area = areaOf(work, here.part(0.0, 0.3),
                                         {std::make_shared<const Object>(object)}, "objects");
                if (!area)
                    return area.error();
                // One the cutters do not reach stays as it is, a live shape included.
                const Region reaching = cutting.at(boundsOf(area.value().contours));
                if (reaching.contours.empty())
                    return std::optional<std::vector<Contour>>();
                const auto shared = geom::combine(BooleanOperation::Intersection, area.value(),
                                                  reaching, work.during(here.part(0.3, 0.6)));
                if (!shared)
                    return work.failed(notComputable("objects"));
                if (shared->empty())
                    return std::optional<std::vector<Contour>>();
                auto left = geom::combine(BooleanOperation::Difference, area.value(), reaching,
                                          work.during(here.part(0.6, 1.0)));
                if (!left)
                    return work.failed(notComputable("objects"));
                more += segmentsOf(*left) - segmentsOf(std::get<Path>(object.content).contours);
                return left;
            });
        if (!made)
            return made.error();
        if (made.value() == place.object)
            continue;
        if (made.value()) {
            by.insert(place.object->id, {std::move(made).value()});
            ++changed;
        } else {
            by.insert(place.object->id, {});
            ++removed;
        }
    }
    if (const auto room = roomFor(context.project(), {0, more}, "objects"); !room)
        return room.error();
    if (!keep)
        for (const ObjectPlace& cutter : cutters.value())
            by.insert(cutter.object->id, {});
    replaceObjects(context.project(), by);
    return QJsonObject{{QStringLiteral("cut"), changed}, {QStringLiteral("removed"), removed}};
}

// The new paths beside open contours, one for each side or for the outline. Empty ones where
// nothing is left.
Result<std::vector<std::vector<Contour>>> besideLines(Work& work, Stretch stretch,
                                                      const std::vector<Contour>& lines,
                                                      double distance, geom::OffsetCorners corners,
                                                      const Arguments& arguments) {
    const QString wanted = arguments.text("lines");
    std::vector<std::vector<Contour>> paths;
    if (wanted == u"outline") {
        const auto ends =
            arguments.text("ends") == u"flat" ? geom::LineEnds::Flat : geom::LineEnds::Round;
        auto outline = geom::outlineOf(lines, distance, corners, ends, work.during(stretch));
        if (!outline)
            return work.failed(noOutlineAt(distance));
        paths.push_back(*std::move(outline));
        return paths;
    }
    for (const auto& [side, name] :
         {std::pair{geom::LineSide::Left, u"left"}, std::pair{geom::LineSide::Right, u"right"}}) {
        if (wanted != u"both" && wanted != name)
            continue;
        const Stretch whole =
            wanted == u"both" ? stretch.step(side == geom::LineSide::Right ? 1 : 0, 2) : stretch;
        std::vector<Contour>& path = paths.emplace_back();
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const Stretch here = whole.step(i, lines.size());
            if (!work.goesOn(here.from))
                return CommandContext::cancelled();
            auto parts = geom::parallel(lines[i], distance, side, corners, work.during(here));
            if (!parts)
                return work.failed(noOutlineAt(distance));
            std::ranges::move(*parts, std::back_inserter(path));
        }
    }
    return paths;
}

Result<QJsonObject> offsetObjects(CommandContext& context, const Arguments& arguments) {
    const double distance = arguments.number("distance");
    const QString side = arguments.has("side") ? arguments.text("side") : QString();
    const QString wanted = arguments.text("corners");
    const auto corners = wanted == u"sharp"   ? geom::OffsetCorners::Sharp
                         : wanted == u"bevel" ? geom::OffsetCorners::Bevel
                                              : geom::OffsetCorners::Round;
    // The new paths go next to the old ones.
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    if (geom::isNothing(std::abs(distance)))
        return refusal("out_of_range",
                       QStringLiteral("The distance has to be more than %1 mm, in or out.")
                           .arg(geom::tol::kSamePoint),
                       {}, "distance");
    // Below 0 it would say the side a second time, and not always the same one.
    if (!side.isEmpty() && distance < 0.0)
        return refusal("out_of_range",
                       QStringLiteral("Together with a side the distance has to be above 0."), {},
                       "distance");
    std::vector<double> distances{side == u"inwards" ? -distance : distance};
    if (side == u"both")
        distances.push_back(-distance);
    std::vector<std::vector<ObjectPtr>> made;
    QJsonArray ids, vanished;
    Totals adding;
    Work work(context, QStringLiteral("Offsetting"));
    for (std::size_t i = 0; i < places.value().size(); ++i) {
        const ObjectPlace& place = places.value()[i];
        const Stretch whole = Stretch().step(i, places.value().size());
        made.emplace_back();
        std::vector<Contour> lines;
        const auto area = areaOf(work, whole.part(0.0, 0.2), {place.object}, "objects", Thin::Kept,
                                 arguments.has("lines") ? &lines : nullptr);
        if (!area) {
            Error error = area.error();
            // Whoever wants a line moved is not helped by closing it.
            if (error.code == u"open_contour")
                error.hint = QStringLiteral(
                    "Say with \"lines\" on which side of it the new line goes, or \"outline\" for "
                    "one around it. Or leave it out by adding the term \"closed\" to the "
                    "selector.");
            return error;
        }
        std::vector<std::vector<Contour>> paths;
        const bool hasArea = lines.empty() || !area.value().contours.empty();
        // What there is only one of takes the rest of the time.
        const double split = lines.empty() ? 1.0 : hasArea ? 0.6 : 0.2;
        if (hasArea) {
            for (std::size_t k = 0; k < distances.size(); ++k) {
                auto contours =
                    geom::offset(area.value(), distances[k], corners,
                                 work.during(whole.part(0.2, split).step(k, distances.size())));
                if (!contours) {
                    // Another distance does not help with an area that is not clear by itself.
                    const bool isClear =
                        geom::mergeOverlaps(area.value(), work.during(whole.part(0.2, split)))
                            .has_value();
                    return work.failed(isClear ? noOutlineAt(distance) : notComputable("objects"));
                }
                paths.push_back(*std::move(contours));
            }
        }
        if (!lines.empty()) {
            auto beside = besideLines(work, whole.part(split, 1.0), lines, std::abs(distance),
                                      corners, arguments);
            if (!beside)
                return beside.error();
            std::ranges::move(beside.value(), std::back_inserter(paths));
        }
        bool isMissing = false;
        for (std::vector<Contour>& contours : paths) {
            if (contours.empty()) {
                isMissing = true;
                continue;
            }
            if (const auto fits = storableContours(contours, place.object->id); !fits)
                return fits.error();
            const auto id = context.newId(IdKind::Object);
            if (!id)
                return id.error();
            adding.objects += 1;
            adding.segments += segmentsOf(contours);
            made.back().push_back(std::make_shared<const Object>(
                Object{id.value(), Path{std::move(contours), {}, {}, {}}, {}}));
            ids.append(id.value());
        }
        if (isMissing)
            vanished.append(place.object->id);
    }
    if (const auto room = roomFor(context.project(), adding, "objects"); !room)
        return room.error();
    insertAbove(context.project(), places.value(), std::move(made));
    return QJsonObject{{QStringLiteral("ids"), ids}, {QStringLiteral("vanished"), vanished}};
}

} // namespace

std::vector<Command> booleanCommands() {
    const auto withDetails = [](Command command, const char* details) {
        command.details = QString::fromUtf8(details);
        return command;
    };
    const Field merged = Field::of(ValueType::Id, "id", "The path they became.").require();

    std::vector<Command> all;
    all.push_back(withDetails(
        declare("boolean.union", "Merge objects into one path that covers what any of them covers.",
                kModifies, {objectsField()}, {merged}, unite),
        "The result takes the id and the place of the lowest object, and the others go. It is an "
        "ordinary path; edges that nothing cuts stay as they were, arcs included. Overlaps inside "
        "one object are filled as they are drawn, even-odd. A group counts as everything in it. "
        "Refused with open_contour if a contour is open, with other_sheet if the objects are on "
        "several sheets, with nothing_left if they cover no area, and with locked if one is on a "
        "locked layer."));
    all.push_back(withDetails(
        declare("boolean.intersect", "Keep only the area that all the objects have in common.",
                kModifies, {objectsField()}, {merged}, intersect),
        "Needs two objects or more, and a group counts as one. The result takes the id and the "
        "place of the lowest object, and the others go. Refused with nothing_left if they have "
        "no area in common, and otherwise as boolean.union."));
    all.push_back(withDetails(
        declare("boolean.subtract", "Cut the area of some objects out of others.", kModifies,
                {objectsField(),
                 Field::of(ValueType::Selector, "cutters", "The objects whose area is taken away.")
                     .require(),
                 Field::boolean("keep_cutters", "Leave the cutters where they are.").orElse(false)},
                {Field::integer("cut", "How many top-level objects lost only a part.").require(),
                 Field::integer("removed", "How many others went, with nothing left.").require()},
                subtract),
        "Each object keeps its id and its place, and groups stay groups. One the cutters do not "
        "reach stays as it is. The cutters are removed unless keep_cutters is given; then they "
        "may be on a locked layer. Refused with open_contour if a contour is open, with "
        "other_sheet if the objects are on several sheets, and with locked if something would "
        "change on a locked layer."));
    all.push_back(withDetails(
        declare(
            "path.offset", "Draw outlines at a distance around or inside objects.", kModifies,
            {objectsField(),
             Field::number("distance",
                           "How far out, or inwards if it is negative. Above 0 if side is given.")
                 .mm()
                 .require(),
             Field::choice(
                 "side", "Where the new outline goes. Without it the sign of distance says it.",
                 {QStringLiteral("inwards"), QStringLiteral("outwards"), QStringLiteral("both")}),
             Field::choice(
                 "corners",
                 "What becomes of corners that move away from their edges: outer ones on "
                 "the way out, inner ones on the way in.",
                 {QStringLiteral("round"), QStringLiteral("sharp"), QStringLiteral("bevel")})
                 .orElse(QStringLiteral("round")),
             Field::choice("lines",
                           "What open contours get: a parallel line to their left or right, seen "
                           "from their start, one on both sides, or an outline around them. "
                           "Without it they are refused.",
                           {QStringLiteral("left"), QStringLiteral("right"), QStringLiteral("both"),
                            QStringLiteral("outline")}),
             Field::choice("ends", "The ends of the outline around open contours.",
                           {QStringLiteral("round"), QStringLiteral("flat")})
                 .orElse(QStringLiteral("round"))},
            {Field::of(ValueType::Id, "ids", "The new paths, in document order.").many().require(),
             Field::of(ValueType::Id, "vanished",
                       "The objects too narrow to leave anything at that distance, with both "
                       "sides on one of them.")
                 .many()
                 .require()},
            offsetObjects),
        "Each object gets one new path directly above it and stays as it is, with both sides two: "
        "the outer one and above that the inner one. Holes shrink when the shape grows. Round "
        "corners are arcs, as a round cutter leaves them. Sharp ones are where the moved edges "
        "meet, an arc or a curve going straight on from its end; one that would be more than 10 "
        "times the distance from the old corner is cut off there. Bevelled ones are a line "
        "between the ends of the moved edges. Arcs stay arcs. A group counts as one area. "
        "The open contours of an object are moved by themselves, each into one path for a side, "
        "the left one first, and all of them into one outline. The sign of distance and side do "
        "not matter to them. A parallel line stays at the distance from its whole contour: what "
        "would be nearer to another place of it is left out, so it can be in several parts. "
        "Refused with open_contour if a contour is open and lines is not given, "
        "and with locked if an object is on a locked layer."));
    return all;
}

} // namespace hobel::doc::detail
