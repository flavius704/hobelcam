// SPDX-License-Identifier: EUPL-1.2
#include "geom/contour.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <limits>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

bool near(double a, double b, double allowed = 1e-9) {
    return std::abs(a - b) <= allowed;
}
bool near(Vec2 a, Vec2 b, double allowed = 1e-9) {
    return distance(a, b) <= allowed;
}

// Fixed seed, so a failure can be repeated.
struct Random {
    std::mt19937_64 engine{20261221};
    double between(double low, double high) {
        return low + (high - low) * (static_cast<double>(engine() >> 11) * 0x1p-53);
    }
    Vec2 point(double size = 1000.0) { return {between(-size, size), between(-size, size)}; }
};

// An arc described by centre and angles, evaluated without using Segment.
struct ReferenceArc {
    Vec2 centre;
    double radius, from, sweep;
    Vec2 at(double t) const {
        return {centre.x + radius * std::cos(from + t * sweep),
                centre.y + radius * std::sin(from + t * sweep)};
    }
    Segment segment() const { return Segment::arc(at(0), at(1), std::tan(sweep / 4)); }
    static ReferenceArc random(Random& r) {
        const double sweep = r.between(0.01, 1.5 * pi);
        return {r.point(), r.between(0.5, 500), r.between(-pi, pi),
                r.between(0, 1) < 0.5 ? sweep : -sweep};
    }
};

Segment randomCubic(Random& r) {
    return Segment::cubic(r.point(), r.point(), r.point(), r.point());
}

// Written out with powers of t, unlike the implementation.
Vec2 referenceCubic(const Segment& s, double t) {
    const Vec2 c = (s.control1() - s.start()) * 3.0;
    const Vec2 b = (s.control2() - s.control1()) * 3.0 - c;
    const Vec2 a = s.end() - s.start() - c - b;
    return ((a * t + b) * t + c) * t + s.start();
}

// Rounded rectangle 100 x 60 with corner radius 10, counter-clockwise.
Contour roundedRectangle() {
    const double q = std::tan(pi / 8);
    return *ContourBuilder({10, 0})
                .lineTo({90, 0})
                .arcTo({100, 10}, q)
                .lineTo({100, 50})
                .arcTo({90, 60}, q)
                .lineTo({10, 60})
                .arcTo({0, 50}, q)
                .lineTo({0, 10})
                .arcTo({10, 0}, q)
                .close();
}

Contour circle(Vec2 centre, double radius) {
    const Vec2 right = centre + Vec2{radius, 0};
    return *ContourBuilder(right).arcTo(centre - Vec2{radius, 0}, 1).arcTo(right, 1).close();
}

} // namespace

class TestGeom : public QObject {
    Q_OBJECT

private slots:
    void quarterArc();
    void quarterArcIsOneCubic();
    void halfCircleIsExactFarFromOrigin();
    void arcDirection();
    void majorArc();
    void flatArc();
    void degenerateArcs();
    void arcMatchesReference();
    void cubicExactCases();
    void cubicDirectionsWithCoincidentControls();
    void cubicMatchesSampling();
    void lengthOfSharpTurns();
    void lengthOfHugeCurves();
    void almostFullArcs();
    void splitKeepsShape();
    void splitKeepsMissingHandles();
    void reverseKeepsShape();
    void transformExactCases();
    void transformInverse();
    void moveAndMoveBack();
    void arcBecomesEllipseWithinTolerance();
    void hugeOrTinyArcsTerminate();
    void contourRefusesBadInput();
    void contourExactCases();
    void smallContourFarAway();
    void contourTransformProperties();
};

void TestGeom::quarterArc() {
    // Unit circle from 0 to 90 degrees. Bulge tan(90/4) = tan(22.5 degrees).
    const Segment s = Segment::arc({1, 0}, {0, 1}, std::tan(pi / 8));
    QVERIFY(near(s.centre(), {0, 0}, 1e-14));
    QVERIFY(near(s.radius(), 1, 1e-14));
    QVERIFY(near(s.sweep(), pi / 2, 1e-14));
    QVERIFY(near(s.length(), pi / 2, 1e-14));
    QVERIFY(near(s.pointAt(0.5), {std::sqrt(0.5), std::sqrt(0.5)}, 1e-14));
    QVERIFY(near(s.startDirection(), {0, 1}, 1e-14));
    QVERIFY(near(s.endDirection(), {-1, 0}, 1e-14));
    // Quarter disc.
    QVERIFY(near(s.areaFrom({0, 0}), pi / 4, 1e-14));
}

