// SPDX-License-Identifier: EUPL-1.2
// Whether tests/support/last_digits.cpp really changes the last digits, and only those. Without
// this a run with it could pass only because it was not there.
#include <QTest>

#include <array>
#include <cfenv>
#include <cmath>
#include <numbers>

namespace {

// The compiler must not work anything out by itself.
double given(double x) {
    volatile double held = x;
    return held;
}

bool isLastDigit(double a, double b) {
    return std::nextafter(std::nextafter(a, b), b) == b || std::nextafter(a, b) == b || a == b;
}

} // namespace

class TestLastDigits : public QObject {
    Q_OBJECT

    const int m_variant = qEnvironmentVariableIntValue("HOBEL_LAST_DIGITS");

private slots:
    void functionsAreShaken() {
        int others = 0;
        for (int i = 1; i <= 1000; ++i) {
            const double x = given(0.001 * i);
            const std::array found{std::sin(x), std::hypot(x, 1.0), std::atan2(x, 0.7)};
            const std::array right{
                double(std::sin(static_cast<long double>(x))),
                double(std::hypot(static_cast<long double>(x), 1.0L)),
                double(std::atan2(static_cast<long double>(x), static_cast<long double>(0.7)))};
            for (std::size_t k = 0; k < found.size(); ++k) {
                QVERIFY(isLastDigit(found[k], right[k]));
                others += found[k] != right[k];
            }
        }
        if (m_variant == 0)
            QVERIFY2(others < 600, qPrintable(QString::number(others)));
        else
            QVERIFY2(others > 1500, qPrintable(QString::number(others)));
    }

    void sumsAreRoundedInAnotherWay() {
        const std::array ways{FE_TOWARDZERO, FE_TONEAREST, FE_UPWARD};
        QCOMPARE(std::fegetround(),
                 m_variant == 0 ? FE_TONEAREST : ways[std::size_t(m_variant % 3)]);
        // One and a little: the little is lost, or makes the next number.
        const double sum = given(1.0) + given(1e-20);
        QCOMPARE(sum > 1.0, m_variant != 0 && m_variant % 3 == 2);
    }

    // A program may rely on these.
    void whatEveryLibraryKeeps() {
        for (int i = 1; i <= 1000; ++i) {
            const double x = given(0.001 * i);
            QVERIFY(std::sin(-x) == -std::sin(x));
            QVERIFY(std::cos(-x) == std::cos(x));
            QVERIFY(std::atan2(-x, -1.0) == -std::atan2(x, -1.0));
            QVERIFY(std::sin(x) == std::sin(given(x)));
            QVERIFY(std::abs(std::sin(given(1.5 + 0.0001 * i))) <= 1.0);
            QVERIFY(std::atan2(given(1e-17 * i), -1.0) <= std::numbers::pi);
            QVERIFY(std::asin(given(1.0 - 1e-16 * i)) <= std::numbers::pi / 2.0);
        }
        QVERIFY(std::hypot(given(3.0), given(4.0)) == 5.0);
        QVERIFY(std::sin(given(0.0)) == 0.0);
        QVERIFY(std::cos(given(0.0)) == 1.0);
        QVERIFY(std::atan2(given(0.0), given(1.0)) == 0.0);
    }
};

QTEST_GUILESS_MAIN(TestLastDigits)
#include "tst_last_digits.moc"
