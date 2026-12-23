// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/exported.h"

namespace hobel::io {

// Writes an SVG file for other programs: one user unit is 1 mm, layers are those of Inkscape,
// and all objects are paths or circles without transforms. Ids are those of the project.
//
// Codes of notes, and what `what` is:
//   outlines   objects whose text or parameters the file does not have, only the
//              outline                                                    kind, as "text"
//   names      layers with characters in their name that the file cannot hold
Exported writeSvg(const doc::Sheet& sheet);

} // namespace hobel::io
