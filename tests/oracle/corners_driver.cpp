// SPDX-License-Identifier: EUPL-1.2
// Judges hobel::geom::offset with sharp and bevelled corners by the oracle in corners.h.
// Usage: tst_offset_oracle [random shapes] [seed] [only labels that contain this]
#include "corners.h"
#include "geom/offset.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>
#include <string>
#include <vector>

namespace {
using namespace oracle;
using K = Segment::Kind;
constexpr double pi = std::numbers::pi;
int cases = 0, failures = 0, unmeasured = 0;
std::string only;

// To and from the project's types. Coordinates are passed on as they are.
hobel::geom::Region toKernel(const Region& region) {
    hobel::geom::Region out;
    for (const auto& c : region) {
        hobel::geom::ContourBuilder b({c.start.x, c.start.y});
        for (const auto& s : c.segments) {
            if (s.kind == K::line)
                b.lineTo({s.end.x, s.end.y});
            else if (s.kind == K::arc)
                b.arcTo({s.end.x, s.end.y}, s.bulge);
            else
                b.cubicTo({s.first.x, s.first.y}, {s.second.x, s.second.y}, {s.end.x, s.end.y});
        }
        if (auto made = b.close())
            out.contours.push_back(*made);
    }
    return out;
}
Region fromKernel(const std::vector<hobel::geom::Contour>& contours) {
    using Kind = hobel::geom::Segment::Kind;
    Region out;
    for (const auto& c : contours) {
        Contour made{{c.start().x, c.start().y}, {}};
        for (const auto& s : c.segments()) {
            Segment t{K::line, {s.end().x, s.end().y}};
            if (s.kind() == Kind::Arc) {
                t.kind = K::arc;
                t.bulge = s.bulge();
            } else if (s.kind() == Kind::Cubic) {
                t.kind = K::cubic;
                t.first = {s.control1().x, s.control1().y};
                t.second = {s.control2().x, s.control2().y};
            }
            made.segments.push_back(t);
        }
        out.push_back(made);
    }
    return out;
}

void print(const Region& region) {
    for (const auto& c : region) {
        std::printf("    M %.17g %.17g", c.start.x, c.start.y);
        for (const auto& s : c.segments) {
            if (s.kind == K::arc)
                std::printf(" A(%.17g)", s.bulge);
            else if (s.kind == K::cubic)
                std::printf(" C(%.17g %.17g, %.17g %.17g)", s.first.x, s.first.y, s.second.x,
                            s.second.y);
            else
                std::printf(" L");
            std::printf(" %.17g %.17g", s.end.x, s.end.y);
        }
        std::printf("\n");
    }
}

struct Task {
    std::string label;
    Region source;
    double distance;
    Side side;
    Corners corners;
    // What the kernel is given instead, if the source had to be told without overlaps.
    Region given{};
    int nodes = -1, contours = -1;
};
const char* name(Corners c) {
    return c == Corners::sharp ? "sharp" : c == Corners::bevel ? "bevel" : "round";
}
void fail(const Task& task, const char* what, Point at, const Region* got) {
    if (++failures > 40)
        return;
    std::printf("%s, %s %.17g %s: %s at (%.9g, %.9g)\n  source\n", task.label.c_str(),
                task.side == Side::outwards ? "outwards" : "inwards", task.distance,
                name(task.corners), what, at.x, at.y);
    print(task.given.empty() ? task.source : task.given);
    if (got) {
        std::printf("  result\n");
        print(*got);
    }
}

double crossed(Point a, Point b) {
    return a.x * b.y - a.y * b.x;
}
// Length and area of a contour, arcs included, cubics by their control points.
void measure(const Contour& c, double& around, double& area) {
    around = area = 0;
    Point p = c.start;
    for (const auto& s : c.segments) {
        const double chord = std::hypot(s.end.x - p.x, s.end.y - p.y);
        area += crossed({p.x - c.start.x, p.y - c.start.y},
                        {s.end.x - c.start.x, s.end.y - c.start.y}) /
                2;
        if (s.kind == K::arc) {
            const double sweep = 4 * std::atan(s.bulge);
            const double r = chord * (1 + s.bulge * s.bulge) / (4 * std::abs(s.bulge));
            around += r * std::abs(sweep);
            area += r * r * (sweep - std::sin(sweep)) / 2;
        } else {
            around += chord;
        }
        p = s.end;
    }
}

bool has(const Region& region, K kind) {
    return std::any_of(region.begin(), region.end(), [kind](const Contour& c) {
        return std::any_of(c.segments.begin(), c.segments.end(),
                           [kind](const Segment& s) { return s.kind == kind; });
    });
}

// The smallest turn between two lines of a millimetre's hundredth or more, in radians.
double leastTurn(const Contour& c, Point& at) {
    double least = pi;
    const std::size_t n = c.segments.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Segment &one = c.segments[i], &two = c.segments[(i + 1) % n];
        const Point from = i == 0 ? c.start : c.segments[i - 1].end;
        const Point a{one.end.x - from.x, one.end.y - from.y};
        const Point b{two.end.x - one.end.x, two.end.y - one.end.y};
        if (one.kind != K::line || two.kind != K::line || std::hypot(a.x, a.y) < 0.01 ||
            std::hypot(b.x, b.y) < 0.01)
            continue;
        const double turn = std::abs(std::atan2(crossed(a, b), a.x * b.x + a.y * b.y));
        if (turn < least) {
            least = turn;
            at = one.end;
        }
    }
    return least;
}

