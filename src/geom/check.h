// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"
#include "geom/tolerance.h"

#include <cstddef>
#include <functional>
#include <vector>

namespace hobel::geom {

// What to look at before a drawing is cut. Nothing is changed.
enum class Flaw {
    Open,         // a contour that is not closed
    Gap,          // two ends of open contours that touch or nearly touch
    Duplicate,    // two contours that are the same, wherever and whichever way they start
    Overlap,      // a contour that runs along another one or itself for some way
    SelfCrossing, // a contour that crosses or touches itself
    TinySegments, // segments shorter than CheckOptions::smallest
};

struct Finding {
    Flaw flaw = Flaw::Open;
    // Positions in the list of contours. The same twice where only one is concerned.
    std::size_t first = 0;
    std::size_t second = 0;
    // Open: where it starts. Gap: an end of `first`. Duplicate: where `first` starts.
    // Overlap: the middle of the longest stretch. Otherwise the first place along `first`.
    Vec2 at;
    // Open and Gap: how far the two ends are apart. Overlap: the length of all stretches.
    // TinySegments: the length of the shortest.
    double size = 0.0;
    // SelfCrossing: the places. TinySegments: the segments. Otherwise 1.
    std::size_t count = 1;
};

struct CheckOptions {
    double gap = tol::kJoinGap;
    double smallest = tol::kJoinGap;
    // Looking for these two is what takes long.
    bool overlapsAndCrossings = true;
    // Pairs of segments that are near each other. A drawing with more is not cut any better
    // for knowing all of them, and going on could take hours.
    std::size_t mostPairs = 5'000'000;
    // Crossings and overlaps kept while looking, which is what takes memory.
    std::size_t mostKept = 1'000'000;
};

struct CheckReport {
    std::vector<Finding> findings; // by flaw, then by contour
    // False if a limit was reached or goesOn() said no. What was found until then is right. After
    // a no, overlaps and crossings are left out or not all there.
    bool isComplete = true;
};

// Contours count as the same, and as running along each other, up to tol::kCurve apart.
// A duplicate is reported with the first contour it is the same as. What crosses or overlaps is
// then only told of that one. An overlap has to be longer than tol::kJoinGap in one stretch
// that hangs together: segments as short as the tolerance are close to each other anyway.
// goesOn(part) is asked now and then, with the part that is done.
CheckReport check(const std::vector<const Contour*>& contours, const CheckOptions& options,
                  const std::function<bool(double)>& goesOn);

} // namespace hobel::geom
