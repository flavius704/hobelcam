// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/vec2.h"
#include "hobel/converter.h"

#include <QByteArrayView>

#include <functional>

namespace hobel::host {

// EPS files too, also with a preview in front.
bool looksLikePostScript(QByteArrayView file);

struct ConvertedPostScript {
    QByteArray pdf;
    QByteArray paths;  // for io::PdfOptions. Not in the rough version
    geom::Vec2 origin; // where 0, 0 of the file is on each page, in points
    double step = 0.0; // places are rounded to such steps or finer ones, in points
    double pathStep = 0.0; // the same for those in `paths`
    int pathSteps = 0; // those in `paths` are this many times as large as in points
};

// The bounds of what is on the pages that count, in points from the origin.
using PdfMeasure = std::function<doc::Result<geom::Bounds>(const ConvertedPostScript&)>;

// All that the file draws within 1.4 km of its 0, 0, with text as outlines. Refused like
// findConverter(), runConverter() and `measure`, which gets a rough version to find the page for
// the fine one. `limits` count for each of the two times that Ghostscript runs.
doc::Result<ConvertedPostScript> pdfFromPostScript(const doc::CommandContext& context,
                                                   QByteArrayView file, const PdfMeasure& measure,
                                                   const ConverterLimits& limits = {});

} // namespace hobel::host
