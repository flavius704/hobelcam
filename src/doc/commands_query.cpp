// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"

#include <QJsonDocument>

#include <algorithm>
#include <functional>

namespace hobel::doc::detail {

namespace {

using geom::Segment;
using geom::Vec2;

constexpr auto kReads = Command::Effect::Reads;

// The protocol's page size for id lists, used for every page here.
constexpr qint64 kMostPerPage = 1024;

std::vector<Field> withPaging(std::vector<Field> arguments) {
    arguments.push_back(
        Field::integer("offset", "Where the page starts, counted from 0.").from(0).orElse(0));
    arguments.push_back(Field::integer("limit", "The most items on the page.")
                            .from(1)
                            .upTo(double(kMostPerPage))
                            .orElse(kMostPerPage));
    return arguments;
}

std::vector<Field> pageResults(Field items) {
    return {Field::integer("total", "How many there are in all.").require(),
            Field::integer("offset", "Where this page starts.").require(),
            std::move(items).many().require()};
}

struct Page {
    std::size_t begin = 0;
    std::size_t end = 0;
};

// The part of `total` items the paging arguments ask for. An offset equal to the
// total gives an empty last page, as in the protocol.
Result<Page> pageOf(const Arguments& arguments, std::size_t total) {
    const auto offset = std::size_t(arguments.integer("offset"));
    if (offset > total)
        return refusal(
            "out_of_range",
            QStringLiteral("The offset is %1, but there are only %2.").arg(offset).arg(total),
            QStringLiteral("Start again from offset 0."), "offset");
    const auto limit = std::size_t(arguments.integer("limit"));
    return Page{offset, offset + std::min(limit, total - offset)};
}

QJsonObject pageJson(const Page& page, std::size_t total, const char* name, QJsonArray items) {
    return {{QStringLiteral("total"), qint64(total)},
            {QStringLiteral("offset"), qint64(page.begin)},
            {QString::fromLatin1(name), items}};
}

Result<ObjectPlace> objectArgument(const Project& project, const Arguments& arguments) {
    const Id id = arguments.text("object");
    auto place = findObject(project, id);
    if (!place)
        return refusal("not_found", QStringLiteral("There is no object %1.").arg(id),
                       QStringLiteral("query.find gives the ids of the objects."), "object");
    return std::move(*place);
}

QJsonArray point(Vec2 p) {
    return {p.x, p.y};
}

QJsonObject boundsJson(const geom::Bounds& bounds) {
    return {{QStringLiteral("min"), point(bounds.min)}, {QStringLiteral("max"), point(bounds.max)}};
}

// Every path in an object, its children's included, in drawing order.
void eachPath(const Object& object, const std::function<void(const Object&, const Path&)>& visit) {
    if (const auto* group = std::get_if<Group>(&object.content)) {
        for (const ObjectPtr& child : group->children)
            eachPath(*child, visit);
    } else {
        visit(object, std::get<Path>(object.content));
    }
}

struct Counts {
    std::size_t contours = 0;
    std::size_t open = 0;
    std::size_t segments = 0;
    double length = 0.0;
};

Counts countsOf(const Object& object, bool withLength) {
    Counts counts;
    eachPath(object, [&](const Object&, const Path& path) {
        for (const geom::Contour& contour : path.contours) {
            ++counts.contours;
            if (!contour.closed())
                ++counts.open;
            counts.segments += contour.segments().size();
            if (withLength)
                counts.length += contour.length();
        }
    });
    return counts;
}

// What a newer version stored, as far as Qt can show it.
QJsonObject unknownJson(const UnknownShape& shape) {
    QJsonObject json;
    for (const Member& member : shape.params)
        json.insert(member.name, QJsonDocument::fromJson('[' + member.json + ']').array().at(0));
    return json;
}

// The parameters of a live shape, with the names of the .hbl format.
QJsonObject shapeJson(const Path& path) {
    QJsonObject shape = std::visit(
        [](const auto& live) -> QJsonObject {
            using T = std::decay_t<decltype(live)>;
            if constexpr (std::is_same_v<T, RectangleShape>)
                return {{QStringLiteral("x"), live.x},
                        {QStringLiteral("y"), live.y},
                        {QStringLiteral("width"), live.width},
                        {QStringLiteral("height"), live.height},
                        {QStringLiteral("radius"), live.radius}};
            else if constexpr (std::is_same_v<T, EllipseShape>)
                return {{QStringLiteral("cx"), live.cx},
                        {QStringLiteral("cy"), live.cy},
                        {QStringLiteral("rx"), live.rx},
                        {QStringLiteral("ry"), live.ry}};
            else if constexpr (std::is_same_v<T, PolygonShape>)
                return {{QStringLiteral("cx"), live.cx},
                        {QStringLiteral("cy"), live.cy},
                        {QStringLiteral("radius"), live.radius},
                        {QStringLiteral("vertices"), live.vertices},
                        {QStringLiteral("angle"), live.angle}};
            else if constexpr (std::is_same_v<T, StarShape>)
                return {
                    {QStringLiteral("cx"), live.cx},       {QStringLiteral("cy"), live.cy},
                    {QStringLiteral("outer"), live.outer}, {QStringLiteral("inner"), live.inner},
                    {QStringLiteral("tips"), live.tips},   {QStringLiteral("angle"), live.angle}};
            else if constexpr (std::is_same_v<T, TextShape>)
                return {{QStringLiteral("text"), live.text},
                        {QStringLiteral("family"), live.family},
                        {QStringLiteral("style"), live.style},
                        {QStringLiteral("weight"), live.weight},
                        {QStringLiteral("italic"), live.italic},
                        {QStringLiteral("em"), live.em},
                        {QStringLiteral("align"), alignName(live.align)},
                        {QStringLiteral("letter_spacing"), live.letterSpacing},
                        {QStringLiteral("line_spacing"), live.lineSpacing},
                        {QStringLiteral("x"), live.x},
                        {QStringLiteral("y"), live.y}};
            else if constexpr (std::is_same_v<T, UnknownShape>)
                return unknownJson(live);
            else
                return {};
        },
        path.live);
    if (const auto* unknown = std::get_if<UnknownShape>(&path.live); unknown && !unknown->hasMatrix)
        return shape;
    const geom::Transform& m = path.matrix;
    shape.insert(QStringLiteral("matrix"), QJsonArray{m.a, m.b, m.c, m.d, m.e, m.f});
    return shape;
}

QJsonObject summary(const ObjectPlace& place) {
    const Object& object = *place.object;
    const Counts counts = countsOf(object, false);
    QJsonObject json{{QStringLiteral("id"), object.id},
                     {QStringLiteral("sheet"), place.sheet->id},
                     {QStringLiteral("layer"), place.layer->id},
                     {QStringLiteral("kind"), kindName(objectKind(object))},
                     {QStringLiteral("closed"), counts.open == 0},
                     {QStringLiteral("contours"), qint64(counts.contours)},
                     {QStringLiteral("segments"), qint64(counts.segments)},
                     {QStringLiteral("bounds"), boundsJson(objectBounds(object))}};
    if (place.group)
        json.insert(QStringLiteral("group"), place.group->id);
    if (const auto* group = std::get_if<Group>(&object.content))
        json.insert(QStringLiteral("children"), qint64(group->children.size()));
    else if (const Path& path = std::get<Path>(object.content);
             !std::holds_alternative<std::monostate>(path.live)) {
        json.insert(QStringLiteral("shape"), shapeJson(path));
        if (const auto* unknown = std::get_if<UnknownShape>(&path.live))
            json.insert(QStringLiteral("stored_kind"), unknown->kind);
    }
    return json;
}

QJsonObject segmentJson(const Object& owner, std::size_t contour, bool closed,
                        const Segment& segment) {
    const char* kind = segment.kind() == Segment::Kind::Line  ? "line"
                       : segment.kind() == Segment::Kind::Arc ? "arc"
                                                              : "cubic";
    QJsonObject json{{QStringLiteral("object"), owner.id},
                     {QStringLiteral("contour"), qint64(contour)},
                     {QStringLiteral("closed"), closed},
                     {QStringLiteral("kind"), QString::fromLatin1(kind)},
                     {QStringLiteral("from"), point(segment.start())},
                     {QStringLiteral("to"), point(segment.end())}};
    if (segment.kind() == Segment::Kind::Arc)
        json.insert(QStringLiteral("bulge"), segment.bulge());
    if (segment.kind() == Segment::Kind::Cubic)
        json.insert(QStringLiteral("controls"),
                    QJsonArray{point(segment.control1()), point(segment.control2())});
    return json;
}

Result<QJsonObject> find(CommandContext& context, const Arguments& arguments) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    const auto page = pageOf(arguments, places.value().size());
    if (!page)
        return page.error();
    QJsonArray ids;
    for (std::size_t i = page.value().begin; i < page.value().end; ++i)
        ids.append(places.value()[i].object->id);
    return pageJson(page.value(), places.value().size(), "ids", ids);
}

Result<QJsonObject> list(CommandContext& context, const Arguments& arguments) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    const auto page = pageOf(arguments, places.value().size());
    if (!page)
        return page.error();
    QJsonArray objects;
    for (std::size_t i = page.value().begin; i < page.value().end; ++i)
        objects.append(summary(places.value()[i]));
    return pageJson(page.value(), places.value().size(), "objects", objects);
}

