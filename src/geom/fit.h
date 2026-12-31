// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"
#include "geom/goes_on.h"

#include <optional>

namespace hobel::geom {

// "Within `tolerance`" below means both ways: every point of the result lies
// within `tolerance` of the input and every point of the input within `tolerance`
// of the result. A `tolerance` that is not finite or is at most tol::kSamePoint
// counts as tol::kSamePoint. The start of a contour, open or closed, stays a
// vertex, and segments are never merged across it.

// Runs of line segments with fewer vertices, within `tolerance` of the input:
// a run keeps its ends and, while one lies further than `tolerance` from the
// line between them, the vertex farthest from it, recursively. In a run that goes
// to and fro many times, such as a hatch, it is one at least half as far instead,
// at a corner near the middle of the run, which takes far fewer steps. Arcs, cubics and the
// vertices at their ends are kept. A closed contour of lines also keeps the
// vertex farthest from its start, and keeps at least three vertices if it had
// them. The result may cross itself where the input comes within twice
// `tolerance` of itself.
Contour simplify(const Contour& contour, double tolerance);
// Nothing if goesOn said no.
std::optional<Contour> simplify(const Contour& contour, double tolerance, const GoesOn& goesOn);

// Lines and arcs in place of runs of lines and of cubics, within `tolerance` of
// the input. From the start, each run of line segments becomes one line or one
// arc, whichever covers more segments (the line when equal), and the rest of the
// run is taken the same way. A cubic becomes pairs of arcs that meet with the
// same tangent and keep its end tangents, halved where a pair is not within
// `tolerance` and first at its inflections. For curves the distance is measured
// at 33 points of each new arc and each cubic piece, both ways. Arcs in the
// input are kept; new arcs sweep at most a half turn.
Contour fitArcs(const Contour& contour, double tolerance);
// Nothing if goesOn said no.
std::optional<Contour> fitArcs(const Contour& contour, double tolerance, const GoesOn& goesOn);

} // namespace hobel::geom
