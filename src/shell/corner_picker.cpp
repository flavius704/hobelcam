// SPDX-License-Identifier: EUPL-1.2
#include "shell/corner_picker.h"

#include "geom/compare.h"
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
        return geom::isSame(edge.pointAt(geom::nearestParameter(edge, p)), p);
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
    // Too small to be told from the edges, but the corner is cut all the same.
    const auto fromCorner = [at = out.start()](const Segment& s) {
        return geom::distance(s.pointAt(0.5), at);
    };
    return Contour::fromSegments({*std::ranges::min_element(now, {}, fromCorner)}, false);
}

Vec2 nearestOn(const SheetIndex::Outline& outline, Vec2 point) {
    const geom::ContourPlace place = geom::nearestPlace(*outline, point);
    return (*outline).segments()[place.segment].pointAt(place.t);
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
        return Say::tr(
            "The cut would meet another part of the outline, or the outline crosses itself "
            "here.");
    case CornerResult::NotRightAngle:
        return Say::tr("This corner is not at a right angle.");
    case CornerResult::NoFit:
        return Say::tr("No such arc fits into this corner.");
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
    if (part == Part::FirstHalf)
        own.back() = own.back().split(0.5).first;
    else if (part == Part::SecondHalf)
        own.front() = own.front().split(0.5).second;
    // They follow each other as they do in the outline.
    return *Contour::fromSegments(std::move(own), false);
}

CornerPicker::Side CornerPicker::sideOf(const SheetIndex::Outline& outline, Vec2 point) {
    const Contour& contour = *outline;
    const std::size_t n = contour.segments().size();
    const auto isCorner = [&](std::size_t vertex) {
        return geom::isAtLeast(std::abs(geom::turnAt(contour, vertex)), kSideTurn,
                               geom::tol::kSameAngle);
    };
    const geom::ContourPlace place = geom::nearestPlace(contour, point);
    const std::size_t nearest = place.segment;
    Side side{outline, nearest, 1};
    while (side.count < n && !isCorner(side.first) && (side.first > 0 || contour.closed())) {
        side.first = (side.first + n - 1) % n;
        ++side.count;
    }
    for (std::size_t end = side.first + side.count;
         side.count < n && !isCorner(end % n) && (end < n || contour.closed()); ++end)
        ++side.count;
    if (side.count < n || !contour.closed())
        return side;
    if (!isCorner(side.first)) {
        side.first = 0; // whatever segment is pointed at, it is the same side
        return side;
    }
    // All of it goes from one corner back to the same one. To a person these are two sides, that
    // meet in the middle.
    const auto& segments = contour.segments();
    std::vector<double> ends;
    double length = 0.0;
    for (std::size_t i = 0; i < n; ++i)
        ends.push_back(length += segments[(side.first + i) % n].length());
    std::size_t half = 1;
    while (half + 1 < n &&
           geom::isLess(std::abs(ends[half] - length / 2), std::abs(ends[half - 1] - length / 2)))
        ++half;
    const std::size_t at = (nearest + n - side.first) % n;
    if (geom::isLess(std::min(ends[half - 1], length - ends[half - 1]), length / 4)) {
        // No two segments meet anywhere near the middle, so one is longer than all the others
        // together. Shared out whole, it would be nearly everything there is to click.
        std::size_t longest = 0;
        while (geom::isLess(ends[longest], length / 2))
            ++longest;
        const bool isSecond = at > longest || (at == longest && place.t >= 0.5);
        if (isSecond)
            return {outline, (side.first + longest) % n, n - longest, Side::Part::SecondHalf};
        return {outline, side.first, longest + 1, Side::Part::FirstHalf};
    }
    const bool isBehind = at >= half;
    return {outline, isBehind ? (side.first + half) % n : side.first, isBehind ? n - half : half};
}

std::optional<CornerPicker::Side> CornerPicker::sideAt(const SheetIndex& index, Vec2 point,
                                                       double reach) {
    const auto outline = index.outlineAt(point, reach);
    return outline ? std::optional(sideOf(*outline, point)) : std::nullopt;
}

CornerPicker::Side CornerPicker::sharedBy(const First& first, const Side& second) {
    const Vec2 at = nearestOn(first.side.outline, first.point);
    return geom::isSame(nearestOn(second.outline, at), at, geom::tol::kJoinGap)
               ? sideOf(second.outline, at)
               : first.side;
}

std::optional<CornerPicker::Corner>
CornerPicker::inCommon(const SheetIndex& index, const First& first, Side& second, Vec2 point) {
    const Vec2 at = nearestOn(first.side.outline, first.point);
    const Vec2 here = nearestOn(second.outline, point);
    for (const SheetIndex::Outline& outline : index.outlinesAt(here, geom::tol::kJoinGap)) {
        if (!geom::isSame(nearestOn(outline, at), at, geom::tol::kJoinGap))
            continue;
        const Side own = sideOf(outline, here);
        if (const auto corner = between(sideOf(outline, at), own, point)) {
            second = own;
            return corner;
        }
    }
    return std::nullopt;
}

