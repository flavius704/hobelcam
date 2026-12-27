// SPDX-License-Identifier: EUPL-1.2
// Reviewer's look at sharp tips where the direction at the corner says little: handles that are
// only the last digit of a file, edges that part late, and strokes that run back over themselves.
// The curves are evaluated here once more, with more digits, and nothing of the code under test is
// used.
#include "geom/corner.h"

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;

namespace {

int failures = 0;
using Random = std::mt19937_64;
using Real = long double;
using Point = std::complex<Real>;

double in(Random& random, double a, double b) {
    return std::uniform_real_distribution<double>(a, b)(random);
}

double inLog(Random& random, double a, double b) {
    return std::exp(in(random, std::log(a), std::log(b)));
}

void report(const char* what, int wrong, int all) {
    std::printf("%-44s %5d of %d wrong\n", what, wrong, all);
    failures += wrong > 0 ? 1 : 0;
}

// A line that comes from the left and a curve that goes back above it. Its handle is as long as the
// last of three decimals, and points anywhere. The curve is as good as on its way to the second
// control point long before it is a tolerance away from the corner, so the contour turns left.
void lastDigits(Random& random, int count, bool isForward) {
    int wrong = 0;
    int all = 0;
    for (int k = 0; k < count; ++k) {
        const double size = inLog(random, 30, 300);
        const double open = in(random, 0.3, 1.2); // or the dip counts
        const int x = isForward ? int(in(random, 0, 2)) : -1;
        const int y = int(in(random, 0, 3)) - 1;
        if (y == 0 && x >= 0) // none, or straight on, where the directions make no corner
            continue;
        const double side = k % 2 == 0 ? 1.0 : -1.0;
        const Vec2 corner{std::round(in(random, -1000, 1000)), std::round(in(random, -1000, 1000))};
        const auto at = [&](double px, double py) { return corner + Vec2{px, py * side}; };
        ContourBuilder build(at(-size, 0));
        build.lineTo(at(0, 0));
        build.cubicTo(at(0.001 * x, 0.001 * y),
                      at(-0.6 * size * std::cos(open), 0.6 * size * std::sin(open)),
                      at(-size * std::cos(1.2 * open), size * std::sin(1.2 * open)));
        const Contour there = *build.open();
        ++all;
        if (!(turnAt(there, 1) * side > 0.0) || !(turnAt(there.reversed(), 1) * side < 0.0))
            ++wrong;
    }
    report(isForward ? "handles of 0.001, pointing on" : "handles of 0.001, pointing back", wrong,
           all);
}

// The same between two edges that turn by less than 90 degrees, so no tip. At least one is a curve
// with such a handle, the other one too or a line.
void lastDigitsAtPlainCorners(Random& random, int count) {
    int wrong = 0;
    int all = 0;
    for (int k = 0; k < count; ++k) {
        const double size = inLog(random, 100, 300);
        const double turn = in(random, 0.6, 1.4) * (k % 2 == 0 ? 1.0 : -1.0);
        const auto handle = [&] {
            return Vec2{0.001 * (int(in(random, 0, 3)) - 1), 0.001 * (int(in(random, 0, 3)) - 1)};
        };
        const Vec2 h1 = handle();
        const Vec2 h2 = handle();
        if (h1 == Vec2{0, 0} || h2 == Vec2{0, 0})
            continue;
        const Vec2 on{std::cos(turn), std::sin(turn)};
        ContourBuilder build({-size, 0});
        if (k % 4 < 2)
            build.lineTo({0, 0});
        else
            build.cubicTo({-0.6 * size, 0}, h1, {0, 0});
        build.cubicTo(h2, on * (0.6 * size), on * size);
        const Contour there = *build.open();
        if (std::abs(turnAt(there, 1)) < 1e-9) // straight on, where the directions make no corner
            continue;
        ++all;
        if (!(turnAt(there, 1) * turn > 0.0) || !(turnAt(there.reversed(), 1) * turn < 0.0))
            ++wrong;
    }
    report("handles of 0.001, turns below 90 degrees", wrong, all);
}

// An edge that leaves the corner at 0.
struct Edge {
    enum Kind { Line, Arc, Cubic } kind = Line;
    Point c1;
    Point c2;
    Point end;
    Real half = 0; // of what an arc turns

