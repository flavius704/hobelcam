// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/imported.h"
#include "hobel/converter.h"

#include <QByteArrayView>

#include <vector>

namespace hobel::host {

bool looksLikeDwg(QByteArrayView file);

struct ConvertedDwg {
    QByteArray dxf;
    // What is not in the DXF file: not_converted for each kind of object that was left out, and
    // converter_errors if parts of the file could not be read.
    std::vector<doc::ImportNote> notes;
};

// Through dwg2dxf from LibreDWG. Refused like findConverter() and runConverter(), and with
// missing_converter if the program is another one of the same name.
doc::Result<ConvertedDwg> dxfFromDwg(const doc::CommandContext& context, QByteArrayView file,
                                     const ConverterLimits& limits);

} // namespace hobel::host
