// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for the pieces an import leaves out because they are too short, and for the
// length of large curves.
#include "geom/segment.h"
#include "geom/tolerance.h"
#include "io/import_builder.h"

#include <QTest>

#include <cmath>
#include <limits>
#include <vector>

using namespace hobel;
using geom::Segment;
using geom::Vec2;

namespace {

constexpr double kRadius = 10.0;

// All of a circle about the origin but `gap`, from (10, gap) to (10, 0).
Segment nearlyRound(double gap) {
    return Segment::arc({kRadius, gap}, {kRadius, 0.0}, 4.0 * kRadius / gap);
}

double lengthOf(const geom::Contour& contour) {
    double sum = 0.0;
    for (const Segment& segment : contour.segments())
        sum += segment.length();
    return sum;
}

} // namespace

class ReviewTinyPieces : public QObject {
    Q_OBJECT
private slots:
    void aClosedCircleStays_data();
    void aClosedCircleStays();
    void aTinyPieceDoesNotChangeTheArcAfterIt();
    void manyTinyPiecesAreALine();
    void aRingOfTinyPiecesStays();
    void aLargeCurveThatTurnsBack();
    void lengthsWithoutANumberEnd();
};

void ReviewTinyPieces::aClosedCircleStays_data() {
    QTest::addColumn<double>("gap");
    QTest::newRow("longer than a tiny piece") << 1e-5;
    QTest::newRow("shorter than a tiny piece") << 1e-7;
}

void ReviewTinyPieces::aClosedCircleStays() {
    QFETCH(double, gap);
    const auto clean =
        io::cleanContour({nearlyRound(gap), Segment::line({kRadius, 0.0}, {kRadius, gap})}, true);
    QVERIFY2(!clean.vanished, "a circle 20 mm wide was left out as if it had no length");
    QVERIFY(clean.contour);
    QVERIFY(std::abs(clean.contour->bounds().width() - 2.0 * kRadius) < 1e-4);
}

void ReviewTinyPieces::aTinyPieceDoesNotChangeTheArcAfterIt() {
    const double gap = 5e-6;
    const double tiny = 0.9 * geom::tol::kSamePoint;
    const auto clean =
        io::cleanContour({Segment::line({20.0, 0.0}, {kRadius, gap + tiny}),
                          Segment::line({kRadius, gap + tiny}, {kRadius, gap}), nearlyRound(gap)},
                         false);
    QVERIFY(clean.contour);
    const double height = clean.contour->bounds().height();
    QVERIFY2(std::abs(height - 2.0 * kRadius) < 1e-4,
             qPrintable(QStringLiteral("a circle 20 mm high is %1 mm high").arg(height)));
}

void ReviewTinyPieces::manyTinyPiecesAreALine() {
    const double step = 0.9 * geom::tol::kSamePoint;
    constexpr int kSteps = 10000;
    std::vector<Segment> pieces;
    for (int i = 0; i < kSteps; ++i)
        pieces.push_back(Segment::line({i * step, 0.0}, {(i + 1) * step, 0.0}));
    const auto clean = io::cleanContour(pieces, false);
    QVERIFY2(clean.contour, "a line of 0.009 mm was left out");
    QVERIFY(std::abs(lengthOf(*clean.contour) - kSteps * step) <= geom::tol::kSamePoint);
}

void ReviewTinyPieces::aRingOfTinyPiecesStays() {
    // 0.002 mm wide.
    constexpr int kSides = 10000;
    const auto corner = [](int i) {
        const double angle = 2.0 * std::acos(-1.0) * (i % kSides) / kSides;
        return Vec2{0.001 * std::cos(angle), 0.001 * std::sin(angle)};
    };
    std::vector<Segment> pieces;
    for (int i = 0; i < kSides; ++i)
        pieces.push_back(Segment::line(corner(i), corner(i + 1)));
    const auto clean = io::cleanContour(pieces, true);
    QVERIFY2(clean.contour, "a ring 0.002 mm wide was left out");
}

void ReviewTinyPieces::aLargeCurveThatTurnsBack() {
    // Along x = 3t(1 - t) times the size it goes three quarters of the way out and back.
    for (const double size : {1.0, 1e5, 1e9}) {
        const double length =
            Segment::cubic({0.0, 0.0}, {size, 0.0}, {size, 0.0}, {0.0, 0.0}).length();
        QVERIFY(std::abs(length - 1.5 * size) <= 1e-14 * size);
    }
}

void ReviewTinyPieces::lengthsWithoutANumberEnd() {
    for (const double bad :
         {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
        QVERIFY(!std::isfinite(
            Segment::cubic({0.0, 0.0}, {bad, 1.0}, {2.0, bad}, {3.0, 0.0}).length()));
}

QTEST_GUILESS_MAIN(ReviewTinyPieces)
#include "review_tiny_pieces.moc"
