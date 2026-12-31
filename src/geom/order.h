// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/vec2.h"

#include <cstddef>
#include <vector>

namespace hobel::geom {

// The rank of each value by size, from 0. A value no farther than tol::kSamePoint from the next
// smaller one has the same rank, so that the last digit does not put equal ones in an order.
std::vector<std::size_t> ranksOf(const std::vector<double>& values);

// Further left, or as far left and lower.
bool isFurtherLeft(Vec2 a, Vec2 b);

} // namespace hobel::geom
