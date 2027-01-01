// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"

#include <vector>

namespace hobel::geom {

// Whether two outlines are the same as drawn: the same contours in the same order, from the same
// start and in the same direction, nowhere farther apart than tol::kCurve. How each is divided
// into segments doesn't matter, since an ellipse can come from curves that another version made.
bool isSameOutline(const std::vector<Contour>& a, const std::vector<Contour>& b);

} // namespace hobel::geom
