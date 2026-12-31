// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bspline.h"
#include "geom/contour.h"
#include "geom/transform.h"
#include "io/dxf_groups.h"

#include <QByteArray>

#include <optional>
#include <variant>
#include <vector>

// The objects of a DXF drawing, which lie in space, and their outlines seen from above.
namespace hobel::io {

struct Vec3 {
    double x = 0.0, y = 0.0, z = 0.0;
};

// Maps p to o + p.x * x + p.y * y + p.z * z.
struct Placement {
    Vec3 x{1.0, 0.0, 0.0};
    Vec3 y{0.0, 1.0, 0.0};
    Vec3 z{0.0, 0.0, 1.0};
    Vec3 o;

    Vec3 operator()(Vec3 p) const;
    Vec3 applyToVector(Vec3 v) const;
};
// Applies `first` and then `second`.
Placement compose(const Placement& second, const Placement& first);

struct DxfPoints { // LINE, and POLYLINE in space
    std::vector<Vec3> points;
    bool closed = false;
};
struct DxfOutline { // LWPOLYLINE, and POLYLINE in a plane
    struct Vertex {
        double x = 0.0, y = 0.0;
        double bulge = 0.0; // of the piece that starts here
    };
    std::vector<Vertex> vertices;
    bool closed = false;
    Placement plane;
};
struct DxfRound { // CIRCLE, ARC and ELLIPSE: centre + cos(angle) u + sin(angle) v
    Vec3 centre, u, v;
    double start = 0.0;   // degrees
    // Above 0 and at most 360. Nearly 360 or nearly 0 can mean a whole one: that takes the size.
    double sweep = 360.0;
};
struct DxfSpline {
    std::vector<Vec3> points;
    geom::BSpline curve; // its points stay empty
    bool closed = false;
};
struct DxfInsert {
    QByteArray block;
    Placement place; // of the block's own coordinates, for the first copy
    int columns = 1, rows = 1;
    Vec3 column, row; // from one copy to the next
};
using DxfShape = std::variant<DxfPoints, DxfOutline, DxfRound, DxfSpline, DxfInsert>;

struct DxfColour {
    std::optional<int> index; // 1 to 255
    std::optional<int> rgb;   // 0xrrggbb, before the index
};

struct DxfObject {
    enum class Fault { None, Unsupported, Invalid };
    QByteArray kind;
    QByteArray layer = "0";
    DxfColour colour; // empty if it takes that of its layer
    bool hidden = false;
    bool paper = false;     // on a page for printing instead of in the drawing
    bool thickness = false; // drawn as a wall that stands on the outline
    bool width = false;     // drawn as a band along the outline
    Fault fault = Fault::Unsupported;
    DxfShape shape;
    // How much there is to work through, for the limit on it.
    qint64 weight = 1;
};

// `vertices` are the VERTEX records after a POLYLINE.
DxfObject dxfObject(const DxfRecord& record, const std::vector<DxfRecord>& vertices = {});
DxfColour dxfColour(const DxfRecord& record);

struct DxfDrawn {
    enum class Fault { None, Invalid, EdgeOn, Vanished };
    Fault fault = Fault::None;
    std::optional<geom::Contour> contour;
    qint64 tinyPieces = 0; // left out, no longer than tol::kSamePoint
    bool tilted = false;   // not parallel to the sheet, so its shape is another
    bool raised = false;   // parallel, but at another height than 0
};

// The outline of anything but an insert, after `place`, which gives mm.
DxfDrawn drawn(const DxfShape& shape, const Placement& place, std::size_t mostSegments);

} // namespace hobel::io
