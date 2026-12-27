// SPDX-License-Identifier: EUPL-1.2
#include "geom/boolean.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include "oracle/oracle.h"
#include "support/test_main.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;
using Op = BooleanOperation;

namespace {

// Areas are sums of many segment areas, each exact to rounding of coordinates of a
// few units. This allows for that and nothing more.
constexpr double kAreaSlack = 1e3 * tol::kLength * tol::kSamePoint;

Contour rect(double x0, double y0, double x1, double y1) {
    return *ContourBuilder({x0, y0}).lineTo({x1, y0}).lineTo({x1, y1}).lineTo({x0, y1}).close();
}

Contour circle(Vec2 centre, double radius) {
    return *ContourBuilder(centre + Vec2{radius, 0})
                .arcTo(centre - Vec2{radius, 0}, 1.0)
                .arcTo(centre + Vec2{radius, 0}, 1.0)
                .close();
}

Region region(std::vector<Contour> contours, FillRule rule = FillRule::EvenOdd) {
    return {std::move(contours), rule};
}

double area(const std::vector<Contour>& contours) {
    double sum = 0.0;
    for (const Contour& c : contours)
        sum += c.signedArea();
    return sum;
}

int count(const std::vector<Contour>& contours, double sign) {
    int n = 0;
    for (const Contour& c : contours)
        n += c.signedArea() * sign > 0.0;
    return n;
}

oracle::Point toOracle(Vec2 p) {
    return {p.x, p.y};
}

oracle::Region toOracle(const std::vector<Contour>& contours) {
    oracle::Region out;
    for (const Contour& c : contours) {
        oracle::Contour o{toOracle(c.start()), {}};
        for (const Segment& s : c.segments()) {
            switch (s.kind()) {
            case Segment::Kind::Line:
                o.segments.push_back({oracle::Segment::Kind::line, toOracle(s.end())});
                break;
            case Segment::Kind::Arc:
                o.segments.push_back({oracle::Segment::Kind::arc, toOracle(s.end()), s.bulge()});
                break;
            case Segment::Kind::Cubic:
                o.segments.push_back({oracle::Segment::Kind::cubic, toOracle(s.end()), 0.0,
                                      toOracle(s.control1()), toOracle(s.control2())});
                break;
            }
        }
        out.push_back(std::move(o));
    }
    return out;
}

// Direction in which a segment leaves its start, seen at `radius` from it. Unlike
// the tangent this also orders segments that touch there.
double leaving(const Segment& s, double radius) {
    double low = 0.0, high = 1.0;
    for (int i = 0; i < 60; ++i) {
        const double mid = 0.5 * (low + high);
        (distance(s.start(), s.pointAt(mid)) > radius ? high : low) = mid;
    }
    const Vec2 d = s.pointAt(high) - s.start();
    return std::atan2(d.y, d.x);
}

// Where contours pass through the same point, they must not cross there either:
// seen around the point, one pass must not separate the two ends of another.
QString cornerCrossing(const std::vector<Contour>& contours) {
    struct Pass {
        Vec2 point;
        const Segment* in;
        const Segment* out;
    };
    std::vector<Pass> passes;
    for (const Contour& c : contours)
        for (std::size_t i = 0; i < c.segments().size(); ++i)
            passes.push_back({c.segments()[i].start(),
                              &c.segments()[(i + c.segments().size() - 1) % c.segments().size()],
                              &c.segments()[i]});
    for (std::size_t i = 0; i < passes.size(); ++i)
        for (std::size_t j = i + 1; j < passes.size(); ++j) {
            const Pass& p = passes[i];
            const Pass& q = passes[j];
            if (distance(p.point, q.point) > tol::kSamePoint)
                continue;
            const double radius =
                0.25 * std::min({p.in->length(), p.out->length(), q.in->length(), q.out->length()});
            const auto turn = [&](double from, double to) {
                const double t = std::remainder(to - from, 2 * pi);
                return t < 0 ? t + 2 * pi : t;
            };
            const double pin = leaving(p.in->reversed(), radius), pout = leaving(*p.out, radius);
            const double qin = leaving(q.in->reversed(), radius), qout = leaving(*q.out, radius);
            // At this radius a gap of 2 kSamePoint is this angle. Directions closer
            // than that cannot be told apart, nor can whether they cross.
            const double blur = 2 * tol::kSamePoint / radius;
            const auto apart = [&](double x, double y) {
                return std::min(turn(x, y), turn(y, x)) > blur;
            };
            if (!apart(pin, qin) || !apart(pin, qout) || !apart(pout, qin) || !apart(pout, qout))
                continue;
            const double span = turn(pout, pin);
            const bool qinBetween = turn(pout, qin) < span, qoutBetween = turn(pout, qout) < span;
            if (qinBetween != qoutBetween)
                return QStringLiteral("%1, %2 (corner)").arg(p.point.x).arg(p.point.y);
        }
    return {};
}

// Contours of a result may touch, but not cross. A meeting inside both segments at a
// clear angle is a crossing. Tangent touches meet at an angle of nearly zero.
constexpr double kClearSine = 1e3 * tol::kSamePoint;

QString firstCrossing(const std::vector<Contour>& contours) {
    std::vector<Segment> all;
    for (const Contour& c : contours)
        all.insert(all.end(), c.segments().begin(), c.segments().end());
    for (std::size_t i = 0; i < all.size(); ++i)
        for (std::size_t j = i + 1; j < all.size(); ++j)
            for (const Meeting& m : meetings(all[i], all[j])) {
                if (m.ta == 0.0 || m.ta == 1.0 || m.tb == 0.0 || m.tb == 1.0)
                    continue;
                const Vec2 da = all[i].derivativeAt(m.ta), db = all[j].derivativeAt(m.tb);
                if (std::abs(cross(da, db)) > kClearSine * length(da) * length(db))
                    return QStringLiteral("%1, %2").arg(m.point.x).arg(m.point.y);
            }
    return cornerCrossing(contours);
}

struct Random {
    std::mt19937_64 engine;
    explicit Random(unsigned long long seed) : engine(seed) {}
    double between(double low, double high) {
        return low + (high - low) * (static_cast<double>(engine() >> 11) * 0x1p-53);
    }
    int below(int n) { return static_cast<int>(between(0, n - 1e-9)); }
};

// Shapes made to provoke the hard cases. Style 0 puts every point on a coarse
// grid, so edges coincide and corners land on other edges. Style 1 moves those
// points by up to 1.5 kSamePoint, so they nearly coincide. Style 2 is free.
std::vector<Contour> randomShape(Random& r, int style) {
    const double nudge = 1.5 * tol::kSamePoint;
    auto point = [&] {
        Vec2 p{r.between(0, 8), r.between(0, 8)};
        if (style < 2)
            p = {std::round(p.x), std::round(p.y)};
        if (style == 1)
            p = p + Vec2{r.between(-nudge, nudge), r.between(-nudge, nudge)};
        return p;
    };
    std::vector<Contour> out;
    const int contours = 1 + r.below(3);
    while (static_cast<int>(out.size()) < contours) {
        const int kind = r.below(3);
        if (kind == 0) {
            double radius = style < 2 ? std::round(r.between(1, 3)) : r.between(0.5, 3);
            if (style == 1)
                radius += r.between(-nudge, nudge);
            out.push_back(circle(point(), radius));
        } else if (kind == 1) {
            const Vec2 a = point(), b = point();
            if (a.x != b.x && a.y != b.y)
                out.push_back(rect(a.x, a.y, b.x, b.y));
        } else {
            // Quarter and half circles, so that arcs of different shapes coincide.
            const double bulges[] = {0.0, 1.0, -1.0, std::tan(pi / 8), -std::tan(pi / 8)};
            ContourBuilder builder(point());
            const int pieces = 2 + r.below(4);
            for (int i = 0; i < pieces; ++i) {
                const double what = r.between(0, 3);
                if (what < 1.3)
                    builder.lineTo(point());
                else if (what < 2.2)
                    builder.arcTo(point(), style < 2 ? bulges[r.below(5)] : r.between(-1.5, 1.5));
                else
                    builder.cubicTo(point(), point(), point());
            }
            if (auto c = builder.close())
                out.push_back(std::move(*c));
        }
    }
    return out;
}

} // namespace