void TestGeom::quarterArcIsOneCubic() {
    // With a radius of which one cubic is good enough for a quarter.
    const double quarter = std::tan(std::numbers::pi / 8.0);
    for (const double bulge : {std::nextafter(quarter, 0.0), quarter, std::nextafter(quarter, 1.0),
                               quarter * (1.0 + 1e-15), quarter * (1.0 + 1e-12)}) {
        for (int i = 0; i < 400; ++i) {
            const double from = 0.1 * i;
            const Vec2 centre{0.3 * i, -0.7 * i};
            const auto at = [&](double angle) {
                return centre + 3.175 * Vec2{std::cos(angle), std::sin(angle)};
            };
            const Segment arc = Segment::arc(at(from), at(from + 0.5 * std::numbers::pi), bulge);
            QCOMPARE(arc.asCubics().size(), std::size_t(1));
        }
    }
}

void TestGeom::halfCircleIsExactFarFromOrigin() {
    const Segment s = Segment::arc({2510, 1300}, {2490, 1300}, 1);
    QCOMPARE(s.centre(), (Vec2{2500, 1300}));
    QCOMPARE(s.radius(), 10.0);
    // Counter-clockwise from the right end goes over the top.
    QVERIFY(near(s.bounds().max.y, 1310, 1e-12));
    QCOMPARE(s.bounds().min, (Vec2{2490, 1300}));
}

void TestGeom::arcDirection() {
    const Segment left = Segment::arc({10, 0}, {-10, 0}, 1);
    const Segment right = Segment::arc({10, 0}, {-10, 0}, -1);
    QVERIFY(near(left.pointAt(0.5), {0, 10}, 1e-14));
    QVERIFY(near(right.pointAt(0.5), {0, -10}, 1e-14));
    QVERIFY(left.areaFrom({0, 0}) > 0);
    QVERIFY(right.areaFrom({0, 0}) < 0);
}

void TestGeom::majorArc() {
    // 270 degrees of a circle of radius 2 around (5, 5), from (7, 5) to (5, 3).
    const Segment s = Segment::arc({7, 5}, {5, 3}, std::tan(3 * pi / 8));
    QVERIFY(near(s.centre(), {5, 5}, 1e-14));
    QVERIFY(near(s.length(), 3 * pi, 1e-13));
    // Reaches the top and the left side, while the bottom is its end point.
    QVERIFY(near(s.bounds().min, {3, 3}, 1e-14));
    QVERIFY(near(s.bounds().max, {7, 7}, 1e-14));
}

void TestGeom::flatArc() {
    // Chord 100 with a rise of 1e-6 at the middle: bulge = rise / half chord.
    // The radius is 50^2 / (2 * 1e-6) = 1.25e9 mm.
    const Segment s = Segment::arc({0, 0}, {100, 0}, -2e-8);
    QVERIFY(near(s.radius(), 1.25e9, 1));
    QVERIFY(near(s.pointAt(0.5), {50, 1e-6}, 1e-14));
    QVERIFY(near(s.pointAt(0.25).x, 25, 1e-12));
    // Two thirds of chord times rise, clockwise.
    QVERIFY(near(s.areaFrom({0, 0}), -2.0 / 3.0 * 100 * 1e-6, 1e-15));
    QVERIFY(near(s.length(), 100, 1e-12));
}

