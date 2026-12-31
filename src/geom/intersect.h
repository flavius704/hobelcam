// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/segment.h"

#include <optional>
#include <vector>

namespace hobel::geom {

// Parameter of the point on the segment that is nearest to p.
double nearestParameter(const Segment& segment, Vec2 p);

// A place where two segments meet, with the parameter on each.
struct Meeting {
    double ta = 0.0;
    double tb = 0.0;
    Vec2 point;
};

// Every place where two segments meet, in order along a:
// - where they cross,
// - where an end of one lies on the other. That end has exactly 0 or 1 as its
//   parameter,
// - where they touch without crossing,
// - where they run along each other, only the two ends of the shared stretch.
// Points closer than tol::kSamePoint count as the same, so a gap smaller than that is
// a touch. For a gap within a few percent of it either answer is possible.
// Two crossings with a sliver between them are both reported if the sliver is wider
// than kSamePoint. If it is narrower they can become one touch.
// The point lies exactly on a, unless it is an end of b.
// A cubic that crosses itself is a matter for selfMeeting().
std::vector<Meeting> meetings(const Segment& a, const Segment& b);

// Whether the whole cubic lies on a line, on which it can run back over itself.
bool isOnALine(const Segment& cubic);

// Where a cubic crosses or touches itself, with ta < tb. That can be its own two ends.
// It has one such place at most, and lines and arcs have none. Not reported if the
// curve between the two is no longer than tol::kSamePoint, or if the whole cubic lies
// on a line.
std::optional<Meeting> selfMeeting(const Segment& segment);

} // namespace hobel::geom
