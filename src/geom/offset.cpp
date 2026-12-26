// SPDX-License-Identifier: EUPL-1.2
#include "geom/offset.h"

#include "geom/fit.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <utility>

namespace hobel::geom {

namespace {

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
    if (length < tol::kSamePoint) {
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
    if (std::abs(b) > 1.0) {
        // More than half a circle. The ends can be as close as you like, and then say
        // nothing about the size.
        const auto [first, second] = arc.split(0.5);
        addArc(pieces, first, radius);
        addArc(pieces, second, radius);
        return;
    }
    const Vec2 chord = arc.end() - arc.start();
    if (length(chord) < tol::kSamePoint) {
        addDisc(pieces, arc.start(), radius);
        return;
    }
    const auto [from, to] = fromCentre(arc);
    ContourBuilder band(arc.start() + from * radius);
    band.arcTo(arc.end() + to * radius, b);
    if (arc.radius() - radius >= tol::kSamePoint)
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
    if (squared == 0.0)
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

// Beside a bevel the result can end beyond the centre of a bend, where the lines at right angles to
// the curve cross each other. How the curve bends counts there, and arcs follow that less closely
// than its points. Next to any other corner these places are covered as a rule.
constexpr double kCurveBesideBevel = tol::kCurve / 16.0;

// What the edges of a merged region cover when they move to one side, and what is at their
// corners. With round ones that is every point on that side within the distance: the place of the
// boundary nearest to it is within an edge, at right angles to it, or a corner that opens.
class OneSided {
public:
    enum class Side { Out, In };

    OneSided(Side side, double distance, OffsetCorners corners)
        : m_side(side == Side::Out ? 1.0 : -1.0), m_distance(distance), m_corners(corners) {}

    void add(const Contour& contour) {
        // The direction of a tiny one says nothing.
        std::vector<Segment> edges;
        std::ranges::copy_if(contour.segments(), std::back_inserter(edges), [](const Segment& s) {
            const Bounds box = s.bounds();
            return geom::distance(box.min, box.max) >= tol::kSamePoint;
        });
        for (std::size_t i = 0; i < edges.size(); ++i) {
            addEdge(edges[i]);
            addCorner(edges[i], edges[(i + 1) % edges.size()]);
        }
    }

    std::vector<Contour>& pieces() { return m_pieces; }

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
            if (kept.size() > 1 && goesOn(kept.back(), kept.front())) {
                kept.front() = Segment::line(kept.back().start(), kept.front().end());
                kept.pop_back();
            }
            all.push_back(*Contour::fromSegments(std::move(kept), true));
        }
        return all;
    }

private:
    // The boundary has the region on its left.
    Vec2 outwards(Vec2 along) const { return perpendicular(along) * -m_side; }

    // Positive if the corner opens on the side the edges move to. Half a turn always does: then
    // either the piece is wanted, or the region covers it already.
    double turn(Vec2 from, Vec2 to) const {
        const double angle = std::atan2(cross(from, to), dot(from, to)) * m_side;
        return isHalfTurn(angle) ? std::numbers::pi : angle;
    }
    bool isHalfTurn(double angle) const {
        return (std::numbers::pi - std::abs(angle)) * m_distance < tol::kSamePoint;
    }

    void addPiece(ContourBuilder& piece) { addCounterClockwise(m_pieces, piece.close()); }

    void addEdge(const Segment& edge) {
        if (edge.kind() == Segment::Kind::Line)
            return addLineBand(edge.start(), edge.end());
        if (edge.kind() == Segment::Kind::Arc)
            return addArcBand(edge);
        // Finer where the edge moves by little, but not so fine that rounding shows.
        const double most = m_corners == OffsetCorners::Bevel ? kCurveBesideBevel : tol::kCurve;
        const double tolerance = std::clamp(m_distance / 4.0, 10.0 * tol::kSamePoint, most);
        // Reaching back over the curve, or slivers would stay between it and its arcs.
        const double back = 2.0 * tolerance;
        Vec2 along = edge.startDirection();
        const Contour arcs = fitArcs(*Contour::fromSegments({edge}, false), tolerance);
        for (const Segment& piece : arcs.segments()) {
            if (geom::distance(piece.start(), piece.end()) < tol::kSamePoint)
                continue;
            addRound(piece.start(), along, piece.startDirection());
            if (piece.kind() == Segment::Kind::Line)
                addLineBand(piece.start(), piece.end(), back);
            else
                addPartOfCurve(piece, back);
            along = piece.endDirection();
        }
        addRound(edge.end(), along, edge.endDirection());
    }

    bool reachesBeyondCentre(const Segment& arc) const {
        return arc.kind() == Segment::Kind::Arc && (arc.bulge() > 0.0) != (m_side > 0.0) &&
               m_distance - arc.radius() >= tol::kSamePoint;
    }

    void addLineBand(Vec2 a, Vec2 b, double back = 0.0) {
        const Vec2 side = outwards((b - a) / geom::distance(a, b));
        const Vec2 away = side * m_distance;
        const Vec2 behind = side * -back;
        addPiece(ContourBuilder(a + behind).lineTo(b + behind).lineTo(b + away).lineTo(a + away));
    }

    // The line at right angles to a curve passes over what is beyond the centre of a bend too.
    void addPartOfCurve(const Segment& arc, double back) {
        addArcBand(arc, back);
        if (m_corners == OffsetCorners::Round || !reachesBeyondCentre(arc))
            return;
        const auto [from, to] = fromCentre(arc);
        addPiece(ContourBuilder(arc.centre())
                     .lineTo(arc.start() - from * m_distance)
                     .arcTo(arc.end() - to * m_distance, arc.bulge()));
    }

