// SPDX-License-Identifier: EUPL-1.2
#include "geom/same_outline.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QTest>

using namespace hobel::geom;

namespace {

std::vector<Contour> rectangle(double width, double height, double radius = 0.0) {
    return {rectangleOutline({10.3, 20.7}, width, height, radius).value()};
}

std::vector<Contour> moved(std::vector<Contour> contours, const Transform& by) {
    for (Contour& contour : contours)
        contour = contour.transformed(by);
    return contours;
}

} // namespace

class TestSameOutline : public QObject {
    Q_OBJECT

private slots:
    void isTheSameAsItself() {
        for (const double radius : {0.0, 6.35, 20.0})
            QVERIFY(isSameOutline(rectangle(100.1, 40.0, radius), rectangle(100.1, 40.0, radius)));
        QVERIFY(isSameOutline({}, {}));
    }

    void allowsWhatRoundingChanges() {
        const auto shape = rectangle(100.1, 40.0, 6.35);
        QVERIFY(isSameOutline(shape, moved(shape, Transform::translation({1e-5, -1e-5}))));
    }

    void doesNotMindMoreNodes() {
        const Contour whole = ellipseOutline({5, 5}, 30, 12, Transform()).value();
        std::vector<Segment> halves;
        for (const Segment& segment : whole.segments()) {
            const auto [first, second] = segment.split(0.3);
            halves.push_back(first);
            halves.push_back(second);
        }
        const Contour divided = Contour::fromSegments(halves, true).value();
        QVERIFY(isSameOutline({whole}, {divided}));
        QVERIFY(isSameOutline({divided}, {whole}));
    }

    void seesEveryOtherShape() {
        const auto shape = rectangle(100.1, 40.0, 6.35);
        QVERIFY(!isSameOutline(shape, rectangle(100.2, 40.0, 6.35)));
        QVERIFY(!isSameOutline(shape, rectangle(100.1, 40.0, 6.0)));
        QVERIFY(!isSameOutline(shape, rectangle(100.1, 40.0)));
        // The same length all around.
        QVERIFY(!isSameOutline(rectangle(100.0, 40.0), rectangle(90.0, 50.0)));
        QVERIFY(!isSameOutline(shape, moved(shape, Transform::translation({0.01, 0}))));
        QVERIFY(!isSameOutline(shape, {}));
        QVERIFY(!isSameOutline(shape, {shape[0], shape[0]}));
        QVERIFY(!isSameOutline(shape, {shape[0].reversed()}));
    }

    void seesWhetherItIsClosed() {
        const std::vector<Segment> there{Segment::line({0, 0}, {10, 0}),
                                         Segment::line({10, 0}, {10, 10}),
                                         Segment::line({10, 10}, {0, 0})};
        QVERIFY(!isSameOutline({Contour::fromSegments(there, true).value()},
                               {Contour::fromSegments(there, false).value()}));
    }
};

HOBEL_TEST_MAIN(TestSameOutline)
#include "tst_same_outline.moc"