std::optional<CornerPicker::Corner> CornerPicker::between(const Side& first, const Side& second,
                                                          Vec2 point) {
    if (first.outline != second.outline)
        return std::nullopt;
    const Contour& contour = *first.outline;
    const auto& segments = contour.segments();
    const std::size_t n = segments.size();
    if (first == second)
        return std::nullopt;
    // Of what the first side has of the segment at the corner.
    const double middle = first.count > 1 || first.part == Side::Part::Whole ? 0.5
                          : first.part == Side::Part::FirstHalf              ? 0.25
                                                                             : 0.75;
    std::optional<Corner> found;
    const auto offer = [&](std::size_t end, std::size_t start, std::size_t ofFirst) {
        // An open contour does not go on at its end. Two sides can also meet where there is no
        // corner, see sideOf().
        if (end % n != start || (!contour.closed() && (start == 0 || end >= n)) ||
            geom::isLess(std::abs(geom::turnAt(contour, start)), kSideTurn, geom::tol::kSameAngle))
            return;
        const Vec2 at = segments[start].start();
        // Two sides alone have two corners in common.
        if (found && geom::isAtLeast(geom::distance(at, point),
                                     geom::distance(segments[found->vertex].start(), point)))
            return;
        found = Corner{first.outline, start, segments[ofFirst].pointAt(middle)};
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
    // By its number, as another part of the object can have a corner at the same place.
    std::size_t number = corner.vertex;
    for (std::size_t i = 0; i < corner.outline.contour; ++i)
        number += corner.outline.drawable->contours[i].segments().size();
    look.args.insert(text("segments"), QJsonArray{qint64(number)});
    using CutterSide = geom::Side;
    CutterSide side = CutterSide::Left;
    if (args->contains(text("side"))) {
        if (!std::ranges::all_of(corner.outline.drawable->contours, &Contour::closed)) {
            look.kind = Kind::Open;
            return look;
        }
        if (geom::isExactly(contour.signedArea(), 0.0)) {
            look.kind = Kind::Crossed;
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
    check(index, true);
    auto side = sideAt(index, point, reach);
    if (!side)
        return nothing();
    Look look;
    if (!m_first) {
        look.kind = Kind::Side;
        look.side = side->contour();
        return look;
    }
    // Where outlines lie on each other, the one that the first side belongs to is meant.
    std::optional<Corner> corner;
    if (const auto& own = m_first->side.outline; side->outline != own) {
        const geom::ContourPlace place = geom::nearestPlace(*own, point);
        const Side ofOwn = sideOf(own, point);
        const bool isNear = geom::isExactlyAtMost(
            geom::distance((*own).segments()[place.segment].pointAt(place.t), point), reach);
        if (isNear && (corner = between(m_first->side, ofOwn, point)))
            side = ofOwn;
        else
            corner = between(sharedBy(*m_first, *side), *side, point);
    } else {
        corner = between(m_first->side, *side, point);
    }
    if (*side == m_first->side) {
        look.kind = Kind::Same;
        return look;
    }
    if (!corner)
        corner = inCommon(index, *m_first, *side, point);
    if (corner)
        look = lookAt(*corner, tool, args);
    else
        look.kind = Kind::Apart;
    look.side = side->contour();
    return look;
}

void CornerPicker::keep(const SheetIndex& index, Vec2 point, double reach, bool isChanging) {
    m_first.reset();
    if (auto side = sideAt(index, point, reach))
        m_first = First{std::move(*side), point, reach, isChanging};
}

void CornerPicker::expectChange() {
    if (m_first)
        m_first->isChanging = true;
}

std::optional<Contour> CornerPicker::kept() const {
    return m_first ? std::optional(m_first->side.contour()) : std::nullopt;
}

std::optional<Vec2> CornerPicker::keptAt() const {
    return m_first ? std::optional(m_first->point) : std::nullopt;
}

double CornerPicker::keptWithin() const {
    return m_first ? m_first->reach : 0.0;
}

void CornerPicker::check(const SheetIndex& index, bool isChanging) {
    if (!m_first)
        return;
    if (index.has(m_first->side.outline.drawable)) {
        m_first->isChanging = m_first->isChanging && isChanging;
        return;
    }
    const First before = *std::exchange(m_first, std::nullopt);
    if (!before.isChanging)
        return;
    keep(index, before.point, before.reach, isChanging);
    // Something else may lie there now.
    if (m_first && m_first->side.outline.drawable->id != before.side.outline.drawable->id)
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
    case Kind::Crossed:
        return Say::tr("This outline crosses itself, and neither side of it is the inside.");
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
