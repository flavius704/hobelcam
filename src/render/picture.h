// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/commands.h"

#include <QByteArray>

namespace hobel::render {

// A doc::SheetPainter: draws a part of a sheet as a PNG image. What is on hidden layers is left
// out. The picture is never narrower than an eighth of its longer side, and shows more of the
// sheet instead. Needs a QGuiApplication, on any thread.
doc::Result<doc::SheetPicture> drawSheet(const doc::CommandContext& context,
                                         const doc::Sheet& sheet,
                                         const doc::PictureRequest& request);

// A small picture of the first sheet as PNG, for the project file. Empty if `goesOn` said false,
// or if it takes too long: nobody should wait for it when saving.
QByteArray previewOf(const doc::Project& project, const std::function<bool()>& goesOn,
                     int mostMs = 1000);

} // namespace hobel::render
