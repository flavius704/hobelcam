// SPDX-License-Identifier: EUPL-1.2
#include "geom/nodes.h"

#include "geom/compare.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <iterator>
#include <limits>
#include <numbers>
#include <span>
#include <utility>

namespace hobel::geom {

namespace {

using Kind = Segment::Kind;
using Segments = std::vector<Segment>;

// Of a line, where its handles are when it becomes a cubic, as the parameter then stays
// proportional to the length.
constexpr double kThird = 1.0 / 3.0;

bool samePlace(Vec2 p, Vec2 q) {
    return isSame(p, q);
}

bool isPoint(const Segment& s, double within = tol::kSamePoint) {
    const auto isNear = [&](Vec2 p) { return isSame(s.start(), p, within); };
    return isNear(s.end()) &&
           (s.kind() != Kind::Cubic || (isNear(s.control1()) && isNear(s.control2())));
}

// The segment on that side of a node, which the end of an open contour does not have.
std::optional<std::size_t> beside(const Contour& contour, std::size_t node, NodeSide side) {
    const std::size_t n = contour.segments().size();
    if (side == NodeSide::Out)
        return node < n ? std::optional(node) : std::nullopt;
    if (node > 0)
        return node - 1;
    return contour.closed() ? std::optional(n - 1) : std::nullopt;
}

// The handle that a cubic has at a node, which is on `side` of that node.
Vec2 handleOf(const Segment& cubic, NodeSide side) {
    return side == NodeSide::In ? cubic.control2() : cubic.control1();
}

Segment withHandle(const Segment& cubic, NodeSide side, Vec2 to) {
    return side == NodeSide::In ? Segment::cubic(cubic.start(), cubic.control1(), to, cubic.end())
                                : Segment::cubic(cubic.start(), to, cubic.control2(), cubic.end());
}

// How long the handle is, or should become if there is none yet.
double reachOf(const Segment& segment, NodeSide side) {
    if (segment.kind() == Kind::Cubic) {
        const Vec2 at = side == NodeSide::In ? segment.end() : segment.start();
        if (const Vec2 handle = handleOf(segment, side); !samePlace(handle, at))
            return distance(handle, at);
    }
    return kThird * segment.length();
}

Vec2 unit(Vec2 a) {
    return a / length(a);
}

// The direction between that of arriving at a node and that of leaving it. `onward` decides where
// the path turns straight back.
Vec2 between(Vec2 arriving, Vec2 leaving, Vec2 onward) {
    if (const Vec2 sum = arriving + leaving; isSomething(length(sum), tol::kSmooth))
        return unit(sum);
    const Vec2 across = perpendicular(arriving);
    return dot(across, onward) < 0.0 ? -across : across;
}

Node nodeAt(const Contour& contour, std::size_t i) {
    const Segments& segments = contour.segments();
    const auto before = beside(contour, i, NodeSide::In);
    const auto after = beside(contour, i, NodeSide::Out);
    Node node{after ? segments[*after].start() : segments[*before].end()};
    if (before && segments[*before].kind() == Kind::Cubic)
        node.in = segments[*before].control2();
    if (after && segments[*after].kind() == Kind::Cubic)
        node.out = segments[*after].control1();
    if (!before || !after) {
        node.type = NodeType::End;
        return node;
    }
    const Vec2 arriving = segments[*before].endDirection();
    const Vec2 leaving = segments[*after].startDirection();
    // A segment without length has no direction to go on in.
    if (arriving == Vec2{} || leaving == Vec2{} ||
        isSomething(std::abs(std::atan2(cross(arriving, leaving), dot(arriving, leaving))),
                    tol::kSmooth))
        return node;
    node.type = NodeType::Smooth;
    if (node.in && node.out) {
        const double in = distance(*node.in, node.at);
        const double out = distance(*node.out, node.at);
        if (isSomething(std::min(in, out)) &&
            isNothing(std::abs(in - out), tol::kSmooth * std::max(in, out)))
            node.type = NodeType::Symmetric;
    }
    return node;
}

// The contour without the segments that `gone` marks, which have their ends at one place. The
// neighbours of one then share a point exactly.
std::optional<Contour> without(const Segments& segments, const Chosen& gone, bool closed) {
    Segments kept;
    kept.reserve(segments.size());
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (gone[i])
            continue;
        const Segment& s = segments[i];
        const bool isApart = !kept.empty() && !isExactly(kept.back().end(), s.start());
        kept.push_back(isApart ? s.withEnds(kept.back().end(), s.end()) : s);
    }
    if (kept.empty())
        return std::nullopt;
    if (closed && !isExactly(kept.back().end(), kept.front().start()))
        kept.back() = kept.back().withEnds(kept.back().start(), kept.front().start());
    if (closed && kept.size() == 1 && kept.front().kind() != Kind::Cubic)
        return std::nullopt;
    if (closed && kept.size() == 2 && kept[0].kind() == Kind::Line && kept[1].kind() == Kind::Line)
        return Contour::fromSegments({kept[0]}, false);
    return Contour::fromSegments(std::move(kept), closed);
}

// ---- One segment in place of several

struct Sample {
    Vec2 point;
    double t = 0.0; // where the cubic should be near it
};

// Points of the run, ends excluded, each with the share of `widths` that lies before it.
std::vector<Sample> samplesOf(std::span<const Segment> run, const std::vector<double>& widths) {
    constexpr std::size_t kMost = 64; // more only if the run has more segments
    const std::size_t each = std::max<std::size_t>(kMost / run.size(), 1);
    double total = 0.0;
    for (const double width : widths)
        total += width;
    std::vector<Sample> samples;
    samples.reserve(each * run.size());
    double done = 0.0;
    for (std::size_t i = 0; i < run.size(); ++i) {
        for (std::size_t k = 1; k <= each; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(each);
            samples.push_back({run[i].pointAt(t), (done + t * widths[i]) / total});
        }
        done += widths[i];
    }
    samples.pop_back();
    return samples;
}

// The cubic with these ends and directions whose handles bring it nearest to the samples, by the
// sum of the squares.
std::optional<Segment> leastSquares(const std::vector<Sample>& samples, Vec2 start, Vec2 leaving,
                                    Vec2 arriving, Vec2 end, double longest) {
    double aa = 0.0;
    double ab = 0.0;
    double bb = 0.0;
    double ar = 0.0;
    double br = 0.0;
    for (const auto& [point, t] : samples) {
        const double u = 1.0 - t;
        const double b1 = 3.0 * u * u * t;
        const double b2 = 3.0 * u * t * t;
        const Vec2 a = leaving * b1;
        const Vec2 b = -arriving * b2;
        const Vec2 rest = point - start * (u * u * u + b1) - end * (t * t * t + b2);
        aa += dot(a, a);
        ab += dot(a, b);
        bb += dot(b, b);
        ar += dot(a, rest);
        br += dot(b, rest);
    }
    const double determinant = aa * bb - ab * ab;
    // Directions along one line give any number of solutions, or none.
    if (!isSomething(determinant, tol::kSmooth * tol::kSmooth * aa * bb))
        return std::nullopt;
    const double first = (ar * bb - br * ab) / determinant;
    const double second = (br * aa - ar * ab) / determinant;
    const auto isUsable = [&](double reach) { return isAtLeast(reach, 0.0) && reach < longest; };
    if (!isUsable(first) || !isUsable(second))
        return std::nullopt;
    // The run may come from a cubic with a handle at its node, which is right only if the other one
    // gives the direction.
    const auto handle = [](double reach) { return isSomething(reach) ? reach : 0.0; };
    const Segment cubic = Segment::cubic(start, start + leaving * handle(first),
                                         end - arriving * handle(second), end);
    const auto isAlong = [](Vec2 a, Vec2 b) {
        return dot(a, b) > 0.0 && isNothing(std::abs(cross(a, b)), tol::kSmooth);
    };
    if (!isAlong(cubic.startDirection(), leaving) || !isAlong(cubic.endDirection(), arriving))
        return std::nullopt;
    return cubic;
}

// How the parameter of one cubic runs through the run, if the run came from cutting it: then
// the speed is the same on both sides of each cut. Empty if it stands still somewhere.
std::vector<double> widthsBySpeed(std::span<const Segment> run) {
    std::vector<double> widths{1.0};
    for (std::size_t i = 1; i < run.size(); ++i) {
        const double before = length(run[i - 1].derivativeAt(1.0));
        const double after = length(run[i].derivativeAt(0.0));
        const double width = widths.back() * after / before;
        if (!std::isfinite(width) || !(width > 0.0))
            return {};
        widths.push_back(width);
    }
    return widths;
}

Segment fitted(std::span<const Segment> run) {
    const Vec2 start = run.front().start();
    const Vec2 end = run.back().end();
    const Vec2 leaving = run.front().startDirection();
    const Vec2 arriving = run.back().endDirection();
    std::vector<double> byLength;
    double total = 0.0;
    for (const Segment& segment : run) {
        byLength.push_back(segment.length());
        total += byLength.back();
    }
    const Segment plain = Segment::cubic(start, start + leaving * (kThird * total),
                                         end - arriving * (kThird * total), end);
    Segment best = plain;
    double least = std::numeric_limits<double>::infinity();
    // No handle of a cubic is so long, compared with the cubic.
    constexpr double kLongest = 3.0;
    constexpr int kRounds = 12;
    for (const std::vector<double>& widths : {widthsBySpeed(run), byLength}) {
        if (widths.empty() || isNothing(least))
            continue;
        std::vector<Sample> samples = samplesOf(run, widths);
        for (int round = 0; round < kRounds; ++round) {
            const Segment cubic =
                leastSquares(samples, start, leaving, arriving, end, kLongest * total)
                    .value_or(plain);
            double worst = 0.0;
            for (Sample& sample : samples) {
                const Vec2 off = sample.point - cubic.pointAt(sample.t);
                worst = std::max(worst, length(off));
                const Vec2 along = cubic.derivativeAt(sample.t);
                if (const double squared = dot(along, along); squared > 0.0)
                    sample.t = std::clamp(sample.t + dot(off, along) / squared, 0.0, 1.0);
            }
            if (isExactlyLess(worst, least)) {
                least = worst;
                best = cubic;
            }
            if (isNothing(least))
                break;
        }
    }
    return best;
}

// The arc that the whole run is, if it is one and not a full circle.
std::optional<Segment> oneArc(std::span<const Segment> run) {
    double sweep = 0.0;
    for (const Segment& segment : run) {
        if (segment.kind() != Kind::Arc)
            return std::nullopt;
        sweep += segment.sweep();
    }
    const Vec2 start = run.front().start();
    const Vec2 end = run.back().end();
    if (isAtLeast(std::abs(sweep), 2.0 * std::numbers::pi, tol::kFullTurn) || samePlace(start, end))
        return std::nullopt;
    const Segment arc = Segment::arc(start, end, std::tan(0.25 * sweep));
    // Three points of each one tell whether it is on the same circle, and that none turns back.
    for (const Segment& segment : run)
        for (const Vec2 p : {segment.pointAt(0.5), segment.end()})
            if (!isSame(p, arc.pointAt(nearestParameter(arc, p)), tol::kCurve))
                return std::nullopt;
    return arc;
}

Segment inPlaceOf(std::span<const Segment> run) {
    if (run.size() == 1)
        return run.front();
    if (std::ranges::all_of(run, [](const Segment& s) { return s.kind() == Kind::Line; }))
        return Segment::line(run.front().start(), run.back().end());
    if (const auto arc = oneArc(run))
        return *arc;
    return fitted(run);
}

// The arc through both ends and the middle, if there is one.
std::optional<Segment> arcThroughMiddle(const Segment& segment) {
    const Vec2 first = segment.pointAt(0.5) - segment.start();
    const Vec2 second = segment.end() - segment.pointAt(0.5);
    // Half the sweep is the angle by which the chord to the middle turns there.
    const double half = std::atan2(cross(first, second), dot(first, second));
    // In line with the ends but not between them: the circle would have no end.
    if (isAtLeast(std::abs(half), std::numbers::pi, 0.5 * tol::kFullTurn))
        return std::nullopt;
    const Segment arc = Segment::arc(segment.start(), segment.end(), std::tan(0.5 * half));
    return arc.kind() == Kind::Arc ? std::optional(arc) : std::nullopt;
}

} // namespace

