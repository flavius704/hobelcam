// SPDX-License-Identifier: EUPL-1.2
#include "geom/polynomial.h"
#include "support/test_main.h"

#include <cmath>
#include <random>

using namespace hobel::geom;

namespace {

// The coefficients of scale · Π (t − root), lowest power first.
template <std::size_t N>
std::array<double, N> fromRoots(const std::array<double, N - 1>& roots, double scale = 1.0) {
    std::array<double, N> p{};
    p[0] = scale;
    for (std::size_t k = 0; k + 1 < N; ++k) {
        // Multiply by (t − root): every coefficient moves up one power.
        for (std::size_t i = k + 1; i > 0; --i)
            p[i] = p[i - 1] - roots[k] * p[i];
        p[0] = -roots[k] * p[0];
    }
    return p;
}

QString listed(const std::vector<double>& values) {
    QStringList parts;
    for (double v : values)
        parts << QString::number(v, 'g', 17);
    return parts.join(u' ');
}

} // namespace

class TestPolynomial : public QObject {
    Q_OBJECT

private slots:
    void fromRootsIsRight() {
        // (t − 1)(t − 2) = 2 − 3t + t²
        QCOMPARE((fromRoots<3>({1.0, 2.0})), (std::array<double, 3>{2.0, -3.0, 1.0}));
        QCOMPARE((fromRoots<2>({0.5}, -2.0)), (std::array<double, 2>{1.0, -2.0}));
    }

    // B's case: (t − 1/2)² touches zero and changes sign nowhere.
    void squareTouches() {
        for (double sign : {1.0, -1.0}) {
            const std::array<double, 3> p{0.25 * sign, -1.0 * sign, 1.0 * sign};
            QVERIFY2(signChanges(p).empty(), qPrintable(listed(signChanges(p))));
            QCOMPARE(roundedSign(p, 0.5), 0);
        }
    }

    // Double roots whose coefficients are rounded, at several scales, also alone and
    // next to a simple root.
    void roundedSquaresTouch() {
        for (double root : {0.1, 0.3, 1.0 / 3.0, 0.7, 0.123456789, 0.999})
            for (double scale : {1e-6, 1.0, 1e6})
                for (double sign : {1.0, -1.0}) {
                    const auto p = fromRoots<3>({root, root}, scale * sign);
                    QVERIFY2(signChanges(p).empty(),
                             qPrintable(QStringLiteral("root %1 scale %2: %3")
                                            .arg(root)
                                            .arg(scale * sign)
                                            .arg(listed(signChanges(p)))));
                    const double other = root < 0.5 ? 0.8 : 0.2;
                    const auto q = fromRoots<4>({root, root, other}, scale * sign);
                    const auto found = signChanges(q);
                    QVERIFY2(found.size() == 1 && std::abs(found[0] - other) < 1e-12,
                             qPrintable(listed(found)));
                }
    }

    void simpleCrossings() {
        auto found = signChanges(fromRoots<2>({0.3}));
        QVERIFY(found.size() == 1 && std::abs(found[0] - 0.3) < 1e-15);
        found = signChanges(fromRoots<4>({0.8, 0.2, 0.5}, -3.0));
        QCOMPARE(found.size(), std::size_t(3));
        QVERIFY2(std::abs(found[0] - 0.2) < 1e-15 && std::abs(found[1] - 0.5) < 1e-15 &&
                     std::abs(found[2] - 0.8) < 1e-15,
                 qPrintable(listed(found)));
        // Close to an end, but inside.
        found = signChanges(std::array<double, 2>{-1e-12, 1.0});
        // The search stops at intervals of 1e-18.
        QVERIFY(found.size() == 1 && std::abs(found[0] - 1e-12) < 1e-17);
    }

    // Two simple roots close together are two sign changes, as long as the value
    // between them is above the rounding error. Closer still they read as a touch.
    void closePairs() {
        for (double gap : {1e-2, 1e-4, 1e-6, 1e-7}) {
            const auto p = fromRoots<3>({0.5 - gap, 0.5 + gap});
            const auto found = signChanges(p);
            QVERIFY2(found.size() == 2 && std::abs(found[0] - (0.5 - gap)) < 1e-8 &&
                         std::abs(found[1] - (0.5 + gap)) < 1e-8,
                     qPrintable(QStringLiteral("gap %1: %2").arg(gap).arg(listed(found))));
        }
        QVERIFY(signChanges(fromRoots<3>({0.5 - 1e-9, 0.5 + 1e-9})).empty());
    }

