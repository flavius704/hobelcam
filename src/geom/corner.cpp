// SPDX-License-Identifier: EUPL-1.2
#include "geom/corner.h"

#include "geom/compare.h"
#include "geom/intersect.h"
#include "geom/order.h"
#include "geom/overlap.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <utility>

namespace hobel::geom {
namespace {

// About how many simple steps these take, for detail::Asking.
constexpr std::size_t kVertex = 1000; // and what depends on its surroundings comes on top
constexpr std::size_t kMeeting = 500; // of two segments
constexpr std::size_t kEdge = 100;    // to find what is near it

struct Method {
    enum class Kind { Dogbone, Tbone, Fillet, Chamfer };
    Kind kind = Kind::Dogbone;
    TboneEdge edge = TboneEdge::Longer;
    double largestDeviation = 0.0;
    std::optional<Vec2> near{}; // instead of `edge`

    // Fillet and chamfer replace the corner on either side of the turn; dogbone and
    // T-bone add to it on the cutter's side only.
    bool replaces() const { return kind == Kind::Fillet || kind == Kind::Chamfer; }
};

// A place on the closed shape a corner's cut takes in, which starts and ends at the
// corner. The corner itself is {0, 0} as a start and {size, 0} as an end.
struct Place {
    std::size_t piece = 0;
    double s = 0.0;
};

bool before(Place a, Place b) {
    return a.piece < b.piece || (a.piece == b.piece && a.s < b.s);
}

// Where the shape's outline crosses an edge.
struct Exit {
    double t = 0.0; // on the edge
    Vec2 point;
    Place place;
};

// Counter-clockwise, starting and ending exactly at p.
std::vector<Segment> circleThrough(Vec2 p, Vec2 centre) {
    const Vec2 opposite = centre * 2.0 - p;
    return {Segment::arc(p, opposite, 1.0), Segment::arc(opposite, p, 1.0)};
}

// The area a disc of radius r sweeps moving along `along` from distance `reach` of p
// to distance r, counter-clockwise from p. The disc at r touches p.
std::vector<Segment> slot(Vec2 p, Vec2 along, double r, double reach) {
    const Vec2 side = perpendicular(along) * r;
    const Vec2 nearCentre = p + along * r;
    const Vec2 farCentre = p + along * reach;
    const double quarter = std::tan(std::numbers::pi / 8.0);
    return {Segment::arc(p, nearCentre - side, quarter),
            Segment::line(nearCentre - side, farCentre - side),
            Segment::arc(farCentre - side, farCentre + side, 1.0),
            Segment::line(farCentre + side, nearCentre + side),
            Segment::arc(nearCentre + side, p, quarter)};
}

bool finite(const std::vector<Segment>& shape) {
    return std::all_of(shape.begin(), shape.end(), [](const Segment& segment) {
        return std::isfinite(segment.start().x) && std::isfinite(segment.start().y) &&
               std::isfinite(segment.end().x) && std::isfinite(segment.end().y);
    });
}

Bounds boundsOf(const std::vector<Segment>& segments) {
    Bounds box;
    for (const Segment& segment : segments)
        box.include(segment.bounds());
    return box;
}

// The points within r of the spine from a to b, the area of a cut. For a disc a and b
// are its centre.
struct Swept {
    Vec2 a;
    Vec2 b;
    double r = 0.0;

