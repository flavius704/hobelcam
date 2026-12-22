// SPDX-License-Identifier: EUPL-1.2
#include "geom/boolean.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace {
using namespace hobel::geom;
struct Box {
    double l, b, r, t;
    int sign;
};

Contour rectangle(const Box& box) {
    auto c = *ContourBuilder({box.l, box.b})
                  .lineTo({box.r, box.b})
                  .lineTo({box.r, box.t})
                  .lineTo({box.l, box.t})
                  .close();
    return box.sign > 0 ? c : c.reversed();
}

// Compute membership by direct rectangle containment, independently of
// the edge sweep. All changes of membership lie on the input grid.
bool contains(const std::vector<Box>& boxes, FillRule rule, double x, double y) {
    int n = 0;
    for (const Box& b : boxes)
        if (b.l < x && x < b.r && b.b < y && y < b.t)
            n += b.sign;
    return rule == FillRule::EvenOdd ? n % 2 != 0 : n != 0;
}

int trial(std::mt19937& rng, unsigned mode) {
    std::array<std::vector<Box>, 2> boxes;
    std::array<Region, 2> operands;
    const double origin = (mode & 8u) ? 0x1p20 : 0;
    const double margin = 4 * tol::kSamePoint;
    std::vector<double> xs, ys;
    for (unsigned i : {0u, 1u}) {
        auto& op = operands[i];
        if (mode & (1u << i))
            op.rule = FillRule::NonZero;
        for (int j = 0; j < 20; ++j) {
            // Many equal endpoints. A few edges lie exactly on or one
            // representable step either side of the widened interval.
            double low = origin + 2 * static_cast<double>(rng() % 5);
            if (j % 3 == 0) {
                low += margin;
                if (j % 4 == 0)
                    low = std::nextafter(low, low + 1);
                if (j % 4 == 1)
                    low = std::nextafter(low, low - 1);
            }
            const double level = origin + static_cast<double>(rng() % 6);
            Box b{low, level, origin + 10 + static_cast<double>(rng() % 4),
                  level + 1 + static_cast<double>(rng() % 4), (rng() & 1u) ? 1 : -1};
            if (mode & 4u) {
                std::swap(b.l, b.b);
                std::swap(b.r, b.t);
            }
            boxes[i].push_back(b);
            op.contours.push_back(rectangle(b));
            xs.insert(xs.end(), {b.l, b.r});
            ys.insert(ys.end(), {b.b, b.t});
        }
    }
    std::ranges::sort(xs);
    std::ranges::sort(ys);
    int failed = 0;
    using Op = BooleanOperation;
    for (auto op : {Op::Union, Op::Intersection, Op::Difference}) {
        const auto out = combine(op, operands[0], operands[1]);
        if (!out) {
            ++failed;
            continue;
        }
        bool good = true;
        for (std::size_t i = 1; i < xs.size(); ++i)
            for (std::size_t j = 1; j < ys.size(); ++j) {
                if (xs[i] - xs[i - 1] <= 2 * tol::kSamePoint ||
                    ys[j] - ys[j - 1] <= 2 * tol::kSamePoint)
                    continue;
                const double x = (xs[i] + xs[i - 1]) / 2, y = (ys[j] + ys[j - 1]) / 2;
                const bool a = contains(boxes[0], operands[0].rule, x, y);
                const bool b = contains(boxes[1], operands[1].rule, x, y);
                const int want = op == Op::Union          ? a || b
                                 : op == Op::Intersection ? a && b
                                                          : a && !b;
                int winding = 0;
                for (const auto& contour : *out)
                    for (const auto& edge : contour.segments()) {
                        const auto p = edge.start(), q = edge.end();
                        if (p.x > x && q.x > x)
                            winding += int(q.y > y) - int(p.y > y);
                    }
                good &= winding == want;
            }
        failed += !good;
    }
    return failed;
}
} // namespace
int main() {
    std::mt19937 rng(61026);
    int failed = 0;
    for (unsigned i = 0; i < 64; ++i)
        failed += trial(rng, i);
    std::printf("192 rectangle operations, %d failures\n", failed);
    return failed != 0;
}
