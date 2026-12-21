// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/polynomial.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>

namespace {
using namespace hobel::geom;
int checks = 0, failures = 0;

void check(bool ok, const char* name, int mask) {
    ++checks;
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "%s (variant %d)\n", name, mask);
    }
}

template <class Test> void variants(Segment cubic, Segment other, const char* name, Test test) {
    for (int mask = 0; mask < 8; ++mask) {
        auto a = mask & 1 ? cubic.reversed() : cubic;
        auto b = mask & 2 ? other.reversed() : other;
        if (mask & 4)
            std::swap(a, b);
        auto hits = meetings(a, b);
        for (auto& m : hits) {
            if (mask & 4)
                std::swap(m.ta, m.tb);
            if (mask & 1)
                m.ta = 1 - m.ta;
            if (mask & 2)
                m.tb = 1 - m.tb;
        }
        check(test(hits), name, mask);
    }
}

void backtracking() {
    // x=T3(2t-1) has three monotone passes, turning at t=1/4 and
    // t=3/4. Each covers [-1,1]. Check the individual visits, since
    // trimming at one parameter cannot substitute for another.
    const auto c = Segment::cubic({-1, 0}, {5, 0}, {-5, 0}, {1, 0});
    const auto pass = [](double t) -> std::size_t { return t < .25 ? 0 : t < .75 ? 1 : 2; };
    const auto oneEach = [&](Segment other, const char* name) {
        variants(c, other, name, [&](const auto& hits) {
            std::array<int, 3> counts{};
            for (const auto& m : hits) {
                if (!(distance(c.pointAt(m.ta), other.pointAt(m.tb)) <= tol::kSamePoint))
                    return false;
                ++counts[pass(m.ta)];
            }
            return counts == std::array{1, 1, 1};
        });
    };
    oneEach(Segment::line({0, -1}, {0, 1}), "symmetric transverse visits");
    oneEach(Segment::line({.25, -1}, {.25, 1}), "off-centre transverse visits");
    oneEach(Segment::arc({1.25, -1}, {-.75, -1}, 1), "off-centre tangent visits");
    const auto overlap = Segment::line({-.5, 0}, {.5, 0});
    variants(c, overlap, "three separate overlaps", [&](const auto& hits) {
        std::array<int, 3> starts{}, ends{};
        for (const auto& m : hits) {
            if ((m.tb != 0 && m.tb != 1) ||
                distance(c.pointAt(m.ta), overlap.pointAt(m.tb)) > tol::kSamePoint)
                return false;
            ++(m.tb == 0 ? starts : ends)[pass(m.ta)];
        }
        return starts == std::array{1, 1, 1} && ends == starts;
    });
}

void projections() {
    const auto flat = Segment::cubic({2048, 0}, {0, 0}, {0, 0}, {0, 0});
    for (int i = 1; i <= 10; ++i) {
        const double u = std::ldexp(1., -i);
        const Vec2 p{2048 * u * u * u, 0};
        for (const auto& c : {flat, flat.reversed()})
            check(distance(c.pointAt(nearestParameter(c, p)), p) <= tol::kSamePoint,
                  "flat endpoint", i);
    }
    // With u=2t-1 the curve is (8192u^3,3hu). Both coordinates of the
    // query are exact binary fractions. For h>0 speed is strictly positive.
    constexpr double s = 8192;
    for (int j : {335, 382}) {
        const double h = j == 335 ? 0. : 0x1p-10;
        const double u = j * 0x1p-19;
        const auto c = Segment::cubic({-s, -3 * h}, {s, -h}, {-s, h}, {s, 3 * h});
        const Vec2 p{s * u * u * u, 3 * h * u};
        for (const auto& curve : {c, c.reversed()}) {
            const double t = nearestParameter(curve, p);
            const double err = distance(p, curve.pointAt(t));
            if (err > tol::kSamePoint)
                std::fprintf(stderr, "j=%d t=%.17g residual %.12g mm\n", j, t, err);
            check(err <= tol::kSamePoint, "interior projection", j);
        }
        if (h == 0) {
            const auto part = Segment::line(p, {1, 0});
            variants(c, part, "monotone overlap at slow interior", [&](const auto& hits) {
                if (hits.size() != 2)
                    return false;
                for (double end : {0., 1.})
                    if (std::none_of(hits.begin(), hits.end(), [&](const Meeting& m) {
                            return m.tb == end &&
                                   distance(c.pointAt(m.ta), part.pointAt(end)) <= tol::kSamePoint;
                        }))
                        return false;
                return true;
            });
        }
    }
}

void shallow() {
    const auto c = Segment::cubic({0, 0}, {0, 0}, {0, 0}, {8, 0});
    constexpr double slope = 0x1p-12;
    const auto line = Segment::line({0, -.125 * slope}, {8, 7.875 * slope});
    variants(c, line, "shallow crossing at t=1/4", [&](const auto& hits) {
        const Vec2 p{.125, 0};
        return hits.size() == 1 && distance(c.pointAt(hits[0].ta), p) <= tol::kSamePoint &&
               distance(line.pointAt(hits[0].tb), p) <= tol::kSamePoint;
    });
}

void sharedCost() {
    const auto a = Segment::cubic({0, 0}, {0, 0}, {0, 0}, {1024, 0});
    const auto b = Segment::cubic({0, 0}, {1024, 0}, {1024, 0}, {1024, 0});
    const auto start = std::chrono::steady_clock::now();
    const auto hits = meetings(a, b);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::printf("1024 mm shared stretch %.3f ms\n",
                std::chrono::duration<double, std::milli>(elapsed).count());
    check(hits.size() == 2 && hits[0].ta == 0 && hits[1].ta == 1, "same span at opposite speeds",
          0);
}
} // namespace

int main() {
    backtracking();
    projections();
    shallow();
    sharedCost();
    // Bernstein coefficients of (t-1/4)(t-1/2).
    const auto roots = hobel::geom::bernsteinSignChanges(std::array{.125, -.25, .375});
    check(roots.size() == 2 && roots[0] == .25 && roots[1] == .5, "Bernstein root order", 0);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
