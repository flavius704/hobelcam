// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"

#include "geom/compare.h"
#include "geom/order.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <numbers>

namespace hobel::doc::detail {

namespace {

using geom::Bounds;
using geom::Contour;
using geom::Segment;
using geom::Transform;
using geom::Vec2;

constexpr auto kModifies = Command::Effect::Modifies;

// Steeper than this, a skewed shape is a sliver, and the tangent grows without bound.
constexpr double kSteepestSkew = 85.0;

// The largest factor of transform.scale. With it a shape of a micrometre can still
// grow to a metre, and the stored coordinate limit is checked anyway.
constexpr double kLargestFactor = 1e6;

// Too small to tell from a point.
bool point(const Contour& contour) {
    const Bounds bounds = contour.bounds();
    return geom::isNothing(std::max(bounds.width(), bounds.height()));
}

// A piece without any extent. A cubic that returns to its start is not one.
bool vanished(const Segment& s) {
    return s.start() == s.end() && (s.kind() != Segment::Kind::Cubic ||
                                    (s.control1() == s.start() && s.control2() == s.start()));
}

auto vanishedPieces(const Contour& contour) {
    return std::ranges::count_if(contour.segments(), vanished);
}

// The outline of a live shape with round parts, for more than one matrix.
class RoundShape {
public:
    explicit RoundShape(const Path& path) {
        // An unknown parameter may shape the outline too.
        if (!path.unknownParams.empty())
            return;
        m_ellipse = std::get_if<EllipseShape>(&path.live);
        if (const auto* r = std::get_if<RectangleShape>(&path.live); r && r->radius > 0.0)
            m_rectangle = geom::rectangleOutline({r->x, r->y}, r->width, r->height, r->radius);
    }

