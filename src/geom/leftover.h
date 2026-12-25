// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/contour.h"

#include <optional>
#include <vector>

namespace hobel::geom {

// The part of a sheet that one cut keeps, and that cut: from one edge of the sheet to another,
// straight or with one right angle in it.
struct Leftover {
    Bounds kept;
    std::vector<Vec2> line; // two points or three
};

struct Leftovers {
    // Nothing comes near the sheet, so there is nothing to cut off.
    bool isAllFree = false;
    std::optional<Leftover> straight;
    // Only if it keeps more than the straight one.
    std::optional<Leftover> cornered;
};

// The largest rectangles that a cut keeps of a sheet, no nearer than `distance` to anything of
// `drawn`, measured along X and along Y. So the distance is never less than asked for, but where
// something lies diagonally off the corner of the cut it can be more. Of what hangs over the edge
// only that part counts which is on the sheet or less than `distance` beside it.
// A cut with a corner keeps up to tol::kLeftoverStep less than it could along each side beside
// slanted and round outlines, or tol::kLeftoverShare of the longer side of a very large sheet. A
// straight one is exact, up to tol::kCurve beside a curve that hangs over the edge. Without a
// rectangle that is wider and higher than tol::kLeftoverStep there is none. Of two that are
// equally large, the one whose middle is further right and then further up.
Leftovers leftovers(const std::vector<Contour>& drawn, const Bounds& sheet, double distance);

} // namespace hobel::geom
