// SPDX-License-Identifier: EUPL-1.2
#include "io/inflate.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace hobel::io {
namespace {

constexpr int kLongestCode = 15;
// Codes up to this length are found with one look at a table. Longer ones are rare,
// since a short code is what makes a symbol cheap.
constexpr int kDirectBits = 10;
constexpr int kEndOfBlock = 256;

class Bits {
public:
    explicit Bits(QByteArrayView input) : m_input(input) {}

    // The next `count` bits, first bit lowest, with zeros after the end of the input.
    std::uint32_t peek(int count) {
        if (m_held < count)
            fill();
        return std::uint32_t(m_bits & ((std::uint64_t(1) << count) - 1));
    }
    // False if the input has fewer bits left.
    bool skip(int count) {
        if (m_held < count)
            return false;
        m_bits >>= count;
        m_held -= count;
        return true;
    }
    bool read(int count, std::uint32_t& value) {
        value = peek(count);
        return skip(count);
    }
    void skipToByte() { skip(m_held % 8); }
    // Whole bytes from here on. Only after skipToByte().
    QByteArrayView bytes(qsizetype count) {
        m_next -= m_held / 8;
        m_bits = 0;
        m_held = 0;
        const QByteArrayView taken =
            m_input.sliced(m_next, std::min(count, m_input.size() - m_next));
        m_next += taken.size();
        return taken;
    }
    qsizetype used() const { return m_next - m_held / 8; }

private:
    // Takes as much as fits, so that most calls of peek() need not look at the input.
    void fill() {
        for (; m_held <= 56 && m_next < m_input.size(); m_held += 8)
            m_bits |= std::uint64_t(std::uint8_t(m_input[m_next++])) << m_held;
    }
    QByteArrayView m_input;
    qsizetype m_next = 0;
    std::uint64_t m_bits = 0;
    int m_held = 0;
};

// A Huffman code as DEFLATE describes it: only the length of each symbol's code is
// given, and codes are handed out in order of length, then of symbol.
class Code {
public:
    enum class Unused { Refuse, AllowSingle };
    // False if the lengths make no code: more codes than fit, or unused ones. RFC 1951
    // allows a single distance code of one bit, and none at all if there are only
    // literals. zlib also reads blocks whose only symbol is their end.
    bool build(std::span<const std::uint8_t> lengths, Unused unused) {
        m_count.fill(0);
        for (const std::uint8_t length : lengths)
            ++m_count[length];
        const int used = int(lengths.size()) - m_count[0];
        m_count[0] = 0;

        int room = 1;
        std::array<int, kLongestCode + 2> code{};
        std::array<int, kLongestCode + 2> place{};
        for (std::size_t length = 1; length <= kLongestCode; ++length) {
            room = 2 * room - m_count[length];
            if (room < 0)
                return false;
            m_firstCode[length] = code[length];
            m_firstPlace[length] = place[length];
            code[length + 1] = 2 * (code[length] + m_count[length]);
            place[length + 1] = place[length] + m_count[length];
        }
        if (room > 0 && (unused == Unused::Refuse || used > 1 || used != m_count[1]))
            return false;

        m_direct.fill({});
        for (std::size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            const std::size_t length = lengths[symbol];
            if (length == 0)
                continue;
            m_symbols[std::size_t(place[length]++)] = std::uint16_t(symbol);
            const int bits = code[length]++;
            if (length > kDirectBits)
                continue;
            // Codes arrive with their first bit lowest, the reverse of how they count.
            std::size_t reversed = 0;
            for (std::size_t bit = 0; bit < length; ++bit)
                reversed |= std::size_t((bits >> bit) & 1) << (length - 1 - bit);
            for (std::size_t i = reversed; i < m_direct.size(); i += std::size_t(1) << length)
                m_direct[i] = {std::uint16_t(symbol), std::uint8_t(length)};
        }
        return true;
    }

