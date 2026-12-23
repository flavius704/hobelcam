// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/commands.h"

namespace hobel::host {

// The reader for project.import: any file that io can read, recognised by its content.
// Beside the errors of the readers there are not_found, not_a_file, cannot_read, limit
// and unknown_format. Those about the file name the argument "file".
doc::Result<doc::ImportedDrawing> readDrawing(const doc::CommandContext& context,
                                              const doc::ImportRequest& request);

} // namespace hobel::host