    // -1 inside, 1 outside, 0 within kSamePoint of the outline.
    int side(Vec2 p) const {
        const Vec2 spine = b - a;
        const double span = dot(spine, spine);
        const double s = span > 0.0 ? std::clamp(dot(p - a, spine) / span, 0.0, 1.0) : 0.0;
        const double d = distance(p, a + spine * s) - r;
        return isLess(d, 0.0) ? -1 : isMore(d, 0.0) ? 1 : 0;
    }
};

// Where the shape's outline meets the edge, nearest the corner p first, which is the
// edge's end if atEnd and its start otherwise. Meetings at p itself do not count,
// and a meeting where two pieces of the shape join counts once.
std::vector<Exit> meetingsAlong(const Segment& edge, const std::vector<Segment>& shape, Vec2 p,
                                bool atEnd) {
    std::vector<Exit> all;
    for (std::size_t piece = 0; piece < shape.size(); ++piece)
        for (const Meeting& meeting : meetings(edge, shape[piece]))
            if (!isSame(meeting.point, p))
                all.push_back({meeting.ta, meeting.point, {piece, meeting.tb}});
    std::stable_sort(all.begin(), all.end(), [atEnd](const Exit& x, const Exit& y) {
        return atEnd ? x.t > y.t : x.t < y.t;
    });
    std::vector<Exit> once;
    for (const Exit& exit : all)
        if (once.empty() || !isSame(once.back().point, exit.point))
            once.push_back(exit);
    return once;
}

// The meeting of the shape's outline with the edge that is nearest the corner p.
std::optional<Exit> exitOn(const Segment& edge, const std::vector<Segment>& shape, Vec2 p,
                           bool atEnd) {
    const std::vector<Exit> all = meetingsAlong(edge, shape, p, atEnd);
    if (all.empty())
        return std::nullopt;
    return all.front();
}

// The point on the edge that is r from p in a straight line and nearest p along it.
std::optional<Vec2> atDistance(const Segment& edge, Vec2 p, double r, bool atEnd) {
    const auto circle = circleThrough(p + Vec2{r, 0.0}, p);
    std::optional<Exit> best = exitOn(edge, circle, p, atEnd);
    if (!best)
        return std::nullopt;
    return best->point;
}

// Pieces that meet within rounding, made to meet exactly and to run from start to
// end. Pieces shorter than kSamePoint are left out, so that a crossing found at the
// very end of a piece does not leave a sliver.
std::vector<Segment> chained(const std::vector<Segment>& pieces, Vec2 start, Vec2 end) {
    std::vector<Segment> kept;
    for (const Segment& piece : pieces)
        if (!isSame(piece.start(), piece.end()))
            kept.push_back(piece);
    std::vector<Segment> result;
    Vec2 at = start;
    for (std::size_t i = 0; i < kept.size(); ++i) {
        const Vec2 to = i + 1 == kept.size() ? end : kept[i].end();
        result.push_back(kept[i].withEnds(at, to));
        at = to;
    }
    return result;
}

// The part of segment between parameters t0 and t1.
Segment part(const Segment& segment, double t0, double t1) {
    Segment result = segment;
    if (t1 < 1.0)
        result = result.split(t1).first;
    if (t0 > 0.0)
        result = result.split(t0 / t1).second;
    return result;
}

// The shape's outline from `from` to its end, then from its start to `to`.
std::vector<Segment> outsidePart(const std::vector<Segment>& shape, Place from, Place to) {
    std::vector<Segment> pieces;
    for (std::size_t i = from.piece; i < shape.size(); ++i) {
        const double s0 = i == from.piece ? from.s : 0.0;
        if (s0 < 1.0)
            pieces.push_back(s0 > 0.0 ? part(shape[i], s0, 1.0) : shape[i]);
    }
    for (std::size_t i = 0; i <= to.piece && i < shape.size(); ++i) {
        const double s1 = i == to.piece ? to.s : 1.0;
        if (s1 > 0.0)
            pieces.push_back(s1 < 1.0 ? part(shape[i], 0.0, s1) : shape[i]);
    }
    return pieces;
}

bool samePlace(Vec2 p, Vec2 q) {
    return isSame(p, q);
}

// The line or circle a line or arc lies on, moved sideways: a fillet's centre lies
// on both edges' carriers moved by its radius toward the inside of the turn.
struct Carrier {
    bool circle = false;
    Vec2 point;     // a point of the line, or the circle's centre
    Vec2 direction; // a line's unit direction
    double radius = 0.0;
};

// Moved by `by` to the left of the edge's direction of travel; a negative `by` moves
// it to the right. Nothing if a circle would shrink to a point or less.
std::optional<Carrier> movedLeft(const Segment& edge, double by) {
    if (edge.kind() == Segment::Kind::Line) {
        const Vec2 direction = edge.startDirection();
        return Carrier{false, edge.start() + perpendicular(direction) * by, direction, 0.0};
    }
    // The left of a counter-clockwise arc is toward its centre.
    const double radius = edge.sweep() > 0.0 ? edge.radius() - by : edge.radius() + by;
    if (isNothing(radius))
        return std::nullopt;
    return Carrier{true, edge.centre(), {}, radius};
}

// Lines and circles that miss or cross each other by less than kSamePoint touch, in one
// point: rounding alone moves two crossings that close far apart or makes them vanish.
// But the crossings can be on both edges where the point between them is not.
struct Places {
    std::optional<Vec2> touch;
    std::vector<Vec2> crossings;
};

Places meet(const Carrier& line, const Carrier& circle) {
    const Vec2 foot = line.point + line.direction * dot(circle.point - line.point, line.direction);
    const double off = distance(foot, circle.point);
    Places places;
    if (isSame(off, circle.radius))
        places.touch = foot;
    if (isExactlyLess(circle.radius, off))
        return places;
    const double half = std::sqrt((circle.radius - off) * (circle.radius + off));
    places.crossings = {foot - line.direction * half, foot + line.direction * half};
    return places;
}

Places meetCarriers(const Carrier& a, const Carrier& b) {
    if (!a.circle && !b.circle) {
        const double across = cross(a.direction, b.direction);
        if (isExactly(across, 0.0))
            return {};
        return {{}, {a.point + a.direction * (cross(b.point - a.point, b.direction) / across)}};
    }
    if (!a.circle)
        return meet(a, b);
    if (!b.circle)
        return meet(b, a);
    const Vec2 between = b.point - a.point;
    const double span = length(between);
    if (isNothing(span)) // the same circle, or one well inside the other
        return {};
    const Vec2 along = between / span;
    const double sum = a.radius + b.radius;
    const double difference = std::abs(a.radius - b.radius);
    Places places;
    if (isSame(span, sum) || isSame(span, difference)) {
        // Only if a lies inside b does it touch b on the side away from b's centre.
        const bool within = isExactlyLess(a.radius, b.radius) && isExactlyLess(span, b.radius);
        places.touch = a.point + along * (within ? -a.radius : a.radius);
    }
    if (span > sum || span < difference)
        return places;
    const double x = (span * span + a.radius * a.radius - b.radius * b.radius) / (2.0 * span);
    const double y = std::sqrt(std::max(0.0, a.radius * a.radius - x * x));
    const Vec2 base = a.point + along * x;
    places.crossings = {base - perpendicular(along) * y, base + perpendicular(along) * y};
    return places;
}

// Where a circle of the fillet's radius about `centre` touches the edge: the foot of
// the centre on the edge's own line or circle. Nothing if that foot is off the edge.
std::optional<double> touching(const Segment& edge, Vec2 centre, double by) {
    Vec2 foot;
    if (edge.kind() == Segment::Kind::Line) {
        foot = centre - perpendicular(edge.startDirection()) * by;
    } else {
        const Vec2 out = centre - edge.centre();
        const double away = length(out);
        if (isExactly(away, 0.0))
            return std::nullopt;
        foot = edge.centre() + out * (edge.radius() / away);
    }
    const double t = nearestParameter(edge, foot);
    if (!samePlace(edge.pointAt(t), foot))
        return std::nullopt;
    return t;
}

// A fillet's circle: its centre, and where it touches the two edges.
struct Fit {
    Vec2 centre;
    double tIn = 0.0;
    double tOut = 0.0;
};

using Fitted = std::pair<CornerResult, Fit>;

// Between lines and arcs. `by` is the radius, positive if the centre is to the left.
Fitted fitCarriers(const Segment& in, const Segment& out, double by) {
    const Vec2 corner = out.start();
    const auto inCarrier = movedLeft(in, by);
    const auto outCarrier = movedLeft(out, by);
    if (!inCarrier || !outCarrier)
        return {CornerResult::NoFit, {}};
    const Places centres = meetCarriers(*inCarrier, *outCarrier);
    if (!centres.touch && centres.crossings.empty())
        return {CornerResult::NoFit, {}};
    // Of the centres that touch both edges, the one nearest the corner; if none
    // touches both, the edges are too short for it.
    std::optional<Fit> best;
    const auto consider = [&](Vec2 centre) {
        const auto onIn = touching(in, centre, by);
        const auto onOut = touching(out, centre, by);
        if (!onIn || !onOut)
            return;
        if (best && isExactlyAtMost(distance(best->centre, corner), distance(centre, corner)))
            return;
        best = Fit{centre, *onIn, *onOut};
    };
    if (centres.touch)
        consider(*centres.touch);
    if (!best)
        std::for_each(centres.crossings.begin(), centres.crossings.end(), consider);
    if (!best)
        return {CornerResult::EdgeTooShort, {}};
    return {CornerResult::Treated, *best};
}

// The point `by` to the left of the edge at t.
Vec2 beside(const Segment& edge, double t, double by) {
    Vec2 direction;
    if (t <= 0.0) {
        direction = edge.startDirection();
    } else if (t >= 1.0) {
        direction = edge.endDirection();
    } else {
        const Vec2 speed = edge.derivativeAt(t);
        const double size = length(speed);
        direction = size > 0.0 ? speed / size : edge.split(t).second.startDirection();
    }
    return edge.pointAt(t) + perpendicular(direction) * by;
}

double distanceTo(const Segment& edge, Vec2 p) {
    return distance(edge.pointAt(nearestParameter(edge, p)), p);
}

// Whether the disc that touches the edge at t has nothing of the edge inside.
bool sits(const Segment& edge, double t, double by) {
    return isAtLeast(distanceTo(edge, beside(edge, t, by)), std::abs(by));
}

// No less than the way of the centre of a disc of radius r that rolls along the edge from t0 to
// t1, in either order.
double pathOfCentre(const Segment& edge, double t0, double t1, double r) {
    const Segment piece = part(edge, std::min(t0, t1), std::max(t0, t1));
    if (piece.kind() != Segment::Kind::Cubic)
        return piece.length() + r * std::abs(piece.sweep());
    // The curve is shorter than the polygon of its control points and turns less.
    const std::array<Vec2, 4> points{piece.start(), piece.control1(), piece.control2(),
                                     piece.end()};
    double way = 0.0;
    double turn = 0.0;
    Vec2 last;
    for (std::size_t i = 1; i < points.size(); ++i) {
        const Vec2 side = points[i] - points[i - 1];
        const double size = length(side);
        if (isExactly(size, 0.0))
            continue;
        if (way > 0.0)
            turn += std::abs(std::atan2(cross(last, side), dot(last, side)));
        way += size;
        last = side;
    }
    return way + r * turn;
}

// With a cubic there is no carrier to move. The disc rolls along it instead, beginning at the
// corner, where it reaches into the other edge, until it only touches that. The distance between
// an edge and a point that moves steadily changes steadily, so the place is between two others.
Fitted roll(const Segment& in, const Segment& out, double by) {
    // Between two cubics the choice must not depend on the direction of travel.
    const Vec2 p = in.start();
    const Vec2 q = out.end();
    const bool alongIn =
        out.kind() != Segment::Kind::Cubic ||
        (in.kind() == Segment::Kind::Cubic && (p.x < q.x || (!(q.x < p.x) && p.y < q.y)));
    const Segment& track = alongIn ? in : out;
    const Segment& other = alongIn ? out : in;
    const double r = std::abs(by);

    // u runs from the corner to the far end of the track.
    const auto onTrack = [&](double u) { return alongIn ? 1.0 - u : u; };
    // How far the disc is from the other edge, negative if it reaches into it.
    const auto gap = [&](double u) { return distanceTo(other, beside(track, onTrack(u), by)) - r; };
    const auto fitAt = [&](double u) -> std::optional<Fit> {
        const double t = onTrack(u);
        const Vec2 centre = beside(track, t, by);
        const double s = nearestParameter(other, centre);
        // This also tells an end of the edge that the disc only bumps into, and its wrong side.
        if (!samePlace(beside(other, s, by), centre) || !sits(track, t, by))
            return std::nullopt;
        return alongIn ? Fit{centre, t, s} : Fit{centre, s, t};
    };

    // Until the two are neighbours, or nearly.
    const auto between = [&](double inside, double clear) {
        for (int i = 0; i < std::numeric_limits<double>::digits; ++i) {
            const double middle = 0.5 * (inside + clear);
            (gap(middle) < 0.0 ? inside : clear) = middle;
        }
        return clear;
    };

    std::array<double, 3> at{0.0, 0.0, 0.0};
    std::array<double, 3> gaps{};
    gaps.fill(gap(0.0));
    // Looks around the middle one of the three.
    const auto fitAround = [&]() -> std::optional<Fit> {
        if (gaps[0] < 0.0 && gaps[1] >= 0.0)
            return fitAt(between(at[0], at[1]));
        const double around = pathOfCentre(track, onTrack(at[0]), onTrack(at[2]), r);
        if (gaps[1] >= 0.0 || gaps[1] < gaps[0] || gaps[1] < gaps[2] || gaps[1] + around < 0.0)
            return std::nullopt;
        // Nearest to clear somewhere between the two around it. It may be so for a moment, or
        // the disc may just fit, as in the round end of a slat.
        double low = at[0];
        double high = at[2];
        for (int k = 0; k < std::numeric_limits<double>::digits; ++k) {
            const double a = low + (high - low) / 3.0;
            const double b = high - (high - low) / 3.0;
            const bool rises = isExactlyLess(gap(a), gap(b));
            (rises ? low : high) = rises ? a : b;
        }
        const double top = 0.5 * (low + high);
        const double gapTop = gap(top);
        if (gapTop >= 0.0)
            return fitAt(between(at[0], top));
        return isAtLeast(gapTop, 0.0) ? fitAt(top) : std::nullopt;
    };

    // The gap changes by no more than the centre moves. So if it has the same sign at two places,
    // and is larger at both together than the way between them, there is no opening on that way.
    // Openings much smaller than the disc are not worth the smallest steps, and beside an edge
    // that keeps just too near for the disc there would be no end of these.
    constexpr double kLargestStep = 1.0 / 48.0;
    constexpr double kSmallestStep = 1.0 / 65536.0;
    constexpr double kSmallestPart = 1.0 / 64.0; // of the radius
    constexpr int kMostSmallSteps = 4096;
    double step = kLargestStep;
    int tries = 0;
    while (at[2] < 1.0) {
        double next = 0.0;
        double gapNext = 0.0;
        for (;; step *= 0.5) {
            next = std::min(at[2] + step, 1.0);
            gapNext = gap(next);
            if (++tries > kMostSmallSteps) {
                step = kLargestStep;
                break;
            }
            const double path = pathOfCentre(track, onTrack(at[2]), onTrack(next), r);
            const bool isSame = (gaps[2] < 0.0) == (gapNext < 0.0);
            if ((isSame &&
                 isLess(path, std::abs(gaps[2]) + std::abs(gapNext), 2.0 * tol::kSamePoint)) ||
                isExactlyAtMost(path, r * kSmallestPart) || step <= kSmallestStep)
                break;
        }
        at = {at[1], at[2], next};
        gaps = {gaps[1], gaps[2], gapNext};
        if (const auto fit = fitAround())
            return {CornerResult::Treated, *fit};
        step = std::min(2.0 * step, kLargestStep);
    }
    // The last one has nothing after it.
    at = {at[1], 1.0, 1.0};
    gaps = {gaps[1], gaps[2], gaps[2]};
    if (const auto fit = fitAround())
        return {CornerResult::Treated, *fit};
    if (isNothing(std::abs(gaps[2]))) // the track is used up exactly
        if (const auto fit = fitAt(1.0))
            return {CornerResult::Treated, *fit};
    // Where even the far end is too bent for the disc, a longer edge would not help.
    const bool wouldSit = sits(in, 0.0, by) && sits(out, 1.0, by);
    return {wouldSit ? CornerResult::EdgeTooShort : CornerResult::NoFit, {}};
}

// `sameEdge` if one segment is both edges, a loop with a single corner.
Fitted fitted(const Segment& in, const Segment& out, bool sameEdge, double by) {
    if (in.kind() != Segment::Kind::Cubic && out.kind() != Segment::Kind::Cubic)
        return fitCarriers(in, out, by);
    if (!sameEdge)
        return roll(in, out, by);
    // Its own other half is then what the disc has to clear.
    const auto [first, second] = in.split(0.5);
    auto [result, fit] = roll(second, first, by);
    fit.tIn = 0.5 + 0.5 * fit.tIn;
    fit.tOut *= 0.5;
    return {result, fit};
}

// An edge as it leads away from the corner, which is at its end or at its start.
class WayOut {
public:
    WayOut(const Segment& edge, bool atEnd) : m_edge(atEnd ? edge.reversed() : edge) {
        const Vec2 corner = m_edge.start();
        m_whole = m_edge.end() - corner;
        if (m_edge.kind() != Segment::Kind::Cubic)
            return;
        // The square of the distance from the corner, as a polynomial of degree six in the form of
        // Bernstein. With its corner at 0 the curve has three points left.
        m_first = m_edge.control1() - corner;
        m_second = m_edge.control2() - corner;
        m_squares = {0.0,
                     0.0,
                     0.6 * dot(m_first, m_first),
                     0.9 * dot(m_first, m_second),
                     0.6 * dot(m_second, m_second) + 0.4 * dot(m_first, m_whole),
                     dot(m_second, m_whole),
                     wholeDistance() * wholeDistance()};
    }

