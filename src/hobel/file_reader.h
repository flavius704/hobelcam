// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/commands.h"

namespace hobel::host {

// The reader for project.import: any file that io can read, recognised by its content.
// Beside the errors of the readers there are not_found, not_a_file, cannot_read, limit,
// unknown_format, and unsupported_option for what the format does not have. EPS and PostScript
// files go through Ghostscript, DWG files through LibreDWG and CDR files through libcdr or
// Inkscape, which adds missing_converter, converter_failed and cannot_write. Errors about the file
// name the argument "file". Beside the notes of the readers there are other_pages, and for files
// that went through Ghostscript nothing_drawn, coarse (`what` is by how many mm) and left_out.
doc::Result<doc::ImportedDrawing> readDrawing(const doc::CommandContext& context,
                                              const doc::ImportRequest& request);

// What was copied, for svg.paste: a doc::ClipReader. SVG is recognised by its content. Refused with
// not_svg for anything else, damaged if some of it is missing, and as the readers refuse.
doc::Result<doc::Pasted> readClip(const doc::CommandContext& context,
                                  const doc::ClipRequest& request);

} // namespace hobel::host