    // Nothing for other shapes: mapping lines loses nothing.
    std::optional<Contour> under(const Transform& matrix) const {
        if (m_ellipse)
            return geom::ellipseOutline({m_ellipse->cx, m_ellipse->cy}, m_ellipse->rx,
                                        m_ellipse->ry, matrix);
        return m_rectangle ? std::optional(m_rectangle->transformed(matrix)) : std::nullopt;
    }

private:
    const EllipseShape* m_ellipse = nullptr;
    std::optional<Contour> m_rectangle; // before any matrix
};

bool samePieces(const Contour& a, const Contour& b) {
    const auto near = [](Vec2 p, Vec2 q) { return geom::isSame(p, q); };
    return a.closed() == b.closed() &&
           std::ranges::equal(a.segments(), b.segments(), [&](const Segment& s, const Segment& t) {
               // Nearly always they are exactly equal, and that is quick to see.
               return s == t ||
                      (s.kind() == t.kind() && near(s.start(), t.start()) &&
                       near(s.end(), t.end()) &&
                       (s.kind() != Segment::Kind::Arc || near(s.pointAt(0.5), t.pointAt(0.5))) &&
                       (s.kind() != Segment::Kind::Cubic ||
                        (near(s.control1(), t.control1()) && near(s.control2(), t.control2()))));
           });
}

// The object with every contour mapped by `transform`. A live shape keeps its
// parameters, and the transform goes into its matrix, so that it stays a live shape
// and its contours stay what its parameters and matrix make.
//
// Round parts are made again instead of mapped, because the cubics that stand for them
// are only good enough for the size they were made for. But the stored outline is what
// counts (docs/hbl-format.md): one that is not what the parameters make, as another
// program may have written it, is mapped as it is.
ObjectPtr transformed(const Object& object, const Transform& transform) {
    if (const auto* group = std::get_if<Group>(&object.content)) {
        Group made;
        made.children.reserve(group->children.size());
        for (const ObjectPtr& child : group->children)
            made.children.push_back(transformed(*child, transform));
        return std::make_shared<const Object>(Object{object.id, std::move(made), object.unknown});
    }
    const Path& path = std::get<Path>(object.content);
    const bool live = !std::holds_alternative<std::monostate>(path.live);
    Path made{{},
              path.live,
              live ? geom::compose(transform, path.matrix) : path.matrix,
              path.unknownParams};
    made.contours.reserve(path.contours.size());
    if (path.contours.size() == 1) {
        const RoundShape round(path);
        if (const auto was = round.under(path.matrix);
            was && samePieces(*was, path.contours.front()))
            if (auto is = round.under(made.matrix))
                made.contours.push_back(*std::move(is));
    }
    if (made.contours.empty())
        for (const Contour& contour : path.contours)
            made.contours.push_back(contour.transformed(transform));
    return std::make_shared<const Object>(Object{object.id, std::move(made), object.unknown});
}

// A live shape's contours are remade from its parameters and matrix, so the matrix
// has to stay one that can be undone. Each step can pass that test while their
// product does not.
bool regular(const Transform& matrix) {
    const double determinant = matrix.determinant();
    return std::isfinite(matrix.a) && std::isfinite(matrix.b) && std::isfinite(matrix.c) &&
           std::isfinite(matrix.d) && std::isfinite(matrix.e) && std::isfinite(matrix.f) &&
           std::isfinite(determinant) && !geom::isExactly(determinant, 0.0);
}

bool usable(const Transform& matrix) {
    return regular(matrix) && matrix.inverse().has_value();
}

// An import may bring a matrix that is invertible but too badly conditioned for
// inverse(). It may stay so, but must not be rounded into one that is singular.
bool flattens(const Transform& was, const Transform& is) {
    return (usable(was) && !usable(is)) || (regular(was) && !regular(is));
}

// Refused if a contour would leave the stored range or shrink to a point, a piece of
// one would be rounded away, or a live shape's matrix would flatten it. Contours and
// pieces that were points already, as an import can make them, may stay points.
Result<bool> checkResult(const Object& before, const Object& after) {
    if (const auto* group = std::get_if<Group>(&before.content)) {
        const auto& children = std::get<Group>(after.content).children;
        for (std::size_t i = 0; i < group->children.size(); ++i) {
            if (auto checked = checkResult(*group->children[i], *children[i]); !checked)
                return checked;
        }
        return true;
    }
    const Path& was = std::get<Path>(before.content);
    const Path& is = std::get<Path>(after.content);
    if (const auto* unknown = std::get_if<UnknownShape>(&was.live); unknown && !unknown->hasMatrix)
        return refusal(
            "unknown_kind",
            QStringLiteral("Object %1 is of the kind \"%2\", which this version does "
                           "not know, and has no matrix to transform.")
                .arg(before.id, unknown->kind),
            QStringLiteral("Make it an ordinary path first, with arrange.convert-to-path."),
            "objects");
    if (!std::holds_alternative<std::monostate>(is.live) && flattens(was.matrix, is.matrix))
        return refusal("degenerate",
                       QStringLiteral("Object %1 would be flattened onto a line.").arg(before.id),
                       QStringLiteral("Its earlier transforms squeezed it already, so "
                                      "scale it less."),
                       "objects");
    const auto& old = was.contours;
    const auto& now = is.contours;
    for (std::size_t i = 0; i < old.size(); ++i) {
        if (!std::all_of(now[i].segments().begin(), now[i].segments().end(),
                         [](const Segment& s) { return storable(s); }))
            return refusal("out_of_range",
                           QStringLiteral("Object %1 would reach beyond %2 mm from the origin, "
                                          "the largest coordinate a project can store.")
                               .arg(before.id)
                               .arg(kLargestCoordinate),
                           {}, "objects");
        if (point(now[i]) && !point(old[i]))
            return refusal(
                "degenerate",
                QStringLiteral("A contour of object %1 would shrink to a point.").arg(before.id),
                QStringLiteral("Points %1 mm apart or closer count as one.")
                    .arg(geom::tol::kSamePoint),
                "objects");
        // draw.* refuses such an outline at that place too.
        if (vanishedPieces(now[i]) > vanishedPieces(old[i]))
            return refusal("degenerate",
                           QStringLiteral("Rounding would shrink a piece of object %1 to a point.")
                               .arg(before.id),
                           QStringLiteral("Its smallest pieces are too fine for a place so far "
                                          "from the origin."),
                           "objects");
    }
    return true;
}

} // namespace

Result<Sheet> chosenPart(const CommandContext& context, const Arguments& arguments,
                         const Sheet& whole) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    if (places.value().empty())
        return refusal("not_found", QStringLiteral("The selector names no objects."), {},
                       "objects");
    std::set<Id> chosen;
    for (const ObjectPlace& place : places.value()) {
        const Id& on = place.sheet->id;
        if (on != whole.id)
            return refusal("wrong_sheet",
                           QStringLiteral("Object %1 is on sheet %2, not on %3.")
                               .arg(place.object->id, on, whole.id),
                           QStringLiteral("Add sheet=%1 to the filters, or export the sheets one "
                                          "by one.")
                               .arg(whole.id),
                           "objects");
        chosen.insert(place.object->id);
    }
    Sheet part = whole;
    part.layers.clear();
    for (const LayerPtr& layer : whole.layers) {
        LayerPtr rest = edited(*layer, [&](Layer& l) {
            std::erase_if(l.objects,
                          [&](const ObjectPtr& object) { return !chosen.contains(object->id); });
        });
        if (!rest->objects.empty())
            part.layers.push_back(std::move(rest));
    }
    return part;
}

