// SPDX-License-Identifier: EUPL-1.2
#include "geom/chop.h"

#include "geom/compare.h"
#include "geom/overlap.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <queue>
#include <tuple>
#include <utility>

// How it works. Two parts that are nearer to each other than twice the clearance let no line
// through between them. A line that has every other part wholly on one of its sides, and runs in
// the middle between the two sides, is therefore never nearer than the clearance to any of them.
// So a search on a grid only decides which parts are on which side, and which ones are crossed. The
// middle is then found to the last digit, and what is too near to a crossed part is taken out.

namespace hobel::geom {
namespace {

using detail::BoxTree;
using detail::grown;

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr int kNone = -1;

// What a way costs per millimetre: 1, and more
constexpr double kAside = 8.0;  // a whole share away from its place, growing with the square,
constexpr double kClosed = 3.0; // through a part, or between two that are too near to each other,
constexpr double kClosedAtPlace = 0.5; // and that at its place for a line that has to end.

// What an interruption costs besides, in heights of the area: more than nearly every way around.
constexpr double kInterrupted = 3.0;

// How far a straight piece may be off the middle, as a share of the room on each side, and where
// only one side is near.
constexpr double kOffMiddle = 0.3;
constexpr double kOffPlace = 0.5;

// And how far when it only saves places that hardly matter.
constexpr double kHardlyOff = 0.02;

// How near a line comes to parts that are on one side of it only, in clearances.
constexpr double kBesideOne = 2.0;

Vec2 swapped(Vec2 p) {
    return {p.y, p.x};
}

Bounds swapped(const Bounds& box) {
    return {swapped(box.min), swapped(box.max)};
}

Vec2 nearestOn(Vec2 a, Vec2 b, Vec2 p) {
    const Vec2 along = b - a;
    const double square = dot(along, along);
    const double t = square > 0.0 ? std::clamp(dot(p - a, along) / square, 0.0, 1.0) : 0.0;
    return a + along * t;
}

double distanceToLine(Vec2 a, Vec2 b, Vec2 p) {
    return distance(nearestOn(a, b, p), p);
}

struct Span {
    double from;
    double to;
};

// Where square * t * t + 2 * half * t + rest is below 0. Neither end is a difference of two
// numbers that are nearly the same. `square` is above 0.
std::optional<Span> belowZero(double square, double half, double rest) {
    const double root = half * half - square * rest;
    if (!(root > 0.0))
        return std::nullopt;
    if (std::isinf(root)) // with a clearance beyond all measure
        return Span{-kInfinity, kInfinity};
    const double sum = -(half + std::copysign(std::sqrt(root), half));
    const double one = sum / square;
    const double two = rest / sum;
    return Span{std::min(one, two), std::max(one, two)};
}

// A piece of an outline: a line, or an arc of an eighth of a turn at most. The centre of a nearly
// flat arc is so far away that no distance to it has digits enough. Its direction has, so all is
// reckoned from the beginning of the arc.
struct Piece {
    Vec2 from;
    Vec2 to;
    Vec2 centre;
    double radius = 0.0; // 0 for a line
    double turn = 0.0;   // of an arc: 1 if it goes counter-clockwise, or -1

    bool isArc() const { return radius > 0.0; }

    // Whether the way from the centre to `p` or on from there leads over the arc.
    bool faces(Vec2 p) const {
        return turn * cross(from - centre, p - from) >= 0.0 &&
               turn * cross(p - to, to - centre) >= 0.0;
    }
    // The square of the distance from the centre to `p`, less that of the radius.
    double beyond(Vec2 p) const {
        const Vec2 way = p - from;
        return dot(way, way) + 2.0 * dot(way, from - centre);
    }
    // How far `p` is outside the circle.
    double outside(Vec2 p) const { return beyond(p) / (distance(p, centre) + radius); }
    // Whether `p` is between the arc and the line from its beginning to its end.
    bool holds(Vec2 p) const {
        return isArc() && turn * cross(to - from, p - from) < 0.0 && beyond(p) < 0.0;
    }
    Vec2 nearestTo(Vec2 p) const {
        if (!isArc())
            return nearestOn(from, to, p);
        const double away = distance(p, centre);
        if (away > 0.0 && faces(p))
            return p - (p - centre) * (outside(p) / away);
        return isExactlyAtMost(distance(p, from), distance(p, to)) ? from : to;
    }
    double distanceTo(Vec2 p) const {
        if (isArc() && faces(p))
            return std::abs(outside(p));
        return isArc() ? std::min(distance(p, from), distance(p, to)) : distanceToLine(from, to, p);
    }
    Bounds box() const {
        Bounds box;
        box.include(from);
        box.include(to);
        if (!isArc())
            return box;
        const Vec2 half = (to - from) * 0.5;
        const double square = dot(half, half);
        const double toChord = std::sqrt(std::max(radius * radius - square, 0.0));
        return grown(box, square / (radius + toChord));
    }
};

Piece swapped(const Piece& piece) {
    return {swapped(piece.from), swapped(piece.to), swapped(piece.centre), piece.radius,
            -piece.turn};
}

// The arc from `a` over `b` to `c`, or a line if it hardly rises.
Piece arcOver(Vec2 a, Vec2 b, Vec2 c) {
    const Vec2 first = b - a;
    const Vec2 second = c - a;
    const double area = 2.0 * cross(first, second);
    if (isNothing(std::abs(area), 2.0 * tol::kFlatArc * length(second)))
        return {a, c, {}, 0.0, 0.0};
    const Vec2 toCentre{(second.y * dot(first, first) - first.y * dot(second, second)) / area,
                        (first.x * dot(second, second) - second.x * dot(first, first)) / area};
    return {a, c, a + toCentre, length(toCentre), area > 0.0 ? 1.0 : -1.0};
}

// Whether this stretch of a curve goes on along the line from its beginning to its end. If it turns
// back it can reach past them, and that is not to be seen at a few places on it.
bool goesForward(const Segment& curve, double from, double to) {
    const Segment upToEnd = to < 1.0 ? curve.split(to).first : curve;
    const Segment own = from > 0.0 ? upToEnd.split(from / to).second : upToEnd;
    const Vec2 along = own.end() - own.start();
    return dot(own.control1() - own.start(), along) >= 0.0 &&
           dot(own.control2() - own.control1(), along) >= 0.0 &&
           dot(own.end() - own.control2(), along) >= 0.0;
}

void addCurve(const Segment& curve, double from, double to, double rise, int depth,
              std::vector<Piece>& pieces) {
    const auto at = [&](double share) { return curve.pointAt(from + (to - from) * share); };
    const Vec2 middle = at(0.5);
    const Piece piece = arcOver(at(0.0), middle, at(1.0));
    const auto isOn = [&](Vec2 p) { return isNothing(piece.distanceTo(p), 0.5 * tol::kSamePoint); };
    // A piece of a curve that turns back or bends both ways can have its middle on a line.
    const double size = distance(piece.from, piece.to);
    const bool isShort = distanceToLine(piece.from, piece.to, middle) <= std::min(rise, 0.1 * size);
    if (depth >= 20 || (depth >= 2 && isShort && goesForward(curve, from, to) && isOn(at(0.25)) &&
                        isOn(at(0.75)))) {
        pieces.push_back(isShort ? piece : Piece{piece.from, piece.to, {}, 0.0, 0.0});
        return;
    }
    const double half = 0.5 * (from + to);
    addCurve(curve, from, half, rise, depth + 1, pieces);
    addCurve(curve, half, to, rise, depth + 1, pieces);
}

// None of the pieces rises further than `rise` above the line from its beginning to its end.
std::vector<Piece> piecesOf(const Contour& contour, double rise) {
    std::vector<Piece> pieces;
    for (const Segment& segment : contour.segments()) {
        if (segment.kind() == Segment::Kind::Line) {
            pieces.push_back({segment.start(), segment.end(), {}, 0.0, 0.0});
        } else if (segment.kind() == Segment::Kind::Cubic) {
            addCurve(segment, 0.0, 1.0, rise, 0, pieces);
        } else {
            const double sweep = std::abs(segment.sweep());
            const double most =
                4.0 * std::asin(std::sqrt(std::min(0.5 * rise / segment.radius(), 0.5)));
            constexpr double kEighth = 0.785;
            const auto count =
                std::size_t(std::clamp(std::ceil(sweep / std::min(most, kEighth)), 1.0, 1e5));
            for (std::size_t i = 0; i < count; ++i) {
                const Vec2 from = i == 0 ? segment.start() : pieces.back().to;
                const Vec2 to =
                    i + 1 == count ? segment.end() : segment.pointAt(double(i + 1) / double(count));
                pieces.push_back({from, to, segment.centre(), segment.radius(),
                                  segment.sweep() > 0.0 ? 1.0 : -1.0});
            }
        }
    }
    return pieces;
}

std::vector<Bounds> boxesOf(const std::vector<Piece>& pieces) {
    std::vector<Bounds> boxes;
    boxes.reserve(pieces.size());
    for (const Piece& piece : pieces)
        boxes.push_back(piece.box());
    return boxes;
}

struct Part {
    explicit Part(std::vector<Piece> outline) : pieces(std::move(outline)), edges(boxesOf(pieces)) {
        for (std::size_t i = 0; i < pieces.size(); ++i)
            box.include(edges.box(i));
    }

    // An outline that crosses itself has everything inside that it goes around.
    bool contains(Vec2 p) const {
        int turns = 0;
        edges.at({p, {std::max(p.x, box.max.x), p.y}}, [&](std::size_t i) {
            const Vec2 a = pieces[i].from;
            const Vec2 b = pieces[i].to;
            if ((a.y > p.y) != (b.y > p.y) && a.x + (b.x - a.x) * ((p.y - a.y) / (b.y - a.y)) > p.x)
                turns += b.y > a.y ? 1 : -1;
            if (pieces[i].holds(p))
                turns += pieces[i].turn > 0.0 ? 1 : -1;
            return true;
        });
        return turns != 0;
    }

    Vec2 nearestTo(Vec2 p) const {
        Vec2 nearest = pieces.front().from;
        double least = distance(nearest, p);
        edges.nearest(
            p, [&] { return least; },
            [&](std::size_t i) {
                const Vec2 q = pieces[i].nearestTo(p);
                if (const double d = distance(p, q); isExactlyLess(d, least)) {
                    least = d;
                    nearest = q;
                }
            });
        return nearest;
    }

    // The distance to the outline, or `least` if that is smaller.
    double distanceTo(Vec2 p, double least) const {
        edges.nearest(
            p, [&] { return least; },
            [&](std::size_t i) { least = std::min(least, pieces[i].distanceTo(p)); });
        return least;
    }