class TestBoolean : public QObject {
    Q_OBJECT
private slots:
    void overlappingSquares();
    void sharedEdges();
    void sameShape();
    void holes();
    void touchingCircles();
    void lensesThroughTwoPoints();
    void lettersUnderNonZero();
    void selfCrossing();
    void uncutSegmentsStay();
    void cutsAfterCuts();
    void shortEdgeAtCorner();
    void majorArcsAfterSnapping();
    void partsLimit();
    void tooManyPartsEndEarly();
    void refusals();
    void againstOracle();
    void areaIdentities();
    void pieceAtTheMarginOfARay();
    void longLineOfLetters();
    void doubledShapes_data();
    void doubledShapes();
    void doubledShapesAtRandom_data();
    void doubledShapesAtRandom();
    void sidesOfAFewTolerances();
};

void TestBoolean::overlappingSquares() {
    const Region a = region({rect(0, 0, 2, 2)}), b = region({rect(1, 1, 3, 3)});
    const auto u = combine(Op::Union, a, b);
    const auto i = combine(Op::Intersection, a, b);
    const auto d = combine(Op::Difference, a, b);
    QVERIFY(u && i && d);
    QCOMPARE(u->size(), 1u);
    QCOMPARE(i->size(), 1u);
    QCOMPARE(d->size(), 1u);
    QVERIFY(std::abs(area(*u) - 7) < kAreaSlack);
    QVERIFY(std::abs(area(*i) - 1) < kAreaSlack);
    QVERIFY(std::abs(area(*d) - 3) < kAreaSlack);
    QCOMPARE((*u)[0].segments().size(), 8u);
    QCOMPARE((*i)[0].segments().size(), 4u);
    QCOMPARE((*d)[0].segments().size(), 6u);
}

void TestBoolean::sharedEdges() {
    // Side by side, then one on top of the other, sharing part of an edge.
    const auto beside = combine(Op::Union, region({rect(0, 0, 1, 1)}), region({rect(1, 0, 2, 1)}));
    QVERIFY(beside);
    QCOMPARE(beside->size(), 1u);
    QVERIFY(std::abs(area(*beside) - 2) < kAreaSlack);
    const auto stacked = combine(Op::Union, region({rect(0, 0, 2, 1)}), region({rect(1, 1, 3, 2)}));
    QVERIFY(stacked);
    QCOMPARE(stacked->size(), 1u);
    QVERIFY(std::abs(area(*stacked) - 4) < kAreaSlack);
    // Sharing only an edge, the intersection is empty and the difference unchanged.
    const auto none =
        combine(Op::Intersection, region({rect(0, 0, 1, 1)}), region({rect(1, 0, 2, 1)}));
    QVERIFY(none);
    QVERIFY(none->empty());
    const auto same =
        combine(Op::Difference, region({rect(0, 0, 1, 1)}), region({rect(1, 0, 2, 1)}));
    QVERIFY(same);
    QCOMPARE(same->size(), 1u);
    QVERIFY(std::abs(area(*same) - 1) < kAreaSlack);
    // An edge within kSamePoint of another is the same edge, in any direction.
    for (double angle = 0; angle < 2 * pi; angle += pi / 7) {
        const Vec2 near = rotated({0.9 * tol::kSamePoint, 0}, angle);
        const auto gapless = combine(Op::Union, region({rect(0, 0, 1, 1)}),
                                     region({rect(1 + near.x, near.y, 2, 1 + near.y)}));
        QVERIFY(gapless);
        QCOMPARE(gapless->size(), 1u);
        QVERIFY(std::abs(area(*gapless) - 2) < 10 * tol::kSamePoint);
    }
    // What is left between nearly equal shapes is too thin to keep.
    const Contour shape =
        *ContourBuilder({0, 0}).lineTo({3, 0}).arcTo({3, 2}, 0.5).lineTo({0, 2}).close();
    for (double shift : {0.5 * tol::kSamePoint, -0.9 * tol::kSamePoint, 1.5 * tol::kSamePoint}) {
        const auto sliver =
            combine(Op::Difference, region({shape}),
                    region({shape.transformed(Transform::translation({0, shift}))}));
        QVERIFY(sliver);
        QVERIFY(sliver->empty());
    }
}

