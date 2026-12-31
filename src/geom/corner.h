// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"
#include "geom/goes_on.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace hobel::geom {

// A side of a contour, looking along its direction of travel.
enum class Side { Left, Right };

// The turn from the segment before a vertex to the one after it, in radians, to the left if
// positive. Vertex i is where segment i starts. 0 at the ends of an open contour.
double turnAt(const Contour& contour, std::size_t vertex);

// In degrees. What the commands take if nobody says otherwise, for all who show what they do.
// This leaves out the many flat corners of a curve drawn with short lines. At 140 degrees the
// cutter leaves less than 7 % of its radius standing in the corner.
inline constexpr double kUsualLargestAngle = 140.0;
// Of a T-bone's corner from 90.
inline constexpr double kUsualDeviation = 5.0;
// Below 180, and what is flatter than this is no corner.
inline constexpr double kFlattestCorner = 179.0;

struct CornerOptions {
    // Where the cutter runs. It cannot reach a corner whose angle on its own side is
    // below 180 degrees: a convex corner when it cuts inside, a concave one outside.
    Side cutter = Side::Left;
    // Cutter radius with any clearance added. Must be above tol::kSamePoint.
    double radius = 0.0;
    // Only corners whose angle on the cutter's side is at most this many radians, or above it by
    // no more than tol::kSameAngle.
    // Must be below pi.
    double largestAngle = 0.0;
    // Vertex i is where segment i starts. Empty: every corner the cutter cannot reach.
    std::vector<std::size_t> vertices;
};

enum class CornerResult {
    Treated,
    // A chosen vertex that does not exist or is an end of an open contour.
    NoCorner,
    // A chosen vertex the cutter reaches, or whose angle is above the limit.
    Reachable,
    // The cut would reach past the far end of an edge, or into the next corner's cut.
    // When two cuts compete the corner further left keeps its cut, then the lower one.
    EdgeTooShort,
    // The cut would meet another part of the contour, or another corner's cut, or nothing
    // would be left of the contour. Fillet and chamfer: or another part of a closed contour passes
    // through the corner that would be cut off, further than twice tol::kCurve from its tips and
    // from the cut, or the two edges cross each other there. A part that runs exactly along both
    // edges all the way is not found.
    CutsContour,
    // T-bone only: the angle is further from 90 degrees than allowed.
    NotRightAngle,
    // Fillet only: no arc of that radius touches both edges near the corner, for
    // example inside an arc edge smaller than the radius.
    NoFit,
};

struct CornerReport {
    std::size_t vertex = 0;
    CornerResult result = CornerResult::Treated;
    friend bool operator==(const CornerReport&, const CornerReport&) = default;
};

// If `goesOn` stops the work, it is the contour as it was, and no corners.
struct CornerOutcome {
    // Same direction as the input. A closed contour starts where it did, unless
    // vertex 0 was treated: then it starts with the cut there.
    Contour contour;
    // Every corner looked at, and every chosen vertex, by vertex.
    std::vector<CornerReport> corners;
};

// The cutter centre moves along the bisector of the two edge
// directions until it is `radius` from the corner, and the contour takes in the disc
// it cuts there. Below 90 degrees it also takes in the slot the cutter sweeps on the
// way, from where its disc first touches both edges. Nothing is united: a corner
// whose cut would meet anything but its own two edges is skipped and reported.
CornerOutcome dogbone(const Contour& contour, const CornerOptions& options,
                      const GoesOn& goesOn = {});

// Which edge of a corner carries the T-bone's centre. When both edges are as long,
// or as horizontal, the centre that lies further left wins, then the lower one. An
// edge too short to hold the centre loses a tie.
enum class TboneEdge { Longer, Shorter, Horizontal, Vertical };

// The cutter centre lies on one edge, `radius` from the corner, measured in a
// straight line. Corners further than largestDeviation radians from a right angle
// are skipped with NotRightAngle. With `near` it is the edge nearer to that point that
// carries the centre, and `edge` says nothing. Of a contour of one segment, the halves of that
// are the two edges.
CornerOutcome tbone(const Contour& contour, const CornerOptions& options, TboneEdge edge,
                    double largestDeviation, std::optional<Vec2> near = {},
                    const GoesOn& goesOn = {});

// Rounds corners with an arc of `radius` that touches both edges on the inner side
// of the turn, convex and concave corners alike, and cuts the edges back to where
// it touches them. A vertex is a corner if this would move it by more than
// tol::kSamePoint were its edges straight, so only the bend at the vertex counts; a
// chosen vertex that is smoother is reported as NoCorner. An edge may be used up
// exactly, which makes the round end of a slat. Vertex
// i is where segment i starts; empty `vertices` means every corner that turns by more than
// tol::kSmooth: a smooth join whose numbers were rounded turns a little, and nobody means it.
// When two corners compete for an edge the one further left keeps its arc, then the lower
// one. radius must be above tol::kSamePoint.
CornerOutcome fillet(const Contour& contour, double radius,
                     const std::vector<std::size_t>& vertices, const GoesOn& goesOn = {});

// Cuts corners with a line between the points `distance` from the corner on both
// edges, measured in a straight line, the first such point going away from it.
// Otherwise as fillet().
CornerOutcome chamfer(const Contour& contour, double distance,
                      const std::vector<std::size_t>& vertices, const GoesOn& goesOn = {});

} // namespace hobel::geom