// A thin spike or slit: a short line between two long ones that turn back on it. A tip just
// below the limit is as narrow by right, but it ends at 10 distances from a node.
bool hair(const Contour& c, const Region& source, double distance, Point& at) {
    const auto cutOff = [&](Point middle) {
        for (const auto& contour : source)
            for (const auto& s : contour.segments)
                if (std::abs(std::hypot(middle.x - s.end.x, middle.y - s.end.y) - 10 * distance) <
                    1e-3 * distance)
                    return true;
        return false;
    };
    std::vector<Point> p{c.start};
    for (const auto& s : c.segments)
        p.push_back(s.end);
    const std::size_t n = c.segments.size();
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t k = (i + 1) % n, l = (i + 2) % n;
        if (c.segments[i].kind != K::line || c.segments[k].kind != K::line ||
            c.segments[l].kind != K::line)
            continue;
        const auto along = [&](std::size_t j) {
            return Point{p[j + 1].x - p[j].x, p[j + 1].y - p[j].y};
        };
        const Point a = along(i), b = along(k), e = along(l);
        const auto turn = [](Point u, Point v) {
            return std::atan2(crossed(u, v), u.x * v.x + u.y * v.y);
        };
        const double width = std::hypot(b.x, b.y);
        if (width < 0.05 * distance && std::hypot(a.x, a.y) > 5 * width &&
            std::hypot(e.x, e.y) > 5 * width && std::abs(turn(a, b) + turn(b, e)) > 0.9 * pi) {
            at = p[k];
            if (!cutOff({at.x + b.x / 2, at.y + b.y / 2}))
                return true;
        }
    }
    return false;
}