Result<QJsonObject> get(CommandContext& context, const Arguments& arguments) {
    const auto place = objectArgument(context.project(), arguments);
    if (!place)
        return place.error();
    return QJsonObject{{QStringLiteral("object"), summary(place.value())}};
}

Result<QJsonObject> children(CommandContext& context, const Arguments& arguments) {
    const auto place = objectArgument(context.project(), arguments);
    if (!place)
        return place.error();
    const auto* group = std::get_if<Group>(&place.value().object->content);
    if (!group)
        return refusal("not_found",
                       QStringLiteral("There is no group %1.").arg(place.value().object->id),
                       QStringLiteral("query.get tells which objects are groups."), "object");
    const auto page = pageOf(arguments, group->children.size());
    if (!page)
        return page.error();
    QJsonArray ids;
    for (std::size_t i = page.value().begin; i < page.value().end; ++i)
        ids.append(group->children[i]->id);
    return pageJson(page.value(), group->children.size(), "ids", ids);
}

Result<QJsonObject> segments(CommandContext& context, const Arguments& arguments) {
    const auto place = objectArgument(context.project(), arguments);
    if (!place)
        return place.error();
    const Object& object = *place.value().object;
    const auto page = pageOf(arguments, countsOf(object, false).segments);
    if (!page)
        return page.error();
    QJsonArray items;
    std::size_t at = 0;
    eachPath(object, [&](const Object& owner, const Path& path) {
        for (std::size_t c = 0; c < path.contours.size(); ++c) {
            const auto& all = path.contours[c].segments();
            // Skip whole contours before the page, so a late page costs little.
            if (at + all.size() <= page.value().begin || at >= page.value().end) {
                at += all.size();
                continue;
            }
            for (const Segment& segment : all) {
                if (at >= page.value().begin && at < page.value().end)
                    items.append(segmentJson(owner, c, path.contours[c].closed(), segment));
                ++at;
            }
        }
    });
    return pageJson(page.value(), at, "segments", items);
}

