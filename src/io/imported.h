// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/imported.h"
#include "io/zip.h"

#include <optional>

// What every importer gives back.
namespace hobel::io {

using doc::ImportedLayer;
using doc::ImportedObject;
using doc::ImportNote;

struct Imported : doc::ImportedDrawing {
    // With it, only what the reader says is set.
    std::optional<FileError> error;
};

} // namespace hobel::io
