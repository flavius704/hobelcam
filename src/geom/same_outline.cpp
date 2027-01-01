// SPDX-License-Identifier: EUPL-1.2
#include "geom/same_outline.h"

#include "geom/compare.h"
#include "geom/tolerance.h"
#include "geom/track.h"

#include <algorithm>

namespace hobel::geom {

namespace {

// Whether the ends and middles of the segments of `contour`, which `own` leads along, are where
// the other contour is after the same way.
bool follows(const Contour& contour, const Track& own, const Track& other) {
    double way = 0.0;
    const auto isThere = [&](double at) {
        return isSame(own.at(at).point, other.at(at).point, tol::kCurve);
    };
    return isThere(0.0) && std::ranges::all_of(contour.segments(), [&](const Segment& segment) {
               const double length = segment.length();
               const double middle = way + 0.5 * length;
               way += length;
               return isThere(middle) && isThere(way);
           });
}

bool isSameContour(const Contour& a, const Contour& b) {
    if (a.closed() != b.closed())
        return false;
    const Track alongA(a);
    const Track alongB(b);
    if (!isSame(alongA.length(), alongB.length(), tol::kCurve))
        return false;
    // One that is a single point has no places.
    if (!isSomething(alongA.length(), 0.0) || !isSomething(alongB.length(), 0.0))
        return isSame(a.start(), b.start(), tol::kCurve);
    return follows(a, alongA, alongB) && follows(b, alongB, alongA);
}

} // namespace

bool isSameOutline(const std::vector<Contour>& a, const std::vector<Contour>& b) {
    return std::ranges::equal(a, b, isSameContour);
}

} // namespace hobel::geom