void TestBoolean::sameShape() {
    const Contour shape = *ContourBuilder({0, 0})
                               .lineTo({4, 0})
                               .arcTo({4, 3}, 0.7)
                               .cubicTo({3, 5}, {1, 1}, {0, 3})
                               .close();
    const Region a = region({shape}), b = region({shape.reversed()});
    const auto u = combine(Op::Union, a, b);
    const auto i = combine(Op::Intersection, a, b);
    const auto d = combine(Op::Difference, a, b);
    QVERIFY(u && i && d);
    QCOMPARE(u->size(), 1u);
    QCOMPARE(i->size(), 1u);
    QVERIFY(d->empty());
    QVERIFY(std::abs(area(*u) - shape.signedArea()) < kAreaSlack);
    QVERIFY(std::abs(area(*i) - shape.signedArea()) < kAreaSlack);
}

void TestBoolean::holes() {
    // A frame under even-odd, whatever the direction of its contours.
    const Region frame = region({rect(0, 0, 4, 4), rect(1, 1, 3, 3)});
    const auto alone = mergeOverlaps(frame);
    QVERIFY(alone);
    QCOMPARE(count(*alone, 1), 1);
    QCOMPARE(count(*alone, -1), 1);
    QVERIFY(std::abs(area(*alone) - 12) < kAreaSlack);
    // A bar across the hole splits it in two.
    const auto barred = combine(Op::Union, frame, region({rect(-1, 1.5, 5, 2.5)}));
    QVERIFY(barred);
    QCOMPARE(count(*barred, 1), 1);
    QCOMPARE(count(*barred, -1), 2);
    QVERIFY(std::abs(area(*barred) - (12 + 2 + 2)) < kAreaSlack);
    // Cutting the bar out instead leaves two pieces.
    const auto cut = combine(Op::Difference, frame, region({rect(-1, 1.5, 5, 2.5)}));
    QVERIFY(cut);
    QCOMPARE(count(*cut, 1), 2);
    QCOMPARE(count(*cut, -1), 0);
    QVERIFY(std::abs(area(*cut) - (12 - 2)) < kAreaSlack);
    // An island in the hole stays an island.
    const auto island = combine(Op::Union, frame, region({circle({2, 2}, 0.5)}));
    QVERIFY(island);
    QCOMPARE(count(*island, 1), 2);
    QCOMPARE(count(*island, -1), 1);
}

void TestBoolean::touchingCircles() {
    const Region a = region({circle({0, 0}, 1)}), b = region({circle({2, 0}, 1)});
    const auto u = combine(Op::Union, a, b);
    QVERIFY(u);
    QVERIFY(std::abs(area(*u) - 2 * pi) < kAreaSlack);
    QVERIFY(firstCrossing(*u).isEmpty());
    const auto i = combine(Op::Intersection, a, b);
    QVERIFY(i);
    QVERIFY(i->empty());
    // One inside the other, touching from inside.
    const Region big = region({circle({0, 0}, 2)}), small = region({circle({1, 0}, 1)});
    const auto ring = combine(Op::Difference, big, small);
    QVERIFY(ring);
    QVERIFY(std::abs(area(*ring) - 3 * pi) < kAreaSlack);
    QVERIFY(firstCrossing(*ring).isEmpty());
    const auto inner = combine(Op::Intersection, big, small);
    QVERIFY(inner);
    QCOMPARE(inner->size(), 1u);
    QVERIFY(std::abs(area(*inner) - pi) < kAreaSlack);
}

// Three lenses between the same two points. At each of them three contours meet,
// and each must stay a contour of its own, so that none crosses another.
void TestBoolean::lensesThroughTwoPoints() {
    std::vector<Contour> lenses;
    for (auto [low, high] : {std::pair{-0.6, -0.3}, {-0.1, 0.1}, {0.3, 0.6}}) {
        const Contour lens =
            *ContourBuilder({0, 0}).arcTo({1, 0}, low).arcTo({0, 0}, -high).close();
        lenses.push_back(lens.signedArea() > 0 ? lens : lens.reversed());
    }
    double total = 0;
    for (const Contour& c : lenses)
        total += c.signedArea();
    for (FillRule rule : {FillRule::EvenOdd, FillRule::NonZero}) {
        const auto merged = mergeOverlaps(region(lenses, rule));
        QVERIFY(merged);
        QCOMPARE(count(*merged, 1), 3);
        QCOMPARE(count(*merged, -1), 0);
        QVERIFY(std::abs(area(*merged) - total) < kAreaSlack);
        QVERIFY(firstCrossing(*merged).isEmpty());
    }
}

