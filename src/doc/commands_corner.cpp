// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include "geom/boolean.h"
#include "geom/corner.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <map>
#include <numbers>
#include <set>
#include <tuple>

namespace hobel::doc::detail {
namespace {

using geom::Contour;
using geom::CornerOutcome;
using geom::CornerResult;
using geom::Side;
using geom::Vec2;

constexpr auto kModifies = Command::Effect::Modifies;

double radians(double degrees) {
    return degrees * std::numbers::pi / 180.0;
}

const char* reasonName(CornerResult result) {
    switch (result) {
    case CornerResult::Treated:
        break;
    case CornerResult::NoCorner:
        return "no_corner";
    case CornerResult::Reachable:
        return "reachable";
    case CornerResult::EdgeTooShort:
        return "edge_too_short";
    case CornerResult::CutsContour:
        return "cuts_contour";
    case CornerResult::NotRightAngle:
        return "not_right_angle";
    case CornerResult::NoFit:
        return "no_fit";
    }
    return "";
}

// On which side of each contour of the chosen objects there is no material, when they are read
// together as the outlines of parts and of the holes in them.
class Nesting {
public:
    // False if no sound outline can be made.
    bool read(const std::vector<Contour>& contours, const geom::GoesOn& goesOn) {
        const auto parts = geom::mergeOverlaps({contours, geom::FillRule::EvenOdd}, goesOn);
        if (!parts)
            return false;
        for (const Contour& contour : *parts)
            for (const geom::Segment& s : contour.segments())
                m_edges[ends(s)].push_back(s);
        return true;
    }

    // Nothing if another contour crosses or covers this one.
    std::optional<Side> emptySide(const Contour& contour) const {
        std::optional<Side> side;
        for (const geom::Segment& s : contour.segments()) {
            // The material is on the left of what the merged outlines hold.
            const bool same = holds(s);
            const bool backwards = holds(s.reversed());
            const Side here = same ? Side::Right : Side::Left;
            if (same == backwards || (side && *side != here))
                return std::nullopt;
            side = here;
        }
        return side;
    }

private:
    using Ends = std::tuple<double, double, double, double>;
    static Ends ends(const geom::Segment& s) {
        return {s.start().x, s.start().y, s.end().x, s.end().y};
    }
    bool holds(const geom::Segment& s) const {
        const auto found = m_edges.find(ends(s));
        return found != m_edges.end() && std::ranges::count(found->second, s) > 0;
    }