std::size_t nodeCount(const Contour& contour) {
    return contour.segments().size() + (contour.closed() ? 0 : 1);
}

std::vector<Node> nodesOf(const Contour& contour) {
    std::vector<Node> nodes;
    nodes.reserve(nodeCount(contour));
    for (std::size_t i = 0; i < nodeCount(contour); ++i)
        nodes.push_back(nodeAt(contour, i));
    return nodes;
}

std::optional<Contour> moveNodes(const Contour& contour, const Chosen& chosen, Vec2 by) {
    assert(chosen.size() == nodeCount(contour));
    Segments segments = contour.segments();
    Chosen gone(segments.size(), false);
    for (std::size_t i = 0; i < segments.size(); ++i) {
        Segment& s = segments[i];
        const bool start = chosen[i];
        const bool end = chosen[(i + 1) % chosen.size()];
        if (!start && !end)
            continue;
        s = s.withEnds(start ? s.start() + by : s.start(), end ? s.end() + by : s.end());
        // Both ends together make nothing shorter.
        gone[i] = !isExactly(start, end) && isPoint(s);
    }
    return without(segments, gone, contour.closed());
}

std::optional<Contour> moveHandle(const Contour& contour, std::size_t node, NodeSide side, Vec2 to,
                                  bool alone) {
    assert(node < nodeCount(contour));
    Segments segments = contour.segments();
    const auto own = beside(contour, node, side);
    if (!own || segments[*own].kind() != Kind::Cubic)
        return std::nullopt;
    const NodeSide opposite = side == NodeSide::In ? NodeSide::Out : NodeSide::In;
    // At the node a handle would have no direction, and the node would become a corner.
    constexpr double kLeast = 2.0 * tol::kSamePoint;
    const Node now = nodeAt(contour, node);
    const bool isSymmetric = now.type == NodeType::Symmetric;
    const bool isTurning = !alone && (isSymmetric || now.type == NodeType::Smooth);
    if (isTurning) {
        const std::size_t other = *beside(contour, node, opposite);
        Vec2 way = to - now.at;
        if (isNothing(length(way), kLeast))
            way = (side == NodeSide::Out ? segments[*own].startDirection()
                                         : -segments[*own].endDirection()) *
                  kLeast;
        if (segments[other].kind() != Kind::Cubic) {
            const Vec2 along = side == NodeSide::Out ? segments[other].endDirection()
                                                     : -segments[other].startDirection();
            way = along * std::max(dot(way, along), kLeast);
        } else if (isSymmetric) {
            segments[other] = withHandle(segments[other], opposite, now.at - way);
        } else {
            const double reach = reachOf(segments[other], opposite);
            segments[other] = withHandle(segments[other], opposite, now.at - unit(way) * reach);
        }
        to = now.at + way;
    }
    segments[*own] = withHandle(segments[*own], side, to);
    // Of the two only what changed: a very short line may stay beside the handle.
    if (isPoint(segments[*own], 2.0 * kLeast))
        return std::nullopt;
    if (isTurning) {
        const Segment& other = segments[*beside(contour, node, opposite)];
        if (other.kind() == Kind::Cubic && isPoint(other, 2.0 * kLeast))
            return std::nullopt;
    }
    return Contour::fromSegments(std::move(segments), contour.closed());
}

