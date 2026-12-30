// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArrayView>

namespace hobel::text {

// The numbers in a table of a font, the high byte first. 0 behind its end.
inline qsizetype numberIn(QByteArrayView table, qsizetype at) {
    if (at < 0 || at + 2 > table.size())
        return 0;
    return 256 * static_cast<unsigned char>(table[at]) + static_cast<unsigned char>(table[at + 1]);
}

} // namespace hobel::text
