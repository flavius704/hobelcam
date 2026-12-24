// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/imported.h"
#include "hobel/converter.h"

#include <QByteArrayView>

#include <optional>
#include <vector>

namespace hobel::host {

// CorelDRAW files from version 3 on. Those before have nothing that tells them from text.
bool looksLikeCdr(QByteArrayView file);

struct ConvertedCdr {
    QByteArray svg;              // one page
    std::optional<qint64> pages; // if it is known
    std::vector<doc::ImportNote> notes;
};

// Through cdr2xhtml from libcdr, or through Inkscape if that is not there. Inkscape reads only
// the first page and does not say whether there are more, so another one is refused with
// unsupported_option, and a note with the code first_page_only comes with the first.
// Refused with no_such_page if the file has fewer pages, and like findConverter() and
// runConverter().
doc::Result<ConvertedCdr> svgFromCdr(const doc::CommandContext& context, QByteArrayView file,
                                     qint64 page, const ConverterLimits& limits);

} // namespace hobel::host
