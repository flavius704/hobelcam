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
    double magnified = 1.0; // the pages are this many times as large as what the file draws
    double step = 0.0; // places are rounded to such steps or finer ones, in points
    double pathStep = 0.0; // the same for those in `paths`
    int pathSteps = 0; // those in `paths` are this many times as large as in points
    bool isRough = false;
};

// What is on the pages that count: its bounds in points from the origin, as the file has them, and
// how many paths.
struct PdfContent {
    geom::Bounds bounds;
    qint64 paths = 0;
};
using PdfReader = std::function<doc::Result<PdfContent>(const ConvertedPostScript&)>;

// All that the file draws within 1.4 km of its 0, 0, with text as outlines. `read` gets a rough
// version first, to find the page for the fine one, and then that, sometimes a second one. The last
// one counts. The result is how many paths fewer it has than the rough version.
//
// Refused like findConverter(), runConverter() and `read`. `limits` count for each time that
// Ghostscript runs: usually two, more if the file asks for too much or if paths are missing.
// `millimetresPerPoint` tells how fine the places have to be.
doc::Result<qint64> convertPostScript(const doc::CommandContext& context, QByteArrayView file,
                                      double millimetresPerPoint, const PdfReader& read,
                                      const ConverterLimits& limits = {});

} // namespace hobel::host