Result<std::vector<ObjectPlace>> editableObjects(const CommandContext& context,
                                                 const Arguments& arguments, const char* name) {
    auto places = chosenObjects(context, arguments, name);
    if (!places)
        return places;
    for (const ObjectPlace& place : places.value()) {
        if (place.layer->locked)
            return refusal("locked",
                           QStringLiteral("Object %1 is on the locked layer %2, so it cannot "
                                          "change.")
                               .arg(place.object->id, place.layer->id),
                           QStringLiteral("Unlock the layer with layer.lock, or leave its "
                                          "objects out of the selector."),
                           name);
    }
    return places;
}

Result<ObjectPtr> transformedObject(const Object& object, const Transform& transform) {
    if (!transform.inverse())
        return refusal("degenerate", QStringLiteral("These values flatten everything onto a line."),
                       {}, "objects");
    ObjectPtr result = transformed(object, transform);
    if (auto checked = checkResult(object, *result); !checked)
        return checked.error();
    return result;
}

namespace {

// Maps each object by its own transform and puts it in place. Nothing changes if one
// of them is refused.
Result<QJsonObject> applyEach(CommandContext& context, const std::vector<ObjectPlace>& places,
                              const std::function<Transform(const ObjectPlace&)>& transformOf) {
    Replacements by;
    by.reserve(qsizetype(places.size()));
    for (const ObjectPlace& place : places) {
        const Transform transform = transformOf(place);
        if (transform == Transform{})
            continue;
        auto result = transformedObject(*place.object, transform);
        if (!result)
            return result.error();
        by.insert(place.object->id, {std::move(result).value()});
    }
    replaceObjects(context.project(), by);
    return QJsonObject{};
}

Bounds boundsOf(const std::vector<ObjectPlace>& places) {
    Bounds all;
    for (const ObjectPlace& place : places)
        all.include(objectBounds(*place.object));
    return all;
}

Vec2 centre(const Bounds& bounds) {
    return {0.5 * (bounds.min.x + bounds.max.x), 0.5 * (bounds.min.y + bounds.max.y)};
}

// The point `about`, or the centre of the objects together.
Result<Vec2> aboutArgument(const Arguments& arguments, const std::vector<ObjectPlace>& places) {
    if (!arguments.has("about")) {
        const Bounds all = boundsOf(places);
        return all.empty() ? Vec2{} : centre(all);
    }
    const Vec2 about = arguments.pair("about");
    if (!storable(about))
        return refusal(
            "out_of_range",
            QStringLiteral("Coordinates can be at most %1 mm from the origin.").arg(kLargestCoordinate),
            {}, "about");
    return about;
}

// Runs a command that maps every object by one transform made from the arguments and
// the reference point.
CommandHandler withOne(std::function<Transform(const Arguments&, Vec2)> make) {
    return [make = std::move(make)](CommandContext& context,
                                    const Arguments& arguments) -> Result<QJsonObject> {
        const auto places = editableObjects(context, arguments);
        if (!places)
            return places.error();
        const auto about = aboutArgument(arguments, places.value());
        if (!about)
            return about.error();
        const Transform transform = make(arguments, about.value());
        return applyEach(context, places.value(), [&](const ObjectPlace&) { return transform; });
    };
}

Transform moveBy(const Arguments& arguments, Vec2) {
    return Transform::translation(arguments.pair("by"));
}

Transform rotation(const Arguments& arguments, Vec2 about) {
    return Transform::rotationDegrees(arguments.number("angle"), about);
}

Transform scaling(const Arguments& arguments, Vec2 about) {
    const double x = arguments.number("x");
    return Transform::scaling(x, arguments.has("y") ? arguments.number("y") : x, about);
}

// A reflection in the x axis, then a turn by twice the angle of the line, both about
// the point. Quarter and half turns are exact, so mirror lines along the axes and the
// diagonals give exact matrices.
Transform mirroring(const Arguments& arguments, Vec2 about) {
    return geom::compose(Transform::rotationDegrees(2.0 * arguments.number("angle"), about),
                         Transform::scaling(1.0, -1.0, about));
}

double tangentDegrees(double degrees) {
    return geom::isExactly(degrees, 0.0) ? 0.0 : std::tan(degrees * std::numbers::pi / 180.0);
}

// Both shears at once: x moves by its height above the point times tan(x), y by its
// distance to the right of the point times tan(y).
Transform skewing(const Arguments& arguments, Vec2 about) {
    const double x = tangentDegrees(arguments.number("x"));
    const double y = tangentDegrees(arguments.number("y"));
    return {1.0, y, x, 1.0, -x * about.y, -y * about.x};
}

// ---- align and distribute

enum class Axis { X, Y };

double low(const Bounds& bounds, Axis axis) {
    return axis == Axis::X ? bounds.min.x : bounds.min.y;
}
double high(const Bounds& bounds, Axis axis) {
    return axis == Axis::X ? bounds.max.x : bounds.max.y;
}
double middle(const Bounds& bounds, Axis axis) {
    return 0.5 * (low(bounds, axis) + high(bounds, axis));
}

Transform along(Axis axis, double distance) {
    return Transform::translation(axis == Axis::X ? Vec2{distance, 0.0} : Vec2{0.0, distance});
}

// How far a box has to move to put the edge named, or the centre, where that of `target` is.
Vec2 moveTo(const Bounds& target, const Bounds& box, const QString& edge) {
    const Vec2 middles = centre(target) - centre(box);
    if (edge == u"centre")
        return middles;
    if (edge == u"centre-x")
        return {middles.x, 0.0};
    if (edge == u"centre-y")
        return {0.0, middles.y};
    if (edge == u"left")
        return {target.min.x - box.min.x, 0.0};
    if (edge == u"right")
        return {target.max.x - box.max.x, 0.0};
    if (edge == u"bottom")
        return {0.0, target.min.y - box.min.y};
    return {0.0, target.max.y - box.max.y};
}

Result<QJsonObject> align(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    const QString edge = arguments.text("edge");
    const bool toSheet = arguments.text("to") == u"sheet";
    const bool asGroup = arguments.text("as") == u"group";
    const Bounds together = boundsOf(places.value());
    std::map<const Sheet*, Bounds> onSheet;
    if (asGroup)
        for (const ObjectPlace& place : places.value())
            onSheet[place.sheet].include(objectBounds(*place.object));
    return applyEach(context, places.value(), [&](const ObjectPlace& place) {
        const Bounds bounds = asGroup ? onSheet[place.sheet] : objectBounds(*place.object);
        if (bounds.empty())
            return Transform{};
        Bounds target = together;
        if (toSheet)
            target = {{0.0, 0.0}, {place.sheet->size.width, place.sheet->size.height}};
        const Vec2 move = moveTo(target, bounds, edge);
        // The middle of a box that was moved there can be off by the last digit. Doing it again
        // would then be a step to undo that nobody can see.
        return geom::isNothing(length(move)) ? Transform{} : Transform::translation(move);
    });
}

Result<QJsonObject> distribute(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    const Axis axis = arguments.text("axis") == u"x" ? Axis::X : Axis::Y;
    const bool byGaps = arguments.text("by") == u"gaps";

    struct Item {
        const ObjectPlace* place;
        Bounds bounds;
        std::size_t rank = 0;
    };
    std::vector<Item> items;
    for (const ObjectPlace& place : places.value()) {
        if (const Bounds bounds = objectBounds(*place.object); !bounds.empty())
            items.push_back({&place, bounds});
    }
    // Stable, so objects with the same centre keep their document order.
    std::vector<double> middles;
    for (const Item& item : items)
        middles.push_back(middle(item.bounds, axis));
    const std::vector<std::size_t> ranks = geom::ranksOf(middles);
    for (std::size_t i = 0; i < items.size(); ++i)
        items[i].rank = ranks[i];
    std::ranges::stable_sort(items, {}, &Item::rank);
    std::map<const ObjectPlace*, double> moves;
    if (items.size() > 2) {
        const std::size_t last = items.size() - 1;
        if (byGaps) {
            double sizes = 0.0;
            for (const Item& item : items)
                sizes += high(item.bounds, axis) - low(item.bounds, axis);
            const double span = high(items[last].bounds, axis) - low(items[0].bounds, axis);
            const double gap = (span - sizes) / double(last);
            double start = high(items[0].bounds, axis) + gap;
            for (std::size_t i = 1; i < last; ++i) {
                moves[items[i].place] = start - low(items[i].bounds, axis);
                start += high(items[i].bounds, axis) - low(items[i].bounds, axis) + gap;
            }
        } else {
            const double first = middle(items[0].bounds, axis);
            const double step = (middle(items[last].bounds, axis) - first) / double(last);
            for (std::size_t i = 1; i < last; ++i)
                moves[items[i].place] =
                    first + step * double(i) - middle(items[i].bounds, axis);
        }
    }
    return applyEach(context, places.value(), [&](const ObjectPlace& place) {
        const auto found = moves.find(&place);
        return found == moves.end() ? Transform{} : along(axis, found->second);
    });
}

// ---- array

// More copies than this in one call is almost certainly a mistake in the arguments,
// and would make a project too large to work with.
constexpr qint64 kMostCopies = 10000;

// The transforms that place the copies of one object, without the original's.
Result<std::vector<Transform>> arrayPlaces(const Arguments& arguments) {
    std::vector<Transform> placed;
    if (arguments.text("kind") == u"grid") {
        const qint64 columns = arguments.integer("columns");
        const qint64 rows = arguments.integer("rows");
        if (columns * rows - 1 > kMostCopies)
            return refusal("out_of_range",
                           QStringLiteral("A grid of %1 by %2 makes more than %3 copies.")
                               .arg(columns)
                               .arg(rows)
                               .arg(kMostCopies),
                           {}, "columns");
        if (columns * rows > 1 && !arguments.has("spacing"))
            return refusal("missing_argument",
                           QStringLiteral("A grid needs spacing, the distance from one copy to "
                                          "the next along x and y."),
                           {}, "spacing");
        const Vec2 spacing = arguments.has("spacing") ? arguments.pair("spacing") : Vec2{};
        for (qint64 row = 0; row < rows; ++row)
            for (qint64 column = 0; column < columns; ++column)
                if (row != 0 || column != 0)
                    placed.push_back(Transform::translation(
                        {spacing.x * double(column), spacing.y * double(row)}));
        return placed;
    }
    const qint64 count = arguments.integer("count");
    if (!arguments.has("centre"))
        return refusal("missing_argument",
                       QStringLiteral("A circular array needs the centre to turn about."), {},
                       "centre");
    const Vec2 centre = arguments.pair("centre");
    if (!storable(centre))
        return refusal("out_of_range",
                       QStringLiteral("Coordinates can be at most %1 mm from the origin.")
                           .arg(kLargestCoordinate),
                       {}, "centre");
    const double step = arguments.has("step") ? arguments.number("step") : 360.0 / double(count);
    for (qint64 i = 1; i < count; ++i)
        placed.push_back(Transform::rotationDegrees(step * double(i), centre));
    return placed;
}

Result<QJsonObject> array(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    const auto transforms = arrayPlaces(arguments);
    if (!transforms)
        return transforms.error();
    if (qint64(transforms.value().size() * places.value().size()) > kMostCopies)
        return refusal("out_of_range",
                       QStringLiteral("This would make %1 copies, more than %2.")
                           .arg(transforms.value().size() * places.value().size())
                           .arg(kMostCopies),
                       QStringLiteral("Make the array of a group of the objects, or fewer."),
                       "objects");

    Totals adding;
    for (const ObjectPlace& place : places.value()) {
        const Totals more = totals(*place.object);
        adding.objects += more.objects;
        adding.segments += more.segments;
    }
    const auto times = std::int64_t(transforms.value().size());
    if (const auto room = roomFor(context.project(),
                                  {adding.objects * times, adding.segments * times}, "objects");
        !room)
        return room.error();

    // Upright copies of a circular array move as the turn would move their centre.
    const bool upright = arguments.text("kind") == u"circle" && !arguments.boolean("turn");
    std::vector<std::vector<ObjectPtr>> copies;
    QJsonArray ids;
    for (const ObjectPlace& place : places.value()) {
        const Bounds bounds = objectBounds(*place.object);
        const Vec2 middle = bounds.empty() ? Vec2{} : centre(bounds);
        std::vector<ObjectPtr>& made = copies.emplace_back();
        for (const Transform& placing : transforms.value()) {
            const Transform transform =
                upright ? Transform::translation(placing(middle) - middle) : placing;
            auto copied = copyWithNewIds(context, *place.object);
            if (!copied)
                return copied.error();
            auto moved = transformedObject(*copied.value(), transform);
            if (!moved)
                return moved.error();
            ids.append(moved.value()->id);
            made.push_back(std::move(moved).value());
        }
    }
    insertAbove(context.project(), places.value(), std::move(copies));
    return QJsonObject{{QStringLiteral("ids"), ids}};
}

Field aboutField() {
    return Field::of(ValueType::Point, "about",
                     "The fixed point. Left out, the centre of the box around the objects.")
        .mm();
}

} // namespace

