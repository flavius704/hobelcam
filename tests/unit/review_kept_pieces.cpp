// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-74. The pieces of the unit circle are worked out once and kept.
// What comes out must have the same bits as when each arc is worked out on its own, and many
// threads may ask first at the same time.
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <QTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>
#include <thread>
#include <vector>

using namespace hobel::geom;

namespace {

bool sameBits(double a, double b) {
    return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
}
bool sameBits(Vec2 a, Vec2 b) {
    return sameBits(a.x, b.x) && sameBits(a.y, b.y);
}
bool sameBits(const std::vector<Segment>& a, const std::vector<Segment>& b) {
    return std::ranges::equal(a, b, [](const Segment& s, const Segment& t) {
        return s.kind() == t.kind() && sameBits(s.start(), t.start()) &&
               sameBits(s.end(), t.end()) &&
               (s.kind() != Segment::Kind::Arc || sameBits(s.bulge(), t.bulge())) &&
               (s.kind() != Segment::Kind::Cubic ||
                (sameBits(s.control1(), t.control1()) && sameBits(s.control2(), t.control2())));
    });
}

// Each piece on its own, with nothing kept and no joint taken from the piece before.
std::vector<Segment> onItsOwn(const Segment& arc, const Transform& transform, int count) {
    const double handle = 4.0 / 3.0 * std::tan(0.25 * arc.sweep() / count) / arc.sweep();
    std::vector<Segment> result;
    for (int i = 0; i < count; ++i) {
        const double t0 = static_cast<double>(i) / count;
        const double t1 = static_cast<double>(i + 1) / count;
        const Vec2 p0 = arc.pointAt(t0);
        const Vec2 p3 = arc.pointAt(t1);
        result.push_back(
            Segment::cubic(transform(p0), transform(p0 + arc.derivativeAt(t0) * handle),
                           transform(p3 - arc.derivativeAt(t1) * handle), transform(p3)));
    }
    return result;
}

// The error of a cubic for a part of an arc is 2/27 r sin^6(a/4) / cos^2(a/4).
double errorOf(const Segment& arc, double scale, std::size_t count) {
    const double quarter = 0.25 * std::abs(arc.sweep()) / static_cast<double>(count);
    return arc.radius() * scale * 2.0 / 27.0 * std::pow(std::sin(quarter), 6) /
           std::pow(std::cos(quarter), 2);
}

std::vector<Segment> ellipses(unsigned seed, int count) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> size(-3.0, 11.0);
    std::uniform_real_distribution<double> place(-2000.0, 2000.0);
    std::uniform_real_distribution<double> part(-2.0, 2.0);
    std::vector<Segment> all;
    for (int i = 0; i < count; ++i) {
        const Vec2 centre{place(random), place(random)};
        const double rx = std::exp(size(random));
        const double ry = std::exp(size(random));
        const Transform matrix{part(random), part(random),  part(random),
                               part(random), place(random), place(random)};
        const auto outline = ellipseOutline(centre, rx, ry, matrix);
        if (outline)
            all.insert(all.end(), outline->segments().begin(), outline->segments().end());
    }
    return all;
}

} // namespace

class KeptPieces : public QObject {
    Q_OBJECT

private slots:
    // First, while nothing is kept yet.
    void manyThreadsAskFirst() {
        constexpr int kThreads = 8;
        std::array<std::vector<Segment>, kThreads> found;
        std::atomic<int> waiting = kThreads;
        {
            std::vector<std::jthread> threads;
            for (auto& mine : found)
                threads.emplace_back([&waiting, &mine] {
                    --waiting;
                    while (waiting > 0)
                        ;
                    mine = ellipses(1, 300);
                });
        }
        const auto expected = ellipses(1, 300);
        QVERIFY(expected.size() > 1000);
        for (const auto& mine : found)
            QVERIFY(sameBits(mine, expected));
    }

    void sameBitsAsOnItsOwn() {
        std::mt19937 random(7);
        std::uniform_real_distribution<double> size(-4.0, 13.0);
        std::uniform_real_distribution<double> part(-1.0, 1.0);
        const Vec2 east{1.0, 0.0};
        const Vec2 west{-1.0, 0.0};
        const std::array arcs{
            Segment::arc(east, west, 1.0), // the kept ones
            Segment::arc(west, east, 1.0),
            Segment::arc(east, west, -1.0), // these only look like them
            Segment::arc(west, east, -1.0),
            Segment::arc(east, west, std::nextafter(1.0, 2.0)),
            Segment::arc(east, west, 0.5),
            Segment::arc({3.0, 4.0}, {-20.0, 7.5}, -0.7),
            Segment::arc({3.0, 4.0}, {3.5, 4.5}, 2.5),
        };
        std::array<int, arcs.size()> most{};
        for (int i = 0; i < 40000; ++i) {
            const double scale = std::exp(size(random));
            const Transform matrix{part(random) * scale,
                                   part(random) * scale,
                                   part(random) * scale,
                                   part(random) * scale,
                                   i % 2 ? part(random) * 3000.0 : 0.0,
                                   i % 2 ? part(random) * 3000.0 : 0.0};
            if (matrix.keepsCircles())
                continue;
            for (std::size_t k = 0; k < arcs.size(); ++k) {
                const auto pieces = arcs[k].transformed(matrix);
                QVERIFY(sameBits(pieces, onItsOwn(arcs[k], matrix, int(pieces.size()))));
                // As many as are needed, and no more than that.
                const double grows = matrix.largestScale();
                QVERIFY(errorOf(arcs[k], grows, pieces.size()) <= tol::kCurve * (1 + 1e-12));
                const double quarters =
                    std::ceil(std::abs(arcs[k].sweep()) / (std::numbers::pi / 2.0));
                if (double(pieces.size()) > quarters)
                    QVERIFY(errorOf(arcs[k], grows, pieces.size() - 1) >=
                            tol::kCurve * (1 - 1e-12));
                most[k] = std::max(most[k], int(pieces.size()));
            }
        }
        for (const int pieces : most)
            QVERIFY(pieces > 9); // more than are kept
    }
};

HOBEL_TEST_MAIN(KeptPieces)
#include "review_kept_pieces.moc"
