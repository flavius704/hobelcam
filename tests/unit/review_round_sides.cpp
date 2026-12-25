// SPDX-License-Identifier: EUPL-1.2
// Reviewer's third look at corners with a cubic: which side a corner opens to, for outlines
// whose side is known from how they are made. Each is also looked at mirrored, run through
// backwards, turned, at any size and far from the origin.
#include "geom/corner.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

int failures = 0;
using Random = std::mt19937;

double in(Random& random, double a, double b) {
    return std::uniform_real_distribution<double>(a, b)(random);
}

double inLog(Random& random, double a, double b) {
    return std::exp(in(random, std::log(a), std::log(b)));
}

Vec2 at(double angle, double distance) {
    return {distance * std::cos(angle), distance * std::sin(angle)};
}

struct Pose {
    double angle = 0.0;
    double scale = 1.0;
    Vec2 by;
    bool mirrored = false;
    bool backwards = false;

    Vec2 operator()(Vec2 p) const {
        return rotated(Vec2{p.x, mirrored ? -p.y : p.y} * scale, angle) + by;
    }
    Segment operator()(const Segment& s) const {
        const Pose& p = *this;
        if (s.kind() == Segment::Kind::Cubic)
            return Segment::cubic(p(s.start()), p(s.control1()), p(s.control2()), p(s.end()));
        if (s.kind() == Segment::Kind::Arc)
            return Segment::arc(p(s.start()), p(s.end()), mirrored ? -s.bulge() : s.bulge());
        return Segment::line(p(s.start()), p(s.end()));
    }
};

Pose anyPose(Random& random, double smallest, double largest, double away) {
    const double x = in(random, -away, away);
    const double y = in(random, -away, away);
    const double angle = in(random, -pi, pi);
    const double scale = inLog(random, smallest, largest);
    const bool mirrored = in(random, 0, 1) < 0.5;
    return {angle, scale, {x, y}, mirrored, in(random, 0, 1) < 0.5};
}

struct Tally {
    const char* name;
    bool isKnown = false; // a limit that is only counted, not a failure
    int cases = 0;
    int wrong = 0;

    // Both edges lead away from the origin. Seen from there, `out` is clockwise of `back`, so
    // that coming in along `back` and leaving by `out` is a turn to the left.
    void look(const Segment& back, const Segment& out, const Pose& pose, const char* note,
              double number) {
        const Segment a = pose(back);
        const Segment b = pose(out);
        const Contour contour = pose.backwards ? *Contour::fromSegments({b.reversed(), a}, false)
                                               : *Contour::fromSegments({a.reversed(), b}, false);
        const double expected = pose.mirrored != pose.backwards ? -1.0 : 1.0;
        ++cases;
        const double turn = turnAt(contour, 1);
        if (turn * expected > 0.0)
            return;
        if (++wrong <= 3 && !isKnown) {
            std::printf("FAIL %s: turn %.17g, should be %s; size %.4g, around %.6g %.6g, %s %.4g\n",
                        name, turn * 180 / pi, expected > 0 ? "left" : "right", pose.scale,
                        pose.by.x, pose.by.y, note, number);
            for (const Segment& s : {back, out})
                std::printf("  kind %d: {%.9g, %.9g} {%.9g, %.9g} {%.9g, %.9g}\n", int(s.kind()),
                            s.kind() == Segment::Kind::Cubic ? s.control1().x : 0.0,
                            s.kind() == Segment::Kind::Cubic ? s.control1().y : 0.0,
                            s.kind() == Segment::Kind::Cubic ? s.control2().x : 0.0,
                            s.kind() == Segment::Kind::Cubic ? s.control2().y : 0.0, s.end().x,
                            s.end().y);
        }
    }
    void report() const {
        std::printf("%-44s %6d cases, %5d wrong%s\n", name, cases, wrong,
                    isKnown ? ", a known limit" : "");
        failures += isKnown ? 0 : wrong;
    }
};

// The curve does not leave the cone of its control points. Two edges in two cones that have only
// the tip in common are on the sides on which the cones are.
void cones(Random& random, int count, bool isCurveBefore, double smallest, double largest,
           double away, const char* name) {
    Tally tally{name};
    for (int i = 0; i < count; ++i) {
        const double middle = in(random, 0.02, pi - 0.02); // between the cones, from `out`
        const double open = std::min(0.4 * middle, 0.4 * (pi - middle));
        const auto edge = [&](double from, double to) {
            const auto angle = [&] { return in(random, from, to); };
            const double handle = inLog(random, 1e-5, 5.0);
            return Segment::cubic({0, 0}, at(angle(), handle), at(angle(), in(random, 1, 20)),
                                  at(angle(), in(random, 5, 20)));
        };
        const Segment out = edge(0.0, middle - open);
        const Segment back = isCurveBefore ? edge(middle + open, pi - 0.01)
                                           : Segment::line({0, 0}, at(pi - 0.01, 20));
        tally.look(back, out, anyPose(random, smallest, largest, away), "handle",
                   length(out.control1()));
    }
    tally.report();
}

