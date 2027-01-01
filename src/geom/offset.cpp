// SPDX-License-Identifier: EUPL-1.2
#include "geom/offset.h"

#include "geom/compare.h"
#include "geom/fit.h"
#include "geom/intersect.h"
#include "geom/overlap.h"
#include "geom/polynomial.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <numbers>
#include <numeric>
#include <ranges>
#include <span>
#include <utility>

namespace hobel::geom {

namespace {

// Which part of the work is done after each step, in drawings with many segments.
constexpr double kMerged = 0.05; // the given region
constexpr double kThinned = 0.2; // the pieces beside a line, where there are very many of them
constexpr double kPassed = 0.3;
constexpr double kOtherThinned = 0.5;
constexpr double kOutlined = 0.95;
// For detail::Asking. A curve is fitted with arcs.
constexpr std::size_t kEdge = 5000;
constexpr std::size_t kPiece = 500; // of a curve

// tan(180° / 4): the bulge of a half circle.
constexpr double kHalfTurn = 1.0;

// Cubics are halved until their control points lie within a tolerance of the chord,
// so that the curve, which stays inside their hull, does too. This bounds the
// halving where rounding keeps a tiny piece from getting flat.
constexpr int kDeepestSplit = 30;

void addCounterClockwise(std::vector<Contour>& pieces, std::optional<Contour> contour) {
    if (!contour)
        return;
    pieces.push_back(contour->signedArea() < 0.0 ? contour->reversed() : *std::move(contour));
}

void addDisc(std::vector<Contour>& pieces, Vec2 centre, double radius) {
    const Vec2 side{radius, 0.0};
    addCounterClockwise(pieces, ContourBuilder(centre + side)
                                    .arcTo(centre - side, kHalfTurn)
                                    .arcTo(centre + side, kHalfTurn)
                                    .close());
}

// A rectangle along the line with half discs at its ends: exactly the points within
// radius of it.
void addLine(std::vector<Contour>& pieces, Vec2 a, Vec2 b, double radius) {
    const double length = distance(a, b);
    if (isNothing(length)) {
        addDisc(pieces, a, radius);
        return;
    }
    const Vec2 side = perpendicular((b - a) / length) * radius;
    addCounterClockwise(pieces, ContourBuilder(a - side)
                                    .lineTo(b - side)
                                    .arcTo(b + side, kHalfTurn)
                                    .lineTo(a + side)
                                    .arcTo(a - side, kHalfTurn)
                                    .close());
}

// The directions away from the centre at both ends, from the chord and the bulge. The
// centre of a nearly flat arc is too far away to tell them.
std::pair<Vec2, Vec2> fromCentre(const Segment& arc) {
    const double b = arc.bulge();
    const Vec2 chord = arc.end() - arc.start();
    const Vec2 middle = perpendicular(chord / length(chord)) * (b > 0.0 ? -1.0 : 1.0);
    const double cosHalf = (1.0 - b * b) / (1.0 + b * b); // of half the sweep
    const double sinHalf = 2.0 * b / (1.0 + b * b);
    return {middle * cosHalf - perpendicular(middle) * sinHalf,
            middle * cosHalf + perpendicular(middle) * sinHalf};
}

// The points within radius of an arc: those within its angle and radius ± radius of
// its centre, and those within radius of its ends. If the arc is no larger than the
// cutter, the inner edge shrinks to the centre.
void addArc(std::vector<Contour>& pieces, const Segment& arc, double radius) {
    const double b = arc.bulge();
    if (arc.isMoreThanHalf()) {
        // More than half a circle. The ends can be as close as you like, and then say
        // nothing about the size.
        const auto [first, second] = arc.split(0.5);
        addArc(pieces, first, radius);
        addArc(pieces, second, radius);
        return;
    }
    const Vec2 chord = arc.end() - arc.start();
    if (isNothing(length(chord))) {
        addDisc(pieces, arc.start(), radius);
        return;
    }
    const auto [from, to] = fromCentre(arc);
    ContourBuilder band(arc.start() + from * radius);
    band.arcTo(arc.end() + to * radius, b);
    if (isSomething(arc.radius() - radius))
        band.lineTo(arc.end() - to * radius).arcTo(arc.start() - from * radius, -b);
    else
        band.lineTo(arc.centre());
    addCounterClockwise(pieces, band.close());
    addDisc(pieces, arc.start(), radius);
    addDisc(pieces, arc.end(), radius);
}

double distanceToChord(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 chord = b - a;
    const double squared = dot(chord, chord);
    if (isExactly(squared, 0.0))
        return distance(p, a);
    const double t = std::clamp(dot(p - a, chord) / squared, 0.0, 1.0);
    return distance(p, a + chord * t);
}

// Adds the ends of the lines that follow the cubic, without its start.
void flatten(std::vector<Vec2>& points, const Segment& cubic, double tolerance, int depth = 0) {
    const auto follows = [&](Vec2 control) {
        return distanceToChord(control, cubic.start(), cubic.end()) <= tolerance;
    };
    const bool flat = follows(cubic.control1()) && follows(cubic.control2());
    if (flat || depth >= kDeepestSplit) {
        points.push_back(cubic.end());
        return;
    }
    const auto [first, second] = cubic.split(0.5);
    flatten(points, first, tolerance, depth + 1);
    flatten(points, second, tolerance, depth + 1);
}

void addCubic(std::vector<Contour>& pieces, const Segment& cubic, double radius) {
    std::vector<Vec2> points;
    flatten(points, cubic, tol::kCurve);
    Vec2 at = cubic.start();
    for (const Vec2 next : points)
        addLine(pieces, std::exchange(at, next), next, radius);
}

// Pieces that together cover exactly the points within radius of the contour (of
// its cubics, within tol::kCurve), all counter-clockwise, so their union is what
// NonZero covers.
void addSwept(std::vector<Contour>& pieces, const Contour& contour, double radius) {
    for (const Segment& segment : contour.segments()) {
        switch (segment.kind()) {
        case Segment::Kind::Line:
            addLine(pieces, segment.start(), segment.end(), radius);
            break;
        case Segment::Kind::Arc:
            addArc(pieces, segment, radius);
            break;
        case Segment::Kind::Cubic:
            addCubic(pieces, segment, radius);
            break;
        }
    }
}

// How far along two edges that touch in a corner it is told which of them is on which side.
constexpr double kNearCorner = 1.0 / 16.0;

// Beside a bevel the result can end beyond the centre of a bend, on the curve of those centres. The
// lines at right angles to the edge touch that curve, so what arcs leave out between two of them
// grows with how much the radius changes from one to the other, times how much the edge turns
// there. This is the most of that for one part of a curve; what is left out is about a quarter at
// most. Next to any other corner these places are covered as a rule.
constexpr double kCentresBesideBevel = 10.0 * tol::kCurve;
constexpr int kDeepestCentre = 12;
// The radius is looked at in five places. A part that turns farther may hide a tight bend between.
constexpr double kNothingHidden = 0.5;

// In tolerances. The arcs that follow a curve can turn differently from it where it bends within
// about one, as beside a handle that is hardly there because a file rounds its numbers. Neither
// their directions nor its own mean anything there.
constexpr double kTight = 8.0;
// The longest handle in a line that nobody can see or mean, and how many times farther away the
// other handle is at least.
constexpr double kLongestHook = tol::kJoinGap;
constexpr double kPlainlyLonger = 10.0;
// A piece whose half is so many times longer than a gap can close it: that half hardly turns.
constexpr double kTakesGap = 100.0;
// Shorter steps of an open line are taken together.
constexpr double kStep = 10.0 * tol::kSamePoint;
// Narrower pieces at a corner have to lie over what is beside them.
constexpr double kThin = 10.0 * tol::kSamePoint;
constexpr double kFullCircle = 2.0 * std::numbers::pi;
constexpr double kNearlyBack = 0.75 * std::numbers::pi;
// How many times farther apart two ways along a line are, at twice the distance from where they
// were the same, if one of them has turned a corner. At a tip that is less than ten.
constexpr double kSuddenly = 100.0;

double sizeOf(const Segment& segment) {
    const Bounds box = segment.bounds();
    return geom::distance(box.min, box.max);
}

// The same from a place next to its start.
Segment startingAt(Vec2 start, const Segment& segment) {
    switch (segment.kind()) {
    case Segment::Kind::Line:
        break;
    case Segment::Kind::Arc:
        return Segment::arc(start, segment.end(), segment.bulge());
    case Segment::Kind::Cubic:
        return Segment::cubic(start, segment.control1() + (start - segment.start()),
                              segment.control2(), segment.end());
    }
    return Segment::line(start, segment.end());
}

// What the edges of a merged region cover when they move to one side, and what is at their
// corners. With round ones that is every point on that side within the distance: the place of the
// boundary nearest to it is within an edge, at right angles to it, or a corner that opens.
//
// An open contour moves in the same way: out is to its right, in to its left.
class OneSided {
public:
    enum class Side { Out, In };

