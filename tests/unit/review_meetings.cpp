// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "review_intersections.h"
#include <algorithm>
#include <cstdio>
#include <utility>

namespace {
using namespace intersection_review;
int failed = 0;
int tested = 0;

void tryPair(const Pair& pair, const Segment& a, const Segment& b, int variant) {
    ++tested;
    const auto hits = meetings(a, b);
    auto remaining = pair.points;
    const auto error = [&](const char* reason) {
        if (++failed <= 20) {
            std::fprintf(stderr, "%s (%d): %s, expected %zu, found %zu\n", pair.name, variant,
                         reason, pair.points.size(), hits.size());
            for (const auto& m : hits)
                std::fprintf(stderr, "  %.17g %.17g : %.17g %.17g (gap %.12g)\n", m.ta, m.tb,
                             m.point.x, m.point.y, distance(a.pointAt(m.ta), b.pointAt(m.tb)));
        }
    };
    if (hits.size() != remaining.size())
        return error("count");
    double prior = 0;
    for (const auto& hit : hits) {
        if (!(hit.ta >= prior && hit.ta <= 1 && hit.tb >= 0 && hit.tb <= 1))
            return error("parameter range or order");
        prior = hit.ta;
        const Vec2 p = a.pointAt(hit.ta), q = b.pointAt(hit.tb);
        if (!(distance(p, q) <= tol::kSamePoint &&
              (hit.point == p || ((hit.tb == 0 || hit.tb == 1) && hit.point == q))))
            return error("parameter reconstruction");
        const auto expected =
            std::min_element(remaining.begin(), remaining.end(), [&](Vec2 x, Vec2 y) {
                return distance(hit.point, x) < distance(hit.point, y);
            });
        if (!(distance(hit.point, *expected) <= tol::kSamePoint))
            return error("location");
        for (const auto& [curve, t] : {std::pair{a, hit.ta}, std::pair{b, hit.tb}}) {
            if ((distance(curve.start(), *expected) <= tol::kSamePoint && t != 0) ||
                (distance(curve.end(), *expected) <= tol::kSamePoint && t != 1))
                return error("endpoint parameter");
        }
        remaining.erase(expected);
    }
}

void orientations(const Pair& pair) {
    for (int mask = 0; mask < 8; ++mask) {
        auto a = mask & 1 ? pair.first.reversed() : pair.first;
        auto b = mask & 2 ? pair.second.reversed() : pair.second;
        if (mask & 4)
            std::swap(a, b);
        tryPair(pair, a, b, mask);
    }
}

void nearest(const Projection& p) {
    for (const auto& s : {p.curve, p.curve.reversed()}) {
        ++tested;
        const double t = nearestParameter(s, p.query);
        if (!(t >= 0 && t <= 1) ||
            std::none_of(p.minimizers.begin(), p.minimizers.end(),
                         [&](Vec2 q) { return distance(s.pointAt(t), q) <= tol::kSamePoint; })) {
            ++failed;
            std::fprintf(stderr, "%s: nearest %.17g\n", p.name, t);
        }
    }
}

// x is strictly increasing on both curves. At t=.84 and .90 on a,
// matching x on b gives opposite signs with gaps of 1.84 and 3.91
// times kSamePoint. Require this crossing even if narrower slivers
// elsewhere coalesce. Seven equally spaced checks on a miss both gaps.
void hiddenCrossing() {
    constexpr double k = tol::kSamePoint / 4;
    const auto a = Segment::cubic({0, 0}, {10. / 730, -15 * k}, {-80. / 730, 34 * k}, {1, 0});
    const auto b = Segment::cubic({0, 0}, {2420. / 2060, 54 * k}, {440. / 2060, -34 * k}, {1, 0});
    // x_a=((10t-1)^3+1)/730, x_b=((20u-11)^3+1331)/2060.
    const auto gap = [&](double t) {
        const Vec2 p = a.pointAt(t);
        const double u = (11 + std::cbrt(2060 * p.x - 1331)) / 20;
        return p.y - b.pointAt(u).y;
    };
    if (!(gap(.84) < -1.8 * tol::kSamePoint && gap(.90) > 3.9 * tol::kSamePoint)) {
        ++failed;
        std::fprintf(stderr, "invalid hidden crossing bracket\n");
        return;
    }
    const double low = a.pointAt(.84).x, high = a.pointAt(.90).x;
    for (int mask = 0; mask < 8; ++mask) {
        auto first = mask & 1 ? a.reversed() : a;
        auto second = mask & 2 ? b.reversed() : b;
        if (mask & 4)
            std::swap(first, second);
        ++tested;
        const auto hits = meetings(first, second);
        if (std::none_of(hits.begin(), hits.end(), [&](const Meeting& m) {
                return m.point.x > low && m.point.x < high &&
                       distance(first.pointAt(m.ta), second.pointAt(m.tb)) <= tol::kSamePoint;
            })) {
            ++failed;
            std::fprintf(stderr, "hidden crossing (%d): missing between %.8g and %.8g\n", mask, low,
                         high);
        }
    }
}

void regressions() {
    // At t=1/2 the derivative of squared distance to (-2,1) has a
    // double zero. Extra stationary candidates must not win or add hits.
    const auto slow = Segment::cubic({-1, 0}, {1, 0}, {-1, 0}, {1, 0});
    nearest({"stationary inflection", slow, {-2, 1}, {{-1, 0}}});
    orientations({"stationary crossing", slow, Segment::line({-1, -1}, {1, 1}), {{0, 0}}});

    // x(t)=8t^3 + 3ht has positive speed, but a fraction of the
    // chord is a poor estimate of the corresponding parameter.
    constexpr double h = 1. / 256;
    const auto uneven = Segment::cubic({0, 0}, {h, 0}, {2 * h, 0}, {8 + 3 * h, 0});
    orientations({"oblique crossing", uneven, Segment::line({-.875, -1}, {1.125, 1}), {{.125, 0}}});

    // x=2048(1-t)^3 reaches 2^-19 exactly at t=1-2^-10.
    const auto flatEnd = Segment::cubic({2048, 0}, {0, 0}, {0, 0}, {0, 0});
    constexpr Vec2 p{0x1p-19, 0};
    nearest({"flat end projection", flatEnd, p, {p}});
    orientations({"flat end crossing", flatEnd, Segment::line(p, {p.x, 1}), {p}});
    orientations({"flat end overlap", flatEnd, Segment::line(p, {1, 0}), {p, {1, 0}}, true});
    hiddenCrossing();
}
} // namespace
int main() {
    for (const auto& p : intersection_review::cases())
        orientations(p);
    for (const auto& p : intersection_review::nearestCases())
        nearest(p);
    std::printf("fixed: %d checks, %d failures\n", tested, failed);
    for (const auto& p : intersection_review::randomGraphs(20261221, 1000))
        orientations(p);
    std::printf("prepared: %d checks, %d failures\n", tested, failed);
    regressions();
    std::printf("total: %d checks, %d failures\n", tested, failed);
    return failed != 0;
}