void TestBoolean::lettersUnderNonZero() {
    // Font outlines: an O drawn as two contours in the same direction is a filled
    // disc under nonzero, and a ring when the inner one runs the other way.
    const Contour outer = circle({0, 0}, 2), inner = circle({0, 0}, 1);
    const auto disc = mergeOverlaps(region({outer, inner}, FillRule::NonZero));
    QVERIFY(disc);
    QCOMPARE(disc->size(), 1u);
    QVERIFY(std::abs(area(*disc) - 4 * pi) < kAreaSlack);
    const auto ring = mergeOverlaps(region({outer, inner.reversed()}, FillRule::NonZero));
    QVERIFY(ring);
    QCOMPARE(ring->size(), 2u);
    QVERIFY(std::abs(area(*ring) - 3 * pi) < kAreaSlack);
    // Strokes of a letter that overlap, like the bar and the stem of a T, and an
    // ogonek that overlaps the bowl of an ą.
    const auto tee =
        mergeOverlaps(region({rect(0, 8, 6, 9), rect(2.5, 0, 3.5, 8.5)}, FillRule::NonZero));
    QVERIFY(tee);
    QCOMPARE(tee->size(), 1u);
    QVERIFY(std::abs(area(*tee) - (6 + 8)) < kAreaSlack);
    QCOMPARE((*tee)[0].segments().size(), 8u);
    const Contour ogonek = *ContourBuilder({1.5, -0.2})
                                .cubicTo({1, -1.5}, {2.5, -1.8}, {3, -1.2})
                                .lineTo({2.2, 0.6})
                                .close();
    const auto a =
        mergeOverlaps(region({circle({1.5, 1.5}, 1.5), circle({1.5, 1.5}, 0.8).reversed(),
                              ogonek.signedArea() > 0 ? ogonek : ogonek.reversed()},
                             FillRule::NonZero));
    QVERIFY(a);
    QCOMPARE(count(*a, 1), 1);
    QCOMPARE(count(*a, -1), 1);
    QVERIFY(firstCrossing(*a).isEmpty());
}

void TestBoolean::selfCrossing() {
    // A figure of eight: two lobes of opposite direction. Under even-odd both are
    // covered, under nonzero too, as the winding number is +1 in one and -1 in the
    // other.
    const Contour eight =
        *ContourBuilder({0, 0}).lineTo({2, 2}).lineTo({2, 0}).lineTo({0, 2}).close();
    for (FillRule rule : {FillRule::EvenOdd, FillRule::NonZero}) {
        const auto merged = mergeOverlaps(region({eight}, rule));
        QVERIFY(merged);
        QCOMPARE(merged->size(), 2u);
        QCOMPARE(count(*merged, 1), 2);
        QVERIFY(std::abs(area(*merged) - 2) < kAreaSlack);
    }
    // A loop that runs around twice covers its inside twice: once filled under
    // nonzero, not at all under even-odd.
    const Contour twice = *ContourBuilder({1, 0})
                               .arcTo({-1, 0}, 1)
                               .arcTo({1, 0}, 1)
                               .arcTo({-1, 0}, 1)
                               .arcTo({1, 0}, 1)
                               .close();
    const auto nonzero = mergeOverlaps(region({twice}, FillRule::NonZero));
    QVERIFY(nonzero);
    QCOMPARE(nonzero->size(), 1u);
    QVERIFY(std::abs(area(*nonzero) - pi) < kAreaSlack);
    const auto evenOdd = mergeOverlaps(region({twice}, FillRule::EvenOdd));
    QVERIFY(evenOdd);
    QVERIFY(evenOdd->empty());
}

void TestBoolean::uncutSegmentsStay() {
    // The arc and the cubic are not touched by the square, so they come back as
    // they were. The cut line comes back as a line.
    const Segment arc = Segment::arc({4, 0}, {4, 4}, 0.6);
    const Segment cubic = Segment::cubic({4, 4}, {3, 6}, {1, 2}, {0, 4});
    const Contour shape = *Contour::fromSegments(
        {Segment::line({0, 0}, {4, 0}), arc, cubic, Segment::line({0, 4}, {0, 0})}, true);
    const auto u = combine(Op::Union, region({shape}), region({rect(1, -1, 2, 1)}));
    QVERIFY(u);
    QCOMPARE(u->size(), 1u);
    int found = 0, curved = 0;
    for (const Segment& s : (*u)[0].segments()) {
        found += s == arc || s == cubic;
        curved += s.kind() != Segment::Kind::Line;
    }
    QCOMPARE(found, 2);
    QCOMPARE(curved, 2);
    // A circle cut in half by a line gives arcs of the same circle.
    const auto half =
        combine(Op::Intersection, region({circle({0, 0}, 1)}), region({rect(-2, 0, 2, 2)}));
    QVERIFY(half);
    QCOMPARE(half->size(), 1u);
    for (const Segment& s : (*half)[0].segments())
        if (s.kind() == Segment::Kind::Arc)
            QVERIFY(std::abs(s.radius() - 1) < tol::kSamePoint);
    QVERIFY(std::abs(area(*half) - pi / 2) < kAreaSlack);
}

