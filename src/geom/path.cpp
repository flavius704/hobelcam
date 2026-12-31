// SPDX-License-Identifier: EUPL-1.2
#include "geom/path.h"

#include "geom/compare.h"
#include "geom/intersect.h"
#include "geom/overlap.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace hobel::geom {

namespace {

bool samePlace(Vec2 p, Vec2 q) {
    return isSame(p, q);
}

// A position along a contour. Always t < 1: the end of segment i is (i + 1, 0),
// and the end of an open contour is (n, 0). On a closed one (n, 0) is (0, 0).
struct Position {
    std::size_t segment = 0;
    double t = 0.0;
    friend auto operator<=>(const Position&, const Position&) = default;
};

// std::sort() that asks in between, for the same part of the work all the time. In no order once
// `asking` stops.
template <typename T, typename Less>
void sort(std::vector<T>& all, Less less, detail::Asking& asking, double part) {
    constexpr std::size_t kRun = 50'000;
    constexpr std::size_t kStepsToSort = 20;
    const auto at = [&](std::size_t i) {
        return all.begin() + std::ptrdiff_t(std::min(i, all.size()));
    };
    for (std::size_t i = 0; i < all.size(); i += kRun) {
        if (!asking.mayGoOn(part, kStepsToSort * kRun))
            return;
        std::sort(at(i), at(i + kRun), less);
    }
    for (std::size_t run = kRun; run < all.size(); run *= 2)
        for (std::size_t i = 0; i + run < all.size(); i += 2 * run) {
            if (!asking.mayGoOn(part, 2 * run))
                return;
            std::inplace_merge(at(i), at(i + run), at(i + 2 * run), less);
        }
}

class Walk {
public:
    explicit Walk(const Contour& contour) : m_segments(contour.segments()), m_contour(contour) {}

    std::size_t count() const { return m_segments.size(); }
    bool closed() const { return m_contour.closed(); }
    Position end() const { return {closed() ? 0 : count(), 0.0}; }

    // A place moved onto the vertex it is within kSamePoint of along the contour, so no
    // cut leaves a sliver of a segment. A cubic can also come back to its ends.
    Position position(std::size_t segment, double t) const {
        const Segment& s = m_segments[segment];
        const Vec2 p = s.pointAt(t);
        const auto isShort = [&](double a, double b) { return isNothing(part(s, a, b).length()); };
        if (t <= 0.0 || (t < 1.0 && samePlace(p, s.start()) && isShort(0.0, t)))
            return {segment, 0.0};
        if (t >= 1.0 || (samePlace(p, s.end()) && isShort(t, 1.0)))
            return segment + 1 == count() && closed() ? Position{0, 0.0}
                                                      : Position{segment + 1, 0.0};
        return {segment, t};
    }

    Vec2 point(Position p) const {
        return p.segment == count() ? m_contour.end() : m_segments[p.segment].pointAt(p.t);
    }

    // The part of a segment from parameter a to b. It starts and ends exactly at
    // pointAt(), so the parts on both sides of a cut share a point.
    static Segment part(const Segment& s, double a, double b) {
        if (a <= 0.0 && b >= 1.0)
            return s;
        if (b >= 1.0)
            return s.split(a).second;
        const Segment first = s.split(b).first;
        return a <= 0.0 ? first : first.split(a / b).second.withEnds(s.pointAt(a), first.end());
    }

    // The segments from a forward to b. On a closed contour it wraps past the
    // start if b is not after a, so a == b gives the whole contour from a.
    std::vector<Segment> between(Position a, Position b) const {
        if (b > a || !closed())
            return forward(a, b);
        std::vector<Segment> result = forward(a, {count(), 0.0});
        for (const Segment& s : forward({0, 0.0}, b))
            result.push_back(s);
        return result;
    }

    // As between(), without wrapping: empty unless a is before b.
    std::vector<Segment> forward(Position a, Position b) const {
        std::vector<Segment> result;
        for (std::size_t i = a.segment; i < count() && Position{i, 0.0} < b; ++i) {
            const double from = i == a.segment ? a.t : 0.0;
            const double to = i == b.segment ? b.t : 1.0;
            if (to > from)
                result.push_back(part(m_segments[i], from, to));
        }
        return result;
    }

    double lengthBetween(Position a, Position b) const {
        double sum = 0.0;
        for (const Segment& s : between(a, b))
            sum += s.length();
        return sum;
    }

    // Two positions are one place if they lie together and so does the contour
    // between them; the two places of a self-crossing lie together but are not one.
    bool samePosition(Position a, Position b) const {
        if (!samePlace(point(a), point(b)))
            return false;
        if (b < a)
            std::swap(a, b);
        if (a == b || isNothing(lengthBetween(a, b)))
            return true;
        return closed() && isNothing(lengthBetween(b, a));
    }

