// SPDX-License-Identifier: EUPL-1.2
#include "geom/offset.h"

#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace hobel::geom {

namespace {

// tan(180° / 4): the bulge of a half circle.
constexpr double kHalfTurn = 1.0;

// Cubics are halved until their control points lie within tol::kCurve of the chord,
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
    // The directions away from the centre at both ends, from the chord and the bulge.
    // The centre of a nearly flat arc is too far away to tell them.
    const Vec2 middle = perpendicular(chord / length(chord)) * (b > 0.0 ? -1.0 : 1.0);
    const double cosHalf = (1.0 - b * b) / (1.0 + b * b); // of half the sweep
    const double sinHalf = 2.0 * b / (1.0 + b * b);
    const Vec2 from = middle * cosHalf - perpendicular(middle) * sinHalf;
    const Vec2 to = middle * cosHalf + perpendicular(middle) * sinHalf;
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

void addCubic(std::vector<Contour>& pieces, const Segment& cubic, double radius, int depth) {
    const bool flat =
        std::max(distanceToChord(cubic.control1(), cubic.start(), cubic.end()),
                 distanceToChord(cubic.control2(), cubic.start(), cubic.end())) <= tol::kCurve;
    if (flat || depth >= kDeepestSplit) {
        addLine(pieces, cubic.start(), cubic.end(), radius);
        return;
    }
    const auto [first, second] = cubic.split(0.5);
    addCubic(pieces, first, radius, depth + 1);
    addCubic(pieces, second, radius, depth + 1);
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
            addCubic(pieces, segment, radius, 0);
            break;
        }
    }
}

} // namespace

std::optional<std::vector<Contour>> offset(const Region& region, double distance) {
    if (!std::isfinite(distance))
        return std::nullopt;
    // The boundary of the merged region, not the given contours: an edge inside the
    // region, where two contours overlap, is no boundary and must not cut it back.
    auto merged = mergeOverlaps(region);
    if (!merged || std::abs(distance) < tol::kSamePoint || merged->empty())
        return merged;
    Region swept{{}, FillRule::NonZero};
    for (const Contour& contour : *merged)
        addSwept(swept.contours, contour, std::abs(distance));
    if (distance < 0.0)
        return combine(BooleanOperation::Difference, Region{*std::move(merged), FillRule::NonZero},
                       swept);
    // Merged contours wind once around what they cover and holes cancel that, so
    // adding counter-clockwise pieces under NonZero gives the union.
    for (Contour& contour : *merged)
        swept.contours.push_back(std::move(contour));
    return mergeOverlaps(swept);
}

std::optional<std::vector<Contour>> stroke(const Contour& contour, double distance) {
    if (!std::isfinite(distance) || distance < tol::kSamePoint)
        return std::nullopt;
    Region swept{{}, FillRule::NonZero};
    addSwept(swept.contours, contour, distance);
    return mergeOverlaps(swept);
}

} // namespace hobel::geom
