// SPDX-License-Identifier: EUPL-1.2
#include "oracle.h"
#include "limits.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace oracle {
namespace {
using namespace limits;
Point operator+(Point a, Point b) {
    return {a.x + b.x, a.y + b.y};
}
Point operator-(Point a, Point b) {
    return {a.x - b.x, a.y - b.y};
}
Point operator*(Point a, double s) {
    return {a.x * s, a.y * s};
}
double dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}
double squared(Point a) {
    return dot(a, a);
}
double length(Point a) {
    return std::sqrt(squared(a));
}
Point left(Point a) {
    return {-a.y, a.x};
}
bool valid(Point a) {
    return std::abs(a.x) <= maxCoordinate && std::abs(a.y) <= maxCoordinate;
}
constexpr Report pass{Verdict::pass, "sampled checks passed"};
constexpr Report unknown{Verdict::inconclusive, "invalid fixture or sampling budget exceeded"};

struct Edge {
    Point a, b;
    double norm2;
    double distance2(Point p) const {
        const Point d = b - a;
        const double t = std::clamp(dot(p - a, d) / norm2, 0., 1.);
        return squared((p - a) - d * t);
    }
};
struct Mesh {
    std::vector<Edge> edges;

    bool line(Point a, Point b) {
        if (!valid(a) || !valid(b) || edges.size() >= maxEdges || squared(b - a) == 0)
            return false;
        edges.push_back({a, b, squared(b - a)});
        return true;
    }

    bool arc(Point a, Point b, double bulge, int depth = 0) {
        if (depth > maxDepth || !std::isfinite(bulge) || bulge == 0 || !valid(a) || !valid(b))
            return false;
        // The signed sagitta gives the midpoint without reconstructing a
        // centre, which can be very far away for shallow arcs.
        if (std::abs(bulge) * length(b - a) / 2 <= flat)
            return line(a, b);
        const Point m = (a + b) * 0.5 - left(b - a) * (bulge / 2);
        const double half = bulge / (1 + std::hypot(1., bulge));
        return arc(a, m, half, depth + 1) && arc(m, b, half, depth + 1);
    }

    bool cubic(Point a, Point u, Point v, Point b, int depth = 0) {
        if (depth > maxDepth || !valid(u) || !valid(v))
            return false;
        // The control hull lies in the convex tube about the finite
        // chord. A distance to the infinite line would miss overshoot.
        const Edge chord{a, b, squared(b - a)};
        if (chord.norm2 > 0 && std::max(chord.distance2(u), chord.distance2(v)) <= flat * flat)
            return line(a, b);
        const Point x = (a + u) * 0.5, y = (u + v) * 0.5, z = (v + b) * 0.5;
        const Point l = (x + y) * 0.5, r = (y + z) * 0.5, m = (l + r) * 0.5;
        return cubic(a, x, l, m, depth + 1) && cubic(m, r, z, b, depth + 1);
    }

    bool build(const Region& region) {
        for (const auto& contour : region) {
            Point p = contour.start;
            const auto start = edges.size();
            if (!valid(p))
                return false;
            for (const auto& s : contour.segments) {
                if (!valid(s.end))
                    return false;
                switch (s.kind) {
                case Segment::Kind::line:
                    if (!line(p, s.end))
                        return false;
                    break;
                case Segment::Kind::arc:
                    if (!arc(p, s.end, s.bulge))
                        return false;
                    break;
                case Segment::Kind::cubic:
                    if (!cubic(p, s.first, s.second, s.end))
                        return false;
                    break;
                default:
                    return false;
                }
                p = s.end;
            }
            if (edges.size() - start < 3 || p.x != contour.start.x || p.y != contour.start.y)
                return false;
        }
        return true;
    }

    // Positive in material. Half-open y intervals count a vertex once
    // on crossings and an even number of times at tangencies.
    double clearance(Point p) const {
        bool inside = false;
        double best = std::numeric_limits<double>::infinity();
        for (const auto& e : edges) {
            if ((e.a.y > p.y) != (e.b.y > p.y) &&
                p.x < e.a.x + (p.y - e.a.y) * (e.b.x - e.a.x) / (e.b.y - e.a.y))
                inside = !inside;
            // Reject distant edges cheaply during the dense cutter walk.
            const double dy = std::max(std::min(e.a.y, e.b.y) - p.y, p.y - std::max(e.a.y, e.b.y));
            if (dy > 0 && dy * dy >= best)
                continue;
            const double dx = std::max(std::min(e.a.x, e.b.x) - p.x, p.x - std::max(e.a.x, e.b.x));
            if (dx > 0 && dx * dx >= best)
                continue;
            best = std::min(best, e.distance2(p));
        }
        return (inside ? 1. : -1.) * std::sqrt(best);
    }
};

struct Box {
    Point low{maxCoordinate, maxCoordinate}, high{-maxCoordinate, -maxCoordinate};
    void add(Point p) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y)};
    }
};