    OneSided(Side side, double distance, OffsetCorners corners)
        : m_side(side == Side::Out ? 1.0 : -1.0), m_distance(distance), m_asked(corners),
          // Finer where the edge moves by little, but not so fine that rounding shows.
          m_tolerance(std::clamp(distance / 4.0, 10.0 * tol::kSamePoint, tol::kCurve)),
          m_tight(kTight * m_tolerance) {}

    // Not all of it if the answer to `asking` is no.
    void add(const Contour& contour, detail::Asking& asking) {
        m_isLine = !contour.closed();
        // Where a hook crosses the next edge it encloses a speck of its own. Sharp corners there
        // would be a spike that nobody has drawn.
        const Bounds all = contour.bounds();
        const bool isSpeck = isSame(all.min, all.max, m_tight);
        m_corners = isSpeck && m_asked == OffsetCorners::Sharp ? OffsetCorners::Round : m_asked;
        // The direction of a tiny one says nothing.
        std::vector<Segment>& edges = m_edges;
        edges.clear();
        if (m_isLine)
            takeSteps(contour);
        if (edges.empty()) // closed, or all of it is as small as a step
            std::ranges::copy_if(contour.segments(), std::back_inserter(edges),
                                 [](const Segment& s) { return isSomething(sizeOf(s)); });
        std::vector<Ends> ends;
        ends.reserve(edges.size());
        for (const Segment& edge : edges)
            ends.push_back(endsOf(edge));
        const std::size_t corners = edges.size() - (m_isLine && !edges.empty() ? 1 : 0);
        for (std::size_t i = 0; i < corners; ++i) {
            const std::size_t next = (i + 1) % edges.size();
            if (isMeant(edges[i], ends[i].last, edges[next], ends[next].first)) {
                ends[i].last = edges[i].endDirection();
                ends[next].first = edges[next].startDirection();
            }
        }
        const std::size_t before = m_place;
        for (std::size_t i = 0; i < edges.size();) {
            std::size_t last = i;
            while (m_isLine && last + 1 < edges.size() && isSmooth(edges[last], edges[last + 1]))
                ++last;
            if (!asking.mayGoOn(double(i) / double(edges.size()), kEdge))
                return;
            m_place = before + 2 * i;
            const Ends found = addEdges(i, last, {ends[i].first, ends[last].last}, asking);
            ends[i].first = found.first;
            ends[last].last = found.last;
            i = last + 1;
        }
        for (std::size_t i = 0; i < corners; ++i) {
            const std::size_t next = (i + 1) % edges.size();
            m_place = before + 2 * i + 1;
            if (!m_isLine || !isSmooth(edges[i], edges[next]))
                addCorner(i, ends[i].last, next, ends[next].first);
        }
        m_place = before + 2 * edges.size();
    }

    std::vector<Contour>& pieces() { return m_pieces; }
    // Where on its contours each piece belongs. They do not come in that order, as the pieces at
    // the corners follow those beside the edges.
    const std::vector<std::size_t>& places() const { return m_places; }

    // Lines that go on through this place are to be one.
    void addJoint(Vec2 at) { m_joints.push_back(at); }

    // Where a moved edge goes on beyond its end, the result has a node that means nothing.
    std::vector<Contour> withoutJoints(const std::vector<Contour>& contours) {
        std::ranges::sort(m_joints, {}, &Vec2::x);
        std::vector<Contour> all;
        for (const Contour& contour : contours) {
            std::vector<Segment> kept;
            for (const Segment& next : contour.segments()) {
                if (!kept.empty() && goesOn(kept.back(), next))
                    kept.back() = Segment::line(kept.back().start(), next.end());
                else
                    kept.push_back(next);
            }
            if (contour.closed() && kept.size() > 1 && goesOn(kept.back(), kept.front())) {
                kept.front() = Segment::line(kept.back().start(), kept.front().end());
                kept.pop_back();
            }
            all.push_back(*Contour::fromSegments(std::move(kept), contour.closed()));
        }
        return all;
    }

private:
    // The directions of an edge that count for its corners.
    struct Ends {
        Vec2 first;
        Vec2 last;
    };

    // The edges of an open contour, each from the end of the one before. Steps that nobody can see
    // are taken together until they get somewhere: left out one by one they would leave gaps, and
    // the corners at both ends of a gap know nothing of each other.
    void takeSteps(const Contour& contour) {
        Vec2 at = contour.segments().front().start();
        // One that nearly closes would become another circle.
        const auto isLongArc = [](const Segment& segment) {
            return segment.kind() == Segment::Kind::Arc && segment.isMoreThanHalf();
        };
        for (const Segment& segment : contour.segments()) {
            const bool isStep = isExactlyLess(sizeOf(segment), kStep);
            if (!isStep && isLongArc(segment)) {
                if (!isSame(at, segment.start()))
                    m_edges.push_back(Segment::line(at, segment.start()));
                m_edges.push_back(segment);
                at = segment.end();
                continue;
            }
            const Segment next =
                isStep ? Segment::line(at, segment.end()) : startingAt(at, segment);
            if (isExactlyAtMost(kStep, sizeOf(next))) {
                m_edges.push_back(next);
                at = next.end();
            }
        }
        // What is left goes no farther than one step.
        const Vec2 end = contour.segments().back().end();
        if (!m_edges.empty() && !isExactly(at, end) && !isLongArc(m_edges.back()))
            m_edges.back() = startingAt(end, m_edges.back().reversed()).reversed();
        straightenSteps();
    }

    // Every edge covers all of the distance, so thousands within a fraction of a millimetre would
    // all cross each other. Where they go straight on they are one.
    void straightenSteps() {
        const auto isShort = [this](const Segment& edge) {
            return edge.kind() == Segment::Kind::Line && isNothing(edge.length(), m_tight);
        };
        std::vector<Segment> kept;
        for (std::size_t i = 0; i < m_edges.size();) {
            std::size_t end = i;
            while (end < m_edges.size() && isShort(m_edges[end]))
                ++end;
            if (end - i < 3) {
                end = std::max(end, i + 1);
                kept.insert(kept.end(), m_edges.begin() + std::ptrdiff_t(i),
                            m_edges.begin() + std::ptrdiff_t(end));
            } else {
                const auto run = Contour::fromSegments(
                    {m_edges.begin() + std::ptrdiff_t(i), m_edges.begin() + std::ptrdiff_t(end)},
                    false);
                const Contour straight = simplify(*run, kStep);
                kept.insert(kept.end(), straight.segments().begin(), straight.segments().end());
            }
            i = end;
        }
        m_edges = std::move(kept);
    }

    // The boundary has the region on its left.
    Vec2 outwards(Vec2 along) const { return perpendicular(along) * -m_side; }

    // Positive if the corner opens on the side the edges move to. Half a turn always does: then
    // either the piece is wanted, or the region covers it already.
    double turn(Vec2 from, Vec2 to) const {
        const double angle = std::atan2(cross(from, to), dot(from, to)) * m_side;
        return isHalfTurn(angle) ? std::numbers::pi : angle;
    }
    bool isHalfTurn(double angle) const {
        return isNothing((std::numbers::pi - std::abs(angle)) * m_distance);
    }

    void addPiece(ContourBuilder& piece) {
        addCounterClockwise(m_pieces, piece.close());
        m_places.resize(m_pieces.size(), m_place);
    }
    void addRoundPiece(Vec2 centre, double radius) {
        addDisc(m_pieces, centre, radius);
        m_places.resize(m_pieces.size(), m_place);
    }

    // Without hooks.
    Ends endsOf(const Segment& edge) const {
        if (m_corners == OffsetCorners::Round || edge.kind() != Segment::Kind::Cubic)
            return {edge.startDirection(), edge.endDirection()};
        return {leaving(edge), -leaving(edge.reversed())};
    }

