// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/result.h"
#include "io/zip.h"

namespace hobel::host {

// What reading or writing a file refused, as the answer to a command.
doc::Error asError(const io::FileError& error);

} // namespace hobel::host