    InflateStatus read(Bits& bits, int& symbol) const {
        const std::uint32_t next = bits.peek(kLongestCode);
        const Direct direct = m_direct[next & (m_direct.size() - 1)];
        if (direct.length > 0) {
            symbol = direct.symbol;
            return bits.skip(direct.length) ? InflateStatus::Done : InflateStatus::Truncated;
        }
        int code = 0;
        for (int length = 1; length <= kLongestCode; ++length) {
            code = 2 * code + int((next >> (length - 1)) & 1);
            const int offset = code - m_firstCode[std::size_t(length)];
            if (offset >= 0 && offset < m_count[std::size_t(length)]) {
                symbol = m_symbols[std::size_t(m_firstPlace[std::size_t(length)] + offset)];
                return bits.skip(length) ? InflateStatus::Done : InflateStatus::Truncated;
            }
        }
        // Only a single code of one bit, or none at all, leaves this open. That code is 0,
        // so the zeros peek() puts after the input cannot lead here, and no further input
        // could help.
        return InflateStatus::Invalid;
    }

private:
    struct Direct {
        std::uint16_t symbol = 0;
        std::uint8_t length = 0; // 0 if the code is longer than kDirectBits, or none
    };
    std::array<Direct, std::size_t(1) << kDirectBits> m_direct;
    std::array<std::uint16_t, 288> m_symbols{}; // by code
    std::array<int, kLongestCode + 1> m_count{};
    std::array<int, kLongestCode + 1> m_firstCode{};
    std::array<int, kLongestCode + 1> m_firstPlace{};
};

struct Range {
    int base;
    int extraBits;
};
// RFC 1951, section 3.2.5, for symbols from 257 on.
constexpr std::array<Range, 29> kLengths{
    {{3, 0},  {4, 0},  {5, 0},  {6, 0},   {7, 0},   {8, 0},   {9, 0},   {10, 0},  {11, 1}, {13, 1},
     {15, 1}, {17, 1}, {19, 2}, {23, 2},  {27, 2},  {31, 2},  {35, 3},  {43, 3},  {51, 3}, {59, 3},
     {67, 4}, {83, 4}, {99, 4}, {115, 4}, {131, 5}, {163, 5}, {195, 5}, {227, 5}, {258, 0}}};
constexpr std::array<Range, 30> kDistances{
    {{1, 0},     {2, 0},     {3, 0},     {4, 0},      {5, 1},      {7, 1},
     {9, 2},     {13, 2},    {17, 3},    {25, 3},     {33, 4},     {49, 4},
     {65, 5},    {97, 5},    {129, 6},   {193, 6},    {257, 7},    {385, 7},
     {513, 8},   {769, 8},   {1025, 9},  {1537, 9},   {2049, 10},  {3073, 10},
     {4097, 11}, {6145, 11}, {8193, 12}, {12289, 12}, {16385, 13}, {24577, 13}}};

struct Codes {
    Code symbols;
    Code distances;
};

const Codes& fixedCodes() {
    static const Codes codes = [] {
        std::array<std::uint8_t, 288> symbols{};
        for (std::size_t i = 0; i < symbols.size(); ++i)
            symbols[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        // 32 so that the code is complete. The last two mean nothing.
        std::array<std::uint8_t, 32> distances{};
        distances.fill(5);
        Codes made;
        made.symbols.build(symbols, Code::Unused::Refuse);
        made.distances.build(distances, Code::Unused::Refuse);
        return made;
    }();
    return codes;
}

class Inflater {
public:
    Inflater(QByteArrayView input, qsizetype limit) : m_bits(input), m_limit(limit) {}

    Inflated run() {
        const InflateStatus status = blocks();
        m_out.truncate(m_size);
        return {status, std::move(m_out), m_bits.used()};
    }

private:
    InflateStatus blocks() {
        std::uint32_t last = 0;
        while (last == 0) {
            std::uint32_t kind = 0;
            if (!m_bits.read(1, last) || !m_bits.read(2, kind))
                return InflateStatus::Truncated;
            InflateStatus status = InflateStatus::Invalid;
            if (kind == 0)
                status = stored();
            else if (kind == 1)
                status = packed(fixedCodes());
            else if (kind == 2)
                status = dynamic();
            if (status != InflateStatus::Done)
                return status;
        }
        return InflateStatus::Done;
    }

    InflateStatus stored() {
        m_bits.skipToByte();
        std::uint32_t size = 0;
        std::uint32_t complement = 0;
        if (!m_bits.read(16, size) || !m_bits.read(16, complement))
            return InflateStatus::Truncated;
        if ((size ^ complement) != 0xffff)
            return InflateStatus::Invalid;
        const QByteArrayView bytes = m_bits.bytes(qsizetype(size));
        const qsizetype count = makeRoom(bytes.size());
        std::copy_n(bytes.data(), count, m_out.data() + m_size);
        m_size += count;
        if (count < bytes.size())
            return InflateStatus::TooLarge;
        return bytes.size() == qsizetype(size) ? InflateStatus::Done : InflateStatus::Truncated;
    }

    InflateStatus dynamic() {
        std::uint32_t symbolCount = 0;
        std::uint32_t distanceCount = 0;
        std::uint32_t lengthCount = 0;
        if (!m_bits.read(5, symbolCount) || !m_bits.read(5, distanceCount) ||
            !m_bits.read(4, lengthCount))
            return InflateStatus::Truncated;
        symbolCount += 257;
        distanceCount += 1;
        lengthCount += 4;
        // The RFC lets 31 and 32 distance codes pass, though the last two mean nothing.
        // zlib refuses them, so no file that opens elsewhere has them.
        if (symbolCount > 286 || distanceCount > 30)
            return InflateStatus::Invalid;

        constexpr std::array<std::uint8_t, 19> order{16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                     11, 4,  12, 3, 13, 2, 14, 1, 15};
        std::array<std::uint8_t, 19> lengthLengths{};
        for (std::size_t i = 0; i < lengthCount; ++i) {
            std::uint32_t length = 0;
            if (!m_bits.read(3, length))
                return InflateStatus::Truncated;
            lengthLengths[order[i]] = std::uint8_t(length);
        }
        Code lengthCode;
        if (!lengthCode.build(lengthLengths, Code::Unused::Refuse))
            return InflateStatus::Invalid;

        // Both lists are one sequence: a repeat may run from the first into the second.
        std::array<std::uint8_t, 286 + 30> lengths{};
        const std::size_t total = symbolCount + distanceCount;
        for (std::size_t filled = 0; filled < total;) {
            int symbol = 0;
            if (const auto status = lengthCode.read(m_bits, symbol); status != InflateStatus::Done)
                return status;
            if (symbol < 16) {
                lengths[filled++] = std::uint8_t(symbol);
                continue;
            }
            if (symbol == 16 && filled == 0)
                return InflateStatus::Invalid;
            const std::uint8_t repeated = symbol == 16 ? lengths[filled - 1] : std::uint8_t(0);
            std::uint32_t times = 0;
            if (!m_bits.read(symbol == 16 ? 2 : symbol == 17 ? 3 : 7, times))
                return InflateStatus::Truncated;
            times += symbol == 18 ? 11 : 3;
            if (times > total - filled)
                return InflateStatus::Invalid;
            for (; times > 0; --times)
                lengths[filled++] = repeated;
        }
        const std::span<const std::uint8_t> all(lengths);
        if (lengths[kEndOfBlock] == 0 ||
            !m_dynamic.symbols.build(all.first(symbolCount), Code::Unused::AllowSingle) ||
            !m_dynamic.distances.build(all.subspan(symbolCount, distanceCount),
                                       Code::Unused::AllowSingle))
            return InflateStatus::Invalid;
        return packed(m_dynamic);
    }

    InflateStatus packed(const Codes& codes) {
        while (true) {
            int symbol = 0;
            if (const auto status = codes.symbols.read(m_bits, symbol);
                status != InflateStatus::Done)
                return status;
            if (symbol == kEndOfBlock)
                return InflateStatus::Done;
            if (symbol < kEndOfBlock) {
                if (m_size == m_out.size() && makeRoom(1) == 0)
                    return InflateStatus::TooLarge;
                m_out.data()[m_size++] = char(symbol);
                continue;
            }
            const std::size_t lengthIndex = std::size_t(symbol - kEndOfBlock - 1);
            if (lengthIndex >= kLengths.size())
                return InflateStatus::Invalid;
            std::uint32_t extra = 0;
            if (!m_bits.read(kLengths[lengthIndex].extraBits, extra))
                return InflateStatus::Truncated;
            // Symbol 284 can also spell 258, which has a symbol of its own. zlib reads it.
            const qsizetype length = kLengths[lengthIndex].base + qsizetype(extra);

            if (const auto status = codes.distances.read(m_bits, symbol);
                status != InflateStatus::Done)
                return status;
            const std::size_t distanceIndex = std::size_t(symbol);
            if (distanceIndex >= kDistances.size())
                return InflateStatus::Invalid;
            if (!m_bits.read(kDistances[distanceIndex].extraBits, extra))
                return InflateStatus::Truncated;
            const qsizetype distance = kDistances[distanceIndex].base + qsizetype(extra);
            if (distance > m_size)
                return InflateStatus::Invalid;
            if (!repeat(distance, length))
                return InflateStatus::TooLarge;
        }
    }

    // Appends `length` bytes, each the one `distance` back. The two may overlap: a
    // distance of 1 repeats the last byte.
    bool repeat(qsizetype distance, qsizetype length) {
        const qsizetype count = makeRoom(length);
        char* const to = m_out.data() + m_size;
        m_size += count;
        const char* const from = to - distance;
        if (distance >= count)
            std::copy_n(from, count, to);
        else
            for (qsizetype i = 0; i < count; ++i)
                to[i] = from[i];
        return count == length;
    }

    // Makes the buffer hold `count` more bytes, or as many as the limit allows, and
    // returns how many that is. Appending to a QByteArray byte by byte is much slower.
    qsizetype makeRoom(qsizetype count) {
        count = std::min(count, m_limit - m_size);
        if (count > m_out.size() - m_size) {
            const qsizetype size = std::max(m_size + count, std::min(m_limit, 2 * m_size));
            // Alone, resize() would round the doubled size up to a power of two again.
            m_out.reserve(size);
            m_out.resize(size);
        }
        return count;
    }

    Bits m_bits;
    qsizetype m_limit;
    QByteArray m_out; // the first m_size bytes are the output, the rest is room
    qsizetype m_size = 0;
    Codes m_dynamic;
};

constexpr std::array<quint32, 256> kCrcTable = [] {
    std::array<quint32, 256> table{};
    for (quint32 i = 0; i < 256; ++i) {
        quint32 value = i;
        for (int bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ ((value & 1) != 0 ? 0xedb88320U : 0U);
        table[i] = value;
    }
    return table;
}();

} // namespace

Inflated inflate(QByteArrayView input, qsizetype limit) {
    return Inflater(input, std::max<qsizetype>(limit, 0)).run();
}

quint32 crc32(QByteArrayView bytes, quint32 previous) {
    quint32 value = ~previous;
    for (const char byte : bytes)
        value = (value >> 8) ^ kCrcTable[(value ^ std::uint8_t(byte)) & 0xff];
    return ~value;
}

quint32 adler32(QByteArrayView bytes, quint32 previous) {
    constexpr quint32 modulus = 65521;
    // The most bytes that can be added before the second sum needs reducing.
    constexpr qsizetype part = 5552;
    quint32 first = previous & 0xffff;
    quint32 second = previous >> 16;
    while (!bytes.isEmpty()) {
        const qsizetype count = std::min(part, bytes.size());
        for (const char byte : bytes.first(count)) {
            first += std::uint8_t(byte);
            second += first;
        }
        first %= modulus;
        second %= modulus;
        bytes = bytes.sliced(count);
    }
    return (second << 16) | first;
}

} // namespace hobel::io
