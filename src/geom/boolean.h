// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"
#include "geom/goes_on.h"

#include <cstddef>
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

// Many edges across each other come to very many parts, with about 700 bytes for each. So this
// keeps the work at about 2 GB. Afterwards it says whether that is why there is no result.
struct PartsLimit {
    std::size_t most = 3'000'000;
    // Parts and the places to cut them at, before they are cut. These take little, and many of
    // them can fall together, so that fewer parts come of them.
    std::size_t mostWithCuts = 15'000'000;
    bool isExceeded = false; // set by each call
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
// Nothing either if `goesOn` stops the work, or if the edges cut each other into more parts than
// `limit` allows.
std::optional<std::vector<Contour>> combine(BooleanOperation operation, const Region& a,
                                            const Region& b, const GoesOn& goesOn = {},
                                            PartsLimit* limit = nullptr);

// The same area without overlaps, for example for the outlines of a letter.
std::optional<std::vector<Contour>> mergeOverlaps(const Region& region, const GoesOn& goesOn = {},
                                                  PartsLimit* limit = nullptr);

// The same, and what it leaves out though it is wider than tol::kSamePoint in some place: up to
// about three times that. Each on its own, counter-clockwise what is covered and clockwise a gap in
// it. For what has to keep away from everything that was drawn.
std::optional<std::vector<Contour>>
mergeOverlaps(const Region& region, std::vector<Contour>& slivers, const GoesOn& goesOn = {});

} // namespace hobel::geom
