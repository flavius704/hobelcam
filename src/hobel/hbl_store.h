// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/engine.h"
#include "io/hbl_write.h"

namespace hobel::host {

// Opens .hbl files and makes new projects, both of which can then be saved as .hbl files:
// what a host of the program needs as its Loader. The registry must outlive the projects.
Loader hblLoader(const doc::Registry& commands, io::WriterInfo writer);

} // namespace hobel::host