Region run(const Task& task) {
    if (!only.empty() && task.label.find(only) == std::string::npos)
        return {};
    ++cases;
    using hobel::geom::OffsetCorners;
    const auto kind = task.corners == Corners::sharp   ? OffsetCorners::Sharp
                      : task.corners == Corners::bevel ? OffsetCorners::Bevel
                                                       : OffsetCorners::Round;
    const auto made =
        hobel::geom::offset(toKernel(task.given.empty() ? task.source : task.given),
                            task.side == Side::outwards ? task.distance : -task.distance, kind);
    if (!made) {
        fail(task, "nothing returned", {}, nullptr);
        return {};
    }
    const Region got = fromKernel(*made);
    const Report report = offsetCorners(task.source, task.distance, task.side, task.corners, got);
    if (report.verdict == Verdict::mismatch)
        fail(task, report.reason, report.witness, &got);
    if (report.verdict == Verdict::inconclusive) {
        ++unmeasured;
        std::printf("%s: not measured\n", task.label.c_str());
    }
    int nodes = 0;
    double total = 0;
    for (const auto& c : got) {
        nodes += static_cast<int>(c.segments.size());
        double around = 0, area = 0;
        measure(c, around, area);
        total += area;
        // Thinner than the kernel tells points apart. No shape here asks for one.
        if (std::abs(area) < 1e-5 * around)
            fail(task, "sliver", c.start, &got);
        // Lines and arcs are judged exactly, and there a short edge has the right to sweep one.
        if (Point tip; has(task.source, K::cubic) && hair(c, task.source, task.distance, tip))
            fail(task, "hair", tip, &got);
        Point p = c.start;
        for (const auto& s : c.segments) {
            if (std::hypot(s.end.x - p.x, s.end.y - p.y) < 1e-6)
                fail(task, "segment without a length", p, &got);
            p = s.end;
        }
    }
    // Where a moved edge goes straight on no node is left, unless the source had it.
    if (task.corners == Corners::sharp && !has(task.source, K::arc) &&
        !has(task.source, K::cubic)) {
        Point at{};
        double before = pi;
        for (const auto& c : task.source)
            before = std::min(before, leastTurn(c, at));
        for (const auto& c : got)
            if (before > 1e-2 && leastTurn(c, at) < 1e-5)
                fail(task, "node on a straight run", at, &got);
    }
    if (!got.empty() && total <= 0)
        fail(task, "holes outweigh the outlines", {}, &got);
    if (task.nodes >= 0 && nodes != task.nodes)
        fail(task,
             ("nodes: " + std::to_string(nodes) + " instead of " + std::to_string(task.nodes))
                 .c_str(),
             {}, &got);
    if (task.contours >= 0 && static_cast<int>(got.size()) != task.contours)
        fail(task, "number of contours", {}, &got);
    return got;
}

Segment line(double x, double y) {
    return {K::line, {x, y}};
}
Segment arc(double x, double y, double b) {
    return {K::arc, {x, y}, b};
}
Segment cubic(Point u, Point v, Point end) {
    return {K::cubic, end, 0, u, v};
}
Contour poly(const std::vector<Point>& points) {
    Contour c{points.front(), {}};
    for (std::size_t i = 1; i < points.size(); ++i)
        c.segments.push_back(line(points[i].x, points[i].y));
    c.segments.push_back(line(points.front().x, points.front().y));
    return c;
}
Contour rect(double x, double y, double w, double h) {
    return poly({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}});
}
Region placed(Region region, double angle, Point by) {
    const auto put = [&](Point& p) {
        p = {std::cos(angle) * p.x - std::sin(angle) * p.y + by.x,
             std::sin(angle) * p.x + std::cos(angle) * p.y + by.y};
    };
    for (auto& c : region) {
        put(c.start);
        for (auto& s : c.segments) {
            put(s.end);
            put(s.first);
            put(s.second);
        }
    }
    return region;
}

// Every distance, both ways and both kinds of corner, as drawn and turned.
void every(const std::string& label, const Region& source, const std::vector<double>& distances) {
    const Region askew = placed(source, 0.7, {113.7, -41.3});
    const bool cubics = has(source, K::cubic);
    for (double d : distances)
        for (Side side : {Side::outwards, Side::inwards})
            for (Corners c : {Corners::sharp, Corners::bevel, Corners::round}) {
                run({label, source, d, side, c});
                if (c != Corners::round && !cubics)
                    run({label + " askew", askew, d, side, c});
            }
}

