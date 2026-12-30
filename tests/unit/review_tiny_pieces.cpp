// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for the pieces an import leaves out because they are too short, and for the
// length of large curves.
#include "geom/intersect.h"
#include "geom/segment.h"
#include "geom/tolerance.h"
#include "io/import_builder.h"
#include "support/test_main.h"

#include <QTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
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

// How far the points of `from` are from the nearest one of `to`, at most.
double farthest(const std::vector<Segment>& from, const std::vector<Segment>& to) {
    double most = 0.0;
    for (const Segment& segment : from)
        for (int i = 0; i <= 24; ++i) {
            const Vec2 point = segment.pointAt(i / 24.0);
            double nearest = std::numeric_limits<double>::infinity();
            for (const Segment& other : to)
                nearest = std::min(
                    nearest,
                    geom::distance(other.pointAt(geom::nearestParameter(other, point)), point));
            most = std::max(most, nearest);
        }
    return most;
}

} // namespace

class ReviewTinyPieces : public QObject {
    Q_OBJECT
private slots:
    void aClosedCircleStays_data();
    void aClosedCircleStays();
    void aTinyPieceDoesNotChangeTheArcAfterIt();
    void aTinyCircleStaysTiny_data();
    void aTinyCircleStaysTiny();
    void nothingMovesFarther();
    void shortArcsStayShort();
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

void ReviewTinyPieces::aTinyCircleStaysTiny_data() {
    QTest::addColumn<double>("radius");
    QTest::newRow("shorter than four tiny pieces") << 5e-7;
    QTest::newRow("longer") << 1e-6;
}

void ReviewTinyPieces::aTinyCircleStaysTiny() {
    QFETCH(double, radius);
    const double gap = 1e-13;
    const double tiny = 0.9 * geom::tol::kSamePoint;
    const auto clean =
        io::cleanContour({Segment::line({0.0, 0.0}, {10.0, gap + tiny}),
                          Segment::line({10.0, gap + tiny}, {10.0, gap}),
                          Segment::arc({10.0, gap}, {10.0, 0.0}, 4.0 * radius / gap)},
                         false);
    QVERIFY(clean.contour);
    const double height = clean.contour->bounds().height();
    QVERIFY2(height < 1e-5,
             qPrintable(QStringLiteral("a circle too small to see is %1 mm high").arg(height)));
}

void ReviewTinyPieces::nothingMovesFarther() {
    std::mt19937 random(5);
    const auto between = [&](double low, double high) {
        return std::uniform_real_distribution<double>(low, high)(random);
    };
    for (int round = 0; round < 2000; ++round) {
        const int count = 2 + int(random() % 7);
        const bool closed = random() % 2 == 0;
        const Vec2 first{between(-5.0, 5.0), between(-5.0, 5.0)};
        Vec2 at = first;
        std::vector<Segment> pieces;
        for (int i = 0; i < count; ++i) {
            const double size = std::pow(10.0, between(-7.5, 0.5));
            const double angle = between(0.0, 7.0);
            Vec2 next{at.x + size * std::cos(angle), at.y + size * std::sin(angle)};
            if (closed && i == count - 1)
                next = first;
            const double chord = geom::distance(at, next);
            if (random() % 2 == 0) {
                pieces.push_back(Segment::line(at, next));
            } else {
                // Up to a nearly full circle of 10 mm.
                const double radius = std::pow(10.0, between(-5.5, 1.0));
                const double bulge = std::max(0.5, 4.0 * radius / chord);
                pieces.push_back(Segment::arc(at, next, random() % 2 == 0 ? bulge : -bulge));
            }
            at = next;
        }
        const auto clean = io::cleanContour(pieces, closed);
        if (!clean.contour)
            continue;
        QCOMPARE(clean.contour->closed(), closed);
        const auto& kept = clean.contour->segments();
        const std::vector<Segment> now(kept.begin(), kept.end());
        const double far = std::max(farthest(pieces, now), farthest(now, pieces));
        QVERIFY2(far < 1e-5, qPrintable(QStringLiteral("round %1: %2 mm").arg(round).arg(far)));
    }
}

// Contours of one to four pieces, most of them about as long as an arc has to be to be split.
void ReviewTinyPieces::shortArcsStayShort() {
    std::mt19937 random(7);
    const auto between = [&](double low, double high) {
        return std::uniform_real_distribution<double>(low, high)(random);
    };
    const double tiny = geom::tol::kSamePoint;
    for (int round = 0; round < 200000; ++round) {
        const bool closed = random() % 2 == 0;
        const int count = 1 + int(random() % 4);
        Vec2 at{0.0, 0.0};
        geom::Bounds box;
        std::vector<Segment> pieces;
        for (int i = 0; i < count; ++i) {
            const auto kind = random() % 4;
            const double size = kind == 0   ? between(0.1, 1.0) * tiny
                                : kind == 1 ? between(1.0, 10.0)
                                            : std::pow(10.0, between(-13.0, -6.0));
            const double angle = between(0.0, 6.3);
            Vec2 next{at.x + size * std::cos(angle), at.y + size * std::sin(angle)};
            if (closed && i == count - 1)
                next = {0.0, 0.0};
            const double chord = geom::distance(at, next);
            if (kind >= 2 && chord > 0.0) {
                const double bulge = std::max(0.3, 4.0 * between(0.3, 1.5) * tiny / chord);
                pieces.push_back(Segment::arc(at, next, random() % 2 == 0 ? bulge : -bulge));
            } else {
                pieces.push_back(Segment::line(at, next));
            }
            box.include(pieces.back().bounds());
            at = next;
        }
        const auto clean = io::cleanContour(pieces, closed);
        if (!clean.contour) {
            QVERIFY(clean.vanished);
            QVERIFY(std::max(box.width(), box.height()) < 4.0 * tiny);
            continue;
        }
        QCOMPARE(clean.contour->closed(), closed);
        const geom::Bounds now = clean.contour->bounds();
        const double moved =
            std::max({std::abs(now.min.x - box.min.x), std::abs(now.min.y - box.min.y),
                      std::abs(now.max.x - box.max.x), std::abs(now.max.y - box.max.y)});
        QVERIFY2(moved < 4.0 * tiny,
                 qPrintable(QStringLiteral("round %1: %2 mm").arg(round).arg(moved)));
        for (const Segment& piece : clean.contour->segments())
            QVERIFY2(
                piece.length() >= tiny,
                qPrintable(
                    QStringLiteral("round %1: a piece of %2 mm").arg(round).arg(piece.length())));
    }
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

HOBEL_TEST_MAIN(ReviewTinyPieces)
#include "review_tiny_pieces.moc"
