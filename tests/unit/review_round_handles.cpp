// SPDX-License-Identifier: EUPL-1.2
// Reviewer's second look at corners with a cubic: openings beside a line that are only just wide
// enough.
#include "geom/corner.h"
#include "geom/intersect.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <random>
#include <vector>

using namespace hobel::geom;

namespace {

int failures = 0;
using Random = std::mt19937;

double in(Random& random, double a, double b) {
    return std::uniform_real_distribution<double>(a, b)(random);
}

double inLog(Random& random, double a, double b) {
    return std::exp(in(random, std::log(a), std::log(b)));
}

// A line along the x axis that ends at the origin, then the curve.
Contour hook(const Segment& curve) {
    return *Contour::fromSegments({Segment::line({-20, 0}, {0, 0}), curve}, false);
}

// Beside a line the disc needs no rolling: the largest one that touches the line at a place and
// is free of a point p above it follows from p alone. The first place where that is the radius
// or more is where the fillet belongs.
void justWideEnough(int curves) {
    constexpr int kPlaces = 4000;
    constexpr int kSamples = 3000;
    Random random(20261226);
    int cases = 0;
    int bad = 0;
    int narrow = 0;
    for (int i = 0; i < curves; ++i) {
        const auto any = [&](double bottom) {
            return Vec2{in(random, -20, 8), in(random, bottom, 3)};
        };
        const Segment curve = Segment::cubic({0, 0}, any(0.05), any(-1), any(0.05));
        const Contour contour = hook(curve);
        if (meetings(contour.segments()[0], curve).size() != 1 || selfMeeting(curve))
            continue;
        std::vector<Vec2> points;
        for (int k = 1; k <= kSamples; ++k)
            points.push_back(curve.pointAt(double(k) / kSamples));
        std::vector<double> largest(kPlaces + 1);
        std::vector<int> touches(kPlaces + 1);
        for (int k = 0; k <= kPlaces; ++k) {
            const double x = -20.0 * k / kPlaces;
            const auto radiusFor = [x](Vec2 p) {
                return p.y > 0.0 ? ((p.x - x) * (p.x - x) + p.y * p.y) / (2.0 * p.y)
                                 : std::numeric_limits<double>::infinity();
            };
            double best = std::numeric_limits<double>::infinity();
            int touch = 0;
            for (int j = 0; j < kSamples; ++j) {
                const double r = radiusFor(points[std::size_t(j)]);
                if (r < best) {
                    best = r;
                    touch = j + 1;
                }
            }
            // The samples lie further apart than the margin of the radii below.
            double low = double(touch - 1) / kSamples;
            double high = std::min(double(touch + 1) / kSamples, 1.0);
            for (int j = 0; j < 40; ++j) {
                const double a = low + (high - low) / 3.0;
                const double b = high - (high - low) / 3.0;
                (radiusFor(curve.pointAt(a)) < radiusFor(curve.pointAt(b)) ? high : low) =
                    radiusFor(curve.pointAt(a)) < radiusFor(curve.pointAt(b)) ? b : a;
            }
            best = std::min(best, radiusFor(curve.pointAt(0.5 * (low + high))));
            touches[std::size_t(k)] = touch;
            largest[std::size_t(k)] = best;
        }
        // Just below every peak, and at some place on the way up.
        std::vector<double> radii{largest[std::size_t(in(random, 50, kPlaces / 2))]};
        for (int k = 1; k < kPlaces; ++k)
            if (largest[std::size_t(k)] > largest[std::size_t(k) - 1] &&
                largest[std::size_t(k)] >= largest[std::size_t(k) + 1])
                radii.push_back(largest[std::size_t(k)] * (1.0 - inLog(random, 1e-5, 1e-2)));
        for (const double radius : radii) {
            if (!(radius > 0.02 && radius < 20.0))
                continue;
            int k = 1;
            while (k <= kPlaces && largest[std::size_t(k)] < radius)
                ++k;
            if (k > kPlaces)
                continue;
            const int touch = touches[std::size_t(k)];
            // An end of the curve that the disc only bumps into is no place.
            if (touch < 5 || touch > kSamples - 5)
                continue;
            const Vec2 centre{-20.0 * k / kPlaces, radius};
            const double t = double(touch) / kSamples;
            if (cross(curve.derivativeAt(t), centre - curve.pointAt(t)) <= 0.0)
                continue;
            int until = k;
            while (until <= kPlaces && largest[std::size_t(until)] >= radius)
                ++until;
            ++cases;
            narrow += until - k < kPlaces / 48;
            const CornerOutcome outcome = fillet(contour, radius, {1});
            std::optional<double> x;
            for (const Segment& s : outcome.contour.segments())
                if (s.kind() == Segment::Kind::Arc)
                    x = s.centre().x;
            if (x && std::abs(*x - centre.x) < 3.0 * 20.0 / kPlaces)
                continue;
            if (++bad <= 6) {
                std::printf("FAIL radius %.17g fits first at x = %.6g, for %d places; result %d",
                            radius, centre.x, until - k, int(outcome.corners.at(0).result));
                if (x)
                    std::printf(" at x = %.6g", *x);
                std::printf("\n  {%.17g, %.17g} {%.17g, %.17g} {%.17g, %.17g}\n",
                            curve.control1().x, curve.control1().y, curve.control2().x,
                            curve.control2().y, curve.end().x, curve.end().y);
            }
        }
    }
    std::printf("just wide enough: %d cases, %d narrower than a step, %d bad\n", cases, narrow,
                bad);
    failures += bad;
}

} // namespace

int main(int argc, char** argv) {
    const int times = argc > 1 ? std::max(1, std::atoi(argv[1])) : 1;
    justWideEnough(30 * times);
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