    std::vector<Piece> pieces;
    Bounds box;
    BoxTree edges;
};

// How near a line may come to a part: the clearance, less what rounding may take.
double reachOf(double clearance) {
    return std::max(downTo(clearance), 0.5 * tol::kSamePoint);
}

// What of an outline lies where `depth` is not above 0, as outlines of their own. `depth` is linear
// and `along` counts along the line where it is 0. `inward` is the direction in which `depth`
// falls. An arc with both ends inside stays as it is.
template <typename Depth, typename Along>
void addClipped(std::vector<Piece> outline, Vec2 inward, Depth depth, Along along,
                std::vector<std::vector<Piece>>& to) {
    // An arc that only reaches in between its ends is two, with an end where it is furthest in.
    for (std::size_t i = 0; i < outline.size(); ++i) {
        Piece& piece = outline[i];
        if (!piece.isArc() || depth(piece.from) <= 0.0 || depth(piece.to) <= 0.0)
            continue;
        const Vec2 furthest = piece.nearestTo(piece.centre + inward * piece.radius);
        if (depth(furthest) > 0.0)
            continue;
        Piece rest = piece;
        piece.to = rest.from = furthest;
        outline.insert(outline.begin() + std::ptrdiff_t(i) + 1, rest);
    }
    const std::size_t count = outline.size();
    std::size_t first = 0; // a piece that begins outside
    while (first < count && depth(outline[first].from) <= 0.0)
        ++first;
    if (first == count) {
        to.push_back(std::move(outline));
        return;
    }
    // The stretches inside, each from where it comes in to where it leaves.
    std::vector<std::vector<Piece>> stretches;
    for (std::size_t i = 0; i < count; ++i) {
        Piece piece = outline[(first + i) % count];
        const double before = depth(piece.from);
        const double behind = depth(piece.to);
        if (before > 0.0 && behind > 0.0)
            continue;
        if ((before > 0.0) != (behind > 0.0)) {
            Vec2 low = piece.from;
            Vec2 high = piece.to;
            Vec2 edge = low + (high - low) * (before / (before - behind));
            if (piece.isArc()) {
                for (int k = 0; k < 60; ++k) {
                    edge = piece.nearestTo(midpoint(low, high));
                    ((depth(edge) > 0.0) == (before > 0.0) ? low : high) = edge;
                }
            }
            (before > 0.0 ? piece.from : piece.to) = edge;
        }
        if (before > 0.0)
            stretches.emplace_back();
        stretches.back().push_back(piece);
    }
    // Along the line each end goes on where the next beginning that is still free is, like the
    // brackets in a term. So only what is inside the outline gets an edge there, and arms that hang
    // together further out come apart.
    struct End {
        double at;
        std::size_t stretch;
        bool isBeginning;
    };
    std::vector<End> ends;
    for (std::size_t i = 0; i < stretches.size(); ++i) {
        ends.push_back({along(stretches[i].front().from), i, true});
        ends.push_back({along(stretches[i].back().to), i, false});
    }
    std::ranges::stable_sort(ends, {}, &End::at);
    std::vector<std::size_t> follows(stretches.size(), 0);
    std::vector<End> open;
    for (const End& end : ends) {
        if (open.empty() || open.back().isBeginning == end.isBeginning) {
            open.push_back(end);
            continue;
        }
        const End& other = open.back();
        follows[end.isBeginning ? other.stretch : end.stretch] =
            end.isBeginning ? end.stretch : other.stretch;
        open.pop_back();
    }
    std::vector<bool> isUsed(stretches.size(), false);
    for (std::size_t i = 0; i < stretches.size(); ++i) {
        std::vector<Piece> loop;
        for (std::size_t k = i; !isUsed[k]; k = follows[k]) {
            isUsed[k] = true;
            loop.insert(loop.end(), stretches[k].begin(), stretches[k].end());
            loop.push_back({stretches[k].back().to, stretches[follows[k]].front().from, {}, 0, 0});
        }
        if (!loop.empty())
            to.push_back(std::move(loop));
    }
}

// What of the parts lies in the box, each piece as a part of its own.
std::vector<Part> clipped(std::vector<Part> parts, const Bounds& box) {
    std::vector<Part> result;
    for (Part& part : parts) {
        const Bounds& own = part.box;
        if (own.min.x >= box.min.x && own.min.y >= box.min.y && own.max.x <= box.max.x &&
            own.max.y <= box.max.y) {
            result.push_back(std::move(part));
            continue;
        }
        std::vector<std::vector<Piece>> outlines{std::move(part.pieces)};
        const auto clip = [&](Vec2 inward, auto depth, auto along) {
            std::vector<std::vector<Piece>> next;
            for (std::vector<Piece>& outline : outlines)
                addClipped(std::move(outline), inward, depth, along, next);
            outlines = std::move(next);
        };
        const auto x = [](Vec2 p) { return p.x; };
        const auto y = [](Vec2 p) { return p.y; };
        clip({1, 0}, [&](Vec2 p) { return box.min.x - p.x; }, y);
        clip({-1, 0}, [&](Vec2 p) { return p.x - box.max.x; }, y);
        clip({0, 1}, [&](Vec2 p) { return box.min.y - p.y; }, x);
        clip({0, -1}, [&](Vec2 p) { return p.y - box.max.y; }, x);
        for (std::vector<Piece>& outline : outlines)
            result.emplace_back(std::move(outline));
    }
    return result;
}

BoxTree boxesOf(const std::vector<Part>& parts) {
    std::vector<Bounds> boxes;
    boxes.reserve(parts.size());
    for (const Part& part : parts)
        boxes.push_back(part.box);
    return BoxTree(std::move(boxes));
}

struct Closest {
    double distance = kInfinity;
    Vec2 a;
    Vec2 b;
};

// Where two pieces meet or cross.
std::optional<Vec2> meeting(const Piece& a, const Piece& b) {
    if (!a.isArc() && !b.isArc()) {
        const Vec2 p = a.from;
        const Vec2 q = a.to;
        const Vec2 r = b.from;
        const Vec2 s = b.to;
        const double side1 = cross(q - p, r - p);
        const double side2 = cross(q - p, s - p);
        const double side3 = cross(s - r, p - r);
        const double side4 = cross(s - r, q - r);
        if ((side1 > 0.0) != (side2 > 0.0) && (side3 > 0.0) != (side4 > 0.0))
            return p + (q - p) * (side3 / (side3 - side4));
        return std::nullopt;
    }
    // The smaller circle first: beside it nothing is far away, and no digits are lost.
    if (!a.isArc() || (b.isArc() && isExactlyLess(b.radius, a.radius)))
        return meeting(b, a);
    // Both places where the circle of `a` meets the line of `b`, or the line through the places
    // where it meets the circle of `b`.
    Vec2 start = b.from;
    Vec2 way = b.to - b.from;
    if (b.isArc()) {
        const Vec2 between = b.centre - a.centre;
        const double square = dot(between, between);
        if (isExactly(square, 0.0))
            return std::nullopt;
        start = a.from + between * (0.5 * b.beyond(a.from) / square);
        way = perpendicular(between) / std::sqrt(square);
    }
    const double square = dot(way, way);
    if (isExactly(square, 0.0))
        return std::nullopt;
    const auto within = belowZero(square, dot(way, start - a.centre), a.beyond(start));
    if (!within)
        return std::nullopt;
    for (const double at : {within->from, within->to}) {
        const Vec2 p = start + way * at;
        if ((b.isArc() ? b.faces(p) : at >= 0.0 && at <= 1.0) && a.faces(p))
            return p;
    }
    return std::nullopt;
}

// Whether `inner` is inside `outer`. If a corner of one lies on the other it is no, as there
// contains() and meeting() depend on rounding and on how the outlines are drawn. For a hole that
// is wrong but does no harm: a part that is kept beside one around it only takes a little time.
bool liesIn(const Part& inner, const Part& outer, const std::function<bool()>& goesOn) {
    if (!std::ranges::all_of(inner.pieces, [&](Vec2 p) { return outer.contains(p); }, &Piece::from))
        return false;
    // Outlines that lie on each other for a while always have a corner there.
    const auto touches = [](const Part& part, const Part& other) {
        constexpr double kNear = 2.0 * tol::kSamePoint;
        return std::ranges::any_of(
            part.pieces, [&](Vec2 p) { return isExactlyLess(other.distanceTo(p, kNear), kNear); },
            &Piece::from);
    };
    if (touches(inner, outer) || touches(outer, inner))
        return false;
    // With all its corners inside it can still cross a hollow in between.
    constexpr int kAtOnce = 4096;
    int looks = 0;
    bool isInside = true;
    for (std::size_t i = 0; i < inner.pieces.size() && isInside; ++i)
        outer.edges.at(inner.edges.box(i), [&](std::size_t k) {
            isInside =
                !meeting(inner.pieces[i], outer.pieces[k]) && (++looks % kAtOnce != 0 || goesOn());
            return isInside;
        });
    return isInside;
}

// Not all of them if `goesOn` says false.
std::vector<Part> outermost(const std::vector<Contour>& drawn, const Bounds& near,
                            const std::function<bool()>& goesOn) {
    std::vector<Part> all;
    for (const Contour& contour : drawn) {
        if (!contour.closed() || !detail::touch(contour.bounds(), near))
            continue;
        if (!goesOn())
            return {};
        all.emplace_back(piecesOf(contour, tol::kChopRise));
    }
    std::ranges::stable_sort(all, std::greater{},
                             [](const Part& part) { return part.box.width() * part.box.height(); });
    const BoxTree boxes = boxesOf(all);
    std::vector<bool> isInner(all.size(), false);
    for (std::size_t i = 0; i < all.size() && goesOn(); ++i)
        boxes.at({all[i].pieces.front().from, all[i].pieces.front().from}, [&](std::size_t outer) {
            if (outer < i && !isInner[outer])
                isInner[i] = liesIn(all[i], all[outer], goesOn);
            return !isInner[i];
        });
    std::vector<Part> parts;
    for (std::size_t i = 0; i < all.size(); ++i)
        if (!isInner[i])
            parts.push_back(std::move(all[i]));
    return parts;
}

bool holds(const Bounds& box, Vec2 p) {
    return p.x >= box.min.x && p.x <= box.max.x && p.y >= box.min.y && p.y <= box.max.y;
}

// Where two parts are nearest to each other, if that is nearer than `limit`. With `within` only
// places count that have their middle in there. False from `goesOn` stops the work.
template <typename GoesOn>
Closest closest(const Part& a, const Part& b, double limit, const Bounds* within, GoesOn goesOn) {
    const auto counts = [&](Vec2 p, Vec2 q) { return !within || holds(*within, midpoint(p, q)); };
    // With a good guess to begin with most edges need no look.
    Vec2 guess = std::ranges::min_element(a.pieces, {}, [&](const Piece& piece) {
                     return detail::distanceTo(b.box, piece.from);
                 })->from;
    double guessed = kInfinity;
    Vec2 guessedOnB = guess;
    for (int i = 0; i < 8; ++i) {
        const Vec2 there = b.nearestTo(guess);
        const Vec2 back = a.nearestTo(there);
        if (!isExactlyLess(distance(there, back), guessed))
            break;
        guessed = distance(there, back);
        guess = back;
        guessedOnB = there;
    }
    Closest best{limit, guess, guessedOnB};
    if (counts(guess, guessedOnB))
        best.distance = std::min(limit, upTo(guessed));
    constexpr int kAtOnce = 4096;
    int looks = 0;
    const auto mayGoOn = [&] { return ++looks % kAtOnce != 0 || goesOn(); };
    const auto measure = [&](Vec2 p, const Piece& to, bool isOfA) {
        const Vec2 q = to.nearestTo(p);
        if (const double d = distance(p, q); isExactlyLess(d, best.distance) && counts(p, q))
            best = isOfA ? Closest{d, p, q} : Closest{d, q, p};
    };
    // Two pieces are nearest to each other at an end of one, or where the straight way from one to
    // the other goes through the centre of each arc.
    const auto measureMiddle = [&](const Piece& arc, const Piece& to, bool isOfA) {
        if (!arc.isArc())
            return;
        const Vec2 way = to.isArc() ? to.centre - arc.centre : perpendicular(to.to - to.from);
        const double size = length(way);
        if (isExactly(size, 0.0))
            return;
        for (const double by : {arc.radius / size, -arc.radius / size})
            if (const Vec2 p = arc.centre + way * by; arc.faces(p))
                measure(arc.nearestTo(p), to, isOfA);
    };
    bool isStopped = false;
    for (std::size_t i = 0; i < a.pieces.size() && best.distance > 0.0 && !isStopped; ++i) {
        const Piece& one = a.pieces[i];
        b.edges.at(grown(a.edges.box(i), best.distance), [&](std::size_t k) {
            const Piece& two = b.pieces[k];
            if (const auto meet = meeting(one, two); meet && counts(*meet, *meet)) {
                best = {0.0, *meet, *meet};
                return false;
            }
            measure(one.from, two, true);
            measure(one.to, two, true);
            measure(two.from, one, false);
            measure(two.to, one, false);
            measureMiddle(one, two, true);
            measureMiddle(two, one, false);
            isStopped = !mayGoOn();
            return !isStopped;
        });
        isStopped = isStopped || !mayGoOn();
    }
    return best;
}

class Sets {
public:
    explicit Sets(std::size_t count) : m_parent(count) {
        std::iota(m_parent.begin(), m_parent.end(), 0);
    }
    int of(int i) {
        while (m_parent[std::size_t(i)] != i)
            i = m_parent[std::size_t(i)] = m_parent[std::size_t(m_parent[std::size_t(i)])];
        return i;
    }
    void join(int a, int b) {
        m_parent[std::size_t(std::max(of(a), of(b)))] = std::min(of(a), of(b));
    }

private:
    std::vector<int> m_parent;
};

// add(span) for the places where the way from `a` to `b` is nearer than `reach` to a piece, as
// shares of the way. They can overlap.
template <typename Add> void addTooNear(Vec2 a, Vec2 b, const Piece& piece, double reach, Add add) {
    const auto offer = [&](double from, double to) {
        from = std::max(from, 0.0);
        to = std::min(to, 1.0);
        if (from < to)
            add(Span{from, to});
    };
    const Vec2 way = b - a;
    const double square = dot(way, way);
    const double size = std::sqrt(square);
    for (const Vec2 end : {piece.from, piece.to}) {
        // From the foot of the end on the way. The squares of its distances to the ends of the way
        // are so much larger than that of a tiny reach that its digits would be lost in them.
        const Vec2 toStart = a - end;
        const double beside = std::abs(cross(way, toStart)) / size;
        if (!isExactlyLess(beside, reach))
            continue;
        const double foot = -dot(way, toStart) / square;
        const double half = std::sqrt((reach - beside) * (reach + beside)) / size;
        offer(foot - half, foot + half);
    }

    double from = 0.0;
    double to = 1.0;
    // Keeps the shares t with low < start + t * rate < high.
    const auto keep = [&](double start, double rate, double low, double high) {
        if (isExactly(rate, 0.0)) {
            if (start <= low || start >= high)
                to = from;
            return;
        }
        const double one = (low - start) / rate;
        const double two = (high - start) / rate;
        from = std::max(from, std::min(one, two));
        to = std::min(to, std::max(one, two));
    };
    if (piece.isArc()) {
        // Nearer to the centre than the radius and `more`.
        const auto inCircle = [&](double more) {
            return belowZero(square, dot(way, a - piece.centre),
                             piece.beyond(a) - more * (2.0 * piece.radius + more));
        };
        const auto outer = inCircle(reach);
        if (!outer)
            return;
        const Vec2 first = (piece.from - piece.centre) * piece.turn;
        const Vec2 last = (piece.to - piece.centre) * -piece.turn;
        keep(cross(first, a - piece.from), cross(first, way), 0.0, kInfinity);
        keep(cross(last, a - piece.to), cross(last, way), 0.0, kInfinity);
        from = std::max(from, outer->from);
        to = std::min(to, outer->to);
        if (const auto inner =
                isExactlyLess(reach, piece.radius) ? inCircle(-reach) : std::nullopt) {
            offer(from, std::min(to, inner->from));
            offer(std::max(from, inner->to), to);
        } else {
            offer(from, to);
        }
    } else if (const double reaches = distance(piece.from, piece.to); reaches > 0.0) {
        const Vec2 along = (piece.to - piece.from) / reaches;
        keep(cross(along, a - piece.from), cross(along, way), -reach, reach);
        keep(dot(along, a - piece.from), dot(along, way), 0.0, reaches);
        offer(from, to);
    }
}

// In order and without overlaps.
std::vector<Span> merged(std::vector<Span> spans) {
    std::ranges::sort(spans, {}, &Span::from);
    std::vector<Span> result;
    for (const Span& span : spans)
        if (!result.empty() && span.from <= result.back().to)
            result.back().to = std::max(result.back().to, span.to);
        else
            result.push_back(span);
    return result;
}

// Where the way from `a` to `b` is inside the box, not only at its edge.
std::optional<Span> inside(const Bounds& box, Vec2 a, Vec2 b) {
    Span span{0.0, 1.0};
    const auto cut = [&](double from, double to, double low, double high) {
        if (isExactly(from, to)) {
            if (from <= low || from >= high)
                span.to = span.from;
            return;
        }
        const double one = (low - from) / (to - from);
        const double two = (high - from) / (to - from);
        span = {std::max(span.from, std::min(one, two)), std::min(span.to, std::max(one, two))};
    };
    cut(a.x, b.x, box.min.x, box.max.x);
    cut(a.y, b.y, box.min.y, box.max.y);
    if (span.from < span.to)
        return span;
    return std::nullopt;
}

bool isFreeOf(const std::vector<Contour>& drawn, const Bounds& box) {
    // What only touches the edge is not in it, also where rounding moved it.
    const Bounds inner = grown(box, -tol::kCurve);
    if (inner.width() <= 0.0 || inner.height() <= 0.0)
        return false;
    return std::ranges::none_of(drawn, [&](const Contour& contour) {
        if (!detail::touch(contour.bounds(), inner))
            return false;
        std::vector<Piece> pieces = piecesOf(contour, tol::kCurve);
        const bool isIn = std::ranges::any_of(pieces, [&](const Piece& piece) {
            return inside(inner, piece.from, piece.to).has_value();
        });
        return isIn ||
               (contour.closed() && Part(std::move(pieces)).contains((box.min + box.max) * 0.5));
    });
}

// The directions in which a straight piece can leave a place and still pass near enough to others.
class Wedge {
public:
    explicit Wedge(Vec2 from) : m_from(from) {}