    // Whether what looks like hooks where two edges meet belongs to the drawing: the end of a long
    // thin ellipse bends as tightly. Without a hook that is none the corner would be larger.
    bool isMeant(const Segment& before, Vec2 from, const Segment& after, Vec2 to) const {
        const Vec2 end = before.endDirection();
        const Vec2 start = after.startDirection();
        if (isExactlyAtMost(std::abs(turn(from, to)), std::abs(turn(end, start))))
            return false;
        // Beside a line or an arc a handle that nobody can see proves nothing: it can point along
        // the line and the curve go another way at once.
        const auto isSeen = [this](const Segment& edge) {
            if (edge.kind() != Segment::Kind::Cubic)
                return true;
            const double handle = distance(edge.start(), edge.control1());
            return isSomething(handle, m_tight) ||
                   isExactlyLess(distance(edge.start(), edge.end()), kPlainlyLonger * handle);
        };
        const bool areCubics =
            before.kind() == Segment::Kind::Cubic && after.kind() == Segment::Kind::Cubic;
        if (dot(end, start) > 0.0 && isNothing(std::abs(cross(end, start)), tol::kSmooth) &&
            (areCubics || (isSeen(before.reversed()) && isSeen(after))))
            return true;
        const auto isLong = [this](const Segment& cubic) {
            return cubic.kind() != Segment::Kind::Cubic ||
                   !isSame(cubic.start(), cubic.control1(), m_tight);
        };
        return isLong(before.reversed()) && isLong(after);
    }

    // A node there means nothing: beside the tip of a cusp each part would have half of the tip.
    static bool isSmooth(const Segment& before, const Segment& after) {
        const Vec2 end = before.endDirection();
        const Vec2 start = after.startDirection();
        return before.kind() == Segment::Kind::Cubic && after.kind() == Segment::Kind::Cubic &&
               dot(end, start) > 0.0 && isNothing(std::abs(cross(end, start)), tol::kSmooth);
    }

    // One edge, or curves that go on smoothly. The directions that it returns differ from `ends` if
    // a round cutter would show others.
    Ends addEdges(std::size_t first, std::size_t last, const Ends& ends, detail::Asking& asking) {
        const Segment& edge = m_edges[first];
        if (edge.kind() == Segment::Kind::Line)
            addLineBand(edge.start(), edge.end());
        else if (edge.kind() == Segment::Kind::Arc)
            addArcBand(edge);
        else
            return addCurve(first, last, ends, asking);
        return ends;
    }

    struct Piece {
        Segment segment;
        std::size_t edge; // that it begins on
    };

    Ends addCurve(std::size_t first, std::size_t last, Ends ends, detail::Asking& asking) {
        // Reaching back over the curve, or slivers would stay between it and its arcs.
        const double back = 2.0 * m_tolerance;
        std::vector<Piece> pieces;
        const auto mayGoOn = [&](std::size_t number, std::size_t work) {
            return asking.mayGoOn(double(number) / double(m_edges.size()), work);
        };
        for (std::size_t number = first; number <= last; ++number) {
            if (number > first && !mayGoOn(number, kEdge))
                return ends;
            std::vector<Segment> parts;
            if (m_corners == OffsetCorners::Bevel)
                followCentres(parts, m_edges[number]);
            else
                parts.push_back(m_edges[number]);
            for (const Segment& part : parts) {
                const Contour arcs = fitArcs(*Contour::fromSegments({part}, false), m_tolerance);
                for (const Segment& piece : arcs.segments())
                    if (!isSame(piece.start(), piece.end()))
                        pieces.push_back({piece, number});
            }
        }
        if (m_isLine) {
            std::vector<Piece> kept = withoutHooks(pieces);
            // Not all of it: the line comes back from there and has to go round the end.
            if (!kept.empty() || first == 0 || last + 1 == m_edges.size() || !isOneTurn(pieces))
                pieces = std::move(kept);
        }
        if (pieces.empty()) { // back to its start, and hardly away from it
            addRoundPiece(m_edges[first].start(), tightDisc(back));
            return {m_edges[first].startDirection(), m_edges[last].endDirection()};
        }
        // A round cutter leaves what it would along the arcs themselves. Other corners show the
        // direction of the curve.
        if (m_corners == OffsetCorners::Round || m_isLine)
            ends = {pieces.front().segment.startDirection(), pieces.back().segment.endDirection()};
        Vec2 along = ends.first;
        const double disc = tightDisc(back);
        const double skipped = isExactlyLess(disc, m_distance) ? disc / 2.0 : 0.0;
        std::optional<Vec2> lastTight;
        std::vector<Segment> run;
        for (const auto& [piece, number] : pieces) {
            if (!mayGoOn(number, kPiece))
                return ends;
            if (!continues(run, piece)) {
                addRun(std::exchange(run, {}), back);
                addBend(number, piece.start(), along, piece.startDirection());
            }
            if (piece.kind() == Segment::Kind::Line)
                addLineBand(piece.start(), piece.end(), back);
            else
                run.push_back(piece);
            if (isSame(piece.start(), piece.end(), m_tight) ||
                (piece.kind() == Segment::Kind::Arc && isNothing(piece.radius(), m_tight))) {
                // Tight pieces follow each other, so that hundreds of discs could lie on one spot.
                for (const Vec2 at : {piece.start(), piece.end()}) {
                    if (lastTight && isExactlyAtMost(geom::distance(*lastTight, at), skipped))
                        continue;
                    addRoundPiece(at, disc);
                    lastTight = at;
                }
            }
            along = piece.endDirection();
        }
        addRun(run, back);
        addRound(m_edges[last].end(), along, ends.last);
        return ends;
    }

    // Whether they turn to one side only, as the end of a narrow slot does.
    static bool isOneTurn(const std::vector<Piece>& pieces) {
        bool toLeft = false;
        bool toRight = false;
        const auto add = [&](double way) {
            toLeft = toLeft || way > 0.0;
            toRight = toRight || way < 0.0;
        };
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            const Segment& piece = pieces[i].segment;
            if (piece.kind() == Segment::Kind::Arc)
                add(piece.bulge());
            if (i == 0)
                continue;
            const double way = cross(pieces[i - 1].segment.endDirection(), piece.startDirection());
            if (isSomething(std::abs(way), tol::kSmooth))
                add(way);
        }
        return toLeft != toRight;
    }

    // Without what turns back within m_tight at an end, or turns back the wrong way in between:
    // each piece of it would move its own way, and to one side of a line only one way is right. The
    // next piece begins where it began.
    std::vector<Piece> withoutHooks(const std::vector<Piece>& pieces) const {
        const auto between = [](Vec2 start, Vec2 end, const Segment& piece) {
            return piece.kind() == Segment::Kind::Line ? Segment::line(start, end)
                                                       : Segment::arc(start, end, piece.bulge());
        };
        std::vector<Piece> kept;
        for (std::size_t i = 0; i < pieces.size();) {
            const Vec2 start = kept.empty() ? pieces[i].segment.start() : kept.back().segment.end();
            std::size_t next = i;
            double turned = 0.0;
            Vec2 along = kept.empty() ? pieces[i].segment.startDirection()
                                      : kept.back().segment.endDirection();
            // Not a length that somebody asked for, only where this way of following ends.
            for (; next < pieces.size() &&
                   isExactlyLess(geom::distance(start, pieces[next].segment.end()), m_tight) &&
                   isExactlyLess(pieces[next].segment.length(), m_tight * std::numbers::pi);
                 ++next) {
                turned += turn(along, pieces[next].segment.startDirection());
                if (pieces[next].segment.kind() == Segment::Kind::Arc)
                    turned += pieces[next].segment.sweep() * m_side;
                along = pieces[next].segment.endDirection();
            }
            if (next < pieces.size())
                turned += turn(along, pieces[next].segment.startDirection());
            const bool isEnd = next == pieces.size();
            const bool isHook = next > i && isExactlyLess(kNearlyBack, std::abs(turned));
            // In between they are exact, unless they turn the other way than the curve does.
            if (isHook && (isEnd || kept.empty() ||
                           wayAround(pieces[i].edge, pieces[i].segment.start()) * turned <= 0.0)) {
                if (!isEnd)
                    kept.push_back(
                        {between(start, pieces[next].segment.end(), pieces[next].segment),
                         pieces[i].edge});
                i = next + 1;
            } else {
                kept.push_back(
                    {between(start, pieces[i].segment.end(), pieces[i].segment), pieces[i].edge});
                ++i;
            }
        }
        // The last one is to end where the curve does.
        const Vec2 end = pieces.empty() ? Vec2{} : pieces.back().segment.end();
        if (!kept.empty() && !isExactly(kept.back().segment.end(), end))
            kept.back().segment = between(kept.back().segment.start(), end, kept.back().segment);
        return kept;
    }