    // Sorted, with positions that are one place kept once. Only some once `asking` stops.
    std::vector<Position> distinct(std::vector<Position> positions, detail::Asking& asking) const {
        sort(positions, std::less<Position>(), asking, 0.0);
        std::vector<Position> result;
        for (std::size_t i = 0; i < positions.size(); ++i) {
            constexpr std::size_t kStepsEach = 50;
            if (!asking.mayGoOn(double(i) / double(positions.size()), kStepsEach))
                break;
            if (result.empty() || !samePosition(result.back(), positions[i]))
                result.push_back(positions[i]);
        }
        // Across the start of a closed contour, with a segment there that is a sliver
        // itself.
        while (closed() && result.size() > 1 && samePosition(result.front(), result.back()))
            result.pop_back();
        return result;
    }

private:
    const std::vector<Segment>& m_segments;
    const Contour& m_contour;
};

Position positionOf(const ContourPlace& place) {
    return {place.segment, place.t};
}

Contour contourOf(std::vector<Segment> segments, bool closed) {
    // The parts come from splits that share their points exactly, so this holds.
    auto contour = Contour::fromSegments(std::move(segments), closed);
    assert(contour);
    return *std::move(contour);
}

bool validPlace(const Contour& contour, const ContourPlace& place) {
    return place.segment < contour.segments().size() && std::isfinite(place.t) && place.t >= 0.0 &&
           place.t <= 1.0;
}

// About how many simple steps the bounds of one segment take.
constexpr std::size_t kStepsForBounds = 20;

// Empty once `asking` stops.
detail::BoxTree treeOf(const std::vector<const Segment*>& segments, detail::Asking& asking) {
    std::vector<Bounds> boxes;
    boxes.reserve(segments.size());
    for (const Segment* s : segments) {
        boxes.push_back(s->bounds());
        if (!asking.mayGoOn(0.0, kStepsForBounds))
            return detail::BoxTree({});
    }
    return detail::BoxTree(std::move(boxes), asking, 0.0);
}

// About how many simple steps it takes to look for the meetings of two segments.
constexpr std::size_t kPairWork = 100;

// Parameters on `contour` where it meets the cutters or itself. Only some once `asking` stops.
std::vector<Position> meetingsOn(const Contour& contour, const std::vector<Contour>& cutters,
                                 const Walk& walk, detail::Asking& asking) {
    const auto& segments = contour.segments();
    const std::size_t n = segments.size();
    std::vector<const Segment*> own;
    for (const Segment& s : segments)
        own.push_back(&s);
    std::vector<const Segment*> others;
    const Bounds reach = contour.bounds();
    for (const Contour& cutter : cutters)
        if (!areApart(reach, cutter.bounds()))
            for (const Segment& s : cutter.segments())
                others.push_back(&s);
    const detail::BoxTree ownTree = treeOf(own, asking);
    const detail::BoxTree otherTree = treeOf(others, asking);
    if (asking.isStopped())
        return {};

    std::vector<Position> result;
    for (std::size_t i = 0; i < n; ++i) {
        const Segment& s = segments[i];
        const Bounds box = detail::grown(ownTree.box(i), tol::kSamePoint);
        const double part = double(i) / double(n);
        if (!asking.mayGoOn(part, kPairWork))
            break;
        otherTree.at(box, [&](std::size_t j) {
            for (const Meeting& m : meetings(s, *others[j]))
                result.push_back(walk.position(i, m.ta));
            return asking.mayGoOn(part, kPairWork);
        });
        // The ends of a contour that is one closed cubic are its only vertex.
        if (const auto m = selfMeeting(s);
            m && !(contour.closed() && n == 1 && m->ta <= 0.0 && m->tb >= 1.0)) {
            result.push_back(walk.position(i, m->ta));
            result.push_back(walk.position(i, m->tb));
        }
        ownTree.at(box, [&](std::size_t j) {
            if (j <= i)
                return true;
            const bool next = j == i + 1;
            const bool wraps = contour.closed() && i == 0 && j == n - 1;
            for (const Meeting& m : meetings(s, segments[j])) {
                if ((next && samePlace(m.point, s.end())) ||
                    (wraps && samePlace(m.point, s.start())))
                    continue;
                result.push_back(walk.position(i, m.ta));
                result.push_back(walk.position(j, m.tb));
            }
            return asking.mayGoOn(part, kPairWork);
        });
    }
    return result;
}

// The segment with its start moved to p, or nothing if that would collapse it. The size
// of an arc follows from its chord. That is short for much more than half a circle, and
// a small move then changes the size a lot. So such an arc is cut in the middle first.
std::optional<std::vector<Segment>> movedStart(const Segment& s, Vec2 p) {
    if (p == s.start())
        return std::vector{s};
    std::vector<Segment> parts{s};
    if (s.kind() == Segment::Kind::Arc && s.isMoreThanHalf()) {
        const auto [first, second] = s.split(0.5);
        parts = {first, second};
    }
    parts.front() = parts.front().withEnds(p, parts.front().end());
    if (samePlace(parts.front().start(), parts.front().end()))
        return std::nullopt;
    return parts;
}

std::optional<std::vector<Segment>> movedEnd(const Segment& s, Vec2 p) {
    auto parts = movedStart(s.reversed(), p);
    if (parts) {
        std::reverse(parts->begin(), parts->end());
        for (Segment& part : *parts)
            part = part.reversed();
    }
    return parts;
}

// What takes the place of two segments so that the first ends where the second starts.
struct Link {
    std::vector<Segment> before;
    std::vector<Segment> after;
};

// See Bridge::Curve.
std::optional<Segment> smooth(const Segment& before, const Segment& after) {
    const Vec2 from = before.end();
    const Vec2 to = after.start();
    const Vec2 leaving = before.endDirection();
    const Vec2 arriving = after.startDirection();
    const Vec2 chord = to - from;
    const double length = geom::length(chord);
    const auto turned = [&](Vec2 way) {
        return std::abs(std::atan2(cross(chord, way), dot(chord, way)));
    };
    // With the same angle at both ends an arc is possible, and with this reach the cubic is as
    // near to it as one can be. The flatter limit keeps the curve in the neighbourhood when the
    // ends point away from each other.
    const double angle = (turned(leaving) + turned(arriving)) / 2.0;
    const double reach = 2.0 / 3.0 * length / std::max(1.0 + std::cos(angle), 0.5);
    // How far the curve gets to the side of the straight way.
    const double beside =
        std::max(std::abs(cross(chord, leaving)), std::abs(cross(chord, arriving))) / length *
        reach;
    const bool pointAtEachOther = dot(chord, leaving) > 0.0 && dot(chord, arriving) > 0.0;
    // One that has to turn back needs some room for it, or it runs over the ends.
    if (isSomething(beside, pointAtEachOther ? tol::kSamePoint : tol::kCurve))
        return Segment::cubic(from, from + reach * leaving, to - reach * arriving, to);
    if (pointAtEachOther)
        return Segment::line(from, to);
    return std::nullopt;
}

// Ends that meet get no line or curve of their own, which would be too short for any use.
bool meet(Vec2 p, Vec2 q) {
    return isAtMost(distance(p, q), tol::kJoinGap);
}

// Moves the two ends together.
Link link(const Segment& before, const Segment& after) {
    const Vec2 a = before.end();
    const Vec2 b = after.start();
    if (samePlace(a, b)) {
        if (auto moved = movedStart(after, a))
            return {{before}, *std::move(moved)};
        if (auto moved = movedEnd(before, b))
            return {*std::move(moved), {after}};
    } else {
        const Vec2 m = midpoint(a, b);
        auto newBefore = movedEnd(before, m);
        auto newAfter = movedStart(after, m);
        if (newBefore && newAfter)
            return {*std::move(newBefore), *std::move(newAfter)};
    }
    // Moving the ends would collapse a segment.
    return {{before, Segment::line(a, b)}, {after}};
}

struct Chain {
    std::optional<Contour> contour;
    // Instead of it, the joints that Bridge::Curve has no curve for. Joint i is behind piece i.
    std::vector<std::size_t> apart;
};

// Joins the pieces in order, and the last to the first if `closed`.
Chain chain(const std::vector<std::vector<Segment>>& pieces, bool closed, Bridge bridge) {
    std::vector<Segment> moved;
    const auto add = [&](const std::vector<Segment>& segments, std::size_t from = 0) {
        moved.insert(moved.end(), segments.begin() + static_cast<std::ptrdiff_t>(from),
                     segments.end());
    };
    const auto isBridged = [&](const Segment& before, const Segment& after) {
        return bridge != Bridge::Move && !meet(before.end(), after.start());
    };
    // All moving comes first: it can turn the segment on the other side of a gap, and a curve
    // has to follow that.
    struct Gap {
        std::size_t joint;
        std::size_t at; // the segment behind it
    };
    std::vector<Gap> gaps;
    add(pieces.front());
    for (std::size_t i = 1; i < pieces.size(); ++i) {
        const std::vector<Segment>& piece = pieces[i];
        if (isBridged(moved.back(), piece.front())) {
            gaps.push_back({i - 1, moved.size()});
            add(piece);
            continue;
        }
        const Link joint = link(moved.back(), piece.front());
        moved.pop_back();
        add(joint.before);
        add(joint.after);
        add(piece, 1);
    }
    if (closed && isBridged(moved.back(), moved.front())) {
        gaps.push_back({pieces.size() - 1, moved.size()});
    } else if (closed) {
        if (moved.size() == 1) {
            // Both ends of one segment would move, which could collapse it.
            const auto halves = moved.front().split(0.5);
            moved = {halves.first, halves.second};
        }
        const Link joint = link(moved.back(), moved.front());
        const std::vector<Segment> middle(moved.begin() + 1, moved.end() - 1);
        moved = joint.after;
        add(middle);
        add(joint.before);
        for (Gap& gap : gaps)
            gap.at += joint.after.size() - 1;
    }

    Chain result;
    std::vector<Segment> all;
    std::size_t next = 0;
    for (const Gap& gap : gaps) {
        for (; next < gap.at; ++next)
            all.push_back(moved[next]);
        const Segment& before = moved[gap.at - 1];
        const Segment& after = moved[gap.at % moved.size()];
        const auto between = bridge == Bridge::Line ? Segment::line(before.end(), after.start())
                                                    : smooth(before, after);
        if (between)
            all.push_back(*between);
        else
            result.apart.push_back(gap.joint);
    }
    for (; next < moved.size(); ++next)
        all.push_back(moved[next]);
    if (result.apart.empty())
        result.contour = contourOf(std::move(all), closed);
    return result;
}

double effectiveGap(double gap) {
    return std::isfinite(gap) && gap > 0.0 ? gap : 0.0;
}

bool withinGap(Vec2 a, Vec2 b, double gap) {
    return isAtMost(distance(a, b), gap);
}

} // namespace

