// SPDX-License-Identifier: EUPL-1.2
// Expected shapes are worked out by hand from the definition in
// tasks/M4-19-offset-sides-and-corners.md. No geometry library.
#include "corners.h"

#include <cmath>
#include <cstdio>
#include <numbers>
#include <string_view>
#include <vector>

namespace {
using namespace oracle;
using enum Verdict;
using enum Corners;
using enum Side;
using enum Cover;
constexpr double pi = std::numbers::pi;
int failures = 0;
int cases = 0;

void check(const char* label, Report report, Verdict wanted, std::string_view reason = {}) {
    ++cases;
    if (report.verdict != wanted || (!reason.empty() && reason != report.reason)) {
        ++failures;
        std::fprintf(stderr, "%s: %s at (%.9g, %.9g)\n", label, report.reason, report.witness.x,
                     report.witness.y);
    }
}
void point(const char* label, Cover got, Cover wanted) {
    ++cases;
    if (got != wanted) {
        ++failures;
        std::fprintf(stderr, "%s: got %d\n", label, static_cast<int>(got));
    }
}
Segment line(double x, double y) {
    return {Segment::Kind::line, {x, y}};
}
Segment arc(double x, double y, double b) {
    return {Segment::Kind::arc, {x, y}, b};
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
// The box with its corners cut c deep along both sides.
Contour cut(double x, double y, double w, double h, double c) {
    return poly({{x + c, y},
                 {x + w - c, y},
                 {x + w, y + c},
                 {x + w, y + h - c},
                 {x + w - c, y + h},
                 {x + c, y + h},
                 {x, y + h - c},
                 {x, y + c}});
}
Contour rounded(double x, double y, double w, double h, double r) {
    const double q = std::tan(pi / 8);
    return {{x + r, y},
            {line(x + w - r, y), arc(x + w, y + r, q), line(x + w, y + h - r),
             arc(x + w - r, y + h, q), line(x + r, y + h), arc(x, y + h - r, q), line(x, y + r),
             arc(x + r, y, q)}};
}

void squares() {
    const Region a{rect(0, 0, 10, 10)};
    check("sharp square", offsetCorners(a, 1, outwards, sharp, {rect(-1, -1, 12, 12)}), pass);
    check("bevelled square", offsetCorners(a, 1, outwards, bevel, {cut(-1, -1, 12, 12, 1)}), pass);
    check("round square", offsetCorners(a, 1, outwards, round, {rounded(-1, -1, 12, 12, 1)}), pass);
    for (Corners c : {round, sharp, bevel}) {
        check("square inwards", offsetCorners(a, 1, inwards, c, {rect(1, 1, 8, 8)}), pass);
        check("square gone", offsetCorners(a, 5.5, inwards, c, {}), pass);
        check("nothing for something", offsetCorners(a, 1, outwards, c, {}), mismatch,
              "missing material");
        check("something for nothing", offsetCorners(a, 5.5, inwards, c, {rect(4.9, 4.9, .2, .2)}),
              mismatch, "extra material");
    }
    // Clockwise is the same region.
    const Region back{poly({{0, 0}, {0, 10}, {10, 10}, {10, 0}})};
    check("clockwise", offsetCorners(back, 1, outwards, sharp, {rect(-1, -1, 12, 12)}), pass);
    check("round for sharp", offsetCorners(a, 1, outwards, sharp, {rounded(-1, -1, 12, 12, 1)}),
          mismatch, "missing material");
    check("bevel for sharp", offsetCorners(a, 1, outwards, sharp, {cut(-1, -1, 12, 12, 1)}),
          mismatch, "missing material");
    check("round for bevel", offsetCorners(a, 1, outwards, bevel, {rounded(-1, -1, 12, 12, 1)}),
          mismatch, "extra material");
    check("sharp for bevel", offsetCorners(a, 1, outwards, bevel, {rect(-1, -1, 12, 12)}), mismatch,
          "extra material");
    for (double off : {-0.001, 0.001})
        check("bevel at a wrong depth",
              offsetCorners(a, 1, outwards, bevel, {cut(-1, -1, 12, 12, 1 + off)}), mismatch);
    // One corner of the four.
    check("one corner bevelled",
          offsetCorners(a, 1, outwards, sharp,
                        {poly({{-1, -1}, {11, -1}, {11, 11}, {-0.999, 11}, {-1, 10.999}})}),
          mismatch, "missing material");
    check("one side off by 0.0001",
          offsetCorners(a, 1, outwards, sharp, {rect(-1, -1, 12.0001, 12)}), mismatch);
    check("speck",
          offsetCorners(a, 1, outwards, sharp, {rect(-1, -1, 12, 12), rect(11.3, 4, 0.001, 0.001)}),
          mismatch, "extra material");
}

// Interior angle alpha at the origin, opening to the right, sides of the given length.
Region wedge(double alpha, double side) {
    const double x = side * std::cos(alpha / 2), y = side * std::sin(alpha / 2);
    return {poly({{0, 0}, {x, -y}, {x, y}})};
}
// Offset outwards by d with sharp corners. The two corners at the right
// have (pi - alpha) / 2, far from the limit. from is where the tip ends.
Region grownWedge(double alpha, double side, double d, double from) {
    const double x = side * std::cos(alpha / 2) + d;
    const double tip = -d / std::sin(alpha / 2), slope = std::tan(alpha / 2);
    if (from <= tip)
        return {poly({{tip, 0}, {x, -(x - tip) * slope}, {x, (x - tip) * slope}})};
    return {poly({{from, -(from - tip) * slope},
                  {x, -(x - tip) * slope},
                  {x, (x - tip) * slope},
                  {from, (from - tip) * slope}})};
}

void tips() {
    // sin(alpha / 2) = 1 / 10 at 11.478 degrees.
    const double limit = 2 * std::asin(0.1);
    const double above = limit + 0.002, below = limit - 0.002;
    const double full = -1 / std::sin(above / 2);
    check("tip above the limit",
          offsetCorners(wedge(above, 20), 1, outwards, sharp, grownWedge(above, 20, 1, full)),
          pass);
    check("tip cut off too early",
          offsetCorners(wedge(above, 20), 1, outwards, sharp, grownWedge(above, 20, 1, -9.9)),
          mismatch, "missing material");
    check("tip cut off below the limit",
          offsetCorners(wedge(below, 20), 1, outwards, sharp, grownWedge(below, 20, 1, -10)), pass);
    check("tip not cut off",
          offsetCorners(wedge(below, 20), 1, outwards, sharp, grownWedge(below, 20, 1, -99)),
          mismatch, "extra material");
    const double thin = 5 * pi / 180;
    check("thin tip",
          offsetCorners(wedge(thin, 40), 1, outwards, sharp, grownWedge(thin, 40, 1, -10)), pass);
    check("thin tip at 9.99",
          offsetCorners(wedge(thin, 40), 1, outwards, sharp, grownWedge(thin, 40, 1, -9.99)),
          mismatch, "missing material");
    check("thin tip at 10.01",
          offsetCorners(wedge(thin, 40), 1, outwards, sharp, grownWedge(thin, 40, 1, -10.01)),
          mismatch, "extra material");
}

void insideCorners() {
    const Region el{poly({{0, 0}, {10, 0}, {10, 4}, {4, 4}, {4, 10}, {0, 10}})};
    const Region in{poly({{1, 1}, {9, 1}, {9, 3}, {3, 3}, {3, 9}, {1, 9}})};
    const Region bevelled{poly({{1, 1}, {9, 1}, {9, 3}, {4, 3}, {3, 4}, {3, 9}, {1, 9}})};
    const Region rounder{{{1, 1},
                          {line(9, 1), line(9, 3), line(4, 3), arc(3, 4, -std::tan(pi / 8)),
                           line(3, 9), line(1, 9), line(1, 1)}}};
    check("L inwards sharp", offsetCorners(el, 1, inwards, sharp, in), pass);
    check("L inwards bevel", offsetCorners(el, 1, inwards, bevel, bevelled), pass);
    check("L inwards round", offsetCorners(el, 1, inwards, round, rounder), pass);
    check("L missing piece", offsetCorners(el, 1, inwards, bevel, in), mismatch,
          "missing material");
    check("L round for sharp", offsetCorners(el, 1, inwards, sharp, rounder), mismatch,
          "extra material");
    check("L round for bevel", offsetCorners(el, 1, inwards, bevel, rounder), mismatch);
    // Outwards the inner corner of the L is one where the edges cross.
    check("L outwards sharp",
          offsetCorners(el, 1, outwards, sharp,
                        {poly({{-1, -1}, {11, -1}, {11, 5}, {5, 5}, {5, 11}, {-1, 11}})}),
          pass);
    check("L with a piece at the wrong corner",
          offsetCorners(el, 1, outwards, sharp,
                        {poly({{-1, -1}, {11, -1}, {11, 5}, {6, 5}, {5, 6}, {5, 11}, {-1, 11}})}),
          mismatch, "extra material");

    const Region frame{rect(0, 0, 20, 20), rect(6, 6, 8, 8)};
    for (Corners c : {round, sharp, bevel}) {
        const Region outer{c == sharp   ? rect(-1, -1, 22, 22)
                           : c == bevel ? cut(-1, -1, 22, 22, 1)
                                        : rounded(-1, -1, 22, 22, 1)};
        const Region hole{c == sharp   ? rect(5, 5, 10, 10)
                          : c == bevel ? cut(5, 5, 10, 10, 1)
                                       : rounded(5, 5, 10, 10, 1)};
        check("frame outwards", offsetCorners(frame, 1, outwards, c, {outer[0], rect(7, 7, 6, 6)}),
              pass);
        check("frame inwards", offsetCorners(frame, 1, inwards, c, {rect(1, 1, 18, 18), hole[0]}),
              pass);
        check("hole grown like an outline",
              offsetCorners(frame, 1, outwards, c, {outer[0], hole[0]}), mismatch,
              "missing material");
        check("hole filled", offsetCorners(frame, 1, outwards, c, outer), mismatch,
              "extra material");
        check("hole closed",
              offsetCorners(frame, 4.5, outwards, c,
                            {c == sharp   ? rect(-4.5, -4.5, 29, 29)
                             : c == bevel ? cut(-4.5, -4.5, 29, 29, 4.5)
                                          : rounded(-4.5, -4.5, 29, 29, 4.5)}),
              pass);
    }
}

void curves() {
    // Half a disc of radius 5 on a line, moved out by 1. The arc ends upright in (5, 0) and
    // goes straight on from (6, 0). The line goes on from (5, -1).
    const Region dee{{{5, 0}, {arc(-5, 0, 1), line(5, 0)}}};
    const Region sharpDee{{{6, 0}, {arc(-6, 0, 1), line(-6, -1), line(6, -1), line(6, 0)}}};
    const Region bevelDee{{{6, 0}, {arc(-6, 0, 1), line(-5, -1), line(5, -1), line(6, 0)}}};
    check("D sharp", offsetCorners(dee, 1, outwards, sharp, sharpDee), pass);
    check("D bevel", offsetCorners(dee, 1, outwards, bevel, bevelDee), pass);
    check("D bevel for sharp", offsetCorners(dee, 1, outwards, sharp, bevelDee), mismatch);
    // The arc goes on along its circle down to y = -1 instead of straight.
    const double w = std::sqrt(35.), below = std::asin(1. / 6);
    check("arc goes on as an arc",
          offsetCorners(dee, 1, outwards, sharp,
                        {{{w, -1}, {arc(-w, -1, std::tan((pi + 2 * below) / 4)), line(w, -1)}}}),
          mismatch, "missing material");
    // Inwards both cross: a disc of radius 4 above y = 1.
    const double v = std::sqrt(15.);
    const Region dent{{{v, 1}, {arc(-v, 1, std::tan((pi - 2 * std::asin(0.25)) / 4)), line(v, 1)}}};
    for (Corners c : {round, sharp, bevel})
        check("D inwards", offsetCorners(dee, 1, inwards, c, dent), pass);

    // The same half disc as cubics cannot be told by hand, but a cubic that is a line can.
    const Region soft{{{0, 0},
                       {{Segment::Kind::cubic, {10, 0}, 0, {3, 0}, {7, 0}},
                        line(10, 10),
                        line(0, 10),
                        line(0, 0)}}};
    check("straight cubic", offsetCorners(soft, 1, outwards, sharp, {rect(-1, -1, 12, 12)}), pass);
    check("straight cubic, bevel for sharp",
          offsetCorners(soft, 1, outwards, sharp, {cut(-1, -1, 12, 12, 1)}), mismatch);
    check("straight cubic, tip 0.01 off",
          offsetCorners(soft, 1, outwards, sharp,
                        {poly({{-1, -1}, {10.99, -1}, {11, -0.99}, {11, 11}, {-1, 11}})}),
          mismatch);

    // A shallow notch drawn as one cubic. Its bends have radii far below the distance, and
    // what the lines that follow it sweep beyond that depends on where they end.
    const Region shallow{{{0, 0},
                          {{Segment::Kind::cubic, {2, 0}, 0, {0, 0.5}, {2, 0.5}},
                           line(12, 0),
                           line(12, 20),
                           line(-10, 20),
                           line(-10, 0),
                           line(0, 0)}}};
    const auto deep = [&](double x, double y) {
        return covers(shallow, 3, outwards, bevel, {x, y});
    };
    // Outside the triangles of both corners. Cut into 20 to 80 lines, the notch covers it about
    // every second time.
    point("far past a bend", deep(0.7, -2.4), open);
    point("there, but in a triangle", deep(0.86, -2.13), yes);
    point("near the notch", deep(1, -0.5), yes);
    point("farther than the distance", deep(1, -2.7), no);
    // A quarter bend outwards that cubics follow: 0.004 too far is seen.
    const double k = 4 * (std::sqrt(2.) - 1) / 3;
    const Region quarter{{{0, 0},
                          {line(10, 0),
                           {Segment::Kind::cubic, {0, 10}, 0, {10, 10 * k}, {10 * k, 10}},
                           line(0, 0)}}};
    const auto grown = [](double r) {
        return Region{
            {{-1, -1},
             {line(r, -1), line(r, 0), arc(0, r, std::tan(pi / 8)), line(-1, r), line(-1, -1)}}};
    };
    check("cubic quarter", offsetCorners(quarter, 1, outwards, sharp, grown(11.0013)), pass);
    check("cubic quarter too far", offsetCorners(quarter, 1, outwards, sharp, grown(11.004)),
          mismatch);

    // A notch of radius 1, and a distance of 3. The arc sweeps no farther than its centre (5, 0),
    // so with bevels little is added in front of it. The corners in (4, 0) and (6, 0) turn by 90
    // degrees: from the line, normal (0, -1), to the arc that starts upwards with
    // normal (1, 0) towards the centre. Triangle (4, 0), (4, -3), (7, 0).
    const Region notch{
        {{0, 0}, {line(4, 0), arc(6, 0, -1), line(10, 0), line(10, 10), line(0, 10), line(0, 0)}}};
    const auto at = [&](Corners c, double x, double y) {
        return covers(notch, 3, outwards, c, {x, y});
    };
    point("in front of the notch, bevel", at(bevel, 5, -1.5), yes);
    // Both triangles end on the line x - y = 7 and its mirror image, at (5, -2).
    point("beyond both bevels", at(bevel, 5, -2.1), no);
    point("beyond both bevels, sharp", at(sharp, 5, -2.9), yes);
    point("below the sharp tips", at(sharp, 5, -3.1), no);
    point("round reaches sqrt(8)", at(round, 5, -2.8), yes);
    point("round ends", at(round, 5, -2.86), no);
    point("in the notch", at(bevel, 5, 0.5), yes);
}

void spikes() {
    // Two arcs that end in (0, 0) in the same direction, from the right: a cusp that points left
    // and turns by 180 degrees. Circles of radius 10 around (0, 10) and (0, -10),
    // closed at the right by a line in x = 6.
    const double y = 2, b = std::tan(std::asin(0.6) / 4);
    const Region slit{{{0, 0}, {arc(6, -y, -b), line(6, y), arc(0, 0, -b)}}};
    // b is negative for a clockwise arc: from (0, 0) to the right, then down, centre (0, -10).
    const auto at = [&](Corners c, double px, double py) {
        return covers(slit, 1, outwards, c, {px, py});
    };
    point("cusp sharp, before 10 d", at(sharp, -9.9, 0.9), yes);
    point("cusp sharp, after 10 d", at(sharp, -10.1, 0), no);
    point("cusp sharp, beside", at(sharp, -5, 1.1), no);
    point("cusp bevel", at(bevel, -0.1, 0), no);
    point("cusp round", at(round, -0.9, 0), yes);
    // The same outline as a slit in a plate: nothing opens outwards, but inwards.
    const Region plate{rect(-20, -10, 40, 20), slit[0]};
    point("slit sharp inwards", covers(plate, 1, inwards, sharp, {-9.9, 0.9}), no);
    point("slit sharp inwards, end", covers(plate, 1, inwards, sharp, {-10.1, 0}), yes);
    point("slit outwards", covers(plate, 0.1, outwards, sharp, {-0.5, 0}), yes);
}

void several() {
    // Closer than twice the distance: two sharp boxes become one.
    const Region two{rect(0, 0, 4, 4), rect(5, 0, 4, 4)};
    check("merged", offsetCorners(two, 1, outwards, sharp, {rect(-1, -1, 11, 6)}), pass);
    check("merged, one lost", offsetCorners(two, 1, outwards, sharp, {rect(-1, -1, 6, 6)}),
          mismatch, "missing material");
    check("seam left open",
          offsetCorners(two, 1, outwards, sharp,
                        {rect(-1, -1, 5.4999, 6), rect(4.5001, -1, 5.4999, 6)}),
          mismatch, "missing material");
    // Bevels of 1 between boxes 1 apart meet half way: at x = 4.5 both reach 0.5 less.
    check("merged bevels",
          offsetCorners(two, 1, outwards, bevel,
                        {poly({{0, -1},
                               {4, -1},
                               {4.5, -0.5},
                               {5, -1},
                               {9, -1},
                               {10, 0},
                               {10, 4},
                               {9, 5},
                               {5, 5},
                               {4.5, 4.5},
                               {4, 5},
                               {0, 5},
                               {-1, 4},
                               {-1, 0}})}),
          pass);
    // Touching corners. The sharp boxes cover whatever either reading adds.
    const Region chess{rect(0, 0, 4, 4), rect(4, 4, 4, 4)};
    const Region grown{poly({{-1, -1}, {5, -1}, {5, 3}, {9, 3}, {9, 9}, {3, 9}, {3, 5}, {-1, 5}})};
    check("chessboard", offsetCorners(chess, 1, outwards, sharp, grown), pass);
    check("chessboard inwards",
          offsetCorners(chess, 1, inwards, sharp, {rect(1, 1, 2, 2), rect(5, 5, 2, 2)}), pass);
    check("open contour", offsetCorners({{{0, 0}, {line(1, 1)}}}, 1, outwards, sharp, {}),
          inconclusive);
    check("no distance", offsetCorners(two, 0, outwards, sharp, two), inconclusive);
}
} // namespace

int main() {
    squares();
    tips();
    insideCorners();
    curves();
    spikes();
    several();
    std::printf("%d cases, %d failures\n", cases, failures);
    return failures == 0 ? 0 : 1;
}