    // How far away the centre of the bend at the start of a cubic is, the distance at most. `side`
    // is the one that the cubic moves to, as for m_side.
    double reach(const Segment& cubic, double side) const {
        const Vec2 handle = cubic.control1() - cubic.start();
        const double turning = -side * cross(handle, cubic.control2() - cubic.start());
        const double size = length(handle);
        // The radius is 1.5 size^3 / |cross|. Bends to the other side open there.
        return turning > 0.0 ? std::min(m_distance, 1.5 * size * size * size / turning)
                             : m_distance;
    }

    // Halves a cubic until the centre of its bend moves little along each part.
    void followCentres(std::vector<Segment>& parts, const Segment& cubic, int depth = 0) const {
        const auto [first, second] = cubic.split(0.5);
        const auto [least, most] = std::ranges::minmax(
            {reach(cubic, m_side), reach(first.split(0.5).second, m_side), reach(second, m_side),
             reach(second.split(0.5).second, m_side), reach(cubic.reversed(), -m_side)});
        const auto angle = [](Vec2 a, Vec2 b) {
            return std::abs(std::atan2(cross(a, b), dot(a, b)));
        };
        const Vec2 middle = cubic.control2() - cubic.control1();
        const double turned = angle(cubic.control1() - cubic.start(), middle) +
                              angle(middle, cubic.end() - cubic.control2());
        const bool isEven = isExactlyAtMost(turned, kNothingHidden) &&
                            isExactlyAtMost((most - least) * turned, kCentresBesideBevel);
        if (isEven || depth >= kDeepestCentre) {
            parts.push_back(cubic);
            return;
        }
        followCentres(parts, first, depth + 1);
        followCentres(parts, second, depth + 1);
    }

    // Whether the arcs go on without a corner and bend to the same side, more and more or less and
    // less.
    bool continues(const std::vector<Segment>& run, const Segment& next) const {
        if (run.empty() || next.kind() != Segment::Kind::Arc)
            return false;
        const Segment& last = run.back();
        if ((last.bulge() > 0.0) != (next.bulge() > 0.0) || !isSame(last.end(), next.start()) ||
            isSomething(geom::distance(last.endDirection(), next.startDirection()) * m_distance))
            return false;
        return run.size() < 2 || (isExactlyLess(run.front().radius(), last.radius())) ==
                                     (isExactlyLess(last.radius(), next.radius()));
    }

    // One band for all arcs of a run. Where two of them meet, their centres are in line with that
    // place, so of their circles the smaller one lies within the larger one, and the lines at right
    // angles to the run do not cross before they get to their centres. With a band for each arc
    // every one of them would cross all others there, which takes long.
    void addRun(const std::vector<Segment>& run, double back) {
        if (run.empty())
            return;
        if (run.size() == 1) // halves an arc of more than half a turn
            addArcBand(run.front(), back);
        else
            addBand(run, back);
        if (m_corners != OffsetCorners::Round)
            addBeyondCentres(run);
    }

    void addBand(std::span<const Segment> run, double back) {
        const bool isGrowing = (run.front().bulge() > 0.0) == (m_side > 0.0);
        const double outer = isGrowing ? m_distance : back;
        const double inner = isGrowing ? back : m_distance;
        ContourBuilder band(run.front().start() + fromCentre(run.front()).first * outer);
        for (const Segment& arc : run)
            band.arcTo(arc.end() + fromCentre(arc).second * outer, arc.bulge());
        for (const Segment& arc : run | std::views::reverse) {
            const auto [from, to] = fromCentre(arc);
            // Beyond the centre another place of the edge is nearer.
            if (isSomething(arc.radius() - inner))
                band.lineTo(arc.end() - to * inner).arcTo(arc.start() - from * inner, -arc.bulge());
            else
                band.lineTo(arc.centre());
        }
        addPiece(band);
    }

    // The line at right angles to a curve passes over what is beyond the centre of a bend too.
    void addBeyondCentres(const std::vector<Segment>& run) {
        std::vector<Segment> arcs; // those with the smallest radius, which are side by side
        std::ranges::copy_if(run, std::back_inserter(arcs),
                             [this](const Segment& arc) { return reachesBeyondCentre(arc); });
        if (arcs.empty())
            return;
        ContourBuilder piece(arcs.front().centre());
        piece.lineTo(arcs.front().start() - fromCentre(arcs.front()).first * m_distance);
        for (const Segment& arc : arcs)
            piece.arcTo(arc.end() - fromCentre(arc).second * m_distance, arc.bulge());
        for (const Segment& arc : arcs | std::views::drop(1) | std::views::reverse)
            piece.lineTo(arc.centre());
        addPiece(piece);
    }

    // Whether a cubic bends more at its start than anybody can see or mean. Short handles alone
    // are no sign of it: small fillets have them, and curves that were cut near a bend.
    bool startsWithHook(const Segment& cubic) const {
        const Vec2 handle = cubic.control1() - cubic.start();
        const Vec2 next = cubic.control2() - cubic.control1();
        const double size = length(handle);
        if (size < m_tight && dot(handle, next) <= 0.0)
            return true;
        // The radius of the curve at its start is 1.5 size^3 / |cross|.
        return 1.5 * size * size * size < m_tolerance * std::abs(cross(handle, next));
    }

    // The direction in which a cubic leaves its start, without a hook that it may have there.
    Vec2 leaving(const Segment& cubic) const {
        if (!startsWithHook(cubic))
            return cubic.startDirection();
        const double handle = geom::distance(cubic.start(), cubic.control1());
        if (const Vec2 to = cubic.control2() - cubic.start();
            isNothing(handle) && isSomething(length(to), m_tight))
            return to / length(to);
        double inside = 0.0;
        double outside = 1.0;
        if (isSame(cubic.start(), cubic.end(), m_tight))
            return cubic.startDirection();
        for (int i = 0; i < kDeepestSplit; ++i) {
            const double middle = (inside + outside) / 2.0;
            (isSame(cubic.start(), cubic.pointAt(middle), m_tight) ? inside : outside) = middle;
        }
        const Vec2 along = cubic.derivativeAt(outside);
        return length(along) > 0.0 ? along / length(along) : cubic.startDirection();
    }

    // The radius of the disc at a tight bend. With round corners, all that is near a place of the
    // boundary belongs to the result. With others that is certain only for what hides the gaps
    // between the curve and its arcs. A bevel can pass that near to its corner, and more than a
    // small disc would stand out beside it. A line has another side, where nothing belongs to it.
    double tightDisc(double back) const {
        if (m_corners == OffsetCorners::Round && !m_isLine)
            return m_distance;
        return std::min(m_corners == OffsetCorners::Bevel ? back / 4.0 : 4.0 * back, m_distance);
    }

    bool reachesBeyondCentre(const Segment& arc) const {
        return arc.kind() == Segment::Kind::Arc && (arc.bulge() > 0.0) != (m_side > 0.0) &&
               isSomething(m_distance - arc.radius());
    }

    void addLineBand(Vec2 a, Vec2 b, double back = 0.0) {
        const Vec2 side = outwards((b - a) / geom::distance(a, b));
        const Vec2 away = side * m_distance;
        const Vec2 behind = side * -back;
        addPiece(ContourBuilder(a + behind).lineTo(b + behind).lineTo(b + away).lineTo(a + away));
    }

    void addArcBand(const Segment& arc, double back = 0.0) {
        if (arc.isMoreThanHalf()) {
            const auto [first, second] = arc.split(0.5);
            addArcBand(first, back);
            addArcBand(second, back);
            return;
        }
        addBand({&arc, 1}, back);
    }

    // What the line at right angles to a curve passes over where the curve turns. Where it turns to
    // the other side, that line has turned back beyond the centre of the bend, and the bands of
    // short lines would leave gaps there. A round cutter does not reach that far beyond the centre.
    void addRound(Vec2 at, Vec2 from, Vec2 to) {
        const double angle = turn(from, to);
        if (m_corners == OffsetCorners::Round && angle <= 0.0) {
            // It could as well be half a turn to the other side: at a thin tip the directions are
            // not exact enough to tell.
            if (!m_isLine && isExactlyLess(angle, -kNearlyBack))
                addRoundPiece(at, m_distance);
            return;
        }
        addArcAround(at, from, to, angle);
    }

    void addArcAround(Vec2 at, Vec2 from, Vec2 to, double angle) {
        const Vec2 a = at + outwards(from) * m_distance;
        const Vec2 b = at + outwards(to) * m_distance;
        if (isSame(a, b))
            return;
        if (isAtMost(distance(a, b), kThin, 0.0))
            return addThin(at, from, to, a, b);
        addPiece(ContourBuilder(at).lineTo(a).arcTo(b, std::tan(angle / 4.0) * m_side));
    }

