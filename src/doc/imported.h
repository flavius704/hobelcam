// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/bounds.h"
#include "geom/contour.h"

#include <QString>

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

// What project.import gets from the reader of a file. Objects come as the file has them:
// importers never join, close or clean up vectors, since a wrong guess is more work to undo
// than a gap is to close by hand.
namespace hobel::doc {

struct ImportedObject {
    std::vector<geom::Contour> contours;
    // Only of our own SVG on the clipboard:
    std::shared_ptr<const Path> live = {}; // with its parameters, if they may still be right
    std::optional<bool> isUnchanged = {};  // whether another program left it as it was, if known
    bool wasLive = false;                  // and is an ordinary path now
    std::optional<std::size_t> group = {}; // in ImportedDrawing::groups
};

struct ImportedLayer {
    // Empty for objects the file has on no layer. The caller has to name that one.
    QString name;
    Colour colour;
    bool visible = true;
    bool locked = false;
    std::vector<ImportedObject> objects; // back to front
    std::optional<Layer> stored = {}; // our own entry of it, without objects. Only on the clipboard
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
    // Of our own SVG on the clipboard, each with the one around it, which stands before it.
    std::vector<std::optional<std::size_t>> groups;
    bool canSortByColour = false;    // or by the layers of the file, as ImportRequest asks
};

} // namespace hobel::doc
