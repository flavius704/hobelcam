// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/imported.h"

#include <QByteArrayView>

#include <optional>

namespace hobel::io {

struct WmfOptions {
    // For one unit of the drawing. Counts before what the file says. Needed if the file does
    // not say it.
    std::optional<double> millimetresPerUnit;
    qint64 mostBytes = qint64(256) << 20;
    qint64 mostObjects = doc::kMostObjects;
    qint64 mostSegments = doc::kMostSegments;
};

// True for the start of a WMF file, with or without the header that says its size.
bool looksLikeWmf(QByteArrayView file);

// Reads a Windows metafile (.wmf), which is a list of drawing orders for Windows. The lower left
// corner of its page comes to 0, 0, or the origin of its coordinates if it has no page. Each
// order that draws becomes one object with all its contours. Lines are read as their middle,
// whatever their width. Lines that go on from where the one before ended, with nothing
// between them in the file, are one open object: they are one stroke of the pen.
//
// The size is known if the file has the header of Aldus that goes before many of these files, or
// if it is drawn in one of the fixed units of Windows.
//
// There is one layer for each colour, called "#ff0000" for objects with a line and
// "#ff0000 filled" for those that are only filled. Colours that are given as a number in a
// palette count as black. A file can be mirrored as a whole, for text from right to left. That
// gets a note only.
//
// Codes of errors:
//   not_wmf         also for an EMF file
//   damaged         with the offset of the order at fault
//   limit           with what was measured and allowed
//   unknown_units   the file does not say its size and the options neither. `bounds` is set, in
//                   units of the file, and `notes`
//
// Codes of notes, and what `what` is:
//   unsupported     orders that draw and are not read, such as text      kind
//   invalid         objects with missing or impossible values            kind
//   invisible       objects with neither a line nor a filling            kind
//   vanished        objects shorter than a millionth of a millimetre     kind
//   too_far         objects beyond the largest coordinate                kind
//   All these are left out. Those that follow are in the result:
//   clipped         objects of which the file shows perhaps only a part
//   dashed          dashed lines, read as whole ones
//   right_to_left   the file asks for that
//   tiny_pieces, open_ends, other_units, cut_short    as for DXF files
Imported readWmf(QByteArrayView file, const WmfOptions& options = {});

} // namespace hobel::io