void TestGeom::degenerateArcs() {
    QCOMPARE(Segment::arc({0, 0}, {1, 0}, 0).kind(), Segment::Kind::Line);
    QCOMPARE(Segment::arc({1, 1}, {1, 1}, 1).kind(), Segment::Kind::Line);
    // Chord 100, so the rise is 50 times the bulge. The limit is 1e-9.
    QCOMPARE(Segment::arc({0, 0}, {100, 0}, 1.9e-11).kind(), Segment::Kind::Line);
    QCOMPARE(Segment::arc({0, 0}, {100, 0}, -1.9e-11).kind(), Segment::Kind::Line);
    QCOMPARE(Segment::arc({0, 0}, {100, 0}, -2.1e-11).kind(), Segment::Kind::Arc);
    // The largest radius a sheet can produce is still an ordinary number.
    QVERIFY(Segment::arc({0, 0}, {2e9, 0}, 1.1e-18).radius() < 1e28);
    QCOMPARE(Segment::line({1, 1}, {1, 1}).startDirection(), Vec2{});
}

void TestGeom::arcMatchesReference() {
    Random r;
    for (int i = 0; i < 5000; ++i) {
        const ReferenceArc reference = ReferenceArc::random(r);
        const Segment s = reference.segment();
        QVERIFY(near(s.centre(), reference.centre, 1e-8));
        QVERIFY(near(s.length(), reference.radius * std::abs(reference.sweep), 1e-8));
        const Bounds box = s.bounds();
        Bounds sampled;
        for (int k = 0; k <= 200; ++k) {
            const Vec2 p = reference.at(k / 200.0);
            QVERIFY(near(s.pointAt(k / 200.0), p, 1e-8));
            sampled.include(p);
        }
        // Samples are at most sweep/400 from an extreme, so they can miss it by
        // r (1 - cos(sweep / 400)).
        const double miss = reference.radius * (1 - std::cos(reference.sweep / 400)) + 1e-8;
        QVERIFY(near(box.min.x, sampled.min.x, miss) && near(box.min.y, sampled.min.y, miss));
        QVERIFY(near(box.max.x, sampled.max.x, miss) && near(box.max.y, sampled.max.y, miss));
        QVERIFY(box.min.x <= sampled.min.x + 1e-8 && box.max.y >= sampled.max.y - 1e-8);
        // Sector area, measured from the centre.
        const double sector = reference.radius * reference.radius * reference.sweep / 2;
        QVERIFY(near(s.areaFrom(reference.centre), sector, 1e-5));
    }
}

void TestGeom::cubicExactCases() {
    // A straight line written as a cubic.
    const Segment line = Segment::cubic({0, 0}, {10, 0}, {20, 0}, {30, 0});
    QVERIFY(near(line.length(), 30, 1e-9));
    QCOMPARE(line.bounds().height(), 0.0);
    // x = 3t(1-t)^2 + 3t^2(1-t) + t^3 = 3t - 3t^2 + t^3, y = 3t(1-t), so y peaks
    // at t = 1/2 with 3/4.
    const Segment hump = Segment::cubic({0, 0}, {1, 1}, {1, 1}, {1, 0});
    QVERIFY(near(hump.pointAt(0.5), {0.875, 0.75}, 1e-15));
    QVERIFY(near(hump.bounds().max, {1, 0.75}, 1e-15));
    // Integral of y dx = 3t(1-t) * 3(1-t)^2 = 9 t (1-t)^3 over 0..1 = 9/20.
    // Travelling right above the axis is clockwise, so negative.
    QVERIFY(near(hump.areaFrom({0, 0}), -0.45, 1e-15));
    // x = 3t^2 - 2t^3 is monotone and y = 3t(1-t)(1-2t) has extremes at
    // t = 1/2 -+ sqrt(3)/6 of +-sqrt(3)/6.
    const Segment wave = Segment::cubic({0, 0}, {0, 1}, {1, -1}, {1, 0});
    QVERIFY(near(wave.bounds().max.y, std::sqrt(3.0) / 6, 1e-15));
    QVERIFY(near(wave.bounds().min.y, -std::sqrt(3.0) / 6, 1e-15));
}

void TestGeom::cubicDirectionsWithCoincidentControls() {
    const Segment s = Segment::cubic({0, 0}, {0, 0}, {3, 4}, {3, 4});
    QVERIFY(near(s.startDirection(), {0.6, 0.8}, 1e-15));
    QVERIFY(near(s.endDirection(), {0.6, 0.8}, 1e-15));
}