    Point at(Real t) const {
        const Real u = 1 - t;
        if (kind == Line)
            return end * t;
        if (kind == Cubic)
            return Real(3) * u * u * t * c1 + Real(3) * u * t * t * c2 + t * t * t * end;
        return end * std::polar(Real(1), -u * half) * (std::sin(t * half) / std::sin(half));
    }
    Point direction() const {
        if (kind == Cubic)
            return c1 != Point() ? c1 : c2;
        return kind == Line ? end : end * std::polar(Real(1), -half);
    }
    // Where it first is `away` from the corner. `t` is a place before that, and moves on.
    bool leaves(Real away, Real& t, Point& p) const {
        Real high = t;
        while (std::abs(at(high)) < away) {
            t = high;
            high *= 1.01L;
            if (high > 1)
                return false;
        }
        Real low = t;
        for (int k = 0; k < 60; ++k) {
            const Real middle = (low + high) / 2;
            (std::abs(at(middle)) < away ? low : high) = middle;
        }
        p = at(high);
        return true;
    }
};

Edge anyEdge(Random& random, double direction) {
    Edge edge;
    const double size = inLog(random, 0.03, 1000);
    const double which = in(random, 0, 1);
    if (which < 0.25) {
        edge.end = std::polar(size, direction);
    } else if (which < 0.5) {
        edge.kind = Edge::Arc;
        edge.half = in(random, -1.5, 1.5);
        edge.end = std::polar(Real(size), Real(direction) + edge.half);
    } else {
        edge.kind = Edge::Cubic;
        edge.c1 = std::polar(size * inLog(random, 1e-8, 1), direction);
        edge.c2 = std::polar(size * in(random, 0.2, 1), direction + in(random, -0.5, 0.5));
        edge.end = std::polar(size, direction + in(random, -1, 1));
    }
    return edge;
}

// The side is the one where the edges first are more than the tolerance apart, both seen at the
// same distance from the corner.
void firstApart(Random& random, int count) {
    int wrong = 0;
    int all = 0;
    for (int k = 0; k < count; ++k) {
        const double direction = in(random, 0, 2 * pi);
        const Edge back = anyEdge(random, direction);
        const Edge on =
            anyEdge(random, direction + inLog(random, 1e-8, 1.5) * (k % 2 == 0 ? 1.0 : -1.0));
        if (back.kind == Edge::Line && on.kind == Edge::Line)
            continue;
        const auto plain = [](Point p) { return Vec2{double(p.real()), double(p.imag())}; };
        ContourBuilder build(plain(back.end));
        if (back.kind == Edge::Line)
            build.lineTo({0, 0});
        else if (back.kind == Edge::Arc)
            build.arcTo({0, 0}, -double(std::tan(back.half / 2)));
        else
            build.cubicTo(plain(back.c2), plain(back.c1), {0, 0});
        if (on.kind == Edge::Line)
            build.lineTo(plain(on.end));
        else if (on.kind == Edge::Arc)
            build.arcTo(plain(on.end), double(std::tan(on.half / 2)));
        else
            build.cubicTo(plain(on.c1), plain(on.c2), plain(on.end));
        const auto there = build.open();
        if (!there || there->segments().size() != 2)
            continue;
        Real tBack = 1e-13L;
        Real tOn = 1e-13L;
        Point p;
        Point q;
        for (Real away = 4e-6L; back.leaves(away, tBack, p) && on.leaves(away, tOn, q);
             away *= 1.02L) {
            const Real apart = std::imag(std::conj(q) * p) / away;
            if (std::abs(apart) <= 1.00001e-6L)
                continue;
            ++all;
            const double side = apart > 0 ? 1.0 : -1.0;
            if (!(turnAt(*there, 1) * side > 0.0) || !(turnAt(there->reversed(), 1) * side < 0.0))
                ++wrong;
            break;
        }
    }
    report("where the edges are first apart", wrong, all);
}

// Rounded files also say straight on where the edges turn, and turn where they go straight on. The
// handles at the corner are up to 0.003 mm long, the second ones are what anybody sees.
void lastDigitsAgainstTheEdges(Random& random, int count) {
    int hidden = 0; // corners said to be smooth
    int made = 0;   // smooth points said to be corners
    int corners = 0;
    int smooth = 0;
    for (int k = 0; k < count; ++k) {
        const double size = inLog(random, 30, 300);
        const bool isCorner = k % 2 == 0;
        const double turn = isCorner ? in(random, 0.02, 1.4) * (k % 4 == 0 ? 1.0 : -1.0) : 0.0;
        const double first = in(random, -pi, pi);
        const Vec2 before{std::cos(first), std::sin(first)};
        const Vec2 after{std::cos(first + turn), std::sin(first + turn)};
        const auto digits = [&] {
            return Vec2{0.001 * (int(in(random, 0, 5)) - 2), 0.001 * (int(in(random, 0, 5)) - 2)};
        };
        // In line at a corner, as chance has it at a smooth point.
        const Vec2 on = digits();
        const Vec2 back = isCorner ? on * -in(random, 0.5, 2.0) : digits();
        if (on == Vec2{0, 0} || back == Vec2{0, 0})
            continue;
        const auto bend = [&] { return Vec2{in(random, -0.3, 0.3), in(random, -0.3, 0.3)}; };
        ContourBuilder build(before * -size + bend() * size);
        build.cubicTo(before * (-0.5 * size), back, {0, 0});
        build.cubicTo(on, after * (0.5 * size), after * size + bend() * size);
        const Contour there = *build.open();
        const double found = turnAt(there, 1);
        const double reversed = turnAt(there.reversed(), 1);
        if (isCorner) {
            ++corners;
            hidden += std::abs(found - turn) > 1e-6 || std::abs(reversed + turn) > 1e-6 ? 1 : 0;
        } else {
            ++smooth;
            made += std::abs(found) > 1e-6 || std::abs(reversed) > 1e-6 ? 1 : 0;
        }
    }
    report("corners whose handles are in line", hidden, corners);
    report("smooth points whose handles turn", made, smooth);
}

// Straight edges written as curves, and between them a tip. The handles at the corner are up to
// three last digits long and point anywhere, and are so short beside their edges that they stand
// for none. So the contour turns as the lines do, by that much and to that side.
void lastDigitsAtStraightTips(Random& random, int count) {
    int side = 0;
    int angle = 0;
    int all = 0;
    for (int k = 0; k < count; ++k) {
        const double turn = in(random, 0.5 * pi, pi - 0.3) * (k % 2 == 0 ? 1.0 : -1.0);
        const double first = in(random, -pi, pi);
        const Vec2 before{std::cos(first), std::sin(first)};
        const Vec2 after{std::cos(first + turn), std::sin(first + turn)};
        const auto digits = [&] {
            return Vec2{0.001 * (int(in(random, 0, 7)) - 3), 0.001 * (int(in(random, 0, 7)) - 3)};
        };
        const double back = inLog(random, 1, 30);
        const double on = inLog(random, 1, 30);
        ContourBuilder build(before * -back);
        build.cubicTo(before * (-0.5 * back), digits(), {0, 0});
        build.cubicTo(digits(), after * (0.5 * on), after * on);
        const Contour there = *build.open();
        const double found = turnAt(there, 1);
        const double reversed = turnAt(there.reversed(), 1);
        ++all;
        side += found * turn > 0.0 && reversed * turn < 0.0 ? 0 : 1;
        angle += std::abs(std::abs(found) - std::abs(turn)) > 1e-6 ? 1 : 0;
    }
    report("straight tips, side", side, all);
    report("straight tips, angle", angle, all);
}

// Strokes of arcs that run back over themselves, as single-line letters do. The edges of the tip
// are never apart, which should not take long to see.
void strokesThereAndBack() {
    constexpr int kStrokes = 1000;
    ContourBuilder build({0, 0});
    for (int i = 0; i < kStrokes; ++i) {
        build.arcTo({30, 5.0 * i + 1}, 0.3);
        build.arcTo({0, 5.0 * i}, -0.3);
        build.lineTo({0, 5.0 * i + 5});
    }
    const Contour strokes = *build.open();
    const auto start = std::chrono::steady_clock::now();
    double sum = 0.0;
    for (std::size_t i = 0; i < strokes.segments().size(); ++i)
        sum += std::abs(turnAt(strokes, i));
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
#ifdef __SANITIZE_ADDRESS__
    constexpr double kMost = 5000.0;
#else
    constexpr double kMost = 250.0;
#endif
    std::printf("%d strokes there and back: %.0f ms (turns %.3f)\n", kStrokes, ms, sum);
    failures += ms > kMost ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
    const int times = argc > 1 ? std::max(1, std::atoi(argv[1])) : 1;
    Random random(20261227);
    lastDigits(random, 2000 * times, false);
    lastDigits(random, 2000 * times, true);
    firstApart(random, 1000 * times);
    lastDigitsAtPlainCorners(random, 4000 * times);
    lastDigitsAgainstTheEdges(random, 4000 * times);
    lastDigitsAtStraightTips(random, 4000 * times);
    strokesThereAndBack();
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