// From a random round on the grid with points moved by up to 1.5 kSamePoint. A
// node made by one cut lies inside a piece that runs along another, which only
// a second round of cutting splits. Without it the outline did not close.
void TestBoolean::cutsAfterCuts() {
    const Region a = region({
        *Contour::fromSegments(
            {
                Segment::cubic({6.0000005070561313, 6.9999993499898077},
                               {7.9999995405598829, 1.297336103292655e-06},
                               {6.9999999548307565, -1.3165706557173458e-06},
                               {3.9999994110230119, 4.9999997270895538}),
                Segment::cubic({3.9999994110230119, 4.9999997270895538},
                               {0.99999987288868863, 2.9999999565908553},
                               {4.9999992709840937, 4.0000004435004977},
                               {4.9999991269677562, 4.999999528964798}),
                Segment::line({4.9999991269677562, 4.999999528964798},
                              {5.0000010159859549, 5.9999996948085581}),
                Segment::cubic({5.0000010159859549, 5.9999996948085581},
                               {5.00000079167196, 3.9999985849639099},
                               {1.9999990259446117, 4.0000006360890552},
                               {5.0000001836167414, 0.99999926194780586}),
                Segment::line({5.0000001836167414, 0.99999926194780586},
                              {6.0000005070561313, 6.9999993499898077}),
            },
            true),
        *Contour::fromSegments(
            {
                Segment::arc({5.9999978855376668, 4.9999985448416195},
                             {8.5062164423277409e-07, 4.9999985448416195}, 1),
                Segment::arc({8.5062164423277409e-07, 4.9999985448416195},
                             {5.9999978855376668, 4.9999985448416195}, 1),
            },
            true),
        *Contour::fromSegments(
            {
                Segment::line({5.0000007464228391, 7.9999994394620311},
                              {1.9999995937216324, 7.9999994394620311}),
                Segment::line({1.9999995937216324, 7.9999994394620311},
                              {1.9999995937216324, 2.0000008980664865}),
                Segment::line({1.9999995937216324, 2.0000008980664865},
                              {5.0000007464228391, 2.0000008980664865}),
                Segment::line({5.0000007464228391, 2.0000008980664865},
                              {5.0000007464228391, 7.9999994394620311}),
            },
            true),
    });
    const Region b = region({
        *Contour::fromSegments(
            {
                Segment::arc({6.9999998109909729, -6.9779566252127927e-07},
                             {7.9999989719669795, 6.0000000946824104}, 1),
                Segment::cubic({7.9999989719669795, 6.0000000946824104},
                               {2.0000012879549032, 2.0000003556622823},
                               {3.9999997836192076, 1.9999991490612525},
                               {0.99999951398995723, 5.9999991369831811}),
                Segment::line({0.99999951398995723, 5.9999991369831811},
                              {3.9999998774330598, 2.0000001272583137}),
                Segment::line({3.9999998774330598, 2.0000001272583137},
                              {4.000001380289854, -1.2040940964847307e-06}),
                Segment::line({4.000001380289854, -1.2040940964847307e-06},
                              {2.000000396403407, 5.0000007860508031}),
                Segment::line({2.000000396403407, 5.0000007860508031},
                              {6.9999998109909729, -6.9779566252127927e-07}),
            },
            true),
        *Contour::fromSegments(
            {
                Segment::line({5.0000002886268353, 1.9999995557511268},
                              {2.9999997996014032, 1.9999995557511268}),
                Segment::line({2.9999997996014032, 1.9999995557511268},
                              {2.9999997996014032, 5.9999986417809543}),
                Segment::line({2.9999997996014032, 5.9999986417809543},
                              {5.0000002886268353, 5.9999986417809543}),
                Segment::line({5.0000002886268353, 5.9999986417809543},
                              {5.0000002886268353, 1.9999995557511268}),
            },
            true),
        *Contour::fromSegments(
            {
                Segment::line({1.9999987297045356, 4.9999991538590605},
                              {1.0000001139477981, 5.0000006890727526}),
                Segment::cubic({1.0000001139477981, 5.0000006890727526},
                               {3.9999998793406797, 3.9999993751104652},
                               {3.9999986216859327, 7.0000003169038969},
                               {0.99999852093714559, 7.0000005615397392}),
                Segment::line({0.99999852093714559, 7.0000005615397392},
                              {1.9999987297045356, 4.9999991538590605}),
            },
            true),
    });
    for (int op = 0; op < 3; ++op) {
        const auto result = combine(static_cast<Op>(op), a, b);
        QVERIFY(result);
        QVERIFY(firstCrossing(*result).isEmpty());
    }
}

// From a random round. The first edge is shorter than kSamePoint, so both its
// ends are one node. The cubic after it turns just past its start, and the node
// made there lies closer to that start than the corner does. The cubic must still
// start where the line before it ends, or the outline does not close.
void TestBoolean::shortEdgeAtCorner() {
    const Contour shape = *ContourBuilder({8.0000003552148993, 7.0000006344743211})
                               .lineTo({7.9999997244542813, 6.9999999167930769})
                               .cubicTo({6.9999989020221509, 7.000000462986864},
                                        {4.9999997446371172, 5.0000008935220084},
                                        {6.0000012795054802, 3.0000007726182605})
                               .close();
    const auto merged = mergeOverlaps(region({shape}));
    QVERIFY(merged);
    QCOMPARE(merged->size(), std::size_t(1));
    QVERIFY(std::abs(area(*merged) - shape.signedArea()) < 10 * tol::kSamePoint);
}

// From B's review of M1-03: a disk closed by a chord shorter than or near the
// tolerance. The chord's ends become one node, or move by up to half the
// tolerance towards a corner of the square. Rejoining the major arc with its old
// bulge between the moved ends made the disk vanish or change its radius.
void TestBoolean::majorArcsAfterSnapping() {
    for (double gap : {0x1p-10, 0x1p-19, 0x1p-21}) {
        const Contour disk = *ContourBuilder({0, 0}).arcTo({gap, 0}, 4 / gap).close();
        const Vec2 centre = disk.segments()[0].centre();
        const Contour square = rect(-1 - tol::kSamePoint / 2, 0, -tol::kSamePoint / 2, 1);
        for (int order : {0, 1, 2}) {
            std::vector<Contour> input{disk};
            if (order == 1)
                input.insert(input.begin(), square);
            if (order == 2)
                input.push_back(square);
            const auto merged = mergeOverlaps(region(input));
            QVERIFY(merged);
            const double want = disk.signedArea() + (order ? 1 : 0);
            QVERIFY2(std::abs(area(*merged) - want) < (disk.length() + 4) * tol::kSamePoint,
                     qPrintable(QStringLiteral("gap %1 order %2 area %3")
                                    .arg(gap)
                                    .arg(order)
                                    .arg(area(*merged), 0, 'g', 12)));
            for (const Contour& c : *merged)
                for (const Segment& seg : c.segments())
                    if (seg.kind() == Segment::Kind::Arc)
                        QVERIFY(distance(seg.centre(), centre) < 4 * tol::kSamePoint);
        }
    }
    // An arc beyond a half turn whose ends stay where they are comes back whole.
    const Segment major = Segment::arc({1, 0}, {0, -1}, std::tan(3 * pi / 8));
    const Contour shape = *Contour::fromSegments(
        {major, Segment::line({0, -1}, {0, 0}), Segment::line({0, 0}, {1, 0})}, true);
    const auto merged = mergeOverlaps(region({shape}));
    QVERIFY(merged);
    QCOMPARE(merged->size(), std::size_t(1));
    QVERIFY(std::ranges::count((*merged)[0].segments(), major) == 1);
}