void TestGeom::cubicMatchesSampling() {
    Random r;
    for (int i = 0; i < 300; ++i) {
        const Segment s = randomCubic(r);
        constexpr int kSteps = 4000;
        double fine = 0, coarse = 0, area = 0;
        Bounds sampled;
        Vec2 previous = s.start(), previousEven = s.start();
        for (int k = 0; k <= kSteps; ++k) {
            const Vec2 p = referenceCubic(s, double(k) / kSteps);
            sampled.include(p);
            fine += distance(previous, p);
            area += cross(previous, p) / 2;
            if (k % 2 == 0) {
                coarse += distance(previousEven, p);
                previousEven = p;
            }
            previous = p;
        }
        // The chord error falls with the square of the step, so this removes most of it.
        const double extrapolated = fine + (fine - coarse) / 3;
        QVERIFY2(near(s.length(), extrapolated, 1e-3),
                 qPrintable(QString::number(s.length() - extrapolated)));
        QVERIFY(near(s.areaFrom({0, 0}), area, 0.5));
        const Bounds box = s.bounds();
        QVERIFY(near(box.min, sampled.min, 1e-3) && near(box.max, sampled.max, 1e-3));
        QVERIFY(box.min.x <= sampled.min.x + 1e-9 && box.min.y <= sampled.min.y + 1e-9);
        QVERIFY(box.max.x >= sampled.max.x - 1e-9 && box.max.y >= sampled.max.y - 1e-9);
    }
}

void TestGeom::lengthOfSharpTurns() {
    // x = k/2 (t - turn)^2 and y = width t. The speed is sqrt(u^2 + width^2) with
    // u = k (t - turn), which has a known integral.
    const auto integral = [](double u, double width) {
        return 0.5 * (u * std::hypot(u, width) + width * width * std::asinh(u / width));
    };
    Random r;
    for (int i = 0; i < 3000; ++i) {
        const double k = 6000;
        const double turn = r.between(-0.1, 1.1);
        const double width = std::pow(10.0, r.between(-7, 3));
        const Vec2 p1{-k * turn / 3, width / 3};
        const Vec2 p2{p1.x * 2 + k / 6, width * 2 / 3};
        const Transform turned = Transform::rotationDegrees(r.between(0, 360));
        const Segment s =
            Segment::cubic({0, 0}, p1, p2, {k / 2 - k * turn, width}).transformed(turned).front();
        const double exact = (integral(k * (1 - turn), width) - integral(-k * turn, width)) / k;
        QVERIFY2(near(s.length(), exact, tol::kLength),
                 qPrintable(QStringLiteral("turn %1 width %2 error %3")
                                .arg(turn)
                                .arg(width)
                                .arg(s.length() - exact)));
    }
}

void TestGeom::lengthOfHugeCurves() {
    // As above, up to the largest coordinates a document can hold and beyond. Asking for
    // more than rounding allows took seconds for a single curve.
    const auto integral = [](double u, double width) {
        return 0.5 * (u * std::hypot(u, width) + width * width * std::asinh(u / width));
    };
    Random r;
    for (int i = 0; i < 20000; ++i) {
        const double k = std::pow(10.0, r.between(4, 12));
        const double turn = r.between(-0.1, 1.1);
        const double width = k * std::pow(10.0, r.between(-9, 0));
        const Vec2 p1{-k * turn / 3, width / 3};
        const Vec2 p2{p1.x * 2 + k / 6, width * 2 / 3};
        const Segment s = Segment::cubic({0, 0}, p1, p2, {k / 2 - k * turn, width});
        const double exact = (integral(k * (1 - turn), width) - integral(-k * turn, width)) / k;
        QVERIFY2(near(s.length(), exact, tol::kLength + 3e-14 * k),
                 qPrintable(QStringLiteral("size %1 turn %2 width %3 error %4")
                                .arg(k)
                                .arg(turn)
                                .arg(width)
                                .arg(s.length() - exact)));
    }
    // Straight, but with uneven speed.
    QVERIFY(near(Segment::cubic({0, 0}, {1e8, 0}, {2e8, 0}, {1e9, 0}).length(), 1e9, 1e-4));

    // Numbers this large give no length, but must not take forever.
    const double infinity = std::numeric_limits<double>::infinity();
    for (const double size : {1e155, 1e200, 1e307, infinity, std::nan("")}) {
        const double length =
            Segment::cubic({0, 0}, {size, -size}, {-size, size}, {size, 1}).length();
        QVERIFY(!(length < 1e155));
    }
}