    // Merging takes the two sides of so thin a piece for one and leaves it out. What it should have
    // closed stays open then, down to the corner. So the piece also covers some of both edges.
    void addThin(Vec2 at, Vec2 from, Vec2 to, Vec2 a, Vec2 b) {
        addPiece(ContourBuilder(at - from * kThin).lineTo(a).lineTo(b).lineTo(at + to * kThin));
    }

    // A way along the line from a place of it, on or back.
    struct Way {
        Segment first;      // begins at the place
        std::size_t number; // of the edge that `first` is of
        bool isBack;
    };

    // Where an edge is first as far away from the place, if it is.
    static std::optional<Vec2> pointAway(const Segment& edge, Vec2 from, double away) {
        const auto isAway = [&](double t) {
            return isExactlyAtMost(away, geom::distance(edge.pointAt(t), from));
        };
        double outside = isAway(1.0) ? 1.0 : 0.5;
        if (!isAway(outside))
            return std::nullopt;
        while (outside > 1e-9 && isAway(outside / 2.0))
            outside /= 2.0;
        double inside = outside / 2.0;
        for (int i = 0; i < kDeepestSplit; ++i) {
            const double middle = (inside + outside) / 2.0;
            (isAway(middle) ? outside : inside) = middle;
        }
        return edge.pointAt(outside);
    }

    // The same for the whole way: a node can be anywhere, also beside a tip.
    std::optional<Vec2> pointAway(const Way& way, double away) const {
        const Vec2 from = way.first.start();
        auto found = pointAway(way.first, from, away);
        for (std::size_t i = way.number; !found;) {
            if (way.isBack ? i == 0 : i + 1 == m_edges.size())
                break;
            i = way.isBack ? i - 1 : i + 1;
            found = pointAway(way.isBack ? m_edges[i].reversed() : m_edges[i], from, away);
        }
        return found;
    }

    // Whether a whole edge lies on another one.
    bool isOn(const Segment& edge, const Segment& other) const {
        if (isSame(edge.start(), edge.end(), m_tight))
            return false;
        return std::ranges::all_of(std::array{0.25, 0.5, 0.75, 1.0}, [&](double t) {
            const Vec2 p = edge.pointAt(t);
            return isSame(other.pointAt(nearestParameter(other, p)), p, tol::kSameWay);
        });
    }

    // Which way a line turns at a thin tip, as anybody can see it: a loop that is too small to be
    // seen has the arc on the side where it is without it. Zero if the line runs back on itself,
    // also if it goes another way after that. Then the two ways part suddenly, at a tip little by
    // little.
    double wayAround(const Way& back, const Way& on) const {
        const Vec2 at = on.first.start();
        // It can also leave smoothly, and then the distances below do not show where.
        if (isOn(back.first, on.first) || isOn(on.first, back.first))
            return 0.0;
        double way = 0.0;
        bool wasSame = false;
        for (double away = m_tight;; away *= 2.0) {
            const auto p = pointAway(back, away);
            const auto q = pointAway(on, away);
            if (!p || !q)
                break;
            const double apart = geom::distance(*p, *q);
            const bool isSame = isNothing(apart);
            // Ways that were ever apart only cross each other.
            if (wasSame && isExactly(way, 0.0) && apart >= kSuddenly * tol::kSamePoint)
                return 0.0;
            wasSame = isSame;
            if (!isSame)
                way = cross(at - *p, *q - at) * m_side;
            if (isSomething(apart, tol::kCurve))
                break;
        }
        return way;
    }

    // At a place of an edge.
    double wayAround(std::size_t number, Vec2 at) const {
        const double t = nearestParameter(m_edges[number], at);
        if (t <= 0.0)
            return number > 0 ? wayAround(number - 1, number) : 0.0;
        if (t >= 1.0)
            return number + 1 < m_edges.size() ? wayAround(number, number + 1) : 0.0;
        const auto [before, after] = m_edges[number].split(t);
        return wayAround({before.reversed(), number, true}, {after, number, false});
    }

    // Between two edges.
    double wayAround(std::size_t before, std::size_t after) const {
        return wayAround({m_edges[before].reversed(), before, true},
                         {m_edges[after], after, false});
    }

    // By how much a line turns to this side, as anybody can see it. The directions at a thin tip
    // are not exact enough to tell the side.
    static double turnSeen(double angle, double way) {
        if (isExactlyAtMost(std::abs(angle), kNearlyBack) || isExactly(way, 0.0))
            return angle;
        if (way < 0.0)
            return angle < 0.0 ? angle : angle - kFullCircle;
        return angle < 0.0 ? angle + kFullCircle : angle;
    }

    // Within a curve.
    void addBend(std::size_t number, Vec2 at, Vec2 from, Vec2 to) {
        const double angle = turn(from, to);
        if (!m_isLine || isExactlyAtMost(std::abs(angle), kNearlyBack))
            return addRound(at, from, to);
        // One that cannot be told is as good on both sides.
        if (wayAround(number, at) >= 0.0)
            addArcAround(at, from, to, angle < 0.0 ? angle + kFullCircle : angle);
    }

    void addCorner(std::size_t beforeNumber, Vec2 from, std::size_t afterNumber, Vec2 to) {
        const Segment& before = m_edges[beforeNumber];
        const Segment& after = m_edges[afterNumber];
        const Vec2 at = after.start();
        double angle = turn(from, to);
        if (m_isLine && isExactlyLess(kNearlyBack, std::abs(angle))) {
            const double way = wayAround(beforeNumber, afterNumber);
            // Back on itself it has no side there, so both of them go round the tip. Another corner
            // would have to end somewhere.
            if (isExactly(way, 0.0) && isNothing(std::numbers::pi - std::abs(angle), tol::kSmooth))
                return addArcAround(at, from, to, std::abs(angle));
            // Between two straight lines the directions are exact.
            if (before.kind() != Segment::Kind::Line || after.kind() != Segment::Kind::Line)
                angle = turnSeen(angle, way);
        }
        if (m_isLine && angle <= 0.0)
            return;
        if (m_corners == OffsetCorners::Round)
            return m_isLine ? addArcAround(at, from, to, angle) : addRound(at, from, to);
        if (!m_isLine && m_corners == OffsetCorners::Sharp &&
            isNothing(std::numbers::pi - std::abs(angle), tol::kSmooth)) {
            // Which way it turned is told by the edges, the directions are not exact enough.
            if (!opens(before, from, after))
                return;
            angle = std::abs(angle);
        }
        const Vec2 a = at + outwards(from) * m_distance;
        const Vec2 b = at + outwards(to) * m_distance;
        if (angle <= 0.0 || isSame(a, b))
            return;
        if (isAtMost(distance(a, b), kThin, 0.0))
            return addThin(at, from, to, a, b);
        const double cosHalf = std::cos(angle / 2.0);
        const double sinHalf = std::sin(angle / 2.0);
        if (m_corners == OffsetCorners::Bevel) {
            // Without a height the edges end in one line already.
            if (isSomething(m_distance * cosHalf))
                addPiece(ContourBuilder(at).lineTo(a).lineTo(b));
            return;
        }
        std::vector<Vec2> outline{a};
        if (isExactlyAtMost(1.0, cosHalf * kSharpReach)) {
            outline.push_back(a + from * (m_distance * sinHalf / cosHalf));
        } else {
            const double on = m_distance * (kSharpReach - cosHalf) / sinHalf;
            outline.push_back(a + from * on);
            outline.push_back(b - to * on);
        }
        outline.push_back(b);
        ContourBuilder piece(at);
        for (const Vec2 point : outline) {
            piece.lineTo(point);
            // The point too: it can lie on another edge, in line with this one beyond a notch.
            m_joints.push_back(point);
        }
        addPiece(piece);
    }

    // Of two edges that run back beside each other: whether what is between them is on the other
    // side than the one that they move to.
    bool opens(const Segment& before, Vec2 from, const Segment& whole) const {
        // One curve can be both edges. Its last part is beside its first, not beside itself.
        const Segment after = &before == &whole ? whole.split(0.5).first : whole;
        // So near that the second edge is still beside the first. What that does farther away has
        // nothing to do with the corner.
        const Vec2 corner = after.start();
        const Bounds around = after.bounds();
        const double most = geom::distance(around.min, around.max) / 4.0;
        double back = kNearCorner;
        for (int i = 0; i < kDeepestSplit &&
                        isExactlyLess(most, geom::distance(before.pointAt(1.0 - back), corner));
             ++i)
            back /= 2.0;
        const auto across = [&](double share) {
            const Vec2 p = before.pointAt(1.0 - share);
            return after.pointAt(nearestParameter(after, p)) - p;
        };
        // Near a corner combine() leaves edges as they are if they cross again within twice the
        // tolerance. Which one is on which side is only told where they are farther apart than
        // that, or else where they are farthest apart.
        constexpr double kCrossed = 2.0 * tol::kSamePoint;
        constexpr double kWhole = 0.9;
        constexpr double kStepBack = 0.1;
        Vec2 seen = across(back);
        for (double share = back;
             isNothing(length(seen), kCrossed) && isExactlyLess(share, kWhole);) {
            share += std::min(share, kStepBack);
            const Vec2 wider = across(share);
            if (isExactlyLess(length(seen), length(wider)))
                seen = wider;
        }
        return cross(from, seen) * m_side > 0.0;
    }

