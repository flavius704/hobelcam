// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
using namespace hobel::geom;
using Controls = std::array<double, 4>;

// The derivative divided by three is a quadratic. Only simple
// interior roots split the traversal into separate monotone passes.
std::vector<double> stops(Controls x) {
    const double a = x[3] - 3 * x[2] + 3 * x[1] - x[0], b = 2 * (x[0] - 2 * x[1] + x[2]),
                 c = x[1] - x[0];
    const double d = b * b - 4 * a * c;
    std::vector<double> out{x[0]};
    const auto turn = [&](double t) {
        if (t > 0 && t < 1) {
            const double u = 1 - t;
            out.push_back(x[0] * u * u * u + 3 * t * u * (x[1] * u + x[2] * t) + x[3] * t * t * t);
        }
    };
    if (a == 0) {
        if (b != 0)
            turn(-c / b);
    } else if (d > 0) {
        const double mid = -b / (2 * a), half = std::sqrt(d) / (2 * std::abs(a));
        turn(mid - half);
        turn(mid + half);
    }
    out.push_back(x[3]);
    return out;
}

// Clip each pass to the line interval. A shared endpoint of
// adjacent passes is one parameter pair, not two.
std::vector<double> clipped(Controls x, double lo, double hi) {
    auto xs = stops(x);
    std::vector<double> want;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        if (xs[i] >= lo && xs[i] <= hi)
            want.push_back(xs[i]);
        if (i == 0)
            continue;
        for (double edge : {lo, hi})
            if (edge > std::min(xs[i - 1], xs[i]) && edge < std::max(xs[i - 1], xs[i]))
                want.push_back(edge);
    }
    std::sort(want.begin(), want.end());
    return want;
}

bool check(Controls x, double low, double high, int mask) {
    const Vec2 direction{3, 4};
    const auto p = [&](double u) { return Vec2{32, -64} + direction * u; };
    const auto c = Segment::cubic(p(x[0]), p(x[1]), p(x[2]), p(x[3]));
    const auto line = Segment::line(p(low), p(high));
    auto a = (mask & 1) ? c.reversed() : c, b = (mask & 2) ? line.reversed() : line;
    if (mask & 4)
        std::swap(a, b);
    auto hits = meetings(a, b);
    const auto want = clipped(x, low, high);
    if (want.size() != hits.size())
        return false;
    std::sort(hits.begin(), hits.end(), [](auto u, auto v) { return u.point.x < v.point.x; });
    for (std::size_t i = 0; i < want.size(); ++i) {
        if (!(distance(a.pointAt(hits[i].ta), p(want[i])) <= tol::kSamePoint &&
              distance(b.pointAt(hits[i].tb), p(want[i])) <= tol::kSamePoint))
            return false;
    }
    return true;
}
} // namespace

int main() {
    const auto start = std::chrono::steady_clock::now();
    int failed = 0, total = 0;
    for (Controls x : {Controls{0, 1.5, 0, .2}, Controls{-1, 5, -5, 1}, Controls{-1, 1, -1, 1},
                       Controls{-2, 3, 2, -1}, Controls{0, 0, 1, -2}, Controls{1, -3, 4, 0}})
        for (auto bounds :
             {std::pair{-4., 4.}, std::pair{-.125, .25}, std::pair{0., 1.}, std::pair{.5, 1.5}})
            for (int mask = 0; mask < 8; ++mask) {
                ++total;
                if (!check(x, bounds.first, bounds.second, mask)) {
                    ++failed;
                    std::printf("failed %.4g %.4g %.4g %.4g on [%.4g,%.4g] order %d\n", x[0], x[1],
                                x[2], x[3], bounds.first, bounds.second, mask);
                }
            }
    std::printf("%d checks, %d failures, %.3f ms\n", total, failed,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                    .count());
    return failed != 0;
}