    // A triple root is one sign change, though its derivative only touches zero.
    void tripleRoot() {
        for (double sign : {1.0, -1.0}) {
            const auto found = signChanges(fromRoots<4>({0.5, 0.5, 0.5}, sign));
            QVERIFY2(found.size() == 1 && std::abs(found[0] - 0.5) < 1e-4,
                     qPrintable(listed(found)));
        }
    }

    // Three roots so close that the value at both turns between them is within the
    // rounding error read as one crossing. The value stays within it for about the
    // cube root of that error, 5e-6, on either side, and the crossing can be anywhere
    // there.
    void closeTriple() {
        for (double sign : {1.0, -1.0}) {
            const auto p = fromRoots<4>({0.5 - 1e-6, 0.5, 0.5 + 1e-6}, sign);
            QCOMPARE(roundedSign(p, 0.5 - 1e-6 / std::sqrt(3.0)), 0);
            const auto found = signChanges(p);
            QVERIFY2(found.size() == 1 && std::abs(found[0] - 0.5) < 1e-5,
                     qPrintable(listed(found)));
        }
        // Far enough apart, they are three.
        QCOMPARE(signChanges(fromRoots<4>({0.4, 0.5, 0.6})).size(), std::size_t(3));
    }

    // Roots at 0 or 1 are not inside, whatever happens next to them.
    void endRoots() {
        QVERIFY(signChanges(std::array<double, 2>{0.0, 1.0}).empty());
        QVERIFY(signChanges(std::array<double, 2>{-1.0, 1.0}).empty());
        QVERIFY(signChanges(std::array<double, 3>{0.0, 0.0, 1.0}).empty());
        QVERIFY(signChanges(fromRoots<3>({1.0, 1.0})).empty());
        for (const auto& p : {fromRoots<3>({0.0, 0.5}), fromRoots<3>({1.0, 0.5}, -1.0)}) {
            const auto found = signChanges(p);
            QVERIFY2(found.size() == 1 && std::abs(found[0] - 0.5) < 1e-15,
                     qPrintable(listed(found)));
        }
        QVERIFY(signChanges(std::array<double, 4>{}).empty());
    }

    // Random roots, some double. Only the simple ones inside, well apart from the
    // others and the ends, count.
    void randomRoots() {
        std::mt19937_64 engine(20261222);
        const auto between = [&](double low, double high) {
            return low + (high - low) * (static_cast<double>(engine() >> 11) * 0x1p-53);
        };
        int compared = 0, doubled = 0;
        for (int round = 0; round < 20000; ++round) {
            std::array<double, 5> roots{};
            for (double& r : roots)
                r = between(-0.5, 1.5);
            // A double root in about half of the rounds.
            const bool twice = round % 2 == 0;
            if (twice)
                roots[1] = roots[0];
            bool apart = true;
            for (std::size_t i = 0; i < roots.size(); ++i) {
                apart &= std::abs(roots[i]) > 1e-3 && std::abs(roots[i] - 1.0) > 1e-3;
                for (std::size_t k = i + 1; k < roots.size(); ++k)
                    apart &= (twice && i == 0 && k == 1) || std::abs(roots[i] - roots[k]) > 1e-3;
            }
            if (!apart)
                continue;
            std::vector<double> expected;
            for (std::size_t i = twice ? 2 : 0; i < roots.size(); ++i)
                if (roots[i] > 0.0 && roots[i] < 1.0)
                    expected.push_back(roots[i]);
            std::sort(expected.begin(), expected.end());
            const auto p = fromRoots<6>(roots, between(-10, 10));
            const auto found = signChanges(p);
            bool same = found.size() == expected.size();
            for (std::size_t i = 0; same && i < found.size(); ++i) {
                // Rounding the coefficients moves a root by about their size times the
                // unit roundoff over the slope there, so roots in a cluster move most.
                const double r = expected[i];
                double size = 0.0, slope = 0.0;
                for (std::size_t k = p.size(); k-- > 0;) {
                    size = size * r + std::abs(p[k]);
                    if (k > 0)
                        slope = slope * r + static_cast<double>(k) * p[k];
                }
                const double allowed = 1e3 * 0x1p-53 * size / std::abs(slope);
                same = std::abs(found[i] - r) <= allowed;
            }
            QVERIFY2(same, qPrintable(QStringLiteral("round %1: expected %2, found %3")
                                          .arg(round)
                                          .arg(listed(expected), listed(found))));
            ++compared;
            doubled += twice && roots[0] > 0.0 && roots[0] < 1.0;
        }
        QVERIFY2(compared > 10000 && doubled > 2000,
                 qPrintable(QStringLiteral("%1 compared, %2 with a double root inside")
                                .arg(compared)
                                .arg(doubled)));
    }
};

HOBEL_TEST_MAIN(TestPolynomial)
#include "tst_polynomial.moc"
