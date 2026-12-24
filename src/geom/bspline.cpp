// SPDX-License-Identifier: EUPL-1.2
#include "geom/bspline.h"

#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace hobel::geom {

namespace {

constexpr int kHighestDegree = 25;
// Halving a piece this often makes it shorter than anything visible, so a curve that still
// does not fit has weights no drawing has.
constexpr int kMostHalvings = 14;
// The bulge of a half circle is 1. An arc much longer than that has a centre that depends on
// the last digits of its ends, so it is halved first.
constexpr double kLargestBulge = 1.5;
// Where a curve is compared with what replaces it.
constexpr int kSamples = 8;
// Half the tolerance, because the largest error may lie between two samples.
constexpr double kFit = 0.5 * tol::kCurve;

// A point times its weight, and the weight. Rational curves are ordinary ones here.
struct Weighted {
    Vec2 p;
    double w = 1.0;
};

Weighted between(const Weighted& a, const Weighted& b, double t) {
    // This form gives exactly the common value when a and b are equal.
    return {a.p + (b.p - a.p) * t, a.w + (b.w - a.w) * t};
}

Vec2 pointOf(const Weighted& a) {
    return a.p / a.w;
}

// Control points of a Bezier curve.
using Bezier = std::vector<Weighted>;

// The piece of the spline over the knots from `span` to `span + 1`. Its control point j is
// the blossom of the piece with the first knot p - j times and the second j times as
// arguments; de Boor's scheme computes a blossom when each round takes its own argument.
Bezier pieceOf(const std::vector<Weighted>& points, const std::vector<double>& knots,
               std::size_t degree, std::size_t span) {
    const double from = knots[span];
    const double to = knots[span + 1];
    Bezier piece;
    piece.reserve(degree + 1);
    std::vector<Weighted> work(degree + 1);
    for (std::size_t j = 0; j <= degree; ++j) {
        for (std::size_t i = 0; i <= degree; ++i)
            work[i] = points[span - degree + i];
        for (std::size_t round = 1; round <= degree; ++round) {
            const double at = round <= j ? to : from;
            for (std::size_t i = degree; i >= round; --i) {
                const double low = knots[span - degree + i];
                const double high = knots[span + i - round + 1];
                work[i] = between(work[i - 1], work[i], (at - low) / (high - low));
            }
        }
        piece.push_back(work[degree]);
    }
    return piece;
}

std::pair<Bezier, Bezier> halves(Bezier curve) {
    Bezier left{curve.front()};
    Bezier right{curve.back()};
    for (std::size_t left_over = curve.size() - 1; left_over > 0; --left_over) {
        for (std::size_t i = 0; i < left_over; ++i)
            curve[i] = between(curve[i], curve[i + 1], 0.5);
        left.push_back(curve.front());
        right.push_back(curve[left_over - 1]);
    }
    std::reverse(right.begin(), right.end());
    return {std::move(left), std::move(right)};
}

Vec2 pointAt(Bezier curve, double t) {
    for (std::size_t left_over = curve.size() - 1; left_over > 0; --left_over)
        for (std::size_t i = 0; i < left_over; ++i)
            curve[i] = between(curve[i], curve[i + 1], t);
    return pointOf(curve.front());
}

// The angle by which the way turns at `via`. Every point of an arc from `from` to `to` gives
// the same one, half the angle of the arc, and the rest of the circle gives the opposite sign.
double turnAt(Vec2 from, Vec2 via, Vec2 to) {
    return std::atan2(cross(via - from, to - via), dot(via - from, to - via));
}

std::optional<Segment> asArc(Vec2 start, Vec2 end, const std::vector<Vec2>& samples) {
    const double turn = turnAt(start, samples[samples.size() / 2], end);
    const double bulge = std::tan(0.5 * turn);
    const Segment arc = Segment::arc(start, end, bulge);
    if (std::abs(bulge) > kLargestBulge || arc.kind() != Segment::Kind::Arc)
        return std::nullopt;
    const Vec2 centre = arc.centre();
    const double radius = arc.radius();
    for (const Vec2 p : samples) {
        if (!(std::abs(distance(p, centre) - radius) <= kFit) ||
            (turnAt(start, p, end) > 0.0) != (turn > 0.0))
            return std::nullopt;
    }
    return arc;
}

// The control points lie on the straight way from the first to the last, none beyond them,
// so the curve is that way.
bool isStraight(const Bezier& curve) {
    const Vec2 start = pointOf(curve.front());
    const Vec2 way = pointOf(curve.back()) - start;
    const double size = length(way);
    if (!(size > tol::kSamePoint))
        return false;
    return std::all_of(curve.begin(), curve.end(), [&](const Weighted& control) {
        const Vec2 p = pointOf(control) - start;
        const double along = dot(p, way) / size;
        return std::abs(cross(p, way)) / size <= tol::kSamePoint && along >= -tol::kSamePoint &&
               along <= size + tol::kSamePoint;
    });
}

// Adds a curve that no single cubic gives exactly.
bool approximate(const Bezier& curve, bool rational, int halvings, std::size_t most,
                 std::vector<Segment>& result) {
    if (result.size() >= most)
        return false;
    if (isStraight(curve)) {
        result.push_back(Segment::line(pointOf(curve.front()), pointOf(curve.back())));
        return true;
    }
    const Vec2 start = pointOf(curve.front());
    const Vec2 end = pointOf(curve.back());
    std::vector<Vec2> samples;
    samples.reserve(kSamples - 1);
    for (int i = 1; i < kSamples; ++i)
        samples.push_back(pointAt(curve, static_cast<double>(i) / kSamples));

    // A curve without weights is never an arc. One that only comes near it would get corners.
    if (const auto arc = rational ? asArc(start, end, samples) : std::nullopt) {
        result.push_back(*arc);
        return true;
    }
    // The cubic with the same ends and the same speed at both.
    const double degree = static_cast<double>(curve.size() - 1);
    const Weighted& second = curve[1];
    const Weighted& lastButOne = curve[curve.size() - 2];
    const Vec2 control1 =
        start + (pointOf(second) - start) * (degree * second.w / curve.front().w / 3.0);
    const Vec2 control2 =
        end + (pointOf(lastButOne) - end) * (degree * lastButOne.w / curve.back().w / 3.0);
    const Segment cubic = Segment::cubic(start, control1, control2, end);
    bool fits = true;
    for (int i = 1; i < kSamples && fits; ++i) {
        fits = distance(cubic.pointAt(static_cast<double>(i) / kSamples),
                        samples[static_cast<std::size_t>(i - 1)]) <= kFit;
    }
    if (fits) {
        result.push_back(cubic);
        return true;
    }
    if (halvings == 0)
        return false;
    const auto [left, right] = halves(curve);
    return approximate(left, rational, halvings - 1, most, result) &&
           approximate(right, rational, halvings - 1, most, result);
}

bool addPiece(const Bezier& curve, bool rational, std::size_t most, std::vector<Segment>& result) {
    if (result.size() >= most)
        return false;
    const std::size_t degree = curve.size() - 1;
    if (degree == 1 || isStraight(curve)) {
        result.push_back(Segment::line(pointOf(curve.front()), pointOf(curve.back())));
        return true;
    }
    if (rational || degree > 3)
        return approximate(curve, rational, kMostHalvings, most, result);
    if (degree == 2) {
        const Vec2 middle = curve[1].p;
        result.push_back(
            Segment::cubic(curve[0].p, curve[0].p + (middle - curve[0].p) * (2.0 / 3.0),
                           curve[2].p + (middle - curve[2].p) * (2.0 / 3.0), curve[2].p));
        return true;
    }
    result.push_back(Segment::cubic(curve[0].p, curve[1].p, curve[2].p, curve[3].p));
    return true;
}

bool isSound(const BSpline& spline) {
    if (spline.degree < 1 || spline.degree > kHighestDegree)
        return false;
    const std::size_t degree = static_cast<std::size_t>(spline.degree);
    if (spline.points.size() < degree + 1 ||
        spline.knots.size() != spline.points.size() + degree + 1 ||
        (!spline.weights.empty() && spline.weights.size() != spline.points.size()))
        return false;
    return std::all_of(spline.points.begin(), spline.points.end(),
                       [](Vec2 p) { return std::isfinite(p.x) && std::isfinite(p.y); }) &&
           std::all_of(spline.weights.begin(), spline.weights.end(),
                       [](double w) { return std::isfinite(w) && w > 0.0; }) &&
           std::all_of(spline.knots.begin(), spline.knots.end(),
                       [](double k) { return std::isfinite(k); }) &&
           std::is_sorted(spline.knots.begin(), spline.knots.end());
}

} // namespace

