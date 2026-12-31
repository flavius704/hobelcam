// SPDX-License-Identifier: EUPL-1.2
#include "geom/fit.h"

#include "geom/compare.h"
#include "geom/intersect.h"
#include "geom/polynomial.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
#include <utility>

namespace hobel::geom {

namespace {

using std::numbers::pi;

// Points of each new arc and cubic piece where the distance is measured.
constexpr int kSamples = 32;
// Halving a cubic this often leaves pieces far shorter than any tolerance, so
// the length test ends the halving long before; this only bounds it.
constexpr int kMaxHalvings = 48;

double effective(double tolerance) {
    return std::isfinite(tolerance) && isSomething(tolerance) ? tolerance : tol::kSamePoint;
}

double distanceToSegment(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 ab = b - a;
    const double squared = dot(ab, ab);
    if (isExactly(squared, 0.0))
        return distance(p, a);
    const double t = std::clamp(dot(p - a, ab) / squared, 0.0, 1.0);
    return distance(p, a + ab * t);
}

std::vector<Vec2> vertices(const Contour& contour) {
    std::vector<Vec2> points;
    for (const Segment& s : contour.segments())
        points.push_back(s.start());
    points.push_back(contour.end());
    return points;
}

Contour made(std::vector<Segment> segments, const Contour& fallback) {
    std::optional<Contour> result = Contour::fromSegments(std::move(segments), fallback.closed());
    assert(result && "new segments meet end to end by construction");
    return result ? *result : fallback;
}

// The vertex of points[from..to] farthest from the line between the ends, if it
// is further than `beyond`.
std::optional<std::size_t> farthest(const std::vector<Vec2>& points, std::size_t from,
                                    std::size_t to, double beyond) {
    std::optional<std::size_t> at;
    double worst = beyond;
    for (std::size_t i = from + 1; i < to; ++i) {
        const double d = distanceToSegment(points[i], points[from], points[to]);
        if (isExactlyLess(worst, d)) {
            worst = d;
            at = i;
        }
    }
    return at;
}

// A corner of the drawing near the middle of the run: from the vertex nearest to it that is more
// than half as far as the farthest, and further than `beyond`, on to where it goes no further away.
// That first one can be anywhere along a stroke, and would be kept for nothing.
std::optional<std::size_t> farNearMiddle(const std::vector<Vec2>& points, std::size_t from,
                                         std::size_t to, double beyond) {
    const auto most = farthest(points, from, to, beyond);
    if (!most)
        return std::nullopt;
    const auto away = [&](std::size_t i) {
        return distanceToSegment(points[i], points[from], points[to]);
    };
    const double half = std::max(beyond, away(*most) / 2.0);
    const auto fromMiddle = [&](std::size_t i) {
        return i - from > to - i ? (i - from) - (to - i) : (to - i) - (i - from);
    };
    std::size_t best = *most;
    for (std::size_t i = from + 1; i < to; ++i)
        if (fromMiddle(i) < fromMiddle(best) && isExactlyLess(half, away(i)))
            best = i;
    while (best + 1 < to && isExactlyLess(away(best), away(best + 1)))
        ++best;
    while (best - 1 > from && isExactlyLess(away(best), away(best - 1)))
        --best;
    return best;
}

// How many times over the vertices of a run are looked at before it counts as one that goes to
// and fro. Others need about twice the number of times the run can be halved.
constexpr std::size_t kMostLooks = 64;

// Marks the vertices between from and to that simplify() keeps.
void subdivide(const std::vector<Vec2>& points, std::size_t from, std::size_t to, double tolerance,
               std::vector<char>& keep, detail::Asking& asking) {
    std::vector<std::pair<std::size_t, std::size_t>> pending{{from, to}};
    std::size_t looks = 0;
    while (!pending.empty()) {
        const auto [a, b] = pending.back();
        pending.pop_back();
        looks += b - a;
        // What comes after b is done, and what comes before `from` as well.
        const std::size_t done = from + (to - b);
        if (!asking.mayGoOn(double(done) / double(points.size()), 4 * (b - a)))
            return;
        // A run that comes back to where it started would become a line of no
        // length, so its farthest vertex stays whatever the tolerance.
        const double beyond = isSame(points[a], points[b]) ? tol::kSamePoint : tolerance;
        // In a hatch drawn in one stroke the farthest vertex is always at an end of the run,
        // so each step would split off a single line and look at all the others again.
        const auto at = looks / kMostLooks < to - from ? farthest(points, a, b, beyond)
                                                       : farNearMiddle(points, a, b, beyond);
        if (at) {
            keep[*at] = 1;
            pending.push_back({a, *at});
            pending.push_back({*at, b});
        }
    }
}

bool lineFits(const std::vector<Vec2>& points, std::size_t from, std::size_t to, double tolerance) {
    if (to > from + 1 && isSame(points[from], points[to]))
        return false;
    return !farthest(points, from, to, tolerance);
}

// The vertex of points[from..to] nearest to half way along them.
std::size_t middle(const std::vector<Vec2>& points, std::size_t from, std::size_t to) {
    double total = 0.0;
    for (std::size_t i = from; i < to; ++i)
        total += distance(points[i], points[i + 1]);
    double along = 0.0;
    std::size_t best = from + 1;
    double bestGap = total;
    for (std::size_t i = from + 1; i < to; ++i) {
        along += distance(points[i - 1], points[i]);
        if (isLess(std::abs(along - total / 2.0), bestGap)) {
            bestGap = std::abs(along - total / 2.0);
            best = i;
        }
    }
    return best;
}

// The arc through the ends of points[from..to] and the vertex half way along,
// if the run lies within tolerance of it. Each line then stays within tolerance
// of the circle, and the lines turn one way round the centre over at most a
// half turn, so every point of the arc has a point of a line at the same angle
// from the centre within tolerance, and the other way round.
std::optional<Segment> arcFits(const std::vector<Vec2>& points, std::size_t from, std::size_t to,
                               double tolerance) {
    const Vec2 p = points[from];
    const Vec2 b = points[middle(points, from, to)] - p;
    const Vec2 c = points[to] - p;
    const double twice = 2.0 * cross(b, c);
    if (isExactly(twice, 0.0))
        return std::nullopt;
    const Vec2 centre =
        p + Vec2{c.y * dot(b, b) - b.y * dot(c, c), b.x * dot(c, c) - c.x * dot(b, b)} / twice;
    const double radius = distance(centre, p);
    const double turn = twice > 0.0 ? 1.0 : -1.0;
    // The sum of the steps may pass a half turn by its rounding alone, when the
    // run ends exactly opposite its start.
    const double halfTurn =
        pi * (1.0 + 4.0 * static_cast<double>(to - from) * std::numeric_limits<double>::epsilon());
    double sweep = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        const Vec2 u = points[i] - centre;
        const Vec2 w = points[i + 1] - centre;
        const double step = turn * std::atan2(cross(u, w), dot(u, w));
        sweep += step;
        if (step <= 0.0 || isExactlyLess(halfTurn, sweep))
            return std::nullopt;
        // Along a line the distance from the centre is greatest at an end and
        // least at the foot of the perpendicular.
        if (isSomething(std::abs(length(w) - radius), tolerance) ||
            radius - distanceToSegment(centre, points[i], points[i + 1]) > tolerance)
            return std::nullopt;
    }
    return Segment::arc(p, points[to], turn * std::tan(std::min(sweep, pi) / 4.0));
}

// The last `to` from `least` up to `last` for which fits(to) holds, searched by
// doubling and then halving, or nothing if fits(least) does not hold. A fit
// usually stops holding for good once it fails; where it does not, a shorter
// run is taken, which is still a fit.
std::optional<std::size_t> longest(std::size_t least, std::size_t last,
                                   const std::function<bool(std::size_t)>& fits) {
    if (least > last || !fits(least))
        return std::nullopt;
    std::size_t good = least;
    std::size_t step = 1;
    while (good + step <= last && fits(good + step)) {
        good += step;
        step *= 2;
    }
    std::size_t bad = std::min(good + step, last + 1);
    while (bad - good > 1) {
        const std::size_t mid = good + (bad - good) / 2;
        (fits(mid) ? good : bad) = mid;
    }
    return good;
}

void fitLines(const std::vector<Vec2>& points, std::size_t first, std::size_t last,
              double tolerance, std::vector<Segment>& out, detail::Asking& asking) {
    std::size_t at = first;
    // Once it was told to stop nothing fits any more, so the search ends too.
    const auto mayTry = [&](std::size_t to) {
        return asking.mayGoOn(double(at) / double(points.size()), 10 * (to - at));
    };
    while (at < last && !asking.isStopped()) {
        const auto line = longest(at + 1, last, [&](std::size_t to) {
            return mayTry(to) && lineFits(points, at, to, tolerance);
        });
        const std::optional<std::size_t> arcEnd = longest(at + 2, last, [&](std::size_t to) {
            return mayTry(to) && arcFits(points, at, to, tolerance).has_value();
        });
        if (asking.isStopped())
            return;
        const std::size_t lineEnd = *line;
        if (arcEnd && *arcEnd > lineEnd) {
            out.push_back(*arcFits(points, at, *arcEnd, tolerance));
            at = *arcEnd;
        } else {
            out.push_back(Segment::line(points[at], points[lineEnd]));
            at = lineEnd;
        }
    }
}

// An arc from `from` to `to` that leaves `from` along `tangent`, or nothing if it
// would sweep more than a half turn. The angle between the tangent and the chord
// is half the sweep.
std::optional<Segment> arcLeaving(Vec2 from, Vec2 to, Vec2 tangent) {
    const Vec2 chord = to - from;
    const double half = std::atan2(cross(tangent, chord), dot(tangent, chord));
    if (isExactlyLess(pi / 2.0, std::abs(half)))
        return std::nullopt;
    return Segment::arc(from, to, std::tan(half / 2.0));
}

std::optional<Segment> arcArriving(Vec2 from, Vec2 to, Vec2 tangent) {
    const Vec2 chord = to - from;
    const double half = std::atan2(cross(chord, tangent), dot(chord, tangent));
    if (isExactlyLess(pi / 2.0, std::abs(half)))
        return std::nullopt;
    return Segment::arc(from, to, std::tan(half / 2.0));
}

// Two arcs from the cubic's start to its end with its end tangents, meeting with
// one tangent at a joint. The joint is the midpoint of the two points a distance d
// along the tangents from each end, with d chosen so that the line between those
// points is 2d long: then both arcs touch that line at the joint. With v the
// chord, t the sum of the unit tangents and c their dot product, that is
// 2(1 - c)d² + 2(v·t)d - v·v = 0, whose positive root is taken in a form that
// stays exact as c nears 1.
std::optional<std::pair<Segment, Segment>> biarc(const Segment& cubic) {
    const Vec2 p0 = cubic.start();
    const Vec2 p1 = cubic.end();
    const Vec2 t0 = cubic.startDirection();
    const Vec2 t1 = cubic.endDirection();
    const Vec2 v = p1 - p0;
    const double vv = dot(v, v);
    if (isExactly(vv, 0.0))
        return std::nullopt;
    const double vt = dot(v, t0 + t1);
    const double denominator =
        vt + std::sqrt(std::max(0.0, vt * vt + 2.0 * (1.0 - dot(t0, t1)) * vv));
    if (!(denominator > 0.0))
        return std::nullopt;
    const double d = vv / denominator;
    const Vec2 joint = midpoint(p0 + t0 * d, p1 - t1 * d);
    const std::optional<Segment> first = arcLeaving(p0, joint, t0);
    const std::optional<Segment> second = arcArriving(joint, p1, t1);
    if (!first || !second)
        return std::nullopt;
    return std::pair{*first, *second};
}

double distanceTo(const Segment& s, Vec2 p) {
    return distance(p, s.pointAt(nearestParameter(s, p)));
}

// Whether p lies within the tolerance of the cubic. Nearly always a few steps from t, where the
// last point was near, show that it does. Only when they do not is it worth looking for the
// nearest point of the whole curve, which takes some thirty times as long.
bool isNear(const Segment& cubic, Vec2 p, double tolerance, double& t) {
    for (int step = 0; step < 4; ++step) {
        const Vec2 off = p - cubic.pointAt(t);
        if (isNothing(length(off), tolerance))
            return true;
        const Vec2 along = cubic.derivativeAt(t);
        const double squared = dot(along, along);
        if (isExactly(squared, 0.0))
            break;
        t = std::clamp(t + dot(off, along) / squared, 0.0, 1.0);
    }
    t = nearestParameter(cubic, p);
    return isSame(p, cubic.pointAt(t), tolerance);
}

bool biarcFits(const Segment& cubic, const std::pair<Segment, Segment>& arcs, double tolerance) {
    double nearFirst = 0.0;
    double nearSecond = 0.5;
    for (int k = 0; k <= kSamples; ++k) {
        const double t = static_cast<double>(k) / kSamples;
        const Vec2 p = cubic.pointAt(t);
        if (std::min(distanceTo(arcs.first, p), distanceTo(arcs.second, p)) > tolerance)
            return false;
        if (!isNear(cubic, arcs.first.pointAt(t), tolerance, nearFirst) ||
            !isNear(cubic, arcs.second.pointAt(t), tolerance, nearSecond))
            return false;
    }
    return true;
}

// Trying whether two arcs fit takes some tens of microseconds.
constexpr std::size_t kStepsPerPiece = 10'000;

// goesOn() is asked before each piece.
void fitPiece(const Segment& cubic, double tolerance, int halvings, std::vector<Segment>& out,
              const std::function<bool()>& goesOn) {
    if (!goesOn())
        return;
    // A piece no longer than the tolerance lies within it of its chord.
    if (halvings >= kMaxHalvings || isNothing(cubic.length(), tolerance)) {
        if (!isExactly(cubic.start(), cubic.end()))
            out.push_back(Segment::line(cubic.start(), cubic.end()));
        return;
    }
    if (const auto arcs = biarc(cubic); arcs && biarcFits(cubic, *arcs, tolerance)) {
        out.push_back(arcs->first);
        out.push_back(arcs->second);
        return;
    }
    const auto [left, right] = cubic.split(0.5);
    fitPiece(left, tolerance, halvings + 1, out, goesOn);
    fitPiece(right, tolerance, halvings + 1, out, goesOn);
}

// A pair of arcs turns one way each but may turn both ways together; a cubic
// that changes its way of turning is first cut where it does, so each piece
// starts with a fair chance of fitting.
void fitCubic(const Segment& cubic, double tolerance, std::vector<Segment>& out,
              const std::function<bool()>& goesOn) {
    // The derivative is 3(At² + Bt + C); the curvature changes sign where
    // cross(derivative, second derivative) does, which is
    // -cross(A, B)t² + 2cross(C, A)t + cross(C, B).
    const Vec2 a = cubic.control1() - cubic.start();
    const Vec2 b = cubic.control2() - cubic.control1();
    const Vec2 c = cubic.end() - cubic.control2();
    const Vec2 A = a - 2.0 * b + c;
    const Vec2 B = 2.0 * (b - a);
    const Vec2 C = a;
    const std::vector<double> inflections =
        signChanges(std::array<double, 3>{cross(C, B), 2.0 * cross(C, A), -cross(A, B)});
    Segment rest = cubic;
    double done = 0.0;
    for (const double t : inflections) {
        const auto [piece, after] = rest.split((t - done) / (1.0 - done));
        fitPiece(piece, tolerance, 0, out, goesOn);
        rest = after;
        done = t;
    }
    fitPiece(rest, tolerance, 0, out, goesOn);
}

} // namespace

