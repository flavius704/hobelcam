// SPDX-License-Identifier: EUPL-1.2
#include "geom/boolean.h"
#include "geom/tolerance.h"
#include "support/rounding.h"
#include <cmath>
#include <cstdio>
#include <random>

using namespace hobel::geom;
namespace {
Contour box(double x, double y, double w, double h) {
    return *ContourBuilder({x, y})
                .lineTo({x + w, y})
                .lineTo({x + w, y + h})
                .lineTo({x, y + h})
                .close();
}
int grid() {
    // All cuts lie on grid lines, so cell winding and total area are exact.
    std::mt19937 rng(22012);
    int failed = 0;
    for (int round = 0; round < 64; ++round) {
        double base = round % 2 ? 0x1p20 : 0.;
        Region r[2];
        int winding[2][8][8]{};
        for (int i : {0, 1}) {
            if (round & (2 << i))
                r[i].rule = FillRule::NonZero;
            for (int j = 0; j < 6; ++j) {
                int x = int(rng() % 5), y = int(rng() % 5), w = int(rng() % 4) + 1,
                    h = int(rng() % 4) + 1;
                int sign = rng() % 2 ? 1 : -1;
                auto c = box(base + x, base + y, w, h);
                r[i].contours.push_back(sign > 0 ? c : c.reversed());
                for (int u = x; u < x + w; ++u)
                    for (int v = y; v < y + h; ++v)
                        winding[i][u][v] += sign;
            }
        }
        using Op = BooleanOperation;
        for (Op op : {Op::Union, Op::Intersection, Op::Difference}) {
            auto out = combine(op, r[0], r[1]);
            if (!out) {
                ++failed;
                continue;
            }
            int area = 0;
            bool ok = true;
            for (int x = 0; x < 8; ++x)
                for (int y = 0; y < 8; ++y) {
                    const auto inside = [&](int i) {
                        int n = winding[i][x][y];
                        return r[i].rule == FillRule::NonZero ? n != 0 : n % 2 != 0;
                    };
                    bool a = inside(0), b = inside(1);
                    int expect = op == Op::Union          ? a || b
                                 : op == Op::Intersection ? a && b
                                                          : a && !b;
                    area += expect;
                    int got = 0;
                    for (const auto& loop : *out)
                        for (const auto& s : loop.segments()) {
                            Vec2 p = s.start(), q = s.end();
                            if (p.x > base + x + .5)
                                got += int(q.y > base + y + .5) - int(p.y > base + y + .5);
                        }
                    ok &= got == expect;
                }
            double actual = 0;
            for (const auto& loop : *out)
                actual += loop.signedArea();
            failed += !ok || actual != area;
        }
    }
    std::printf("192 grid operations, %d failures\n", failed);
    return failed;
}
} // namespace
int main() {
    // The expected areas are compared to the last digit.
    const hobel::test::RoundToNearest exact;
    int failed = grid();
    for (double gap : {0x1p-10, 0x1p-19, 0x1p-21}) {
        // Radius 1 + gap^2/16. The short closing chord is the only
        // small feature. The square above the chord has disjoint interior.
        const auto disk = *ContourBuilder({0, 0}).arcTo({gap, 0}, 4 / gap).close();
        const auto square = box(-1 - tol::kSamePoint / 2, 0, 1, 1);
        for (bool reversed : {false, true})
            for (int order : {0, 1, 2}) {
                Region input{{reversed ? disk.reversed() : disk}};
                if (order)
                    input.contours.insert(
                        order == 1 ? input.contours.begin() : input.contours.end(), square);
                const auto loops = mergeOverlaps(input);
                double area = 0;
                if (loops)
                    for (const auto& c : *loops)
                        area += c.signedArea();
                double want = disk.signedArea() + (order ? 1 : 0);
                std::printf("gap %g order %d expected %.10g got %.10g\n", gap, order, want, area);
                if (!loops ||
                    std::abs(area - want) > (disk.length() + square.length()) * tol::kSamePoint)
                    ++failed;
            }
    }
    return failed != 0;
}
