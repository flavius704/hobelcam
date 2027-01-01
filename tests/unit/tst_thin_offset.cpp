// SPDX-License-Identifier: EUPL-1.2
#include "geom/boolean.h"
#include "geom/intersect.h"
#include "geom/offset.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;

// Two curves there and back, almost on one line. Where they cross, what is left between them can be
// a few millionths of a millimetre wide. Nobody can cut that, but the outline for a tool has to go
// around it all the same.
namespace {

// A cubic between (0, 0) and (length, 0) that goes to the right all along.
struct Side {
    double x1, y1, x2, y2;

    static double at(double a, double b, double c, double d, double t) {
        const double s = 1.0 - t;
        return s * s * s * a + 3.0 * s * s * t * b + 3.0 * s * t * t * c + t * t * t * d;
    }
    double heightAt(double x, double length) const {
        double low = 0.0;
        double high = 1.0;
        for (int i = 0; i < 60; ++i) {
            const double middle = (low + high) / 2.0;
            (at(0.0, x1, x2, length, middle) < x ? low : high) = middle;
        }
        return at(0.0, y1, y2, 0.0, low);
    }
};

struct Stretch {
    double from, to;
};

// Where the two are farther apart than what counts as nothing, each up to where they cross.
std::vector<Stretch> wideOnes(const Side& a, const Side& b, double length) {
    constexpr int kSteps = 400;
    constexpr double kWide = 1.05 * tol::kSamePoint; // between two steps it can be a little wider
    std::vector<Stretch> all;
    double begin = 0.0;
    double most = 0.0;
    double last = 0.0;
    for (int i = 1; i <= kSteps; ++i) {
        const double x = length * i / kSteps;
        const double gap = i < kSteps ? a.heightAt(x, length) - b.heightAt(x, length) : 0.0;
        if (i == kSteps || gap * last < 0.0) {
            if (most > kWide)
                all.push_back({begin, i == kSteps ? length : x - length / kSteps});
            begin = x;
            most = 0.0;
        }
        most = std::max(most, std::abs(gap));
        last = gap;
    }
    return all;
}

double nearest(const std::vector<Contour>& contours, Vec2 p) {
    double least = 1e9;
    for (const Contour& contour : contours)
        for (const Segment& segment : contour.segments())
            least = std::min(least, distance(p, segment.pointAt(nearestParameter(segment, p))));
    return least;
}

// The same numbers with every library.
double between(std::mt19937_64& random, double low, double high) {
    return low + (high - low) * double(random() >> 11) * 0x1p-53;
}

Bounds boundsOf(const std::vector<Contour>& contours) {
    Bounds all = contours.front().bounds();
    for (const Contour& contour : contours) {
        const Bounds one = contour.bounds();
        all.min = {std::min(all.min.x, one.min.x), std::min(all.min.y, one.min.y)};
        all.max = {std::max(all.max.x, one.max.x), std::max(all.max.y, one.max.y)};
    }
    return all;
}

Contour box(double x0, double y0, double x1, double y1) {
    return *ContourBuilder({x0, y0}).lineTo({x1, y0}).lineTo({x1, y1}).lineTo({x0, y1}).close();
}

} // namespace

class TestThinOffset : public QObject {
    Q_OBJECT

private slots:
    void goesAround_data() {
        QTest::addColumn<double>("size");
        QTest::addColumn<bool>("isHole");
        for (const bool isHole : {false, true}) {
            const char* const what = isHole ? "hole, " : "";
            for (const double size : {2e-6, 3e-6, 4e-6, 1e-5, 1e-4, 3e-4})
                QTest::addRow("%s%g", what, size) << size << isHole;
        }
    }
    void goesAround() {
        QFETCH(double, size);
        QFETCH(bool, isHole);
        int wide = 0;
        // Few of the thinnest ones are wide enough anywhere to count.
        const unsigned shapes = size < 3e-6 ? 150 : 60;
        for (unsigned seed = 1; seed <= shapes; ++seed) {
            std::mt19937_64 random(seed);
            const double length = between(random, 5.0, 50.0);
            const double radius = between(random, 0.5, 6.0);
            const double angle = between(random, 0.0, 2.0 * std::numbers::pi);
            const Vec2 from{between(random, -50.0, 50.0), between(random, -50.0, 50.0)};
            const Vec2 along{std::cos(angle), std::sin(angle)};
            const Vec2 up{-along.y, along.x};
            const auto place = [&](double x, double y) { return from + along * x + up * y; };
            std::array<Side, 2> sides{};
            for (Side& side : sides) {
                side.x1 = length * between(random, 0.1, 0.45);
                side.y1 = between(random, -size, size);
                side.x2 = length * between(random, 0.55, 0.9);
                side.y2 = between(random, -size, size);
            }
            const auto& [there, back] = sides;
            Region shape{{*ContourBuilder(from)
                               .cubicTo(place(there.x1, there.y1), place(there.x2, there.y2),
                                        place(length, 0.0))
                               .cubicTo(place(back.x2, back.y2), place(back.x1, back.y1), from)
                               .close()},
                         FillRule::EvenOdd};
            // Inside a large plate it is a gap that a tool in the plate must not run through.
            if (isHole)
                shape.contours.push_back(box(-150.0, -150.0, 150.0, 150.0));
            const std::vector<Stretch> parts = wideOnes(there, back, length);
            wide += int(parts.size());
            for (const OffsetCorners corners : {OffsetCorners::Round, OffsetCorners::Sharp}) {
                const auto moved = offset(shape, isHole ? -radius : radius, corners);
                QVERIFY2(moved, qPrintable(QString::number(seed)));
                for (const Stretch& part : parts) {
                    constexpr int kPlaces = 20;
                    for (int i = 0; i <= kPlaces; ++i) {
                        const double x = part.from + (part.to - part.from) * i / kPlaces;
                        const double away = nearest(*moved, place(x, 0.0));
                        QVERIFY2(std::abs(away - radius) < 2.0 * tol::kCurve,
                                 qPrintable(QStringLiteral("%1, %2 at %3: %4 and not %5")
                                                .arg(seed)
                                                .arg(int(corners))
                                                .arg(x)
                                                .arg(away)
                                                .arg(radius)));
                    }
                }
            }
        }
        QVERIFY2(wide > 20, qPrintable(QString::number(wide))); // or nothing was tried
    }