    void narrow(Vec2 to, double allowed) {
        const double away = distance(m_from, to);
        if (isExactlyAtMost(away, allowed))
            return;
        const double half = std::asin(allowed / away);
        const double angle = angleTo(to);
        if (m_isOpen)
            m_middle = angle;
        const double turn = m_isOpen ? 0.0 : fromMiddle(angle);
        m_isOpen = false;
        m_low = std::max(m_low, turn - half);
        m_high = std::min(m_high, turn + half);
    }

    // Only what is surely outside is not held.
    bool holds(Vec2 to) const {
        constexpr double kSpare = 1e-9;
        if (m_isOpen || to == m_from)
            return true;
        const double turn = fromMiddle(angleTo(to));
        return isExactlyAtMost(m_low - kSpare, turn) && isExactlyAtMost(turn, m_high + kSpare);
    }

private:
    double angleTo(Vec2 p) const { return std::atan2(p.y - m_from.y, p.x - m_from.x); }
    double fromMiddle(double angle) const {
        return std::remainder(angle - m_middle, 2.0 * std::numbers::pi);
    }

    Vec2 m_from;
    bool m_isOpen = true;  // in every direction
    double m_middle = 0.0; // of the first place that narrowed it
    double m_low = -kInfinity;
    double m_high = kInfinity;
};

struct Node {
    int column = 0;
    int row = 0;
    friend bool operator==(Node, Node) = default;
    friend Node operator+(Node a, Node b) { return {a.column + b.column, a.row + b.row}; }
    friend Node operator-(Node a, Node b) { return {a.column - b.column, a.row - b.row}; }
};

enum class Side : std::uint8_t { Left, Right, Crossed };

// Upright lines only. For level ones everything is swapped.
class Chopper {
public:
    // `goesOn` gets how far everything is, and false from it stops the work. The cells are `finer`
    // times as narrow and as low as usual.
    Chopper(const std::vector<Part>& parts, const Bounds& area, const std::optional<Bounds>& kept,
            int count, double clearance, int finer, const std::function<bool(double)>& goesOn)
        : m_goesOn(goesOn), m_parts(parts), m_boxes(boxesOf(parts)), m_area(area), m_kept(kept),
          m_count(count), m_finer(finer), m_clearance(clearance), m_reach(reachOf(clearance)),
          m_cutReach(upTo(m_reach, 0.5 * tol::kSamePoint)), m_share(area.width() / (count + 1)),
          m_bodies(parts.size()), m_clusters(parts.size()) {
        const double step = std::sqrt(area.width() * area.height() / tol::kChopNodes);
        const auto cells = [](double size, double by) {
            return int(std::clamp(std::ceil(size / by), 8.0, tol::kChopNodes / 8.0));
        };
        m_columns = cells(area.width(), std::min(step, m_share / 8.0));
        // Many lines make the columns narrow, and then there are fewer rows.
        m_rows = std::min(cells(area.height(), step), int(2.0 * tol::kChopNodes / m_columns));
        m_columns *= m_finer;
        m_rows *= m_finer;
        findInsides();
        findOwners();
    }

    // Looks for the lines of `numbers` and puts each into `lines` that is not interrupted or not
    // there yet. Returns those that finer cells may find a better way for.
    std::vector<int> look(const std::vector<int>& numbers, std::vector<ChopLine>& lines) {
        std::vector<int> missed;
        for (std::size_t i = 0; i < numbers.size() && mayGoOn(); ++i) {
            const auto number = std::size_t(numbers[i]);
            ChopLine found = line(numbers[i]);
            if (m_isStopped)
                break;
            if (found.isInterrupted && isMissed())
                missed.push_back(numbers[i]);
            if (number == lines.size())
                lines.push_back(std::move(found));
            else if (!found.isInterrupted)
                lines[number] = std::move(found);
            m_done = kPrepared + (1.0 - kPrepared) * double(i + 1) / double(numbers.size());
        }
        return missed;
    }

private:
    static constexpr double kPrepared = 0.2; // the share of the work before the first line

