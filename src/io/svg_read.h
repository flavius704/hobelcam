// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/imported.h"

#include <QByteArrayView>

#include <optional>

namespace hobel::io {

struct SvgOptions {
    // For one user unit of the outermost element. Counts before what the file says. Needed if
    // the file does not say it.
    std::optional<double> millimetresPerUnit;
    // Take elements with neither a line nor a filling too, for files of converters that lose
    // some of these.
    bool takesUnpainted = false;
    // Take the attributes that clipSvg() adds, and what is live as it was, where no transform but
    // that of our own SVG has moved it. And a pixel as 1/96 inch where the size is in pixels, as
    // everything copied in Inkscape comes.
    bool isClipboard = false;
    qint64 mostBytes = qint64(256) << 20;
    qint64 mostNodes = 2'000'000;
    qint64 mostObjects = doc::kMostObjects;
    qint64 mostSegments = doc::kMostSegments;
    // Of elements, counted again for each copy, of their data and of the rules of style
    // sheets that have to be looked at for them.
    qint64 mostWork = 50'000'000;
};

// Reads an SVG file. The lower left corner of its page comes to 0, 0, or the upper left one if
// the file does not say how high the page is. Each element that draws
// becomes one object with all its contours, copies too, and groups are taken apart. Lines are
// read as their middle, whatever their width.
//
// The size is known if `width` or `height` is in mm, cm, Q, in, pt or pc. It is not in pixels,
// because programs disagree on how large those are.
//
// Layers are those of Inkscape, CorelDRAW, Illustrator and Affinity. A layer in another one
// becomes one of its own, above it. What is on no layer comes to one without a name. A layer
// has the colour of the first object on it.
//
// Codes of errors:
//   not_svg
//   unsupported     a compressed file (.svgz)
//   damaged         with the line in the message
//   limit           with what was measured and allowed
//   unknown_units   the file does not say its size and the options neither. `bounds` is set,
//                   in user units, and `notes`
//
// Codes of notes, and what `what` is:
//   unsupported      elements that draw and are not read, such as text        name
//   invalid          elements with missing or impossible values               name
//   hidden           elements the file hides, but not those of hidden layers  name
//   invisible        elements without a line or a filling                     name
//   flattened        elements scaled to a line or a point, which SVG does not draw  name
//   vanished         elements shorter than a millionth of a millimetre        name
//   too_far          elements beyond the largest coordinate                   name
//   missing_link     copies of an element the file does not have              its id
//   external_link    copies of something in another file                      its address
//   recursive_link   copies of an element in itself, or nested too deep       its id
//   All these are left out. Those that follow are in the result:
//   clipped          elements of which the file shows only a part. All of it is there
//   unpainted        elements with neither a line nor a filling, if the options say so  name
//   dashed           dashed lines, read as whole ones
//   markers          lines with arrow heads and the like, which are missing
//   path_errors      paths with a mistake, read up to there
//   transforms       elements with a transform that is not understood and has no effect
//   styles           parts of style sheets that are not understood and have no effect
//   pixels           the size is in pixels, taken as 1/96 inch, if the options say so
//   colours, tiny_pieces, open_ends, other_units, cut_short    as for DXF files
Imported readSvg(QByteArrayView file, const SvgOptions& options = {});

} // namespace hobel::io