void counted() {
    const auto out = Side::outwards, in = Side::inwards;
    const auto sharp = Corners::sharp, bevel = Corners::bevel;
    const Region square{rect(0, 0, 10, 10)};
    const Region triangle{poly({{0, 0}, {10, 0}, {3, 8}})};
    const Region el{poly({{0, 0}, {10, 0}, {10, 4}, {4, 4}, {4, 10}, {0, 10}})};
    const Region frame{rect(0, 0, 20, 20), rect(6, 6, 8, 8)};
    for (double angle : {0., 0.3, 1.1, 2.5}) {
        for (double d : {0.01, 1., 4., 30.}) {
            const auto at = [&](const Region& r) { return placed(r, angle, {50, 20}); };
            run({"square, nodes", at(square), d, out, sharp, {}, 4, 1});
            run({"square, nodes", at(square), d, out, bevel, {}, 8, 1});
            run({"triangle, nodes", at(triangle), d, out, sharp, {}, 3, 1});
            run({"triangle, nodes", at(triangle), d, out, bevel, {}, 6, 1});
            // There and back.
            for (const auto& shape : {square, triangle}) {
                const Region grown = run({"there", at(shape), d, out, sharp});
                if (grown.empty())
                    continue;
                const Region back =
                    run({"and back", grown, d, in, sharp, {}, int(shape[0].segments.size()), 1});
                const Report same = booleanOp(at(shape), {}, Operation::unite, back);
                if (same.verdict != Verdict::pass)
                    fail({"back is not the same", at(shape), d, in, sharp}, same.reason,
                         same.witness, &back);
            }
        }
        for (double d : {0.01, 1., 1.9}) {
            const auto at = [&](const Region& r) { return placed(r, angle, {50, 20}); };
            run({"square, nodes", at(square), d, in, sharp, {}, 4, 1});
            run({"square, nodes", at(square), d, in, bevel, {}, 4, 1});
            run({"L, nodes", at(el), d, out, sharp, {}, 6, 1});
            run({"L, nodes", at(el), d, out, bevel, {}, 11, 1});
            run({"L, nodes", at(el), d, in, sharp, {}, 6, 1});
            run({"L, nodes", at(el), d, in, bevel, {}, 7, 1});
            run({"frame, nodes", at(frame), d, out, sharp, {}, 8, 2});
            run({"frame, nodes", at(frame), d, out, bevel, {}, 12, 2});
            run({"frame, nodes", at(frame), d, in, sharp, {}, 8, 2});
            run({"frame, nodes", at(frame), d, in, bevel, {}, 12, 2});
        }
    }
    // Half a disc: the arc and the line, and at each end what goes straight on from the
    // arc and then the line, so arc, upright, line, upright.
    const Region dee{{{5, 0}, {arc(-5, 0, 1), line(5, 0)}}};
    run({"D, nodes", dee, 1, out, sharp, {}, 4, 1});
    run({"D, nodes", dee, 1, out, bevel, {}, 4, 1});
    run({"D, nodes", dee, 1, in, sharp, {}, 2, 1});
    // The bottom is one line again once its two halves, moved, go on until they meet.
    const Region notched{poly({{0, 0}, {4.5, 0}, {5, 3}, {5.5, 0}, {10, 0}, {10, 10}, {0, 10}})};
    run({"side with a notch, nodes", notched, 1, out, sharp, {}, 4, 1});
    run({"boxes in line, nodes", {rect(0, 0, 4, 4), rect(5, 0, 4, 4)}, 1, out, sharp, {}, 4, 1});
    // Turned by less than the limit there are 4 nodes, the tip being cut off.
    for (double degrees : {11.4, 11.55}) {
        const double a = degrees * pi / 180;
        run({"thin triangle, nodes",
             {poly({{0, 0}, {30, 0}, {30 * std::cos(a), 30 * std::sin(a)}})},
             1,
             out,
             sharp,
             {},
             degrees < 11.478 ? 4 : 3,
             1});
    }
}

