// SPDX-License-Identifier: EUPL-1.2
#include "geom/boolean.h"
#include "text/outline.h"

#include <QGuiApplication>

#include <chrono>
#include <cstdio>

int main(int argc, char** argv) {
    using namespace hobel;
    using Clock = std::chrono::steady_clock;
    const auto micros = [](Clock::duration d) {
        return static_cast<long long>(
            std::chrono::duration_cast<std::chrono::microseconds>(d).count());
    };
    const auto failed = [](int n, const char* what) {
        std::printf("%d H: wrong %s\n", n, what);
        return 1;
    };
    QGuiApplication app(argc, argv);
    const text::Style style{QStringLiteral("Noto Sans"), 10};
    // Warm up font selection first. Keep timing diagnostic so that host
    // load does not turn a correctness check into a spurious failure.
    for (int n : {1, 1000, 10000}) {
        const QString letters(n, QLatin1Char('H'));
        const auto start = Clock::now();
        auto out = text::outline(letters, style);
        const auto outlined = Clock::now();
        if (!out || out.value().contours.size() != static_cast<std::size_t>(n))
            return failed(n, "outline");
        // An H has a single simple contour. Reunite the row without
        // measuring the conversion of Qt glyphs or the input copy.
        const geom::Region row{out.value().contours, geom::FillRule::NonZero};
        const auto ready = Clock::now();
        const auto merged = geom::mergeOverlaps(row);
        const auto done = Clock::now();
        if (!merged || merged->size() != row.contours.size())
            return failed(n, "union");
        std::printf("%d H: outline %lld us, union %lld us\n", n, micros(outlined - start),
                    micros(done - ready));
    }
}
