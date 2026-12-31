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
// there are longer than eight times that radius, or the edges go on smoothly there, as at the
// end of a long thin ellipse or of a narrow slot. A contour that fits into eight times that radius
// has no sharp corners, only round ones: a hook that crosses the next edge encloses such a speck.
//
// Known limit: a corner that is not round can be off by more than tol::kCurve beside a cubic of a
// few thousandths of a millimetre with irregular handles, and where the radius of a cubic dips for
// a very short stretch. By about 0.02 mm as a rule, and 0.18 mm in the worst case that was found.
//
// What of the region is narrower than tol::kSamePoint counts as nothing and gets no outline.
//
// A distance smaller than tol::kSamePoint only merges overlaps. Empty if shrinking
// leaves nothing. Nothing if a contour is open, distance is not
// finite, or the result would reach beyond what combine() can tell apart, or if `goesOn`
// stops the work.
std::optional<std::vector<Contour>> offset(const Region& region, double distance,
                                           OffsetCorners corners = OffsetCorners::Round,
                                           const GoesOn& goesOn = {});

// The sides of an open contour, seen along it from its start to its end.
enum class LineSide { Left, Right };

// The open contour moved to one side by distance, above 0, along the same way as it was drawn. What
// is nearer to another place of the contour is left out, so that nothing crosses: the result can be
// in several parts, or empty. With other corners than round ones these are as for offset(), and
// only they can be nearer or farther than distance. It ends at right angles to the ends of the
// contour, or where it comes within distance of one of them. A part that goes round and meets
// itself is closed. Where the contour runs back exactly on itself, both sides go round that place
// in an arc, with all corners. A handle of a cubic up to tol::kJoinGap long counts as none at an
// end or a corner if the cubic goes on another way: the result would show a hook that nobody can
// see. For the same reason pieces that all lie within tol::kJoinGap are left out beside plainly
// longer ones if they go out and back, or at an end of the contour another way.
//
// Cubics and corners are followed as offset() does. Parts shorter than tol::kCurve are left out,
// and open ones shorter than tol::kJoinGap if there is a longer one.
// Far smaller distances than that can leave many tiny parts beside curves.
//
// Nothing if the contour is closed, distance is not finite or smaller than tol::kSamePoint, or as
// for offset().
std::optional<std::vector<Contour>> parallel(const Contour& line, double distance, LineSide side,
                                             OffsetCorners corners = OffsetCorners::Round,
                                             const GoesOn& goesOn = {});

enum class LineEnds {
    Round, // a half circle around the end
    Flat   // at right angles to the contour, through its end
};

// What open contours pass over together when they move to both sides by distance. The result is as
// for offset(). Nothing as for parallel().
std::optional<std::vector<Contour>> outlineOf(const std::vector<Contour>& lines, double distance,
                                              OffsetCorners corners = OffsetCorners::Round,
                                              LineEnds ends = LineEnds::Round,
                                              const GoesOn& goesOn = {});

// The points within distance of the contour, open or closed, as a round cutter of
// that radius covers them with its centre on the contour. Ends are round.
//
// Nothing if distance is not finite or smaller than tol::kSamePoint, or as for
// offset().
std::optional<std::vector<Contour>> stroke(const Contour& contour, double distance);

} // namespace hobel::geom
