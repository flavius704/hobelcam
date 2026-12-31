// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/pasted.h"
#include "io/zip.h"

#include <QByteArrayView>

#include <optional>

namespace hobel::io {

struct ClipRead {
    std::optional<FileError> error; // with the codes of HblRead and of readSvg()
    doc::Pasted pasted;
};

// SVG from the clipboard. Our own, as clipSvg() writes it, comes back as it was. Any other goes
// through readSvg(), and so does ours after another program wrote it anew.
//
// Damaged SVG gives no part of it, unlike a file that is imported: whoever pastes can copy again.
ClipRead readClipSvg(QByteArrayView text);

} // namespace hobel::io