ContourPlace nearestPlace(const Contour& contour, Vec2 p) {
    const auto& segments = contour.segments();
    std::vector<double> places;
    std::vector<double> distances;
    for (const Segment& segment : segments) {
        places.push_back(nearestParameter(segment, p));
        distances.push_back(distance(segment.pointAt(places.back()), p));
    }
    // Of places equally near the first along the contour, wherever it lies on the sheet.
    const double least = std::ranges::min(distances);
    std::size_t best = 0;
    while (best + 1 < distances.size() && !isAtMost(distances[best], least))
        ++best;
    // Where the line comes still nearer behind the end of a segment, it is the same place. It does
    // so only if it sets out towards `p`: along an arc around `p` all places are equally near.
    const auto goesTowards = [p](const Segment& next) {
        return isSomething(dot(p - next.start(), next.startDirection()));
    };
    while (best + 1 < segments.size() && isExactly(places[best], 1.0) &&
           goesTowards(segments[best + 1]) && isExactlyLess(distances[best + 1], distances[best]))
        ++best;
    ContourPlace result{best, places[best]};
    // And where it comes still nearer before the start of a closed contour. Looked for from there,
    // or it could be another place just as near, at the far end of the last segment.
    if (contour.closed() && best == 0 && isExactly(places[0], 0.0)) {
        double nearest = distances[0];
        for (std::size_t i = segments.size(); i-- > 0;) {
            const Segment back = segments[i].reversed();
            if (!goesTowards(back))
                break;
            const double t = nearestParameter(back, p);
            const double away = distance(back.pointAt(t), p);
            if (!isExactlyLess(away, nearest))
                break;
            nearest = away;
            result = {i, 1.0 - t};
            if (!isExactly(t, 1.0))
                break;
        }
    }
    return result;
}

PathOutcome split(const Contour& contour, const std::vector<ContourPlace>& places) {
    const Walk walk(contour);
    std::vector<Position> cuts;
    for (const ContourPlace& place : places) {
        if (!validPlace(contour, place))
            return {PathResult::BadPlace, {}};
        const Position p = walk.position(place.segment, place.t);
        if (!contour.closed() && (p == Position{0, 0.0} || p == walk.end()))
            continue;
        cuts.push_back(p);
    }
    const GoesOn always;
    detail::Asking asking(always);
    cuts = walk.distinct(std::move(cuts), asking);
    if (cuts.empty())
        return {PathResult::Unchanged, {}};

    PathOutcome outcome;
    if (contour.closed()) {
        for (std::size_t k = 0; k < cuts.size(); ++k)
            outcome.contours.push_back(
                contourOf(walk.between(cuts[k], cuts[(k + 1) % cuts.size()]), false));
        return outcome;
    }
    Position from{0, 0.0};
    for (const Position cut : cuts) {
        outcome.contours.push_back(contourOf(walk.between(from, cut), false));
        from = cut;
    }
    outcome.contours.push_back(contourOf(walk.between(from, walk.end()), false));
    return outcome;
}