void fixed() {
    const std::vector<double> usual{0.05, 0.7, 2.3, 6.1, 25};
    every("square", {rect(0, 0, 10, 10)}, {0.05, 1, 4.999, 5, 5.001, 40});
    for (double degrees : {0.05, 1., 5., 11.4, 11.478, 11.4784, 11.479, 11.55, 20., 60.}) {
        const double a = degrees * pi / 180;
        const std::string label = "triangle of " + std::to_string(degrees);
        every(label, {poly({{0, 0}, {30, 0}, {30 * std::cos(a), 30 * std::sin(a)}})}, {0.05, 1, 7});
        // The same as a notch in a plate.
        every(label + ", notch",
              {poly({{0, 0},
                     {40, 0},
                     {40, 15},
                     {10, 20},
                     {10 + 30 * std::cos(a), 20 + 30 * std::sin(a)},
                     {40, 60},
                     {0, 60}})},
              {0.05, 1, 7});
    }
    every("L", {poly({{0, 0}, {10, 0}, {10, 4}, {4, 4}, {4, 10}, {0, 10}})}, usual);
    std::vector<Point> star;
    for (int i = 0; i < 10; ++i) {
        const double r = i % 2 ? 4 : 10, a = i * pi / 5;
        star.push_back({r * std::cos(a), r * std::sin(a)});
    }
    every("star", {poly(star)}, usual);
    every("frame", {rect(0, 0, 20, 20), rect(6, 6, 8, 8)}, {0.05, 1, 2.9, 3, 3.1, 3.99, 4, 4.1, 9});
    every("frame with a star", {rect(-20, -20, 40, 40), poly(star)}, usual);
    every("D", {{{5, 0}, {arc(-5, 0, 1), line(5, 0)}}}, usual);
    every("arc beside a line with a corner",
          {{{0, 0}, {line(10, 0), arc(10, 8, 0.4), line(0, 8), line(0, 0)}}}, usual);
    every("arc going in", {{{0, 0}, {line(10, 0), arc(10, 8, -0.4), line(0, 8), line(0, 0)}}},
          usual);
    every("cubic with corners",
          {{{0, 0}, {cubic({3, -4}, {8, 3}, {12, 0}), line(12, 9), line(0, 9), line(0, 0)}}},
          usual);
    every("cubic drop", {{{0, 0}, {cubic({12, -9}, {12, 9}, {0, 0})}}}, {0.05, 0.7, 2.3, 6.1});
    every("cubic with a tight bend",
          {{{0, 0}, {cubic({9, 7}, {1, 7}, {10, 0}), line(10, 14), line(0, 14), line(0, 0)}}},
          usual);
    // Bends of a radius far below the distance, between corners that bevels leave open.
    every("shallow cubic notch",
          {{{0, 0},
            {cubic({0, 0.5}, {2, 0.5}, {2, 0}), line(12, 0), line(12, 20), line(-10, 20),
             line(-10, 0), line(0, 0)}}},
          {0.3, 1, 2, 3});
    every("shallow cubic bump",
          {{{0, 0},
            {line(-10, 0), line(-10, -20), line(12, -20), line(12, 0), line(2, 0),
             cubic({2, 0.5}, {0, 0.5}, {0, 0})}}},
          {0.3, 1, 2, 3});
    every("lens", {{{-5, 0}, {arc(5, 0, 0.1), arc(-5, 0, 0.1)}}}, usual);
    every("moon", {{{5, 0}, {arc(-5, 0, 1), arc(5, 0, -0.6)}}}, usual);
    every("cusp",
          {{{0, 0},
            {arc(6, -2, -std::tan(std::asin(0.6) / 4)), line(6, 2),
             arc(0, 0, -std::tan(std::asin(0.6) / 4))}}},
          {0.05, 0.3, 1});
    every("smaller arcs than the distance",
          {{{0, 0},
            {line(4, 0), arc(6, 0, -1), line(10, 0), arc(10, 1, 1), line(10, 5), arc(8, 7, 0.4),
             line(0, 7), line(0, 0)}}},
          {0.05, 0.4, 0.5, 0.999, 1, 1.3, 3, 8});
    every("rounded box",
          {{{1, 0},
            {line(9, 0), arc(10, 1, std::tan(pi / 8)), line(10, 9), arc(9, 10, std::tan(pi / 8)),
             line(1, 10), arc(0, 9, std::tan(pi / 8)), line(0, 1), arc(1, 0, std::tan(pi / 8))}}},
          usual);
    every("neighbours", {rect(0, 0, 6, 6), rect(7, 1, 6, 6), poly({{3, 8}, {9, 9}, {4, 14}})},
          usual);
    every("chessboard", {rect(0, 0, 5, 5), rect(5, 5, 5, 5)}, usual);
    every("corner on a side", {rect(0, 0, 10, 5), poly({{5, 5}, {8, 9}, {2, 9}})}, usual);
    every("touching holes", {rect(0, 0, 20, 20), rect(4, 4, 5, 5), rect(9, 9, 5, 5)}, usual);
    every("thin triangles in one point",
          {poly({{0, 0}, {20, -2}, {20, 2}}), poly({{0, 0}, {2, 20}, {-2, 20}})}, {0.3, 1.5});
    every("steps",
          {poly({{0, 0},
                 {10, 0},
                 {10, 2},
                 {9, 2},
                 {9, 2.5},
                 {8.5, 2.5},
                 {8.5, 7},
                 {3, 7},
                 {3, 6.8},
                 {0, 6.8}})},
          {0.05, 0.2, 0.25, 0.5, 1, 3.4, 12});
    // Turns of nearly nothing: far below and just above what counts as a corner.
    for (double turn : {1e-9, 1e-7, 1e-6, 1e-5, 1e-4, 9e-4, 1.1e-3, 1e-2}) {
        const std::string label = "turn of " + std::to_string(turn);
        every(label + " out", {poly({{0, 0}, {5, -5 * turn}, {10, 0}, {10, 6}, {0, 6}})}, usual);
        every(label + " in", {poly({{0, 0}, {5, 5 * turn}, {10, 0}, {10, 6}, {0, 6}})}, usual);
        every(label + " arc",
              {{{0, 0},
                {line(5, 0), arc(10, 0.5 + 5 * turn, std::tan((std::atan(0.1) + turn) / 2)),
                 line(10, 6), line(0, 6), line(0, 0)}}},
              usual);
    }
    // Overlaps and a self-crossing, told to the oracle as their clean outline.
    for (double d : usual)
        for (Side side : {Side::outwards, Side::inwards})
            for (Corners c : {Corners::sharp, Corners::bevel}) {
                run({"bow tie",
                     {poly({{0, 0}, {5, 4}, {0, 8}}), poly({{10, 0}, {10, 8}, {5, 4}})},
                     d,
                     side,
                     c,
                     {poly({{0, 0}, {10, 8}, {10, 0}, {0, 8}})}});
                run({"overlap by parity",
                     {poly({{0, 0}, {6, 0}, {6, 3}, {3, 3}, {3, 6}, {0, 6}}),
                      poly({{9, 9}, {3, 9}, {3, 6}, {6, 6}, {6, 3}, {9, 3}})},
                     d,
                     side,
                     c,
                     {rect(0, 0, 6, 6), rect(3, 3, 6, 6)}});
            }
}