std::optional<std::vector<Segment>> segmentsOf(const BSpline& spline, std::size_t most) {
    if (!isSound(spline))
        return std::nullopt;
    const std::size_t degree = static_cast<std::size_t>(spline.degree);
    // Equal weights change nothing.
    const bool rational = std::any_of(spline.weights.begin(), spline.weights.end(),
                                      [&](double w) { return w != spline.weights.front(); });
    std::vector<Weighted> points;
    points.reserve(spline.points.size());
    for (std::size_t i = 0; i < spline.points.size(); ++i) {
        const double weight = rational ? spline.weights[i] : 1.0;
        points.push_back({spline.points[i] * weight, weight});
    }

    std::vector<Segment> result;
    std::optional<Vec2> last;
    for (std::size_t span = degree; span < points.size(); ++span) {
        if (!(spline.knots[span] < spline.knots[span + 1]))
            continue;
        const Bezier piece = pieceOf(points, spline.knots, degree, span);
        if (std::any_of(piece.begin(), piece.end(), [](const Weighted& p) {
                return !std::isfinite(p.p.x) || !std::isfinite(p.p.y) || !(p.w > 0.0);
            }))
            return std::nullopt;
        if (last && distance(*last, pointOf(piece.front())) > tol::kSamePoint)
            return std::nullopt;
        const std::size_t before = result.size();
        if (!addPiece(piece, rational, most, result))
            return std::nullopt;
        if (last) // rounding may have left them a last digit apart
            result[before] = result[before].withEnds(*last, result[before].end());
        last = result.back().end();
    }
    if (result.empty())
        return std::nullopt;
    return result;
}

