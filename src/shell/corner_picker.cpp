// SPDX-License-Identifier: EUPL-1.2
#include "shell/corner_picker.h"

#include "geom/intersect.h"
#include "geom/path.h"
#include "geom/tolerance.h"

#include <QCoreApplication>
#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <tuple>
#include <utility>

namespace hobel::shell {
namespace {

using geom::Contour;
using geom::CornerOutcome;
using geom::CornerResult;
using geom::Segment;
using geom::Side;
using geom::Vec2;
using Kind = CornerPicker::Look::Kind;

struct Say {
    Q_DECLARE_TR_FUNCTIONS(hobel::shell::CornerPicker)
};

constexpr double radians(double degrees) {
    return degrees * std::numbers::pi / 180.0;
}

// A curve drawn with short lines has a corner at each of them, and next to one that anybody
// would call a corner they are not what is meant.
constexpr double kSharpTurn = radians(40.0);
constexpr double kLeastTurn = radians(1.0);
// A side goes on through a turn below this.
constexpr double kSideTurn = radians(15.0);

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QJsonArray json(Vec2 point) {
    return {point.x, point.y};
}

// As the command of the tool does it at this one vertex.
CornerOutcome treat(const PathTool& tool, const QJsonObject& args, const Contour& contour,
                    std::size_t vertex, Side side, std::optional<Vec2> near) {
    const QLatin1String command(tool.command);
    const auto number = [&](const char* name) { return args.value(text(name)).toDouble(); };
    if (command == QLatin1String("corner.fillet"))
        return geom::fillet(contour, number("radius"), {vertex});
    if (command == QLatin1String("corner.chamfer"))
        return geom::chamfer(contour, number("distance"), {vertex});
    geom::CornerOptions options{
        side, number("radius") + number("clearance"), radians(geom::kUsualLargestAngle), {vertex}};
    if (command == QLatin1String("corner.dogbone"))
        return geom::dogbone(contour, options);
    options.largestAngle = radians(geom::kFlattestCorner);
    return geom::tbone(contour, options, geom::TboneEdge::Longer, radians(geom::kUsualDeviation),
                       near);
}

// What a treated contour has that lies on neither edge of the corner.
std::optional<Contour> cutOf(const Contour& before, std::size_t vertex, const Contour& after) {
    const auto& old = before.segments();
    const Segment& out = old[vertex];
    const Segment& in = old[vertex == 0 ? old.size() - 1 : vertex - 1];
    const auto isOn = [](const Segment& edge, Vec2 p) {
        return geom::distance(edge.pointAt(geom::nearestParameter(edge, p)), p) <=
               geom::tol::kSamePoint;
    };
    // The others are the same as before, so they need no closer look.
    const auto ends = [](const Segment& s) {
        return std::tuple(s.start().x, s.start().y, s.end().x, s.end().y);
    };
    std::vector<std::tuple<double, double, double, double>> known;
    known.reserve(old.size());
    for (const Segment& s : old)
        known.push_back(ends(s));
    std::ranges::sort(known);
    const auto isNew = [&](const Segment& s) {
        const Vec2 middle = s.pointAt(0.5);
        return !std::ranges::binary_search(known, ends(s)) && !isOn(in, middle) &&
               !isOn(out, middle);
    };
    const auto& now = after.segments();
    std::vector<bool> news;
    news.reserve(now.size());
    for (const Segment& s : now)
        news.push_back(isNew(s));
    const std::size_t n = now.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (!news[i] || (news[(i + n - 1) % n] && (i > 0 || after.closed())))
            continue;
        std::vector<Segment> run;
        for (std::size_t j = i; news[j % n] && run.size() < n; ++j)
            run.push_back(now[j % n]);
        return Contour::fromSegments(std::move(run), false);
    }
    return std::nullopt;
}

QString whyLeft(CornerResult why) {
    switch (why) {
    case CornerResult::NoCorner:
        return Say::tr("The outline is smooth here.");
    case CornerResult::Reachable:
        return Say::tr("This corner is too flat to need it.");
    case CornerResult::EdgeTooShort:
        return Say::tr("A side of this corner is too short for it.");
    case CornerResult::CutsContour:
        return Say::tr("The cut would meet another part of the outline.");
    case CornerResult::NotRightAngle:
        return Say::tr("This corner is not at a right angle.");
    case CornerResult::NoFit:
        return Say::tr("No such arc fits into this corner.");
    case CornerResult::CubicEdge:
        return Say::tr("A free curve ends at this corner, and it cannot be rounded.");
    case CornerResult::Treated:
        break;
    }
    return {};
}

} // namespace

Contour CornerPicker::Side::contour() const {
    const std::vector<Segment>& all = (*outline).segments();
    std::vector<Segment> own;
    for (std::size_t i = 0; i < count; ++i)
        own.push_back(all[(first + i) % all.size()]);
    // They follow each other as they do in the outline.
    return *Contour::fromSegments(std::move(own), false);
}

std::optional<CornerPicker::Side> CornerPicker::sideAt(const SheetIndex& index, Vec2 point,
                                                       double reach) {
    const auto outline = index.outlineAt(point, reach);
    if (!outline)
        return std::nullopt;
    const Contour& contour = **outline;
    const std::size_t n = contour.segments().size();
    const auto isCorner = [&](std::size_t vertex) {
        return std::abs(geom::turnAt(contour, vertex)) >= kSideTurn;
    };
    Side side{*outline, geom::nearestPlace(contour, point).segment, 1};
    while (side.count < n && !isCorner(side.first) && (side.first > 0 || contour.closed())) {
        side.first = (side.first + n - 1) % n;
        ++side.count;
    }
    for (std::size_t end = side.first + side.count;
         side.count < n && !isCorner(end % n) && (end < n || contour.closed()); ++end)
        ++side.count;
    return side;
}