TypeOutcome setNodeType(const Contour& contour, const Chosen& chosen, NodeType type) {
    assert(chosen.size() == nodeCount(contour) && type != NodeType::End);
    const Segments& old = contour.segments();
    Segments segments = old;
    TypeOutcome outcome{contour, {}, {}};
    struct Place {
        std::size_t node, before, after;
    };
    std::vector<Place> places;
    for (std::size_t i = 0; i < chosen.size(); ++i) {
        if (!chosen[i])
            continue;
        const NodeType now = nodeAt(contour, i).type;
        if (now == NodeType::End) {
            outcome.ends.push_back(i);
            continue;
        }
        if (now == type || (now == NodeType::Symmetric && type == NodeType::Smooth))
            continue;
        const Place place{i, *beside(contour, i, NodeSide::In), *beside(contour, i, NodeSide::Out)};
        const auto count = [&](Kind kind) {
            return (old[place.before].kind() == kind) + (old[place.after].kind() == kind);
        };
        // Of a segment that comes back to where it starts nothing would be left without handles.
        const auto isLoop = [&](std::size_t s) { return samePlace(old[s].start(), old[s].end()); };
        // One without length has no direction that a handle beside it could turn to.
        const auto isNothing = [&](std::size_t s) { return old[s].startDirection() == Vec2{}; };
        const bool cannot =
            type == NodeType::Corner
                ? count(Kind::Cubic) == 0 || isLoop(place.before) || isLoop(place.after)
                : count(Kind::Arc) > (type == NodeType::Smooth ? 1 : 0) ||
                      isNothing(place.before) || isNothing(place.after);
        if (cannot) {
            outcome.fixed.push_back(i);
            continue;
        }
        places.push_back(place);
        // First all lines that become cubics, so that the order of the nodes does not matter.
        if (type == NodeType::Symmetric || (type == NodeType::Smooth && count(Kind::Cubic) == 0))
            for (const std::size_t s : {place.before, place.after})
                if (old[s].kind() == Kind::Line)
                    segments[s] = old[s].asCubics().front();
    }
    for (const auto& [node, before, after] : places) {
        const Vec2 at = old[after].start();
        const auto put = [&](std::size_t s, NodeSide side, Vec2 to) {
            if (segments[s].kind() == Kind::Cubic)
                segments[s] = withHandle(segments[s], side, to);
        };
        if (type == NodeType::Corner) {
            put(before, NodeSide::In, at);
            put(after, NodeSide::Out, at);
            continue;
        }
        const Vec2 arriving = old[before].endDirection();
        const Vec2 leaving = old[after].startDirection();
        const Vec2 way = segments[before].kind() != Kind::Cubic ? arriving
                         : segments[after].kind() != Kind::Cubic
                             ? leaving
                             : between(arriving, leaving, old[after].end() - old[before].start());
        double in = reachOf(old[before], NodeSide::In);
        double out = reachOf(old[after], NodeSide::Out);
        if (type == NodeType::Symmetric)
            in = out = 0.5 * (in + out);
        put(before, NodeSide::In, at - way * in);
        put(after, NodeSide::Out, at + way * out);
    }
    if (type == NodeType::Corner)
        for (std::size_t i = 0; i < segments.size(); ++i)
            if (const Segment& s = segments[i]; s != old[i] && isExactly(s.control1(), s.start()) &&
                                                isExactly(s.control2(), s.end()))
                segments[i] = Segment::line(s.start(), s.end());
    if (!places.empty())
        outcome.contour = *without(segments, Chosen(segments.size(), false), contour.closed());
    return outcome;
}