void TestBoolean::refusals() {
    const Contour open = *ContourBuilder({0, 0}).lineTo({1, 0}).lineTo({1, 1}).open();
    QVERIFY(!mergeOverlaps(region({open})));
    QVERIFY(!combine(Op::Union, region({rect(0, 0, 1, 1)}), region({open})));
    // So far away that kSamePoint is below the spacing of doubles.
    const double far = 1e12;
    QVERIFY(!mergeOverlaps(region({rect(far, far, far + 1, far + 1)})));
    // Empty regions are fine.
    const auto nothing = combine(Op::Union, region({}), region({}));
    QVERIFY(nothing);
    QVERIFY(nothing->empty());
    const auto unchanged = combine(Op::Difference, region({rect(0, 0, 1, 1)}), region({}));
    QVERIFY(unchanged);
    QCOMPARE(unchanged->size(), 1u);
}

// Random shapes of the kinds above. Every result is checked for crossings, each
// round by the area identities |A ∪ B| + |A ∩ B| = |A| + |B| and |A \ B| + |A ∩ B| =
// |A|, and with `withOracle` every result by the independent oracle. That is slow, so
// HOBEL_TEST_ROUNDS can multiply the number of rounds for a longer run by hand.
// The sanitizer build is unoptimized and about twenty times slower. It runs a tenth
// of the rounds, which still reach every part of the code. The dev build runs all.
#if defined(__SANITIZE_ADDRESS__)
constexpr int kRoundsDivisor = 10;
#else
constexpr int kRoundsDivisor = 1;
#endif