    // Where the edge first gets this far from the corner, seen from there.
    std::optional<Vec2> at(double away) const {
        const double whole = wholeDistance();
        switch (m_edge.kind()) {
        case Segment::Kind::Line:
            if (isExactlyLess(whole, away))
                return {};
            return m_whole * (away / whole);
        case Segment::Kind::Arc: {
            // It gets as far as its end does, or from half a circle on as the circle is wide.
            const double half = 0.5 * std::abs(m_edge.sweep());
            const double wide = 2.0 * m_edge.radius();
            if (isExactlyLess(whole, away) &&
                (isExactlyAtMost(half, 0.5 * std::numbers::pi) || isExactlyLess(wide, away)))
                return {};
            const double turn = half - std::min(half, std::asin(std::min(1.0, away / wide)));
            return rotated(m_whole * (away / whole), std::copysign(turn, -m_edge.sweep()));
        }
        case Segment::Kind::Cubic:
            break;
        }
        const auto t = firstReaching(m_squares, 0.0, 1.0, away * away);
        if (!t)
            return {};
        const double rest = 1.0 - *t;
        return (m_first * (3.0 * rest * rest) + m_second * (3.0 * rest * *t) +
                m_whole * (*t * *t)) *
               *t;
    }

    double wholeDistance() const { return length(m_whole); }

private:
    using Squares = std::array<double, 7>;

    // The first place between t0 and t1 where the square is this large. The polynomial is never
    // larger than its largest coefficient there, so halves without such a place are soon left out.
    static std::optional<double> firstReaching(const Squares& squares, double t0, double t1,
                                               double square) {
        if (squares.front() >= square)
            return t0;
        if (*std::max_element(squares.begin(), squares.end()) < square)
            return {};
        // To a billionth of the way: where the edges are long, they have to be compared at the same
        // place to see the smallest distance between them.
        if (t1 - t0 <= 1e-9 * t1)
            return t1;
        Squares first = squares;
        Squares second = squares;
        for (std::size_t k = 1; k < squares.size(); ++k) {
            for (std::size_t i = 0; i + k < squares.size(); ++i)
                second[i] = 0.5 * (second[i] + second[i + 1]);
            first[k] = second[0];
        }
        const double middle = 0.5 * (t0 + t1);
        if (const auto found = firstReaching(first, t0, middle, square))
            return found;
        return firstReaching(second, middle, t1, square);
    }