    bool mayGoOn() {
        m_isStopped = m_isStopped || !m_goesOn(m_done);
        return !m_isStopped;
    }

    int nodes() const { return (m_columns + 1) * (m_rows + 1); }
    std::size_t at(Node n) const {
        return std::size_t(n.row) * std::size_t(m_columns + 1) + std::size_t(n.column);
    }
    double columnAt(double column) const {
        return m_area.min.x + m_area.width() * (column / m_columns);
    }
    double rowAt(double row) const { return m_area.min.y + m_area.height() * (row / m_rows); }
    // Exact at the edges of the area.
    Vec2 place(Node n) const {
        return {n.column == m_columns ? m_area.max.x : columnAt(n.column),
                n.row == m_rows ? m_area.max.y : rowAt(n.row)};
    }
    Node nearestNode(Vec2 p) const {
        const auto index = [](double share, int most) {
            return int(std::lround(std::clamp(share, 0.0, 1.0) * most));
        };
        return {index((p.x - m_area.min.x) / m_area.width(), m_columns),
                index((p.y - m_area.min.y) / m_area.height(), m_rows)};
    }

    // Which part each node lies in, from where the outlines cross the rows.
    void findInsides() {
        m_inside.assign(std::size_t(nodes()), kNone);
        const double height = m_area.height() / m_rows;
        const double width = m_area.width() / m_columns;
        for (std::size_t k = 0; k < m_parts.size(); ++k) {
            const Part& part = m_parts[k];
            struct Crossing {
                int row;
                double x;
                int turn;
                auto operator<=>(const Crossing&) const = default;
            };
            std::vector<Crossing> crossings;
            for (const Piece& piece : part.pieces) {
                Vec2 a = piece.from;
                Vec2 b = piece.to;
                const int turn = b.y > a.y ? 1 : -1;
                if (a.y > b.y)
                    std::swap(a, b);
                const double first =
                    std::clamp((a.y - m_area.min.y) / height - 1.0, 0.0, 1.0 + m_rows);
                for (int row = int(first); row <= m_rows; ++row) {
                    const double y = place({0, row}).y;
                    if (y >= b.y)
                        break;
                    if (y >= a.y)
                        crossings.push_back(
                            {row, a.x + (b.x - a.x) * ((y - a.y) / (b.y - a.y)), turn});
                }
            }
            std::ranges::sort(crossings);
            int turns = 0; // comes back to 0 at the end of each row
            for (std::size_t i = 0; i + 1 < crossings.size(); ++i) {
                turns += crossings[i].turn;
                if (turns == 0)
                    continue;
                const auto column = [&](double x) {
                    return int(
                        std::clamp(std::ceil((x - m_area.min.x) / width), 0.0, 1.0 + m_columns));
                };
                const int end = column(crossings[i + 1].x);
                for (int c = column(crossings[i].x); c < end; ++c)
                    m_inside[at({c, crossings[i].row})] = int(k);
            }
        }
    }

    // Gives a chain of nodes without a gap to a body, where nobody has them yet.
    void addChain(Vec2 a, Vec2 b, int body) {
        const double steps = std::ceil(std::max(std::abs(b.x - a.x) / (m_area.width() / m_columns),
                                                std::abs(b.y - a.y) / (m_area.height() / m_rows)));
        const auto claim = [&](Node n) {
            if (m_owner[at(n)] == kNone)
                m_owner[at(n)] = body;
        };
        Node last = nearestNode(a);
        claim(last);
        const auto count = int(std::min(steps, double(m_columns + m_rows)));
        for (int i = 1; i <= count; ++i) {
            const Node next = nearestNode(a + (b - a) * (double(i) / count));
            claim({next.column, last.row});
            claim(next);
            last = next;
        }
    }

    // Two parts that let no line through between them, and where.
    struct Bar {
        Vec2 a, b;
        Vec2 middle;
        int first, second;
    };

    // Where in the area a place is too near to both parts, if there is one. What closes a gap
    // only outside is no wall. `distance` is that between the parts there.
    std::optional<std::pair<Bar, double>> barBetween(std::size_t i, std::size_t k, double narrow) {
        const Part& one = m_parts[i];
        const Part& two = m_parts[k];
        const auto goesOn = [&] { return mayGoOn(); };
        Closest gap = closest(one, two, narrow, nullptr, goesOn);
        if (!isExactlyLess(gap.distance, narrow))
            return std::nullopt;
        if (!holds(m_area, midpoint(gap.a, gap.b)))
            gap = closest(one, two, narrow, &m_area, goesOn);
        if (isExactlyLess(gap.distance, narrow))
            return std::pair(Bar{gap.a, gap.b, midpoint(gap.a, gap.b), int(i), int(k)},
                             gap.distance);
        // Then the two can still be nearer than the clearance to the same place of an edge.
        const Vec2 low = m_area.min;
        const Vec2 high = m_area.max;
        const std::array<Vec2, 5> corners{low, {high.x, low.y}, high, {low.x, high.y}, low};
        for (std::size_t c = 0; c + 1 < corners.size(); ++c) {
            const Vec2 a = corners[c];
            const Vec2 way = corners[c + 1] - a;
            const std::vector<Span> second = nearTo(two, a, a + way);
            for (const Span& span : nearTo(one, a, a + way))
                for (const Span& other : second) {
                    const double from = std::max(span.from, other.from);
                    const double to = std::min(span.to, other.to);
                    if (from >= to)
                        continue;
                    const Vec2 middle = a + way * (0.5 * (from + to));
                    const Bar bar{one.nearestTo(middle), two.nearestTo(middle), middle, int(i),
                                  int(k)};
                    return std::pair(bar, distance(bar.a, bar.b));
                }
        }
        return std::nullopt;
    }

    // Where the way from `a` to `b` is too near to the outline of a part.
    std::vector<Span> nearTo(const Part& part, Vec2 a, Vec2 b) const {
        std::vector<Span> spans;
        Bounds way;
        way.include(a);
        way.include(b);
        part.edges.at(grown(way, m_reach), [&](std::size_t i) {
            addTooNear(a, b, part.pieces[i], m_reach, [&](Span span) { spans.push_back(span); });
            return true;
        });
        return merged(std::move(spans));
    }

    // Every node nearer to a part than the clearance belongs to it. Parts that touch or overlap
    // are one body, and bodies that no line can separate are one cluster.
    void findOwners() {
        std::vector<Bar> bars;
        const double narrow = std::max(2.0 * m_reach, tol::kSamePoint);
        const double cell = std::hypot(m_area.width() / m_columns,
                                       m_area.height() / m_rows); // from corner to corner
        for (std::size_t i = 0; i < m_parts.size() && mayGoOn(); ++i)
            m_boxes.at(grown(m_parts[i].box, narrow), [&](std::size_t k) {
                if (k <= i)
                    return true;
                // Where one place in the area is this near to all of both, no line gets between
                // them, and every node there belongs to one of them anyway.
                Bounds both = m_parts[i].box;
                both.include(m_parts[k].box);
                const Vec2 middle = midpoint(both.min, both.max);
                const Vec2 p{std::clamp(middle.x, m_area.min.x, m_area.max.x),
                             std::clamp(middle.y, m_area.min.y, m_area.max.y)};
                const double farthest = std::hypot(std::max(both.max.x - p.x, p.x - both.min.x),
                                                   std::max(both.max.y - p.y, p.y - both.min.y));
                if (farthest < m_reach - cell &&
                    !detail::touch(grown(m_parts[i].box, tol::kSamePoint), m_parts[k].box)) {
                    m_clusters.join(int(i), int(k));
                    return true;
                }
                if (const auto found = barBetween(i, k, narrow)) {
                    m_clusters.join(int(i), int(k));
                    if (isNothing(found->second))
                        m_bodies.join(int(i), int(k));
                    bars.push_back(found->first);
                }
                return mayGoOn();
            });

        m_owner.assign(std::size_t(nodes()), kNone);
        for (int row = 0; row <= m_rows && mayGoOn(); ++row)
            for (int column = 0; column <= m_columns; ++column) {
                const std::size_t n = at({column, row});
                int owner = m_inside[n];
                if (owner == kNone) {
                    double least = m_reach;
                    const Vec2 p = place({column, row});
                    m_boxes.nearest(
                        p, [&] { return least; },
                        [&](std::size_t k) {
                            if (const double d = m_parts[k].distanceTo(p, least);
                                isExactlyLess(d, least)) {
                                least = d;
                                owner = int(k);
                            }
                        });
                }
                m_owner[n] = owner == kNone ? kNone : m_bodies.of(owner);
            }
        // So that nothing slips through between the nodes.
        for (const Bar& bar : bars) {
            if (!mayGoOn())
                return;
            addChain(bar.a, bar.middle, m_bodies.of(bar.first));
            addChain(bar.middle, bar.b, m_bodies.of(bar.second));
        }
        for (std::size_t k = 0; k < m_parts.size(); ++k)
            for (const Piece& piece : m_parts[k].pieces)
                if (detail::touch(piece.box(), m_area))
                    addChain(piece.from, piece.to, m_bodies.of(int(k)));
    }

    // Whether a part is in the way between two neighbouring nodes, or a gap that is too narrow.
    bool isClosed(Node a, Node b) {
        const int first = m_owner[at(a)];
        const int second = m_owner[at(b)];
        return first != kNone && second != kNone && m_clusters.of(first) == m_clusters.of(second);
    }

    // The two nodes that a step from one cell to a neighbour goes between. A cell has the number
    // of its lower left node.
    static std::pair<Node, Node> gate(Node cell, Node step) {
        const Node corner = cell + Node{std::max(step.column, 0), std::max(step.row, 0)};
        return {corner, corner + (step.column != 0 ? Node{0, 1} : Node{1, 0})};
    }

