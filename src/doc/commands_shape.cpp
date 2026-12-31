// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"
#include "geom/compare.h"
#include "geom/shapes.h"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace hobel::doc::detail {

namespace {

using geom::Contour;
using geom::Transform;

QString commandFor(ObjectKind kind) {
    switch (kind) {
    case ObjectKind::Rectangle:
        return QStringLiteral("shape.rectangle");
    case ObjectKind::Ellipse:
    case ObjectKind::Circle:
        return QStringLiteral("shape.ellipse");
    case ObjectKind::Polygon:
        return QStringLiteral("shape.polygon");
    case ObjectKind::Star:
        return QStringLiteral("shape.star");
    case ObjectKind::Text:
        return QStringLiteral("shape.text");
    case ObjectKind::CurveText:
        return QStringLiteral("shape.curvetext");
    case ObjectKind::Path:
    case ObjectKind::Group:
    case ObjectKind::Unknown:
        break;
    }
    return {};
}

Error otherShape(const Object& object) {
    const ObjectKind kind = objectKind(object);
    const QString command = commandFor(kind);
    return refusal(
        "other_shape",
        command.isEmpty()
            ? QStringLiteral("Object %1 is an ordinary path, without numbers of its own.")
                  .arg(object.id)
            : QStringLiteral("Object %1 is of the kind \"%2\".").arg(object.id, kindName(kind)),
        command.isEmpty() ? QStringLiteral("The node commands change its nodes.")
                          : QStringLiteral("Use %1.").arg(command),
        "object");
}

} // namespace

std::optional<Contour> outlineOf(const Live& live, const Transform& matrix) {
    // The curves of an ellipse are only good enough for the size they are made for.
    if (const auto* e = std::get_if<EllipseShape>(&live))
        return geom::ellipseOutline({e->cx, e->cy}, e->rx, e->ry, matrix);
    std::optional<Contour> outline;
    if (const auto* r = std::get_if<RectangleShape>(&live))
        outline = geom::rectangleOutline({r->x, r->y}, r->width, r->height, r->radius);
    else if (const auto* p = std::get_if<PolygonShape>(&live))
        outline = geom::polygonOutline({p->cx, p->cy}, p->radius, p->vertices, p->angle);
    else if (const auto* s = std::get_if<StarShape>(&live))
        outline = geom::starOutline({s->cx, s->cy}, s->outer, s->inner, s->tips, s->angle);
    return outline ? std::optional(outline->transformed(matrix)) : std::nullopt;
}

// Two sizes from before the matrix are equal where they are equal on the sheet.
static double asOnTheSheet(const Transform& matrix) {
    return geom::tol::kSamePoint / matrix.largestScale();
}

Result<bool> fitting(RectangleShape& rectangle, const Transform& matrix) {
    const double most = 0.5 * std::min(rectangle.width, rectangle.height);
    if (geom::isMore(rectangle.radius, most, asOnTheSheet(matrix)))
        return refusal(
            "out_of_range",
            QStringLiteral("The radius can be at most half the shorter side, %1 mm.").arg(most), {},
            "radius");
    rectangle.radius = std::min(rectangle.radius, most);
    return true;
}

Result<bool> fitting(const StarShape& star, const Transform& matrix) {
    if (!geom::isLess(star.inner, star.outer, asOnTheSheet(matrix)))
        return refusal("out_of_range", QStringLiteral("The inner radius must be below the outer."),
                       {}, "inner");
    return true;
}

template <typename T>
Result<ObjectPlace> editableShape(const Project& project, const Arguments& arguments) {
    auto place = editablePath(project, arguments);
    if (!place)
        return place;
    const Object& object = *place.value().object;
    const Path& path = std::get<Path>(object.content);
    if (path.isFromNewer())
        return refusal(
            "unknown_kind",
            QStringLiteral("Object %1 was made by a newer version, and this one does not "
                           "know everything that shapes it.")
                .arg(object.id),
            QStringLiteral("Make it an ordinary path first, with "
                           "arrange.convert-to-path."),
            "object");
    if (!std::holds_alternative<T>(path.live))
        return otherShape(object);
    return place;
}
template Result<ObjectPlace> editableShape<TextShape>(const Project&, const Arguments&);
template Result<ObjectPlace> editableShape<CurveTextShape>(const Project&, const Arguments&);

Result<QJsonObject> changeShape(CommandContext& context, const ObjectPlace& place, Live live,
                                std::vector<Contour> contours, const char* shapeArgument) {
    const Object& object = *place.object;
    const Path& before = std::get<Path>(object.content);
    const QJsonObject result{{QStringLiteral("id"), object.id}};
    // Its outline may come from another program or another version of the font.
    if (live == before.live)
        return result;
    if (const auto checked = storableOutline(contours, shapeArgument); !checked)
        return checked.error();
    const Totals was = totals(object);
    auto made = std::make_shared<const Object>(Object{
        object.id, Path{std::move(contours), std::move(live), before.matrix, {}}, object.unknown});
    const Totals is = totals(*made);
    if (is.segments > was.segments)
        if (const auto room =
                roomFor(context.project(), {0, is.segments - was.segments}, shapeArgument);
            !room)
            return room.error();
    replaceObject(context.project(), std::move(made));
    return result;
}

