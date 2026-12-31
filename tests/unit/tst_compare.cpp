// SPDX-License-Identifier: EUPL-1.2
#include "geom/compare.h"

#include <QtTest/QTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

using namespace hobel::geom;

namespace {

constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

double after(double value) {
    return std::nextafter(value, kInfinity);
}
double before(double value) {
    return std::nextafter(value, -kInfinity);
}

} // namespace

// What a limit means: tests/unit/tst_compare.cpp and docs/limits.md say the same.
class TestCompare : public QObject {
    Q_OBJECT

private slots:
    void limits_data();
    void limits();
    void nothing();
    void places();
    void boxes();
    void angles();
    void toTheLastDigit();
    void sums();
    void notANumber();
};

void TestCompare::limits_data() {
    QTest::addColumn<double>("limit");
    for (const double limit : {0.1, 0.3, 1.0, 3.175, 6.35, 12.7, 1250.0, 2500.1, 0.0, -0.1, -6.35})
        QTest::addRow("%g", limit) << limit;
}

// The limit itself, and what a calculation makes of it, get the same answer.
void TestCompare::limits() {
    QFETCH(const double, limit);
    const double half = 0.5 * tol::kSamePoint;
    for (const double value : {limit, after(limit), before(limit), limit + half, limit - half}) {
        QVERIFY(isSame(value, limit));
        QVERIFY(isAtMost(value, limit));
        QVERIFY(isAtLeast(value, limit));
        QVERIFY(!isLess(value, limit));
        QVERIFY(!isMore(value, limit));
        QVERIFY(value <= upTo(limit));
        QVERIFY(value >= downTo(limit));
    }
    const double larger = limit + 2.0 * tol::kSamePoint;
    QVERIFY(!isSame(larger, limit));
    QVERIFY(!isAtMost(larger, limit));
    QVERIFY(isAtLeast(larger, limit));
    QVERIFY(!isLess(larger, limit));
    QVERIFY(isMore(larger, limit));
    const double smaller = limit - 2.0 * tol::kSamePoint;
    QVERIFY(!isSame(smaller, limit));
    QVERIFY(isAtMost(smaller, limit));
    QVERIFY(!isAtLeast(smaller, limit));
    QVERIFY(isLess(smaller, limit));
    QVERIFY(!isMore(smaller, limit));
}

void TestCompare::nothing() {
    QVERIFY(isNothing(0.0));
    QVERIFY(isNothing(0.5 * tol::kSamePoint));
    QVERIFY(!isSomething(0.5 * tol::kSamePoint));
    QVERIFY(isSomething(2.0 * tol::kSamePoint));
    QVERIFY(!isNothing(2.0 * tol::kSamePoint));
    QVERIFY(isNothing(0.5 * tol::kCurve, tol::kCurve));
    QVERIFY(isSomething(0.5 * tol::kCurve));
}

// As far in every direction.
void TestCompare::places() {
    const Vec2 place{0.1, 6.35};
    const double inside = 0.7 * tol::kSamePoint;
    const double outside = 0.72 * tol::kSamePoint;
    QVERIFY(isSame(place, place + Vec2{inside, inside}));
    QVERIFY(!isSame(place, place + Vec2{outside, outside}));
    QVERIFY(isSame(place, place + Vec2{outside, outside}, tol::kCurve));
}

void TestCompare::angles() {
    const double limit = 0.7;
    const double half = 0.5 * tol::kSameAngle;
    QVERIFY(isSameAngle(limit + half, limit));
    QVERIFY(isAngleAtMost(limit + half, limit));
    QVERIFY(!isAngleMore(limit + half, limit));
    QVERIFY(!isSameAngle(limit + 4.0 * half, limit));
    QVERIFY(!isAngleAtMost(limit + 4.0 * half, limit));
    QVERIFY(isAngleMore(limit + 4.0 * half, limit));

    const double third = 2.0 * std::numbers::pi / 3.0;
    for (const double angle : {2.0 * third, std::nextafter(2.0 * third, 0.0),
                               std::nextafter(2.0 * third, 9.0), 1.5 * third, third + 4.0 * half})
        QCOMPARE(partsOfAngle(angle, third), 2);
    QCOMPARE(partsOfAngle(third, third), 1);
    QCOMPARE(partsOfAngle(2.0 * third + 4.0 * half, third), 3);
    QCOMPARE(partsOfAngle(0.0, third), 1);
}