    std::map<Ends, std::vector<geom::Segment>> m_edges;
};

// What was looked at and left alone, and how many corners were made.
class Reports {
public:
    void add(const Id& object, Vec2 at, const char* reason) {
        ++m_skippedTotal;
        if (m_skipped.size() < kMostPerPage)
            m_skipped.append(QJsonObject{{QStringLiteral("object"), object},
                                         {QStringLiteral("at"), QJsonArray{at.x, at.y}},
                                         {QStringLiteral("reason"), QString::fromLatin1(reason)}});
    }
    void add(const Id& object, const Contour& contour, const std::vector<geom::CornerReport>& all) {
        for (const geom::CornerReport& report : all) {
            if (report.result == CornerResult::Treated)
                ++m_treated;
            else
                add(object,
                    report.vertex < contour.segments().size()
                        ? contour.segments()[report.vertex].start()
                        : contour.end(),
                    reasonName(report.result));
        }
    }
    QJsonObject json() const {
        return {{QStringLiteral("treated"), m_treated},
                {QStringLiteral("skipped"), m_skipped},
                {QStringLiteral("skipped_total"), m_skippedTotal}};
    }

private:
    qint64 m_treated = 0;
    qint64 m_skippedTotal = 0;
    QJsonArray m_skipped;
};

// The corners that the argument "at" or "segments" names, or every one.
class ChosenCorners {
public:
    explicit ChosenCorners(const Arguments& arguments) {
        m_all = !arguments.has("at") && !arguments.has("segments");
        if (arguments.has("segments"))
            for (const QJsonValue& value : arguments.list("segments"))
                m_numbers.insert(std::size_t(value.toInteger()));
        if (!arguments.has("at"))
            return;
        for (const QJsonValue& value : arguments.list("at")) {
            const QJsonArray pair = value.toArray();
            m_points.push_back({{pair[0].toDouble(), pair[1].toDouble()}, false});
        }
    }
    bool all() const { return m_all; }
    // The vertices of this contour that are named. The end of an open contour counts as one
    // after its last segment. The contours of an object have to come one after the other, as
    // the numbers go on from one to the next.
    std::vector<std::size_t> on(const Contour& contour) {
        std::vector<std::size_t> found;
        const auto look = [&](std::size_t vertex, Vec2 at) {
            bool near = false;
            for (Point& point : m_points)
                if (geom::distance(point.at, at) <= geom::tol::kJoinGap)
                    near = point.found = true;
            if (near)
                found.push_back(vertex);
        };
        const auto& segments = contour.segments();
        for (std::size_t i = 0; i < segments.size(); ++i)
            if (m_numbers.contains(m_passed + i))
                found.push_back(i);
            else
                look(i, segments[i].start());
        m_passed += segments.size();
        if (!contour.closed())
            look(segments.size(), contour.end());
        return found;
    }
    // Refused with not_found if there was nothing for one of the points or numbers.
    Result<bool> allFound() const {
        if (!m_numbers.empty() && *m_numbers.rbegin() >= m_passed)
            return refusal("not_found",
                           QStringLiteral("There is no segment %1. The object has %2, counted "
                                          "from 0.")
                               .arg(*m_numbers.rbegin())
                               .arg(m_passed),
                           QStringLiteral("query.segments lists them."), "segments");
        for (const Point& point : m_points)
            if (!point.found)
                return refusal("not_found",
                               QStringLiteral("There is no corner of these objects within %1 mm "
                                              "of %2,%3.")
                                   .arg(geom::tol::kJoinGap)
                                   .arg(point.at.x)
                                   .arg(point.at.y),
                               QStringLiteral("query.segments gives the points of an object."),
                               "at");
        return true;
    }

private:
    struct Point {
        Vec2 at;
        bool found = false;
    };
    bool m_all = true;
    std::vector<Point> m_points;
    std::set<std::size_t> m_numbers;
    std::size_t m_passed = 0; // segments of the contours before
};

QString treating() {
    return QStringLiteral("Working on corners");
}

// Treats one contour. `vertices` is empty for all of them.
using Treat = std::function<CornerOutcome(const Contour&, Side, std::vector<std::size_t> vertices,
                                          const geom::GoesOn&)>;
// On which side of a contour of that sheet the cutter runs; nothing if that cannot be told.
using SideOf = std::function<std::optional<Side>(const Sheet&, const Contour&)>;

std::size_t segmentsOf(const std::vector<ObjectPlace>& places) {
    std::int64_t count = 0;
    for (const ObjectPlace& place : places)
        count += totals(*place.object).segments;
    return std::size_t(count);
}

Result<QJsonObject> treatCorners(CommandContext& context, Work& work, Stretch stretch,
                                 const Arguments& arguments, const std::vector<ObjectPlace>& places,
                                 const SideOf& sideOf, const Treat& treat) {
    if (arguments.has("segments")) {
        if (arguments.has("at"))
            return refusal("invalid_params",
                           QStringLiteral("Give either at or segments, not both."), {}, "segments");
        if (places.size() != 1)
            return refusal("invalid_params",
                           QStringLiteral("segments counts those of one object, and these are %1.")
                               .arg(places.size()),
                           QStringLiteral("Name one object, or use at."), "segments");
    }
    ChosenCorners chosen(arguments);
    Reports reports;
    std::int64_t more = 0;
    const double all = double(std::max<std::size_t>(segmentsOf(places), 1));
    std::size_t done = 0;
    std::vector<ObjectPtr> results;
    for (const ObjectPlace& place : places) {
        auto made = withPaths(
            place.object, [&](const Object& object) -> Result<std::optional<std::vector<Contour>>> {
                std::vector<Contour> contours = std::get<Path>(object.content).contours;
                bool changed = false;
                for (Contour& contour : contours) {
                    const std::size_t count = contour.segments().size();
                    const Stretch part =
                        stretch.part(double(done) / all, double(done + count) / all);
                    done += count;
                    if (!work.goesOn(part.from))
                        return CommandContext::cancelled();
                    std::vector<std::size_t> vertices;
                    if (!chosen.all()) {
                        vertices = chosen.on(contour);
                        if (vertices.empty())
                            continue;
                    }
                    const auto side = sideOf(*place.sheet, contour);
                    if (!side) {
                        reports.add(object.id, contour.start(), "unclear_side");
                        continue;
                    }
                    CornerOutcome outcome =
                        treat(contour, *side, std::move(vertices), work.during(part));
                    if (work.isCancelled())
                        return CommandContext::cancelled();
                    reports.add(object.id, contour, outcome.corners);
                    if (std::ranges::count(outcome.corners, CornerResult::Treated,
                                           &geom::CornerReport::result) == 0)
                        continue;
                    more += std::int64_t(outcome.contour.segments().size()) - std::int64_t(count);
                    contour = std::move(outcome.contour);
                    changed = true;
                }
                if (!changed)
                    return std::optional<std::vector<Contour>>();
                return std::optional(std::move(contours));
            });
        if (!made)
            return made.error();
        if (made.value() != place.object)
            results.push_back(std::move(made).value());
    }
    if (const auto found = chosen.allFound(); !found)
        return found.error();
    if (const auto room = roomFor(context.project(), {0, more}, "objects"); !room)
        return room.error();
    for (ObjectPtr& result : results)
        replaceObject(context.project(), std::move(result));
    return reports.json();
}

CommandHandler rounding(const char* size, CornerOutcome (*treat)(const Contour&, double,
                                                                 const std::vector<std::size_t>&,
                                                                 const geom::GoesOn&)) {
    return
        [size, treat](CommandContext& context, const Arguments& arguments) -> Result<QJsonObject> {
            const auto places = editableObjects(context, arguments);
            if (!places)
                return places.error();
            const double by = arguments.number(size);
            Work work(context, treating());
            return treatCorners(
                context, work, {}, arguments, places.value(),
                [](const Sheet&, const Contour&) { return Side::Left; },
                [&](const Contour& contour, Side, const std::vector<std::size_t>& vertices,
                    const geom::GoesOn& goesOn) { return treat(contour, by, vertices, goesOn); });
        };
}

// For dogbone and T-bone: the side of every contour, by the argument "side".
Result<SideOf> cutterSide(Work& work, Stretch stretch, const Arguments& arguments,
                          const std::vector<ObjectPlace>& places) {
    // Contours by sheet, since those of one sheet say nothing about another's.
    std::map<const Sheet*, std::vector<Contour>> bySheet;
    for (const ObjectPlace& place : places) {
        std::vector<ObjectPtr> paths;
        collectPaths(place.object, paths);
        for (const ObjectPtr& object : paths)
            for (const Contour& contour : std::get<Path>(object->content).contours) {
                if (!contour.closed())
                    return refusal("open_contour",
                                   QStringLiteral("Object %1 has an open contour, which has no "
                                                  "inside.")
                                       .arg(object->id),
                                   QStringLiteral("Close it, or leave it out by adding the term "
                                                  "\"closed\" to the selector."),
                                   "objects");
                bySheet[place.sheet].push_back(contour);
            }
    }
    const QString wanted = arguments.text("side");
    if (wanted != u"nesting") {
        const bool inside = wanted == u"inside";
        return SideOf([inside](const Sheet&, const Contour& contour) -> std::optional<Side> {
            const double area = contour.signedArea();
            if (area == 0.0)
                return std::nullopt;
            return (area > 0.0) == inside ? Side::Left : Side::Right;
        });
    }
    std::map<const Sheet*, Nesting> nesting;
    std::size_t index = 0;
    for (const auto& [sheet, contours] : bySheet)
        if (!nesting[sheet].read(contours, work.during(stretch.step(index++, bySheet.size()))))
            return work.failed(
                refusal("not_computable",
                        QStringLiteral("Which of these contours lie inside others cannot be "
                                       "told."),
                        QStringLiteral("Say inside or outside instead."), "side"));
    return SideOf([nesting = std::move(nesting)](const Sheet& sheet, const Contour& contour) {
        return nesting.at(&sheet).emptySide(contour);
    });
}

using Cut =
    std::function<CornerOutcome(const Contour&, const geom::CornerOptions&, const geom::GoesOn&)>;

Result<QJsonObject> cutCorners(CommandContext& context, const Arguments& arguments,
                               double largestAngle, const Cut& cut) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    // Merging the contours takes about as long as cutting their corners.
    const double sidesFound = arguments.text("side") == u"nesting" ? 0.5 : 0.0;
    Work work(context, treating());
    const auto sideOf = cutterSide(work, {0.0, sidesFound}, arguments, places.value());
    if (!sideOf)
        return sideOf.error();
    geom::CornerOptions options;
    options.radius = arguments.number("radius") + arguments.number("clearance");
    options.largestAngle = largestAngle;
    return treatCorners(context, work, {sidesFound, 1.0}, arguments, places.value(), sideOf.value(),
                        [&](const Contour& contour, Side side, std::vector<std::size_t> vertices,
                            const geom::GoesOn& goesOn) {
                            options.cutter = side;
                            options.vertices = std::move(vertices);
                            return cut(contour, options, goesOn);
                        });
}

Result<QJsonObject> dogbone(CommandContext& context, const Arguments& arguments) {
    return cutCorners(context, arguments, radians(arguments.number("largest_angle")),
                      &geom::dogbone);
}

Result<QJsonObject> tbone(CommandContext& context, const Arguments& arguments) {
    const double deviation = radians(arguments.number("largest_deviation"));
    const QString edge = arguments.text("edge");
    const geom::TboneEdge on = edge == u"longer"       ? geom::TboneEdge::Longer
                               : edge == u"shorter"    ? geom::TboneEdge::Shorter
                               : edge == u"horizontal" ? geom::TboneEdge::Horizontal
                                                       : geom::TboneEdge::Vertical;
    std::optional<Vec2> near;
    if (arguments.has("edge_near"))
        near = arguments.pair("edge_near");
    // Every corner the cutter cannot reach is looked at, so that those too far from a right
    // angle are reported.
    return cutCorners(context, arguments, radians(geom::kFlattestCorner),
                      [&](const Contour& contour, const geom::CornerOptions& options,
                          const geom::GoesOn& goesOn) {
                          return geom::tbone(contour, options, on, deviation, near, goesOn);
                      });
}

} // namespace

