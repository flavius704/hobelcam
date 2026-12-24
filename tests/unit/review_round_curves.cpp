// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for fillets at corners with a cubic. The oracle was written before the
// code was read: it rolls a disc along the edge before the corner in small steps, measures its
// distance to the other edge by sampling, and takes the first place away from the corner where
// the disc touches both edges and has nothing of either inside.
#include "geom/corner.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <vector>

using namespace hobel::geom;
using R = CornerResult;
using std::numbers::pi;

namespace {

int failures = 0;

const char* name(R result) {
    switch (result) {
    case R::Treated:
        return "treated";
    case R::NoCorner:
        return "no_corner";
    case R::Reachable:
        return "reachable";
    case R::EdgeTooShort:
        return "edge_too_short";
    case R::CutsContour:
        return "cuts_contour";
    case R::NotRightAngle:
        return "not_right_angle";
    case R::NoFit:
        return "no_fit";
    }
    return "?";
}

struct Nearest {
    double t = 0.0;
    double distance = std::numeric_limits<double>::infinity();
};

// By sampling, then by thirds around the best samples.
Nearest nearest(const Segment& segment, Vec2 p, int samples) {
    std::vector<double> d(static_cast<std::size_t>(samples) + 1);
    for (int i = 0; i <= samples; ++i)
        d[std::size_t(i)] = length(segment.pointAt(double(i) / samples) - p);
    Nearest best;
    const double least = *std::min_element(d.begin(), d.end());
    for (int i = 0; i <= samples; ++i) {
        const double here = d[std::size_t(i)];
        if ((i > 0 && d[std::size_t(i) - 1] < here) ||
            (i < samples && d[std::size_t(i) + 1] < here) || here > least * 1.1 + 1e-3)
            continue;
        double a = double(std::max(i - 1, 0)) / samples;
        double b = double(std::min(i + 1, samples)) / samples;
        for (int k = 0; k < 60; ++k) {
            const double u = a + (b - a) / 3;
            const double v = b - (b - a) / 3;
            if (length(segment.pointAt(u) - p) < length(segment.pointAt(v) - p))
                b = v;
            else
                a = u;
        }
        for (const double t : {double(i) / samples, (a + b) / 2}) {
            const double distance = length(segment.pointAt(t) - p);
            if (distance < best.distance)
                best = {t, distance};
        }
    }
    return best;
}

struct Fit {
    double ta = 0.0;
    double tb = 0.0;
    Vec2 centre;
    bool opens = true; // free beyond this place, not on the way to it
};

// Every place of the disc from the corner on, nearest to the corner first.
std::vector<Fit> fits(const Segment& before, const Segment& after, double radius, double side,
                      int steps = 500, int samples = 60) {
    const auto centreAt = [&](double t) {
        const Vec2 d = before.derivativeAt(t);
        const double l = length(d);
        return before.pointAt(t) + Vec2{-d.y, d.x} * (side * radius / l);
    };
    const auto gap = [&](double t) {
        return nearest(after, centreAt(t), samples).distance - radius;
    };
    std::vector<Fit> result;
    double last = 1.0 - 1e-9;
    double lastGap = gap(last);
    for (int i = 1; i <= steps; ++i) {
        // Closer together near the corner, where a short edge may be past before long.
        const double t = std::max(1.0 - std::pow(double(i) / steps, 3.0), 1e-9);
        const double g = gap(t);
        if ((lastGap < 0) != (g < 0)) {
            double in = lastGap < 0 ? last : t;
            double out = lastGap < 0 ? t : last;
            for (int k = 0; k < 60; ++k) {
                const double middle = (in + out) / 2;
                (gap(middle) < 0 ? in : out) = middle;
            }
            const Vec2 centre = centreAt(out);
            const Nearest onAfter = nearest(after, centre, samples * 4);
            const double slack = 1e-6 * std::max(1.0, radius);
            const bool clear = nearest(before, centre, samples * 4).distance > radius - slack;
            const bool within = onAfter.t > 1e-7 && onAfter.t < 1 - 1e-7;
            // On the inner side of the edge after the corner too.
            const bool inner =
                cross(after.derivativeAt(onAfter.t), centre - after.pointAt(onAfter.t)) * side > 0;
            if (clear && within && inner && std::abs(onAfter.distance - radius) < slack)
                result.push_back({out, onAfter.t, centre, lastGap < 0});
        }
        last = t;
        lastGap = g;
    }
    return result;
}

double sideOf(const Segment& a, const Segment& b) {
    return cross(a.endDirection(), b.startDirection()) > 0 ? 1.0 : -1.0;
}

Contour two(const Segment& a, const Segment& b) {
    return *Contour::fromSegments({a, b}, false);
}

void print(const Segment& s) {
    const auto p = [](Vec2 v) { std::printf(" {%.17g, %.17g}", v.x, v.y); };
    std::printf(s.kind() == Segment::Kind::Line  ? "line"
                : s.kind() == Segment::Kind::Arc ? "arc"
                                                 : "cubic");
    p(s.start());
    if (s.kind() == Segment::Kind::Cubic) {
        p(s.control1());
        p(s.control2());
    }
    p(s.end());
    if (s.kind() == Segment::Kind::Arc)
        std::printf(" bulge %.17g", s.bulge());
    std::printf("\n");
}

// The centre of the arc, if the corner was rounded.
std::optional<Vec2> centreOf(const CornerOutcome& outcome, double radius) {
    for (const Segment& s : outcome.contour.segments())
        if (s.kind() == Segment::Kind::Arc && std::abs(s.radius() - radius) < 1e-6 * radius)
            return s.centre();
    return {};
}

struct Tally {
    int cases = 0;
    int treated = 0;
    int bad = 0;
    int refused[16] = {};
};

double angleBetween(Vec2 a, Vec2 b) {
    return std::abs(std::atan2(cross(a, b), dot(a, b)));
}

// Edges that meet only at the corner, and do not cross themselves.
bool simple(const Segment& a, const Segment& b) {
    return meetings(a, b).size() == 1 && !selfMeeting(a) && !selfMeeting(b);
}

// Compares one corner with the oracle.
void compare(const Segment& a, const Segment& b, double radius, Tally& tally, const char* what,
             int steps = 500) {
    // Nor corners so flat that rounding them moves nothing.
    if (!simple(a, b) || angleBetween(a.endDirection(), b.startDirection()) < 0.02)
        return;
    const Contour contour = two(a, b);
    const CornerOutcome outcome = fillet(contour, radius, {1});
    const R result = outcome.corners.at(0).result;
    ++tally.cases;
    const std::vector<Fit> places = fits(a, b, radius, sideOf(a, b), steps);
    const auto complain = [&](const char* why) {
        ++tally.bad;
        ++failures;
        if (tally.bad > 6)
            return;
        std::printf("FAIL %s: %s; radius %.17g, %s, oracle knows %zu places\n  ", what, why, radius,
                    name(result), places.size());
        print(a);
        std::printf("  ");
        print(b);
        for (const Fit& f : places)
            std::printf("    ta %.9g tb %.9g centre %.9g %.9g%s\n", f.ta, f.tb, f.centre.x,
                        f.centre.y, f.opens ? "" : ", closing");
        if (const auto c = centreOf(outcome, radius))
            std::printf("    got centre %.9g %.9g\n", c->x, c->y);
    };
    if (result != R::Treated) {
        ++tally.refused[int(result)];
        if (!(outcome.contour == contour))
            complain("refused but changed");
        else if (!places.empty() && places[0].ta > 1e-4 && places[0].tb < 1 - 1e-4)
            complain("a place that fits was not found");
        return;
    }
    ++tally.treated;
    const std::optional<Vec2> centre = centreOf(outcome, radius);
    if (!centre)
        return complain("no arc of the radius");
    if (places.empty())
        return complain("treated, but nothing fits");
    const double slack = 1e-5 * std::max(1.0, radius);
    if (length(*centre - places[0].centre) > slack * 10)
        return complain("another place than the first");
    if (nearest(a, *centre, 600).distance < radius - slack ||
        nearest(b, *centre, 600).distance < radius - slack)
        return complain("an edge reaches into the disc");
    const auto& s = outcome.contour.segments();
    for (std::size_t i = 1; i < s.size(); ++i)
        if (angleBetween(s[i - 1].endDirection(), s[i].startDirection()) > 1e-4)
            return complain("a kink");
}

void report(const char* what, const Tally& t) {
    std::printf("%-34s %5d cases, %5d treated, too short %d, no fit %d, cuts %d, none %d, bad %d\n",
                what, t.cases, t.treated, t.refused[int(R::EdgeTooShort)], t.refused[int(R::NoFit)],
                t.refused[int(R::CutsContour)], t.refused[int(R::NoCorner)], t.bad);
}

using Random = std::mt19937;

double in(Random& random, double a, double b) {
    return std::uniform_real_distribution<double>(a, b)(random);
}

Vec2 at(double angle, double distance) {
    return {distance * std::cos(angle), distance * std::sin(angle)};
}

// Any size, short edges beside long ones.
Segment scaled(const Segment& s, Vec2 corner, double by) {
    const auto p = [&](Vec2 v) { return corner + (v - corner) * by; };
    return Segment::cubic(p(s.start()), p(s.control1()), p(s.control2()), p(s.end()));
}

// An edge from `corner`, leaving in direction `angle`.
Segment gentle(Random& random, Vec2 corner, double angle) {
    const double size = in(random, 5, 20);
    return Segment::cubic(corner, corner + at(angle, size * in(random, 0.2, 0.5)),
                          corner + at(angle + in(random, -0.8, 0.8), size * in(random, 0.5, 0.9)),
                          corner + at(angle + in(random, -0.8, 0.8), size));
}

// Anything: loops, inflections, cusps.
Segment wild(Random& random, Vec2 corner) {
    const auto any = [&] { return corner + at(in(random, -pi, pi), in(random, 1, 20)); };
    const Vec2 c1 = any();
    const Vec2 c2 = any();
    return Segment::cubic(corner, c1, c2, any());
}

Segment straight(Random& random, Vec2 corner, double angle) {
    return Segment::line(corner, corner + at(angle, in(random, 3, 25)));
}

Segment round(Random& random, Vec2 corner, double angle) {
    return Segment::arc(corner, corner + at(angle, in(random, 3, 25)), in(random, -1, 1));
}

void randomCorners(int count) {
    Random random(20261224);
    struct Family {
        const char* name;
        int before;
        int after;
    };
    // 0 gentle, 1 line, 2 arc, 3 wild
    for (const Family& f :
         {Family{"gentle, line", 0, 1}, Family{"line, gentle", 1, 0},
          Family{"gentle, gentle", 0, 0}, Family{"arc, gentle", 2, 0}, Family{"gentle, arc", 0, 2},
          Family{"wild, line", 3, 1}, Family{"line, wild", 1, 3}, Family{"wild, wild", 3, 3},
          Family{"wild, arc", 3, 2}, Family{"any size, any size", 4, 4},
          Family{"line, any size", 1, 4}}) {
        Tally tally;
        const auto make = [&](int kind, Vec2 corner, double angle) {
            return kind == 0   ? gentle(random, corner, angle)
                   : kind == 1 ? straight(random, corner, angle)
                   : kind == 2 ? round(random, corner, angle)
                   : kind == 3 ? wild(random, corner)
                               : scaled(wild(random, corner), corner,
                                        std::exp(in(random, std::log(0.03), std::log(30.0))));
        };
        for (int i = 0; i < count; ++i) {
            const Vec2 corner{in(random, -50, 50), in(random, -50, 50)};
            const double angle = in(random, -pi, pi);
            const Segment a = make(f.before, corner, angle).reversed();
            const Segment b = make(f.after, corner, angle + in(random, 0.2, 2 * pi - 0.2));
            const double turn = angleBetween(a.endDirection(), b.startDirection());
            if (turn < 0.02 || turn > pi - 0.02)
                continue;
            compare(a, b, std::exp(in(random, std::log(0.02), std::log(12.0))), tally, f.name);
        }
        report(f.name, tally);
    }
}

void fail(const char* what, double a = 0, double b = 0, double c = 0) {
    ++failures;
    std::printf("FAIL %s (%.17g, %.17g, %.17g)\n", what, a, b, c);
}

Contour moved(const Contour& contour, double angle, Vec2 by) {
    std::vector<Segment> segments;
    const auto p = [&](Vec2 v) { return rotated(v, angle) + by; };
    for (const Segment& s : contour.segments())
        segments.push_back(
            s.kind() == Segment::Kind::Cubic
                ? Segment::cubic(p(s.start()), p(s.control1()), p(s.control2()), p(s.end()))
            : s.kind() == Segment::Kind::Arc ? Segment::arc(p(s.start()), p(s.end()), s.bulge())
                                             : Segment::line(p(s.start()), p(s.end())));
    return *Contour::fromSegments(segments, contour.closed());
}

// The same corner turned, reversed and far away.
void poses(int count) {
    Random random(4);
    int different = 0;
    int far[4] = {};
    double worst[4] = {};
    int treated = 0;
    for (int i = 0; i < count; ++i) {
        const double angle = in(random, -pi, pi);
        const Segment a = gentle(random, {0, 0}, angle).reversed();
        const Segment b = gentle(random, {0, 0}, angle + in(random, 0.3, 2 * pi - 0.3));
        if (!simple(a, b))
            continue;
        const double r = std::exp(in(random, std::log(0.05), std::log(8.0)));
        const Contour contour = two(a, b);
        const CornerOutcome plain = fillet(contour, r, {1});
        const auto centre = centreOf(plain, r);
        treated += centre ? 1 : 0;
        const double by = in(random, -pi, pi);
        const CornerOutcome turned = fillet(moved(contour, by, {3, 4}), r, {1});
        const CornerOutcome back = fillet(contour.reversed(), r, {1});
        if (turned.corners != plain.corners || back.corners != plain.corners) {
            ++different;
            if (different < 4) {
                fail("another answer when turned or reversed", i, r, by);
                std::printf("  %s, turned %s, reversed %s\n", name(plain.corners[0].result),
                            name(turned.corners[0].result), name(back.corners[0].result));
                print(a);
                print(b);
            }
        } else if (centre) {
            const auto t = centreOf(turned, r);
            const auto c = centreOf(back, r);
            if (!t || !c || length(*t - rotated(*centre, by) - Vec2{3, 4}) > 1e-5 ||
                length(*c - *centre) > 1e-5)
                fail("another centre when turned or reversed", i, r, by);
        }
        const double away[] = {1e6, 1e7, 1e8, 1e9};
        for (int k = 0; k < 4; ++k) {
            const Vec2 off{away[k], -0.7 * away[k]};
            const CornerOutcome there = fillet(moved(contour, 0, off), r, {1});
            if (there.corners != plain.corners) {
                ++far[k];
                fail("another answer far away", i, r, away[k]);
            } else if (centre)
                for (const Segment& s : there.contour.segments())
                    if (s.kind() == Segment::Kind::Arc)
                        worst[k] = std::max(worst[k], length(s.centre() - off - *centre));
        }
    }
    std::printf("poses: %d treated, %d differ; far away differ %d %d %d %d, centre off by %.2g "
                "%.2g %.2g %.2g\n",
                treated, different, far[0], far[1], far[2], far[3], worst[0], worst[1], worst[2],
                worst[3]);
}

// One curve that is both edges of its only corner, however unlike its two ends are.
void loops(int count) {
    Random random(5);
    int treated = 0;
    int missed = 0;
    int cases = 0;
    for (int i = 0; i < count; ++i) {
        const double angle = in(random, -pi, pi);
        const double open = in(random, 0.3, 2.6);
        const Segment s = Segment::cubic(
            {0, 0}, at(angle, std::exp(in(random, std::log(2.0), std::log(60.0)))),
            at(angle + open, std::exp(in(random, std::log(2.0), std::log(60.0)))), {0, 0});
        const double r = std::exp(in(random, std::log(0.05), std::log(5.0)));
        const CornerOutcome out = fillet(*Contour::fromSegments({s}, true), r, {});
        const auto centre = centreOf(out, r);
        ++cases;
        std::optional<Vec2> fits0;
        for (const double m : {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9}) {
            const auto [first, second] = s.split(m);
            for (const Fit& f : fits(second, first, r, sideOf(second, first), 400, 60))
                if (f.opens && nearest(s, f.centre, 400).distance > r - 1e-6 &&
                    (!fits0 || length(f.centre) < length(*fits0)))
                    fits0 = f.centre;
        }
        if (centre) {
            ++treated;
            if (nearest(s, *centre, 600).distance < r - 1e-5)
                fail("loop: the curve reaches into the disc", i, r);
        }
        if (!centre && fits0 && ++missed < 4) {
            fail("loop: a disc that fits was not found", i, r);
            std::printf("  %s, centre %.9g %.9g\n  ", name(out.corners.at(0).result), fits0->x,
                        fits0->y);
            print(s);
        }
        if (centre && fits0 && length(*centre - *fits0) > 1e-4)
            fail("loop: another place", i, r);
    }
    std::printf("loops: %d cases, %d treated, %d missed\n", cases, treated, missed);
}

// Closed outlines whose corners share their curves, all rounded at once.
void outlines(int count) {
    Random random(6);
    int treated = 0;
    int corners = 0;
    for (int i = 0; i < count; ++i) {
        const int n = 2 + int(random() % 5);
        ContourBuilder build(at(0, 10));
        for (int k = 0; k < n; ++k) {
            const double from = 2 * pi * k / n;
            const double to = 2 * pi * (k + 1) / n;
            const double f = in(random, 5, 14);
            const double g = in(random, 5, 14);
            build.cubicTo(at(from + (to - from) / 3, f), at(to - (to - from) / 3, g),
                          k + 1 == n ? at(0, 10) : at(to, 10));
        }
        const Contour contour = *build.close();
        const double r = std::exp(in(random, std::log(0.1), std::log(10.0)));
        const CornerOutcome out = fillet(contour, r, {});
        const CornerOutcome back = fillet(contour.reversed(), r, {});
        if (std::abs(out.contour.signedArea() + back.contour.signedArea()) > 1e-6)
            fail("outline: another area when reversed", i, r);
        const auto& s = out.contour.segments();
        for (std::size_t k = 0; k < s.size(); ++k) {
            const Segment& next = s[(k + 1) % s.size()];
            const bool arc = s[k].kind() == Segment::Kind::Arc;
            if ((arc || next.kind() == Segment::Kind::Arc) &&
                angleBetween(s[k].endDirection(), next.startDirection()) > 1e-4)
                fail("outline: a kink", i, r, double(k));
            if (!arc)
                continue;
            for (const Segment& t : s)
                if (nearest(t, s[k].centre(), 100).distance < r - 1e-5) {
                    // Only the edges of the corner have to stay out, so say no more than that.
                    if (&t == &next || &t == &s[(k + s.size() - 1) % s.size()])
                        fail("outline: beside an arc, inside its disc", i, r, double(k));
                }
        }
        for (const CornerReport& c : out.corners) {
            ++corners;
            treated += c.result == R::Treated ? 1 : 0;
        }
    }
    std::printf("outlines: %d corners, %d treated\n", corners, treated);
}

// Nothing here has a sensible answer, but there must be one, and the outline has to stay whole.
void extremes() {
    const Segment before = Segment::cubic({-10, 0}, {-7, 1}, {-3, 1}, {0, 0});
    const std::vector<Segment> after{
        Segment::cubic({0, 0}, {0, 0}, {0, 0}, {0, 0}),        // a point
        Segment::cubic({0, 0}, {0, 0}, {0, 10}, {0, 10}),      // handles of no length
        Segment::cubic({0, 0}, {0, 0}, {0, 0}, {0, 10}),       // both at the corner
        Segment::cubic({0, 0}, {0, 10}, {0, 10}, {0, 10}),     // both at the far end
        Segment::cubic({0, 0}, {0, 20}, {0, -10}, {0, 10}),    // there and back on a line
        Segment::cubic({0, 0}, {10, 10}, {-10, 10}, {0.1, 0}), // a loop
        Segment::cubic({0, 0}, {10, 10}, {0, 10}, {10, 0}),    // a cusp
        Segment::cubic({0, 0}, {1e-7, 1e-7}, {0, 2e-7}, {0, 3e-7}),
        Segment::cubic({0, 0}, {-3, 1}, {-7, 1}, {-10, 0}),     // straight back
        Segment::cubic({0, 0}, {-3, 1.001}, {-7, 1}, {-10, 1}), // nearly
        Segment::cubic({0, 0}, {1e9, 1e9}, {-1e9, 1e9}, {5, 5}),
        Segment::cubic({0, 0}, {1e150, 1e150}, {-1e150, 1e150}, {5, 5}),
        Segment::line({0, 0}, {0, 1e-7}),
        Segment::line({0, 0}, {-10, 0}),
    };
    for (std::size_t i = 0; i < after.size(); ++i)
        for (const double r : {2e-6, 1e-3, 1.0, 5.0, 100.0, 1e6, 1e9, 1e100, 1e300}) {
            const Contour contour = two(before, after[i]);
            for (const Contour& c : {contour, contour.reversed()}) {
                const CornerOutcome out = fillet(c, r, {1});
                const R result = out.corners.at(0).result;
                for (const Segment& s : out.contour.segments())
                    if (!std::isfinite(s.end().x) || !std::isfinite(s.end().y) ||
                        (s.kind() == Segment::Kind::Arc && !std::isfinite(s.bulge())))
                        fail("extremes: not finite", double(i), r);
                if (result != R::Treated && !(out.contour == c))
                    fail("extremes: refused but changed", double(i), r);
                if (result == R::Treated) {
                    const auto centre = centreOf(out, r);
                    if (!centre)
                        fail("extremes: no arc", double(i), r);
                    else
                        for (const Segment& s : c.segments())
                            if (nearest(s, *centre, 2000).distance < r - 1e-5 * std::max(1.0, r))
                                fail("extremes: an edge in the disc", double(i), r);
                }
            }
        }
}

// A long, nearly straight curve beside a short one that can turn as it likes.
void shortBesideLong(int count) {
    Random random(77);
    Tally tally;
    for (int i = 0; i < count; ++i) {
        const Vec2 corner{in(random, -50, 50), in(random, -50, 50)};
        const double angle = in(random, -pi, pi);
        const double size = std::exp(in(random, std::log(100.0), std::log(1000.0)));
        const Segment a = Segment::cubic(corner, corner + at(angle, size * 0.35),
                                         corner + at(angle + in(random, -0.3, 0.3), size * 0.7),
                                         corner + at(angle + in(random, -0.3, 0.3), size))
                              .reversed();
        compare(a, wild(random, corner), std::exp(in(random, std::log(0.1), std::log(5.0))), tally,
                "long, short", 1500);
    }
    report("long, short", tally);
}

} // namespace

int main(int argc, char** argv) {
    // More with a larger number: 40 takes about a minute.
    const int times = argc > 1 ? std::max(1, std::atoi(argv[1])) : 1;
    randomCorners(18 * times);
    poses(100 * times);
    loops(15 * times);
    outlines(30 * times);
    extremes();
    shortBesideLong(20 * times);
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