std::mt19937 rng;
double u(double a, double b) {
    return a + (b - a) * (double(rng()) / 4294967296.);
}

// Points along a contour, dense enough to see crossings.
std::vector<Point> trace(const Contour& c) {
    std::vector<Point> out;
    Point p = c.start;
    for (const auto& s : c.segments) {
        const int n = s.kind == K::line ? 1 : 48;
        const Point d{s.end.x - p.x, s.end.y - p.y};
        for (int i = 0; i < n; ++i) {
            // Closer together at the ends: edges that cross next to their common corner.
            const double even = double(i) / n, t = even * even * (3 - 2 * even), q = 1 - t;
            if (s.kind == K::cubic) {
                const double a = q * q * q, b = 3 * q * q * t, e = 3 * q * t * t, f = t * t * t;
                out.push_back({a * p.x + b * s.first.x + e * s.second.x + f * s.end.x,
                               a * p.y + b * s.first.y + e * s.second.y + f * s.end.y});
            } else if (s.kind == K::arc) {
                const double h = (1 - s.bulge * s.bulge) / (4 * s.bulge);
                const Point m{p.x + d.x / 2 - d.y * h, p.y + d.y / 2 + d.x * h};
                const double w = 4 * std::atan(s.bulge) * t;
                const Point r{p.x - m.x, p.y - m.y};
                out.push_back({m.x + r.x * std::cos(w) - r.y * std::sin(w),
                               m.y + r.x * std::sin(w) + r.y * std::cos(w)});
            } else {
                out.push_back(p);
            }
        }
        p = s.end;
    }
    return out;
}
bool clean(const Region& region) {
    std::vector<std::vector<Point>> traces;
    for (const auto& c : region)
        traces.push_back(trace(c));
    const auto side = [](Point a, Point b, Point p) {
        return crossed({b.x - a.x, b.y - a.y}, {p.x - a.x, p.y - a.y});
    };
    // Also not nearly: the ends of each step are stretched.
    const auto cut = [&](Point a, Point b, Point c, Point d) {
        const auto longer = [](Point& s, Point& e) {
            const Point by{(e.x - s.x) * 0.02, (e.y - s.y) * 0.02};
            s = {s.x - by.x, s.y - by.y};
            e = {e.x + by.x, e.y + by.y};
        };
        longer(a, b);
        longer(c, d);
        return side(a, b, c) * side(a, b, d) < 0 && side(c, d, a) * side(c, d, b) < 0;
    };
    for (std::size_t i = 0; i < traces.size(); ++i)
        for (std::size_t j = i; j < traces.size(); ++j)
            for (std::size_t k = 0; k < traces[i].size(); ++k)
                for (std::size_t l = i == j ? k + 2 : 0; l < traces[j].size(); ++l) {
                    const auto &s = traces[i], &t = traces[j];
                    if (i == j && k == 0 && l + 1 == t.size())
                        continue;
                    if (cut(s[k], s[(k + 1) % s.size()], t[l], t[(l + 1) % t.size()]))
                        return false;
                }
    return true;
}

