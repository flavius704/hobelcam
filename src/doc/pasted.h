// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "doc/imported.h"

#include <QSet>

#include <vector>

namespace hobel::doc {

struct PastedLayer {
    Layer layer;         // the ids in it are not those of any project
    bool isNamed = true; // or it has what the SVG has on no layer
};

// What svg.paste gets from the reader of the clipboard.
struct Pasted {
    std::vector<PastedLayer> layers; // bottom to top, empty ones too
    // Live objects of which the SVG says whether another program changed them.
    QSet<Id> unchanged;
    QSet<Id> changed;
    qint64 wasLive = 0; // objects that were live and are ordinary paths now
    std::vector<ImportNote> notes;
};

} // namespace hobel::doc