std::vector<Command> transformCommands() {
    const char* const common =
        "Groups move with everything in them. A live shape or text keeps its parameters and "
        "the transform goes into its matrix. Refused with locked if an object is on a locked "
        "layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with "
        "degenerate if a contour would shrink to a point.";
    const auto transform = [&](const char* name, const char* summary, std::vector<Field> arguments,
                               CommandHandler run, const char* details = "",
                               std::vector<Field> results = {}) {
        arguments.insert(arguments.begin(), objectsField());
        Command command = declare(name, summary, kModifies, std::move(arguments),
                                  std::move(results), std::move(run));
        const QString own = QString::fromUtf8(details);
        command.details = own.isEmpty() ? QString::fromUtf8(common)
                                        : own + u' ' + QString::fromUtf8(common);
        return command;
    };

    std::vector<Command> all;
    all.push_back(transform(
        "transform.move", "Move objects.",
        {Field::of(ValueType::Point, "by", "How far, along x and y.").mm().require()},
        withOne(moveBy)));
    all.push_back(transform(
        "transform.rotate", "Turn objects about a point.",
        {Field::number("angle", "How far, counter-clockwise.")
             .degrees()
             .from(-360.0)
             .upTo(360.0)
             .require(),
         aboutField()},
        withOne(rotation), "Quarter and half turns are exact."));
    all.push_back(transform(
        "transform.scale", "Scale objects about a point.",
        {Field::number("x", "Factor along x.").above(0.0).upTo(kLargestFactor).require(),
         Field::number("y", "Factor along y. Left out, the same as x.")
             .above(0.0)
             .upTo(kLargestFactor),
         aboutField()},
        withOne(scaling),
        "Arcs stay arcs when both factors are the same, and become cubic curves within "
        "0.001 mm otherwise. transform.mirror mirrors."));
    all.push_back(transform(
        "transform.mirror", "Mirror objects in a line through a point.",
        {Field::number("angle", "Direction of the line from +x. 90 swaps left and right, 0 top "
                                "and bottom.")
             .degrees()
             .from(-360.0)
             .upTo(360.0)
             .orElse(90.0),
         aboutField()},
        withOne(mirroring), "Lines along the axes and the diagonals give exact results."));
    all.push_back(transform(
        "transform.skew", "Slant objects about a point.",
        {Field::number("x", "Angle by which vertical lines lean, positive to the right.")
             .degrees()
             .from(-kSteepestSkew)
             .upTo(kSteepestSkew)
             .orElse(0.0),
         Field::number("y", "Angle by which horizontal lines lean, positive upwards.")
             .degrees()
             .from(-kSteepestSkew)
             .upTo(kSteepestSkew)
             .orElse(0.0),
         aboutField()},
        withOne(skewing),
        "Both at once: a point moves right by its height above the fixed point times tan(x), "
        "and up by its distance to the right of it times tan(y). Arcs become cubic curves "
        "within 0.001 mm. Refused with degenerate if the two angles flatten everything onto "
        "a line, as 45 and 45 do."));
    all.push_back(transform(
        "transform.array", "Make copies of objects in a grid or round a centre.",
        {Field::choice("kind", "A grid along x and y, or a circle.",
                       {QStringLiteral("grid"), QStringLiteral("circle")})
             .require(),
         Field::integer("columns", "Grid: how many along x, the original included.")
             .from(1)
             .upTo(double(kMostCopies + 1))
             .orElse(1),
         Field::integer("rows", "Grid: how many along y, the original included.")
             .from(1)
             .upTo(double(kMostCopies + 1))
             .orElse(1),
         Field::of(ValueType::Point, "spacing",
                   "Grid: from one copy to the next along x and y. Negative goes left or down.")
             .mm(),
         Field::integer("count", "Circle: how many, the original included.")
             .from(2)
             .upTo(double(kMostCopies + 1))
             .orElse(2),
         Field::of(ValueType::Point, "centre", "Circle: the point to turn about.").mm(),
         Field::number("step", "Circle: the angle from one copy to the next, counter-clockwise. "
                               "Left out, a full turn shared out evenly.")
             .degrees()
             .from(-360.0)
             .upTo(360.0),
         Field::boolean("turn", "Circle: turn the copies with the circle, or keep them upright.")
             .orElse(true)},
        array,
        "The original stays as the first item, and its copies go directly above it, in order: "
        "a grid row by row from the original, a circle in the direction of step. Copies get "
        "new ids at every depth, returned as ids. Refused with missing_argument without "
        "spacing for a grid larger than one, or without centre for a circle, and with "
        "out_of_range for more than 10000 copies in all, or if the project would then hold "
        "more than 1,000,000 objects or 4,000,000 segments, groups' contents included.",
        {Field::of(ValueType::Id, "ids", "The copies, object by object, in order.").many()}));
    all.push_back(transform(
        "transform.align", "Line up an edge or the centre of each object.",
        {Field::choice("edge", "Which edge or centre. centre is both ways at once.",
                       {QStringLiteral("left"), QStringLiteral("centre-x"), QStringLiteral("right"),
                        QStringLiteral("bottom"), QStringLiteral("centre-y"), QStringLiteral("top"),
                        QStringLiteral("centre")})
             .require(),
         Field::choice("to", "With the box around all the objects, or with each one's sheet.",
                       {QStringLiteral("together"), QStringLiteral("sheet")})
             .orElse(QStringLiteral("together")),
         Field::choice("as",
                       "Each object by itself, or all those on one sheet as a group, which keeps "
                       "their places in relation to each other.",
                       {QStringLiteral("each"), QStringLiteral("group")})
             .orElse(QStringLiteral("each"))},
        align,
        "What moves goes by the box around its contours, and along one axis only, except with "
        "centre. Together is the box around the objects of all sheets. An object without contours "
        "stays where it is if it moves by itself. So does what is there already, to a millionth "
        "of a millimetre."));
    all.push_back(transform(
        "transform.distribute", "Space objects evenly along x or y.",
        {Field::choice("axis", "Along which axis.", {QStringLiteral("x"), QStringLiteral("y")})
             .require(),
         Field::choice("by", "Equal steps between the centres, or equal gaps between the boxes.",
                       {QStringLiteral("centres"), QStringLiteral("gaps")})
             .orElse(QStringLiteral("centres"))},
        distribute,
        "The objects are taken in the order of their centres along the axis. The first and "
        "the last stay where they are, so fewer than three change nothing. Gaps can come out "
        "negative when the objects are wider than the space between the first and the "
        "last."));
    return all;
}

} // namespace hobel::doc::detail
