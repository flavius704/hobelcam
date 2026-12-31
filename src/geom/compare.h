// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/tolerance.h"
#include "geom/vec2.h"

#include <algorithm>
#include <cmath>

// The one place that decides when two numbers count as equal, "at most" or "less than".
//
// What is equal in a drawing differs in the last digit once it was worked out, and which side it
// falls on is chance: another computer, another system or the same shape a little further along
// gives the other answer. So lengths and angles that were worked out are never compared with ==,
// <, <=, > or >=, but with these. The source rules refuse the others where they can tell.
//
// What a limit means, everywhere in the program:
//   "at most 0.1", "up to 0.1" and "at least 0.1" include 0.1,
//   "less than 6.35", "smaller than 6.35" and "more than 6.35" do not include 6.35,
// and a number no farther from the limit than the tolerance is the limit. tolerance.h has every
// tolerance with the reason for its size.
namespace hobel::geom {

// ---- Lengths and coordinates, in millimetres. Another tolerance is one of tolerance.h.
// On the sheet: sizes that a matrix still enlarges are compared as a share of each other.

inline bool isSame(double a, double b, double tolerance = tol::kSamePoint) {
    return std::abs(a - b) <= tolerance;
}

inline bool isSame(Vec2 a, Vec2 b, double tolerance = tol::kSamePoint) {
    return distance(a, b) <= tolerance;
}

// The largest number that still counts as this limit, for searches that need a number.
constexpr double upTo(double limit, double tolerance = tol::kSamePoint) {
    return limit + tolerance;
}
// The smallest one.
constexpr double downTo(double limit, double tolerance = tol::kSamePoint) {
    return limit - tolerance;
}

// With the limit itself.
constexpr bool isAtMost(double value, double limit, double tolerance = tol::kSamePoint) {
    return value <= upTo(limit, tolerance);
}
constexpr bool isAtLeast(double value, double limit, double tolerance = tol::kSamePoint) {
    return value >= downTo(limit, tolerance);
}

// Without the limit itself.
constexpr bool isLess(double value, double limit, double tolerance = tol::kSamePoint) {
    return value < downTo(limit, tolerance);
}
constexpr bool isMore(double value, double limit, double tolerance = tol::kSamePoint) {
    return value > upTo(limit, tolerance);
}

// No length at all: too short to be told from one point.
constexpr bool isNothing(double length, double tolerance = tol::kSamePoint) {
    return length <= tolerance;
}
// The opposite, but what is not a number is neither: a check of what somebody gave asks for
// something and so refuses it.
constexpr bool isSomething(double length, double tolerance = tol::kSamePoint) {
    return length > tolerance;
}

// For sums of which the least is looked for, as when two ways round a part are compared. Each sum
// is rounded before it goes on, so that sums of the same lengths are exactly the same in whatever
// order they were added, and the choice between equal ones follows from the order they come in.
inline double evenly(double sum) {
    return std::round(sum / tol::kEvenStep) * tol::kEvenStep;
}

// ---- Boxes

// On the edge counts as inside.
constexpr bool isInside(Vec2 p, const Bounds& box, double tolerance = tol::kSamePoint) {
    return isAtLeast(p.x, box.min.x, tolerance) && isAtMost(p.x, box.max.x, tolerance) &&
           isAtLeast(p.y, box.min.y, tolerance) && isAtMost(p.y, box.max.y, tolerance);
}
constexpr bool isInside(const Bounds& inner, const Bounds& outer,
                        double tolerance = tol::kSamePoint) {
    return isInside(inner.min, outer, tolerance) && isInside(inner.max, outer, tolerance);
}
// Whether nothing in one can touch anything in the other. Boxes that only touch are not apart.
constexpr bool areApart(const Bounds& a, const Bounds& b, double tolerance = tol::kSamePoint) {
    return isMore(b.min.x, a.max.x, tolerance) || isMore(a.min.x, b.max.x, tolerance) ||
           isMore(b.min.y, a.max.y, tolerance) || isMore(a.min.y, b.max.y, tolerance);
}

// ---- Angles, in radians

inline bool isSameAngle(double a, double b) {
    return isSame(a, b, tol::kSameAngle);
}
constexpr bool isAngleAtMost(double angle, double limit) {
    return isAtMost(angle, limit, tol::kSameAngle);
}
constexpr bool isAngleMore(double angle, double limit) {
    return isMore(angle, limit, tol::kSameAngle);
}

// How many parts an angle is cut into if each may be at most `most`. A quarter turn is one quarter,
// whatever its last digit.
inline int partsOfAngle(double angle, double most) {
    return std::max(1, static_cast<int>(std::ceil((angle - tol::kSameAngle) / most)));
}

// ---- To the last digit. Only for two cases, and never to choose between things that can be equal
// in a drawing:
//   numbers that were set and not worked out, such as the ends 0 and 1 of a segment, or a 0 that
//   must not be divided by,
//   steps of a calculation where both answers lead to the same result, such as the best of many
//   places that are all right, or a box that is looked at once more.

constexpr bool isExactly(double a, double b) {
    return a <= b && a >= b;
}
// Whether one piece starts just where the last one ended: the point was taken over.
constexpr bool isExactly(Vec2 a, Vec2 b) {
    return a == b;
}
constexpr bool isExactlyLess(double a, double b) {
    return a < b;
}
constexpr bool isExactlyAtMost(double a, double b) {
    return a <= b;
}

} // namespace hobel::geom
