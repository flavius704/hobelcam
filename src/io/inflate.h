// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QByteArrayView>

namespace hobel::io {

enum class InflateStatus {
    Done,      // the final block ended
    Truncated, // the input ended first
    Invalid,   // not a DEFLATE stream
    TooLarge   // it unpacks to more than the limit
};

struct Inflated {
    InflateStatus status = InflateStatus::Invalid;
    // What was unpacked, also before a failure: readers of damaged files can use it.
    QByteArray bytes;
    // How much of the input the stream took, the last byte counted in full. Only
    // meaningful when done; whatever follows belongs to the container.
    qsizetype used = 0;
};

// Unpacks one raw DEFLATE stream (RFC 1951), without a zlib or gzip header. Never
// returns more than `limit` bytes. Memory grows with the output, to at most about twice
// its size. Time grows with the input as well: blocks can be empty, and the limit does not
// stop those.
Inflated inflate(QByteArrayView input, qsizetype limit);

// The checksum of ZIP entries. To continue over several parts, pass the last result.
quint32 crc32(QByteArrayView bytes, quint32 previous = 0);
// The checksum at the end of a zlib stream (RFC 1950).
quint32 adler32(QByteArrayView bytes, quint32 previous = 1);

} // namespace hobel::io
