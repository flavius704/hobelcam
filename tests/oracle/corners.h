// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "oracle.h"

// Offsets with round, sharp or bevelled corners, from the definition in
// tasks/M4-19-offset-sides-and-corners.md. Shares no code with src/geom, nor with oracle.cpp.
namespace oracle {
enum class Corners { round, sharp, bevel };
enum class Side { outwards, inwards };
enum class Cover { no, yes, open };

// Whether the definition puts the point into the result. Open where the definition
// allows both, see README.md. inconclusive() of the source gives open everywhere.
Cover covers(const Region& source, double distance, Side side, Corners corners, Point point);

// The contours of the source may touch in points, but not cross or share edges.
// distance is above 0.
Report offsetCorners(const Region& source, double distance, Side side, Corners corners,
                     const Region& result);
} // namespace oracle
