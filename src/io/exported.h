// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/imported.h"

#include <QByteArray>

#include <vector>

// What every exporter gives back. A selection is exported as a sheet with only the selected
// objects on it.
namespace hobel::io {

struct Exported {
    QByteArray bytes; // the whole file
    // What the file holds in another way than the project. Each writer lists its codes.
    std::vector<ImportNote> notes;
};

} // namespace hobel::io
