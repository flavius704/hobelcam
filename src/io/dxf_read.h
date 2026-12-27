// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/imported.h"

#include <QByteArrayView>

#include <optional>

namespace hobel::io {

struct DxfOptions {
    // Counts before what the file says. Needed if the file does not say it.
    std::optional<double> millimetresPerUnit;
    qint64 mostBytes = qint64(256) << 20;
    qint64 mostObjects = doc::kMostObjects;
    qint64 mostSegments = doc::kMostSegments;
    // Of the lines of objects, counted again for each copy of a block.
    qint64 mostWork = 50'000'000;
    // Pairs of lines of one object, with those of its vertices. They are kept until it is read.
    qint64 mostGroups = 12'000'000;
    // Objects in blocks, blocks, and layers in the table: each is kept, whether it is used or not.
    qint64 mostKept = doc::kMostObjects;
};

// Reads an ASCII DXF file. What is drawn in blocks is on the layer of the insert if it is on
// layer "0" in the block, and all copies become objects of their own.
//
// Codes of errors:
//   not_dxf         also for a DWG file
//   unsupported     a binary DXF
//   damaged         with the offset of the line at fault
//   limit           with what was measured and allowed
//   unknown_units   the file does not say them and the options neither. `bounds` is set, in
//                   units of the file, and `notes`
//
// Codes of notes, and what `what` is:
//   unsupported      objects of a kind that is not read                    kind
//   invalid          objects with missing or impossible values             kind
//   hidden           objects the file hides                                kind
//   paper_space      objects on pages for printing                         kind
//   edge_on          flat objects seen exactly from the side               kind
//   vanished         objects shorter than a millionth of a millimetre      kind
//   too_far          objects beyond the largest coordinate                 kind
//   missing_block    inserts of a block the file does not have             block
//   external_block   inserts of another drawing                            block
//   recursive_block  inserts of a block in itself, or nested too deep      block
//   All these are left out. Those that follow are in the result:
//   tilted           objects not parallel to the sheet, read as seen from above
//   heights          objects at a height other than 0, or with a thickness
//   widths           polylines with a width, of which only the middle line is read
//   colours          objects with a colour other than that of their layer, which they get
//   tiny_pieces      pieces shorter than a millionth of a millimetre, left out of an object
//   open_ends        open objects that end where they begin
//   other_units      the file gives other units than the options
//   code_page        names in a code page that is not known                the page
//   cut_short        the file ends before its end
Imported readDxf(QByteArrayView file, const DxfOptions& options = {});

} // namespace hobel::io