void TestGeom::almostFullArcs() {
    // Circles through two points that are `gap` apart, against the centre form.
    Random r;
    for (int i = 0; i < 3000; ++i) {
        const double radius = std::pow(10.0, r.between(-1, 4));
        const double gap = radius * std::pow(10.0, r.between(-9, -1));
        const double half = std::asin(gap / 2 / radius); // of the angle left open
        const Vec2 start{radius * std::cos(half), radius * std::sin(half)};
        const Vec2 end{start.x, -start.y};
        const Segment s = Segment::arc(start, end, 1 / std::tan(half / 2));
        for (double t : {0.01, 0.3, 0.5, 0.75, 0.999}) {
            const Vec2 p = rotated({radius, 0}, half + t * 2 * (pi - half));
            const double allowed = 1e-14 * radius;
            QVERIFY(near(s.pointAt(t), p, allowed));
            const auto [a, b] = s.split(t);
            // At 0.999 the first part is almost full too. Its chord is short, which
            // magnifies the rounding of the shared point about 1000 times.
            QVERIFY(near(a.length() + b.length(), s.length(), 100 * allowed));
        }
    }
}

// A control point at its end stays exactly there, or rounding would give the piece a direction.
void TestGeom::splitKeepsMissingHandles() {
    const Vec2 a{15.3, 8.7}, b{21.3, 16.7}, c{33.1, 8.7};
    for (int i = 1; i < 1000; ++i) {
        const double t = i / 1000.0;
        QCOMPARE(Segment::cubic(a, a, b, c).split(t).first.control1(), a);
        QCOMPARE(Segment::cubic(a, b, c, c).split(t).second.control2(), c);
    }
}

void TestGeom::splitKeepsShape() {
    Random r;
    for (int i = 0; i < 3000; ++i) {
        const Segment s = i % 3 == 0   ? Segment::line(r.point(), r.point())
                          : i % 3 == 1 ? ReferenceArc::random(r).segment()
                                       : randomCubic(r);
        const double t = r.between(0.01, 0.99);
        const auto [first, second] = s.split(t);
        QCOMPARE(first.start(), s.start());
        QCOMPARE(first.end(), second.start());
        QCOMPARE(second.end(), s.end());
        for (double u : {0.1, 0.5, 0.9}) {
            QVERIFY(near(first.pointAt(u), s.pointAt(u * t), 1e-8));
            QVERIFY(near(second.pointAt(u), s.pointAt(t + u * (1 - t)), 1e-8));
        }
        QVERIFY(near(first.length() + second.length(), s.length(), 1e-6));
    }
}

void TestGeom::reverseKeepsShape() {
    Random r;
    for (int i = 0; i < 1000; ++i) {
        const Segment s = i % 2 ? ReferenceArc::random(r).segment() : randomCubic(r);
        QCOMPARE(s.reversed().reversed(), s);
        QVERIFY(near(s.reversed().pointAt(0.3), s.pointAt(0.7), 1e-8));
        QVERIFY(near(s.reversed().startDirection(), -s.endDirection(), 1e-9));
        QVERIFY(near(s.reversed().areaFrom({1, 2}), -s.areaFrom({1, 2}), 1e-6));
    }
}