    Segment m_edge;
    Vec2 m_first;
    Vec2 m_second;
    Vec2 m_whole;
    Squares m_squares{};
};

// How much a sharp tip may miss half a turn by, in radians.
constexpr double kSharpTip = 0.25;

// From here on it is looked where the edges of a tip are.
constexpr double kTipStart = 4.0 * tol::kSamePoint;

// So short is a handle, against the other one and the edge, if it may stand for none at all.
constexpr double kShortHandle = 0.06;

// Which edge is on the left of the other where they first are more than kSamePoint apart, seen
// from the corner: positive if the contour turns left there. 0 if they never are.
double sideOfTip(const Segment& in, const Segment& out) {
    if (in == out.reversed()) // which strokes often are, and it would take long to see
        return 0.0;
    const WayOut wayBack(in, true);
    const WayOut wayOn(out, false);
    double away = kTipStart;
    while (true) {
        const auto back = wayBack.at(away);
        const auto on = wayOn.at(away);
        if (back && on) {
            const double apart = cross(*on, *back) / away;
            if (isSomething(std::abs(apart)))
                return apart;
            away *= 1.25; // larger steps miss a side that is only taken for a short way
            continue;
        }
        // An edge that never gets that far says it with its far end. A long one may also end near
        // the corner, as nearly a full circle does, but it gets that far.
        double end = away;
        if (!back)
            end = std::min(end, wayBack.wholeDistance());
        if (!on)
            end = std::min(end, wayOn.wholeDistance());
        const auto lastBack = wayBack.at(end);
        const auto lastOn = wayOn.at(end);
        if (isNothing(end) || !lastBack || !lastOn)
            return 0.0;
        return cross(*lastOn, *lastBack);
    }
}

// Where an edge leads from the corner, as anybody would see it. A curve begins towards the end of
// its handle, but with a very short one, often only the last digit of a file, it turns away before
// it is kTipStart from the corner. It is as if there were no handle then: the second one counts,
// or the far end if that is as short.
Vec2 wayFrom(const Segment& s, bool atEnd) {
    if (s.kind() == Segment::Kind::Cubic) {
        const Vec2 corner = atEnd ? s.end() : s.start();
        const Vec2 first = (atEnd ? s.control2() : s.control1()) - corner;
        const Vec2 second = (atEnd ? s.control1() : s.control2()) - corner;
        const Vec2 far = (atEnd ? s.start() : s.end()) - corner;
        const double one = length(first);
        const double two = length(second);
        const double three = length(far);
        // The first handle leads to kTipStart at t = kTipStart / (3 one). What the rest adds up to
        // then is less than t * (two + three) / one of that, and may be a tenth. A handle as long
        // as others of its edge does count: there the whole edge is tiny.
        if (kTipStart * (two + three) > 0.1 * one * one && one < kShortHandle * (two + three)) {
            // The same for the second one, at t * t = kTipStart / (3 two).
            const bool isSecondShort = kTipStart * three * three > 0.27 * two * two * two;
            return isSecondShort ? far / three : second / two;
        }
    }
    return atEnd ? s.endDirection() * -1.0 : s.startDirection();
}

// The turn from one edge to the next, to the left if positive.
double turnBetween(const Segment& in, const Segment& out) {
    const Vec2 dIn = wayFrom(in, true) * -1.0;
    const Vec2 dOut = wayFrom(out, false);
    const double turn = std::atan2(cross(dIn, dOut), dot(dIn, dOut));
    // In a sharp tip the directions may give the wrong side: by rounding if one edge is tangent to
    // the other, and as they say nothing of where a curve goes next. What counts is on which side
    // the edges are as soon as they can be told apart. Not where the tip is wider, though: there
    // the directions are sure, and next to the corner a handle that does not count can still lead.
    const bool isStraight = in.kind() == Segment::Kind::Line && out.kind() == Segment::Kind::Line;
    if (isStraight || isExactlyLess(std::abs(turn), std::numbers::pi - kSharpTip))
        return turn;
    return turn * sideOfTip(in, out) < 0.0 ? -turn : turn;
}

// Where the contour passes through a point, as unit vectors that lead away from it: back
// the way it came, and on.
struct Passage {
    Vec2 back;
    Vec2 on;
};

// Whether two passages through one point change sides there. No if they share a direction,
// since then the directions do not say it.
bool changesSides(const Passage& a, const Passage& b) {
    for (const Vec2 mine : {a.back, a.on})
        for (const Vec2 theirs : {b.back, b.on})
            if (isSame(mine, theirs, tol::kCurve))
                return false;
    // Counter-clockwise from a.back, 0 up to a full turn.
    const auto angle = [&a](Vec2 direction) {
        const double by = std::atan2(cross(a.back, direction), dot(a.back, direction));
        return by < 0.0 ? by + 2.0 * std::numbers::pi : by;
    };
    const double on = angle(a.on);
    return (isExactlyLess(angle(b.back), on)) != isExactlyLess(angle(b.on), on);
}

// How a contour that ends where it starts passes through a point of segment i.
Passage passageAt(const std::vector<Segment>& segments, std::size_t i, double t) {
    const std::size_t n = segments.size();
    const Segment& s = segments[i];
    if (samePlace(s.pointAt(t), s.start()))
        return {segments[(i + n - 1) % n].endDirection() * -1.0, s.startDirection()};
    if (samePlace(s.pointAt(t), s.end()))
        return {s.endDirection() * -1.0, segments[(i + 1) % n].startDirection()};
    const auto [back, on] = s.split(t);
    return {back.endDirection() * -1.0, on.startDirection()};
}

std::vector<Bounds> boundsOfEach(const std::vector<Segment>& segments) {
    std::vector<Bounds> bounds;
    bounds.reserve(segments.size());
    for (const Segment& segment : segments)
        bounds.push_back(segment.bounds());
    return bounds;
}

// The angle a segment covers, seen from a point. It means nothing if the point is within kCurve of
// the segment: there the halving ends, or it would go on in both halves of ever smaller curves.
double angleSeen(const Segment& segment, Vec2 from, int splits = 60) {
    const Bounds box = segment.bounds();
    const bool isBeside =
        from.x < box.min.x || from.x > box.max.x || from.y < box.min.y || from.y > box.max.y;
    // From beside a box, what is in it covers less than half a turn. The box of a slanting
    // line says nothing, but the line covers less than that from everywhere.
    if (isBeside || segment.kind() == Segment::Kind::Line || splits == 0 ||
        isSame(box.min, box.max, tol::kCurve)) {
        const Vec2 a = segment.start() - from;
        const Vec2 b = segment.end() - from;
        return std::atan2(cross(a, b), dot(a, b));
    }
    const auto [before, after] = segment.split(0.5);
    return angleSeen(before, from, splits - 1) + angleSeen(after, from, splits - 1);
}

// Whether the second of two lines stays on one side of the first. The boxes of long slanting
// lines side by side all overlap, and this is much quicker to see than that they do not meet.
bool staysBeside(const Segment& a, const Segment& b) {
    if (a.kind() != Segment::Kind::Line || b.kind() != Segment::Kind::Line)
        return false;
    const Vec2 along = a.end() - a.start();
    const double gap = tol::kSamePoint * length(along);
    const double from = cross(along, b.start() - a.start());
    const double to = cross(along, b.end() - a.start());
    return (isExactlyLess(gap, from) && isExactlyLess(gap, to)) ||
           (isExactlyLess(from, -gap) && isExactlyLess(to, -gap));
}

// Whether a contour that ends where it starts crosses itself. Touching itself is not enough.
// Not found where it runs along itself, or almost, before it changes sides. Without meaning if the
// work is stopped. That much of it is `done`.
bool crossesItself(const std::vector<Segment>& segments, const detail::BoxTree& boxes,
                   detail::Asking& asking, double done) {
    const std::size_t n = segments.size();
    std::vector<double> startsAt; // the length of the contour up to each segment
    startsAt.reserve(n);
    double total = 0.0;
    for (const Segment& segment : segments) {
        startsAt.push_back(total);
        total += segment.length();
    }
    const auto along = [&](std::size_t i, double t) {
        if (t <= 0.0)
            return startsAt[i];
        return startsAt[i] + (t < 1.0 ? part(segments[i], 0.0, t) : segments[i]).length();
    };
    const auto cross = [&](std::size_t i, std::size_t j) {
        if (staysBeside(segments[i], segments[j]))
            return false;
        for (const Meeting& meeting : meetings(segments[i], segments[j])) {
            // A loop this short has no area that counts. Where one edge goes over into the
            // next, also across a tiny one, or where the contour turns back in a sharp
            // tip, the two meet near there without crossing.
            const double between = along(j, meeting.tb) - along(i, meeting.ta);
            if (isNothing(std::min(between, total - between), 2.0 * tol::kCurve))
                continue;
            if (changesSides(passageAt(segments, i, meeting.ta),
                             passageAt(segments, j, meeting.tb)))
                return true;
        }
        return false;
    };
    bool found = false;
    for (std::size_t i = 0; i < n && !found && asking.mayGoOn(done, kEdge); ++i)
        boxes.at(detail::grown(boxes.box(i), tol::kSamePoint), [&](std::size_t j) {
            found = j > i && cross(i, j);
            return !found && asking.mayGoOn(done, kMeeting);
        });
    return found;
}

struct Accepted {
    std::size_t vertex = 0;
    std::vector<Segment> cut;
    Bounds bounds;
};

// A single curve that comes back to its start is both edges of the corner there. Which of them a
// point is near to, its halves tell.
Segment halfAtCorner(const Segment& edge, bool isIn, bool isOnlyOne) {
    if (!isOnlyOne)
        return edge;
    const auto halves = edge.split(0.5);
    return isIn ? halves.second : halves.first;
}

// The edge of a corner for which this is larger carries the T-bone's centre.
double fitness(const Segment& edge, Vec2 direction, const Method& method, bool isIn,
               bool isOnlyOne) {
    if (method.near) {
        const Vec2 near = *method.near;
        const Segment part = halfAtCorner(edge, isIn, isOnlyOne);
        return -distance(part.pointAt(nearestParameter(part, near)), near);
    }
    switch (method.edge) {
    case TboneEdge::Longer:
        return edge.length();
    case TboneEdge::Shorter:
        return -edge.length();
    case TboneEdge::Horizontal:
        return std::abs(direction.x);
    case TboneEdge::Vertical:
        return std::abs(direction.y);
    }
    return 0.0;
}

class Corners {
public:
    Corners(const Contour& contour, const CornerOptions& options, Method method,
            const GoesOn& goesOn)
        : m_segments(contour.segments()), m_closed(contour.closed()), m_options(options),
          m_method(method), m_asking(goesOn), m_trimStart(m_segments.size(), 0.0),
          m_trimEnd(m_segments.size(), 1.0) {
        const Vec2 origin = m_segments.front().start();
        m_returns = m_closed || samePlace(origin, m_segments.back().end());
        for (const Segment& segment : m_segments)
            m_area += segment.areaFrom(origin);
        m_orientation = m_area < 0.0 ? -1.0 : 1.0;
        m_area = std::abs(m_area);
    }

