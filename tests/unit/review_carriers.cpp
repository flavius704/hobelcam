// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

int main() {
    using namespace hobel::geom;
    const auto e = tol::kSamePoint;
    int n = 0, failed = 0;
    const auto check = [&](Segment a, Segment b, int want, double depth) {
        for (int k = 0; k < 8; ++k) {
            auto x = k & 1 ? a.reversed() : a;
            auto y = k & 2 ? b.reversed() : b;
            if (k & 4)
                std::swap(x, y);
            const auto hits = meetings(x, y);
            bool ok = static_cast<int>(hits.size()) == want;
            for (auto hit : hits)
                ok &= distance(x.pointAt(hit.ta), y.pointAt(hit.tb)) <= 1.05 * e;
            ++n;
            if (!ok && ++failed <= 10)
                std::printf("length %.12g depth %.9g order %d expected %d got %zu\n", a.length(),
                            depth, k, want, hits.size());
        }
    };
    for (double r : {.01, 1., 128., 8192., 0x1p20})
        for (double depth : {-2., -.8, 0., .05, .5, 2., 4., 100.}) {
            const auto a = Segment::arc({r, 0}, {-r, 0}, 1);
            const double y = r - depth * e;
            const auto line = Segment::line({-2 * r, y}, {2 * r, y});
            const auto arc = Segment::arc({-r, y + r}, {r, y + r}, 1);
            int want = depth < -1 ? 0 : depth <= .125 ? 1 : 2;
            check(a, line, want, depth);
            check(a, arc, want, depth);
        }
#ifdef END_SNAP
    for (double d : {.6, .8, .95, .99}) {
        const double back = .9 * e;
        check(Segment::line({1 - back, d * e}, {1 - back, 2}), Segment::line({0, 0}, {1, 0}), 1, d);
    }
    const auto a = Segment::arc({4.000000207136253, 1.0202217807585297e-06},
                                {1.054947697198827e-06, 1.0202217807585297e-06}, 1);
    const auto b = Segment::arc({4.0000002587419194, 8.3481452444573817e-07},
                                {2.0518594325835693e-06, 8.3481452444573817e-07}, 1);
    check(a, b, 3, 0);
#endif
    std::printf("%d cases, %d failures\n", n, failed);
    return failed != 0;
}
