// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/segment.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace hobel::geom {

// A B-spline curve as other programs write it, rational (NURBS) if it has weights.
struct BSpline {
    int degree = 3; // 1 to 25
    std::vector<Vec2> points;
    std::vector<double> weights; // one for each point and above 0, or none
    std::vector<double> knots;   // points + degree + 1 of them, none smaller than the one before
};

// The curve between the first and the last knot that count, knots[degree] and
// knots[points.size()], so splines whose ends are not on their first and last point
// work too. Each segment starts exactly where the one before ends.
//
// Exact up to degree 3 without weights. Anything else becomes cubics within tol::kCurve, or
// arcs where a curve with weights is one. Straight pieces become lines.
//
// Nothing if the spline is not as described above, if a number is not finite, or if the
// curve has a gap, which it may have at a knot repeated more than `degree` times. Also
// nothing if it takes more than `most` segments, so that a file cannot use up the memory.
std::optional<std::vector<Segment>> segmentsOf(const BSpline& spline, std::size_t most);

// How a smooth curve through given values goes on at each of them, for one coordinate: the
// first derivatives of the cubic spline whose second derivative has no jumps. steps[i] is the
// distance of the parameter from values[i] to values[i + 1], and has to be above 0. At an
// end without a direction the curve runs out straight (its second derivative is 0).
std::vector<double> slopesThrough(const std::vector<double>& values,
                                  const std::vector<double>& steps, std::optional<double> first,
                                  std::optional<double> last);
// The same for a closed curve: steps has one more, from the last value back to the first.
std::vector<double> slopesAround(const std::vector<double>& values,
                                 const std::vector<double>& steps);

} // namespace hobel::geom