void checkRandomRounds(unsigned long long seed, int rounds, bool withOracle) {
    rounds = (rounds + kRoundsDivisor - 1) / kRoundsDivisor *
             std::max(1, qEnvironmentVariableIntValue("HOBEL_TEST_ROUNDS"));
    int checked = 0, inconclusive = 0;
    double slowest = 0;
    for (int round = 0; round < rounds; ++round) {
        Random r(seed * 1000003ull + static_cast<unsigned long long>(round));
        const int style = round % 3;
        const Region a = region(randomShape(r, style)), b = region(randomShape(r, style));
        const auto ma = mergeOverlaps(a), mb = mergeOverlaps(b);
        QVERIFY2(ma && mb, qPrintable(QStringLiteral("round %1").arg(round)));
        double areas[3]{};
        for (int op = 0; op < 3; ++op) {
            const auto start = std::chrono::steady_clock::now();
            const auto result = combine(static_cast<Op>(op), a, b);
            slowest = std::max(
                slowest,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
            QVERIFY2(result, qPrintable(QStringLiteral("round %1 op %2").arg(round).arg(op)));
            areas[op] = area(*result);
            const QString crossing = firstCrossing(*result);
            QVERIFY2(crossing.isEmpty(), qPrintable(QStringLiteral("round %1 op %2 crosses at %3")
                                                        .arg(round)
                                                        .arg(op)
                                                        .arg(crossing)));
            if (!withOracle)
                continue;
            const auto report =
                oracle::booleanOp(toOracle(a.contours), toOracle(b.contours),
                                  static_cast<oracle::Operation>(op), toOracle(*result));
            QVERIFY2(report.verdict != oracle::Verdict::mismatch,
                     qPrintable(QStringLiteral("round %1 op %2: %3 at %4, %5")
                                    .arg(round)
                                    .arg(op)
                                    .arg(QString::fromLatin1(report.reason))
                                    .arg(report.witness.x)
                                    .arg(report.witness.y)));
            inconclusive += report.verdict == oracle::Verdict::inconclusive;
            ++checked;
        }
        // Slivers up to kSamePoint wide may disappear, along edges up to about 100 long.
        const double slack = 100 * tol::kSamePoint;
        const double A = area(*ma), B = area(*mb);
        QVERIFY2(std::abs(areas[0] + areas[1] - A - B) < slack &&
                     std::abs(areas[2] + areas[1] - A) < slack,
                 qPrintable(QStringLiteral("round %1: areas %2 %3 %4 %5 %6")
                                .arg(round)
                                .arg(A)
                                .arg(B)
                                .arg(areas[0])
                                .arg(areas[1])
                                .arg(areas[2])));
    }
    qInfo("%d rounds, %d checked by the oracle, %d inconclusive, slowest %.1f ms", rounds, checked,
          inconclusive, slowest * 1e3);
    QVERIFY(inconclusive * 4 <= checked);
}

void TestBoolean::againstOracle() {
    checkRandomRounds(20261221, 16, true);
}

void TestBoolean::areaIdentities() {
    checkRandomRounds(20261222, 400, false);
}

void TestBoolean::pieceAtTheMarginOfARay() {
    // Winding numbers are counted along rays. A piece that starts this far beyond
    // the start of a ray is close enough to need the exact test, and in doubles
    // its start less the margin is the start of the ray itself, so it must be
    // counted once, not also among those wholly beyond.
    const double margin = 4.0 * tol::kSamePoint;
    QCOMPARE((2.0 + margin) - margin, 2.0);
    const Region a = region({rect(2, 0, 10, 10)}), b = region({rect(2 + margin, 2, 12, 8)});
    const auto u = combine(Op::Union, a, b);
    const auto i = combine(Op::Intersection, a, b);
    const auto d = combine(Op::Difference, b, a);
    QVERIFY(u && i && d);
    QCOMPARE(u->size(), 1u);
    QCOMPARE(i->size(), 1u);
    QCOMPARE(d->size(), 1u);
    QVERIFY(std::abs(area(*u) - 92) < kAreaSlack);
    QVERIFY(std::abs(area(*i) - (8 - margin) * 6) < kAreaSlack);
    QVERIFY(std::abs(area(*d) - 12) < kAreaSlack);
}

void TestBoolean::longLineOfLetters() {
    // Rays along a line of text pass most of its pieces. Counted one by one this
    // took 13 s in a normal build and beyond the time limit with sanitizers.
    constexpr int kLetters = 3000;
    Region line;
    line.rule = FillRule::NonZero;
    for (int k = 0; k < kLetters; ++k) {
        const double x = 7.0 * k;
        // Stems and a bar that overlaps both, as fonts draw them, and a bar end
        // that is an arc.
        line.contours.push_back(rect(x, 0, x + 1.2, 10));
        line.contours.push_back(rect(x + 4.8, 0, x + 6, 10));
        line.contours.push_back(*ContourBuilder({x + 0.6, 4.3})
                                     .lineTo({x + 5.4, 4.3})
                                     .lineTo({x + 5.4, 5.5})
                                     .arcTo({x + 0.6, 5.5}, 0.1)
                                     .close());
    }
    const auto one = mergeOverlaps(
        region({line.contours[0], line.contours[1], line.contours[2]}, FillRule::NonZero));
    QVERIFY(one);
    QCOMPARE(one->size(), 1u);
    const double letter = area(*one);
    const auto merged = mergeOverlaps(line);
    QVERIFY(merged);
    QCOMPARE(merged->size(), std::size_t{kLetters});
    for (const Contour& c : *merged)
        QVERIFY(std::abs(c.signedArea() - letter) < kAreaSlack);
}

// 40 circles in a row, each across many of the others. The caller learns whether they are cut
// into more parts than it allows, and then nothing comes out.
void TestBoolean::partsLimit() {
    std::vector<Contour> circles;
    for (int i = 0; i < 40; ++i)
        circles.push_back(circle({i * 0.7, 0}, 10));
    const Region row = region(circles, FillRule::NonZero);
    // Two circles less than 20 apart meet twice, which makes one part more of each.
    std::size_t parts = 80;
    for (int i = 0; i < 40; ++i)
        for (int k = i + 1; k < 40; ++k)
            if ((k - i) * 0.7 < 20)
                parts += 4;
    PartsLimit wide{2 * parts};
    const auto whole = mergeOverlaps(row, {}, &wide);
    QVERIFY(whole);
    QCOMPARE(whole->size(), std::size_t(1));
    QVERIFY(!wide.isExceeded);
    PartsLimit narrow{parts / 2};
    QVERIFY(!mergeOverlaps(row, {}, &narrow));
    QVERIFY(narrow.isExceeded);
    // Far too many cuts are noticed before anything is made of them.
    PartsLimit few{2 * parts, 200};
    QVERIFY(!combine(BooleanOperation::Union, row, {}, {}, &few));
    QVERIFY(few.isExceeded);
    // So are too many parts that do not touch.
    std::vector<Contour> apart;
    for (int i = 0; i < 40; ++i)
        apart.push_back(circle({i * 30.0, 0}, 10));
    PartsLimit less{1000, 50};
    QVERIFY(!mergeOverlaps(region(apart, FillRule::NonZero), {}, &less));
    QVERIFY(less.isExceeded);
    // Fewer than their edges, so that they are not even looked at.
    PartsLimit fewer{1000, 30};
    QVERIFY(!mergeOverlaps(region(apart, FillRule::NonZero), {}, &fewer));
    QVERIFY(fewer.isExceeded);
    PartsLimit enough{1000, 1000};
    QCOMPARE(mergeOverlaps(region(apart, FillRule::NonZero), {}, &enough)->size(), std::size_t(40));
    // It says how the last call went.
    few.mostWithCuts = 2 * parts;
    QVERIFY(combine(BooleanOperation::Union, row, {}, {}, &few));
    QVERIFY(!few.isExceeded);
}

// Too many parts are noticed while they are made, not when they already fill the memory. It asks
// once for each 10,000 edges and parts, so the number of questions tells how far it came.
void TestBoolean::tooManyPartsEndEarly() {
    std::vector<Contour> apart;
    for (int i = 0; i < 20000; ++i)
        apart.push_back(circle({i % 200 * 30.0, i / 200 * 30.0}, 10));
    const Region many = region(apart, FillRule::NonZero); // 40,000 edges, 80,000 parts
    const auto asked = [&](std::size_t most) {
        int count = 0;
        PartsLimit limit{100000, most};
        const auto made = mergeOverlaps(many, [&](double) { return ++count > 0; }, &limit);
        return made || !limit.isExceeded ? -1 : count;
    };
    QCOMPARE(asked(20000), 2); // while the first half of the edges is added
    QCOMPARE(asked(40000), 6); // all edges, and the parts of the first half
    QCOMPARE(asked(80000), -1);
}

// The same rectangle several times, with corners a little more than the tolerance apart: they
// lie on the sides of the others, and those were cut there again and again.
void TestBoolean::doubledShapes_data() {
    QTest::addColumn<std::vector<std::vector<Vec2>>>("outlines");
    using Outlines = std::vector<std::vector<Vec2>>;
    const std::vector<Vec2> plain{{10, 20}, {110, 20}, {110, 80}, {10, 80}};
    QTest::newRow("three") << Outlines{plain,
                                       {{10.0000014, 19.999999},
                                        {110.0000005, 20.0000009},
                                        {109.9999999, 80.0000016},
                                        {10.0000007, 80.0000016}},
                                       {{9.9999994, 19.9999978},
                                        {109.9999994, 19.9999978},
                                        {110.0000022, 79.9999986},
                                        {10.000001, 80.0000017}}};
    QTest::newRow("four") << Outlines{plain,
                                      {{10.0000013, 19.9999985},
                                       {110.0000024, 20.0000017},
                                       {110.0000025, 80.0000004},
                                       {10.000002, 80}},
                                      {{10.0000023, 19.9999999},
                                       {109.9999977, 19.9999985},
                                       {109.9999992, 79.9999979},
                                       {9.9999997, 80.0000018}},
                                      {{9.9999979, 20.0000017},
                                       {110.0000021, 20.0000024},
                                       {109.9999991, 80.0000024},
                                       {9.9999995, 79.9999992}}};
}

void TestBoolean::doubledShapes() {
    QFETCH(std::vector<std::vector<Vec2>>, outlines);
    Region doubled = region({}, FillRule::NonZero);
    for (const std::vector<Vec2>& p : outlines)
        doubled.contours.push_back(
            *ContourBuilder(p[0]).lineTo(p[1]).lineTo(p[2]).lineTo(p[3]).close());
    const auto merged = mergeOverlaps(doubled);
    QVERIFY(merged);
    QCOMPARE(merged->size(), 1u);
    QVERIFY(std::abs(area(*merged) - 6000.0) < 1e-3);
}

void TestBoolean::doubledShapesAtRandom_data() {
    QTest::addColumn<int>("sides"); // Lines, arcs, cubics
    QTest::addColumn<int>("cases");
    QTest::newRow("lines") << 0 << 300;
    QTest::newRow("arcs") << 1 << 300;
    QTest::newRow("cubics") << 2 << 8;
}

void TestBoolean::doubledShapesAtRandom() {
    QFETCH(int, sides);
    QFETCH(int, cases);
    std::mt19937_64 engine(20261226);
    const auto between = [&](double low, double high) {
        return low + (high - low) * (double(engine() >> 11) * 0x1p-53);
    };
    for (int i = 0; i < cases; ++i) {
        const double off = std::array{5e-7, 1e-6, 2e-6, 5e-6}[std::size_t(i % 4)];
        const double width = between(5, 200);
        const double height = between(5, 200);
        const double turn = i % 8 < 4 ? 0.0 : between(0, pi);
        const int copies = 2 + int(engine() % 4);
        Region doubled = region({}, FillRule::NonZero);
        for (int copy = 0; copy < copies; ++copy) {
            std::array<Vec2, 4> p{{{0, 0}, {width, 0}, {width, height}, {0, height}}};
            for (Vec2& corner : p) {
                corner = rotated(corner, turn) + Vec2{300, 200};
                if (copy > 0)
                    corner = corner + Vec2{between(-off, off), between(-off, off)};
            }
            ContourBuilder outline(p[0]);
            if (sides == 0)
                outline.lineTo(p[1]);
            else if (sides == 1)
                outline.arcTo(p[1], 0.3);
            else
                outline.cubicTo(p[0] + (p[1] - p[0]) * 0.3 + (p[0] - p[3]) * 0.2,
                                p[1] + (p[0] - p[1]) * 0.3 + (p[1] - p[2]) * 0.2, p[1]);
            doubled.contours.push_back(*outline.lineTo(p[2]).lineTo(p[3]).close());
        }
        const double one = doubled.contours.front().signedArea();
        const auto merged = mergeOverlaps(doubled);
        QVERIFY2(merged, qPrintable(QString::number(i)));
        QVERIFY2(std::abs(area(*merged) - one) < 20 * off * (width + height),
                 qPrintable(QString::number(i)));
        QCOMPARE(merged->size(), 1u);
    }
}

// Review of M4-26: a speck 0.000003 mm across needs its cuts too, and a drawing must not be
// refused because of it.
void TestBoolean::sidesOfAFewTolerances() {
    const Contour speck = *ContourBuilder({1.5168563, 1.4816348})
                               .arcTo({1.5168538, 1.4816367}, 0.7)
                               .lineTo({1.5168571, 1.4816357})
                               .close();
    const Contour withTail = *ContourBuilder({1, 2})
                                  .lineTo({1, 1.9})
                                  .lineTo({1.414081, 1.933225})
                                  .arcTo({1.414083, 1.933227}, 0.9)
                                  .lineTo({1.414083, 1.933224})
                                  .close();
    for (const FillRule rule : {FillRule::NonZero, FillRule::EvenOdd}) {
        const auto alone = mergeOverlaps(region({speck}, rule));
        QVERIFY(alone);
        QVERIFY(alone->empty());
        const auto tail = mergeOverlaps(region({withTail}, rule));
        QVERIFY(tail);
        QVERIFY(std::abs(area(*tail) - withTail.signedArea()) <
                tol::kSamePoint * withTail.length());
        const auto beside = mergeOverlaps(region({rect(100, 100, 150, 150), speck}, rule));
        QVERIFY(beside);
        QVERIFY(std::abs(area(*beside) - 2500.0) < tol::kSamePoint * 200.0);
    }
}

HOBEL_TEST_MAIN(TestBoolean)
#include "tst_boolean.moc"