Contour simplify(const Contour& contour, double tolerance) {
    return *simplify(contour, tolerance, {});
}

std::optional<Contour> simplify(const Contour& contour, double tolerance, const GoesOn& goesOn) {
    tolerance = effective(tolerance);
    detail::Asking asking(goesOn);
    const std::vector<Segment>& segments = contour.segments();
    const std::size_t n = segments.size();
    const std::vector<Vec2> points = vertices(contour);
    std::vector<char> keep(n + 1, 0);
    keep[0] = keep[n] = 1;
    bool onlyLines = true;
    for (std::size_t i = 0; i < n; ++i) {
        if (segments[i].kind() != Segment::Kind::Line) {
            keep[i] = keep[i + 1] = 1;
            onlyLines = false;
        }
    }
    // Between neighbouring kept vertices more than one segment apart there are
    // only lines, since every other kind keeps both its ends. A closed contour of
    // lines is one run from its start back to it, which keeps the vertex
    // farthest from the start by the rule for runs that come back.
    std::size_t from = 0;
    for (std::size_t i = 1; i <= n; ++i) {
        if (keep[i]) {
            subdivide(points, from, i, tolerance, keep, asking);
            from = i;
        }
    }
    if (asking.isStopped())
        return std::nullopt;
    if (contour.closed() && onlyLines && n >= 3 &&
        std::count(keep.begin(), keep.end() - 1, 1) < 3) {
        // Two vertices would make a closed contour with no inside: keep the one
        // farthest from the line through them.
        const auto other =
            static_cast<std::size_t>(std::find(keep.begin() + 1, keep.end(), 1) - keep.begin());
        std::size_t at = 0;
        double worst = -1.0;
        for (std::size_t i = 1; i < n; ++i) {
            const double d = distanceToSegment(points[i], points[0], points[other]);
            if (i != other && isExactlyLess(worst, d)) {
                worst = d;
                at = i;
            }
        }
        keep[at] = 1;
    }

    std::vector<Segment> out;
    from = 0;
    for (std::size_t i = 1; i <= n; ++i) {
        if (!keep[i])
            continue;
        out.push_back(i == from + 1 ? segments[from] : Segment::line(points[from], points[i]));
        from = i;
    }
    return made(std::move(out), contour);
}