void TestCompare::toTheLastDigit() {
    QVERIFY(isExactly(0.1, 0.1));
    QVERIFY(isExactly(0.0, -0.0));
    QVERIFY(!isExactly(after(0.1), 0.1));
    QVERIFY(isExactlyLess(before(0.1), 0.1));
    QVERIFY(!isExactlyLess(0.1, 0.1));
    QVERIFY(isExactlyAtMost(0.1, 0.1));
    QVERIFY(!isExactlyAtMost(after(0.1), 0.1));
}

void TestCompare::boxes() {
    const Bounds sheet{{0.0, 0.0}, {0.3, 0.6}};
    const double sum = 0.1 + 0.2;
    QVERIFY(sum > 0.3);
    QVERIFY(isInside(Vec2{sum, 0.6}, sheet));
    QVERIFY(isInside(Vec2{before(0.0), 0.0}, sheet));
    QVERIFY(!isInside(Vec2{0.301, 0.6}, sheet));
    QVERIFY(isInside(Vec2{0.301, 0.6}, sheet, 0.01));
    QVERIFY(isInside(Bounds{{0.1, 0.0}, {sum, 0.6}}, sheet));
    QVERIFY(!isInside(Bounds{{0.1, 0.0}, {sum, 0.601}}, sheet));
    QVERIFY(!isInside(sheet, Bounds{{0.1, 0.0}, {sum, 0.6}}));

    // Boxes that touch are not apart, on whichever side, even if a last digit lies between them.
    QVERIFY(!areApart(sheet, Bounds{{sum, 0.0}, {1.0, 0.6}}));
    QVERIFY(!areApart(Bounds{{sum, 0.0}, {1.0, 0.6}}, sheet));
    QVERIFY(areApart(sheet, Bounds{{0.4, 0.0}, {1.0, 0.6}}));
    QVERIFY(areApart(sheet, Bounds{{0.0, 0.7}, {0.3, 1.0}}));
    QVERIFY(!areApart(sheet, Bounds{{0.4, 0.0}, {1.0, 0.6}}, 0.2));
}

void TestCompare::sums() {
    // Added as they are, these make 0.6 and the number behind it.
    QVERIFY(!isExactly(0.1 + 0.2 + 0.3, 0.3 + 0.2 + 0.1));
    std::vector<double> lengths{0.1, 0.2, 0.3, 6.35, 1234.567};
    const auto added = [&] {
        double sum = 0.0;
        for (const double length : lengths)
            sum = evenly(sum + length);
        return sum;
    };
    const double sum = added();
    QVERIFY(isSame(sum, 1241.517, 5 * tol::kEvenStep));
    while (std::ranges::next_permutation(lengths).found)
        QVERIFY(isExactly(added(), sum));
}

// No answer is yes, so a check that asks for what is allowed refuses it.
void TestCompare::notANumber() {
    QVERIFY(!isSame(kNan, 1.0));
    QVERIFY(!isSame(Vec2{kNan, 0.0}, Vec2{}));
    QVERIFY(!isAtMost(kNan, 1.0));
    QVERIFY(!isAtLeast(kNan, 1.0));
    QVERIFY(!isLess(kNan, 1.0));
    QVERIFY(!isMore(kNan, 1.0));
    QVERIFY(!isNothing(kNan));
    QVERIFY(!isSomething(kNan));
    QVERIFY(!isAngleAtMost(kNan, 1.0));
    QVERIFY(!isAngleMore(kNan, 1.0));
    QVERIFY(!isExactly(kNan, kNan));
    QVERIFY(!isExactlyLess(kNan, 1.0));
    QVERIFY(!isExactlyAtMost(kNan, 1.0));
}

QTEST_APPLESS_MAIN(TestCompare)
#include "tst_compare.moc"
