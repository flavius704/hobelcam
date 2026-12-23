// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

namespace hobel::geom {

struct DoubledOptions {
    // Leave a contour alone unless all of it lies on others.
    bool wholeOnly = false;
    // Pairs of segments that are near each other, as in CheckOptions.
    std::size_t mostPairs = 5'000'000;
};

// What a contour lost.
struct DoubledCut {
    std::size_t contour = 0;
    // The middle of the longest stretch, or the start of a contour that is gone.
    Vec2 at;
    double length = 0.0; // of all stretches
};

struct DoubledOutcome {
    // For each contour what is left of it: nothing if it did not change, and no contours if
    // it is gone.
    std::vector<std::optional<std::vector<Contour>>> contours;
    std::vector<DoubledCut> cuts; // by contour
    // False if the limit was reached or goesOn() said no. Then nothing above is of use.
    bool isComplete = true;
};

// Removes what is there twice, so that a machine cuts it once. Lines count as one up to
// tol::kCurve apart. Of contours that are the same, as geom::check() has it, the first stays.
// Of others that run along each other, a closed one stays before an open one, then the longer,
// then the first. The other one loses that stretch, falls into pieces there, and is open. One
// that runs along itself keeps the first of the two, and stays in one piece where only a way back
// and forth is gone.
// A stretch up to tol::kJoinGap long is not worth a cut and stays doubled, and no piece as short
// as that is left over.
// goesOn(part) is asked now and then, with the part that is done.
DoubledOutcome removeDoubled(const std::vector<const Contour*>& contours,
                             const DoubledOptions& options,
                             const std::function<bool(double)>& goesOn);

} // namespace hobel::geom