Trimmer::Trimmer(Contour target, const std::vector<Contour>& cutters, const GoesOn& goesOn)
    : m_target(std::move(target)) {
    const Walk walk(m_target);
    detail::Asking asking(goesOn);
    constexpr double kMet = 0.9; // the part of the work that finds the meetings
    asking.begin(0.0, kMet);
    std::vector<Position> met = meetingsOn(m_target, cutters, walk, asking);
    asking.begin(kMet, 1.0);
    met = walk.distinct(std::move(met), asking);
    m_isStopped = asking.isStopped();
    if (m_isStopped)
        return;
    for (const Position p : met)
        m_met.push_back({p.segment, p.t});
}

Trimmer::Piece Trimmer::pieceAt(Vec2 near) const {
    if (m_isStopped)
        return {PathResult::Stopped, {}, {}};
    if (!std::isfinite(near.x) || !std::isfinite(near.y))
        return {PathResult::BadPlace, {}, {}};
    if (m_met.empty())
        return {PathResult::NoIntersection, {}, {}};
    const Walk walk(m_target);
    const ContourPlace nearest = nearestPlace(m_target, near);
    const Position at = walk.position(nearest.segment, nearest.t);
    for (const ContourPlace& met : m_met)
        if (samePlace(walk.point(positionOf(met)), walk.point(at)))
            return {PathResult::AtIntersection, {}, {}};

    const auto after =
        std::upper_bound(m_met.begin(), m_met.end(), at,
                         [](Position p, const ContourPlace& met) { return p < positionOf(met); });
    const bool isFirst = after == m_met.begin();
    const bool isLast = after == m_met.end();
    if (m_target.closed())
        return {m_met.size() == 1 ? PathResult::WouldVanish : PathResult::Done,
                isFirst ? m_met.back() : *(after - 1), isLast ? m_met.front() : *after};
    const ContourPlace start{0, 0.0};
    const ContourPlace end{walk.count(), 0.0};
    const ContourPlace from = isFirst ? start : *(after - 1);
    const ContourPlace to = isLast ? end : *after;
    return {from == start && to == end ? PathResult::WouldVanish : PathResult::Done, from, to};
}

PathOutcome Trimmer::left(Vec2 near) const {
    const Piece piece = pieceAt(near);
    PathOutcome outcome{piece.result, {}};
    if (piece.result != PathResult::Done)
        return outcome;
    const Walk walk(m_target);
    const Position from = positionOf(piece.from);
    const Position to = positionOf(piece.to);
    if (m_target.closed()) {
        outcome.contours.push_back(contourOf(walk.between(to, from), false));
        return outcome;
    }
    if (from != Position{0, 0.0})
        outcome.contours.push_back(contourOf(walk.between({0, 0.0}, from), false));
    if (to != walk.end())
        outcome.contours.push_back(contourOf(walk.between(to, walk.end()), false));
    return outcome;
}

PathOutcome Trimmer::removed(Vec2 near) const {
    const Piece piece = pieceAt(near);
    PathOutcome outcome{piece.result, {}};
    if (piece.result == PathResult::WouldVanish)
        outcome.contours.push_back(m_target);
    else if (piece.result == PathResult::Done)
        outcome.contours.push_back(
            contourOf(Walk(m_target).between(positionOf(piece.from), positionOf(piece.to)), false));
    return outcome;
}

PathOutcome trim(const Contour& target, const std::vector<Contour>& cutters, Vec2 near,
                 const GoesOn& goesOn) {
    return Trimmer(target, cutters, goesOn).left(near);
}