Contour fitArcs(const Contour& contour, double tolerance) {
    return *fitArcs(contour, tolerance, {});
}

std::optional<Contour> fitArcs(const Contour& contour, double tolerance, const GoesOn& goesOn) {
    tolerance = effective(tolerance);
    detail::Asking asking(goesOn);
    const std::vector<Segment>& segments = contour.segments();
    const std::vector<Vec2> points = vertices(contour);
    std::vector<Segment> out;
    std::size_t i = 0;
    const auto nextPiece = [&] {
        return asking.mayGoOn(double(i) / double(segments.size()), kStepsPerPiece);
    };
    while (i < segments.size() && !asking.isStopped()) {
        switch (segments[i].kind()) {
        case Segment::Kind::Arc:
            out.push_back(segments[i]);
            ++i;
            break;
        case Segment::Kind::Cubic:
            fitCubic(segments[i], tolerance, out, nextPiece);
            ++i;
            break;
        case Segment::Kind::Line: {
            std::size_t j = i;
            while (j < segments.size() && segments[j].kind() == Segment::Kind::Line)
                ++j;
            fitLines(points, i, j, tolerance, out, asking);
            i = j;
            break;
        }
        }
    }
    if (asking.isStopped())
        return std::nullopt;
    if (out.empty())
        return contour; // a cubic shorter than the tolerance that ends where it starts
    return made(std::move(out), contour);
}

} // namespace hobel::geom
