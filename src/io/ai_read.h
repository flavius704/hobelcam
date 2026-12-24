// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/imported.h"

#include <QByteArrayView>

#include <optional>

namespace hobel::io {

struct AiOptions {
    // For one unit of the drawing. Counts before what the format says, which is a 72nd of an
    // inch.
    std::optional<double> millimetresPerUnit;
    // One layer for each colour even if the file has layers. Without any, that is always so.
    bool layersByColour = false;
    qint64 mostBytes = qint64(256) << 20;
    qint64 mostObjects = doc::kMostObjects;
    qint64 mostSegments = doc::kMostSegments;
};

// True for a drawing of Adobe Illustrator up to version 8, saved without the PostScript programs
// that explain its words. A printer or Ghostscript can do nothing with it. Files that have them
// are PostScript like any other, and false here, and so are the PDF files of later versions.
bool looksLikeOldAi(QByteArrayView file);

// Reads such a drawing. 0, 0 is where the file has it, which is the lower left corner of the page
// unless somebody moved it. Each path becomes one object, and each compound path one with all
// its contours. Lines are read as their middle, whatever their width. A path is closed if the
// file says so.
//
// Layers are as in readPdf(), and so are their names and colours.
//
// Codes of errors:
//   not_ai
//   limit         with what was measured and allowed
//
// Codes of notes, and what `what` is:
//   unsupported   what draws and is not read: "text", "image", "placed file", "mesh"
//   guides        lines to draw by
//   invalid       paths with missing or impossible values       "path"
//   invisible     paths with neither a line nor a filling
//   vanished      paths without a length                        "path"
//   too_far       paths beyond the largest coordinate           "path"
//   All these are left out. Those that follow are in the result:
//   clipped       paths that perhaps show only in part. All of them is there
//   dashed        dashed lines, read as whole ones
//   patterns      paths painted with a pattern or a gradient, which is missing
//   colours, tiny_pieces, open_ends, other_units, cut_short    as for DXF files
Imported readOldAi(QByteArrayView file, const AiOptions& options = {});

} // namespace hobel::io
