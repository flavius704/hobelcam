// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <cstddef>

namespace oracle::limits {
// Independent measurement budget in mm (HANDOFF 7). The edge uncertainty
// includes both flattened regions and the permitted curve approximation.
inline constexpr double curve = 0.001;
inline constexpr double flat = curve / 16;
inline constexpr double band = curve + 2 * flat;
inline constexpr double pitch = 0.125;
inline constexpr double rollStep = curve / 2;
// Bound test cost. Never silently coarsen or pass an unmeasured case.
inline constexpr std::size_t maxEdges = 16384;
inline constexpr int maxAxis = 512;
inline constexpr int maxRoll = 40000;
inline constexpr int maxDepth = 32;
inline constexpr double maxCoordinate = 1000000;

// corners.cpp. Lines and arcs are not flattened there, so without cubics only what the
// kernel may merge is left (tol::kSamePoint, 1e-6), with some room for sums of it.
inline constexpr double exactBand = 1e-5;
// Points of a contour closer than this touch.
inline constexpr double touch = 1e-6;
// Where a sharp tip is cut off, in distances from the corner.
inline constexpr double reach = 10;
inline constexpr int cornerGrid = 64;
inline constexpr int maxCubicSteps = 4000;
} // namespace oracle::limits