    // Looks at these in turn, each a valid interior vertex of the contour. False if the work was
    // stopped.
    bool look(const std::vector<std::size_t>& vertices, bool chosen);

    std::vector<CornerReport> reports;

    // The new segments, and how many at the front belong to the cut at vertex 0.
    std::pair<std::vector<Segment>, std::size_t> result() const;

private:
    void look(std::size_t vertex, bool chosen);
    // To be asked wherever the surroundings of a corner decide how long it takes.
    bool mayGoOn(std::size_t work) { return m_asking.mayGoOn(m_part, work); }
    CornerResult treat(std::size_t vertex, double angle);
    CornerResult replace(std::size_t vertex, double turn);
    // Whether the turn alone, between straight edges, would move the vertex by less
    // than kSamePoint. How far the cut itself moves it says nothing: beside an arc
    // that is always some way, however smoothly the edges join.
    bool smooth(double turn) const;
    // `shared` are the points where a neighbour's cut may join this one.
    bool meetsAccepted(const Accepted& accepted, const std::vector<Vec2>& shared);
    void accept(Accepted accepted);
    bool clearOfContour(const std::vector<Segment>& shape, std::size_t in, std::size_t out,
                        Vec2 corner, Vec2 inExit, Vec2 outExit, const std::vector<Vec2>& shared);
    // Whether the contour, where it goes on from an end of `piece` whose edge is used up,
    // runs into the corner that is cut off.
    bool runsIntoCorner(std::size_t vertex, double turn, const Segment& piece, bool inUsedUp,
                        bool outUsedUp) const;
    // Whether the contour also passes elsewhere through the corner that `piece` cuts off.
    // It cannot cross `piece`, so it comes in and leaves across the parts of the edges that
    // go, or starts from a used-up edge.
    bool passesThroughCorner(std::size_t vertex, double tIn, double tOut, const Segment& piece);
    const detail::BoxTree& boxes();
    // The area that goes with a corner cut off by `piece`, negative if the contour
    // gains it, as at a concave corner.
    double lostArea(const Segment& in, double tIn, const Segment& out, double tOut,
                    const Segment& piece) const;
    // What two trims leave of a segment.
    enum class Room { Some, UsedUp, TooLittle };
    Room room(std::size_t segment, double start, double end) const;