// The expected field need only supply a sign and a conservative band
// near boundaries. Choosing probes from both sides prevents a missing
// component from selecting itself out of the test.
template <class Field>
Report compare(const Mesh& a, const Mesh& b, const Mesh& out, double amount, Field expected) {
    Box box;
    for (const Mesh* mesh : {&a, &b, &out})
        for (const auto& e : mesh->edges)
            box.add(e.a);
    if (box.low.x > box.high.x)
        return pass;
    const double pad = std::max(0., amount) + pitch;
    const Point span = box.high - box.low + Point{2 * pad, 2 * pad};
    if (std::max(span.x, span.y) > pitch * maxAxis)
        return unknown;
    const auto probe = [&](Point p) {
        const double want = expected(p);
        if (std::abs(want) <= band)
            return pass;
        const double got = out.clearance(p);
        if (std::abs(got) <= flat || (want > 0) == (got > 0))
            return pass;
        return Report{Verdict::mismatch, want > 0 ? "missing material" : "extra material", p};
    };

    for (const Mesh* mesh : {&out, &a, &b}) {
        for (const auto& e : mesh->edges) {
            const double len = std::sqrt(e.norm2);
            // A short chamfer can have two correct endpoints and a wrong interior.
            const int count = 2 * static_cast<int>(std::ceil(len / pitch));
            const Point normal = left(e.b - e.a) * (1 / len);
            for (int i = 0; i < count; ++i) {
                const Point p = e.a + (e.b - e.a) * (double(i) / count);
                if (mesh == &out && std::abs(expected(p)) > band)
                    return {Verdict::mismatch, "wrong boundary distance", p};
                // Near total erosion the surviving strip can be far from
                // either source edge and much narrower than a grid cell.
                if (mesh == &a && amount != 0) {
                    for (double sign : {-1., 1.}) {
                        auto r = probe(p + normal * (sign * (std::abs(amount) + 2 * band)));
                        if (r.verdict != Verdict::pass)
                            return r;
                    }
                }
                for (double delta : {-pitch / 3, -2 * band, 2 * band, pitch / 3}) {
                    auto r = probe(p + normal * delta);
                    if (r.verdict != Verdict::pass)
                        return r;
                }
            }
        }
    }

    std::mt19937 rng(20261221);
    const auto jitter = [&] { return double(rng()) / (double(rng.max()) + 1); };
    const int nx = static_cast<int>(std::ceil(span.x / pitch));
    const int ny = static_cast<int>(std::ceil(span.y / pitch));
    for (int i = 0; i < nx; ++i)
        for (int j = 0; j < ny; ++j) {
            for (Point shift : {Point{0.5, 0.5}, Point{jitter(), jitter()}}) {
                const Point p = box.low - Point{pad, pad} +
                                Point{(i + shift.x) * span.x / nx, (j + shift.y) * span.y / ny};
                auto r = probe(p);
                if (r.verdict != Verdict::pass)
                    return r;
            }
        }
    return pass;
}
} // namespace

Report offset(const Region& source, double amount, const Region& result) {
    Mesh a, out;
    if (!std::isfinite(amount) || !a.build(source) || !out.build(result))
        return unknown;
    const auto field = [&](Point p) { return a.clearance(p) + amount; };
    return compare(a, {}, out, amount, field);
}

Report booleanOp(const Region& first, const Region& second, Operation op, const Region& result) {
    Mesh a, b, out;
    if (!a.build(first) || !b.build(second) || !out.build(result))
        return unknown;
    const auto field = [&](Point p) {
        const double x = a.clearance(p), y = b.clearance(p);
        if (op == Operation::unite)
            return std::max(x, y);
        if (op == Operation::intersect)
            return std::min(x, y);
        return std::min(x, -y);
    };
    return compare(a, b, out, 0, field);
}

Report dogbone(const Region& original, Point before, Point tip, Point after, double radius,
               const Region& result) {
    Mesh a, out;
    if (!a.build(original) || !out.build(result) || !valid(before) || !valid(tip) ||
        !valid(after) || !(radius > band) || radius > maxCoordinate || a.edges.empty())
        return unknown;
    const Point u = before - tip, v = after - tip;
    if (length(u) == 0 || length(v) == 0)
        return unknown;
    const Point unit = u * (1 / length(u)), other = v * (1 / length(v));
    const Point sum = unit + other;
    const double sine = length(unit - other) / 2;
    if (sine == 0 || length(sum) == 0)
        return unknown;
    const Point bisector = sum * (1 / length(sum));
    const double distance = radius / sine;
    if (distance - radius > maxRoll * rollStep ||
        distance * dot(bisector, unit) > std::min(length(u), length(v)))
        return unknown;
    const Point entry = tip + bisector * distance;
    if (std::abs(a.clearance(entry) - radius) > band || std::abs(a.clearance(tip)) > band)
        return unknown;

    // A disc fitting at the destination is insufficient. Roll it from a
    // reachable point, keeping the complete disc inside at every sample.
    const int n = std::max(1, static_cast<int>(std::ceil((distance - radius) / rollStep)));
    const Point target = tip + bisector * radius;
    for (int i = 0; i <= n; ++i) {
        const Point centre = entry + (target - entry) * (double(i) / n);
        if (out.clearance(centre) < radius - band)
            return {Verdict::mismatch, "cutter blocked on approach", centre};
    }
    // The swept region is convex and covers the tip and both tangency
    // points, hence also the triangle between them. Check for gouges or
    // missing material outside that triangle as well.
    const auto field = [&](Point p) {
        const double t = std::clamp(dot(p - tip, bisector), radius, distance);
        return std::max(a.clearance(p), radius - length(p - (tip + bisector * t)));
    };
    return compare(a, {}, out, 0, field);
}
} // namespace oracle
