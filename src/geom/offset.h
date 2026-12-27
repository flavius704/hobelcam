// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/boolean.h"

#include <optional>
#include <vector>

namespace hobel::geom {

// What becomes of a corner that moves away from its two edges: one that points out when the
// region grows, one that points in when it shrinks. At any other corner the moved edges cross.
enum class OffsetCorners {
    Round, // an arc of radius |distance| around the corner
    // The moved edges go straight on until they meet, an arc or a cubic in the direction that it
    // ends in. A point that would be farther than kSharpReach times |distance| from the corner is
    // cut off there, at right angles to the line from the corner to the point.
    Sharp,
    Bevel // a line between the ends of the moved edges
};

// Reached by corners below about 11.5 degrees.
inline constexpr double kSharpReach = 10.0;

// The region grown by distance if it is positive, shrunk by -distance if it is
// negative: the points at most that far from it, or the points of it at least that
// far from its outside. That is as a round cutter leaves it. With other corners it is
// the region with, or without, what each edge sweeps when it moves by |distance| at right
// angles to itself, and a piece at each corner that opens. A cubic sweeps what a line of that
// length at right angles to it passes over, an arc no more than up to its centre. The result is as
// combine() gives it: no crossings, outer contours counter-clockwise, holes clockwise. Lines stay
// lines and arcs stay arcs. Cubics are followed by arcs within tol::kCurve. Where a cubic ends in a
// hook, bent more tightly than what it is followed with (a radius of 0.001 mm), corners are what
// they would be without the hook. It is none if the corner would be larger then and the handles
// there are longer than eight times that radius, or both edges are cubics that go on smoothly, as
// at the end of a long thin ellipse.
//
// Known limit: a corner that is not round can be off by more than tol::kCurve, by about 0.02 mm at
// most as far as was measured, beside a cubic of a few thousandths of a millimetre with irregular
// handles, and where the radius of a cubic dips for a very short stretch.
//
// A distance smaller than tol::kSamePoint only merges overlaps. Empty if shrinking
// leaves nothing. Nothing if a contour is open, distance is not
// finite, or the result would reach beyond what combine() can tell apart.
std::optional<std::vector<Contour>> offset(const Region& region, double distance,
                                           OffsetCorners corners = OffsetCorners::Round);

// The points within distance of the contour, open or closed, as a round cutter of
// that radius covers them with its centre on the contour. Ends are round.
//
// Nothing if distance is not finite or smaller than tol::kSamePoint, or as for
// offset().
std::optional<std::vector<Contour>> stroke(const Contour& contour, double distance);

} // namespace hobel::geom
