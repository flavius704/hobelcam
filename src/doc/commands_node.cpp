// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/counted.h"
#include "geom/compare.h"
#include "geom/nodes.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <iterator>
#include <limits>

namespace hobel::doc::detail {

namespace {

using geom::Chosen;
using geom::Contour;
using geom::NodeSide;
using geom::NodeType;
using geom::Segment;
using geom::Vec2;

constexpr auto kReads = Command::Effect::Reads;
constexpr auto kModifies = Command::Effect::Modifies;
constexpr double kUsualRadius = 1.0; // mm, as for the commands that cut paths
// Of numbers in one call, so that a message stays far below the protocol's limit.
constexpr qsizetype kMostNumbers = 100000;

bool contains(const Object& object, const Id& id) {
    if (object.id == id)
        return true;
    const auto* group = std::get_if<Group>(&object.content);
    return group && std::ranges::any_of(group->children, [&](const ObjectPtr& child) {
               return contains(*child, id);
           });
}

// Gives the path these contours, or takes it away if there are none, with every group that is
// then empty. A path whose contours are the same stays, a live shape with its parameters.
// Returns the id and how many nodes there are now. Errors name `argument`.
Result<QJsonObject> replaceContours(CommandContext& context, const ObjectPlace& path,
                                    const std::vector<Contour>& contours, const char* argument) {
    const Id& id = path.object->id;
    qint64 nodes = 0;
    for (const Contour& contour : contours)
        nodes += qint64(geom::nodeCount(contour));
    const QJsonObject result{{QStringLiteral("id"), id}, {QStringLiteral("nodes"), nodes}};
    if (contours == contoursOf(*path.object))
        return result;

    const auto name = [&](Error error) {
        error.argument = QString::fromLatin1(argument);
        return error;
    };
    const auto& objects = path.layer->objects;
    const auto top = std::ranges::find_if(
        objects, [&](const ObjectPtr& object) { return contains(*object, id); });
    auto made = withPaths(*top, [&](const Object& object) {
        return Result(object.id == id ? std::optional(contours) : std::nullopt);
    });
    if (!made)
        return name(made.error());
    Results results(1);
    if (made.value())
        results.front().push_back(std::move(made).value());
    const std::vector<ObjectPlace> places{
        {path.sheet, path.layer, nullptr, *top, std::size_t(top - objects.begin())}};
    if (const auto put = putBack(context, places, std::move(results)); !put)
        return name(put.error());
    return result;
}

Error nothingLeft(const Id& id, const char* argument) {
    return refusal("degenerate", QStringLiteral("Nothing would be left of object %1.").arg(id),
                   QStringLiteral("To remove it, use arrange.delete."), argument);
}

// ---- Reading

const char* nameOf(NodeType type) {
    switch (type) {
    case NodeType::End:
        return "end";
    case NodeType::Corner:
        return "corner";
    case NodeType::Smooth:
        return "smooth";
    case NodeType::Symmetric:
        break;
    }
    return "symmetric";
}

Result<QJsonObject> list(CommandContext& context, const Arguments& arguments) {
    const auto path = namedPath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const std::vector<Contour>& contours = contoursOf(object);
    const Counted nodes = nodesIn(object);
    const Counted segments = segmentsIn(object);
    const auto page = pageOf(arguments, nodes.total());
    if (!page)
        return page.error();
    QJsonArray items;
    for (std::size_t c = 0; c < contours.size(); ++c) {
        const std::size_t first = nodes.first(c);
        // Skip whole contours outside the page, so that a late page costs little.
        if (first >= page.value().end || first + geom::nodeCount(contours[c]) <= page.value().begin)
            continue;
        const std::vector<geom::Node> all = geom::nodesOf(contours[c]);
        for (std::size_t i = 0; i < all.size(); ++i) {
            if (first + i < page.value().begin || first + i >= page.value().end)
                continue;
            const geom::Node& node = all[i];
            QJsonObject item{{QStringLiteral("node"), qint64(first + i)},
                             {QStringLiteral("contour"), qint64(c)},
                             {QStringLiteral("closed"), contours[c].closed()},
                             {QStringLiteral("at"), json(node.at)},
                             {QStringLiteral("type"), QString::fromLatin1(nameOf(node.type))}};
            if (i < contours[c].segments().size())
                item.insert(QStringLiteral("segment"), qint64(segments.first(c) + i));
            if (node.in)
                item.insert(QStringLiteral("in"), json(*node.in));
            if (node.out)
                item.insert(QStringLiteral("out"), json(*node.out));
            items.append(item);
        }
    }
    return pageJson(page.value(), nodes.total(), "nodes", items);
}

// ---- Changing nodes

// Changes each contour that has some of the numbers `argument` names. `change` returns nothing
// for a contour that goes.
using ContourEdit =
    std::function<std::optional<Contour>(std::size_t index, const Contour&, const Chosen&)>;
Result<std::vector<Contour>> changed(const Object& path, const Counted& counted,
                                     const Arguments& arguments, const char* argument,
                                     const ContourEdit& change) {
    const auto chosen = counted.chosen(arguments, argument);
    if (!chosen)
        return chosen.error();
    const std::vector<Contour>& before = contoursOf(path);
    std::vector<Contour> after;
    for (std::size_t c = 0; c < before.size(); ++c) {
        if (chosen.value()[c].empty())
            after.push_back(before[c]);
        else if (auto made = change(c, before[c], chosen.value()[c]))
            after.push_back(*std::move(made));
    }
    return after;
}

Result<QJsonObject> move(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const Vec2 by = arguments.pair("by");
    // Farther than from one end of what can be stored to the other. The sum with a place could be
    // too large for a number, and such a contour must not be taken for one that is gone.
    if (!storable(by * 0.5))
        return refusal("out_of_range",
                       QStringLiteral("Object %1 would reach beyond %2 mm from the origin, the "
                                      "largest coordinate a project can store.")
                           .arg(object.id)
                           .arg(kLargestCoordinate),
                       {}, "by");
    const auto contours = changed(object, nodesIn(object), arguments, "nodes",
                                  [&](std::size_t, const Contour& contour, const Chosen& chosen) {
                                      return geom::moveNodes(contour, chosen, by);
                                  });
    if (!contours)
        return contours.error();
    if (contours.value().empty())
        return nothingLeft(object.id, "by");
    return replaceContours(context, path.value(), contours.value(), "by");
}

Result<QJsonObject> moveHandle(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const qint64 number = arguments.integer("node");
    const auto place = nodesIn(object).place(number, "node");
    if (!place)
        return place.error();
    const auto [index, node] = place.value();
    std::vector<Contour> contours = contoursOf(object);
    Contour& contour = contours[index];
    const NodeSide side =
        arguments.text("side") == QLatin1String("in") ? NodeSide::In : NodeSide::Out;
    const geom::Node now = geom::nodesOf(contour)[node];
    if (!(side == NodeSide::In ? now.in : now.out))
        return refusal("no_handle",
                       QStringLiteral("Node %1 of object %2 has no handle on that side.")
                           .arg(number)
                           .arg(object.id),
                       QStringLiteral("Only curves have handles. node.set-kind makes a segment a "
                                      "curve, and node.set-type gives a node handles."),
                       "side");
    auto moved =
        geom::moveHandle(contour, node, side, arguments.pair("to"), arguments.boolean("alone"));
    if (!moved)
        return refusal(
            "degenerate",
            QStringLiteral("The curve would become a point, as it ends where it starts."), {},
            "to");
    contour = *std::move(moved);
    return replaceContours(context, path.value(), contours, "to");
}

Result<QJsonObject> bend(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const auto place = segmentsIn(object).place(arguments.integer("segment"), "segment");
    if (!place)
        return place.error();
    const auto [index, segment] = place.value();
    std::vector<Contour> contours = contoursOf(object);
    auto bent = geom::bendSegment(contours[index], segment, arguments.number("t"),
                                  arguments.pair("to"), arguments.boolean("alone"));
    if (!bent)
        return refusal(
            "degenerate",
            QStringLiteral("No line, arc or curve goes there from one end to the other."), {},
            "to");
    contours[index] = *std::move(bent);
    return replaceContours(context, path.value(), contours, "to");
}

// Nodes or segments left as they were.
class LeftAlone {
public:
    explicit LeftAlone(const char* what) : m_what(QString::fromLatin1(what)) {}
    void add(std::size_t first, const std::vector<std::size_t>& numbers, const char* reason) {
        for (const std::size_t number : numbers) {
            ++m_total;
            if (m_list.size() < kMostPerPage)
                m_list.append(QJsonObject{{m_what, qint64(first + number)},
                                          {QStringLiteral("reason"), QString::fromLatin1(reason)}});
        }
    }
    void addTo(QJsonObject& result) const {
        result.insert(QStringLiteral("skipped"), m_list);
        result.insert(QStringLiteral("skipped_total"), m_total);
    }

private:
    QString m_what;
    QJsonArray m_list;
    qint64 m_total = 0;
};

Result<QJsonObject> setType(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const QString name = arguments.text("type");
    const NodeType type = name == QLatin1String("corner")   ? NodeType::Corner
                          : name == QLatin1String("smooth") ? NodeType::Smooth
                                                            : NodeType::Symmetric;
    const Counted nodes = nodesIn(object);
    LeftAlone left("node");
    const auto contours = changed(object, nodes, arguments, "nodes",
                                  [&](std::size_t c, const Contour& contour, const Chosen& chosen) {
                                      geom::TypeOutcome made =
                                          geom::setNodeType(contour, chosen, type);
                                      left.add(nodes.first(c), made.ends, "end");
                                      left.add(nodes.first(c), made.fixed, "no_handles");
                                      return std::optional(std::move(made.contour));
                                  });
    if (!contours)
        return contours.error();
    auto result = replaceContours(context, path.value(), contours.value(), "nodes");
    if (!result)
        return result;
    QJsonObject told = std::move(result).value();
    left.addTo(told);
    return told;
}

Result<QJsonObject> addAt(CommandContext& context, const ObjectPlace& path, std::size_t contour,
                          const geom::ContourPlace& place, const char* argument) {
    std::vector<Contour> contours = contoursOf(*path.object);
    auto added = geom::addNode(contours[contour], place);
    if (!added)
        return refusal("node_there", QStringLiteral("There is a node at this place already."), {},
                       argument);
    const std::size_t number = nodesIn(*path.object).first(contour) + added->node;
    const Vec2 where = geom::nodesOf(added->contour)[added->node].at;
    contours[contour] = std::move(added->contour);
    auto result = replaceContours(context, path, contours, argument);
    if (!result)
        return result;
    QJsonObject told = std::move(result).value();
    told.insert(QStringLiteral("node"), qint64(number));
    told.insert(QStringLiteral("at"), json(where));
    return told;
}

Result<QJsonObject> add(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const bool byNumber = arguments.has("segment");
    if (byNumber == arguments.has("at"))
        return refusal(byNumber ? "invalid_format" : "missing_argument",
                       byNumber ? QStringLiteral("Give the point or the segment, not both.")
                                : QStringLiteral("Say at which point, or on which segment."),
                       {}, byNumber ? "segment" : "at");
    // They would do nothing, and that is not what was meant.
    if (byNumber && arguments.has("radius"))
        return refusal("invalid_format",
                       QStringLiteral("The radius goes with a point, not with a segment."), {},
                       "radius");
    if (!byNumber && arguments.has("t"))
        return refusal("invalid_format", QStringLiteral("t goes with a segment, not with a point."),
                       {}, "t");
    const Object& object = *path.value().object;
    if (byNumber) {
        const auto place = segmentsIn(object).place(arguments.integer("segment"), "segment");
        if (!place)
            return place.error();
        const auto [contour, segment] = place.value();
        return addAt(context, path.value(), contour,
                     {segment, arguments.has("t") ? arguments.number("t") : 0.5}, "t");
    }
    const Vec2 at = arguments.pair("at");
    const double radius = arguments.has("radius") ? arguments.number("radius") : kUsualRadius;
    const std::vector<Contour>& contours = contoursOf(object);
    std::size_t nearest = 0;
    geom::ContourPlace place;
    double least = std::numeric_limits<double>::infinity();
    for (std::size_t c = 0; c < contours.size(); ++c) {
        const geom::ContourPlace here = geom::nearestPlace(contours[c], at);
        const double distance =
            geom::distance(contours[c].segments()[here.segment].pointAt(here.t), at);
        // Of equally near ones the first.
        if (geom::isLess(distance, least)) {
            least = distance;
            nearest = c;
            place = here;
        }
    }
    if (!geom::isAtMost(least, radius))
        return refusal("not_found",
                       QStringLiteral("Object %1 does not come within %2 mm of %3,%4.")
                           .arg(object.id)
                           .arg(radius)
                           .arg(at.x)
                           .arg(at.y),
                       QStringLiteral("query.nodes gives the points of a path."), "at");
    return addAt(context, path.value(), nearest, place, "at");
}

Result<QJsonObject> remove(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const auto contours = changed(object, nodesIn(object), arguments, "nodes",
                                  [](std::size_t, const Contour& contour, const Chosen& chosen) {
                                      return geom::removeNodes(contour, chosen);
                                  });
    if (!contours)
        return contours.error();
    return replaceContours(context, path.value(), contours.value(), "nodes");
}

Result<QJsonObject> removeSegments(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const auto chosen = segmentsIn(object).chosen(arguments, "segments");
    if (!chosen)
        return chosen.error();
    const std::vector<Contour>& before = contoursOf(object);
    std::vector<Contour> after;
    for (std::size_t c = 0; c < before.size(); ++c) {
        if (chosen.value()[c].empty())
            after.push_back(before[c]);
        else
            std::ranges::move(geom::removeSegments(before[c], chosen.value()[c]),
                              std::back_inserter(after));
    }
    return replaceContours(context, path.value(), after, "segments");
}

Result<QJsonObject> setKind(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const QString name = arguments.text("kind");
    const Segment::Kind kind = name == QLatin1String("line")  ? Segment::Kind::Line
                               : name == QLatin1String("arc") ? Segment::Kind::Arc
                                                              : Segment::Kind::Cubic;
    const Counted segments = segmentsIn(object);
    LeftAlone left("segment");
    const auto contours = changed(object, segments, arguments, "segments",
                                  [&](std::size_t c, const Contour& contour, const Chosen& chosen) {
                                      geom::KindOutcome made =
                                          geom::setSegmentKind(contour, chosen, kind);
                                      left.add(segments.first(c), made.notArcs, "straight");
                                      return std::move(made.contour);
                                  });
    if (!contours)
        return contours.error();
    if (contours.value().empty())
        return nothingLeft(object.id, "segments");
    auto result = replaceContours(context, path.value(), contours.value(), "segments");
    if (!result)
        return result;
    QJsonObject told = std::move(result).value();
    left.addTo(told);
    return told;
}

Result<QJsonObject> setStart(CommandContext& context, const Arguments& arguments) {
    const auto path = editablePath(context.project(), arguments);
    if (!path)
        return path.error();
    const Object& object = *path.value().object;
    const Counted nodes = nodesIn(object);
    const auto place = nodes.place(arguments.integer("node"), "node");
    if (!place)
        return place.error();
    const auto [index, node] = place.value();
    std::vector<Contour> contours = contoursOf(object);
    auto turned = geom::startAt(contours[index], node);
    if (!turned)
        return refusal("open_contour", QStringLiteral("An open contour starts at one of its ends."),
                       QStringLiteral("node.reverse makes it start at the other one."), "node");
    contours[index] = *std::move(turned);
    auto result = replaceContours(context, path.value(), contours, "node");
    if (!result)
        return result;
    QJsonObject told = std::move(result).value();
    told.insert(QStringLiteral("node"), qint64(nodes.first(index)));
    return told;
}

Result<QJsonObject> reverse(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    Results results;
    for (const ObjectPlace& place : places.value()) {
        auto made = withPaths(place.object, [](const Object& path) {
            std::vector<Contour> contours;
            for (const Contour& contour : contoursOf(path))
                contours.push_back(contour.reversed());
            return Result(std::optional(std::move(contours)));
        });
        if (!made)
            return made.error();
        results.push_back({std::move(made).value()});
    }
    auto ids = putBack(context, places.value(), std::move(results));
    if (!ids)
        return ids.error();
    return QJsonObject{{QStringLiteral("ids"), std::move(ids).value()}};
}

} // namespace

std::vector<Command> nodeCommands() {
    const auto withDetails = [](Command command, const QString& details) {
        command.details = details;
        return command;
    };
    const Field object =
        Field::of(ValueType::Id, "object", "A path. One in a group can be named too.").require();
    const auto numbers = [](const char* name, const char* summary) {
        return Field::integer(name, summary).from(0).many(1, kMostNumbers).require();
    };
    const Field nodes = numbers("nodes", "Numbers of nodes, as query.nodes gives them.");
    const Field segments =
        numbers("segments", "Numbers of segments, as query.segments lists them, from 0 through the "
                            "whole path.");
    const Field node =
        Field::integer("node", "The number of a node, as query.nodes gives it.").from(0).require();
    const Field id = Field::of(ValueType::Id, "id", "The path.").require();
    const Field count = Field::integer("nodes", "How many nodes it has now.").require();
    const auto skipped = [](const char* summary) {
        return Field::of(ValueType::Object, "skipped", summary).many().require();
    };
    const Field skippedTotal =
        Field::integer("skipped_total", "How many were left as they were.").require();
    const QString common = QStringLiteral(
        " A path that changes keeps its id and becomes an ordinary path. Refused with locked if it "
        "is on a locked layer, and with out_of_range if there is no such number.");
    const QString renumbered = QStringLiteral(
        " The numbers of other nodes and segments can change; read them again before the next "
        "step.");

    std::vector<Command> all;
    all.push_back(withDetails(
        declare("query.nodes", "List the nodes of a path with their handles.", kReads,
                withPaging({object}),
                pageResults(Field::of(
                    ValueType::Object, "nodes",
                    "In order: node, contour, closed, at, type, which is end, corner, smooth or "
                    "symmetric, segment for the one that starts there, and the handles in and out "
                    "where that side is a curve.")),
                list),
        QStringLiteral(
            "Nodes and segments are counted from 0 through the whole path, contour by contour, and "
            "segments as query.segments lists them. A closed contour has as many nodes as "
            "segments, an open one has one more. A node is smooth if the path goes on in the same "
            "direction, and symmetric if both handles are equally long as well. For a group, name "
            "a path in it.")));
    all.push_back(withDetails(
        declare("node.move", "Move nodes of a path.", kModifies,
                {object, nodes,
                 Field::of(ValueType::Point, "by", "How far, to the right and up.").mm().require()},
                {id, count}, move),
        QStringLiteral(
            "Handles go with their nodes, and an arc keeps its angle. A line or an arc that has "
            "no length any more goes. Refused with degenerate if nothing would be left.") +
            renumbered + common));
    all.push_back(withDetails(
        declare("node.move-handle", "Put a handle of a node at a point.", kModifies,
                {object, node,
                 Field::choice("side", "The handle before the node, or the one after it.",
                               {QStringLiteral("in"), QStringLiteral("out")})
                     .require(),
                 Field::of(ValueType::Point, "to", "Where to.").mm().require(),
                 Field::boolean("alone",
                                "Leave the other handle as it is, also if the node was smooth.")
                     .orElse(false)},
                {id, count}, moveHandle),
        QStringLiteral(
            "A smooth node stays smooth: the other handle turns and keeps its length, or gets the "
            "same length if the node is symmetric. Next to a line or an arc, the handle goes to "
            "the nearest place that keeps the direction, and never quite to the node. Refused with "
            "no_handle if there is no "
            "curve on that side, and with degenerate if the curve would become a point.") +
            common));
    all.push_back(withDetails(
        declare(
            "node.bend", "Pull a segment through a point.", kModifies,
            {object,
             Field::integer("segment", "The number of a segment, as query.segments gives it.")
                 .from(0)
                 .require(),
             Field::number("t", "The place on a curve to pull at, from 0 at its start to 1 at its "
                                "end.")
                 .from(0)
                 .upTo(1)
                 .orElse(0.5),
             Field::of(ValueType::Point, "to", "Where to.").mm().require(),
             Field::boolean("alone",
                            "Leave the handles on the far sides of its ends as they are, also "
                            "if the nodes were smooth.")
                 .orElse(false)},
            {id, count}, bend),
        QStringLiteral(
            "A line or an arc becomes the arc through the point, or a line if the point is between "
            "its ends. A curve keeps its ends and gets there with both handles, close to an end "
            "only partly. Smooth nodes stay smooth, as with node.move-handle, which can also keep "
            "the curve from getting all the way. Refused with degenerate if there is no such "
            "arc.") +
            common));
    all.push_back(withDetails(
        declare("node.set-type", "Make nodes corners, smooth or symmetric.", kModifies,
                {object, nodes,
                 Field::choice("type", "What they become.",
                               {QStringLiteral("corner"), QStringLiteral("smooth"),
                                QStringLiteral("symmetric")})
                     .require()},
                {id, count,
                 skipped("Nodes left as they were, each with node and reason, at most 1024."),
                 skippedTotal},
                setType),
        QStringLiteral(
            "The type is not stored, but follows from the shape. A smooth node that becomes a "
            "corner loses both handles, and a curve without any becomes a line. Two lines there "
            "and back become one open line. For smooth, "
            "handles turn to a line or an arc beside them, or both to the middle between their "
            "directions; two lines both become curves. Symmetric makes both equally long, and "
            "lines beside it always become curves. Left out are ends of open contours, with the "
            "reason end, and nodes whose neighbours cannot change that way, with the reason "
            "no_handles: smooth between two arcs, symmetric beside an arc, either beside a line "
            "of no length, or a corner without a curve.") +
            renumbered + common));
    all.push_back(withDetails(
        declare(
            "node.add", "Add a node to a path.", kModifies,
            {object,
             Field::of(ValueType::Point, "at", "Add it where the path is nearest to this point.")
                 .mm(),
             Field::number("radius", "Up to how far from the point to look, 1 if not given.")
                 .mm()
                 .from(0),
             Field::integer("segment",
                            "In place of a point, the number of a segment, as query.segments "
                            "gives it.")
                 .from(0),
             Field::number("t", "The place on this segment, from 0 at its start to 1 at its "
                                "end, 0.5 if not given.")
                 .from(0)
                 .upTo(1)},
            {id, count, Field::integer("node", "The number of the new node.").require(),
             Field::of(ValueType::Point, "at", "Where it is.").mm().require()},
            add),
        QStringLiteral("The shape stays the same. Where several segments are at one place, a point "
                       "does not say which of them is meant, but segment does. Refused with "
                       "not_found if the path is farther away than the radius, and with "
                       "node_there if there is a node already.") +
            renumbered + common));
    all.push_back(withDetails(
        declare("node.remove", "Remove nodes from a path.", kModifies, {object, nodes}, {id, count},
                remove),
        QStringLiteral(
            "The nodes on both sides are joined by one segment: a line in place of lines, an arc "
            "in place of arcs of one circle, and otherwise a curve that keeps close to the old "
            "shape. Without its end, an open contour ends at the next node, and goes if there is "
            "only one left. A closed contour with one node left becomes one curve from it back to "
            "it, but goes if it was of lines. If that node is smooth, the curve is flat and "
            "encloses nothing. A path without contours goes too: nodes is 0 then.") +
            renumbered + common));
    all.push_back(withDetails(
        declare("node.remove-segments", "Remove segments of a path and keep its nodes.", kModifies,
                {object, segments}, {id, count}, removeSegments),
        QStringLiteral(
            "What is left stays exactly where it is. A closed contour opens and starts after the "
            "first segment that goes, and an open one falls into two contours of the same path. A "
            "node goes only if there is no segment left beside it, and a path without contours "
            "goes too: nodes is 0 then.") +
            renumbered + common));
    all.push_back(withDetails(
        declare(
            "node.set-kind", "Make segments of a path lines, arcs or curves.", kModifies,
            {object, segments,
             Field::choice("kind", "What they become.",
                           {QStringLiteral("line"), QStringLiteral("arc"), QStringLiteral("curve")})
                 .require()},
            {id, count,
             skipped("Segments left as they were, each with segment and reason, at most 1024."),
             skippedTotal},
            setKind),
        QStringLiteral(
            "A line goes straight between the ends, and an arc goes through the middle of the old "
            "segment. A curve keeps the shape; for a large arc it takes several. What cannot be "
            "an arc, as its middle is in line with its ends, is left out with the reason straight. "
            "Refused with degenerate if nothing would be left.") +
            renumbered + common));
    all.push_back(withDetails(
        declare("node.set-start", "Choose the node at which a closed contour starts.", kModifies,
                {object, node},
                {id, count, Field::integer("node", "The number it has now.").require()}, setStart),
        QStringLiteral("The shape and the direction stay. Refused with open_contour if the contour "
                       "is open.") +
            renumbered + common));
    all.push_back(withDetails(
        declare("node.reverse", "Turn the direction of paths round.", kModifies, {objectsField()},
                {Field::of(ValueType::Id, "ids", "The objects that changed.").many().require()},
                reverse),
        QStringLiteral(
            "Every contour of the objects then runs the other way. A closed one keeps its start, "
            "and an open one starts where it ended. Objects keep their ids and become ordinary "
            "paths. Refused with locked if an object is on a locked layer.")));
    return all;
}

} // namespace hobel::doc::detail