    // The cheapest way from below to above through the cells of the share, as the gates it takes.
    // `closedAtPlace` is what being in the way costs where the line is at its place.
    std::vector<std::pair<Node, Node>> cheapestWay(double home, double closedAtPlace) {
        const int width = m_last - m_first;
        const auto index = [&](Node cell) {
            return std::size_t(cell.row) * std::size_t(width) + std::size_t(cell.column - m_first);
        };
        const double stepX = m_area.width() / m_columns;
        const double stepY = m_area.height() / m_rows;
        struct Step {
            Node by;
            Node half; // of a slanting step: where it goes first
        };
        static constexpr std::array<Step, 12> kSteps{{{{0, 1}, {}},
                                                      {{1, 0}, {}},
                                                      {{-1, 0}, {}},
                                                      {{0, -1}, {}},
                                                      {{1, 1}, {1, 0}},
                                                      {{1, 1}, {0, 1}},
                                                      {{-1, 1}, {-1, 0}},
                                                      {{-1, 1}, {0, 1}},
                                                      {{1, -1}, {1, 0}},
                                                      {{1, -1}, {0, -1}},
                                                      {{-1, -1}, {-1, 0}},
                                                      {{-1, -1}, {0, -1}}}};
        constexpr std::uint8_t kStart = 255;
        constexpr std::uint8_t kWasClosed = 128; // the place before was reached by a closed gate
        const double interruption = kInterrupted * m_area.height();
        const double atPlace = upTo(0.5 * stepX);
        // Twice for each cell: reached by an open gate, and by one that something is in the way of.
        // Going from an open one to a closed one is an interruption.
        const std::size_t cells = std::size_t(width) * std::size_t(m_rows);
        std::vector<double> costs(2 * cells, kInfinity);
        std::vector<std::uint8_t> steps(costs.size(), kStart);
        // First goes what can be cheapest in the end: with the height that is still to climb.
        const auto ahead = [&](std::size_t i) {
            return evenly(stepY) * double(m_rows - 1 - int(i % cells / std::size_t(width)));
        };
        using Entry = std::pair<double, std::size_t>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
        const auto offer = [&](Node cell, bool closed, double cost, std::uint8_t step) {
            const std::size_t i = index(cell) + (closed ? cells : 0);
            cost = evenly(cost);
            if (cost < costs[i]) {
                costs[i] = cost;
                steps[i] = step;
                open.emplace(cost + ahead(i), i);
            }
        };
        // Goes through a gate: adds what that costs, and changes whether the last one was closed.
        const auto pass = [&](Node cell, Node step, bool& wasClosed, double& cost) {
            const auto [a, b] = gate(cell, step);
            const bool isNow = isClosed(a, b);
            const bool isAtPlace =
                step.column == 0 &&
                isExactlyAtMost(std::abs(columnAt(cell.column + 0.5) - home), atPlace);
            if (isNow)
                cost += (isAtPlace ? closedAtPlace : kClosed) * (step.column != 0 ? stepX : stepY);
            if (isNow && !wasClosed)
                cost += interruption;
            wasClosed = isNow;
        };
        // A line that begins or ends away from its place costs as if it went there along the edge,
        // or a way around at the side of the area would look no longer than a straight one.
        const auto alongEdge = [&](int column) {
            const double way = std::abs(columnAt(column + 0.5) - home);
            const double aside = way / m_share;
            return way * (1.0 + kAside * aside * aside / 3.0);
        };
        for (int column = m_first; column < m_last; ++column) {
            bool closed = false;
            double cost = alongEdge(column);
            pass({column, -1}, {0, 1}, closed, cost);
            offer({column, 0}, closed, cost, kStart);
        }

        double best = kInfinity;
        Node cell{m_first, 0};
        bool isLastClosed = isExactly(costs[index(cell)], kInfinity);
        std::size_t looks = 0;
        while (!open.empty()) {
            const auto [least, i] = open.top();
            open.pop();
            if (isExactlyAtMost(best, least) || (++looks % 4096 == 0 && !mayGoOn()))
                break;
            const double cost = costs[i];
            if (least > cost + ahead(i))
                continue;
            const bool wasClosed = i >= cells;
            const Node here{int(i % cells % std::size_t(width)) + m_first,
                            int(i % cells / std::size_t(width))};
            if (here.row == m_rows - 1) {
                bool closed = wasClosed;
                double all = cost + alongEdge(here.column);
                pass(here, {0, 1}, closed, all);
                all = evenly(all);
                if (all < best) {
                    best = all;
                    cell = here;
                    isLastClosed = wasClosed;
                }
            }
            for (std::size_t s = 0; s < kSteps.size(); ++s) {
                const auto [by, half] = kSteps[s];
                const Node next = here + by;
                if (next.column < m_first || next.column >= m_last || next.row < 0 ||
                    next.row >= m_rows)
                    continue;
                const double aside = (columnAt(next.column + 0.5) - home) / m_share;
                const double way = std::hypot(by.column * stepX, by.row * stepY);
                bool closed = wasClosed;
                double all = cost + way * (1.0 + kAside * aside * aside);
                if (half != Node{})
                    pass(here, half, closed, all);
                pass(here + half, by - half, closed, all);
                offer(next, closed, all, std::uint8_t(s | (wasClosed ? kWasClosed : 0)));
            }
        }

        std::vector<std::pair<Node, Node>> gates{gate(cell, {0, 1})};
        for (std::uint8_t step = 0;
             (step = steps[index(cell) + (isLastClosed ? cells : 0)]) != kStart;) {
            isLastClosed = (step & kWasClosed) != 0;
            const auto [by, half] = kSteps[step & ~unsigned(kWasClosed)];
            const Node before = cell - by;
            if (half == Node{}) {
                gates.push_back(gate(before, by));
            } else {
                gates.push_back(gate(before + half, by - half));
                gates.push_back(gate(before, half));
            }
            cell = before;
        }
        gates.push_back(gate({cell.column, -1}, {0, 1}));
        return gates;
    }

    // Everything in the share that hangs together with `from`, without passing a closed gate.
    template <typename MayPass> std::vector<bool> spread(int fromColumn, MayPass mayPass) const {
        std::vector<bool> isReached(std::size_t(nodes()), false);
        std::vector<Node> open;
        const auto add = [&](Node n) {
            if (!isReached[at(n)]) {
                isReached[at(n)] = true;
                open.push_back(n);
            }
        };
        for (int row = 0; row <= m_rows; ++row)
            add({fromColumn, row});
        while (!open.empty()) {
            const Node n = open.back();
            open.pop_back();
            for (const Node by : {Node{1, 0}, Node{-1, 0}, Node{0, 1}, Node{0, -1}}) {
                const Node next = n + by;
                if (next.column >= m_first && next.column <= m_last && next.row >= 0 &&
                    next.row <= m_rows && mayPass(n, next))
                    add(next);
            }
        }
        return isReached;
    }

    // What a straight piece costs, weighed like a step from cell to cell.
    double costOf(Vec2 a, Vec2 b, double home) const {
        const double u = (a.x - home) / m_share;
        const double v = (b.x - home) / m_share;
        return distance(a, b) * (1.0 + kAside * (u * u + u * v + v * v) / 3.0);
    }

    // Whether something lies between a stretch of the way and the straight piece from its first
    // place to its last one, so that the piece passes it on the other side.
    bool isAround(const std::vector<Vec2>& way, std::size_t first, std::size_t last) const {
        Bounds box;
        for (std::size_t i = first; i <= last; ++i)
            box.include(way[i]);
        bool isFound = false;
        m_boxes.at(box, [&](std::size_t k) {
            const Vec2 p = m_parts[k].pieces.front().from;
            for (std::size_t i = first, before = last; i <= last; before = i++) {
                const Vec2 a = way[before];
                const Vec2 b = way[i];
                if ((a.y > p.y) != (b.y > p.y) &&
                    a.x + (b.x - a.x) * ((p.y - a.y) / (b.y - a.y)) < p.x)
                    isFound = !isFound;
            }
            return !isFound;
        });
        return isFound;
    }

    // The way through the gates, from below to above. The cells know eight directions only, so it
    // has corners that nothing asks for: the cheapest straight pieces from place to place of it.
    std::vector<Vec2> wayThrough(const std::vector<std::pair<Node, Node>>& gates, double home) {
        std::vector<Vec2> all;
        const double half = upTo(0.5 * m_area.width() / m_columns);
        for (const auto& [a, b] : gates) {
            all.push_back(midpoint(place(a), place(b)));
            // The nearest that the cells come to the place of the line stands for the place itself.
            if (isExactlyAtMost(std::abs(all.back().x - home), half))
                all.back().x = home;
        }
        std::ranges::reverse(all);
        // Between two corners not each cell counts.
        constexpr std::size_t kStride = 4;
        std::vector<Vec2> way{all.front()};
        for (std::size_t i = 1, since = 1; i < all.size(); ++i, ++since)
            if (i + 1 == all.size() || since == kStride ||
                isSomething(distanceToLine(all[i - 1], all[i + 1], all[i]))) {
                way.push_back(all[i]);
                since = 0;
            }

        // A straight piece over so many places is long enough, and a way can have thousands.
        constexpr std::size_t kFurthest = 100;
        std::vector<double> costs(way.size(), 0.0);
        std::vector<std::size_t> before(way.size(), 0);
        std::vector<std::pair<double, std::size_t>> offers;
        for (std::size_t to = 1; to < way.size(); ++to) {
            if (!mayGoOn())
                return way;
            offers.clear();
            for (std::size_t from = to > kFurthest ? to - kFurthest : 0; from < to; ++from)
                offers.emplace_back(evenly(costs[from] + costOf(way[from], way[to], home)), from);
            // The cheapest first, and seldom more than a few of them.
            std::ranges::make_heap(offers, std::greater<>());
            for (;; offers.pop_back()) {
                std::ranges::pop_heap(offers, std::greater<>());
                const auto [cost, from] = offers.back();
                if (from + 1 == to || (isClear(way[from], way[to]) && !isAround(way, from, to))) {
                    costs[to] = cost;
                    before[to] = from;
                    break;
                }
            }
        }
        std::vector<Vec2> result{way.back()};
        for (std::size_t i = way.size() - 1; i != 0; i = before[i])
            result.push_back(way[before[i]]);
        std::ranges::reverse(result);
        return result;
    }

    void chooseSides(double home) {
        const auto isEnding = [&](const std::vector<std::pair<Node, Node>>& passed) {
            return std::ranges::any_of(
                passed, [&](const auto& gate) { return isClosed(gate.first, gate.second); });
        };
        auto gates = cheapestWay(home, kClosed);
        m_isThroughClosed = isEnding(gates);
        // A line that ends at a part anyway goes straight there, unless there is much more to cut
        // on another way. Only then, or it would end where there is a long way round.
        if (m_isThroughClosed) {
            const auto open = [&](const std::vector<std::pair<Node, Node>>& passed) {
                return std::ranges::count_if(
                    passed, [&](const auto& gate) { return !isClosed(gate.first, gate.second); });
            };
            auto straight = cheapestWay(home, kClosedAtPlace);
            if (2 * open(straight) >= open(gates))
                gates = std::move(straight);
        }
        m_way = wayThrough(gates, home);
        std::vector<Bounds> boxes(m_way.size() - 1);
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            boxes[i].include(m_way[i]);
            boxes[i].include(m_way[i + 1]);
        }
        m_wayPieces = BoxTree(std::move(boxes));
        m_nearest = 1;
        std::vector<bool> closedRight(std::size_t(nodes()), false);
        std::vector<bool> closedUp(std::size_t(nodes()), false);
        std::vector<bool> isCrossed(m_parts.size(), false);
        for (const auto& [a, b] : gates) {
            (a.row == b.row ? closedRight : closedUp)[at(a)] = true;
            if (const int owner = m_owner[at(a)]; owner != kNone && owner == m_owner[at(b)])
                isCrossed[std::size_t(owner)] = true;
        }
        const std::vector<bool> isLeft = spread(m_first, [&](Node a, Node b) {
            const Node low{std::min(a.column, b.column), std::min(a.row, b.row)};
            return !(a.row == b.row ? closedRight : closedUp)[at(low)];
        });
        std::vector<int> votes(m_parts.size(), 0);
        for (int row = 0; row <= m_rows; ++row)
            for (int column = m_first; column <= m_last; ++column)
                if (const int owner = m_owner[at({column, row})]; owner != kNone)
                    votes[std::size_t(owner)] += isLeft[at({column, row})] ? 1 : -1;
        m_sides.resize(m_parts.size());
        for (std::size_t k = 0; k < m_parts.size(); ++k) {
            const auto body = std::size_t(m_bodies.of(int(k)));
            const Bounds& box = m_parts[body].box;
            // Where many small ones lie together some have no node, and the way can be far away
            // from its place there.
            const bool isOnLeft =
                votes[body] != 0 ? votes[body] > 0 : toTheLeft(midpoint(box.min, box.max)) > 0.0;
            m_sides[k] = isCrossed[body] ? Side::Crossed : isOnLeft ? Side::Left : Side::Right;
        }
    }