    const std::vector<Segment>& m_segments;
    bool m_closed;
    const CornerOptions& m_options;
    Method m_method;
    detail::Asking m_asking;
    double m_part = 0.0; // of the corners that were looked at
    std::vector<double> m_trimStart;
    std::vector<double> m_trimEnd;
    std::vector<Accepted> m_accepted;
    // Finds accepted cuts by place, though more keep coming: each tree has the boxes of those from
    // `first` up to the next tree, and is made anew together with the one before once it is as
    // large. So there are never many trees, and no box is sorted often.
    struct Stretch {
        std::size_t first;
        detail::BoxTree boxes;
    };
    std::vector<Stretch> m_stretches;
    // Of a contour that ends where it starts, for replace(): the area it still
    // encloses, counted as positive, and the sign it had.
    bool m_returns = false;
    double m_area = 0.0;
    double m_orientation = 1.0;
    // Worked out when they are first asked for.
    std::optional<bool> m_crossesItself;
    std::optional<detail::BoxTree> m_boxes;
};

bool Corners::look(const std::vector<std::size_t>& vertices, bool chosen) {
    for (std::size_t i = 0; i < vertices.size() && mayGoOn(kVertex); ++i) {
        m_part = double(i) / double(vertices.size());
        look(vertices[i], chosen);
    }
    return !m_asking.isStopped();
}

void Corners::look(std::size_t vertex, bool chosen) {
    const std::size_t n = m_segments.size();
    const Segment& in = m_segments[vertex == 0 ? n - 1 : vertex - 1];
    const Segment& out = m_segments[vertex];
    const double turn = turnBetween(in, out);
    if (m_method.replaces()) {
        // Numbers written with few digits bend smooth joins a little.
        if (!chosen && isNothing(std::abs(turn), tol::kSmooth))
            return;
        const CornerResult result = replace(vertex, turn);
        // A vertex too smooth to treat is no corner, and only reported if chosen.
        if (result != CornerResult::NoCorner || chosen)
            reports.push_back({vertex, result});
        return;
    }
    const double angle = std::numbers::pi - turn;
    if (!(turn > 0.0 && isAngleAtMost(angle, m_options.largestAngle))) {
        if (chosen)
            reports.push_back({vertex, CornerResult::Reachable});
        return;
    }
    reports.push_back({vertex, treat(vertex, angle)});
}

CornerResult Corners::treat(std::size_t vertex, double angle) {
    const std::size_t n = m_segments.size();
    const std::size_t inIndex = vertex == 0 ? n - 1 : vertex - 1;
    const Segment& in = m_segments[inIndex];
    const Segment& out = m_segments[vertex];
    const Vec2 corner = out.start();
    const Vec2 dIn = wayFrom(in, true) * -1.0;
    const Vec2 dOut = wayFrom(out, false);
    const double r = m_options.radius;

    std::vector<Segment> shape;
    // T-bone: which edge carries the centre. Its exit always exists; the other edge
    // may only touch the circle at the corner.
    std::optional<bool> centreOnIn;
    Vec2 centre;
    Swept swept;
    if (m_method.kind == Method::Kind::Tbone) {
        if (isAngleMore(std::abs(angle - std::numbers::pi / 2.0), m_method.largestDeviation))
            return CornerResult::NotRightAngle;
        const double keyIn = fitness(in, dIn, m_method, true, n == 1);
        const double keyOut = fitness(out, dOut, m_method, false, n == 1);
        const auto onIn = atDistance(in, corner, r, true);
        const auto onOut = atDistance(out, corner, r, false);
        // Directions are compared by their parts along an axis, all else by lengths.
        const bool isByDirection = !m_method.near && (m_method.edge == TboneEdge::Horizontal ||
                                                      m_method.edge == TboneEdge::Vertical);
        const double same = isByDirection ? tol::kSameAngle : tol::kSamePoint;
        if (!isSame(keyIn, keyOut, same))
            centreOnIn = keyIn > keyOut;
        else if (onIn && onOut)
            // Decided by the place, not by the direction of travel, so that a
            // reversed contour gets the same cut.
            centreOnIn = isFurtherLeft(*onIn, *onOut);
        else
            centreOnIn = onIn.has_value();
        const auto found = *centreOnIn ? onIn : onOut;
        if (!found)
            return CornerResult::EdgeTooShort;
        centre = *found;
        shape = circleThrough(corner, centre);
        swept = {centre, centre, r};
    } else {
        const Vec2 bisector = (dOut - dIn) / length(dOut - dIn);
        const double reach = r / std::sin(angle / 2.0);
        // At 90 degrees and above the cutter gets to the disc without leaving the
        // wedge and the disc. Below, it has to get there from where it touches both
        // edges. The slot's sides run past the edges for r·(cot(θ/2) − 1), which is
        // not positive from 90 degrees on; when it is below kSamePoint the slot is
        // the disc, and its tiny sides would only give doubtful crossings.
        if (isSomething(r * (1.0 / std::tan(angle / 2.0) - 1.0))) {
            shape = slot(corner, bisector, r, reach);
            swept = {corner + bisector * r, corner + bisector * reach, r};
        } else {
            shape = circleThrough(corner, corner + bisector * r);
            swept = {corner + bisector * r, corner + bisector * r, r};
        }
    }
    if (!finite(shape))
        return CornerResult::EdgeTooShort;

    // The exit is where the edge leaves the shape for good, going away from the
    // corner: the nearest meeting can also be a touch from either side, or the edge
    // coming in. Between two meetings the edge is all inside or all outside, so its
    // middle tells which.
    const auto exitFor = [&](const Segment& edge, bool atEnd,
                             bool mayTouch) -> std::optional<Exit> {
        const std::vector<Exit> met = meetingsAlong(edge, shape, corner, atEnd);
        const double fromCorner = atEnd ? 1.0 : 0.0;
        const double farEnd = atEnd ? 0.0 : 1.0;
        // Before meeting i, or after the last one for i = met.size(). On the outline
        // counts as inside, so that a doubtful case is refused.
        const auto inside = [&](std::size_t i) {
            const double from = i == 0 ? fromCorner : met[i - 1].t;
            const double to = i == met.size() ? farEnd : met[i].t;
            return swept.side(edge.pointAt((from + to) / 2.0)) <= 0;
        };
        if (inside(0)) {
            for (std::size_t i = 0; i < met.size(); ++i)
                if (!inside(i + 1))
                    return met[i];
            return std::nullopt; // the edge ends inside the cut
        }
        // Only the T-bone's edge without the centre may leave the corner outside the
        // circle. If it ends inside, the end would be left in the cut. Touches and
        // visits on the way are not exits; clearOfContour refuses them.
        if (!mayTouch || inside(met.size()))
            return std::nullopt;
        return Exit{fromCorner, corner, {atEnd ? shape.size() : 0, 0.0}};
    };
    const auto inExit = exitFor(in, true, centreOnIn && !*centreOnIn);
    const auto outExit = exitFor(out, false, centreOnIn && *centreOnIn);
    if (!inExit || !outExit)
        return CornerResult::EdgeTooShort;
    if (room(inIndex, inIndex == vertex ? outExit->t : m_trimStart[inIndex], inExit->t) !=
            Room::Some ||
        room(vertex, outExit->t, inIndex == vertex ? inExit->t : m_trimEnd[vertex]) != Room::Some)
        return CornerResult::EdgeTooShort;
    if (!before(outExit->place, inExit->place))
        return CornerResult::CutsContour;
    if (!clearOfContour(shape, inIndex, vertex, corner, inExit->point, outExit->point, {}))
        return CornerResult::CutsContour;

    Accepted accepted{vertex, outsidePart(shape, inExit->place, outExit->place), {}};
    accepted.bounds = boundsOf(accepted.cut);
    if (meetsAccepted(accepted, {}))
        return CornerResult::CutsContour;
    m_trimEnd[inIndex] = inExit->t;
    m_trimStart[vertex] = outExit->t;
    accept(std::move(accepted));
    return CornerResult::Treated;
}

// Two lines between the same two points enclose nothing.
bool sameLine(const Segment& a, const Segment& b) {
    return a.kind() == Segment::Kind::Line && b.kind() == Segment::Kind::Line &&
           samePlace(a.start(), b.end()) && samePlace(a.end(), b.start());
}

bool holds(const std::vector<Vec2>& points, Vec2 p) {
    return std::any_of(points.begin(), points.end(), [p](Vec2 q) { return samePlace(p, q); });
}

bool Corners::meetsAccepted(const Accepted& accepted, const std::vector<Vec2>& shared) {
    const auto meets = [&](const Accepted& other) {
        for (const Segment& mine : accepted.cut)
            for (const Segment& theirs : other.cut) {
                if (sameLine(mine, theirs))
                    return true;
                for (const Meeting& meeting : meetings(mine, theirs))
                    if (!holds(shared, meeting.point))
                        return true;
            }
        return false;
    };
    const Bounds place = detail::grown(accepted.bounds, tol::kSamePoint);
    bool found = false;
    for (const Stretch& stretch : m_stretches) {
        stretch.boxes.at(place, [&](std::size_t i) {
            found = meets(m_accepted[stretch.first + i]);
            return !found && mayGoOn(kMeeting);
        });
        if (found)
            break;
    }
    return found;
}

void Corners::accept(Accepted accepted) {
    std::size_t first = m_accepted.size();
    m_accepted.push_back(std::move(accepted));
    while (!m_stretches.empty() && first - m_stretches.back().first <= m_accepted.size() - first) {
        first = m_stretches.back().first;
        m_stretches.pop_back();
    }
    std::vector<Bounds> boxes;
    boxes.reserve(m_accepted.size() - first);
    for (std::size_t i = first; i < m_accepted.size(); ++i)
        boxes.push_back(m_accepted[i].bounds);
    m_stretches.push_back({first, detail::BoxTree(std::move(boxes))});
}

bool Corners::smooth(double turn) const {
    const double half = 0.5 * std::abs(turn);
    const double moved = m_method.kind == Method::Kind::Fillet
                             ? m_options.radius * std::tan(half) * std::tan(0.5 * half)
                             : m_options.radius * std::sin(half);
    return isNothing(moved);
}

// Fillet and chamfer: the corner and the ends of its edges give way to one new
// piece between a point on each edge.
CornerResult Corners::replace(std::size_t vertex, double turn) {
    const std::size_t n = m_segments.size();
    const std::size_t inIndex = vertex == 0 ? n - 1 : vertex - 1;
    const Segment& in = m_segments[inIndex];
    const Segment& out = m_segments[vertex];
    const Vec2 corner = out.start();
    const double r = m_options.radius;
    if (smooth(turn))
        return CornerResult::NoCorner;

    // A cut without length has either not left the corner, or its edges meet again where
    // it is, and nothing is left between them.
    const auto closed = [corner](Vec2 at) {
        return samePlace(at, corner) ? CornerResult::NoCorner : CornerResult::CutsContour;
    };
    double tIn = 0.0;
    double tOut = 0.0;
    Segment piece = Segment::line(corner, corner);
    if (m_method.kind == Method::Kind::Chamfer) {
        const auto circle = circleThrough(corner + Vec2{r, 0.0}, corner);
        const auto inExit = exitOn(in, circle, corner, true);
        const auto outExit = exitOn(out, circle, corner, false);
        if (!inExit || !outExit)
            return CornerResult::EdgeTooShort;
        tIn = inExit->t;
        tOut = outExit->t;
        piece = Segment::line(inExit->point, outExit->point);
    } else {
        const auto [result, fit] = fitted(in, out, inIndex == vertex, turn > 0.0 ? r : -r);
        if (result != CornerResult::Treated)
            return result;
        tIn = fit.tIn;
        tOut = fit.tOut;
        const Vec2 from = in.pointAt(tIn);
        const Vec2 to = out.pointAt(tOut);
        if (samePlace(from, to))
            return closed(from);
        const Vec2 u = from - fit.centre;
        const Vec2 v = to - fit.centre;
        double sweep = std::atan2(cross(u, v), dot(u, v));
        if (turn > 0.0 && sweep < 0.0)
            sweep += 2.0 * std::numbers::pi;
        else if (turn < 0.0 && sweep > 0.0)
            sweep -= 2.0 * std::numbers::pi;
        // The centre is `by` left of both edges where it touches them, so an arc
        // turning the way of `by` leaves and joins them in their own direction.
        piece = Segment::arc(from, to, std::tan(sweep / 4.0));
    }
    if (samePlace(piece.start(), piece.end()))
        return closed(piece.start());
    if (samePlace(piece.pointAt(nearestParameter(piece, corner)), corner))
        return CornerResult::NoCorner;

    // An edge may be used up exactly, as by the round ends of a slat. The piece then
    // joins what follows there: the neighbour's piece or the next edge.
    const double inStart = inIndex == vertex ? tOut : m_trimStart[inIndex];
    const double outEnd = inIndex == vertex ? tIn : m_trimEnd[vertex];
    const Room inRoom = room(inIndex, inStart, tIn);
    const Room outRoom = room(vertex, tOut, outEnd);
    if (inRoom == Room::TooLittle || outRoom == Room::TooLittle)
        return CornerResult::EdgeTooShort;
    std::vector<Vec2> shared;
    if (inRoom == Room::UsedUp) {
        tIn = inStart;
        shared.push_back(in.pointAt(tIn));
        piece = piece.withEnds(shared.back(), piece.end());
    }
    if (outRoom == Room::UsedUp) {
        tOut = outEnd;
        shared.push_back(out.pointAt(tOut));
        piece = piece.withEnds(piece.start(), shared.back());
    }
    const std::vector<Segment> cut{piece};
    if (!clearOfContour(cut, inIndex, vertex, corner, piece.start(), piece.end(), shared))
        return CornerResult::CutsContour;
    Accepted accepted{vertex, cut, boundsOf(cut)};
    if (meetsAccepted(accepted, shared))
        return CornerResult::CutsContour;
    if (m_returns && passesThroughCorner(vertex, tIn, tOut, piece))
        return CornerResult::CutsContour;
    // If an edge is used up, the rest of the contour can run beside the cut without
    // crossing it, or within the corner that is cut off. Then nothing is left, or a shape
    // turned inside out. One edge is enough: where the other meets a steep third side,
    // thousandths of a millimetre of it remain. The area of a contour that crosses itself
    // says nothing, since its loops can have opposite signs. There the direction at the
    // used-up end has to do. It is not asked of others, since it can be that of a tiny edge.
    const double area = m_area - lostArea(in, tIn, out, tOut, piece);
    const bool inUsedUp = inRoom == Room::UsedUp;
    const bool outUsedUp = outRoom == Room::UsedUp;
    if (m_returns && (inUsedUp || outUsedUp)) {
        const bool nothingLeft =
            isNothing(area, tol::kCurve * distance(piece.start(), piece.end()));
        const bool intoCorner = runsIntoCorner(vertex, turn, piece, inUsedUp, outUsedUp);
        // Looking for a crossing takes long, and mostly both say the same.
        if (nothingLeft != intoCorner && !m_crossesItself)
            m_crossesItself = crossesItself(m_segments, boxes(), m_asking, m_part);
        if (nothingLeft == intoCorner ? nothingLeft : *m_crossesItself ? intoCorner : nothingLeft)
            return CornerResult::CutsContour;
    }
    m_area = area;
    m_trimEnd[inIndex] = tIn;
    m_trimStart[vertex] = tOut;
    accept(std::move(accepted));
    return CornerResult::Treated;
}

bool Corners::runsIntoCorner(std::size_t vertex, double turn, const Segment& piece, bool inUsedUp,
                             bool outUsedUp) const {
    const std::size_t n = m_segments.size();
    const std::size_t inIndex = vertex == 0 ? n - 1 : vertex - 1;
    if (inIndex == vertex)
        return false; // nothing else goes on from there
    const auto cutAt = [this](std::size_t at) -> const std::vector<Segment>& {
        return std::find_if(m_accepted.begin(), m_accepted.end(),
                            [at](const Accepted& a) { return a.vertex == at; })
            ->cut;
    };
    // All directions lead away from the end of the cut. `side` is that of the corner, seen
    // along the cut: 1 for the left.
    const auto between = [](Vec2 cut, Vec2 edge, Vec2 rest, double side) {
        const double corner = side * std::atan2(cross(cut, edge), dot(cut, edge));
        const double by = side * std::atan2(cross(cut, rest), dot(cut, rest));
        // A fillet goes on in the direction of the edge, and there is nothing between.
        return isSomething(by) && isAtMost(by, corner);
    };
    const double side = turn > 0.0 ? 1.0 : -1.0;
    if (inUsedUp) {
        const Segment& in = m_segments[inIndex];
        const double from = m_trimStart[inIndex];
        const std::size_t previous = (inIndex + n - 1) % n;
        const Vec2 rest =
            from > 0.0 ? cutAt(inIndex).back().endDirection() : m_segments[previous].endDirection();
        if (between(piece.startDirection(), part(in, from, 1.0).startDirection(), rest * -1.0,
                    -side))
            return true;
    }
    if (outUsedUp) {
        const Segment& out = m_segments[vertex];
        const double to = m_trimEnd[vertex];
        const std::size_t next = (vertex + 1) % n;
        const Vec2 rest =
            to < 1.0 ? cutAt(next).front().startDirection() : m_segments[next].startDirection();
        if (between(piece.endDirection() * -1.0, part(out, 0.0, to).endDirection() * -1.0, rest,
                    side))
            return true;
    }
    return false;
}

const detail::BoxTree& Corners::boxes() {
    if (!m_boxes)
        m_boxes.emplace(boundsOfEach(m_segments));
    return *m_boxes;
}

bool Corners::passesThroughCorner(std::size_t vertex, double tIn, double tOut,
                                  const Segment& piece) {
    const std::size_t n = m_segments.size();
    const std::size_t inIndex = vertex == 0 ? n - 1 : vertex - 1;
    if (inIndex == vertex)
        return false; // there is nothing else
    const Segment& in = m_segments[inIndex];
    const Segment& out = m_segments[vertex];
    const Vec2 corner = out.start();
    std::vector<Segment> outline{piece.reversed()};
    if (tIn < 1.0)
        outline.push_back(part(in, tIn, 1.0));
    if (tOut > 0.0)
        outline.push_back(part(out, 0.0, tOut));

    // Edges that join, or almost, meet near there without crossing.
    const auto isAtAnEnd = [&](Vec2 p) {
        const double least =
            std::min({distance(p, corner), distance(p, piece.start()), distance(p, piece.end())});
        return isNothing(least, 2.0 * tol::kCurve);
    };
    const auto crosses = [&](std::size_t j, std::size_t edge, double from, double to) {
        if (staysBeside(m_segments[edge], m_segments[j]))
            return false;
        for (const Meeting& meeting : meetings(m_segments[j], m_segments[edge]))
            if (meeting.tb > from && meeting.tb < to && !isAtAnEnd(meeting.point) &&
                changesSides(passageAt(m_segments, j, meeting.ta),
                             passageAt(m_segments, edge, meeting.tb)))
                return true;
        return false;
    };
    const Bounds around = boundsOf(outline);
    const auto isInside = [&](Vec2 p) {
        if (p.x < around.min.x || p.x > around.max.x || p.y < around.min.y || p.y > around.max.y)
            return false;
        double seen = 0.0;
        for (const Segment& side : outline)
            seen += angleSeen(side, p);
        return isExactlyLess(std::numbers::pi, std::abs(seen)) &&
               std::none_of(outline.begin(), outline.end(), [&](const Segment& side) {
                   return isSame(side.pointAt(nearestParameter(side, p)), p, tol::kCurve);
               });
    };
    bool found = false;
    boxes().at(detail::grown(around, tol::kSamePoint), [&](std::size_t j) {
        found = (j != inIndex && crosses(j, inIndex, tIn, 1.0)) ||
                (j != vertex && crosses(j, vertex, 0.0, tOut));
        // Not of the two edges: they can bend into the corner behind a fillet between them.
        if (!found && j != inIndex && j != vertex)
            for (const double t : {0.25, 0.5, 0.75})
                found = found || isInside(m_segments[j].pointAt(t));
        return !found && mayGoOn(kMeeting);
    });
    return found;
}

double Corners::lostArea(const Segment& in, double tIn, const Segment& out, double tOut,
                         const Segment& piece) const {
    const Vec2 corner = out.start();
    double area = -piece.areaFrom(corner);
    if (tIn < 1.0)
        area += part(in, tIn, 1.0).areaFrom(corner);
    if (tOut > 0.0)
        area += part(out, 0.0, tOut).areaFrom(corner);
    return area * m_orientation;
}

// Trims lie in [0, 1], so this also tells an exit at the far end of its edge.
Corners::Room Corners::room(std::size_t segment, double start, double end) const {
    const Segment& s = m_segments[segment];
    const auto [low, high] = std::minmax(start, end);
    // Both ends of a loop are one place too, but not all of it is used up.
    if (isExactly(low, high) || isNothing(part(s, low, high).length()))
        return Room::UsedUp;
    return start < end ? Room::Some : Room::TooLittle;
}

// The shape may meet the contour only where it leaves the two edges and at the
// corner. Anything else would be inside the cut, and splicing would not give the
// union.
bool Corners::clearOfContour(const std::vector<Segment>& shape, std::size_t in, std::size_t out,
                             Vec2 corner, Vec2 inExit, Vec2 outExit,
                             const std::vector<Vec2>& shared) {
    const auto isClear = [&](std::size_t j) {
        // A fillet is tangent to the line or circle each of its edges lies on, or its disc
        // has nothing of them inside, so it touches them only where it joins them. Asking
        // meetings() would only measure how flat that touch is: with a large radius the two stay
        // within kSamePoint for a long way and the meeting can land far from the join.
        if (m_method.kind == Method::Kind::Fillet && (j == in || j == out))
            return true;
        const Segment& segment = m_segments[j];
        for (const Segment& piece : shape) {
            if (sameLine(segment, piece))
                return false;
            for (const Meeting& meeting : meetings(segment, piece)) {
                const bool allowed = holds(shared, meeting.point) ||
                                     ((j == in || j == out) && samePlace(meeting.point, corner)) ||
                                     (j == in && samePlace(meeting.point, inExit)) ||
                                     (j == out && samePlace(meeting.point, outExit));
                if (!allowed)
                    return false;
            }
        }
        return true;
    };
    bool clear = true;
    boxes().at(detail::grown(boundsOf(shape), tol::kSamePoint), [&](std::size_t j) {
        clear = isClear(j);
        return clear && mayGoOn(kMeeting);
    });
    return clear;
}

std::pair<std::vector<Segment>, std::size_t> Corners::result() const {
    const std::size_t n = m_segments.size();
    std::vector<Segment> edges; // a line without length where an edge is used up
    edges.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const Segment& s = m_segments[i];
        const double from = m_trimStart[i];
        const double to = m_trimEnd[i];
        if (from < to) {
            edges.push_back(part(s, from, to));
            continue;
        }
        const Vec2 p = from <= 0.0 ? s.start() : from >= 1.0 ? s.end() : s.pointAt(from);
        edges.push_back(Segment::line(p, p));
    }
    std::vector<const Accepted*> at(n, nullptr);
    for (const Accepted& accepted : m_accepted)
        at[accepted.vertex] = &accepted;

