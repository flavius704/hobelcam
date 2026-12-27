// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"
#include "geom/goes_on.h"

#include <optional>
#include <vector>

namespace hobel::geom {

// Which points a set of contours covers, from how often they wind around the point.
// Documents use EvenOdd, fonts NonZero.
enum class FillRule { EvenOdd, NonZero };

enum class BooleanOperation { Union, Intersection, Difference };

struct Region {
    std::vector<Contour> contours;
    FillRule rule = FillRule::EvenOdd;
};

// The area covered by a and/or/without b.
//
// The result means the same under both fill rules: no contour crosses itself or
// another one. They can touch in points. Outer contours run counter-clockwise, holes
// clockwise. Segments that nothing cuts come back exactly as they were, and what is
// left of a cut one is of the same kind. Where edges of both lie within
// tol::kSamePoint of each other only one is kept. Everything narrower than about that
// disappears.
//
// Nothing if a contour is open, if coordinates are so large that they cannot be told
// apart at tol::kSamePoint, or if the parts found do not form closed contours. The
// last one is checked, so a wrong shape is not returned. It is known only of drawings with
// sides of one to a few tol::kSamePoint, and there of fewer than one in a thousand.
// Nothing either if `goesOn` stops the work, or if the edges cut each other into more than 3
// million parts, which would need more than about 2 GB of memory.
std::optional<std::vector<Contour>> combine(BooleanOperation operation, const Region& a,
                                            const Region& b, const GoesOn& goesOn = {});

// The same area without overlaps, for example for the outlines of a letter.
std::optional<std::vector<Contour>> mergeOverlaps(const Region& region, const GoesOn& goesOn = {});

} // namespace hobel::geom