PathOutcome extend(const Contour& contour, ContourEnd end, const std::vector<Contour>& boundaries) {
    if (contour.closed())
        return {PathResult::Closed, {}};
    if (end == ContourEnd::Start) {
        PathOutcome outcome = extend(contour.reversed(), ContourEnd::End, boundaries);
        for (Contour& c : outcome.contours)
            c = c.reversed();
        return outcome;
    }
    std::vector<Segment> segments = contour.segments();
    const Segment last = segments.back();
    if (last.kind() == Segment::Kind::Cubic)
        return {PathResult::CubicEnd, {}};

    // Everything the end can run into: the boundaries and the contour itself.
    std::vector<const Segment*> obstacles;
    Bounds reach = contour.bounds();
    for (const Contour& b : boundaries) {
        reach.include(b.bounds());
        for (const Segment& s : b.segments())
            obstacles.push_back(&s);
    }
    for (const Segment& s : contour.segments())
        obstacles.push_back(&s);

    const Vec2 tip = last.end();
    double farthest = 0.0;
    for (const Vec2 corner :
         {reach.min, reach.max, Vec2{reach.min.x, reach.max.y}, Vec2{reach.max.x, reach.min.y}})
        farthest = std::max({farthest, distance(corner, tip), distance(corner, last.start())});
    // Twice the farthest corner reaches past everything there is.
    const double past = 2.0 * farthest;

    // The way the end may run, in order. An arc has turned by `before` where the run starts,
    // counted from its own start, turns by `turn` along it, and has `left` to go to a full circle
    // where it ends. The segment cannot tell its turn: a very flat arc is made a line.
    struct Run {
        Segment way;
        double before = 0.0;
        double turn = 0.0;
        double left = 0.0;
    };
    std::vector<Run> runs;
    std::optional<Run> overTheCut;
    const bool isArc = last.kind() == Segment::Kind::Arc;
    const double side = isArc && last.sweep() < 0.0 ? -1.0 : 1.0;
    const double turned = isArc ? std::abs(last.sweep()) : 0.0;
    const double rest = 2.0 * std::numbers::pi - turned;
    if (!isArc) {
        runs.push_back({Segment::line(tip, tip + last.endDirection() * past), 0.0, 1.0});
    } else if (const double radius = last.radius(); past < 0.5 * radius) {
        // An almost flat arc has its centre so far away that places found from there are off by
        // more than tol::kSamePoint. So the parts near all the others, after the end and before
        // the start, are made without it. The circle between them is out of reach.
        const double turn = 2.0 * std::asin(past / (2.0 * radius));
        const double bulge = side * std::tan(turn / 4.0);
        const Vec2 ahead = rotated(last.endDirection(), side * turn / 2.0) * past;
        const Vec2 behind = rotated(last.startDirection(), -side * turn / 2.0) * past;
        runs.push_back({Segment::arc(tip, tip + ahead, bulge), turned, turn, rest - turn});
        runs.push_back({Segment::arc(last.start() - behind, last.start(), bulge),
                        2.0 * std::numbers::pi - turn, turn, 0.0});
    } else {
        // In two halves, so neither is close to a full turn.
        const Vec2 centre = last.centre();
        const Vec2 half = centre + rotated(tip - centre, side * rest / 2.0);
        const double bulge = side * std::tan(rest / 8.0);
        runs.push_back({Segment::arc(tip, half, bulge), turned, rest / 2.0, rest / 2.0});
        runs.push_back(
            {Segment::arc(half, last.start(), bulge), turned + rest / 2.0, rest / 2.0, 0.0});
        // The end of a half counts as met by everything within tol::kSamePoint of it, also by
        // what runs along there and neither begins nor ends. So what meets something at the cut
        // is asked for with a third half, for which the cut is a place like any other. Only if it
        // is so short that all of it counts as met by one place, it cannot tell.
        const Vec2 from = centre + rotated(tip - centre, side * rest / 4.0);
        const Vec2 to = centre + rotated(half - centre, side * rest / 4.0);
        if (!isSame(from, tip, 4.0 * tol::kSamePoint))
            overTheCut = {Segment::arc(from, to, bulge), turned + rest / 4.0, rest / 2.0,
                          rest / 4.0};
    }

    // What comes before an arc often runs smoothly into it. The larger the circle, the farther from
    // there rounding can find the two to meet, but no farther than they stay together. `joined` are
    // the segments that do, the nearest first, each with how far from the arc that is at most.
    // With curvatures that differ by d, and tol::kSamePoint = s, two that part without a kink stay
    // together for sqrt(2 s / d). With a tiny one to the other side they are at most s apart, meet
    // again, and part for good after 1 + sqrt(2) times that.
    constexpr double kWithAKink = 2.5;
    struct Joined {
        const Segment* segment;
        double together;
    };
    std::vector<Joined> joined;
    // At the largest coordinates the calculation knows no place to tol::kSamePoint: each of the two
    // compared is off by some units in the last place.
    constexpr double kUnits = 16.0;
    const auto touches = [](const Segment& segment, Vec2 p) {
        const double known = kUnits * std::numeric_limits<double>::epsilon() *
                             std::max(std::abs(p.x), std::abs(p.y));
        return isSame(segment.pointAt(nearestParameter(segment, p)), p,
                      std::max(tol::kSamePoint, known));
    };
    // Whether `a` runs along `b` between two of its places, themselves left out.
    const auto runsAlong = [&](const Segment& a, double from, double to, const Segment& b) {
        return std::ranges::all_of(std::array{0.25, 0.5, 0.75}, [&](double part) {
            return touches(b, a.pointAt(std::lerp(from, to, part)));
        });
    };
    double alongTheCircle = 0.0;
    for (std::size_t i = segments.size() - 1; isArc && i-- > 0;) {
        const Segment& before = contour.segments()[i];
        const double curvature = side / last.radius();
        double apartBy = std::abs(curvature);
        if (before.kind() == Segment::Kind::Arc)
            apartBy = std::abs(curvature - std::copysign(1.0 / before.radius(), before.sweep()));
        // The one before that counts only if this one is on the circle from end to end.
        // If little is left of the circle, the last run can be shorter than this one.
        const bool isOnCircle =
            std::ranges::all_of(std::array{0.0, 0.25, 0.5, 0.75}, [&](double t) {
                return std::ranges::any_of(
                    runs, [&](const Run& run) { return touches(run.way, before.pointAt(t)); });
            });
        // On the same circle it is no neighbour but in the way. Rounded coordinates give it a
        // slightly other radius. It is the same circle still if it stays there for much longer
        // than a line could, together with those after it.
        constexpr double kMuchLonger = 10.0;
        alongTheCircle += before.length();
        const bool isSame =
            isNothing(apartBy, tol::kSameCurvature * std::abs(curvature)) ||
            (isOnCircle &&
             alongTheCircle > kMuchLonger * std::sqrt(2.0 * tol::kSamePoint / std::abs(curvature)));
        const double together = isSame
                                    ? 0.0
                                    : distance(before.end(), last.start()) +
                                          kWithAKink * std::sqrt(2.0 * tol::kSamePoint / apartBy);
        joined.push_back({&before, std::max(tol::kJoinGap, together)});
        if (isSame || !isOnCircle)
            break;
    }

    const std::optional<Vec2> cut =
        overTheCut ? std::optional(runs.front().way.end()) : std::nullopt;
    struct Stop {
        Vec2 point;
        double sweep; // of the arc up to there
        double left;  // to a full circle
    };
    std::optional<Stop> first;
    for (const Segment* obstacle : obstacles) {
        const auto neighbour =
            std::ranges::find(joined, obstacle, [](const Joined& each) { return each.segment; });
        // Takes the first meeting on the run that counts. Says whether there was one at the cut.
        const auto look = [&](const Run& run) {
            const Segment& way = run.way;
            if (samePlace(way.start(), way.end()) ||
                (first && isExactlyAtMost(first->sweep, run.before)) ||
                areApart(way.bounds(), obstacle->bounds()))
                return false;
            // Two that touch smoothly are so close there that rounding moves the place where they
            // are found to meet along both. It is still the one place.
            const auto meetsAt = [&](const Meeting& m, double t) {
                const Vec2 place = way.pointAt(t);
                return samePlace(m.point, place) ||
                       (isLess(distance(m.point, place), tol::kJoinGap) &&
                        touches(*obstacle, place) && runsAlong(way, m.ta, t, *obstacle));
            };
            // What lies between a neighbour and the arc is on the circle, or it would not be one.
            const auto leadsToTheStart = [&](const Meeting& m) {
                return neighbour != joined.end() &&
                       isExactlyLess(distance(m.point, last.start()), neighbour->together) &&
                       runsAlong(way, m.ta, nearestParameter(way, obstacle->end()), *obstacle);
            };
            const bool isOverTheCut = overTheCut && &run == &*overTheCut;
            bool isAtTheCut = false;
            for (const Meeting& m : meetings(way, *obstacle)) {
                if (isOverTheCut) {
                    // It has ends of its own, and there the halves know better.
                    if (samePlace(m.point, way.start()) || samePlace(m.point, way.end()))
                        continue;
                } else if (cut && samePlace(m.point, *cut)) {
                    isAtTheCut = true;
                    continue;
                }
                const double sweep = run.before + run.turn * m.ta;
                if (first && isExactlyAtMost(first->sweep, sweep))
                    continue;
                // Not where it already ends; and an arc never closes on itself. If little is left
                // of the circle, a neighbour can be along all of it, so every run has to ask.
                if ((&run == &runs.front() && meetsAt(m, 0.0)) ||
                    (isArc && &run == &runs.back() && meetsAt(m, 1.0)) || leadsToTheStart(m))
                    continue;
                // Near a full circle what is left says it more exactly.
                first = {m.point, sweep, run.left + run.turn * (1.0 - m.ta)};
            }
            return isAtTheCut;
        };
        bool isAtTheCut = false;
        for (const Run& run : runs)
            isAtTheCut = look(run) || isAtTheCut;
        if (isAtTheCut)
            look(*overTheCut);
    }
    if (!first)
        return {PathResult::NoBoundary, {}};
    if (!isArc) {
        segments.back() = Segment::line(last.start(), first->point);
    } else {
        const double bulge = isExactlyLess(first->sweep, first->left)
                                 ? std::tan(first->sweep / 4.0)
                                 : 1.0 / std::tan(first->left / 4.0);
        segments.back() = Segment::arc(last.start(), first->point, side * bulge);
    }
    return {PathResult::Done, {contourOf(std::move(segments), false)}};
}