    std::vector<Segment> segments;
    std::size_t leading = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (at[i]) {
            const Segment& in = edges[i == 0 ? n - 1 : i - 1];
            const auto cut = chained(at[i]->cut, in.end(), edges[i].start());
            segments.insert(segments.end(), cut.begin(), cut.end());
            if (i == 0)
                leading = cut.size();
        }
        if (m_trimStart[i] < m_trimEnd[i])
            segments.push_back(edges[i]);
    }
    return {std::move(segments), leading};
}

CornerOutcome process(const Contour& contour, const CornerOptions& options, Method method,
                      const GoesOn& goesOn) {
    CornerOutcome outcome{contour, {}};
    const std::size_t n = contour.segments().size();
    const bool valid =
        isSomething(options.radius) &&
        (method.replaces() ||
         (options.largestAngle > 0.0 && isExactlyLess(options.largestAngle, std::numbers::pi))) &&
        !(method.kind == Method::Kind::Tbone && !(method.largestDeviation >= 0.0));
    assert(valid);
    if (!valid)
        return outcome;

    const bool reversed = options.cutter == Side::Right;
    // Vertex i of the contour is vertex n - i of the reversed one.
    const auto mapped = [&](std::size_t vertex) { return reversed ? (n - vertex) % n : vertex; };
    const auto interior = [&](std::size_t vertex) {
        return vertex < n && (contour.closed() || vertex > 0);
    };

    const Contour working = reversed ? contour.reversed() : contour;
    Corners corners(working, options, method, goesOn);
    const bool chosen = !options.vertices.empty();
    std::vector<std::size_t> vertices = options.vertices;
    if (!chosen)
        for (std::size_t vertex = 0; vertex < n; ++vertex)
            vertices.push_back(vertex);
    std::sort(vertices.begin(), vertices.end());
    vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());
    std::vector<std::size_t> inWorking;
    for (std::size_t vertex : vertices) {
        if (interior(vertex))
            inWorking.push_back(mapped(vertex));
        else if (chosen)
            outcome.corners.push_back({vertex, CornerResult::NoCorner});
    }
    // When two cuts compete the corner further left wins, then the lower one. The
    // order of travel would do as well, but then a contour drawn the other way round
    // would get different cuts.
    std::vector<double> lefts;
    std::vector<double> lows;
    for (const Segment& segment : working.segments()) {
        lefts.push_back(segment.start().x);
        lows.push_back(segment.start().y);
    }
    const std::vector<std::size_t> columns = ranksOf(lefts);
    const std::vector<std::size_t> rows = ranksOf(lows);
    std::ranges::stable_sort(inWorking, {}, [&](std::size_t vertex) {
        return std::pair(columns[vertex], rows[vertex]);
    });
    if (!corners.look(inWorking, chosen))
        return {contour, {}};
    for (CornerReport report : corners.reports) {
        report.vertex = mapped(report.vertex);
        outcome.corners.push_back(report);
    }
    std::sort(outcome.corners.begin(), outcome.corners.end(),
              [](const CornerReport& a, const CornerReport& b) { return a.vertex < b.vertex; });

    auto [segments, leading] = corners.result();
    if (reversed) {
        std::reverse(segments.begin(), segments.end());
        for (Segment& segment : segments)
            segment = segment.reversed();
        std::rotate(segments.begin(), segments.end() - static_cast<std::ptrdiff_t>(leading),
                    segments.end());
    }
    auto made = Contour::fromSegments(std::move(segments), contour.closed());
    assert(made);
    if (made)
        outcome.contour = std::move(*made);
    return outcome;
}

} // namespace

