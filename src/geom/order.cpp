// SPDX-License-Identifier: EUPL-1.2
#include "geom/order.h"

#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace hobel::geom {

std::vector<std::size_t> ranksOf(const std::vector<double>& values) {
    std::vector<std::size_t> order(values.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::ranges::stable_sort(order, {}, [&](std::size_t i) { return values[i]; });
    std::vector<std::size_t> ranks(values.size(), 0);
    for (std::size_t k = 1; k < order.size(); ++k) {
        const bool isSame = values[order[k]] - values[order[k - 1]] <= tol::kSamePoint;
        ranks[order[k]] = ranks[order[k - 1]] + (isSame ? 0 : 1);
    }
    return ranks;
}

bool isFurtherLeft(Vec2 a, Vec2 b) {
    return std::abs(a.x - b.x) > tol::kSamePoint ? a.x < b.x : a.y < b.y;
}

} // namespace hobel::geom
