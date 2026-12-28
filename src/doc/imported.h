// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/bounds.h"
#include "geom/contour.h"

#include <QString>

#include <optional>
#include <vector>

// What project.import gets from the reader of a file. Objects come as the file has them:
// importers never join, close or clean up vectors, since a wrong guess is more work to undo
// than a gap is to close by hand.
namespace hobel::doc {

struct ImportedObject {
    std::vector<geom::Contour> contours;
};

struct ImportedLayer {
    // Empty for objects the file has on no layer. The caller has to name that one.
    QString name;
    Colour colour;
    bool visible = true;
    bool locked = false;
    std::vector<ImportedObject> objects; // back to front
};

// Something that is not in the result as it was in the file, once for each kind of thing.
struct ImportNote {
    QString code; // stable; each reader lists its own
    QString what; // for example "HATCH" or the name of a block. May be empty
    qint64 count = 0;
    QString message;
    friend bool operator==(const ImportNote&, const ImportNote&) = default;
};

struct ImportedDrawing {
    std::vector<ImportedLayer> layers; // bottom to top, empty ones too. In mm, y up
    std::vector<ImportNote> notes;
    geom::Bounds bounds; // of all objects, also those on hidden layers
    std::optional<qint64> pageCount; // of the file, for formats with pages
    bool canSortByColour = false;    // or by the layers of the file, as ImportRequest asks
};

} // namespace hobel::doc