// Corners at rising angles around a centre. kinds: 1 lines, 2 arcs too, 3 cubics too.
Contour blob(Point c, double least, double most, int corners, int kinds) {
    std::vector<Point> p;
    for (int i = 0; i < corners; ++i) {
        const double a = (i + u(0.1, 0.9)) * 2 * pi / corners, r = u(least, most);
        p.push_back({c.x + r * std::cos(a), c.y + r * std::sin(a)});
    }
    Contour out{p[0], {}};
    for (int i = 0; i < corners; ++i) {
        const Point a = p[std::size_t(i)], b = p[std::size_t((i + 1) % corners)];
        const int kind = int(u(0, kinds));
        const Point d{b.x - a.x, b.y - a.y};
        if (kind == 0) {
            out.segments.push_back(line(b.x, b.y));
        } else if (kind == 1) {
            const double bulge = u(-0.6, 0.6);
            out.segments.push_back(arc(b.x, b.y, std::abs(bulge) < 0.01 ? 0.01 : bulge));
        } else {
            const double g = u(-0.6, 0.6), h = u(-0.6, 0.6);
            out.segments.push_back(cubic({a.x + d.x * 0.3 - d.y * g, a.y + d.y * 0.3 + d.x * g},
                                         {b.x - d.x * 0.3 - d.y * h, b.y - d.y * 0.3 + d.x * h},
                                         b));
        }
    }
    return out;
}