std::optional<AddedNode> addNode(const Contour& contour, const ContourPlace& place) {
    Segments segments = contour.segments();
    if (place.segment >= segments.size() || !(place.t > 0.0 && place.t < 1.0))
        return std::nullopt;
    const auto at = segments.begin() + static_cast<std::ptrdiff_t>(place.segment);
    const auto [before, after] = at->split(place.t);
    if (isPoint(before) || isPoint(after))
        return std::nullopt;
    *at = before;
    segments.insert(at + 1, after);
    return AddedNode{*Contour::fromSegments(std::move(segments), contour.closed()),
                     place.segment + 1};
}

std::optional<Contour> removeNodes(const Contour& contour, const Chosen& chosen) {
    assert(chosen.size() == nodeCount(contour));
    std::vector<std::size_t> kept;
    for (std::size_t i = 0; i < chosen.size(); ++i)
        if (!chosen[i])
            kept.push_back(i);
    if (kept.size() == chosen.size())
        return contour;
    if (kept.empty() || (kept.size() == 1 && !contour.closed()))
        return std::nullopt;
    Segments segments = contour.segments();
    if (contour.closed()) {
        // The first node that stays is where it starts, so that no run goes over the end.
        std::ranges::rotate(segments, segments.begin() + static_cast<std::ptrdiff_t>(kept[0]));
        kept.push_back(kept[0] + segments.size());
    }
    const std::size_t offset = contour.closed() ? kept[0] : 0;
    Segments result;
    Chosen gone;
    for (std::size_t k = 0; k + 1 < kept.size(); ++k) {
        const std::size_t count = kept[k + 1] - kept[k];
        result.push_back(inPlaceOf(std::span(segments).subspan(kept[k] - offset, count)));
        gone.push_back(count > 1 && isPoint(result.back()));
    }
    return without(result, gone, contour.closed());
}