std::vector<Command> cornerCommands() {
    const auto withDetails = [](Command command, const QString& details) {
        command.details = details;
        return command;
    };
    const auto length = [](const char* name, const char* summary) {
        return Field::number(name, summary).mm().above(geom::tol::kSamePoint).require();
    };
    const Field at = Field::of(ValueType::Point, "at",
                               "Only the corners at these points, instead of every corner.")
                         .mm()
                         .many(1, kMostPerPage);
    const Field segments =
        Field::integer("segments", "Instead of at: only the corners where these segments of the "
                                   "one object start, counted from 0 as query.segments lists them.")
            .from(0)
            .many(1, kMostPerPage);
    const std::vector<Field> results{
        Field::integer("treated", "How many corners changed.").require(),
        Field::of(ValueType::Object, "skipped",
                  "Corners left as they were, each with object, at and reason, at most 1024.")
            .many()
            .require(),
        Field::integer("skipped_total", "How many were left as they were.").require()};
    const QString common = QStringLiteral(
        " Each point in at has to be within 0.01 mm of a corner, or the command is refused with "
        "not_found. It means every corner that is so near, also of several contours; segments can "
        "tell them apart. Objects keep their ids; one that changes becomes an ordinary path, and "
        "one without a corner to change stays as it is. Refused with locked if an object is on a "
        "locked layer.");
    const QString smooth = QStringLiteral(" Without at or segments, a corner that turns by less "
                                          "than about 0.06 degrees is left alone: smooth "
                                          "joins whose numbers were rounded look like that.");
    const QString reasons = QStringLiteral(
        " The reasons for a skipped corner: no_corner, edge_too_short, cuts_contour (the cut "
        "would meet another part of the contour)");

    const QString through = QStringLiteral(" Also cuts_contour: in a closed contour, another part "
                                           "passes through the corner that would be cut off, or "
                                           "its two edges cross there.");

    const Field side =
        Field::choice(
            "side",
            "Where the cutter runs: inside each contour, outside it, or outside parts "
            "and inside the holes in them, by how the contours are nested.",
            {QStringLiteral("inside"), QStringLiteral("outside"), QStringLiteral("nesting")})
            .require();
    const Field clearance =
        Field::number("clearance", "Added to the radius.").mm().from(0).orElse(0);
    const QString nesting = QStringLiteral(
        " With side nesting, the contours of all the objects on a sheet are read together: the "
        "outermost are parts, those inside them holes, and so on. A contour that another one "
        "crosses is skipped with unclear_side. Refused with open_contour if a contour is open.");

    std::vector<Command> all;
    all.push_back(withDetails(
        declare("corner.fillet", "Round corners with an arc.", kModifies,
                {objectsField(), length("radius", "The radius of the arc."), at, segments}, results,
                rounding("radius", &geom::fillet)),
        QStringLiteral("The arc touches both edges, on corners that point outwards and inwards "
                       "alike.") +
            smooth + common + reasons +
            QStringLiteral(" and no_fit (no such arc touches both edges).") + through));
    all.push_back(withDetails(
        declare("corner.chamfer", "Cut corners off with a line.", kModifies,
                {objectsField(),
                 length("distance", "From the corner to the cut, straight, on both edges."), at,
                 segments},
                results, rounding("distance", &geom::chamfer)),
        QStringLiteral("Corners that point outwards and inwards are treated alike.") + smooth +
            common + reasons + QStringLiteral(".") + through));
    all.push_back(withDetails(
        declare("corner.dogbone",
                "Cut corners out so that a round cutter leaves room for a "
                "square part.",
                kModifies,
                {objectsField(), length("radius", "The radius of the cutter."), clearance, side,
                 Field::number("largest_angle", "Corners flatter than this are left alone.")
                     .degrees()
                     .above(0)
                     .upTo(geom::kFlattestCorner)
                     .orElse(geom::kUsualLargestAngle),
                 at, segments},
                results, dogbone),
        QStringLiteral(
            "Only corners the cutter cannot reach are cut: seen from its side, those "
            "that point away from it. The cutter's centre moves along the bisector until "
            "its edge touches the corner.") +
            nesting + common + reasons +
            QStringLiteral(" and, for a corner that is named, reachable (or flatter than "
                           "largest_angle).")));
    all.push_back(withDetails(
        declare("corner.t-bone",
                "Cut corners out along one edge, so that the cut shows on one "
                "side only.",
                kModifies,
                {objectsField(), length("radius", "The radius of the cutter."), clearance, side,
                 Field::choice("edge", "The edge the cutter's centre lies on.",
                               {QStringLiteral("longer"), QStringLiteral("shorter"),
                                QStringLiteral("horizontal"), QStringLiteral("vertical")})
                     .orElse(QStringLiteral("longer")),
                 Field::of(ValueType::Point, "edge_near",
                           "Instead of edge, which then means nothing: of the two edges of a "
                           "corner, the centre lies on the one nearer to this point. If both are "
                           "equally near, on the one that reaches further left at the corner, "
                           "or else further down. A single closed curve counts as two edges, "
                           "one from each end to its middle.")
                     .mm(),
                 Field::number("largest_deviation",
                               "How far from 90 degrees a corner may be to be cut.")
                     .degrees()
                     .from(0)
                     .upTo(45)
                     .orElse(geom::kUsualDeviation),
                 at, segments},
                results, tbone),
        QStringLiteral("Only corners the cutter cannot reach are cut: seen from its side, those "
                       "that point away from it. The centre is the radius away from the corner.") +
            nesting + common + reasons +
            QStringLiteral(", not_right_angle and, for a corner that is named, reachable.")));
    return all;
}

} // namespace hobel::doc::detail