    // What is further away than half a share does not matter.
    double most() const { return std::max(0.5 * m_share, 2.0 * m_clearance); }

    // The distance to what is on one side, up to a limit.
    double distanceTo(Side side, Vec2 p) const { return distanceTo(side, p, most()); }
    double distanceTo(Side side, Vec2 p, double least) const {
        m_boxes.nearest(
            p, [&] { return least; },
            [&](std::size_t k) {
                if (m_sides[k] == side)
                    least = m_parts[k].distanceTo(p, least);
            });
        return least;
    }

    struct Verdict {
        bool isLeft = false;
        double margin = 0.0; // so far around everything belongs to the same side
    };

    // How far a place where nothing is near is to the left of the line, which runs along the
    // cheapest way there. That goes back to its place behind a part, but not into the hollow of one
    // that it would only have to come out of again.
    double toTheLeft(Vec2 p) const {
        // The piece nearest to the last place is often the nearest one again.
        double away = distanceToLine(m_way[m_nearest - 1], m_way[m_nearest], p);
        m_wayPieces.nearest(
            p, [&] { return away; },
            [&](std::size_t i) {
                if (const double here = distanceToLine(m_way[i], m_way[i + 1], p);
                    isExactlyLess(here, away)) {
                    away = here;
                    m_nearest = i + 1;
                }
            });
        // Beyond its ends the way goes on straight up and down.
        bool isRight = (p.y < m_way.front().y && m_way.front().x < p.x) !=
                       (p.y >= m_way.back().y && m_way.back().x < p.x);
        m_wayPieces.at({{std::min(p.x, m_area.min.x), p.y}, p}, [&](std::size_t i) {
            const Vec2 a = m_way[i];
            const Vec2 b = m_way[i + 1];
            if ((a.y > p.y) != (b.y > p.y) && a.x + (b.x - a.x) * ((p.y - a.y) / (b.y - a.y)) < p.x)
                isRight = !isRight;
            return true;
        });
        return isRight ? -away : away;
    }

    // How near the middle between two parts is looked for.
    static constexpr double kBorder = 1e-3 * tol::kSamePoint;

    // In a gap the nearer side counts, and always beside a part. Where only one side is near, there
    // is no gap to be in the middle of, and the line stays at its place.
    Verdict judged(Vec2 p) const {
        const double left = distanceTo(Side::Left, p, 2.0 * most());
        const double right = distanceTo(Side::Right, p, 2.0 * most());
        const double near = std::min(left, right);
        const double far = std::max(left, right);
        // The grid does not see what is less than a cell away.
        const double cell = std::max(m_area.width() / m_columns, m_area.height() / m_rows);
        const double beside = std::min(std::max(kBesideOne * m_clearance, cell), most());
        // Where a gap is only just wide enough, half of what makes a place the same is too far off
        // the middle.
        if (near < beside)
            return {!isSame(left, right, kBorder) ? left < right : toTheLeft(p) > 0.0,
                    std::min(beside - near, 0.5 * (far - near))};
        // From one to the other step by step, or the line would jump where a gap ends.
        const double middle = right - left;
        const double stretch = 1.5 * most();
        // In a narrow gap the place of the line does not matter.
        const double narrow = 0.5 * most() - far;
        if (narrow > cell)
            return {middle > 0.0, std::min({near - beside, narrow, 0.5 * std::abs(middle)})};
        // The place counts twice, so that it changes as fast as the middle does. Where a gap is
        // almost too wide to be one, the middle would win a long way off otherwise.
        const double place = 2.0 * toTheLeft(p);
        const double share = std::clamp((2.0 * most() - far) / stretch, 0.0, 1.0);
        const double both = share * middle + (1.0 - share) * place;
        // On a way d the middle and the place change by 2 d at most, and so does any mix of them.
        // The share changes by d in a stretch, which counts for as much as they differ here.
        const double change = 2.0 + std::abs(middle - place) / stretch;
        return {both > 0.0, std::min({near - beside, 0.5 * most(), std::abs(both) / change})};
    }
    bool belongsLeft(Vec2 p) const { return judged(p).isLeft; }

    // Between a place that belongs to the left and one that belongs to the right.
    Vec2 border(Vec2 left, Vec2 right) const {
        for (int i = 0; i < 60 && !isSame(left, right, kBorder); ++i) {
            const Vec2 middle = midpoint(left, right);
            if (middle == left || middle == right)
                break;
            (belongsLeft(middle) ? left : right) = middle;
        }
        return midpoint(left, right);
    }

    std::vector<Vec2> middleLine() {
        std::vector<bool> isLeft(std::size_t(nodes()), false);
        const double step = m_area.width() / m_columns;
        for (int row = 0; row <= m_rows && mayGoOn(); ++row) {
            Verdict last;
            int known = m_first; // the last verdict holds up to here
            for (int column = m_first; column <= m_last; ++column) {
                const Node n{column, row};
                const int inside = m_inside[at(n)];
                if (column == m_first || column == m_last) {
                    isLeft[at(n)] = column == m_first;
                } else if (inside != kNone && m_sides[std::size_t(inside)] != Side::Crossed) {
                    isLeft[at(n)] = m_sides[std::size_t(inside)] == Side::Left;
                } else {
                    if (column >= known) {
                        last = judged(place(n));
                        known = column + 1 + int(0.99 * last.margin / step);
                    }
                    isLeft[at(n)] = last.isLeft;
                }
            }
        }
        if (m_isStopped)
            return {};
        // Without the islands of one side in the other there is one border, from below to above.
        const std::vector<bool> fromLeft =
            spread(m_first, [&](Node, Node to) { return isLeft[at(to)]; });
        const std::vector<bool> fromRight =
            spread(m_last, [&](Node, Node to) { return !fromLeft[at(to)]; });

        Node left{m_last - 1, 0};
        while (fromRight[at(left)])
            --left.column;
        Node right = left + Node{1, 0};
        std::vector<Vec2> line;
        for (int i = 0; i < 4 * nodes() && mayGoOn(); ++i) {
            line.push_back(border(place(left), place(right)));
            const Node across = right - left;
            const Node ahead{-across.row, across.column};
            const Node nextLeft = left + ahead;
            const Node nextRight = right + ahead;
            if (nextLeft.row > m_rows || nextRight.row > m_rows)
                break;
            if (fromRight[at(nextLeft)]) {
                right = nextLeft;
            } else if (!fromRight[at(nextRight)]) {
                left = nextRight;
            } else {
                left = nextLeft;
                right = nextRight;
            }
        }
        return line;
    }

    // Where the way is too near to a part, in order and without overlaps. With `isAny` only one.
    std::vector<Span> blocked(Vec2 a, Vec2 b, double reach, bool isAny = false) const {
        std::vector<Span> spans;
        Bounds way;
        way.include(a);
        way.include(b);
        if (a == b)
            return spans;
        way = grown(way, reach);
        // With a large clearance everything is near, and often the first piece says it all.
        bool isAll = false;
        m_boxes.at(way, [&](std::size_t k) {
            m_parts[k].edges.at(way, [&](std::size_t i) {
                addTooNear(a, b, m_parts[k].pieces[i], reach, [&](Span span) {
                    spans.push_back(span);
                    isAll = isAll || isAny || (span.from <= 0.0 && span.to >= 1.0);
                });
                return !isAll;
            });
            return !isAll;
        });
        return merged(std::move(spans));
    }

    bool isInPart(Vec2 p) const {
        bool isInside = false;
        m_boxes.at({p, p}, [&](std::size_t k) {
            isInside = m_parts[k].contains(p);
            return !isInside;
        });
        return isInside;
    }

    // The share of the way that lies in the rectangle to keep.
    std::optional<Span> inKept(Vec2 a, Vec2 b) const {
        return m_kept ? inside(*m_kept, a, b) : std::nullopt;
    }

    // Between two places of the middle line it can bend, and be nearer to a part on the straight
    // way than on its own. Adds places until that no longer matters.
    void addBetween(Vec2 a, Vec2 b, std::vector<Vec2>& to) {
        const double size = distance(a, b);
        if (isSomething(size, tol::kCurve) && mayGoOn()) {
            const std::vector<Span> spans = blocked(a, b, m_cutReach);
            if (!spans.empty() && spans.front().from > 0.0 && spans.back().to < 1.0) {
                const Vec2 middle = midpoint(a, b);
                const Vec2 aside = perpendicular(b - a) * 0.5;
                if (belongsLeft(middle + aside) && !belongsLeft(middle - aside)) {
                    const Vec2 between = border(middle + aside, middle - aside);
                    addBetween(a, between, to);
                    addBetween(between, b, to);
                    return;
                }
            }
        }
        to.push_back(b);
    }

    // A place where a straight piece may begin or end.
    struct Stop {
        Vec2 at;
        bool isOnLine = true; // and not only near it
        double room = 0.0;    // on the line: to the nearer side
        double leeway = 0.0;  // and how far a straight piece may be off
        double off = 0.0;     // near it: how far off the middle, as a share of what is allowed
    };

    Stop onLine(Vec2 p) const {
        const double left = distanceTo(Side::Left, p);
        const double right = distanceTo(Side::Right, p);
        const double room = std::max(std::min(left, right), tol::kSamePoint);
        const bool isGap = isExactlyLess(std::max(left, right), most());
        return {p, true, room, room * (isGap ? kOffMiddle : kOffPlace), 0.0};
    }

