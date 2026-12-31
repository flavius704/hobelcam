// SPDX-License-Identifier: EUPL-1.2
#include "geom/boolean.h"
#include "geom/corner.h"
#include "geom/goes_on.h"
#include "geom/offset.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <optional>
#include <vector>

using namespace hobel::geom;

namespace {

using Contours = std::optional<std::vector<Contour>>;
using Work = std::function<Contours(const GoesOn&)>;
using Treat = std::function<CornerOutcome(const Contour&, const GoesOn&)>;

// A ring of `count` arcs or lines around `centre`, uneven, so that the work is not over at once.
Contour ring(Vec2 centre, double radius, int count, double bulge) {
    const auto at = [&](int i) {
        const double angle = 2.0 * std::numbers::pi * i / count;
        const double r = radius * (1.0 + 0.02 * std::sin(37.0 * angle));
        return centre + Vec2{r * std::cos(angle), r * std::sin(angle)};
    };
    ContourBuilder builder(at(0));
    for (int i = 1; i < count; ++i)
        builder.arcTo(at(i), bulge);
    return *builder.arcTo(at(0), bulge).close();
}

Contour wave(int count) {
    ContourBuilder builder({0.0, 0.0});
    for (int i = 1; i <= count; ++i)
        builder.lineTo({0.5 * i, 3.0 * std::sin(0.3 * i)});
    return *builder.open();
}

// A curve with two tight turns that has been drawn in very many short steps.
Contour cusp(int count) {
    const Segment curve = Segment::cubic({0, 0}, {40, 30}, {0, 30}, {40, 0});
    ContourBuilder builder(curve.start());
    for (int i = 1; i < count; ++i)
        builder.lineTo(curve.pointAt(double(i) / count));
    return *builder.lineTo(curve.end()).open();
}

// Curves that go on smoothly, so that an offset takes them as one.
Contour smoothWave(int count) {
    const auto at = [](double x) { return Vec2{x, 5.0 * std::sin(x / 7.0)}; };
    const auto along = [](double x) { return Vec2{1.0, 5.0 / 7.0 * std::cos(x / 7.0)}; };
    constexpr double kStep = 3.0;
    ContourBuilder builder(at(0.0));
    for (int i = 0; i < count; ++i) {
        const double from = kStep * i;
        const double to = from + kStep;
        builder.cubicTo(at(from) + kStep / 3.0 * along(from), at(to) - kStep / 3.0 * along(to),
                        at(to));
    }
    return *builder.open();
}

// A closed comb with `count` teeth, so four corners for each.
Contour comb(int count) {
    ContourBuilder builder({0.0, 0.0});
    for (int i = 0; i < count; ++i) {
        const double x = 20.0 * i;
        builder.lineTo({x + 10.0, 0.0});
        builder.lineTo({x + 10.0, 30.0});
        builder.lineTo({x + 20.0, 30.0});
        builder.lineTo({x + 20.0, 0.0});
    }
    builder.lineTo({20.0 * count, -50.0});
    builder.lineTo({0.0, -50.0});
    return *builder.close();
}

bool isSame(const CornerOutcome& a, const CornerOutcome& b) {
    return a.contour.segments() == b.contour.segments() &&
           std::equal(a.corners.begin(), a.corners.end(), b.corners.begin(), b.corners.end(),
                      [](const CornerReport& x, const CornerReport& y) {
                          return x.vertex == y.vertex && x.result == y.result;
                      });
}

bool isSame(const Contours& a, const Contours& b) {
    if (a.has_value() != b.has_value() || (a && a->size() != b->size()))
        return false;
    for (std::size_t i = 0; a && i < a->size(); ++i)
        if ((*a)[i].segments() != (*b)[i].segments())
            return false;
    return true;
}

} // namespace

