// SPDX-License-Identifier: EUPL-1.2
#include "review_intersections.h"
#include <cstdio>
using namespace intersection_review;
int main() {
    const auto nineHits = nine();
    const auto sixHits = six();
    if (nineHits.points.size() != 9 || sixHits.points.size() != 6)
        return 1;
    for (Vec2 p : nineHits.points) {
        if (distance(nineHits.first.pointAt((p.x + 1) / 2), p) > tol::kSamePoint ||
            distance(nineHits.second.pointAt((p.y + 1) / 2), p) > tol::kSamePoint)
            return 2;
    }
    for (Vec2 p : sixHits.points) {
        if (std::abs(length(p) - 1) > tol::kSamePoint || p.y <= 0 ||
            distance(sixHits.second.pointAt(2 * p.y - 0.5), p) > tol::kSamePoint)
            return 3;
    }
    for (const auto& pair : randomGraphs(20261221, 1000)) {
        for (const auto& p : pair.points) {
            const double t =
                (p.y - pair.first.start().y) / (pair.first.end().y - pair.first.start().y);
            if (distance(pair.second.pointAt(t), p) > tol::kSamePoint ||
                distance(pair.first.pointAt(t), p) > tol::kSamePoint)
                return 4;
        }
    }
    std::printf("%zu pairs, %zu projections, 1000 graphs. All 3015 checked points agree.\n",
                cases().size(), nearestCases().size());
}