bool isStraight(const Contour& contour) {
    const auto& segments = contour.segments();
    if (!std::ranges::all_of(segments,
                             [](const Segment& s) { return s.kind() == Segment::Kind::Line; }))
        return false;
    const Vec2 start = contour.start();
    Vec2 farthest = start;
    for (const Segment& s : segments)
        if (isExactlyLess(distance(start, farthest), distance(start, s.end())))
            farthest = s.end();
    const Vec2 along = farthest - start;
    const double size = length(along);
    return std::ranges::all_of(segments, [&](const Segment& s) {
        return isNothing(std::abs(cross(along, s.end() - start)), tol::kCurve * size);
    });
}

bool enclosesNothing(const Contour& contour) {
    const double size = contour.length();
    if (!(size > 0.0))
        return true;
    // In a tiny shape everything is within the tolerance of everything else, so it is looked at
    // enlarged.
    constexpr double kLargeEnough = 100.0 * tol::kCurve;
    const double scale = std::max(1.0, kLargeEnough / size);
    const Contour large =
        scale > 1.0 ? contour.transformed(Transform::scaling(scale, scale, contour.start()))
                    : contour;
    if (isStraight(large))
        return true;
    const std::vector<Segment>& segments = large.segments();
    std::vector<Bounds> boxes;
    boxes.reserve(segments.size());
    for (const Segment& s : segments)
        boxes.push_back(s.bounds());
    const detail::BoxTree tree(std::move(boxes));

    // Most contours are told by their first segment. Only one that runs over the same place
    // thousands of times gets here.
    const std::size_t mostPairs = 100'000 + 16 * segments.size();
    std::size_t pairs = 0;
    // To compare curves takes a hundred times as long as lines, so their number does not grow with
    // the contour. This many take a few seconds.
    constexpr std::size_t kMostCurves = 100'000;
    std::size_t curves = 0;
    double alone = 0.0; // the length of what has no way back
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const Segment& segment = segments[i];
        // Where others begin (or end) to run along this one, and which way they go.
        std::vector<std::pair<double, int>> changes{{0.0, 0}, {1.0, 0}};
        tree.at(detail::grown(tree.box(i), tol::kCurve), [&](std::size_t k) {
            if (k == i)
                return true;
            const Segment& other = segments[k];
            if (++pairs > mostPairs)
                return false;
            if (!detail::canOverlap(segment, tree.box(i), other, tree.box(k)))
                return true;
            const bool areLines =
                segment.kind() == Segment::Kind::Line && other.kind() == Segment::Kind::Line;
            if (!areLines && ++curves > kMostCurves)
                return false;
            for (const detail::Stretch& along : detail::commonStretches(segment, other)) {
                const auto on = [&](double part) {
                    return nearestParameter(other,
                                            segment.pointAt(std::lerp(along.from, along.to, part)));
                };
                const int way = on(0.25) < on(0.75) ? 1 : -1;
                changes.emplace_back(along.from, way);
                changes.emplace_back(along.to, -way);
            }
            return true;
        });
        if (pairs > mostPairs || curves > kMostCurves)
            return false;
        std::ranges::sort(changes);
        int ways = 1;
        for (std::size_t c = 0; c + 1 < changes.size(); ++c) {
            ways += changes[c].second;
            if (ways != 0 && changes[c + 1].first > changes[c].first)
                alone += detail::part(segment, changes[c].first, changes[c + 1].first).length();
        }
        if (isMore(alone, tol::kJoinGap))
            return false;
    }
    return true;
}

bool runsBack(const Segment& before, const Segment& after, double width) {
    const bool beforeIsShorter = isAtMost(before.length(), after.length());
    const Segment& shorter = beforeIsShorter ? before : after;
    const Segment& longer = beforeIsShorter ? after : before;
    // Near where they meet everything is close, so a short one has to be closer.
    width = std::min(width, shorter.length() / 8.0);
    // One that only crosses the other is not beside it in all of these places. Directions would
    // not tell: in a tight bend a true copy has another one at the nearest point.
    return std::ranges::all_of(std::array{0.5, 0.25, 0.75}, [&](double t) {
        const Vec2 place = shorter.pointAt(t);
        return isSame(longer.pointAt(nearestParameter(longer, place)), place, width);
    });
}

namespace {

// Finds points near a point without looking at all of them.
class Places {
public:
    explicit Places(double reach) : m_reach(reach) {}
    void add(Vec2 p, std::size_t value) { m_cells[cell(p)].push_back({p, value}); }
    // visit(value) for those within the distance, until it returns false.
    template <typename F> void near(Vec2 p, F&& visit) const {
        const Cell middle = cell(p);
        for (const double dx : {0.0, -1.0, 1.0})
            for (const double dy : {0.0, -1.0, 1.0}) {
                const auto found = m_cells.find({middle.first + dx, middle.second + dy});
                if (found == m_cells.end())
                    continue;
                for (const auto& [q, value] : found->second)
                    if (isExactlyAtMost(distance(p, q), m_reach) && !visit(value))
                        return;
            }
    }

private:
    // Whole numbers, exact for every coordinate a project can store.
    using Cell = std::pair<double, double>;
    struct Hash {
        std::size_t operator()(const Cell& c) const {
            return std::hash<double>()(c.first) * 31 + std::hash<double>()(c.second);
        }
    };
    Cell cell(Vec2 p) const { return {std::floor(p.x / m_reach), std::floor(p.y / m_reach)}; }

