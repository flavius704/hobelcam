// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QByteArrayView>

// How the contents of PDF streams are packed (ISO 32000-1, 7.4). Those for pictures only are
// not here.
namespace hobel::io::pdf {

struct Unpacked {
    QByteArray bytes;
    // Otherwise `bytes` has what came before the damage, which other readers show, too.
    bool isWhole = true;
    bool isTooLarge = false; // more than the limit. `bytes` ends there
};

Unpacked fromFlate(QByteArrayView packed, qsizetype limit);
// `early` is what the entry EarlyChange says, true if there is none.
Unpacked fromLzw(QByteArrayView packed, bool early, qsizetype limit);
Unpacked fromAscii85(QByteArrayView packed, qsizetype limit);
Unpacked fromAsciiHex(QByteArrayView packed, qsizetype limit);
Unpacked fromRunLength(QByteArrayView packed, qsizetype limit);

struct Predictor {
    qint64 kind = 1; // 1 none, 2 TIFF, from 10 PNG
    qint64 colours = 1;
    qint64 bits = 8;
    qint64 columns = 1;
};
// Undoes it, which never makes the bytes more. Not whole if the numbers are impossible or it is
// one that is not known.
Unpacked unpredicted(QByteArray bytes, const Predictor& predictor);

} // namespace hobel::io::pdf
