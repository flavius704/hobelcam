// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/bounds.h"
#include "geom/contour.h"
#include "io/zip.h"

#include <QString>

#include <optional>
#include <vector>

// What every importer gives back. Objects come as the file has them: importers never join,
// close or clean up vectors (HANDOFF section 9).
namespace hobel::io {

struct ImportedObject {
    std::vector<geom::Contour> contours;
};

struct ImportedLayer {
    // Empty for objects the file has on no layer. The caller has to name that one.
    QString name;
    doc::Colour colour;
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

struct Imported {
    // Without it, everything else is set. With it, only what the reader says.
    std::optional<FileError> error;
    std::vector<ImportedLayer> layers; // bottom to top, empty ones too. In mm, y up
    std::vector<ImportNote> notes;
    geom::Bounds bounds; // of all objects, also those on hidden layers
};

} // namespace hobel::io
