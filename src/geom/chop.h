// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/contour.h"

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
// part than the clearance, up to tol::kSamePoint, and up to tol::kCurve beside an arc or a cubic.
//
// The lines start evenly spread, and each has the share of the area around its place to itself,
// the outer ones up to the edge. In its share it looks for the way that is short, near its place
// and not interrupted; an interruption is taken only instead of a much longer way. It then runs in
// the middle between what is on its two sides, or straight at its place where all that is further
// away than half a share. Small bulges of the middle are cut straight.
//
// `kept` is a rectangle of the area that is no waste: lines end at it, which is no interruption.
//
// The ways are looked for on a grid (tol::kChopNodes), so a part of about the size of its cells can
// make a line take a longer way than necessary, or be interrupted. Never does it come too near.
std::vector<ChopLine> chopLines(const std::vector<Contour>& drawn, const Bounds& area,
                                const std::optional<Bounds>& kept, const Chops& chops);

} // namespace hobel::geom
