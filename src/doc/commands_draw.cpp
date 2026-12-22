// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include "geom/shapes.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>

namespace hobel::doc::detail {

namespace {

using geom::Contour;
using geom::ContourBuilder;
using geom::Vec2;

constexpr auto kModifies = Command::Effect::Modifies;

// The .hbl limit on polygon vertices and star tips.
constexpr int kMostCorners = 10000;

// A list of points with no upper limit of its own.
Field pointList(const char* summary, qsizetype least) {
    Field field = Field::of(ValueType::Point, "points", summary).mm().many().require();
    field.leastItems = least;
    return field;
}

bool storable(Vec2 p) {
    return std::abs(p.x) <= kLargestCoordinate && std::abs(p.y) <= kLargestCoordinate;
}

Error degenerate(QString message, const char* argument) {
    return refusal(
        "degenerate", std::move(message),
        QStringLiteral("Points closer than %1 mm count as one.").arg(geom::tol::kSamePoint),
        argument);
}

Error outside(const char* argument) {
    return refusal(
        "out_of_range",
        QStringLiteral("Coordinates can be at most %1 mm from the origin.").arg(kLargestCoordinate),
        {}, argument);
}

Error tooBig(const char* argument) {
    return refusal("out_of_range",
                   QStringLiteral("The shape reaches beyond %1 mm from the origin, the "
                                  "largest coordinate a project can store.")
                       .arg(kLargestCoordinate),
                   {}, argument);
}

} // namespace

Result<const Layer*> targetLayer(const Project& project, const Arguments& arguments) {
    const Id id = arguments.text("on");
    const Layer* layer = nullptr;
    if (const Sheet* sheet = findSheet(project, id))
        layer = findLayer(project, sheet->activeLayer)->layer;
    else if (const auto place = findLayer(project, id))
        layer = place->layer;
    else
        return refusal("not_found", QStringLiteral("There is no sheet or layer %1.").arg(id),
                       QStringLiteral("Read project.info for the ids."), "on");
    if (layer->locked)
        return refusal(
            "locked",
            QStringLiteral("The layer %1 is locked, so nothing can be drawn on it.").arg(layer->id),
            QStringLiteral("Unlock it with layer.lock or draw on another layer."), "on");
    return layer;
}

Result<QJsonObject> putOnTop(CommandContext& context, const Arguments& arguments, Path path,
                             const char* shapeArgument) {
    const auto layer = targetLayer(context.project(), arguments);
    if (!layer)
        return layer.error();
    for (const Contour& contour : path.contours) {
        const geom::Bounds bounds = contour.bounds();
        if (!storable(bounds.min) || !storable(bounds.max))
            return tooBig(shapeArgument);
    }
    // Far from the origin the doubles are coarser, and a small shape can round to a
    // single point there even though it has a size at the origin.
    for (const Contour& contour : path.contours) {
        const geom::Bounds bounds = contour.bounds();
        if (std::max(bounds.width(), bounds.height()) < geom::tol::kSamePoint)
            return degenerate(QStringLiteral("The shape would shrink to a point here."),
                              shapeArgument);
    }
    const auto id = context.newId(IdKind::Object);
    if (!id)
        return id.error();
    const Id layerId = layer.value()->id;
    insertObject(context.project(), layerId, layer.value()->objects.size(),
                 std::make_shared<const Object>(Object{id.value(), std::move(path), {}}));
    return QJsonObject{{QStringLiteral("id"), id.value()}};
}

namespace {

// Puts a new object with this outline on top of the target layer.
Result<QJsonObject> place(CommandContext& context, const Arguments& arguments,
                          std::optional<Contour> outline, Live live, const char* shapeArgument) {
    // The layer is checked first, so that a locked layer is reported before the shape.
    const auto layer = targetLayer(context.project(), arguments);
    if (!layer)
        return layer.error();
    // The arguments were checked, so a missing outline is a degenerate shape. Far
    // from the origin, rounding can still make a piece end where it starts. A zero
    // area alone is no sign of that: a figure of eight has one.
    const auto collapsed = [](const Contour& contour) {
        return std::ranges::any_of(contour.segments(),
                                   [](const geom::Segment& s) { return s.length() == 0.0; });
    };
    if (!outline || collapsed(*outline))
        return degenerate(QStringLiteral("These values do not make a shape."), shapeArgument);
    Path path;
    path.contours.push_back(*std::move(outline));
    path.live = std::move(live);
    return putOnTop(context, arguments, std::move(path), shapeArgument);
}

Result<Vec2> pointArgument(const Arguments& arguments, const char* name) {
    const Vec2 p = arguments.pair(name);
    if (!storable(p))
        return outside(name);
    return p;
}

// Control points are stored as they are, so they have to be in range too.
Result<std::vector<Vec2>> points(const Arguments& arguments) {
    std::vector<Vec2> all;
    for (const QJsonValue& value : arguments.list("points")) {
        const QJsonArray pair = value.toArray();
        const Vec2 p{pair[0].toDouble(), pair[1].toDouble()};
        if (!storable(p))
            return refusal("out_of_range",
                           QStringLiteral("Point %1 is more than %2 mm from the origin.")
                               .arg(all.size())
                               .arg(kLargestCoordinate),
                           {}, "points");
        all.push_back(p);
    }
    return all;
}

bool samePoint(Vec2 a, Vec2 b) {
    return geom::distance(a, b) <= geom::tol::kSamePoint;
}

// For a closed path, a last point on the first one only repeats it.
void dropClosingPoint(std::vector<Vec2>& all, bool closed, std::size_t keep) {
    if (closed && all.size() > keep && samePoint(all.back(), all.front()))
        all.pop_back();
}

Result<QJsonObject> line(CommandContext& context, const Arguments& arguments) {
    const auto from = pointArgument(arguments, "from");
    if (!from)
        return from.error();
    const auto to = pointArgument(arguments, "to");
    if (!to)
        return to.error();
    if (samePoint(from.value(), to.value()))
        return degenerate(QStringLiteral("The line has no length."), "to");
    return place(context, arguments, ContourBuilder(from.value()).lineTo(to.value()).open(), {},
                 "to");
}

Result<QJsonObject> polyline(CommandContext& context, const Arguments& arguments) {
    const bool closed = arguments.boolean("closed");
    auto given = points(arguments);
    if (!given)
        return given.error();
    std::vector<Vec2> all = std::move(given).value();
    // Before dropping the closing point, which could hide a repeat next to it.
    for (std::size_t i = 1; i < all.size(); ++i)
        if (samePoint(all[i - 1], all[i]))
            return degenerate(QStringLiteral("Points %1 and %2 are the same.").arg(i - 1).arg(i),
                              "points");
    dropClosingPoint(all, closed, 1);
    // A, B, A, B has no repeat next to each other, but only two points.
    const auto third = [&all](Vec2 p) { return !samePoint(p, all[0]) && !samePoint(p, all[1]); };
    if (closed && (all.size() < 3 || std::ranges::none_of(all, third)))
        return degenerate(QStringLiteral("A closed polyline needs three different points."),
                          "points");
    ContourBuilder builder(all.front());
    for (std::size_t i = 1; i < all.size(); ++i)
        builder.lineTo(all[i]);
    return place(context, arguments, closed ? builder.close() : builder.open(), {}, "points");
}

Result<QJsonObject> curve(CommandContext& context, const Arguments& arguments) {
    const bool closed = arguments.boolean("closed");
    auto given = points(arguments);
    if (!given)
        return given.error();
    std::vector<Vec2> all = std::move(given).value();
    if (all.size() % 3 != 1)
        return refusal("invalid_format",
                       QStringLiteral("A curve takes a start point and then three points for "
                                      "each piece: two controls and its end. %1 points do not "
                                      "fit.")
                           .arg(all.size()),
                       {}, "points");
    // A closed curve that ends near its start ends exactly there; otherwise a line
    // closes it.
    if (closed && samePoint(all.back(), all.front()))
        all.back() = all.front();
    ContourBuilder builder(all.front());
    for (std::size_t i = 1; i + 2 < all.size(); i += 3) {
        const Vec2 start = all[i - 1];
        if (samePoint(start, all[i]) && samePoint(start, all[i + 1]) &&
            samePoint(start, all[i + 2]))
            return degenerate(QStringLiteral("Piece %1 is a single point.").arg(i / 3), "points");
        builder.cubicTo(all[i], all[i + 1], all[i + 2]);
    }
    return place(context, arguments, closed ? builder.close() : builder.open(), {}, "points");
}

Result<QJsonObject> rectangle(CommandContext& context, const Arguments& arguments) {
    const auto cornerGiven = pointArgument(arguments, "corner");
    if (!cornerGiven)
        return cornerGiven.error();
    const Vec2 corner = cornerGiven.value();
    const Size size = sizeArgument(arguments, "size");
    const double radius = arguments.number("radius");
    if (radius > 0.5 * std::min(size.width, size.height))
        return refusal("out_of_range",
                       QStringLiteral("The radius can be at most half the shorter side, %1 mm.")
                           .arg(0.5 * std::min(size.width, size.height)),
                       {}, "radius");
    return place(context, arguments,
                 geom::rectangleOutline(corner, size.width, size.height, radius),
                 RectangleShape{corner.x, corner.y, size.width, size.height, radius}, "size");
}

Result<QJsonObject> circle(CommandContext& context, const Arguments& arguments) {
    const auto centreGiven = pointArgument(arguments, "centre");
    if (!centreGiven)
        return centreGiven.error();
    const Vec2 centre = centreGiven.value();
    const double radius = arguments.number("radius");
    return place(context, arguments, geom::ellipseOutline(centre, radius, radius),
                 EllipseShape{centre.x, centre.y, radius, radius}, "radius");
}

Result<QJsonObject> ellipse(CommandContext& context, const Arguments& arguments) {
    const auto centreGiven = pointArgument(arguments, "centre");
    if (!centreGiven)
        return centreGiven.error();
    const Vec2 centre = centreGiven.value();
    const Size radii = sizeArgument(arguments, "radii");
    return place(context, arguments, geom::ellipseOutline(centre, radii.width, radii.height),
                 EllipseShape{centre.x, centre.y, radii.width, radii.height}, "radii");
}

Result<QJsonObject> arc(CommandContext& context, const Arguments& arguments) {
    const double sweep = arguments.number("sweep");
    if (sweep == 0.0 || !(std::abs(sweep) < 360.0))
        return refusal("out_of_range",
                       QStringLiteral("The sweep must not be 0 and must be less than 360 "
                                      "degrees either way."),
                       QStringLiteral("Use draw.circle for a full circle."), "sweep");
    const auto centre = pointArgument(arguments, "centre");
    if (!centre)
        return centre.error();
    return place(
        context, arguments,
        geom::arcPath(centre.value(), arguments.number("radius"), arguments.number("start"), sweep),
        {}, "radius");
}

Result<QJsonObject> polygon(CommandContext& context, const Arguments& arguments) {
    const auto centreGiven = pointArgument(arguments, "centre");
    if (!centreGiven)
        return centreGiven.error();
    const Vec2 centre = centreGiven.value();
    const double radius = arguments.number("radius");
    const int vertices = static_cast<int>(arguments.integer("vertices"));
    const double angle = arguments.number("angle");
    return place(context, arguments, geom::polygonOutline(centre, radius, vertices, angle),
                 PolygonShape{centre.x, centre.y, radius, vertices, angle}, "radius");
}

Result<QJsonObject> star(CommandContext& context, const Arguments& arguments) {
    const auto centreGiven = pointArgument(arguments, "centre");
    if (!centreGiven)
        return centreGiven.error();
    const Vec2 centre = centreGiven.value();
    const double outer = arguments.number("outer");
    const double inner = arguments.number("inner");
    const int tips = static_cast<int>(arguments.integer("tips"));
    const double angle = arguments.number("angle");
    if (!(inner < outer))
        return refusal("out_of_range", QStringLiteral("The inner radius must be below the outer."),
                       {}, "inner");
    return place(context, arguments, geom::starOutline(centre, outer, inner, tips, angle),
                 StarShape{centre.x, centre.y, outer, inner, tips, angle}, "outer");
}

Field pointField(const char* name, const char* summary) {
    return Field::of(ValueType::Point, name, summary).mm().require();
}

Field lengthField(const char* name, const char* summary) {
    return Field::number(name, summary).mm().above(0.0).upTo(kLargestCoordinate).require();
}

Field angleField(const char* name, const char* summary, double otherwise) {
    return Field::number(name, summary).degrees().from(-360.0).upTo(360.0).orElse(otherwise);
}

Field closedField() {
    return Field::boolean("closed", "Join the last point to the first.").orElse(false);
}

} // namespace

Command drawCommand(const char* name, const char* summary, std::vector<Field> arguments,
                    CommandHandler run, const char* details) {
    arguments.insert(
        arguments.begin(),
        Field::of(ValueType::Id, "on", "A layer, or a sheet to draw on its active layer.")
            .require());
    Command command =
        declare(name, summary, kModifies, std::move(arguments),
                {Field::of(ValueType::Id, "id", "The new object.").require()}, std::move(run));
    command.details = QString::fromUtf8(details);
    return command;
}

std::vector<Command> drawCommands() {
    const auto draw = drawCommand;
    const char* const onTop =
        "The object goes on top of the layer. Refused with locked on a locked layer, and "
        "with degenerate for a shape that has no length or no area.";

    std::vector<Command> all;
    all.push_back(draw("draw.line", "Draw a straight line.",
                       {pointField("from", "Start."), pointField("to", "End.")}, line, onTop));
    all.push_back(draw("draw.polyline", "Draw straight lines through points.",
                       {pointList("The points in order.", 2), closedField()}, polyline,
                       "A closed polyline needs three different points; a last point on the "
                       "first is dropped. Refused with degenerate when two points in a row "
                       "are the same."));
    all.push_back(draw("draw.curve", "Draw a chain of cubic Bezier curves.",
                       {pointList("The start, then for each piece its two control points "
                                  "and its end.",
                                  4),
                        closedField()},
                       curve,
                       "The number of points is 1 + 3 per piece. Closed, it ends exactly at "
                       "its start if the last point is there, otherwise a straight line joins "
                       "them."));
    all.push_back(draw("draw.rectangle", "Draw a rectangle, with round corners if wanted.",
                       {pointField("corner", "The lower left corner."),
                        sizeField("size", "Width and height.").upTo(kLargestCoordinate).require(),
                        Field::number("radius", "Radius of the corners, at most half the "
                                                "shorter side.")
                            .mm()
                            .from(0.0)
                            .upTo(kLargestCoordinate)
                            .orElse(0.0)},
                       rectangle, "A live shape: it keeps its parameters."));
    all.push_back(draw("draw.circle", "Draw a circle.",
                       {pointField("centre", "Centre."), lengthField("radius", "Radius.")}, circle,
                       "A live ellipse with equal radii, stored as two true arcs."));
    all.push_back(
        draw("draw.ellipse", "Draw an ellipse with axes along x and y.",
             {pointField("centre", "Centre."),
              sizeField("radii", "Radius along x and along y.").upTo(kLargestCoordinate).require()},
             ellipse, "A live shape, stored as cubic curves within 0.001 mm of the ellipse."));
    all.push_back(draw("draw.arc", "Draw an arc of a circle.",
                       {pointField("centre", "Centre."), lengthField("radius", "Radius."),
                        angleField("start", "Where it starts, counter-clockwise from +x.", 0.0),
                        Field::number("sweep", "How far it goes, counter-clockwise if "
                                               "positive. Not 0, less than 360 either way.")
                            .degrees()
                            .from(-360.0)
                            .upTo(360.0)
                            .require()},
                       arc, "An ordinary path of true arcs."));
    all.push_back(draw(
        "draw.polygon", "Draw a regular polygon.",
        {pointField("centre", "Centre."),
         lengthField("radius", "Distance from the centre to the vertices."),
         Field::integer("vertices", "Number of vertices.").from(3).upTo(kMostCorners).require(),
         angleField("angle", "Direction of the first vertex.", 90.0)},
        polygon, "A live shape. By default a vertex points up."));
    all.push_back(
        draw("draw.star", "Draw a star.",
             {pointField("centre", "Centre."),
              lengthField("outer", "Distance from the centre to the tips."),
              lengthField("inner", "Distance to the valleys, below outer."),
              Field::integer("tips", "Number of tips.").from(3).upTo(kMostCorners).orElse(5),
              angleField("angle", "Direction of the first tip.", 90.0)},
             star, "A live shape. By default a tip points up."));
    return all;
}

} // namespace hobel::doc::detail