    // Like the shape from the task: the outline ended 5 mm before its end.
    void endOfAThinOne() {
        constexpr double kOff = 2.5e-6; // rad
        const Region shape{{*ContourBuilder({0.0, 0.0})
                                 .cubicTo({5.0, -5.0 * kOff}, {13.2, 5.0 * kOff}, {18.2, 0.0})
                                 .cubicTo({12.2, 0.0}, {6.0, 6.0 * kOff}, {0.0, 0.0})
                                 .close()},
                           FillRule::NonZero};
        const auto grown = offset(shape, 2.85);
        QVERIFY(grown);
        QCOMPARE(grown->size(), 1U);
        const Bounds all = boundsOf(*grown);
        QVERIFY(std::abs(all.min.x + 2.85) < tol::kCurve);
        QVERIFY(std::abs(all.max.x - 21.05) < tol::kCurve);
        QVERIFY(std::abs(all.max.y - 2.85) < tol::kCurve);
    }

    // No wider than what counts as nothing.
    void nothingStaysNothing() {
        const Contour line = *ContourBuilder({0.0, 0.0})
                                  .cubicTo({6.0, 3.0}, {12.0, -3.0}, {18.0, 0.0})
                                  .cubicTo({12.0, -3.0}, {6.0, 3.0}, {0.0, 0.0})
                                  .close();
        const Contour hair = box(0.0, 0.0, 20.0, 0.9 * tol::kSamePoint);
        for (const Contour& shape : {line, hair}) {
            const auto grown = offset({{shape}, FillRule::NonZero}, 2.0);
            QVERIFY(grown);
            QVERIFY(grown->empty());
        }
    }

    // Edges beside each other are as good as one, and what is between them is no shape of its own.
    void neighbours_data() {
        QTest::addColumn<int>("corners");
        QTest::newRow("round") << int(OffsetCorners::Round);
        QTest::newRow("sharp") << int(OffsetCorners::Sharp);
        QTest::newRow("bevel") << int(OffsetCorners::Bevel);
    }
    void neighbours() {
        QFETCH(int, corners);
        const double gap = 1.5 * tol::kSamePoint;
        const Region two{{box(0.0, 0.0, 10.0, 10.0), box(10.0 + gap, 0.0, 20.0, 10.0)},
                         FillRule::NonZero};
        const Region one{{box(0.0, 0.0, 20.0, 10.0)}, FillRule::NonZero};
        const auto grown = offset(two, 2.0, OffsetCorners(corners));
        const auto whole = offset(one, 2.0, OffsetCorners(corners));
        QVERIFY(grown && whole);
        QCOMPARE(grown->size(), 1U);
        QVERIFY(std::abs(grown->front().signedArea() - whole->front().signedArea()) < 1e-3);
    }

    // Merging leaves the same out as before, and says what.
    void tellsWhatIsLeftOut() {
        const double off = 1.5 * tol::kSamePoint;
        const Region thin{{*ContourBuilder({0.0, 0.0})
                                .cubicTo({6.0, off}, {12.0, off}, {18.0, 0.0})
                                .cubicTo({12.0, 0.0}, {6.0, 0.0}, {0.0, 0.0})
                                .close(),
                           box(0.0, 5.0, 5.0, 10.0)},
                          FillRule::NonZero};
        std::vector<Contour> slivers;
        const auto merged = mergeOverlaps(thin, slivers);
        QVERIFY(merged);
        QCOMPARE(merged->size(), 1U);
        QCOMPARE(slivers.size(), 1U);
        QVERIFY(slivers.front().signedArea() > 0.0);
        QVERIFY(std::abs(slivers.front().bounds().max.x - 18.0) < tol::kLength);
        QCOMPARE(mergeOverlaps(thin)->size(), 1U);

        // The same as a gap in a plate, by either rule, and where two plates lie on each other.
        const Contour plate = box(-10.0, -10.0, 30.0, 30.0);
        const Contour& gap = thin.contours.front();
        for (const Region& around :
             {Region{{plate, gap}, FillRule::EvenOdd}, Region{{plate, gap}, FillRule::NonZero},
              Region{{plate, gap.reversed()}, FillRule::NonZero}}) {
            const bool isGap =
                around.rule == FillRule::EvenOdd || around.contours[1].signedArea() < 0.0;
            QVERIFY(mergeOverlaps(around, slivers));
            QCOMPARE(slivers.size(), isGap ? 1U : 0U);
            QVERIFY(!isGap || slivers.front().signedArea() < 0.0);
        }
    }
};

HOBEL_TEST_MAIN(TestThinOffset)
#include "tst_thin_offset.moc"
