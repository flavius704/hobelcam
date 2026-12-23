// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_filters.h"

#include "io/inflate.h"
#include "io/pdf_objects.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>
#include <vector>

namespace hobel::io::pdf {
namespace {

int byteAt(QByteArrayView bytes, qsizetype at) {
    return static_cast<unsigned char>(bytes[at]);
}

char toByte(int value) {
    return static_cast<char>(static_cast<unsigned char>(value & 0xff));
}

Unpacked tooLarge(QByteArray bytes, qsizetype limit) {
    bytes.truncate(limit);
    return {std::move(bytes), false, true};
}

// Whichever of the three is nearest to a + b - c (the PNG specification, 9.4).
int paeth(int a, int b, int c) {
    const int toA = std::abs(b - c);
    const int toB = std::abs(a - c);
    const int toC = std::abs(a + b - 2 * c);
    if (toA <= toB && toA <= toC)
        return a;
    return toB <= toC ? b : c;
}

Unpacked fromPng(const QByteArray& bytes, qsizetype row, qsizetype pixel) {
    Unpacked result;
    result.bytes.reserve(bytes.size());
    for (qsizetype at = 0; at < bytes.size(); at += row + 1) {
        const int kind = byteAt(bytes, at);
        const qsizetype size = std::min(row, bytes.size() - at - 1);
        const qsizetype start = result.bytes.size();
        for (qsizetype i = 0; i < size; ++i) {
            const int left = i < pixel ? 0 : byteAt(result.bytes, start + i - pixel);
            const int above = start == 0 ? 0 : byteAt(result.bytes, start - row + i);
            const int corner =
                start == 0 || i < pixel ? 0 : byteAt(result.bytes, start - row + i - pixel);
            int from = 0;
            switch (kind) {
            case 1:
                from = left;
                break;
            case 2:
                from = above;
                break;
            case 3:
                from = (left + above) / 2;
                break;
            case 4:
                from = paeth(left, above, corner);
                break;
            default:
                break;
            }
            result.bytes += toByte(byteAt(bytes, at + 1 + i) + from);
        }
        result.isWhole = result.isWhole && kind <= 4;
    }
    return result;
}

} // namespace

Unpacked fromFlate(QByteArrayView packed, qsizetype limit) {
    // The two bytes of zlib, which a few programs leave out.
    const bool hasHeader = packed.size() >= 2 && (byteAt(packed, 0) & 0x0f) == 8 &&
                           (byteAt(packed, 0) * 256 + byteAt(packed, 1)) % 31 == 0;
    Inflated all = inflate(hasHeader ? packed.sliced(2) : packed, limit);
    if (all.status == InflateStatus::TooLarge)
        return tooLarge(std::move(all.bytes), limit);
    // The checksum behind it is not looked at: files with a wrong one open everywhere.
    return {std::move(all.bytes), all.status == InflateStatus::Done, false};
}

Unpacked fromLzw(QByteArrayView packed, bool early, qsizetype limit) {
    constexpr int kClear = 256;
    constexpr int kEnd = 257;
    constexpr int kMost = 4096;
    // Each code stands for a piece of what is already unpacked: where it starts, and its length.
    struct Piece {
        qsizetype start = 0;
        qsizetype size = 0;
    };
    std::vector<Piece> pieces;
    pieces.reserve(kMost);
    Unpacked result;
    QByteArray& out = result.bytes;
    unsigned int bits = 0;
    int count = 0;
    int width = 9;
    Piece last;
    for (const char c : packed) {
        bits = (bits << 8) | static_cast<unsigned char>(c);
        count += 8;
        if (count < width)
            continue;
        count -= width;
        const int code = static_cast<int>((bits >> count) & ((1U << width) - 1U));
        if (code == kEnd)
            return result;
        if (code == kClear) {
            pieces.clear();
            width = 9;
            last = {};
            continue;
        }
        const qsizetype start = out.size();
        const auto known = static_cast<int>(pieces.size()) + kEnd + 1;
        if (code < kClear) {
            out += toByte(code);
        } else {
            // The piece that is made only now is the last one and its own first byte again.
            if (code > known || (code == known && last.size == 0)) {
                result.isWhole = false;
                return result;
            }
            const Piece piece =
                code == known ? last : pieces[static_cast<std::size_t>(code - kEnd - 1)];
            const qsizetype size = piece.size + (code == known ? 1 : 0);
            if (size > limit - start)
                return tooLarge(std::move(out), limit);
            for (qsizetype i = 0; i < size; ++i)
                out += out[piece.start + i];
        }
        if (out.size() > limit)
            return tooLarge(std::move(out), limit);
        // A new piece is the last one with the first byte of this one, and that is what
        // follows it in the output.
        if (last.size > 0 && known < kMost)
            pieces.push_back({last.start, last.size + 1});
        last = {start, out.size() - start};
        const int next = static_cast<int>(pieces.size()) + kEnd + 1 + (early ? 1 : 0);
        width = next >= 2048 ? 12 : next >= 1024 ? 11 : next >= 512 ? 10 : 9;
    }
    // The end is missing in some files, which are whole all the same.
    return result;
}

Unpacked fromAscii85(QByteArrayView packed, qsizetype limit) {
    Unpacked result;
    std::array<quint64, 5> group{};
    std::size_t count = 0;
    const auto put = [&](std::size_t digits) {
        quint64 all = 0;
        for (std::size_t i = 0; i < 5; ++i)
            all = all * 85 + (i < digits ? group.at(i) : 84);
        result.isWhole = result.isWhole && all <= 0xffffffffU;
        for (std::size_t i = 0; i + 1 < digits; ++i)
            result.bytes += toByte(static_cast<int>((all >> (24 - 8 * i)) & 0xff));
    };
    for (qsizetype at = 0; at < packed.size(); ++at) {
        const char c = packed[at];
        if (isSpace(c))
            continue;
        // Some files have the beginning that only PostScript wants.
        if (c == '<' && at + 1 < packed.size() && packed[at + 1] == '~') {
            ++at;
            continue;
        }
        if (c == '~')
            break;
        if (c == 'z' && count == 0) {
            result.bytes += QByteArray(4, '\0');
        } else if (c >= '!' && c <= 'u') {
            group.at(count++) = static_cast<quint64>(c - '!');
            if (count == 5) {
                put(5);
                count = 0;
            }
        } else {
            result.isWhole = false;
            break;
        }
        if (result.bytes.size() > limit)
            return tooLarge(std::move(result.bytes), limit);
    }
    if (count > 1)
        put(count);
    if (result.bytes.size() > limit)
        return tooLarge(std::move(result.bytes), limit);
    return result;
}

Unpacked fromAsciiHex(QByteArrayView packed, qsizetype limit) {
    Unpacked result;
    int high = -1;
    for (const char c : packed) {
        if (c == '>')
            break;
        if (isSpace(c))
            continue;
        const int digit = hexDigit(c);
        if (digit < 0) {
            result.isWhole = false;
            break;
        }
        if (high < 0) {
            high = digit;
            continue;
        }
        if (result.bytes.size() >= limit)
            return tooLarge(std::move(result.bytes), limit);
        result.bytes += toByte(high * 16 + digit);
        high = -1;
    }
    if (high >= 0)
        result.bytes += toByte(high * 16);
    return result.bytes.size() > limit ? tooLarge(std::move(result.bytes), limit) : result;
}

Unpacked fromRunLength(QByteArrayView packed, qsizetype limit) {
    Unpacked result;
    for (qsizetype at = 0; at < packed.size();) {
        const int length = byteAt(packed, at++);
        if (length == 128)
            break;
        if (length < 128) {
            const qsizetype size = std::min<qsizetype>(length + 1, packed.size() - at);
            result.isWhole = size == length + 1;
            result.bytes += packed.sliced(at, size);
            at += size;
        } else if (at < packed.size()) {
            result.bytes += QByteArray(257 - length, packed[at++]);
        } else {
            result.isWhole = false;
        }
        if (result.bytes.size() > limit)
            return tooLarge(std::move(result.bytes), limit);
    }
    return result;
}

Unpacked unpredicted(QByteArray bytes, const Predictor& predictor) {
    if (predictor.kind == 1)
        return {std::move(bytes)};
    const auto isWithin = [](qint64 value, qint64 most) { return value >= 1 && value <= most; };
    // No limit of the format: larger rows than that are not written, and it must not overflow.
    if (!isWithin(predictor.colours, 32) || !isWithin(predictor.bits, 16) ||
        !isWithin(predictor.columns, qint64(1) << 32))
        return {std::move(bytes), false};
    const qint64 pixelBits = predictor.colours * predictor.bits;
    const qint64 row = (pixelBits * predictor.columns + 7) / 8;
    const qint64 pixel = std::max<qint64>(pixelBits / 8, 1);
    if (predictor.kind >= 10)
        return fromPng(bytes, row, pixel);
    if (predictor.kind != 2 || predictor.bits != 8)
        return {std::move(bytes), false};
    for (qsizetype i = 0; i < bytes.size(); ++i)
        if (i % row >= pixel)
            bytes[i] = toByte(byteAt(bytes, i) + byteAt(bytes, i - pixel));
    return {std::move(bytes)};
}

} // namespace hobel::io::pdf