void TestGeom::transformExactCases() {
    const Transform quarter = Transform::rotationDegrees(90, {10, 10});
    QCOMPARE(quarter({20, 10}), (Vec2{10, 20}));
    QCOMPARE(Transform::rotationDegrees(-270, {10, 10}), quarter);
    QCOMPARE(Transform::rotationDegrees(720), Transform{});
    QCOMPARE(Transform::scaling(2, 3, {1, 1})({2, 2}), (Vec2{3, 4}));
    // First move, then rotate.
    const Transform both = compose(Transform::rotationDegrees(90), Transform::translation({1, 0}));
    QCOMPARE(both({1, 0}), (Vec2{0, 2}));
    QCOMPARE(Transform::scaling(-3, 2).largestScale(), 3.0);
    // A shear by 1 has singular values (sqrt(5) +- 1) / 2.
    QVERIFY(near((Transform{1, 0, 1, 1, 0, 0}).largestScale(), (std::sqrt(5.0) + 1) / 2, 1e-15));

    QVERIFY(Transform::rotationDegrees(33).keepsCircles());
    QVERIFY(Transform::scaling(-2, 2).keepsCircles());
    QVERIFY(!Transform::scaling(1, 1.000001).keepsCircles());
    QVERIFY(!(Transform{1, 0, 0.001, 1, 0, 0}).keepsCircles());
}

void TestGeom::transformInverse() {
    QVERIFY(!Transform::scaling(0, 1).inverse());
    QVERIFY(!(Transform{1, 2, 2, 4, 0, 0}).inverse());
    Random r;
    for (int i = 0; i < 1000; ++i) {
        const Transform t =
            compose(Transform::rotationDegrees(r.between(-360, 360), r.point()),
                    Transform::scaling(r.between(0.1, 10), r.between(-10, -0.1), r.point()));
        const Vec2 p = r.point();
        QVERIFY(near((*t.inverse())(t(p)), p, 1e-8));
    }
}

void TestGeom::moveAndMoveBack() {
    Random r;
    const Contour original = roundedRectangle();
    Contour moved = original;
    for (int i = 0; i < 1000; ++i) {
        const Vec2 by = r.point(2500);
        moved =
            moved.transformed(Transform::translation(by)).transformed(Transform::translation(-by));
    }
    for (std::size_t i = 0; i < original.segments().size(); ++i) {
        const Segment& a = original.segments()[i];
        const Segment& b = moved.segments()[i];
        QCOMPARE(b.kind(), a.kind());
        QVERIFY(near(a.start(), b.start(), 1e-9));
        // What bulges are kept for: moving never changes a bulge.
        if (a.kind() == Segment::Kind::Arc)
            QCOMPARE(b.bulge(), a.bulge());
    }
}

void TestGeom::arcBecomesEllipseWithinTolerance() {
    Random r;
    for (int i = 0; i < 300; ++i) {
        const double sx = r.between(0.2, 5), sy = r.between(0.2, 5);
        const ReferenceArc reference{
            {0, 0}, r.between(1, 500), r.between(-pi, pi), r.between(-1.5 * pi, 1.5 * pi)};
        const Segment arc = reference.segment();
        const Transform stretch = Transform::scaling(sx, sy);
        const auto parts = arc.transformed(stretch);
        QCOMPARE(parts.front().start(), stretch(arc.start()));
        QCOMPARE(parts.back().end(), stretch(arc.end()));
        for (std::size_t k = 0; k < parts.size(); ++k) {
            QCOMPARE(parts[k].kind(), Segment::Kind::Cubic);
            if (k > 0)
                QCOMPARE(parts[k].start(), parts[k - 1].end());
            for (int u = 0; u <= 50; ++u) {
                // Undo the stretch. The point must lie on the circle, and an
                // error there grows by at most the larger scale.
                const Vec2 p = parts[k].pointAt(u / 50.0);
                const double off = std::abs(std::hypot(p.x / sx, p.y / sy) - reference.radius);
                QVERIFY(off * std::min(sx, sy) <= tol::kCurve);
                QVERIFY(off * std::max(sx, sy) <= tol::kCurve * 1.001);
            }
        }
    }
    // Four cubics are not enough at 500 mm.
    const Segment half = Segment::arc({500, 0}, {-500, 0}, 1);
    QVERIFY(half.transformed(Transform::scaling(1, 1.5)).size() > 2);
}

void TestGeom::hugeOrTinyArcsTerminate() {
    const Transform stretch = Transform::scaling(1, 2);
    QVERIFY(!Segment::arc({0, 0}, {1, 0}, 1e-320).transformed(stretch).empty());
    QVERIFY(!Segment::arc({0, 0}, {1, 0}, 1e300).transformed(stretch).empty());
    QVERIFY(Segment::arc({0, 0}, {1e200, 0}, 1).transformed(stretch).size() <= 4096);
}

