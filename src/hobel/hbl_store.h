// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/engine.h"
#include "io/hbl_write.h"

#include <functional>

namespace hobel::host {

// Opens .hbl files and makes new projects, both of which can then be saved as .hbl files:
// what a host of the program needs as its Loader. The registry must outlive the projects.
// `previewOf` makes the preview.png of a file, or nothing, and gives up when its argument says
// false. Without it files have none.
using PreviewMaker =
    std::function<QByteArray(const doc::Project& project, const std::function<bool()>& goesOn)>;
Loader hblLoader(const doc::Registry& commands, io::WriterInfo writer, PreviewMaker previewOf = {});

} // namespace hobel::host