    bool goesOn(const Segment& a, const Segment& b) const {
        if (a.kind() != Segment::Kind::Line || b.kind() != Segment::Kind::Line ||
            dot(a.end() - a.start(), b.end() - b.start()) <= 0.0 ||
            isSomething(distanceToChord(a.end(), a.start(), b.end())))
            return false;
        // Both can have been moved to something near.
        const double near = 2.0 * tol::kSamePoint;
        const Vec2 at = a.end();
        for (auto joint = std::ranges::lower_bound(m_joints, at.x - near, {}, &Vec2::x);
             joint != m_joints.end() && isAtMost(joint->x, at.x, near); ++joint)
            if (isSame(*joint, at, near))
                return true;
        return false;
    }

    double m_side; // 1 out, to the right of the boundary, and -1 in
    double m_distance;
    OffsetCorners m_asked;
    OffsetCorners m_corners = OffsetCorners::Round; // of the contour that is added
    double m_tolerance;                             // of the arcs that stand for a curve
    double m_tight;                                 // a bend of this radius is not seen
    bool m_isLine = false;
    std::vector<Segment> m_edges; // of the contour that is being added
    std::vector<Contour> m_pieces;
    std::vector<std::size_t> m_places;
    std::size_t m_place = 0;
    std::vector<Vec2> m_joints;
};

// Which parts of an outline are the moved line itself, and not the round end of the area beside it
// or the edge of what is on the other side.
class MovedLine {
public:
    // `swept` is what the line passes over on its way.
    MovedLine(const Contour& line, double distance, const std::vector<Contour>& swept)
        : m_line(line), m_distance(distance), m_edges(edgesOf(swept)), m_tree(boxesOf(m_edges)) {}

    bool has(const Segment& segment) const {
        // In one place it could just touch the other.
        const auto isAll = [&segment](auto is) {
            return std::ranges::all_of(std::array{0.25, 0.5, 0.75},
                                       [&](double t) { return is(segment.pointAt(t)); });
        };
        const Vec2 before = -m_line.segments().front().startDirection();
        const Vec2 beyond = m_line.segments().back().endDirection();
        return isAll([&](Vec2 p) { return isOnEdge(p); }) &&
               !isAll([&](Vec2 p) { return isRoundEnd(p, m_line.start(), before); }) &&
               !isAll([&](Vec2 p) { return isRoundEnd(p, m_line.end(), beyond); });
    }

private:
    // Merging moves nodes by little more than tol::kSamePoint, and arcs between them with those.
    static constexpr double kNear = 10.0 * tol::kSamePoint;

    static std::vector<Segment> edgesOf(const std::vector<Contour>& contours) {
        std::vector<Segment> edges;
        for (const Contour& contour : contours)
            edges.insert(edges.end(), contour.segments().begin(), contour.segments().end());
        return edges;
    }
    static std::vector<Bounds> boxesOf(const std::vector<Segment>& edges) {
        std::vector<Bounds> boxes;
        boxes.reserve(edges.size());
        for (const Segment& edge : edges)
            boxes.push_back(edge.bounds());
        return boxes;
    }

    bool isRoundEnd(Vec2 p, Vec2 end, Vec2 onwards) const {
        return isSame(geom::distance(p, end), m_distance, kNear) &&
               isExactlyLess(kNear, dot(p - end, onwards));
    }
    bool isOnEdge(Vec2 p) const {
        bool isFound = false;
        m_tree.at(detail::grown({p, p}, kNear), [&](std::size_t i) {
            const Segment& edge = m_edges[i];
            isFound = isSame(edge.pointAt(nearestParameter(edge, p)), p, kNear);
            return !isFound;
        });
        return isFound;
    }

    const Contour& m_line;
    double m_distance;
    std::vector<Segment> m_edges;
    detail::BoxTree m_tree;
};

// The parts of a closed contour that belong to the moved line, each in one piece.
void addParts(std::vector<Contour>& parts, const Contour& outline, const MovedLine& moved,
              detail::Asking& asking) {
    const std::span<const Segment> segments = outline.segments();
    std::vector<bool> isPart;
    for (const Segment& segment : segments) {
        if (!asking.mayGoOn(double(isPart.size()) / double(segments.size()), kEdge))
            return;
        isPart.push_back(moved.has(segment));
    }
    const auto gap = std::ranges::find(isPart, false);
    if (gap == isPart.end()) {
        parts.push_back(outline);
        return;
    }
    const auto first = std::size_t(gap - isPart.begin());
    std::vector<Segment> run;
    const auto finish = [&] {
        double length = 0.0;
        for (const Segment& segment : run)
            length += segment.length();
        // Shorter ones are what is left between a curve and the arcs that stand for it.
        if (isSomething(length, tol::kCurve))
            parts.push_back(*Contour::fromSegments(std::move(run), false));
        run.clear();
    };
    for (std::size_t i = 1; i <= segments.size(); ++i) {
        const std::size_t at = (first + i) % segments.size();
        if (isPart[at])
            run.push_back(segments[at]);
        else
            finish();
    }
}

// Where a line turns back at a node with handles that are rounded, as in every file, the first
// micrometres count to the other side of the line, and would lie there on their own.
void dropScraps(std::vector<Contour>& parts) {
    const auto isScrap = [](const Contour& part) {
        return !part.closed() && isLess(part.length(), tol::kJoinGap);
    };
    if (!std::ranges::all_of(parts, isScrap))
        std::erase_if(parts, isScrap);
}

bool canMove(const Contour& line, double distance) {
    return !line.closed() && std::isfinite(distance) && isSomething(distance);
}

// From one direction to the other, to the left if positive.
double turnBetween(Vec2 a, Vec2 b) {
    return std::atan2(cross(a, b), dot(a, b));
}

struct Turning {
    double left = 0.0;
    double right = 0.0;
    double all = 0.0;
    double inPieces = 0.0; // what of that is not at a corner

    void add(double turn) {
        all += std::abs(turn);
        (turn > 0.0 ? left : right) += std::abs(turn);
    }
    void addCorner(double turn) {
        add(turn);
        // Straight back is a turn to both sides.
        if (isAtLeast(std::abs(turn), std::numbers::pi, tol::kSmooth))
            (turn > 0.0 ? right : left) += std::abs(turn);
    }
    // An arc of half a turn comes back beside itself. A curve can do so on the same way.
    void addInside(const Segment& piece) {
        const double before = all;
        if (piece.kind() == Segment::Kind::Arc)
            add(4.0 * std::atan(piece.bulge()));
        else if (piece.kind() == Segment::Kind::Cubic)
            addCubic(piece);
        inPieces += all - before;
    }