std::vector<Contour> removeSegments(const Contour& contour, const Chosen& segments) {
    const Segments& all = contour.segments();
    assert(segments.size() == all.size());
    const auto gone = std::ranges::find(segments, true);
    if (gone == segments.end())
        return {contour};
    // So that no piece goes over the start of a closed one.
    const std::size_t first =
        contour.closed() ? static_cast<std::size_t>(gone - segments.begin()) + 1 : 0;
    std::vector<Contour> pieces;
    Segments piece;
    for (std::size_t k = 0; k <= all.size(); ++k) {
        const std::size_t i = (first + k) % all.size();
        if (k < all.size() && !segments[i]) {
            piece.push_back(all[i]);
        } else if (!piece.empty()) {
            pieces.push_back(*Contour::fromSegments(std::move(piece), false));
            piece = {};
        }
    }
    return pieces;
}

KindOutcome setSegmentKind(const Contour& contour, const Chosen& segments, Segment::Kind kind) {
    assert(segments.size() == contour.segments().size());
    KindOutcome outcome;
    Segments result;
    Chosen gone;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const Segment& s = contour.segments()[i];
        if (!segments[i] || s.kind() == kind) {
            result.push_back(s);
        } else if (kind == Kind::Line) {
            result.push_back(Segment::line(s.start(), s.end()));
        } else if (kind == Kind::Cubic) {
            std::ranges::move(s.asCubics(), std::back_inserter(result));
        } else if (const auto arc = arcThroughMiddle(s); samePlace(s.start(), s.end()) || !arc) {
            outcome.notArcs.push_back(i);
            result.push_back(s);
        } else {
            result.push_back(*arc);
        }
        gone.resize(result.size(), false);
        gone.back() =
            segments[i] && kind == Kind::Line && s.kind() != kind && isPoint(result.back());
    }
    outcome.contour = without(result, gone, contour.closed());
    return outcome;
}

