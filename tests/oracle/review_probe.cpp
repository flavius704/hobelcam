// SPDX-License-Identifier: EUPL-1.2
// Random fixtures by A for reviewing the oracle. Expected shapes are derived
// here, not taken from selftest.cpp. Usage: review_probe [seed] [rounds]
#include "oracle.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>
using namespace oracle;
using K = Segment::Kind;
static int bad = 0, n = 0, seed = 0;
static std::mt19937 rng;
static double u(double a, double b) {
    return a + (b - a) * (double(rng()) / 4294967296.0);
}
static const char* name(Verdict v) {
    return v == Verdict::pass ? "pass" : v == Verdict::mismatch ? "mismatch" : "inconclusive";
}
static void expect(const char* what, double param, Report r, Verdict want) {
    ++n;
    if (r.verdict != want) {
        ++bad;
        if (bad < 25)
            std::printf("%s(%g): wanted %s, got %s: %s at %.9g %.9g\n", what, param, name(want),
                        name(r.verdict), r.reason, r.witness.x, r.witness.y);
    }
}
struct Place {
    double c, s, x, y;
    Point operator()(Point p) const { return {c * p.x - s * p.y + x, s * p.x + c * p.y + y}; }
};
static Region put(Region r, Place t) {
    for (auto& c : r) {
        c.start = t(c.start);
        for (auto& s : c.segments) {
            s.end = t(s.end);
            s.first = t(s.first);
            s.second = t(s.second);
        }
    }
    return r;
}
static Segment L(double x, double y) {
    return {K::line, {x, y}};
}
static Segment A(double x, double y, double b) {
    return {K::arc, {x, y}, b};
}
static Contour rect(double x, double y, double w, double h) {
    return {{x, y}, {L(x + w, y), L(x + w, y + h), L(x, y + h), L(x, y)}};
}
// square w with corner radius r
static Contour round(double x, double y, double w, double h, double r) {
    const double q = std::tan(std::numbers::pi / 8);
    return {{x + r, y},
            {L(x + w - r, y), A(x + w, y + r, q), L(x + w, y + h - r), A(x + w - r, y + h, q),
             L(x + r, y + h), A(x, y + h - r, q), L(x, y + r), A(x + r, y, q)}};
}
int main(int argc, char** argv) {
    seed = argc > 1 ? std::atoi(argv[1]) : 1;
    rng.seed(unsigned(seed));
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 20;
    for (int round_ = 0; round_ < rounds; ++round_) {
        const double far = rng() % 3 ? 100 : 900000, an = u(0, 6.283);
        const Place t{std::cos(an), std::sin(an), u(-far, far), u(-far, far)};
        // --- dogbone at a random angle, slot derived separately
        const double deg = u(35, 160), th = std::tan(deg * std::numbers::pi / 360), r = u(0.5, 1.6);
        const double run = 8, X = run, Y = run * th;
        if (Y < 20) {
            const Point tip{0, 0}, lo{X, -Y}, hi{X, Y};
            const Region wedge{{tip, {L(X, -Y), L(X, Y), L(0, 0)}}};
            const auto shape = [&](double R, double cx) { // capsule of radius R ending at centre cx
                Contour c;
                if (th <= 1) {
                    const double x = R / th;
                    c = {{cx, -R}, {L(x, -R), L(X, -Y), L(X, Y), L(x, R), L(cx, R), A(cx, -R, 1)}};
                } else {
                    const double a = 1 + th * th,
                                 x = (cx + std::sqrt(cx * cx - a * (cx * cx - R * R))) / a;
                    const double phi = std::atan2(x * th, cx - x), b = std::tan(phi / 2);
                    c = {{x, -x * th}, {L(X, -Y), L(X, Y), L(x, x * th), A(x, -x * th, b)}};
                }
                return Region{c};
            };
            const auto dog = [&](const Region& s) {
                return dogbone(put(wedge, t), t(hi), t(tip), t(lo), r, put(s, t));
            };
            const double centre = r / std::sin(deg * std::numbers::pi / 360);
            if (std::hypot(X, Y) > centre * 1.05 && centre / std::cos(0.0) < 7) {
                const bool nearRight = std::abs(th - 1) < 1e-3;
                if (!nearRight) {
                    expect("dogbone good", deg, dog(shape(r, r)), Verdict::pass);
                    expect("dogbone good hi/lo swapped", deg,
                           dogbone(put(wedge, t), t(lo), t(tip), t(hi), r, put(shape(r, r), t)),
                           Verdict::pass);
                    // Both discs pass through the tip, so near 180 degrees the
                    // error at the end of the arc is below the oracle's band.
                    if (deg < 125)
                        expect("dogbone radius +.004", deg, dog(shape(r + .004, r + .004)),
                               Verdict::mismatch);
                    expect("dogbone radius -.004", deg, dog(shape(r - .004, r - .004)),
                           Verdict::mismatch);
                    expect("dogbone short .004", deg, dog(shape(r, r + .004)), Verdict::mismatch);
                    expect("dogbone deep .004", deg, dog(shape(r, r - .004)), Verdict::mismatch);
                    expect("dogbone none", deg, dog(wedge),
                           deg > 175 ? Verdict::pass : Verdict::mismatch);
                }
            }
        }
        // --- offsets of a rectangle: outside gives round corners, inside sharp ones
        const double w = u(2, 9), h = u(2, 9), d = u(0.05, 0.9);
        const Region box = put({rect(0, 0, w, h)}, t);
        const auto grown = [&](double D, double R) {
            return put({round(-D, -D, w + 2 * D, h + 2 * D, R)}, t);
        };
        expect("grow good", d, offset(box, d, grown(d, d)), Verdict::pass);
        expect("grow +.0015", d, offset(box, d, grown(d + .0015, d + .0015)), Verdict::mismatch);
        expect("grow -.0015", d, offset(box, d, grown(d - .0015, d - .0015)), Verdict::mismatch);
        if (d > .2)
            expect("grow corner radius off", d, offset(box, d, grown(d, d * .97)),
                   d * .03 * .414 > .0013 ? Verdict::mismatch : Verdict::pass);
        expect("shrink good", d, offset(box, -d, put({rect(d, d, w - 2 * d, h - 2 * d)}, t)),
               Verdict::pass);
        expect("shrink with round corners", d,
               offset(box, -d, put({round(d, d, w - 2 * d, h - 2 * d, .05)}, t)),
               Verdict::mismatch);
        // --- booleans of rectangles, answers from interval arithmetic
        const double x = u(.1, w - .3), y = u(.1, h - .3), pw = u(w - x + .1, w),
                     ph = u(h - y + .1, h);
        const Region other = put({rect(x, y, pw, ph)}, t);
        const Region both = put({rect(x, y, w - x, h - y)}, t);
        const Region join = put({{{0, 0},
                                  {L(w, 0), L(w, y), L(x + pw, y), L(x + pw, y + ph), L(x, y + ph),
                                   L(x, h), L(0, h), L(0, 0)}}},
                                t);
        const Region cut =
            put({{{0, 0}, {L(w, 0), L(w, y), L(x, y), L(x, h), L(0, h), L(0, 0)}}}, t);
        expect("intersect", w, booleanOp(box, other, Operation::intersect, both), Verdict::pass);
        expect("unite", w, booleanOp(box, other, Operation::unite, join), Verdict::pass);
        expect("subtract", w, booleanOp(box, other, Operation::subtract, cut), Verdict::pass);
        expect("subtract swapped", w, booleanOp(other, box, Operation::subtract, cut),
               Verdict::mismatch);
        expect("unite, one part twice", w,
               booleanOp(box, other, Operation::unite, {box[0], other[0]}), Verdict::mismatch);
        // a chamfer c cut off a corner of the intersection; height c/sqrt2
        const double c = u(.004, .08);
        const double W = w - x, H = h - y;
        const Region nick = put(
            {{{x + c, y}, {L(x + W, y), L(x + W, y + H), L(x, y + H), L(x, y + c), L(x + c, y)}}},
            t);
        expect("corner missing", c, booleanOp(box, other, Operation::intersect, nick),
               Verdict::mismatch);
        // a pinhole somewhere inside, off the grid
        const double hx = x + u(.1, .9) * W, hy = y + u(.1, .9) * H;
        if (W > .3 && H > .3)
            expect("pinhole .006", c,
                   booleanOp(box, other, Operation::intersect,
                             {both[0], put({rect(hx, hy, .006, .006)}, t)[0]}),
                   Verdict::mismatch);
        // a missing small island and a missing small hole
        const Region speck = put({rect(-1.3, -1.7, .006, .006)}, t);
        expect("missing speck", c, booleanOp(box, speck, Operation::unite, box), Verdict::mismatch);
    }
    std::printf("seed %d: %d checks, %d unexpected\n", seed, n, bad);
    return bad != 0;
}