    // The places that the line needs, without those that lie straight between others, and some
    // more: where a straight stretch would get to if it went on. Beside a corner that is only just
    // far enough away nothing but the stretch itself leads past it.
    std::vector<Stop> stopsOf(const std::vector<Vec2>& line) {
        std::vector<Stop> all;
        for (const Vec2 p : line) {
            if (!mayGoOn())
                return {};
            all.push_back(onLine(p));
        }
        std::vector<std::size_t> kept{0};
        for (std::size_t i = 0; i + 1 < line.size(); i = kept.back()) {
            const auto isStraight = [&](std::size_t to) {
                for (std::size_t k = i + 1; k < to; ++k)
                    if (distanceToLine(line[i], line[to], line[k]) > kHardlyOff * all[k].room)
                        return false;
                return isClear(line[i], line[to]);
            };
            std::size_t next = i + 1;
            while (next + 1 < line.size() && isStraight(next + 1))
                ++next;
            if (!mayGoOn())
                return {};
            kept.push_back(next);
        }

        std::vector<double> along{0.0}; // from the beginning
        for (std::size_t i = 1; i < kept.size(); ++i)
            along.push_back(along.back() + distance(line[kept[i - 1]], line[kept[i]]));
        std::vector<std::pair<double, Stop>> stops;
        for (std::size_t i = 0; i < kept.size(); ++i) {
            stops.emplace_back(along[i], all[kept[i]]);
        }
        // How far a place beside piece `i` is off the middle. No place is allowed that is further
        // from the line than this many pieces of it.
        const auto offMiddle = [&](Vec2 p, std::size_t i) {
            constexpr std::size_t kBeside = 40;
            double least = kOffPlace * most();
            std::optional<Vec2> nearest;
            for (std::size_t k = i > kBeside ? i - kBeside : 1;
                 k < std::min(kept.size(), i + kBeside); ++k) {
                const Vec2 q = nearestOn(line[kept[k - 1]], line[kept[k]], p);
                if (const double d = distance(p, q); isExactlyLess(d, least)) {
                    least = d;
                    nearest = q;
                }
            }
            return nearest ? least / onLine(*nearest).leeway : kInfinity;
        };
        const Bounds space = shareOfLine();
        for (std::size_t i = 1; i < kept.size(); ++i) {
            const Vec2 a = line[kept[i - 1]];
            const Vec2 b = line[kept[i]];
            const double size = distance(a, b);
            if (!mayGoOn())
                return {};
            if (isLess(size, m_clearance) || isLess(size, tol::kShortestChop))
                continue;
            for (const double share : {0.25, 0.5, 1.0, 2.0, 4.0}) {
                const auto add = [&](Vec2 from, Vec2 by, double where, double room) {
                    const Vec2 p = from + by * (share * room / size);
                    if (where <= 0.0 || where >= along.back() || p.x < space.min.x ||
                        p.x > space.max.x || p.y < space.min.y || p.y > space.max.y)
                        return;
                    if (const double off = offMiddle(p, i); isExactlyAtMost(off, 1.0))
                        stops.emplace_back(where, Stop{p, false, 0.0, 0.0, off});
                };
                const double before = stops[i - 1].second.room;
                const double behind = stops[i].second.room;
                add(a, a - b, along[i - 1] - share * before, before);
                add(b, b - a, along[i] + share * behind, behind);
            }
        }
        std::ranges::stable_sort(stops, {}, &std::pair<double, Stop>::first);
        std::vector<Stop> result;
        for (const auto& [where, stop] : stops)
            result.push_back(stop);
        return result;
    }

    // The part of the area that the line at work stays in.
    Bounds shareOfLine() const { return {place({m_first, 0}), place({m_last, m_rows})}; }

    bool isClear(Vec2 a, Vec2 b) const {
        // A piece that was cut off at the edge of what is kept ends there but for rounding.
        return blocked(a, b, m_reach, true).empty() &&
               !(m_kept && inside(grown(*m_kept, -tol::kSamePoint), a, b));
    }

    // The fewest straight pieces that keep their distance, weighed against how far they leave the
    // middle. An end at the edge of the area may move along it, so that the line goes straight on.
    std::vector<Vec2> straightened(const std::vector<Vec2>& line) {
        const std::vector<Stop> stops = stopsOf(line);
        if (m_isStopped)
            return {};
        const std::size_t count = stops.size();
        const std::size_t last = count - 1;
        const auto isAtEdge = [&](Vec2 p) {
            return isSame(p.y, m_area.min.y) || isSame(p.y, m_area.max.y);
        };
        const bool canStartMove = isAtEdge(line.front());
        const bool canEndMove = isAtEdge(line.back());
        // How far off the middle it is, as a share of what is allowed; more than 1 if too far.
        const auto offAt = [&](Vec2 a, Vec2 b, std::size_t k) {
            return stops[k].isOnLine ? distanceToLine(a, b, stops[k].at) / stops[k].leeway : 0.0;
        };
        // `worst` becomes the place that is furthest off.
        const auto offMiddle = [&](Vec2 a, Vec2 b, std::size_t from, std::size_t to,
                                   std::size_t& worst) {
            double off = std::max(stops[from].off, stops[to].off);
            for (std::size_t k = from; k <= to && off <= 1.0; ++k)
                if (const double here = offAt(a, b, k); isExactlyLess(off, here)) {
                    off = here;
                    worst = k;
                }
            return off;
        };

        struct Best {
            double cost = kInfinity;
            std::size_t before = 0; // which of the places that are looked at
            Vec2 from; // where the piece to here begins and ends, as an end may have moved
            Vec2 to;
        };
        // The best way through some of the stops, with pieces that pass at most `reach` of them.
        // From each to the next one there is a piece that is always possible.
        const auto bestThrough = [&](const std::vector<std::size_t>& among, std::size_t reach,
                                     const auto& surePiece) {
            std::vector<Best> best(among.size());
            best[0].cost = 0.0;
            for (std::size_t i = 0; i + 1 < among.size() && mayGoOn(); ++i) {
                if (isExactly(best[i].cost, kInfinity))
                    continue;
                // Along a round gap that is hardly wide enough there are thousands of places, and
                // nothing but the next ones can be reached from any of them.
                int misses = 0;
                int hidden = 0;
                std::size_t worst = among[i]; // the place furthest off a piece from here
                Wedge wedge(stops[among[i]].at);
                std::size_t inWedge = among[i];
                const std::size_t end = std::min(among.size(), i + 1 + reach);
                for (std::size_t to = i + 1; to < end && misses < 40 && hidden < 100; ++to) {
                    bool isPossible = false;
                    bool isHidden = false;
                    while (inWedge < among[to])
                        if (const Stop& stop = stops[++inWedge]; stop.isOnLine)
                            wedge.narrow(stop.at, stop.leeway);
                    const auto offer = [&](Vec2 a, Vec2 b) {
                        // Measuring takes the longest, and here it could change nothing.
                        if (best[i].cost + 1.0 >= best[to].cost) {
                            isPossible = true;
                            return;
                        }
                        if (a == stops[among[i]].at && !wedge.holds(b))
                            return;
                        // Mostly the place that was too far off is so again.
                        const double least = offAt(a, b, worst);
                        if (isExactlyLess(1.0, least))
                            return;
                        if (best[i].cost + 1.0 + least >= best[to].cost) {
                            isPossible = true;
                            return;
                        }
                        const double off = offMiddle(a, b, among[i], among[to], worst);
                        isPossible = isPossible || isExactlyAtMost(off, 1.0);
                        const double all = best[i].cost + 1.0 + off;
                        if (isExactlyLess(1.0, off) || a == b || all >= best[to].cost)
                            return;
                        isHidden = !isClear(a, b);
                        if (!isHidden)
                            best[to] = {all, i, a, b};
                    };
                    const Vec2 a = stops[among[i]].at;
                    const Vec2 b = stops[among[to]].at;
                    if (const std::optional<Best> sure = surePiece(i, to);
                        sure && best[i].cost + sure->cost < best[to].cost)
                        best[to] = {best[i].cost + sure->cost, i, sure->from, sure->to};
                    offer(a, b);
                    if (among[i] == 0 && canStartMove)
                        offer({b.x, a.y}, b);
                    if (among[to] == last && canEndMove)
                        offer(a, {a.x, b.y});
                    misses = isPossible ? 0 : misses + 1;
                    hidden = isHidden ? hidden + 1 : 0;
                }
            }
            return best;
        };

        // A line along thousands of parts is first straightened over some of its length at a time,
        // and then only the corners that are left are looked at. It would take minutes otherwise.
        constexpr std::size_t kMany = 2000;
        constexpr std::size_t kFar = 300;
        std::vector<std::size_t> among(count);
        std::iota(among.begin(), among.end(), std::size_t(0));
        std::vector<std::size_t> nextOnLine(count, count);
        for (std::size_t i = last; i-- > 0;)
            nextOnLine[i] = stops[i + 1].isOnLine ? i + 1 : nextOnLine[i + 1];
        // It has to be reached from the last one on the line, however many lie between.
        std::size_t reach = count > kMany ? kFar : count;
        for (std::size_t i = 0; i < last; ++i)
            reach = std::max(reach, nextOnLine[i] - i);
        std::vector<Best> best =
            bestThrough(among, reach, [&](std::size_t i, std::size_t to) -> std::optional<Best> {
                if (!stops[i].isOnLine || nextOnLine[i] != to)
                    return {};
                return Best{1.0, i, stops[i].at, stops[to].at};
            });
        if (m_isStopped)
            return {};
        if (count > reach) {
            std::vector<std::size_t> corners{last};
            for (std::size_t i = last; i != 0; i = best[i].before)
                corners.push_back(best[i].before);
            std::ranges::reverse(corners);
            std::vector<Best> pieces(corners.size());
            for (std::size_t i = 1; i < corners.size(); ++i) {
                pieces[i] = best[corners[i]];
                pieces[i].cost -= best[corners[i - 1]].cost;
            }
            best = bestThrough(corners, corners.size(),
                               [&](std::size_t i, std::size_t to) -> std::optional<Best> {
                                   if (to != i + 1)
                                       return {};
                                   return pieces[to];
                               });
            if (m_isStopped)
                return {};
        }
        std::vector<Vec2> result{best.back().to};
        for (std::size_t i = best.size() - 1; i != 0; i = best[i].before)
            result.push_back(best[i].from);
        std::ranges::reverse(result);
        return result;
    }

    // Whether the line at work, which is interrupted, may have a way after all. Parts that are
    // smaller than a cell can hide it. An interruption that was taken instead of a longer way is
    // none of these, nor one by parts that reach from one side of the share to the other.
    bool isMissed() {
        std::map<int, Bounds> boxes;
        for (std::size_t k = 0; k < m_parts.size(); ++k) {
            Bounds& box = boxes[m_clusters.of(m_bodies.of(int(k)))];
            box.include(m_parts[k].box.min);
            box.include(m_parts[k].box.max);
        }
        const bool isWalled = std::ranges::any_of(boxes, [&](const auto& cluster) {
            const Bounds& box = cluster.second;
            return box.min.x - m_reach < columnAt(m_first) &&
                   box.max.x + m_reach > columnAt(m_last);
        });
        return !isWalled && (!m_isThroughClosed || !hasOpenWay());
    }