    // Along the curve itself: its control points can go back where it does not.
    void addCubic(const Segment& cubic) {
        // A third of the derivative is a t^2 + 2 b t + c.
        const Vec2 c = cubic.control1() - cubic.start();
        const Vec2 middle = cubic.control2() - cubic.control1();
        const Vec2 b = middle - c;
        const Vec2 a = cubic.end() - cubic.control2() - middle - b;
        // Slower than this it stands still. What it does there is too small to be seen, and for a
        // curve that turns back on its own way the numbers do not tell to which side it does.
        const double still =
            tol::kSmooth * std::max({length(c), length(middle), length(a + b + middle)});
        struct Stop {
            double t;
            bool isTurnOfSpeed;
        };
        // The direction turns to one side only between two bends. In endless time it would turn
        // once round from a to a, or less than half way, so it does less than half on each side of
        // where it is against a.
        std::vector<Stop> stops;
        for (const double t : signChanges(std::array{cross(b, c), cross(a, c), cross(a, b)}))
            stops.push_back({t, false});
        const double against = -cross(a, c) / (2.0 * cross(a, b));
        if (against > 0.0 && against < 1.0)
            stops.push_back({against, false});
        for (const double t : cubic.speedTurns())
            stops.push_back({t, true});
        std::ranges::sort(stops, {}, &Stop::t);
        Vec2 last = cubic.startDirection();
        for (const Stop& stop : stops) {
            const Vec2 speed = stop.t * (stop.t * a + 2.0 * b) + c;
            if (isExactlyLess(still, length(speed))) {
                add(turnBetween(last, speed));
                last = speed;
                continue;
            }
            const Vec2 ahead = stop.t * a + b;
            if (!stop.isTurnOfSpeed || isExactlyAtMost(length(ahead), still))
                continue;
            // A cusp: it comes from where it goes to.
            add(turnBetween(last, -ahead));
            addCorner(std::numbers::pi);
            last = ahead;
        }
        add(turnBetween(last, cubic.endDirection()));
    }
};

// How the direction turns from the end of `before` to the start of `after`, along the pieces
// between them. Either may be missing at an end of the line.
Turning turningAlong(const Segment* before, std::span<const Segment> pieces, const Segment* after) {
    Turning turning;
    std::optional<Vec2> last;
    if (before)
        last = before->endDirection();
    for (const Segment& piece : pieces) {
        if (last)
            turning.addCorner(turnBetween(*last, piece.startDirection()));
        turning.addInside(piece);
        last = piece.endDirection();
    }
    if (last && after)
        turning.addCorner(turnBetween(*last, after->startDirection()));
    return turning;
}

// Whether short pieces that begin and end `gap` apart only turn, as a bevel or a fillet does, and
// neither go out and back nor make a loop that nobody can see. The numbers of a file are too
// coarse for a tiny fillet to begin and end quite smoothly.
bool onlyTurns(const Turning& turning, double gap) {
    const double most = std::max(turning.left, turning.right);
    const double other = std::min(turning.left, turning.right);
    // After more than half a turn the lines before and after come closer. The end of a narrow
    // tip does that too, but they meet far away or not at all.
    const double beyond = most - std::numbers::pi;
    if (beyond > 0.0 &&
        isExactlyAtMost(gap, kLongestHook * std::sin(std::min(beyond, std::numbers::pi / 2.0))))
        return false;
    return isNothing(other, tol::kSmooth) || (isExactlyAtMost(kPlainlyLonger * other, most) &&
                                              isExactlyAtMost(most, 2.0 * turning.inPieces));
}

// The line without what nobody can see beside plainly longer pieces: at a free end what goes
// another way, elsewhere what goes out and back. An offset would follow each of them with corners
// as large as its distance. What turns one way only, as a small bevel does, was meant, and where
// one short piece follows the other they are how a curve was drawn.
Contour withoutStubs(const Contour& line) {
    const std::vector<Segment>& drawn = line.segments();
    std::vector<Segment> kept;
    for (std::size_t i = 0; i < drawn.size();) {
        const Vec2 start = drawn[i].start();
        std::size_t end = i;
        double reach = 0.0;
        for (; end < drawn.size() && isNothing(sizeOf(drawn[end]), kLongestHook); ++end) {
            const double to = geom::distance(start, drawn[end].end());
            if (!isNothing(to, kLongestHook))
                break;
            reach = std::max({reach, to, sizeOf(drawn[end])});
        }
        if (end == i) {
            kept.push_back(drawn[i++]);
            continue;
        }
        const std::span<const Segment> few(drawn.data() + i, end - i);
        const Segment* before = kept.empty() ? nullptr : &kept.back();
        const Segment* after = end == drawn.size() ? nullptr : &drawn[end];
        const auto isLonger = [&](const Segment* piece) {
            return !piece || sizeOf(*piece) >= kPlainlyLonger * reach;
        };
        i = end;
        const Turning turning = turningAlong(before, few, after);
        const double direct = before && after ? turningAlong(before, {}, after).all : 0.0;
        const bool isHidden =
            (before || after) && isLonger(before) && isLonger(after) &&
            isMore(turning.all, direct, tol::kSmooth) &&
            !(before && after && onlyTurns(turning, geom::distance(before->end(), after->start())));
        if (isHidden && !(before && after))
            continue;
        if (isHidden) {
            const Vec2 from = before->end();
            const Vec2 to = after->start();
            if (from == to)
                continue;
            // Only half of a piece turns. At a free end the offset would end in another place.
            const auto [stays, meets] = before->split(0.5);
            const auto [follows, goesOn] = after->split(0.5);
            const double room = geom::distance(stays.end(), from);
            const double roomAfter = geom::distance(to, follows.end());
            if (isExactlyAtMost(kTakesGap * geom::distance(from, to), std::max(room, roomAfter))) {
                if (roomAfter > room) {
                    kept.push_back(startingAt(from, follows));
                    kept.push_back(goesOn);
                    ++i;
                } else {
                    kept.back() = stays;
                    kept.push_back(startingAt(to, meets.reversed()).reversed());
                }
                continue;
            }
        }
        kept.insert(kept.end(), few.begin(), few.end());
    }
    return *Contour::fromSegments(std::move(kept), false);
}

// The cubic with its first handle on its start, if that handle is hardly there and points away from
// where the curve goes. Nobody can see such a hook, but the end of a line moves at right angles to
// it. The curve changes by less than half of the length of the handle.
Segment withoutStartHook(const Segment& cubic) {
    const Vec2 handle = cubic.control1() - cubic.start();
    const Vec2 next = cubic.control2() - cubic.start();
    const double size = length(handle);
    // Both at this end: what can be seen is a line.
    const double most = std::max(size, length(next));
    if (most > 0.0 && isNothing(most, kLongestHook) &&
        isExactlyAtMost(kPlainlyLonger * most, geom::distance(cubic.start(), cubic.end())))
        return Segment::cubic(cubic.start(), cubic.start(), cubic.start(), cubic.end());
    if (isExactly(size, 0.0) || isExactlyLess(kLongestHook, size) ||
        isExactlyLess(length(next), kPlainlyLonger * size))
        return cubic;
    if (dot(handle, next) > 0.0 &&
        isNothing(std::abs(cross(handle, next)), tol::kSmooth * dot(handle, next)))
        return cubic;
    return Segment::cubic(cubic.start(), cubic.start(), cubic.control2(), cubic.end());
}

// At both ends, and at nodes where the line does not go on smoothly.
Contour withoutHooks(const Contour& line) {
    const std::vector<Segment>& drawn = line.segments();
    std::vector<Segment> segments = drawn;
    const auto isSmooth = [&](std::size_t next) {
        const Vec2 end = drawn[next - 1].endDirection();
        const Vec2 start = drawn[next].startDirection();
        return dot(end, start) > 0.0 && isNothing(std::abs(cross(end, start)), tol::kSmooth);
    };
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (segments[i].kind() != Segment::Kind::Cubic)
            continue;
        if (i == 0 || !isSmooth(i))
            segments[i] = withoutStartHook(segments[i]);
        if (i + 1 == segments.size() || !isSmooth(i + 1))
            segments[i] = withoutStartHook(segments[i].reversed()).reversed();
    }
    return *Contour::fromSegments(std::move(segments), false);
}

// The union of pieces that run counter-clockwise, a few neighbours at a time. It is much quicker
// than all at once where they all lie across each other, as the union of some has hardly more edges
// than one of them.
std::optional<std::vector<Contour>> unitedInSteps(std::span<Contour> pieces, const GoesOn& goesOn) {
    constexpr std::size_t kAtOnce = 4;
    constexpr std::size_t kWorkForEdge = 5000; // simple steps for an edge, about
    // A union can have holes, which have to stay with what they are in.
    std::vector<std::vector<Contour>> units;
    for (Contour& piece : pieces)
        units.push_back({std::move(piece)});
    detail::Asking asking(goesOn);
    double done = 0.0;
    while (units.size() > 1) {
        // There are fewer of them in the next round, but their edges cross more often.
        const double until = (done + 1.0) / 2.0;
        asking.begin(done, until);
        const auto partAt = [&](std::size_t i) { return double(i) / double(units.size()); };
        std::vector<std::vector<Contour>> united;
        for (std::size_t i = 0; i < units.size(); i += kAtOnce) {
            const std::size_t end = std::min(i + kAtOnce, units.size());
            Region some{{}, FillRule::NonZero};
            std::size_t edges = 0;
            for (std::vector<Contour>& unit : std::span(units).subspan(i, end - i))
                for (Contour& contour : unit) {
                    edges += contour.segments().size();
                    some.contours.push_back(std::move(contour));
                }
            // Most of them are too small to ask for themselves.
            if (!asking.mayGoOn(partAt(i), kWorkForEdge * edges))
                return std::nullopt;
            auto one =
                mergeOverlaps(some, detail::stretch(goesOn, std::lerp(done, until, partAt(i)),
                                                    std::lerp(done, until, partAt(end))));
            if (!one)
                return std::nullopt;
            united.push_back(*std::move(one));
        }
        units = std::move(united);
        done = until;
    }
    return std::move(units.front());
}