std::optional<CornerPicker::Corner> CornerPicker::between(const Side& first, const Side& second,
                                                          Vec2 point) {
    if (first.outline != second.outline)
        return std::nullopt;
    const Contour& contour = *first.outline;
    const auto& segments = contour.segments();
    const std::size_t n = segments.size();
    std::optional<Corner> found;
    const auto offer = [&](std::size_t end, std::size_t start, std::size_t ofFirst) {
        // An open contour does not go on at its end.
        if (end % n != start || (!contour.closed() && (start == 0 || end >= n)))
            return;
        const Vec2 at = segments[start].start();
        // Two sides alone have two corners in common.
        if (found &&
            geom::distance(at, point) >= geom::distance(segments[found->vertex].start(), point))
            return;
        found = Corner{first.outline, start, segments[ofFirst].pointAt(0.5)};
    };
    offer(first.first + first.count, second.first, (first.first + first.count - 1) % n);
    offer(second.first + second.count, first.first, first.first);
    return found;
}

CornerPicker::Look CornerPicker::lookAt(const Corner& corner, const PathTool& tool,
                                        const std::optional<QJsonObject>& args) {
    if (args && m_known && m_known->corner == corner && m_known->tool == &tool &&
        m_known->args == *args)
        return m_known->look;
    const Contour& contour = *corner.outline;
    Look look;
    look.kind = Kind::Corner;
    look.corner = contour.segments()[corner.vertex].start();
    look.object = corner.outline.drawable->id;
    if (!args)
        return look;
    look.args = *args;
    look.args.insert(text("at"), QJsonArray{json(*look.corner)});
    using CutterSide = geom::Side;
    CutterSide side = CutterSide::Left;
    if (args->contains(text("side"))) {
        if (!std::ranges::all_of(corner.outline.drawable->contours, &Contour::closed)) {
            look.kind = Kind::Open;
            return look;
        }
        // From the other side the cutter gets into the corner anyway, so there is no choice.
        side = geom::turnAt(contour, corner.vertex) > 0.0 ? CutterSide::Left : CutterSide::Right;
        const bool isInside = (contour.signedArea() > 0.0) == (side == CutterSide::Left);
        look.args.insert(text("side"), text(isInside ? "inside" : "outside"));
    }
    if (corner.near) {
        look.args.remove(text("edge"));
        look.args.insert(text("edge_near"), json(*corner.near));
    }
    const CornerOutcome outcome = treat(tool, *args, contour, corner.vertex, side, corner.near);
    look.why = outcome.corners.empty() ? CornerResult::NoCorner : outcome.corners.front().result;
    if (look.why == CornerResult::Treated)
        look.cut = cutOf(contour, corner.vertex, outcome.contour);
    else
        look.kind = Kind::Left;
    m_known = Known{corner, &tool, *args, look};
    return look;
}

CornerPicker::Look CornerPicker::at(const SheetIndex& index, Vec2 point, double reach,
                                    const PathTool& tool, const std::optional<QJsonObject>& args) {
    const auto nothing = [&] {
        Look look;
        look.kind = index.isLockedAt(point, reach) ? Kind::Locked : Kind::Nothing;
        return look;
    };
    if (tool.clicks == PathTool::Clicks::Corner) {
        auto corner = index.cornerAt(point, reach, kSharpTurn);
        if (!corner)
            corner = index.cornerAt(point, reach, kLeastTurn);
        return corner ? lookAt({corner->outline, corner->vertex, {}}, tool, args) : nothing();
    }
    check(index);
    const auto side = sideAt(index, point, reach);
    if (!side)
        return nothing();
    Look look;
    if (!m_first)
        look.kind = Kind::Side;
    else if (*side == *m_first)
        look.kind = Kind::Same;
    else if (const auto corner = between(*m_first, *side, point))
        look = lookAt(*corner, tool, args);
    else
        look.kind = Kind::Apart;
    if (look.kind != Kind::Same)
        look.side = side->contour();
    return look;
}

void CornerPicker::keep(const SheetIndex& index, Vec2 point, double reach) {
    m_first = sideAt(index, point, reach);
}

std::optional<Contour> CornerPicker::kept() const {
    return m_first ? std::optional(m_first->contour()) : std::nullopt;
}

void CornerPicker::check(const SheetIndex& index) {
    if (m_first && !index.has(m_first->outline.drawable))
        m_first.reset();
}

QString cornerHint(const PathTool& tool, bool hasFirst, const CornerPicker::Look& look) {
    switch (look.kind) {
    case Kind::Locked:
        return Say::tr("This outline is on a locked layer.");
    case Kind::Apart:
        return Say::tr("This side is not joined to the first one. Press Escape to begin with "
                       "another.");
    case Kind::Open:
        return Say::tr("Only corners of closed outlines can be cut out.");
    case Kind::Left:
        return whyLeft(look.why);
    case Kind::Nothing:
    case Kind::Side:
    case Kind::Same:
    case Kind::Corner:
        break;
    }
    if (tool.clicks == PathTool::Clicks::Corner)
        return Say::tr("Click a corner to change only that one.");
    return hasFirst
               ? Say::tr("Now click the side that is joined to it at the corner you mean. Escape "
                         "lets go of the first one.")
               : Say::tr("For a single corner, click the side that the cut is to stick out "
                         "of, and then the side that is joined to it.");
}

} // namespace hobel::shell