// y = k x² from the origin to the left, as a cubic whose first handle has the length h.
Segment parabola(double k, double h) {
    const double x = 3.0 * h;
    return Segment::cubic({0, 0}, {-h, 0}, {-2.0 * h, k * x * x / 3.0}, {-x, k * x * x});
}

void tips(Random& random, int count, double smallest, double largest, double away,
          const char* name) {
    Tally tally{name};
    for (int i = 0; i < count; ++i) {
        const Pose pose = anyPose(random, smallest, largest, away);
        const double k = inLog(random, 0.01, 1.0) * (in(random, 0, 1) < 0.5 ? 1.0 : -1.0);
        const Segment above = parabola(k + inLog(random, 0.01, 1.0), in(random, 1, 5));
        switch (i % 4) {
        case 0: // a line and a curve
            tally.look(Segment::line({0, 0}, {-in(random, 1, 20), 0}),
                       parabola(std::abs(k), in(random, 1, 5)), pose, "bend", std::abs(k));
            break;
        case 1: // two curves, to the same side or not
            tally.look(parabola(k, in(random, 1, 5)), above, pose, "bend", k);
            break;
        case 2: { // an arc that bends away from the curve
            const double r = inLog(random, 1, 100);
            const double a = in(random, 0.1, 2);
            tally.look(
                Segment::arc({0, 0}, {-r * std::sin(a), -r * (1 - std::cos(a))}, std::tan(a / 4)),
                parabola(std::abs(k), in(random, 1, 5)), pose, "radius", r);
            break;
        }
        default: // a handle of any length, along the line
            const double h = inLog(random, 1e-3, 5);
            tally.look(Segment::line({0, 0}, {-20, 0}),
                       Segment::cubic({0, 0}, {-h, 0}, {in(random, -10, 10), in(random, 1, 10)},
                                      {in(random, -10, 10), in(random, 1, 10)}),
                       pose, "handle", h);
        }
    }
    tally.report();
}

// Handles pulled in to nothing, as at a corner point of a drawing program. The curve then leaves
// towards its second control point, here along the line, and only rounding says to which side.
void noHandle(Random& random, int count) {
    Tally tally{"tips without a handle", true};
    for (int i = 0; i < count; ++i)
        tally.look(Segment::line({0, 0}, {-20, 0}),
                   Segment::cubic({0, 0}, {0, 0}, {-in(random, 2, 10), 0},
                                  {-in(random, 2, 10), in(random, 1, 10)}),
                   anyPose(random, 1, 1, 100), "handle", 0);
    tally.report();
}

// A short edge at a circle or a curve that bends little. The edge ends before the two are clearly
// apart, and its far end has to say the side.
void shortEdges(Random& random, int count, bool isArc) {
    Tally tally{isArc ? "short lines at an arc" : "short lines at a curve"};
    for (int i = 0; i < count; ++i) {
        const double r = inLog(random, 1, 1e4);
        // Over this length the two get this far apart, well over what counts as the same place.
        const double apart = inLog(random, 5e-6, 1e-3);
        const double size = std::sqrt(2.0 * r * apart);
        const double a = 0.5;
        const Segment out = isArc ? Segment::arc({0, 0}, {-r * std::sin(a), r * (1 - std::cos(a))},
                                                 -std::tan(a / 4))
                                  : parabola(0.5 / r, 0.1 * r);
        tally.look(Segment::line({0, 0}, {-size, 0}), out, anyPose(random, 1, 1, 100), "radius", r);
    }
    tally.report();
}

// Almost a whole circle, which ends close to the corner it starts from. The edge is long all the
// same. Next to the corner the line is a hair inside it, less than what counts as the same place,
// and outside for the rest of its way.
void comesBack(Random& random, int count) {
    Tally tally{"circles that end near the corner"};
    for (int i = 0; i < count; ++i) {
        const double r = inLog(random, 1, 200);
        const double deep = inLog(random, 1e-10, 5e-7);
        const double open = std::sqrt(2.0 * deep / r);
        const double gap = inLog(random, 2e-6, 0.1);
        const double a = 2.0 * pi - gap / r;
        const double size = in(random, 1, 50);
        tally.look(
            Segment::line({0, 0}, {-size, size * open}),
            Segment::arc({0, 0}, {-r * std::sin(a), r * (1 - std::cos(a))}, -std::tan(a / 4)),
            anyPose(random, 1, 1, 100), "gap", gap);
    }
    tally.report();
}

} // namespace

int main(int argc, char** argv) {
    const int times = argc > 1 ? std::max(1, std::atoi(argv[1])) : 1;
    const int count = 1000 * times;
    Random random(20261227);
    cones(random, count, false, 1, 1, 0, "cones, line and curve");
    cones(random, count, true, 1, 1, 0, "cones, two curves");
    cones(random, count, true, 1, 1, 1e4, "cones, two curves, far away");
    cones(random, count, true, 1e-2, 1e3, 100, "cones, two curves, any size");
    tips(random, count, 1, 1, 0, "tips");
    tips(random, count, 1, 1, 1e4, "tips, far away");
    tips(random, count, 0.05, 1e3, 100, "tips, any size");
    shortEdges(random, count, true);
    shortEdges(random, count, false);
    noHandle(random, count);
    comesBack(random, count);
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