// The polygon with nodes added on its sides: hardly off the side, on a nearly flat arc, or
// at the end of a needle or a slit.
Contour fine(const Contour& from) {
    Contour out{from.start, {}};
    Point a = from.start;
    const auto small = [](double least, double most) {
        return std::pow(10., u(least, most)) * (u(0, 1) < 0.5 ? -1 : 1);
    };
    for (const auto& s : from.segments) {
        const Point b = s.end, d{b.x - a.x, b.y - a.y};
        const auto at = [&](double along, double across) {
            return Point{a.x + d.x * along - d.y * across, a.y + d.y * along + d.x * across};
        };
        const double kind = u(0, 1);
        if (kind < 0.3) {
            const Point m = at(u(0.2, 0.8), small(-9, -2));
            out.segments.push_back(line(m.x, m.y));
            out.segments.push_back(line(b.x, b.y));
        } else if (kind < 0.5) {
            const Point m = at(u(0.2, 0.8), 0);
            out.segments.push_back(arc(m.x, m.y, small(-5, -1)));
            out.segments.push_back(line(b.x, b.y));
        } else if (kind < 0.75) {
            const double w = std::abs(small(-4, -1)) / 2, m = u(0.3, 0.7);
            const Point p = at(m - w, 0), q = at(m + u(-0.1, 0.1), u(-0.4, 0.4)), t = at(m + w, 0);
            out.segments.push_back(line(p.x, p.y));
            out.segments.push_back(line(q.x, q.y));
            out.segments.push_back(line(t.x, t.y));
            out.segments.push_back(line(b.x, b.y));
        } else {
            out.segments.push_back(line(b.x, b.y));
        }
        a = b;
    }
    return out;
}

// One random shape. Of the four sorts the last has fine steps between its nodes.
void random(unsigned seed, int sort) {
    // A stream of its own for each, so that one can be repeated alone.
    rng.seed(seed);
    const int kinds = sort == 3 ? 1 : 1 + sort;
    Region shape;
    do {
        shape = {blob({0, 0}, 5, 12, 3 + int(u(0, 7)), kinds)};
        if (u(0, 1) < 0.4)
            shape.push_back(blob({0, 0}, 0.8, 2.2, 3 + int(u(0, 3)), kinds));
        if (u(0, 1) < 0.3)
            shape.push_back(blob({u(14, 20), 0}, 1, 5, 3 + int(u(0, 4)), kinds));
        if (sort == 3)
            for (Contour& c : shape)
                c = fine(c);
    } while (!clean(shape));
    const double d = 0.03 * std::pow(400., u(0, 1));
    const std::string label = (sort == 3 ? "random fine " : "random ") + std::to_string(seed);
    for (Side side : {Side::outwards, Side::inwards})
        for (Corners c : {Corners::sharp, Corners::bevel})
            run({label, shape, d, side, c});
}

void randomly(int rounds, unsigned seed) {
    for (int round = 0; round < rounds; ++round)
        random(seed + static_cast<unsigned>(round), round % 4);
}

// Shapes with lines, arcs and cubics that came out wrong before, by some 0.001 mm: all but one
// beyond the centre of a bend, where the edge of a bevelled result is the curve of the centres.
void onceWrong() {
    for (const unsigned seed : {135U, 383U, 395U, 500U, 635U, 772U, 831U, 1431U, 1580U, 1599U})
        random(seed, 2);
}
} // namespace

int main(int argc, char** argv) {
    // Seen as it happens, also when a time limit ends the run.
    std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 60;
    const unsigned seed = argc > 2 ? unsigned(std::atoi(argv[2])) : 1;
    only = argc > 3 ? argv[3] : "";
    counted();
    fixed();
    onceWrong();
    randomly(rounds, seed);
    std::printf("%d cases, %d failures, %d not measured\n", cases, failures, unmeasured);
    return failures == 0 && unmeasured == 0 && cases > 0 ? 0 : 1;
}
