// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <array>
#include <cstdio>

using namespace hobel::geom;
namespace {
Segment trip(Vec2 v) {
    return Segment::cubic(-v, 5 * v, -5 * v, v);
}

// T3(2t-1) traverses [-1,1] on each of the three intervals.
std::size_t pass(double t) {
    return t < .25 ? 0 : t < .75 ? 1 : 2;
}

bool visits(Vec2 v, bool overlap, int mask) {
    const auto a = trip(mask & 1 ? -v : v);
    const Vec2 axis = overlap ? v * .5 : perpendicular(v);
    const auto b = trip(mask & 2 ? -axis : axis);
    const auto hits = mask & 4 ? meetings(b, a) : meetings(a, b);
    // For overlap, each visit on a meets the two ends and two turns
    // of b. For transverse crossings the visits form a 3 by 3 grid.
    std::array<std::array<int, 4>, 3> counts{};
    for (auto m : hits) {
        if (mask & 4)
            std::swap(m.ta, m.tb);
        if (!(distance(a.pointAt(m.ta), b.pointAt(m.tb)) <= tol::kSamePoint))
            return false;
        std::size_t col = pass(m.tb);
        if (overlap) {
            if (m.tb == 0)
                col = 0;
            else if (m.tb == 1)
                col = 3;
            else if (distance(b.pointAt(m.tb), b.pointAt(.25)) <= tol::kSamePoint)
                col = 1;
            else if (distance(b.pointAt(m.tb), b.pointAt(.75)) <= tol::kSamePoint)
                col = 2;
            else
                return false;
        }
        ++counts[pass(m.ta)][col];
    }
    for (auto row : counts)
        if (row != std::array{1, 1, 1, overlap ? 1 : 0})
            return false;
    return true;
}
} // namespace

int main() {
    int failures = 0;
    for (Vec2 v : {Vec2{1, 0}, Vec2{3, 4}})
        for (bool overlap : {false, true})
            for (int mask = 0; mask < 8; ++mask)
                if (!visits(v, overlap, mask)) {
                    ++failures;
                    std::printf("axis %.0f %.0f, %s, mask %d failed\n", v.x, v.y,
                                overlap ? "overlap" : "crossing", mask);
                }
    for (int j = 1; j <= 512; ++j) {
        constexpr double h = 0x1p-10;
        const double u = j * 0x1p-19;
        const auto c = Segment::cubic({-8192, -3 * h}, {8192, -h}, {-8192, h}, {8192, 3 * h});
        const Vec2 p{8192 * u * u * u, 3 * h * u};
        for (auto s : {c, c.reversed()})
            if (!(distance(s.pointAt(nearestParameter(s, p)), p) <= tol::kSamePoint))
                ++failures;
    }
    std::printf("1056 checks, %d failures\n", failures);
    return failures != 0;
}
