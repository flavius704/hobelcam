// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/boolean.h"

#include <optional>
#include <vector>

namespace hobel::geom {

// The region grown by distance if it is positive, shrunk by -distance if it is
// negative: the points at most that far from it, or the points of it at least that
// far from its outside. Corners that grow come out as arcs of radius |distance|,
// as a round cutter leaves them. The result is as combine() gives it: no
// crossings, outer contours counter-clockwise, holes clockwise. Lines stay lines and
// arcs stay arcs. Cubics are followed within tol::kCurve.
//
// A distance smaller than tol::kSamePoint only merges overlaps. Empty if shrinking
// leaves nothing. Nothing if a contour is open, distance is not
// finite, or the result would reach beyond what combine() can tell apart.
std::optional<std::vector<Contour>> offset(const Region& region, double distance);

// The points within distance of the contour, open or closed, as a round cutter of
// that radius covers them with its centre on the contour. Ends are round.
//
// Nothing if distance is not finite or smaller than tol::kSamePoint, or as for
// offset().
std::optional<std::vector<Contour>> stroke(const Contour& contour, double distance);

} // namespace hobel::geom
