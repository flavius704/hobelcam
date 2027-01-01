// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/commands.h"

namespace hobel::host {

// Writes the sheet to a file for project.export, which is either as it was or whole and new
// afterwards. Refused with already_exists, not_a_file (folders, links, devices), not_allowed for
// names of projects, write_failed, invalid_format if the path is not absolute, or invalid_path for
// names that Windows would change.
doc::Result<std::vector<doc::ImportNote>> writeDrawing(const doc::CommandContext& context,
                                                       const doc::Sheet& sheet,
                                                       const doc::ExportRequest& request);

// The same for bytes that are there already: a doc::FileWriter.
doc::Result<bool> writeWholeFile(const doc::CommandContext& context, const QByteArray& bytes,
                                 const doc::FileRequest& request);

// The SVG for the clipboard: a doc::ClipWriter.
doc::Result<QByteArray> writeClip(const doc::Sheet& sheet);

} // namespace hobel::host