std::optional<Contour> bendSegment(const Contour& contour, std::size_t segment, double t, Vec2 to,
                                   bool alone) {
    assert(segment < contour.segments().size());
    const Segment& s = contour.segments()[segment];
    if (s.kind() != Kind::Cubic) {
        const Vec2 first = to - s.start();
        const Vec2 second = s.end() - to;
        if (samePlace(to, s.start()) || samePlace(to, s.end()) || samePlace(s.start(), s.end()))
            return std::nullopt;
        // Half the sweep is the angle by which the chords turn at any point between.
        const double half = std::atan2(cross(first, second), dot(first, second));
        if (isAtLeast(std::abs(half), std::numbers::pi, 0.5 * tol::kFullTurn))
            return std::nullopt;
        Segments segments = contour.segments();
        segments[segment] = Segment::arc(s.start(), s.end(), std::tan(0.5 * half));
        return Contour::fromSegments(std::move(segments), contour.closed());
    }
    constexpr double kNearest = 0.1; // to an end
    const double held = std::clamp(t, kNearest, 1.0 - kNearest);
    const Vec2 by = to - s.pointAt(std::clamp(t, 0.0, 1.0));
    // How much each handle counts there. This way they move the least together.
    const double first = 3.0 * (1.0 - held) * (1.0 - held) * held;
    const double second = 3.0 * (1.0 - held) * held * held;
    const double both = first * first + second * second;
    const auto once =
        moveHandle(contour, segment, NodeSide::Out, s.control1() + by * (first / both), alone);
    if (!once)
        return std::nullopt;
    return moveHandle(*once, (segment + 1) % nodeCount(contour), NodeSide::In,
                      s.control2() + by * (second / both), alone);
}

std::optional<Contour> startAt(const Contour& contour, std::size_t node) {
    if (!contour.closed() || node >= contour.segments().size())
        return std::nullopt;
    Segments segments = contour.segments();
    std::ranges::rotate(segments, segments.begin() + static_cast<std::ptrdiff_t>(node));
    return Contour::fromSegments(std::move(segments), true);
}

} // namespace hobel::geom