Result<QJsonObject> measure(CommandContext& context, const Arguments& arguments) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    Counts total;
    for (const ObjectPlace& place : places.value()) {
        const Counts counts = countsOf(*place.object, true);
        total.contours += counts.contours;
        total.open += counts.open;
        total.segments += counts.segments;
        total.length += counts.length;
    }
    return QJsonObject{{QStringLiteral("count"), qint64(places.value().size())},
                       {QStringLiteral("contours"), qint64(total.contours)},
                       {QStringLiteral("open"), qint64(total.open)},
                       {QStringLiteral("closed"), qint64(total.contours - total.open)},
                       {QStringLiteral("segments"), qint64(total.segments)},
                       {QStringLiteral("length"), total.length}};
}

Result<QJsonObject> bounds(CommandContext& context, const Arguments& arguments) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    geom::Bounds all;
    for (const ObjectPlace& place : places.value())
        all.include(objectBounds(*place.object));
    QJsonObject json{{QStringLiteral("count"), qint64(places.value().size())}};
    if (!all.empty()) {
        json.insert(QStringLiteral("min"), point(all.min));
        json.insert(QStringLiteral("max"), point(all.max));
    }
    return json;
}

Field count(const char* summary) {
    return Field::integer("count", summary).require();
}

} // namespace

