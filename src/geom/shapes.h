// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"

#include <optional>

namespace hobel::geom {

// Outlines of the live shapes of docs/hbl-format.md, in their local coordinates.
// Closed ones run counter-clockwise. Each gives nothing for parameters the format
// does not allow, or that are not finite. Angles are degrees counter-clockwise
// from +x; multiples of 90 are exact.

// Starts at the lower left corner or, with round corners, where the lower left
// arc meets the bottom side. Lines and arcs; a radius of at most tol::kSamePoint
// makes sharp corners. Needs width and height above 0 and radius from 0 to half the
// smaller.
std::optional<Contour> rectangleOutline(Vec2 corner, double width, double height, double radius);

// Starts at the right end of the x axis. A circle is two true arcs; any other
// ellipse is cubics. Needs both radii above 0.
// The outline is mapped by `matrix`, and the cubics are within tol::kCurve after that:
// mapping them later would stretch their error too. Two true arcs if `matrix` makes the
// ellipse round.
std::optional<Contour> ellipseOutline(Vec2 centre, double rx, double ry,
                                      const Transform& matrix = {});

// Starts at the vertex at `angle`. Needs a radius above 0 and 3 to 10000 vertices.
std::optional<Contour> polygonOutline(Vec2 centre, double radius, int vertices, double angle);

// Starts at the outer tip at `angle`, with valleys half way between the tips.
// Needs outer > inner > 0 and 3 to 10000 tips.
std::optional<Contour> starOutline(Vec2 centre, double outer, double inner, int tips, double angle);

// An open arc of a circle from `start` over `sweep` degrees, positive for
// counter-clockwise. True arcs, two of them past 180 degrees, or a line for an arc
// flatter than tol::kFlatArc. Needs a radius above 0 and a sweep that is not 0 and
// less than 360 either way.
std::optional<Contour> arcPath(Vec2 centre, double radius, double start, double sweep);

// The unit vector at `degrees`, exact at multiples of 90.
Vec2 directionDegrees(double degrees);

} // namespace hobel::geom