// The pieces of a moved line, or fewer that cover the same under NonZero. Where the line has very
// many steps in one place, what is beside those is united first. All others stay as they are, and
// so does what is made of them.
std::optional<std::vector<Contour>> thinned(OneSided& moved, const GoesOn& goesOn) {
    constexpr std::size_t kCrowd = 32; // a piece reaches as far as the one this many after it
    std::vector<Contour>& pieces = moved.pieces();
    // Along the line, as only neighbours close up to one.
    std::vector<std::size_t> order(pieces.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::ranges::stable_sort(order, {}, [&](std::size_t i) { return moved.places()[i]; });
    std::vector<Bounds> boxes;
    boxes.reserve(order.size());
    for (const std::size_t i : order)
        boxes.push_back(pieces[i].bounds());
    const auto isCrowded = [&](std::size_t i) {
        return i + kCrowd < boxes.size() && detail::touch(boxes[i], boxes[i + kCrowd]);
    };
    const auto partAt = [&](std::size_t i) { return double(i) / double(boxes.size()); };
    std::vector<Contour> result;
    std::vector<Contour> close;
    std::vector<bool> isUsed(pieces.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (!isCrowded(i))
            continue;
        const std::size_t first = i;
        close.clear();
        for (std::size_t end = i; i <= end; ++i) {
            if (isCrowded(i))
                end = i + kCrowd;
            close.push_back(std::move(pieces[order[i]]));
            isUsed[order[i]] = true;
        }
        auto united = unitedInSteps(close, detail::stretch(goesOn, partAt(first), partAt(i)));
        if (!united)
            return std::nullopt;
        std::ranges::move(*united, std::back_inserter(result));
        --i;
    }
    for (std::size_t i = 0; i < pieces.size(); ++i)
        if (!isUsed[i])
            result.push_back(std::move(pieces[i]));
    return result;
}

} // namespace

std::optional<std::vector<Contour>> offset(const Region& region, double distance,
                                           OffsetCorners corners, const GoesOn& goesOn) {
    if (!std::isfinite(distance))
        return std::nullopt;
    // The boundary of the merged region, not the given contours: an edge inside the
    // region, where two contours overlap, is no boundary and must not cut it back.
    std::vector<Contour> slivers;
    auto merged = mergeOverlaps(region, slivers, detail::stretch(goesOn, 0.0, kMerged));
    if (!merged || isNothing(std::abs(distance)))
        return merged;
    // Nothing that can be cut, but a tool must not run through it.
    for (Contour& sliver : slivers)
        if (isExactlyAtMost(0.0, sliver.signedArea() * distance))
            merged->push_back(std::move(sliver));
    if (merged->empty())
        return merged;
    OneSided moved(distance > 0.0 ? OneSided::Side::Out : OneSided::Side::In, std::abs(distance),
                   corners);
    Region swept{{}, FillRule::NonZero};
    detail::Asking asking(goesOn);
    asking.begin(kMerged, kMerged);
    for (const Contour& contour : *merged)
        moved.add(contour, asking);
    if (asking.isStopped())
        return std::nullopt;
    auto pieces = thinned(moved, detail::stretch(goesOn, kMerged, kThinned));
    if (!pieces)
        return std::nullopt;
    swept.contours = *std::move(pieces);
    const GoesOn rest = detail::stretch(goesOn, kThinned, 1.0);
    const auto tidied = [&](std::optional<std::vector<Contour>> made) {
        return made ? moved.withoutJoints(*made) : made;
    };
    if (distance < 0.0)
        return tidied(combine(BooleanOperation::Difference,
                              Region{*std::move(merged), FillRule::NonZero}, swept, rest));
    // Merged contours wind once around what they cover and holes cancel that, so
    // adding counter-clockwise pieces under NonZero gives the union.
    for (Contour& contour : *merged)
        swept.contours.push_back(std::move(contour));
    return tidied(mergeOverlaps(swept, rest));
}

std::optional<std::vector<Contour>> parallel(const Contour& drawn, double distance, LineSide side,
                                             OffsetCorners corners, const GoesOn& goesOn) {
    if (!canMove(drawn, distance))
        return std::nullopt;
    const Contour line = withoutHooks(withoutStubs(drawn));
    const bool isLeft = side == LineSide::Left;
    OneSided moved(isLeft ? OneSided::Side::In : OneSided::Side::Out, distance, corners);
    detail::Asking asking(goesOn);
    asking.begin(0.0, 0.0);
    moved.add(line, asking);
    if (asking.isStopped())
        return std::nullopt;
    auto pieces = thinned(moved, detail::stretch(goesOn, 0.0, kThinned));
    if (!pieces)
        return std::nullopt;
    Region around{*std::move(pieces), FillRule::NonZero};
    const auto passed = mergeOverlaps(around, detail::stretch(goesOn, kThinned, kPassed));
    if (!passed)
        return std::nullopt;
    // What is nearer to another place of the line is left out, on whichever side of it.
    OneSided other(isLeft ? OneSided::Side::Out : OneSided::Side::In, distance,
                   OffsetCorners::Round);
    asking.begin(kPassed, kPassed);
    other.add(line, asking);
    if (asking.isStopped())
        return std::nullopt;
    pieces = thinned(other, detail::stretch(goesOn, kPassed, kOtherThinned));
    if (!pieces)
        return std::nullopt;
    std::ranges::move(*pieces, std::back_inserter(around.contours));
    addDisc(around.contours, line.start(), distance);
    addDisc(around.contours, line.end(), distance);
    const auto outline = mergeOverlaps(around, detail::stretch(goesOn, kOtherThinned, kOutlined));
    if (!outline)
        return std::nullopt;
    std::vector<Contour> parts;
    const MovedLine wanted(line, distance, *passed);
    const auto done = [&](std::size_t i) {
        return kOutlined + (1.0 - kOutlined) * double(i) / double(outline->size());
    };
    for (std::size_t i = 0; i < outline->size(); ++i) {
        asking.begin(done(i), done(i + 1));
        addParts(parts, (*outline)[i], wanted, asking);
    }
    if (asking.isStopped())
        return std::nullopt;
    // Only now, as the line itself and its other side can go on in each other.
    parts = moved.withoutJoints(parts);
    dropScraps(parts);
    // The outline has what is around the line on its left, so it runs back beside its left side.
    if (isLeft)
        for (Contour& part : parts)
            part = part.reversed();
    return parts;
}

std::optional<std::vector<Contour>> outlineOf(const std::vector<Contour>& lines, double distance,
                                              OffsetCorners corners, LineEnds ends,
                                              const GoesOn& goesOn) {
    if (!std::ranges::all_of(lines, [&](const Contour& line) { return canMove(line, distance); }))
        return std::nullopt;
    OneSided right(OneSided::Side::Out, distance, corners);
    OneSided left(OneSided::Side::In, distance, corners);
    Region swept{{}, FillRule::NonZero};
    detail::Asking asking(goesOn);
    asking.begin(0.0, 0.0);
    for (const Contour& drawn : lines) {
        const Contour line = withoutHooks(withoutStubs(drawn));
        right.add(line, asking);
        left.add(line, asking);
        if (asking.isStopped())
            return std::nullopt;
        for (const Vec2 end : {line.start(), line.end()}) {
            if (ends == LineEnds::Round)
                addDisc(swept.contours, end, distance);
            else
                right.addJoint(end); // in the middle of the flat end
        }
    }
    for (OneSided* const one : {&right, &left}) {
        const double done = one == &right ? 0.0 : kThinned / 2.0;
        auto pieces = thinned(*one, detail::stretch(goesOn, done, done + kThinned / 2.0));
        if (!pieces)
            return std::nullopt;
        std::ranges::move(*pieces, std::back_inserter(swept.contours));
    }
    const auto merged = mergeOverlaps(swept, detail::stretch(goesOn, kThinned, 1.0));
    if (!merged)
        return std::nullopt;
    return left.withoutJoints(right.withoutJoints(*merged));
}

std::optional<std::vector<Contour>> stroke(const Contour& contour, double distance) {
    if (!std::isfinite(distance) || isNothing(distance))
        return std::nullopt;
    Region swept{{}, FillRule::NonZero};
    addSwept(swept.contours, contour, distance);
    return mergeOverlaps(swept);
}

} // namespace hobel::geom