class TestGoesOn : public QObject {
    Q_OBJECT

private:
    // The same shape with and without questions, and an end at the first "no", wherever it comes.
    static void check(const Work& work) {
        const Contours alone = work({});
        QVERIFY(alone && !alone->empty());

        std::vector<double> parts;
        QVERIFY(isSame(alone, work([&](double part) {
                           parts.push_back(part);
                           return true;
                       })));
        QVERIFY2(parts.size() >= 10, qPrintable(QString::number(parts.size())));
        double last = 0.0;
        for (const double part : parts) {
            QVERIFY2(part >= last && part <= 1.0,
                     qPrintable(QStringLiteral("%1 after %2").arg(part).arg(last)));
            last = part;
        }
        // Not all of them at the start or at the end.
        QVERIFY(parts.front() < 0.3 && parts.back() > 0.6);

        const std::size_t step =
            std::max<std::size_t>(1, parts.size() / (hobel::test::kIsSanitized ? 3 : 15));
        for (std::size_t stop = parts.size(); stop > 0; stop -= std::min(stop, step)) {
            std::size_t asked = 0;
            QVERIFY(!work([&](double) { return ++asked < stop; }));
            QCOMPARE(asked, stop);
        }
    }

private slots:
    // One stretch of the work follows another, and what is shown never goes back.
    void aStretchEndsWhereTheNextBegins() {
        std::vector<double> parts;
        const GoesOn told = [&](double part) {
            parts.push_back(part);
            return true;
        };
        detail::Asking asking(told);
        for (int i = 0; i < 40; ++i) {
            for (int k = i; k <= 40; ++k) {
                const double from = i / 40.0;
                const double to = k / 40.0;
                parts.clear();
                QVERIFY(detail::stretch(told, from, to)(1.0));
                asking.begin(from, to);
                QVERIFY(asking.mayGoOn(1.0, 1'000'000'000));
                QCOMPARE(parts.size(), std::size_t(2));
                for (const double part : parts)
                    QVERIFY2(part >= to && part <= to, // QCOMPARE lets the last digits differ
                             qPrintable(QStringLiteral("%1 to %2").arg(from).arg(to)));
            }
        }
    }
    void asksAndStops_data() {
        QTest::addColumn<Work>("work");
        const Region arcs{{ring({0, 0}, 300, 1200, 0.3)}, FillRule::EvenOdd};
        const Region others{{ring({40, 10}, 300, 1200, -0.2)}, FillRule::EvenOdd};
        QTest::newRow("merge") << Work([arcs, others](const GoesOn& goesOn) {
            Region both = arcs;
            both.contours.push_back(others.contours.front());
            return mergeOverlaps(both, goesOn);
        });
        QTest::newRow("subtract") << Work([arcs, others](const GoesOn& goesOn) {
            return combine(BooleanOperation::Difference, arcs, others, goesOn);
        });
        QTest::newRow("offset outwards") << Work([arcs](const GoesOn& goesOn) {
            return offset(arcs, 1.5, OffsetCorners::Round, goesOn);
        });
        QTest::newRow("offset inwards") << Work([arcs](const GoesOn& goesOn) {
            return offset(arcs, -1.5, OffsetCorners::Sharp, goesOn);
        });
    }
    void asksAndStops() {
        QFETCH(Work, work);
        check(work);
    }

    // Functions of their own, so that they can run beside the first as other parts.
    void asksAndStopsAlongLines_data() {
        QTest::addColumn<Work>("work");
        QTest::newRow("beside a line") << Work([line = wave(1500)](const GoesOn& goesOn) {
            return parallel(line, 1.0, LineSide::Left, OffsetCorners::Round, goesOn);
        });
        QTest::newRow("beside curves") << Work([line = smoothWave(1000)](const GoesOn& goesOn) {
            return parallel(line, 2.0, LineSide::Left, OffsetCorners::Round, goesOn);
        });
        QTest::newRow("around lines") << Work([line = wave(1500)](const GoesOn& goesOn) {
            return outlineOf({line}, 1.0, OffsetCorners::Round, LineEnds::Round, goesOn);
        });
    }
    void asksAndStopsAlongLines() {
        QFETCH(Work, work);
        check(work);
    }

    void asksAndStopsWhereItIsDense_data() {
        QTest::addColumn<Work>("work");
        // What is beside so many steps in one place is united a few at a time.
        QTest::newRow("beside a dense line") << Work([line = cusp(500)](const GoesOn& goesOn) {
            return parallel(line, 4.0, LineSide::Left, OffsetCorners::Round, goesOn);
        });
        QTest::newRow("around a dense line") << Work([line = cusp(500)](const GoesOn& goesOn) {
            return outlineOf({line}, 4.0, OffsetCorners::Round, LineEnds::Round, goesOn);
        });
        const Region dense{{ring({0, 0}, 20, 1000, 0.0)}, FillRule::EvenOdd};
        QTest::newRow("a dense ring, outwards") << Work([dense](const GoesOn& goesOn) {
            return offset(dense, 4.0, OffsetCorners::Round, goesOn);
        });
        QTest::newRow("a dense ring, inwards") << Work([dense](const GoesOn& goesOn) {
            return offset(dense, -4.0, OffsetCorners::Sharp, goesOn);
        });
    }
    void asksAndStopsWhereItIsDense() {
        QFETCH(Work, work);
        check(work);
    }

    // A function each, for parts share functions, not rows.
    void asksWhileRounding() {
        asksAtCorners(
            [](const Contour& c, const GoesOn& goesOn) { return fillet(c, 1.0, {}, goesOn); });
    }
    void asksWhileBevelling() {
        asksAtCorners(
            [](const Contour& c, const GoesOn& goesOn) { return chamfer(c, 1.0, {}, goesOn); });
    }
    void asksWhileMakingDogbones() {
        CornerOptions options;
        options.radius = 1.0;
        options.largestAngle = 2.0;
        asksAtCorners([options](const Contour& c, const GoesOn& goesOn) {
            return dogbone(c, options, goesOn);
        });
    }
    void asksWhileMakingTbones() {
        CornerOptions options;
        options.radius = 1.0;
        options.largestAngle = 2.0;
        options.cutter = Side::Right;
        asksAtCorners([options](const Contour& c, const GoesOn& goesOn) {
            return tbone(c, options, TboneEdge::Longer, 0.1, {}, goesOn);
        });
    }

    // Fitting arcs to them all takes seconds in a long line.
    void asksBetweenTheCurvesOfALine() {
        const Contour line = smoothWave(2000);
        std::size_t before = 0; // the merging, which has parts of its own
        QVERIFY(parallel(line, 2.0, LineSide::Left, OffsetCorners::Round, [&](double part) {
            before += part == 0.0 ? 1 : 0;
            return true;
        }));
        QVERIFY2(before >= 10, qPrintable(QString::number(before)));
    }

private:
    static void asksAtCorners(const Treat& treat) {
        const Contour outline = comb(5000);
        const CornerOutcome alone = treat(outline, {});
        QVERIFY(alone.contour.segments().size() > outline.segments().size() + 5000);

        std::vector<double> parts;
        QVERIFY(isSame(alone, treat(outline, [&](double part) {
                           parts.push_back(part);
                           return true;
                       })));
        QVERIFY2(parts.size() >= 10, qPrintable(QString::number(parts.size())));
        QVERIFY(std::is_sorted(parts.begin(), parts.end()));
        QVERIFY(parts.front() < 0.3 && parts.back() > 0.6 && parts.back() <= 1.0);

        const std::size_t step =
            std::max<std::size_t>(1, parts.size() / (hobel::test::kIsSanitized ? 2 : 6));
        for (std::size_t stop = parts.size(); stop > 0; stop -= std::min(stop, step)) {
            std::size_t asked = 0;
            const CornerOutcome stopped = treat(outline, [&](double) { return ++asked < stop; });
            QCOMPARE(asked, stop);
            QVERIFY(isSame(stopped, CornerOutcome{outline, {}}));
        }
    }
};

HOBEL_PARTS_TEST_MAIN(TestGoesOn)
#include "tst_goes_on.moc"