Result<bool> anyGiven(const Arguments& arguments, std::initializer_list<const char*> names) {
    if (std::ranges::any_of(names, [&](const char* name) { return arguments.has(name); }))
        return true;
    return refusal("missing_argument", QStringLiteral("Give at least one value to change."), {},
                   *names.begin());
}

Command shapeCommand(const char* name, const char* summary, std::vector<Field> arguments,
                     CommandHandler run, const char* details) {
    arguments.insert(
        arguments.begin(),
        Field::of(ValueType::Id, "object", "The shape, on a layer or in a group.").require());
    Command command =
        declare(name, summary, Command::Effect::Modifies, std::move(arguments),
                {Field::of(ValueType::Id, "id", "The object.").require()}, std::move(run));
    command.details =
        QStringLiteral("What is not given stays, and so does the matrix: the values are those that "
                       "query.get shows, before the matrix turns or scales them. ") +
        QString::fromUtf8(details);
    return command;
}

namespace {

// One command: each name is an argument that sets a member of T.
template <typename T> struct Number {
    const char* name;
    std::variant<double T::*, int T::*> member;
};

template <typename T>
CommandHandler changing(std::vector<Number<T>> numbers, const char* shapeArgument) {
    return [numbers = std::move(numbers), shapeArgument](
               CommandContext& context, const Arguments& arguments) -> Result<QJsonObject> {
        if (std::ranges::none_of(numbers, [&](const auto& n) { return arguments.has(n.name); }))
            return anyGiven(arguments, {numbers.front().name}).error();
        const auto place = editableShape<T>(context.project(), arguments);
        if (!place)
            return place.error();
        const Path& path = std::get<Path>(place.value().object->content);
        T shape = std::get<T>(path.live);
        for (const Number<T>& number : numbers) {
            if (!arguments.has(number.name))
                continue;
            if (const auto* real = std::get_if<double T::*>(&number.member))
                shape.** real = arguments.number(number.name);
            else
                shape.*std::get<int T::*>(number.member) =
                    static_cast<int>(arguments.integer(number.name));
        }
        if constexpr (std::is_same_v<T, RectangleShape> || std::is_same_v<T, StarShape>)
            if (const auto fits = fitting(shape, path.matrix); !fits)
                return fits.error();
        auto outline = outlineOf(shape, path.matrix);
        if (!outline)
            return refusal("degenerate", QStringLiteral("These values do not make a shape."), {},
                           shapeArgument);
        return changeShape(context, place.value(), shape, {*std::move(outline)}, shapeArgument);
    };
}

Field length(const char* name, const char* summary) {
    return Field::number(name, summary).mm().above(0.0).upTo(kLargestCoordinate);
}

Field corners(const char* name, const char* summary) {
    return Field::integer(name, summary).from(3).upTo(kMostCorners);
}

Field angle(const char* summary) {
    return Field::number("angle", summary).degrees().from(-360.0).upTo(360.0);
}

} // namespace

std::vector<Command> shapeNumberCommands() {
    std::vector<Command> all;
    all.push_back(shapeCommand(
        "shape.rectangle", "Change the size or the corners of a rectangle.",
        {length("width", "Width."), length("height", "Height."),
         Field::number("radius", "Radius of the corners, at most half the shorter side.")
             .mm()
             .from(0.0)
             .upTo(kLargestCoordinate)},
        changing<RectangleShape>({{"width", &RectangleShape::width},
                                  {"height", &RectangleShape::height},
                                  {"radius", &RectangleShape::radius}},
                                 "width"),
        "The lower left corner stays."));
    all.push_back(shapeCommand(
        "shape.ellipse", "Change the radii of a circle or an ellipse.",
        {length("rx", "Radius along x."), length("ry", "Radius along y.")},
        changing<EllipseShape>({{"rx", &EllipseShape::rx}, {"ry", &EllipseShape::ry}}, "rx"),
        "The centre stays. A circle has two equal radii, so give both to keep it one."));
    all.push_back(shapeCommand("shape.polygon", "Change the numbers of a regular polygon.",
                               {length("radius", "Distance from the centre to the vertices."),
                                corners("vertices", "Number of vertices."),
                                angle("Direction of the first vertex.")},
                               changing<PolygonShape>({{"radius", &PolygonShape::radius},
                                                       {"vertices", &PolygonShape::vertices},
                                                       {"angle", &PolygonShape::angle}},
                                                      "radius"),
                               "The centre stays."));
    all.push_back(
        shapeCommand("shape.star", "Change the numbers of a star.",
                     {length("outer", "Distance from the centre to the tips."),
                      length("inner", "Distance to the valleys, below outer."),
                      corners("tips", "Number of tips."), angle("Direction of the first tip.")},
                     changing<StarShape>({{"outer", &StarShape::outer},
                                          {"inner", &StarShape::inner},
                                          {"tips", &StarShape::tips},
                                          {"angle", &StarShape::angle}},
                                         "outer"),
                     "The centre stays."));
    return all;
}

} // namespace hobel::doc::detail