double turnAt(const Contour& contour, std::size_t vertex) {
    const std::vector<Segment>& segments = contour.segments();
    if (vertex >= segments.size() || (vertex == 0 && !contour.closed()))
        return 0.0;
    return turnBetween(segments[vertex == 0 ? segments.size() - 1 : vertex - 1], segments[vertex]);
}

CornerOutcome dogbone(const Contour& contour, const CornerOptions& options, const GoesOn& goesOn) {
    return process(contour, options, Method{}, goesOn);
}

CornerOutcome tbone(const Contour& contour, const CornerOptions& options, TboneEdge edge,
                    double largestDeviation, std::optional<Vec2> near, const GoesOn& goesOn) {
    return process(contour, options, Method{Method::Kind::Tbone, edge, largestDeviation, near},
                   goesOn);
}

CornerOutcome fillet(const Contour& contour, double radius,
                     const std::vector<std::size_t>& vertices, const GoesOn& goesOn) {
    return process(contour, CornerOptions{Side::Left, radius, 0.0, vertices},
                   Method{Method::Kind::Fillet, {}, 0.0}, goesOn);
}

CornerOutcome chamfer(const Contour& contour, double distance,
                      const std::vector<std::size_t>& vertices, const GoesOn& goesOn) {
    return process(contour, CornerOptions{Side::Left, distance, 0.0, vertices},
                   Method{Method::Kind::Chamfer, {}, 0.0}, goesOn);
}

} // namespace hobel::geom