void TestGeom::contourRefusesBadInput() {
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    QVERIFY(!Contour::fromSegments({}, false));
    QVERIFY(!ContourBuilder({0, 0}).close());
    // A gap, however small.
    QVERIFY(!Contour::fromSegments(
        {Segment::line({0, 0}, {1, 0}), Segment::line({1, 1e-12}, {2, 0})}, false));
    QVERIFY(!Contour::fromSegments({Segment::line({0, 0}, {1, 0})}, true));
    QVERIFY(!ContourBuilder({0, 0}).lineTo({nan, 0}).open());
    QVERIFY(!ContourBuilder({0, 0}).arcTo({1, 0}, nan).open());
    QVERIFY(!ContourBuilder({0, 0}).arcTo({1, 0}, std::numeric_limits<double>::infinity()).open());
    QVERIFY(!ContourBuilder({0, 0}).cubicTo({nan, 0}, {0, 0}, {1, 1}).open());
}

void TestGeom::contourExactCases() {
    const Contour c = roundedRectangle();
    // 100 * 60 minus the four corners, 4 r^2 - pi r^2.
    QVERIFY(near(c.signedArea(), 6000 - (400 - 100 * pi), 1e-10));
    QVERIFY(near(c.length(), 2 * 80 + 2 * 40 + 20 * pi, 1e-10));
    QVERIFY(near(c.bounds().min, {0, 0}, 1e-12));
    QVERIFY(near(c.bounds().max, {100, 60}, 1e-12));
    QVERIFY(near(c.reversed().signedArea(), -c.signedArea(), 1e-10));

    const Contour ring = circle({500, 500}, 500);
    QVERIFY(near(ring.signedArea(), pi * 250000, 1e-6));
    QVERIFY(near(ring.length(), 1000 * pi, 1e-10));
    QVERIFY(near(ring.bounds().max, {1000, 1000}, 1e-11));

    const Contour triangle = *ContourBuilder({0, 0}).lineTo({4, 0}).lineTo({0, 3}).close();
    QCOMPARE(triangle.segments().size(), std::size_t(3));
    QCOMPARE(triangle.signedArea(), 6.0);
    QCOMPARE(ContourBuilder({0, 0}).lineTo({4, 0}).lineTo({0, 3}).open()->signedArea(), 0.0);
}

void TestGeom::smallContourFarAway() {
    // One square micrometre, 10 m from the origin.
    const Vec2 o{10000, 10000};
    const Contour square = *ContourBuilder(o)
                                .lineTo(o + Vec2{0.0009765625, 0})
                                .lineTo(o + Vec2{0.0009765625, 0.0009765625})
                                .lineTo(o + Vec2{0, 0.0009765625})
                                .close();
    QCOMPARE(square.signedArea(), 0.0009765625 * 0.0009765625);
}

void TestGeom::contourTransformProperties() {
    Random r;
    const Contour c = roundedRectangle();
    for (int i = 0; i < 300; ++i) {
        const double scale = r.between(0.1, 5);
        const Transform t = compose(Transform::rotationDegrees(r.between(-180, 180), r.point()),
                                    Transform::scaling(-scale, scale, r.point()));
        const Contour changed = c.transformed(t);
        // Mirrored, so the direction flips.
        QVERIFY(near(changed.signedArea(), -c.signedArea() * scale * scale, 1e-5));
        QVERIFY(near(changed.length(), c.length() * scale, 1e-7));
        QCOMPARE(changed.segments().size(), c.segments().size());
        // Also checks that the parts still join exactly.
        QVERIFY(Contour::fromSegments(changed.segments(), true));
        const Contour stretched = c.transformed(Transform::scaling(2, 0.5));
        QVERIFY(near(stretched.signedArea(), c.signedArea(), 0.1));
        QVERIFY(Contour::fromSegments(stretched.segments(), true));
    }
}

HOBEL_TEST_MAIN(TestGeom)
#include "tst_geom.moc"