    void addArcBand(const Segment& arc, double back = 0.0) {
        const double b = arc.bulge();
        if (std::abs(b) > 1.0) {
            const auto [first, second] = arc.split(0.5);
            addArcBand(first, back);
            addArcBand(second, back);
            return;
        }
        const auto [from, to] = fromCentre(arc);
        const bool isGrowing = (b > 0.0) == (m_side > 0.0);
        const double outer = isGrowing ? m_distance : back;
        const double inner = isGrowing ? back : m_distance;
        ContourBuilder band(arc.start() + from * outer);
        band.arcTo(arc.end() + to * outer, b);
        // Beyond the centre another place of the edge is nearer.
        if (arc.radius() - inner >= tol::kSamePoint)
            band.lineTo(arc.end() - to * inner).arcTo(arc.start() - from * inner, -b);
        else
            band.lineTo(arc.centre());
        addPiece(band);
    }

    // What the line at right angles to a curve passes over where the curve turns. Where it turns to
    // the other side, that line has turned back beyond the centre of the bend, and the bands of
    // short lines would leave gaps there. A round cutter does not reach that far beyond the centre.
    void addRound(Vec2 at, Vec2 from, Vec2 to) {
        const double angle = turn(from, to);
        if (m_corners == OffsetCorners::Round && angle <= 0.0)
            return;
        const Vec2 a = at + outwards(from) * m_distance;
        const Vec2 b = at + outwards(to) * m_distance;
        if (geom::distance(a, b) >= tol::kSamePoint)
            addPiece(ContourBuilder(at).lineTo(a).arcTo(b, std::tan(angle / 4.0) * m_side));
    }

    void addCorner(const Segment& before, const Segment& after) {
        const Vec2 at = after.start();
        const Vec2 from = before.endDirection();
        const Vec2 to = after.startDirection();
        if (m_corners == OffsetCorners::Round)
            return addRound(at, from, to);
        const double angle = turn(from, to);
        const Vec2 a = at + outwards(from) * m_distance;
        const Vec2 b = at + outwards(to) * m_distance;
        if (angle <= 0.0 || geom::distance(a, b) < tol::kSamePoint)
            return;
        const double cosHalf = std::cos(angle / 2.0);
        const double sinHalf = std::sin(angle / 2.0);
        if (m_corners == OffsetCorners::Bevel) {
            // Without a height the edges end in one line already.
            if (m_distance * cosHalf >= tol::kSamePoint)
                addPiece(ContourBuilder(at).lineTo(a).lineTo(b));
            return;
        }
        if (isHalfTurn(angle) && !opens(before, after))
            return;
        std::vector<Vec2> outline{a};
        if (cosHalf * kSharpReach >= 1.0) {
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
    bool opens(const Segment& before, const Segment& after) const {
        const Vec2 p = before.pointAt(1.0 - kNearCorner);
        const Vec2 q = after.pointAt(nearestParameter(after, p));
        return cross(before.endDirection(), q - p) * m_side > 0.0;
    }

    bool goesOn(const Segment& a, const Segment& b) const {
        if (a.kind() != Segment::Kind::Line || b.kind() != Segment::Kind::Line ||
            dot(a.end() - a.start(), b.end() - b.start()) <= 0.0 ||
            distanceToChord(a.end(), a.start(), b.end()) > tol::kSamePoint)
            return false;
        // Both can have been moved to something near.
        const double near = 2.0 * tol::kSamePoint;
        const Vec2 at = a.end();
        for (auto joint = std::ranges::lower_bound(m_joints, at.x - near, {}, &Vec2::x);
             joint != m_joints.end() && joint->x <= at.x + near; ++joint)
            if (geom::distance(*joint, at) <= near)
                return true;
        return false;
    }

    double m_side; // 1 out, to the right of the boundary, and -1 in
    double m_distance;
    OffsetCorners m_corners;
    std::vector<Contour> m_pieces;
    std::vector<Vec2> m_joints;
};

} // namespace

std::optional<std::vector<Contour>> offset(const Region& region, double distance,
                                           OffsetCorners corners) {
    if (!std::isfinite(distance))
        return std::nullopt;
    // The boundary of the merged region, not the given contours: an edge inside the
    // region, where two contours overlap, is no boundary and must not cut it back.
    auto merged = mergeOverlaps(region);
    if (!merged || std::abs(distance) < tol::kSamePoint || merged->empty())
        return merged;
    OneSided moved(distance > 0.0 ? OneSided::Side::Out : OneSided::Side::In, std::abs(distance),
                   corners);
    Region swept{{}, FillRule::NonZero};
    for (const Contour& contour : *merged)
        moved.add(contour);
    swept.contours = std::move(moved.pieces());
    const auto tidied = [&](std::optional<std::vector<Contour>> made) {
        return made ? moved.withoutJoints(*made) : made;
    };
    if (distance < 0.0)
        return tidied(combine(BooleanOperation::Difference,
                              Region{*std::move(merged), FillRule::NonZero}, swept));
    // Merged contours wind once around what they cover and holes cancel that, so
    // adding counter-clockwise pieces under NonZero gives the union.
    for (Contour& contour : *merged)
        swept.contours.push_back(std::move(contour));
    return tidied(mergeOverlaps(swept));
}

std::optional<std::vector<Contour>> stroke(const Contour& contour, double distance) {
    if (!std::isfinite(distance) || distance < tol::kSamePoint)
        return std::nullopt;
    Region swept{{}, FillRule::NonZero};
    addSwept(swept.contours, contour, distance);
    return mergeOverlaps(swept);
}

} // namespace hobel::geom
