// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/contour.h"

#include <functional>
#include <optional>
#include <vector>

namespace hobel::geom {

struct Chops {
    int upright = 0; // lines from the lower edge to the upper one, side by side
    int level = 0;   // lines from the left edge to the right one
    double clearance = 0.0;
};

// One line across the waste, in the order from the lower or the left edge.
struct ChopLine {
    bool isUpright = false;
    // More than one if something is in the way, none if nothing of it is left.
    std::vector<std::vector<Vec2>> pieces;
    bool isInterrupted = false;
};

// Lines that cut into pieces what is left of `area` when the parts are out of it.
//
// The parts are the closed contours of `drawn` that lie in no other one. No line comes nearer to a
// part than the clearance, up to tol::kSamePoint.
//
// The lines start evenly spread, and each has the share of the area around its place to itself,
// the outer ones up to the edge. In its share it looks for the way that is short, near its place
// and not interrupted; an interruption is taken only instead of a much longer way. It then runs in
// the middle between what is on its two sides, or straight at its place where all that is further
// away than half a share. Small bulges of the middle are cut straight.
//
// `kept` is a rectangle of the area that is no waste: lines end at it, which is no interruption.
//
// The ways are looked for on a grid (tol::kChopNodes), so parts of about the size of its cells can
// make a line take a longer way than necessary. Where they leave no way at all, finer cells are
// tried, up to an eighth of the usual size. Never does a line come too near.
//
// `goesOn` gets how far it is, from 0 to 1. Once it returns false, the result is empty.
std::vector<ChopLine> chopLines(
    const std::vector<Contour>& drawn, const Bounds& area, const std::optional<Bounds>& kept,
    const Chops& chops, const std::function<bool(double)>& goesOn = [](double) { return true; });

// How many open contours come nearer to one of the lines than the clearance. They are no parts, so
// the lines do not avoid them, and one of them can be an outline that was meant to be closed.
std::size_t openOnesNear(const std::vector<ChopLine>& lines, const std::vector<Contour>& drawn,
                         double clearance);

struct Waste {
    Bounds area;                // the box around it
    std::optional<Bounds> kept; // what of the box is no waste
};

// What the line of leftovers() separates from the rectangle that it keeps. Nothing if the line does
// not lead from edge to edge of the sheet, or if something of `drawn` lies on both sides or
// neither.
std::optional<Waste> wasteBeside(const std::vector<Vec2>& line, const Bounds& sheet,
                                 const std::vector<Contour>& drawn);

} // namespace hobel::geom