    double m_reach;
    std::unordered_map<Cell, std::vector<std::pair<Vec2, std::size_t>>, Hash> m_cells;
};

} // namespace

JoinOutcome join(const std::vector<Contour>& contours, double gap, JoinRule rule, Bridge bridge,
                 const GoesOn& goesOn) {
    // The nearest of two are joined at any distance, and their other ends if they meet.
    gap = rule == JoinRule::NearestOfTwo ? tol::kJoinGap : effectiveGap(gap);
    JoinOutcome outcome;
    detail::Asking asking(goesOn);
    // Finding what is near an end, or putting a contour into its chain, takes about a microsecond.
    constexpr std::size_t kStepsEach = 500;
    const auto stopped = [] {
        JoinOutcome none;
        none.isStopped = true;
        return none;
    };
    const double reach = upTo(gap); // as withinGap()
    // End e is the start of contour e / 2 if e is even, its end if odd.
    const auto endPoint = [&](std::size_t e) {
        const Contour& c = contours[e / 2];
        return e % 2 == 0 ? c.start() : c.end();
    };
    // The parts of the work, each up to the part of all of it that is done after it.
    constexpr double kPlaced = 0.1;
    constexpr double kLookedUp = 0.35;
    constexpr double kPaired = 0.45;
    constexpr double kLinked = 0.55;
    const auto part = [&](double from, double to, std::size_t i) {
        return detail::partOfAll(from, to, double(i) / double(contours.size()));
    };
    std::vector<std::size_t> ends;
    for (std::size_t i = 0; i < contours.size(); ++i) {
        if (!contours[i].closed()) {
            ends.push_back(2 * i);
            ends.push_back(2 * i + 1);
        }
    }

    struct Pair {
        double distance;
        Vec2 middle;
        std::size_t a, b;
    };
    std::vector<Pair> pairs;
    // The segment at an end, towards it.
    const auto last = [&](std::size_t e) {
        const auto& segments = contours[e / 2].segments();
        return e % 2 == 0 ? segments.front().reversed() : segments.back();
    };
    const auto addPair = [&](std::size_t a, std::size_t b) {
        const Vec2 p = endPoint(a);
        const Vec2 q = endPoint(b);
        if (bridge == Bridge::Curve && !meet(p, q) && !smooth(last(a), last(b).reversed())) {
            outcome.straight.push_back(midpoint(p, q));
            return;
        }
        pairs.push_back({distance(p, q), midpoint(p, q), std::min(a, b), std::max(a, b)});
    };
    if (rule == JoinRule::OnlyPairs) {
        Places places(reach);
        for (const std::size_t e : ends) {
            if (!asking.mayGoOn(part(0.0, kPlaced, e / 2), kStepsEach))
                return stopped();
            places.add(endPoint(e), e);
        }
        Places reported(reach);
        constexpr std::size_t kNobody = static_cast<std::size_t>(-1);
        std::vector<std::size_t> only(2 * contours.size(), kNobody);
        for (const std::size_t e : ends) {
            if (!asking.mayGoOn(part(kPlaced, kLookedUp, e / 2), kStepsEach))
                return stopped();
            std::size_t others = 0;
            places.near(endPoint(e), [&](std::size_t other) {
                if (other != e) {
                    ++others;
                    only[e] = other;
                }
                return others < 2;
            });
            if (others < 2)
                continue;
            only[e] = kNobody;
            bool isNew = true;
            reported.near(endPoint(e), [&](std::size_t) { return isNew = false; });
            if (isNew) {
                reported.add(endPoint(e), e);
                outcome.crowded.push_back(endPoint(e));
            }
        }
        // Two lines side by side can get a line or a curve at their ends, but not be moved
        // onto each other.
        const double doubled =
            bridge == Bridge::Move ? std::max(reach, tol::kCurve) : tol::kJoinGap;
        for (const std::size_t e : ends) {
            if (!asking.mayGoOn(part(kLookedUp, kPaired, e / 2), kStepsEach / 2))
                return stopped();
            if (only[e] == kNobody || only[e] < e || only[only[e]] != e)
                continue;
            // One segment whose own ends meet is a loop.
            const bool isLoop = only[e] / 2 == e / 2 && contours[e / 2].segments().size() == 1;
            if (!isLoop && runsBack(last(e), last(only[e]).reversed(), doubled))
                outcome.doubled.push_back(midpoint(endPoint(e), endPoint(only[e])));
            else
                addPair(e, only[e]);
        }
    } else {
        if (ends.size() == 4) {
            // Each with the other end of both contours, so that two of them share no end.
            struct Way {
                std::size_t a, b;
                double distance;
                Vec2 middle;
            };
            std::vector<Way> ways;
            for (const std::size_t a : {ends[0], ends[1]})
                for (const std::size_t b : {ends[2], ends[3]})
                    ways.push_back({a, b, distance(endPoint(a), endPoint(b)),
                                    midpoint(endPoint(a), endPoint(b))});
            const double least = std::ranges::min(ways, {}, &Way::distance).distance;
            std::erase_if(ways, [&](const Way& w) { return isMore(w.distance, least); });
            const Way first = std::ranges::min(ways, [](const Way& x, const Way& y) {
                return !isSame(x.middle.x, y.middle.x) ? x.middle.x < y.middle.x
                                                       : x.middle.y < y.middle.y;
            });
            const bool isShared = std::ranges::any_of(
                ways, [&](const Way& w) { return (w.a == first.a) != (w.b == first.b); });
            if (isShared) {
                outcome.crowded.push_back(first.middle);
            } else {
                const auto addUnlessDoubled = [&](std::size_t a, std::size_t b) {
                    if (runsBack(last(a), last(b).reversed(), tol::kJoinGap))
                        outcome.doubled.push_back(midpoint(endPoint(a), endPoint(b)));
                    else
                        addPair(a, b);
                };
                addUnlessDoubled(first.a, first.b);
                const std::size_t otherA = first.a ^ 1;
                const std::size_t otherB = first.b ^ 1;
                if (meet(endPoint(otherA), endPoint(otherB)))
                    addUnlessDoubled(otherA, otherB);
            }
        }
    }
    const auto isBefore = [](const Pair& x, const Pair& y) {
        return std::tie(x.distance, x.middle.x, x.middle.y, x.a, x.b) <
               std::tie(y.distance, y.middle.x, y.middle.y, y.a, y.b);
    };
    sort(pairs, isBefore, asking, kPaired);
    if (asking.isStopped())
        return stopped();

    constexpr std::size_t kNone = static_cast<std::size_t>(-1);
    std::vector<std::size_t> linked(2 * contours.size(), kNone);
    std::vector<std::size_t> group(contours.size());
    std::vector<double> lengths(contours.size()); // of the chain, at its root
    for (std::size_t i = 0; i < group.size(); ++i) {
        if (!asking.mayGoOn(kLinked, kStepsEach / 5 * contours[i].segments().size()))
            return stopped();
        group[i] = i;
        lengths[i] = contours[i].length();
    }
    const auto root = [&](std::size_t i) {
        while (group[i] != i)
            i = group[i] = group[group[i]];
        return i;
    };
    for (const Pair& pair : pairs) {
        if (!asking.mayGoOn(kLinked, kStepsEach / 5))
            return stopped();
        if (linked[pair.a] != kNone || linked[pair.b] != kNone)
            continue;
        const std::size_t from = root(pair.a / 2);
        const std::size_t to = root(pair.b / 2);
        if (from != to) {
            group[from] = to;
            lengths[to] += lengths[from];
        } else if (isExactlyAtMost(lengths[to], reach)) {
            // Within one chain the only free ends are its own two, so this would close it.
            // These are near each other only because the whole chain is that short.
            continue;
        }
        linked[pair.a] = pair.b;
        linked[pair.b] = pair.a;
    }

    std::vector<bool> used(contours.size(), false);
    for (std::size_t i = 0; i < contours.size();) {
        if (!asking.mayGoOn(part(kLinked, 1.0, i), kStepsEach))
            return stopped();
        if (used[i]) {
            ++i;
            continue;
        }
        if (contours[i].closed() || (linked[2 * i] == kNone && linked[2 * i + 1] == kNone)) {
            outcome.contours.push_back(contours[i]);
            outcome.sources.push_back({i});
            ++i;
            continue;
        }
        // An oriented piece: contour index and whether it runs backwards.
        struct Piece {
            std::size_t index;
            bool reversed;
            std::size_t head() const { return 2 * index + (reversed ? 1 : 0); }
            std::size_t tail() const { return 2 * index + (reversed ? 0 : 1); }
        };
        std::vector<Piece> forward{{i, false}};
        bool closed = false;
        while (true) {
            const std::size_t other = linked[forward.back().tail()];
            if (other == kNone)
                break;
            if (other / 2 == i) {
                closed = true;
                break;
            }
            forward.push_back({other / 2, other % 2 == 1});
        }
        std::vector<Piece> backward;
        if (!closed) {
            Piece current{i, false};
            while (true) {
                const std::size_t other = linked[current.head()];
                if (other == kNone)
                    break;
                current = {other / 2, other % 2 == 0};
                backward.push_back(current);
            }
        }
        std::vector<std::vector<Segment>> pieces;
        std::vector<std::size_t> sources;
        std::vector<Piece> order(backward.rbegin(), backward.rend());
        order.insert(order.end(), forward.begin(), forward.end());
        for (const Piece& piece : order) {
            pieces.push_back(piece.reversed ? contours[piece.index].reversed().segments()
                                            : contours[piece.index].segments());
            sources.push_back(piece.index);
        }
        std::size_t length = order.size();
        for (const auto& piece : pieces)
            length += piece.size();
        if (!asking.mayGoOn(part(kLinked, 1.0, i), kStepsEach * length))
            return stopped();
        Chain made = chain(pieces, closed, bridge);
        if (!made.contour) {
            // There was a curve before other ends were moved. Without these joints it is tried
            // again, as what is left of the chain can be moved differently.
            for (const std::size_t joint : made.apart) {
                const std::size_t a = order[joint].tail();
                const std::size_t b = order[(joint + 1) % order.size()].head();
                outcome.straight.push_back(midpoint(endPoint(a), endPoint(b)));
                linked[a] = linked[b] = kNone;
            }
            continue;
        }
        if (closed && enclosesNothing(*made.contour)) {
            // Open it says the same, so the ends that are farthest apart stay as they are.
            using Joint = std::tuple<double, double, double, std::size_t>;
            Joint widest{-1.0, 0.0, 0.0, 0};
            for (std::size_t joint = 0; joint < order.size(); ++joint) {
                const Vec2 a = endPoint(order[joint].tail());
                const Vec2 b = endPoint(order[(joint + 1) % order.size()].head());
                const Vec2 middle = midpoint(a, b);
                widest = std::max(widest, Joint{distance(a, b), middle.x, middle.y, joint});
            }
            const auto [apart, x, y, joint] = widest;
            outcome.doubled.push_back({x, y});
            linked[order[joint].tail()] = kNone;
            linked[order[(joint + 1) % order.size()].head()] = kNone;
            continue;
        }
        for (const std::size_t source : sources)
            used[source] = true;
        outcome.contours.push_back(*std::move(made.contour));
        outcome.sources.push_back(std::move(sources));
        ++i;
    }
    return outcome;
}

PathOutcome close(const Contour& contour, double gap, Bridge bridge) {
    if (contour.closed())
        return {PathResult::Closed, {}};
    if (bridge == Bridge::Move || withinGap(contour.start(), contour.end(), effectiveGap(gap)))
        return {PathResult::Done, {*chain({contour.segments()}, true, Bridge::Move).contour}};
    std::vector<Segment> segments = contour.segments();
    const auto bridged = bridge == Bridge::Line ? Segment::line(contour.end(), contour.start())
                                                : smooth(segments.back(), segments.front());
    if (!bridged)
        return {PathResult::NoCurve, {}};
    segments.push_back(*bridged);
    return {PathResult::Done, {contourOf(std::move(segments), true)}};
}

} // namespace hobel::geom
