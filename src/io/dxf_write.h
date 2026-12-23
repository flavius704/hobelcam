// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/exported.h"

namespace hobel::io {

// Writes a DXF file of AutoCAD 2000 for CAM programs, in mm. Every contour is one entity on
// its layer: a CIRCLE if it is a whole circle, else an LWPOLYLINE of lines and arcs, closed if
// the contour is. Curves become arcs within tol::kCurve.
//
// Codes of notes, and what `what` is:
//   outlines   objects whose text or parameters the file does not have, only the
//              outline                                                    kind, as "text"
//   parts      other objects of several contours, which are now one entity each
//   groups     groups, whose objects are in the file without the group
//   curves     objects with curves that became arcs
//   names      layers whose name had to change. DXF does not allow some characters, nor two
//              names that differ only in upper and lower case, and other programs fail on
//              those outside the first 65536, such as emoji
//   colours    layers whose colour is only the nearest of the 255 that the file can hold
Exported writeDxf(const doc::Sheet& sheet);

} // namespace hobel::io
