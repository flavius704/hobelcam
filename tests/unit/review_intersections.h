// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/segment.h"
#include "geom/tolerance.h"

#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <vector>

// Fixtures derived independently of the intersection implementation.
// Coordinates, not subdivisions or parameter ordering, define each result.
namespace intersection_review {
using namespace hobel::geom;
struct Pair {
    const char* name;
    Segment first, second;
    std::vector<Vec2> points;
    // For an overlap, points are the ends of the common stretch.
    bool overlap = false;
};

struct Projection {
    const char* name;
    Segment curve;
    Vec2 query;
    std::vector<Vec2> minimizers;
};

inline double third(double x) {
    return x * (4 * x * x - 3);
}

inline Pair nine() {
    // Graph y=T3(x) and its transpose give T9(x)=x. For x=cos(a)
    // this means 9a=±a mod 2π. Both grids include the two endpoints.
    const auto a = Segment::cubic({-1, -1}, {-1. / 3, 5}, {1. / 3, -5}, {1, 1});
    const auto b = Segment::cubic({-1, -1}, {5, -1. / 3}, {-5, 1. / 3}, {1, 1});
    Pair pair{"nine cubic crossings", a, b, {}};
    for (int n : {4, 5}) {
        for (int k = n == 4 ? 0 : 1; k <= 4; ++k) {
            const double x = std::cos(k * std::numbers::pi / n);
            pair.points.push_back({x, third(x)});
        }
    }
    return pair;
}

inline Pair six() {
    // x=2T3(u), y=(2+u)/4 for u=2t-1. The curve lies above the axis.
    // At T3's extrema and zeros the squared radius alternates about 1.
    // Its degree is six, so exactly one root lies in each bracket.
    const auto p = [](double u) { return Vec2{2 * third(u), (2 + u) / 4}; };
    const auto curve = Segment::cubic({-2, 0.25}, {10, 5. / 12}, {-10, 7. / 12}, {2, 0.75});
    Pair pair{"six arc/cubic crossings", Segment::arc({1, 0}, {-1, 0}, 1), curve, {}};
    const double r = std::sqrt(3.) / 2;
    const std::array stops{-1., -r, -0.5, 0., 0.5, r, 1.};
    const auto outside = [&](double u) {
        const auto v = p(u);
        return v.x * v.x + v.y * v.y > 1.;
    };
    for (std::size_t i = 1; i < stops.size(); ++i) {
        double lo = stops[i - 1], hi = stops[i];
        for (int j = 0; j < 60; ++j) {
            const double mid = (lo + hi) / 2;
            if (outside(mid) == outside(lo))
                lo = mid;
            else
                hi = mid;
        }
        pair.points.push_back(p((lo + hi) / 2));
    }
    return pair;
}

inline Segment parabola() {
    // Quadratic y=x² on [-1,1] elevated to a cubic.
    return Segment::cubic({-1, 1}, {-1. / 3, -1. / 3}, {1. / 3, -1. / 3}, {1, 1});
}

// A graph with three prescribed zeros. Convert the power basis to
// Bernstein coefficients directly, without using the kernel's splitter.
inline Pair prescribed(double a, double b, double c) {
    constexpr double scale = 48;
    const double constant = -scale * a * b * c;
    const double linear = scale * (a * b + b * c + a * c);
    const double quadratic = -scale * (a + b + c);
    const auto curve = Segment::cubic({0, constant}, {4, constant + linear / 3},
                                      {8, constant + (2 * linear + quadratic) / 3},
                                      {12, scale * (1 - a) * (1 - b) * (1 - c)});
    Pair pair{"prescribed roots", Segment::line({0, 0}, {12, 0}), curve, {{12 * a, 0}}};
    if (b != a)
        pair.points.push_back({12 * b, 0});
    if (c != b)
        pair.points.push_back({12 * c, 0});
    return pair;
}

// Use a different exact affine map for each random graph. Applying the
// map to all four control points preserves the parameters of the roots.
inline std::vector<Pair> randomGraphs(unsigned seed, int count) {
    std::mt19937 rng(seed);
    std::vector<Pair> out;
    for (int i = 0; i < count; ++i) {
        const auto f = [&] { return double(rng() % 1024) / 8192; };
        auto pair = prescribed(0.0625 + f(), 0.4375 + f(), 0.8125 + f());
        const double sign = (i % 2 == 0 ? 1. : -1.);
        const double offset = (i % 3 == 0 ? 0x1p20 : 0.);
        const double skew = f();
        const auto move = [&](Vec2 p) {
            return Vec2{offset + p.y + skew * p.x, p.x * sign - offset};
        };
        const auto& c = pair.second;
        pair.first = Segment::line(move(pair.first.start()), move(pair.first.end()));
        pair.second =
            Segment::cubic(move(c.start()), move(c.control1()), move(c.control2()), move(c.end()));
        for (auto& p : pair.points)
            p = move(p);
        out.push_back(pair);
    }
    return out;
}

inline std::vector<Pair> cases() {
    const auto upper = Segment::arc({1, 0}, {-1, 0}, 1);
    const auto ground = Segment::line({-2, 0}, {2, 0});
    const auto arch = parabola();
    const auto half = Segment::cubic({0, 0}, {1. / 3, 0}, {2. / 3, 1. / 3}, {1, 1});
    const double gap = 32 * tol::kSamePoint;
    const double x = std::sqrt(gap * (2 - gap));
    const double far = 0x1p28;
    const Vec2 p{far, -far}, d{4096, 4096}, e{4096, 4096 + 0x1p-14};
    // Both halves have the same endpoints but no common interior.
    const auto lower = Segment::arc({1, 0}, {-1, 0}, -1);
    return {
        prescribed(0, 0.5, 1),
        prescribed(0.25, 0.25, 0.875),
        prescribed(0.5, 0.5, 0.5),
        prescribed(0.25, 0.25 + 0x1p-9, 0.875),
        {"shallow mid-chord normal",
         Segment::arc({-1024, 0}, {1024, 0}, 0x1p-20),
         Segment::line({0, -1}, {0, 1}),
         {{0, -0x1p-10}}},
        nine(),
        six(),
        // Both long diagonals pass through p. Their endpoint separation
        // normal to the line exceeds the position budget by a factor of 43.
        {"far shallow crossing", Segment::line(p - d, p + d), Segment::line(p - e, p + e), {p}},
        {"line crossing", ground, Segment::line({0, -1}, {0, 1}), {{0, 0}}},
        {"short overlap reversed",
         ground,
         Segment::line({3, 0}, {2 - gap, 0}),
         {{2 - gap, 0}, {2, 0}},
         true},
        {"parallel separated", ground, Segment::line({-2, gap}, {2, gap}), {}},
        {"tangent", upper, Segment::line({-1, 1}, {1, 1}), {{0, 1}}},
        {"near tangent inside",
         upper,
         Segment::line({-1, 1 - gap}, {1, 1 - gap}),
         {{-x, 1 - gap}, {x, 1 - gap}}},
        {"near tangent outside", upper, Segment::line({-1, 1 + gap}, {1, 1 + gap}), {}},
        // The second unit circle is centred one unit above the first,
        // restricted to its lower half. Both points have y=1/2.
        {"two circle crossings",
         upper,
         Segment::arc({-1, 1}, {1, 1}, 1),
         {{-std::sqrt(0.75), 0.5}, {std::sqrt(0.75), 0.5}}},
        {"arc shared ends", upper, lower, {{-1, 0}, {1, 0}}},
        {"quarter overlap", upper, Segment::arc({0, -1}, {0, 1}, -1), {{-1, 0}, {0, 1}}, true},
        {"arc tangency", upper, Segment::arc({-1, 2}, {1, 2}, 1), {{0, 1}}},
        {"line cubic touch", arch, ground, {{0, 0}}},
        {"arc cubic touch", arch, Segment::arc({1, -1}, {-1, -1}, 1), {{0, 0}}},
        {"cubic cubic touch",
         arch,
         Segment::cubic({-1, -1}, {-1. / 3, 1. / 3}, {1. / 3, 1. / 3}, {1, -1}),
         {{0, 0}}},
        {"same parabola reversed half", arch, half.reversed(), {{0, 0}, {1, 1}}, true},
        {"nonuniform line cubic",
         ground,
         Segment::cubic({0, 0}, {0, 0}, {0, 0}, {8, 0}),
         {{0, 0}, {2, 0}},
         true},
    };
}

inline std::vector<Projection> nearestCases() {
    const double r = std::sqrt(0.5);
    // x²+(x²-1)² = (x²-1/2)²+3/4. The vertex is a local maximum.
    return {
        {"parabola tied minima", parabola(), {0, 1}, {{-r, 0.5}, {r, 0.5}}},
        {"parabola endpoint", parabola(), {2, 1}, {{1, 1}}},
        {"arc radial", Segment::arc({1, 0}, {-1, 0}, 1), {3, 4}, {{0.6, 0.8}}},
        {"arc gap", Segment::arc({1, 0}, {-1, 0}, 1), {1, -5}, {{1, 0}}},
        {"nonuniform straight cubic",
         Segment::cubic({0, 0}, {0, 0}, {0, 0}, {8, 0}),
         {1, 2},
         {{1, 0}}},
        {"line projection", Segment::line({-1, 0}, {1, 0}), {0.25, 4}, {{0.25, 0}}},
    };
}
} // namespace intersection_review
