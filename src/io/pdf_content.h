// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/segment.h"
#include "geom/transform.h"
#include "io/import_builder.h"
#include "io/pdf_colour.h"
#include "io/pdf_groups.h"

#include <functional>
#include <optional>
#include <vector>

// Carries out the instructions that draw a page (ISO 32000-1, 8 and annex A), as far as they
// make paths.
namespace hobel::io::pdf {

struct Subpath {
    std::vector<geom::Segment> segments;
    bool closed = false;
};

// All that one instruction paints. In the units and place the page was given.
struct PaintedPath {
    std::vector<Subpath> subpaths;
    std::optional<Paint> stroke, fill;
    bool isDashed = false;
    // A part may lie outside of what the file shows.
    bool isClipped = false;
    std::optional<std::size_t> group;
    bool isExact = false; // from ContentOptions::paths
};

struct ContentOptions {
    geom::Transform toSheet;
    geom::Bounds page; // on the sheet. What lies outside is not shown
    qint64 mostWork;   // bytes of instructions, counted again for each use of a form
    // As in PdfOptions, and how they come to the sheet.
    QByteArrayView paths = {};
    geom::Transform pathsToSheet = {};
    double pathsWithin = 0.0; // on the sheet
};

// `paint` returns false to stop. Notes and errors go to the builder. False if there was an error
// or it was stopped.
bool drawPage(File& file, const Page& page, const Groups& groups, const ContentOptions& options,
              ImportBuilder& builder, const std::function<bool(PaintedPath&&)>& paint);

} // namespace hobel::io::pdf
