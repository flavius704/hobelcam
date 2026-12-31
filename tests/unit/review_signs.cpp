// SPDX-License-Identifier: EUPL-1.2
#include "geom/polynomial.h"
#include "support/rounding.h"
#include <cstdio>

int main() {
    // A double root stays one only while the sums are as exact as the numbers.
    const hobel::test::RoundToNearest exact;
    // All coefficients are exact binary fractions. Count odd multiplicities
    // directly, including runs of repeated factors at either endpoint.
    int cases = 0, failed = 0;
    for (int i = 0; i < 6; ++i)
        for (int j = i; j < 6; ++j)
            for (int k = j; k < 6; ++k)
                for (int l = k; l < 6; ++l)
                    for (int m = l; m < 6; ++m)
                        for (double scale : {1., -0x1p500, 0x1p-500}) {
                            constexpr std::array<double, 6> x{0., .125, .375, .5, .75, 1.};
                            std::array<double, 6> p{scale};
                            std::array<int, 6> multiplicity{};
                            for (auto v : {i, j, k, l, m}) {
                                const auto idx = static_cast<std::size_t>(v);
                                ++multiplicity[idx];
                                for (std::size_t n = 5; n > 0; --n)
                                    p[n] = p[n - 1] - x[idx] * p[n];
                                p[0] *= -x[idx];
                            }
                            const auto roots = hobel::geom::signChanges(p);
                            std::size_t pos = 0;
                            bool ok = true;
                            for (std::size_t n = 1; n < 5; ++n) {
                                if (multiplicity[n] % 2 == 0)
                                    continue;
                                // Flat odd roots are ill-conditioned, even with exact inputs.
                                const double error = std::pow(
                                    std::numeric_limits<double>::epsilon(), 1. / multiplicity[n]);
                                ok &= pos < roots.size() &&
                                      std::abs(roots[pos] - x[n]) <= 128 * error;
                                ++pos;
                            }
                            ++cases;
                            if (!ok || pos != roots.size()) {
                                if (++failed <= 8)
                                    std::printf("roots %d%d%d%d%d count %zu expected %zu\n", i, j,
                                                k, l, m, roots.size(), pos);
                            }
                        }
    std::printf("%d cases, %d failures\n", cases, failed);
    return failed != 0;
}