namespace {

// One line of the system: below * x[i - 1] + middle * x[i] + above * x[i + 1] = right.
struct Row {
    double below = 0.0, middle = 1.0, above = 0.0, right = 0.0;
};

// By elimination. In all rows here the middle outweighs the rest, so no pivots are needed.
std::vector<double> solve(std::vector<Row> rows) {
    for (std::size_t i = 1; i < rows.size(); ++i) {
        const double times = rows[i].below / rows[i - 1].middle;
        rows[i].middle -= times * rows[i - 1].above;
        rows[i].right -= times * rows[i - 1].right;
    }
    std::vector<double> x(rows.size());
    for (std::size_t i = rows.size(); i-- > 0;) {
        const double next = i + 1 < rows.size() ? rows[i].above * x[i + 1] : 0.0;
        x[i] = (rows[i].right - next) / rows[i].middle;
    }
    return x;
}

// The second derivative is the same on both sides of a value, divided by both steps so that
// very long and very short ones do not leave the range of double.
Row between(double before, double value, double after, double stepBefore, double stepAfter) {
    const double all = stepBefore + stepAfter;
    const double a = stepAfter / all;
    const double b = stepBefore / all;
    return {a, 2.0, b, 3.0 * (a * (value - before) / stepBefore + b * (after - value) / stepAfter)};
}

} // namespace

std::vector<double> slopesThrough(const std::vector<double>& values,
                                  const std::vector<double>& steps, std::optional<double> first,
                                  std::optional<double> last) {
    const std::size_t n = values.size();
    if (n < 2)
        return std::vector<double>(n, 0.0);
    std::vector<Row> rows(n);
    if (first)
        rows.front().right = *first;
    else
        rows.front() = {0.0, 2.0, 1.0, 3.0 * (values[1] - values[0]) / steps[0]};
    for (std::size_t i = 1; i + 1 < n; ++i)
        rows[i] = between(values[i - 1], values[i], values[i + 1], steps[i - 1], steps[i]);
    if (last)
        rows.back().right = *last;
    else
        rows.back() = {1.0, 2.0, 0.0, 3.0 * (values[n - 1] - values[n - 2]) / steps[n - 2]};
    return solve(std::move(rows));
}

std::vector<double> slopesAround(const std::vector<double>& values,
                                 const std::vector<double>& steps) {
    const std::size_t n = values.size();
    if (n < 2)
        return std::vector<double>(n, 0.0);
    // The slope at the first value, s, is in the row of the last one too. The others depend on
    // it in a straight way, x = p + s * q, so it is found from what its own row then says.
    std::vector<Row> rows(n - 1);
    for (std::size_t i = 1; i < n; ++i)
        rows[i - 1] =
            between(values[i - 1], values[i], values[(i + 1) % n], steps[i - 1], steps[i]);
    std::vector<Row> ofFirst = rows;
    for (Row& row : ofFirst)
        row.right = 0.0;
    ofFirst.front().right -= rows.front().below;
    ofFirst.back().right -= rows.back().above;
    const std::vector<double> p = solve(std::move(rows));
    const std::vector<double> q = solve(std::move(ofFirst));
    const Row own = between(values.back(), values[0], values[1], steps.back(), steps[0]);
    const double s = (own.right - own.below * p.back() - own.above * p.front()) /
                     (own.middle + own.below * q.back() + own.above * q.front());
    std::vector<double> slopes{s};
    for (std::size_t i = 0; i < p.size(); ++i)
        slopes.push_back(p[i] + s * q[i]);
    return slopes;
}

} // namespace hobel::geom
