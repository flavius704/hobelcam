// SPDX-License-Identifier: EUPL-1.2
#include "geom/contour.h"
#include "geom/tolerance.h"

#include <cmath>
#include <cstdio>
#include <numbers>

using namespace hobel::geom;
namespace {
int failures = 0;
void check(bool good, const char* name, double value = 0) {
    if (!good) {
        ++failures;
        std::fprintf(stderr, "%s: %.17g\n", name, value);
    }
}
void arcs() {
    // All chord endpoints and midpoint rises below are binary fractions.
    // The bisector is perpendicular to the chord. The signed sagitta is -bc/2.
    for (double sign : {-1., 1.}) {
        for (double origin : {0., 0x1p28}) {
            const Vec2 p{origin, -origin};
            const double c = 0x1p-16, b = sign * 0x1p32;
            const auto s = Segment::arc(p, p + Vec2{c, 0}, b);
            const Vec2 mid = p + Vec2{c / 2, -sign * 32768};
            const auto err = distance(s.pointAt(0.5), mid);
            check(err <= tol::kSamePoint, "near-full midpoint error (mm)", err);
            const auto box = s.bounds();
            const auto excess = sign > 0 ? box.min.y - mid.y : mid.y - box.max.y;
            check(excess <= tol::kSamePoint, "near-full extremum outside box (mm)", excess);
            const auto [l, r] = s.split(0.5);
            check(l.end() == r.start(), "non-shared split");
            const double delta = l.length() + r.length() - s.length();
            check(std::abs(delta) <= tol::kLength, "near-full split length change (mm)", delta);
            // At this gap the missing circular cap has area < c².
            const double area = s.areaFrom(p);
            const double disk = std::numbers::pi * 16384. * 16384.;
            check(std::abs(sign * area - disk) <= tol::kSamePoint * s.length(),
                  "near-full area error (mm²)", sign * area - disk);

            const auto shallow = Segment::arc(p, p + Vec2{2048, 0}, sign * 0x1p-20);
            const Vec2 expected = p + Vec2{1024, -sign * 0x1p-10};
            check(distance(shallow.pointAt(0.5), expected) <= tol::kSamePoint, "shallow midpoint");
            const Transform flip{0, -2, -2, 0, 0, 0};
            const auto reflected = shallow.transformed(flip);
            check(reflected.size() == 1 && reflected.front().kind() == Segment::Kind::Arc &&
                      reflected.front().bulge() == -shallow.bulge() &&
                      distance(reflected.front().pointAt(0.5), flip(expected)) <= tol::kSamePoint,
                  "reflected shallow arc");
        }
    }
    check(Segment::arc({0, 0}, {2, 0}, tol::kFlatArc / 2).kind() == Segment::Kind::Line, "flat");
    check(Segment::arc({0, 0}, {2, 0}, tol::kFlatArc * 2).kind() == Segment::Kind::Arc, "shallow");
    // Map cubic samples back into circle space. The larger stretch bounds
    // sheet distance to the image of the radial projection.
    const auto parts =
        Segment::arc({2000, 0}, {-2000, 0}, 1).transformed(Transform::scaling(-4, 2));
    for (const auto& s : parts) {
        for (int i = 0; i <= 100; ++i) {
            const Vec2 p = s.pointAt(i / 100.);
            const double deviation = 4 * std::abs(std::hypot(p.x / 4, p.y / 2) - 2000);
            check(deviation <= tol::kCurve, "ellipse deviation", deviation);
        }
    }
}
void lengths() {
    // The cubic reduces to x(t)=3000 t²-12 t. It first travels to
    // x(1/500)=-0.012, then to 2988, for a total of 2988.024 mm.
    const auto s = Segment::cubic({0, 0}, {-4, 0}, {992, 0}, {2988, 0});
    check(std::abs(s.bounds().min.x + 0.012) <= tol::kSamePoint, "turning point");
    // Adding linear vertical motion removes the cusp, but length still
    // cannot be less than the total variation of x.
    const auto smooth = Segment::cubic({0, 0}, {-4, 0.001}, {992, 0.002}, {2988, 0.003});
    check(smooth.length() >= 2988.024 - tol::kLength, "smooth turnaround length", smooth.length());
    for (const auto& curve : {s, s.reversed()}) {
        const double measured = curve.length();
        check(std::abs(measured - 2988.024) <= tol::kLength, "turnaround length (mm)", measured);
    }
}
void twoTurns() {
    // x'(t) = 6k(t-a)(t-b) has two reversals. Sum the three
    // monotone distances using the primitive, without quadrature.
    constexpr double k = 4096;
    for (double a : {0x1p-12, 0.125, 0.5}) {
        for (double b : {a + 0x1p-11, a + 0.125, 1 - 0x1p-10}) {
            const auto x = [=](double t) {
                return k * t * (2 * t * t - 3 * (a + b) * t + 6 * a * b);
            };
            const auto s =
                Segment::cubic({0, 0}, {2 * k * a * b, 0}, {k * (4 * a * b - a - b), 0}, {x(1), 0});
            const double exact = x(a) + (x(a) - x(b)) + (x(1) - x(b));
            const auto [l, r] = s.split(0.375);
            for (double measured : {s.length(), s.reversed().length(), l.length() + r.length()})
                check(std::abs(measured - exact) <= tol::kLength, "two reversals",
                      measured - exact);
        }
    }
}

void nearFullTangents() {
    // Give the circle by its radius and the missing angle. At any point
    // the speed is the length of the arc, with velocity normal to the radius.
    constexpr double radius = 8192;
    for (double sign : {-1., 1.}) {
        for (double halfGap : {0x1p-8, 0x1p-20, 0x1p-30}) {
            const double sweep = sign * 2 * (std::numbers::pi - halfGap);
            const Vec2 start{radius * std::cos(halfGap), sign * radius * std::sin(halfGap)};
            const auto s = Segment::arc(start, {start.x, -start.y}, sign / std::tan(halfGap / 2));
            for (double t : {0., 0.125, 0.625, 0.875, 1.}) {
                const double angle = sign * halfGap + t * sweep;
                const Vec2 p{radius * std::cos(angle), radius * std::sin(angle)};
                const Vec2 v{-p.y * sweep, p.x * sweep};
                check(distance(s.pointAt(t), p) <= tol::kSamePoint, "near-full position");
                check(distance(s.derivativeAt(t), v) <= tol::kSamePoint, "near-full velocity");
            }
        }
    }
}

void translated() {
    const double d = 0x1p29;
    const auto square =
        ContourBuilder({d, d}).lineTo({d + 1, d}).lineTo({d + 1, d + 1}).lineTo({d, d + 1}).close();
    check(square && square->signedArea() == 1, "translated unit square");
    const auto circle =
        ContourBuilder({d + 1, d}).arcTo({d - 1, d}, 1).arcTo({d + 1, d}, 1).close();
    check(circle && std::abs(circle->signedArea() - std::numbers::pi) <= tol::kSamePoint,
          "translated circle");
}
} // namespace
int main() {
    arcs();
    lengths();
    twoTurns();
    nearFullTangents();
    translated();
    return failures == 0 ? 0 : 1;
}
