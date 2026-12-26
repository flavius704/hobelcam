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

// What is on the pages that count: its bounds in points from the origin, as the file has them, how
// many paths, and how many of these the file perhaps shows only in part.
struct PdfContent {
    geom::Bounds bounds;
    qint64 paths = 0;
    qint64 clipped = 0;
};
using PdfReader = std::function<doc::Result<PdfContent>(const ConvertedPostScript&)>;

// All that the file draws within 1.4 km of its 0, 0, with text as outlines. `read` gets a rough
// version first, to find the page for the fine one, sometimes a second rough one, and then the fine
// one. If that lacks paths, another fine one follows. The one with the most paths counts, the first
// one if they have the same. The result is how many it has fewer than the rough version. What is
// clipped there does not count, as the rough version also has what lies just outside.
//
// Refused like findConverter(), runConverter() and `read`. `limits` count for each time that
// Ghostscript runs: usually two or three, more if the file asks for too much or if paths are
// missing. `millimetresPerPoint` tells how fine the places have to be. `wanted` is the page
// that `read` reads, the first one being 1.
doc::Result<qint64> convertPostScript(const doc::CommandContext& context, QByteArrayView file,
                                      double millimetresPerPoint, qint64 wanted,
                                      const PdfReader& read, const ConverterLimits& limits = {});

} // namespace hobel::host
