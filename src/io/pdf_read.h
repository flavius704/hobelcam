// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/vec2.h"
#include "io/imported.h"

#include <QByteArrayView>

#include <optional>

namespace hobel::io {

struct PdfOptions {
    qint64 page = 1;
    // For one unit of the page. Counts before what the file says, which is a 72nd of an inch
    // unless it has another. For pages that are not at full size.
    std::optional<double> millimetresPerUnit;
    // One layer for each colour even if the file has layers. Without any, that is always so.
    bool layersByColour = false;
    // Where 0, 0 is on the page, in its units, instead of the lower left corner. For pages that
    // were made around a drawing, so their size means nothing. A path that goes along all edges of
    // such a page is the page, which some files paint first, and is left out.
    std::optional<geom::Vec2> origin;
    // The page is this many times as large as what it shows, seen from there.
    double magnified = 1.0;
    // For files from Ghostscript, to tell closed contours from open ones as the PostScript did:
    // - One that ends exactly where it begins is closed. Programs often write closed contours like
    //   that, and closing it adds no line.
    // - What is only filled gets its last side and is closed, because Ghostscript leaves out the
    //   closing there. This does not count for what is in `paths`.
    bool fromPostScript = false;
    // The paths as the PostScript had them, which are better than those in the PDF. What is painted
    // between "/HobelPath123 BMC" and "EMC" is the one that begins at byte 123: "m" and "l" with a
    // point, "c" with three, "h", and "e" at its end, with a space after each word. The points are
    // in units of the page from `origin`, times `pathSteps`.
    double pathSteps = 8192.0;
    QByteArrayView paths;
    // How far the bounds of such a path may be from those in the PDF, in units of the page. If they
    // are further apart, the one in the PDF counts.
    double pathsWithin = 0.0;
    qint64 mostBytes = qint64(256) << 20;
    qint64 mostObjects = doc::kMostObjects;
    qint64 mostSegments = doc::kMostSegments;
    // Of bytes unpacked, and of instructions, which are counted again for each use of a form.
    qint64 mostWork = qint64(512) << 20;
};

struct ImportedPdf : Imported {
    qint64 pages = 0; // in the file, 0 if that is not known
    bool isExact = false; // every path is from PdfOptions::paths
};

// Reads one page of a PDF file. The lower left corner of what a viewer shows of it comes to 0, 0.
// Each instruction that paints a path becomes one object with all its contours, also in forms,
// which are taken apart. Lines are read as their middle, whatever their width.
//
// Layers are those of the file, with an unnamed one at the bottom for what is on none. A layer
// has the colour of the first object on it. With one layer for each colour, a path that has a line
// counts by the colour of the line, and one that is only filled by that and is kept apart. Such
// layers are called "CutContour" after a special ink, or "#ff0000", or "#ff0000 filled", after
// the name of the file's layer if they are on one.
//
// Codes of errors:
//   not_pdf
//   encrypted
//   damaged        no page was found
//   no_such_page
//   no_pdf_content only text on a page of Illustrator, which it writes if it leaves out the drawing
//   limit          with what was measured and allowed, if that is known
//
// Codes of notes, and what `what` is:
//   unsupported     what draws and is not read: "text", "image", "shading", "annotation"
//   invalid         paths and forms with impossible values     "path" or "form"
//   invisible       paths with neither a line nor a filling    "path"
//   vanished        paths without a length                     "path"
//   too_far         paths beyond the largest coordinate        "path"
//   missing_form    what the page uses and the file lacks      its name
//   recursive_form  forms in themselves, or nested too deep    its name
//   whole_page      paths that are the page itself, if it was made around the drawing
//   All these are left out. Those that follow are in the result:
//   clipped         paths that perhaps show only in part. All of them is there
//   dashed          dashed lines, read as whole ones
//   patterns        paths painted with a pattern, which is missing
//   layer_rules     what shows depending on several layers. It is on the first
//   instructions    unknown or impossible ones, which have no effect
//   damaged_parts   parts read only up to the damage, or not at all
//   repaired        the table of contents was wrong
//   no_page_size    the file does not say it
//   paper_size      the page is a sheet of paper, so perhaps not at full size    "A4"
//   colours, tiny_pieces, open_ends, other_units    as for DXF files
ImportedPdf readPdf(QByteArrayView file, const PdfOptions& options = {});

} // namespace hobel::io