std::vector<Command> queryCommands() {
    std::vector<Command> all;
    const Field objectId =
        Field::of(ValueType::Id, "object", "The object, also one inside a group.").require();

    all.push_back(declare("query.find", "Give the ids of the objects a selector names.", kReads,
                          withPaging({objectsField()}),
                          pageResults(Field::of(ValueType::Id, "ids", "In document order.")),
                          find));

    Command listCommand =
        declare("query.list", "Describe the objects a selector names.", kReads,
                withPaging({objectsField()}),
                pageResults(Field::of(ValueType::Object, "objects",
                                      "In document order, each as query.get describes it.")),
                list);
    all.push_back(std::move(listCommand));

    Command getCommand =
        declare("query.get", "Describe one object without its coordinates.", kReads, {objectId},
                {Field::of(ValueType::Object, "object",
                           "id, sheet, layer, kind, closed, contours, segments and bounds; "
                           "group if it is inside one; children for a group; shape for a "
                           "live shape or text, with stored_kind if this version cannot edit it.")
                     .require()},
                get);
    getCommand.details = QStringLiteral(
        "closed is true when every contour is closed. kind is the most specific one, so a "
        "circle is not called an ellipse. bounds has min and max corners in mm. shape holds "
        "the parameters as the .hbl format names them, with the matrix [a,b,c,d,e,f] from "
        "their local coordinates to the sheet. An object of a kind that only a newer version "
        "knows is unknown: stored_kind names it, and it can be transformed, if its shape has "
        "a matrix, and made an ordinary path with arrange.convert-to-path.");
    all.push_back(std::move(getCommand));

    all.push_back(
        declare("query.children", "Give the ids of the objects directly inside a group.", kReads,
                withPaging({objectId}),
                pageResults(Field::of(ValueType::Id, "ids", "In drawing order, from the bottom.")),
                children));

    Command segmentsCommand = declare(
        "query.segments", "List the segments of an object with their coordinates.", kReads,
        withPaging({objectId}),
        pageResults(Field::of(ValueType::Object, "segments",
                              "In drawing order: object, contour, closed, kind, from, to, and "
                              "bulge for an arc or controls for a cubic.")),
        segments);
    segmentsCommand.details = QStringLiteral(
        "For a group, the segments of every path in it, each naming its path. contour counts "
        "from 0 within the path. A bulge is the tangent of a quarter of the arc's angle, "
        "positive for counter-clockwise.");
    all.push_back(std::move(segmentsCommand));

    all.push_back(
        declare("query.measure", "Count and measure the contours of the objects a selector names.",
                kReads, {objectsField()},
                {count("How many objects."), Field::integer("contours", "All contours.").require(),
                 Field::integer("open", "Open contours.").require(),
                 Field::integer("closed", "Closed contours.").require(),
                 Field::integer("segments", "All segments.").require(),
                 Field::number("length", "Total length of the contours.").mm().require()},
                measure));

    Command boundsCommand = declare(
        "query.bounds", "Give the box around the objects a selector names.", kReads,
        {objectsField()},
        {count("How many objects."),
         Field::of(ValueType::Point, "min", "Lower left corner, if there are any objects.").mm(),
         Field::of(ValueType::Point, "max", "Upper right corner, if there are any objects.").mm()},
        bounds);
    all.push_back(std::move(boundsCommand));
    return all;
}

} // namespace hobel::doc::detail
