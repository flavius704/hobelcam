// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/segment.h"
#include "geom/transform.h"

#include <QStringView>

#include <cstddef>
#include <vector>

// The shapes of SVG files as lines, arcs and cubics.
namespace hobel::io {

struct SvgSubpath {
    // Each starts about where the one before it ends. See cleanContour().
    std::vector<geom::Segment> segments;
    bool closed = false;
};

struct SvgOutline {
    std::vector<SvgSubpath> subpaths; // each with at least one segment
    // The data has a mistake. As SVG wants it, everything before that is there.
    bool wrong = false;
};

// Everything is mapped by `toSheet`. Circles and their arcs become true arcs if it keeps them,
// and curves within tol::kCurve otherwise. All stop soon after `most` segments.
SvgOutline svgPath(QStringView data, const geom::Transform& toSheet, std::size_t most);
SvgOutline svgPoints(QStringView points, bool closed, const geom::Transform& toSheet,
                     std::size_t most);
// Needs a width and height above 0, and radii from 0 to half of those.
SvgOutline svgRectangle(geom::Vec2 corner, double width, double height, double rx, double ry,
                        const geom::Transform& toSheet);

} // namespace hobel::io
