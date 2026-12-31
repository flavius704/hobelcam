// SPDX-License-Identifier: EUPL-1.2
// Review of M4-07 and M4-09: the nearest point of cubics whose distance from p is
// constant up to rounding, or nearly so, at many sizes and far from the origin, against
// dense sampling. And lines that start on a cubic where its range is halved, which
// meetings() must find.
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

namespace {
using namespace hobel::geom;

int failed = 0;
int checks = 0;

void check(bool ok, const char* what, int round) {
    ++checks;
    if (!ok) {
        ++failed;
        std::printf("%s, round %d\n", what, round);
    }
}

class Numbers {
public:
    double between(double low, double high) {
        return low + (high - low) * (double(m_source()) / double(std::mt19937::max()));
    }

private:
    std::mt19937 m_source{20261222};
};

double sampled(const Segment& s, Vec2 p) {
    double best = distance(p, s.end());
    for (int i = 0; i < 1000; ++i)
        best = std::min(best, distance(p, s.pointAt(0.001 * i)));
    return best;
}

// An arc of `sweep` around the centre as one cubic, stretched along its own x.
Segment roundCubic(Vec2 centre, double radius, double turn, double sweep, double stretch) {
    const double h = 4.0 / 3.0 * std::tan(sweep / 4.0);
    const double c = std::cos(sweep), s = std::sin(sweep);
    const auto at = [&](double x, double y) {
        x *= stretch;
        return centre + Vec2{x * std::cos(turn) - y * std::sin(turn),
                             x * std::sin(turn) + y * std::cos(turn)} *
                            radius;
    };
    return Segment::cubic(at(1, 0), at(1, h), at(c + h * s, s - h * c), at(c, s));
}

void roundOnes(Numbers& numbers) {
    for (int round = 0; round < 600; ++round) {
        const double radius = std::pow(10.0, numbers.between(-2, 4));
        const double far = round % 2 ? 100000.0 : 0.0;
        const Vec2 centre{numbers.between(-far, far), numbers.between(-far, far)};
        const Segment s = roundCubic(centre, radius, numbers.between(0, 6.28),
                                     numbers.between(0.05, 3.0), round % 5 ? 1.0 : 1.0 + 1e-9);
        // At the centre and so near it that the distance changes by little more than
        // rounding.
        const double off = round % 3 ? radius * std::pow(10.0, numbers.between(-16, -5)) : 0.0;
        const Vec2 p = centre + Vec2{numbers.between(-off, off), numbers.between(-off, off)};
        // Places as near as each other but for kSamePoint count as equally near, and the first is
        // taken: around the centre it would be up to the last digit otherwise.
        check(distance(p, s.pointAt(nearestParameter(s, p))) <= sampled(s, p) + tol::kSamePoint,
              "round cubic: not the nearest point", round);
    }
}

// Took 7 s before M4-09, without being round.
void nearlyStraight() {
    const Segment s = Segment::cubic(
        {0.73346396145988557, 0.21592905682397889}, {0.74346297504869718, 0.20952412205035165},
        {0.68576489972698818, 0.24648300861621153}, {0.31011319256190706, 0.48710921245358774});
    const Vec2 p{0.99941163204426076, 0.62886457697031961};
    check(distance(p, s.pointAt(nearestParameter(s, p))) <= sampled(s, p) + 1e-9,
          "nearly straight cubic: not the nearest point", 0);
}

void linesFromHalvings(Numbers& numbers) {
    for (int round = 0; round < 4000; ++round) {
        const double size = std::pow(10.0, numbers.between(-1, 3));
        const auto point = [&] {
            const double x = numbers.between(-size, size);
            return Vec2{x, numbers.between(-size, size)};
        };
        const Vec2 a = point(), b = point(), d = point();
        // Every second one has a cusp at 1/2.
        const Vec2 c = round % 2 ? a + b - d : point();
        const Segment s = Segment::cubic(a, b, c, d);
        const double t = round % 2 ? 0.5 : (1 + round / 2 % 15) / 16.0;
        const Vec2 on = s.pointAt(t);
        const auto found = meetings(s, Segment::line(on, point()));
        check(std::any_of(
                  found.begin(), found.end(),
                  [&](const Meeting& m) { return distance(m.point, on) <= 2.0 * tol::kSamePoint; }),
              "line that starts on the cubic: not found", round);
    }
}
} // namespace

int main() {
    Numbers numbers;
    const auto started = std::chrono::steady_clock::now();
    roundOnes(numbers);
    nearlyStraight();
    linesFromHalvings(numbers);
    // Far below a second in a release build, and minutes before M4-09.
    check(std::chrono::steady_clock::now() - started < std::chrono::seconds(60), "too slow", 0);
    std::printf("%d checks, %d failures\n", checks, failed);
    return failed ? 1 : 0;
}