    // Whether some way leads from below to above in the share through open gates alone.
    bool hasOpenWay() {
        const int width = m_last - m_first;
        std::vector<bool> isReached(std::size_t(width) * std::size_t(m_rows), false);
        std::vector<Node> open;
        const auto add = [&](Node cell) {
            const std::size_t i =
                std::size_t(cell.row) * std::size_t(width) + std::size_t(cell.column - m_first);
            if (!isReached[i]) {
                isReached[i] = true;
                open.push_back(cell);
            }
        };
        const auto isOpen = [&](Node cell, Node step) {
            const auto [a, b] = gate(cell, step);
            return !isClosed(a, b);
        };
        for (int column = m_first; column < m_last; ++column)
            if (isOpen({column, -1}, {0, 1}))
                add({column, 0});
        while (!open.empty()) {
            const Node cell = open.back();
            open.pop_back();
            if (cell.row == m_rows - 1 && isOpen(cell, {0, 1}))
                return true;
            for (const Node by : {Node{1, 0}, Node{-1, 0}, Node{0, 1}, Node{0, -1}}) {
                const Node next = cell + by;
                if (next.column >= m_first && next.column < m_last && next.row >= 0 &&
                    next.row < m_rows && isOpen(cell, by))
                    add(next);
            }
        }
        return false;
    }

    // The columns of nodes at both ends of the share of a line.
    std::pair<int, int> columnsOf(int number) const {
        // One number for the end of a share and the beginning of the next one, also if one of the
        // two lines was looked for with finer cells.
        const auto edge = [&](int lines) {
            const int usual = m_columns / m_finer;
            return int(std::lround((lines + 0.5) / (m_count + 1) * usual)) * m_finer;
        };
        return {number == 0 ? 0 : edge(number),
                number == m_count - 1 ? m_columns : edge(number + 1)};
    }

    ChopLine line(int number) {
        const double home = m_area.min.x + m_share * (number + 1);
        std::tie(m_first, m_last) = columnsOf(number);
        chooseSides(home);

        const std::vector<Vec2> rough = m_isStopped ? std::vector<Vec2>{} : middleLine();
        if (m_isStopped)
            return {};
        std::vector<Vec2> middle{rough.front()};
        for (std::size_t i = 1; i < rough.size(); ++i)
            addBetween(rough[i - 1], rough[i], middle);
        if (m_isStopped)
            return {};

        ChopLine result;
        result.isUpright = true;
        std::vector<Vec2> piece;
        const auto finish = [&] {
            double size = 0.0;
            for (std::size_t i = 1; i < piece.size(); ++i)
                size += distance(piece[i - 1], piece[i]);
            if (isAtLeast(size, tol::kShortestChop))
                result.pieces.push_back(straightened(piece));
            piece.clear();
        };
        // An outline is only crossed where the way is too near to it, so what is in a part and
        // what is not needs a look only at the start and behind such places.
        bool isInside = isInPart(middle.front());
        for (std::size_t i = 1; i < middle.size() && mayGoOn(); ++i) {
            const Vec2 a = middle[i - 1];
            const Vec2 b = middle[i];
            if (a == b)
                continue;
            const auto kept = inKept(a, b);
            const auto add = [&](double from, double to) {
                if (from >= to || isInside)
                    return;
                const Vec2 start = isExactly(from, 0.0) ? a : a + (b - a) * from;
                const Vec2 end = isExactly(to, 1.0) ? b : a + (b - a) * to;
                if (piece.empty() || !isExactly(from, 0.0)) {
                    finish();
                    piece.push_back(start);
                }
                piece.push_back(end);
                if (!isExactly(to, 1.0))
                    finish();
            };
            const auto addOutsideKept = [&](double from, double to) {
                if (!kept || kept->from >= to || kept->to <= from) {
                    add(from, to);
                    return;
                }
                add(from, std::max(from, kept->from));
                finish();
                add(std::min(to, kept->to), to);
            };
            double from = 0.0;
            for (const Span& span : blocked(a, b, m_cutReach)) {
                addOutsideKept(from, span.from);
                finish();
                result.isInterrupted = true;
                from = span.to;
                if (from < 1.0)
                    isInside = isInPart(a + (b - a) * from);
                else if (i + 1 < middle.size())
                    isInside = isInPart(b);
            }
            addOutsideKept(from, 1.0);
            result.isInterrupted = result.isInterrupted || isInside;
        }
        finish();
        return result;
    }

    const std::function<bool(double)>& m_goesOn;
    double m_done = 0.0;
    bool m_isStopped = false;
    const std::vector<Part>& m_parts;
    BoxTree m_boxes;
    Bounds m_area;
    std::optional<Bounds> m_kept;
    int m_count;
    int m_finer;
    double m_clearance;
    double m_reach;    // the clearance, less what rounding may take
    double m_cutReach; // where a line is cut off: a little more, so that its end is far enough
    double m_share;
    int m_columns = 0; // of cells; there is one node more
    int m_rows = 0;
    std::vector<int> m_inside; // the part around each node
    std::vector<int> m_owner;  // the body that each node belongs to
    Sets m_bodies;
    Sets m_clusters;

    // For the line at work: the columns of nodes at both ends of its share, and where the parts
    // are.
    int m_first = 0;
    int m_last = 0;
    std::vector<Side> m_sides;
    std::vector<Vec2> m_way;           // the cheapest one, from below to above
    BoxTree m_wayPieces{{}};
    mutable std::size_t m_nearest = 1; // the piece of it that ended the last search
    bool m_isThroughClosed = false; // whether the way through the cells is an interrupted one
};

// Usually the first look finds every way that there is, and it is quick. Finer cells take several
// times as long, so they are only for the lines that need them.
std::vector<ChopLine> uprightLines(const std::vector<Part>& parts, const Bounds& area,
                                   const std::optional<Bounds>& kept, int count, double clearance,
                                   const std::function<bool(double)>& goesOn) {
    // How far everything is before the first look and after each one.
    static constexpr std::array kDone{0.0, 0.25, 0.3, 0.45, 1.0};
    std::vector<ChopLine> lines;
    std::vector<int> numbers(std::size_t(std::max(count, 0)));
    std::iota(numbers.begin(), numbers.end(), 0);
    for (std::size_t i = 0; i + 1 < kDone.size() && !numbers.empty(); ++i) {
        const std::function<bool(double)> further = [&](double part) {
            return goesOn(kDone[i] + (kDone[i + 1] - kDone[i]) * part);
        };
        Chopper chopper(parts, area, kept, count, clearance, 1 << i, further);
        numbers = chopper.look(numbers, lines);
    }
    return lines;
}

} // namespace

std::vector<ChopLine> chopLines(const std::vector<Contour>& drawn, const Bounds& area,
                                const std::optional<Bounds>& kept, const Chops& chops,
                                const std::function<bool(double)>& goesOn) {
    std::vector<ChopLine> result;
    if (isAtMost(area.width(), tol::kShortestChop) || isAtMost(area.height(), tol::kShortestChop))
        return result;
    // What lies further out keeps no line away, and two arms that hang together only there can have
    // the end of a line between them.
    bool isStopped = false;
    const auto begin = [&] {
        isStopped = isStopped || !goesOn(0.0);
        return !isStopped;
    };
    const std::vector<Part> parts = clipped(outermost(drawn, grown(area, chops.clearance), begin),
                                            grown(area, reachOf(chops.clearance)));
    // A line of one direction is as much work as one of the other.
    const double upright = double(chops.upright) / std::max(1, chops.upright + chops.level);
    begin();
    const std::function<bool(double)> first = [&](double part) {
        isStopped = isStopped || !goesOn(upright * part);
        return !isStopped;
    };
    const std::function<bool(double)> second = [&](double part) {
        isStopped = isStopped || !goesOn(upright + (1.0 - upright) * part);
        return !isStopped;
    };
    if (chops.upright > 0 && !isStopped)
        result = uprightLines(parts, area, kept, chops.upright, chops.clearance, first);
    if (chops.level > 0 && !isStopped) {
        std::vector<Part> turned;
        for (const Part& part : parts) {
            if (!second(0.0))
                return {};
            std::vector<Piece> pieces;
            for (const Piece& piece : part.pieces)
                pieces.push_back(swapped(piece));
            turned.emplace_back(std::move(pieces));
        }
        std::optional<Bounds> turnedKept;
        if (kept)
            turnedKept = swapped(*kept);
        for (ChopLine& line : uprightLines(turned, swapped(area), turnedKept, chops.level,
                                           chops.clearance, second)) {
            line.isUpright = false;
            for (std::vector<Vec2>& piece : line.pieces)
                for (Vec2& p : piece)
                    p = swapped(p);
            result.push_back(std::move(line));
        }
    }
    if (isStopped)
        result.clear();
    return result;
}

std::size_t openOnesNear(const std::vector<ChopLine>& lines, const std::vector<Contour>& drawn,
                         double clearance) {
    std::vector<std::pair<Vec2, Vec2>> ways;
    std::vector<Bounds> boxes;
    for (const ChopLine& line : lines)
        for (const std::vector<Vec2>& piece : line.pieces)
            for (std::size_t i = 0; i + 1 < piece.size(); ++i) {
                ways.emplace_back(piece[i], piece[i + 1]);
                boxes.emplace_back();
                boxes.back().include(piece[i]);
                boxes.back().include(piece[i + 1]);
            }
    const BoxTree tree(std::move(boxes));
    const double reach = std::max(downTo(clearance), tol::kSamePoint);
    return std::size_t(std::ranges::count_if(drawn, [&](const Contour& contour) {
        if (contour.closed())
            return false;
        bool isNear = false;
        for (const Piece& piece : piecesOf(contour, tol::kChopRise)) {
            tree.at(grown(piece.box(), reach), [&](std::size_t k) {
                addTooNear(ways[k].first, ways[k].second, piece, reach,
                           [&](Span) { isNear = true; });
                return !isNear;
            });
            if (isNear)
                break;
        }
        return isNear;
    }));
}

std::optional<Waste> wasteBeside(const std::vector<Vec2>& line, const Bounds& sheet,
                                 const std::vector<Contour>& drawn) {
    const auto same = [](double a, double b) { return isSame(a, b); };
    const auto isEdgeX = [&](double x) { return same(x, sheet.min.x) || same(x, sheet.max.x); };
    const auto isEdgeY = [&](double y) { return same(y, sheet.min.y) || same(y, sheet.max.y); };
    Bounds box;
    for (const Vec2 p : line)
        box.include(p);
    if (line.size() == 3) {
        const bool isLevelFirst = same(line[0].y, line[1].y);
        const Vec2 level = isLevelFirst ? line[0] : line[2];
        const Vec2 upright = isLevelFirst ? line[2] : line[0];
        if (!isEdgeX(level.x) || !isEdgeY(upright.y) || !isFreeOf(drawn, box))
            return std::nullopt;
        return Waste{sheet, box};
    }
    if (line.size() != 2)
        return std::nullopt;
    Bounds one = sheet;
    Bounds two = sheet;
    if (same(box.min.y, sheet.min.y) && same(box.max.y, sheet.max.y) && isNothing(box.width()))
        one.max.x = two.min.x = box.min.x;
    else if (same(box.min.x, sheet.min.x) && same(box.max.x, sheet.max.x) &&
             isNothing(box.height()))
        one.max.y = two.min.y = box.min.y;
    else
        return std::nullopt;
    const bool isOneFree = isFreeOf(drawn, one);
    if (isOneFree == isFreeOf(drawn, two))
        return std::nullopt;
    return Waste{isOneFree ? two : one, std::nullopt};
}

} // namespace hobel::geom
