// SPDX-License-Identifier: EUPL-1.2
#include "io/inflate.h"
#include "support/test_main.h"

#include <cstdint>
#include <cstring>
#include <random>
#include <string_view>
#include <vector>

using namespace hobel::io;

namespace {

constexpr qsizetype kPlenty = 1 << 24;

// Packs bits as RFC 1951, section 3.1.1 says: from the lowest bit of each byte up.
class BitWriter {
public:
    // A number, its lowest bit first.
    BitWriter& number(std::uint32_t value, int count) {
        for (int i = 0; i < count; ++i)
            bit((value >> i) & 1);
        return *this;
    }
    // A Huffman code written as the RFC prints it, first bit left.
    BitWriter& code(const char* bits) {
        for (; *bits != 0; ++bits)
            bit(*bits == '1' ? 1 : 0);
        return *this;
    }
    QByteArray bytes() const { return m_bytes; }

private:
    void bit(std::uint32_t value) {
        if (m_used == 0)
            m_bytes.append('\0');
        m_bytes.back() = char(std::uint8_t(m_bytes.back()) | (value << m_used));
        m_used = (m_used + 1) % 8;
    }
    QByteArray m_bytes;
    int m_used = 0;
};

// qCompress puts a 4-byte length and the 2-byte zlib header before the raw stream,
// and Adler-32 after it.
QByteArray rawFromQt(const QByteArray& packed) {
    return packed.sliced(6, packed.size() - 10);
}

quint32 bigEndian(QByteArrayView bytes) {
    quint32 value = 0;
    for (const char byte : bytes)
        value = (value << 8) | std::uint8_t(byte);
    return value;
}

QByteArray fourBytes(quint32 value) {
    QByteArray bytes;
    for (int shift = 24; shift >= 0; shift -= 8)
        bytes.append(char(std::uint8_t(value >> shift)));
    return bytes;
}

// Data of a different character each round: noise, few letters, long repeats and
// SVG-like numbers.
QByteArray sample(std::mt19937& random, int round, qsizetype size) {
    const auto below = [&](std::uint32_t limit) { return std::uint32_t(random() % limit); };
    const int kind = round % 4;
    QByteArray data;
    while (data.size() < size) {
        if (kind == 0)
            data.append(char(std::uint8_t(below(256))));
        else if (kind == 1)
            data.append(char('a' + char(below(3))));
        else if (kind == 2)
            data.append(QByteArray(qsizetype(1 + below(2000)), char('0' + char(below(10)))));
        else
            data.append(" L " + QByteArray::number(below(100000)) + '.' +
                        QByteArray::number(below(1000)));
    }
    data.truncate(size);
    return data;
}

// The code lengths of a dynamic block, given as symbols of the length code, where all
// 19 of those have codes of 5 bits or fewer: symbols 0 to 12 take 4 bits, 13 to 18 5
// bits, as 13/16 + 6/32 = 1.
void lengthCode(BitWriter& bits, std::uint32_t symbols, std::uint32_t distances) {
    bits.number(symbols - 257, 5).number(distances - 1, 5).number(19 - 4, 4);
    for (const int symbol : {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15})
        bits.number(symbol <= 12 ? 4U : 5U, 3);
}
void lengthSymbol(BitWriter& bits, int symbol) {
    // Codes 0000 to 1100, then 11010 to 11111.
    const int width = symbol <= 12 ? 4 : 5;
    const int value = symbol <= 12 ? symbol : 26 + (symbol - 13);
    for (int i = width - 1; i >= 0; --i)
        bits.code(((value >> i) & 1) != 0 ? "1" : "0");
}
void zeros(BitWriter& bits, int count) {
    for (; count >= 11; count -= std::min(count, 138)) {
        lengthSymbol(bits, 18);
        bits.number(std::uint32_t(std::min(count, 138) - 11), 7);
    }
    for (; count > 0; --count)
        lengthSymbol(bits, 0);
}

} // namespace

class TestInflate : public QObject {
    Q_OBJECT

private slots:
    void stored();
    void fixedCode();
    void overlappingRepeat();
    void longestRepeat();
    void dynamicCode();
    void longCodes();
    void onlyTheEnd();
    void usedStopsAtTheEnd();
    void refuses_data();
    void refuses();
    void truncatedAnywhere();
    void limit();
    void smallInputLargeOutput();
    void againstQt_data();
    void againstQt();
    void damaged();
    void checksums();
    // Added by the reviewer.
    void storedBetweenOthers();
    void farthestDistance();
    void repeatedLengthAcrossTheLists();
    void longDistanceCode();
    void truncatedKeepsAllThatWasRead();
    void wrongLastBitIsInvalid();
    void capacity();
};

void TestInflate::stored() {
    // Two blocks: "ab", not final, then "c", final. Each starts on a byte.
    const QByteArray input("\x00\x02\x00\xfd\xff"
                           "ab"
                           "\x01\x01\x00\xfe\xff"
                           "c",
                           13);
    const Inflated result = inflate(input, kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.bytes, QByteArray("abc"));
    QCOMPARE(result.used, 13);

    const QByteArray empty("\x01\x00\x00\xff\xff", 5);
    QCOMPARE(inflate(empty, 0).status, InflateStatus::Done);
}

void TestInflate::fixedCode() {
    // Literals 0 to 143 are 00110000 + value, 144 to 255 are 110010000 + value - 144.
    // 'A' = 65 gives 01110001, 200 gives 110010000 + 56 = 111001000.
    // End of block is 0000000.
    BitWriter bits;
    bits.number(1, 1).number(1, 2).code("01110001").code("111001000").code("0000000");
    const Inflated result = inflate(bits.bytes(), kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.bytes, QByteArray("A\xc8"));
}

void TestInflate::overlappingRepeat() {
    // "ab", then 5 bytes from 2 back: "abababa". Length 5 is symbol 259, code
    // 259 - 256 = 0000011. Distance 2 is symbol 1, 00001.
    BitWriter bits;
    bits.number(1, 1).number(1, 2).code("10010001").code("10010010");
    bits.code("0000011").code("00001").code("0000000");
    QCOMPARE(inflate(bits.bytes(), kPlenty).bytes, QByteArray("abababa"));
}

void TestInflate::longestRepeat() {
    // Length 258 has two spellings: symbol 285 (11000101), and symbol 284 (11000100)
    // with extra bits 31 = 227 + 31. Then distance 258: symbol 16 (10000), base 257,
    // 7 extra bits with value 1.
    BitWriter bits;
    bits.number(1, 1).number(1, 2).code("10010001");
    bits.code("11000101").code("00000");
    bits.code("11000100").number(31, 5).code("00000");
    bits.code("10010010").code("0000001").code("10000").number(1, 7).code("0000000");
    const Inflated result = inflate(bits.bytes(), kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    // 517 letters a, a b, then three bytes starting 258 back, which are all a.
    QCOMPARE(result.bytes, QByteArray(517, 'a') + "baaa");
}

void TestInflate::dynamicCode() {
    // Codes: 'x' 1 bit (0), end of block 2 bits (10), length 3 (257) 2 bits (11).
    // One distance, symbol 0, with a code of one bit.
    BitWriter bits;
    bits.number(1, 1).number(2, 2);
    lengthCode(bits, 258, 1);
    zeros(bits, 'x');
    lengthSymbol(bits, 1);
    zeros(bits, 256 - 'x' - 1);
    lengthSymbol(bits, 2);
    lengthSymbol(bits, 2);
    lengthSymbol(bits, 1);
    bits.code("0").code("11").code("0").code("10");
    const Inflated result = inflate(bits.bytes(), kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.bytes, QByteArray("xxxx"));
}

void TestInflate::longCodes() {
    // Symbols 0 to 13 with codes of 1 to 14 bits, then 14 and end of block with 15
    // bits: 0, 10, 110, ... No distances. Codes above 10 bits miss the direct table.
    BitWriter bits;
    bits.number(1, 1).number(2, 2);
    lengthCode(bits, 257, 1);
    for (int length = 1; length <= 15; ++length)
        lengthSymbol(bits, length);
    zeros(bits, 256 - 15);
    lengthSymbol(bits, 15);
    lengthSymbol(bits, 0);
    QByteArray expected;
    for (int symbol = 0; symbol < 15; ++symbol) {
        bits.code(QByteArray(symbol, '1').constData()).code("0");
        expected.append(char(symbol));
    }
    bits.code("111111111111111");
    const Inflated result = inflate(bits.bytes(), kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.bytes, expected);
}

void TestInflate::onlyTheEnd() {
    // End of block is the only symbol, with one bit, and there are no distances.
    BitWriter bits;
    bits.number(1, 1).number(2, 2);
    lengthCode(bits, 257, 1);
    zeros(bits, 256);
    lengthSymbol(bits, 1);
    lengthSymbol(bits, 0);
    bits.code("0");
    const Inflated result = inflate(bits.bytes(), kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.bytes, QByteArray());
}

void TestInflate::usedStopsAtTheEnd() {
    const QByteArray raw = rawFromQt(qCompress(QByteArray("some text, some text"), 9));
    const Inflated result = inflate(raw + "following bytes", kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.used, raw.size());
}

void TestInflate::refuses_data() {
    QTest::addColumn<QByteArray>("input");
    QTest::newRow("block type 3") << BitWriter().number(1, 1).number(3, 2).bytes();
    QTest::newRow("stored size does not match") << QByteArray("\x01\x01\x00\xff\xff"
                                                              "a",
                                                              6);
    const auto fixed = [] { return BitWriter().number(1, 1).number(1, 2); };
    QTest::newRow("repeat before any byte")
        << fixed().code("0000001").code("00000").code("0000000").bytes();
    QTest::newRow("distance one too far")
        << fixed().code("10010001").code("0000001").code("00001").code("0000000").bytes();
    // Symbol 286 is 192 + 286 - 280 = 11000110, distance 30 is 11110.
    QTest::newRow("length symbol 286")
        << fixed().code("10010001").code("11000110").number(0, 24).bytes();
    QTest::newRow("distance symbol 30")
        << fixed().code("10010001").code("0000001").code("11110").number(0, 24).bytes();

    const auto dynamic = [](std::uint32_t symbols, std::uint32_t distances) {
        BitWriter bits;
        bits.number(1, 1).number(2, 2);
        lengthCode(bits, symbols, distances);
        return bits;
    };
    QTest::newRow("287 symbols") << dynamic(287, 1).number(0, 32).bytes();
    QTest::newRow("31 distances") << dynamic(257, 31).number(0, 32).bytes();
    {
        BitWriter bits = dynamic(257, 1);
        lengthSymbol(bits, 16);
        QTest::newRow("repeat of no length") << bits.number(0, 32).bytes();
    }
    {
        BitWriter bits = dynamic(257, 1);
        zeros(bits, 255);
        lengthSymbol(bits, 18);
        QTest::newRow("more lengths than declared") << bits.number(127, 7).number(0, 32).bytes();
    }
    {
        // Valid but for the last repeat, which goes one past the three distances.
        BitWriter bits = dynamic(257, 3);
        lengthSymbol(bits, 1);
        zeros(bits, 255);
        lengthSymbol(bits, 1);
        lengthSymbol(bits, 17);
        QTest::newRow("one length more than declared")
            << bits.number(1, 3).code("0").code("1").number(0, 32).bytes();
    }
    {
        BitWriter bits = dynamic(257, 1);
        lengthSymbol(bits, 1);
        lengthSymbol(bits, 1);
        zeros(bits, 255);
        lengthSymbol(bits, 1);
        QTest::newRow("no end of block") << bits.number(0, 32).bytes();
    }
    {
        BitWriter bits = dynamic(257, 1);
        lengthSymbol(bits, 1);
        lengthSymbol(bits, 1);
        zeros(bits, 254);
        lengthSymbol(bits, 1);
        lengthSymbol(bits, 1);
        QTest::newRow("too many codes") << bits.number(0, 32).bytes();
    }
    {
        BitWriter bits = dynamic(257, 1);
        lengthSymbol(bits, 2);
        zeros(bits, 255);
        lengthSymbol(bits, 2);
        lengthSymbol(bits, 1);
        QTest::newRow("unused codes") << bits.number(0, 32).bytes();
    }
    {
        // Added by the reviewer. A lone code may have one bit, not two. The rest of the
        // block is complete, so that only this can be the reason.
        BitWriter bits = dynamic(258, 1);
        zeros(bits, 'x');
        lengthSymbol(bits, 1);
        zeros(bits, 256 - 'x' - 1);
        lengthSymbol(bits, 2);
        lengthSymbol(bits, 2);
        lengthSymbol(bits, 2);
        QTest::newRow("single distance code of two bits")
            << bits.code("0").code("11").code("00").code("10").number(0, 32).bytes();
    }
    {
        BitWriter bits = dynamic(257, 1);
        zeros(bits, 256);
        lengthSymbol(bits, 2);
        lengthSymbol(bits, 0);
        QTest::newRow("only the end, with two bits") << bits.code("00").number(0, 32).bytes();
    }
    {
        // 'x' 0, end 10, length 3 11, and a distance code of which only 0 exists.
        BitWriter bits = dynamic(258, 1);
        zeros(bits, 'x');
        lengthSymbol(bits, 1);
        zeros(bits, 256 - 'x' - 1);
        lengthSymbol(bits, 2);
        lengthSymbol(bits, 2);
        lengthSymbol(bits, 1);
        QTest::newRow("distance code that does not exist")
            << bits.code("0").code("11").code("1").number(0, 32).bytes();
    }
    {
        BitWriter bits;
        bits.number(1, 1).number(2, 2).number(0, 5).number(0, 5).number(0, 4);
        QTest::newRow("too many codes for the lengths")
            << bits.number(1, 3).number(1, 3).number(1, 3).number(0, 3).number(0, 32).bytes();
    }
    {
        // Only symbol 18, with one bit. The input ends right after it, or the lengths
        // themselves would be refused in any case.
        BitWriter bits;
        bits.number(1, 1).number(2, 2).number(0, 5).number(0, 5).number(0, 4);
        QTest::newRow("unused codes for the lengths")
            << bits.number(0, 3).number(0, 3).number(1, 3).number(0, 3).bytes();
    }
}

void TestInflate::refuses() {
    QFETCH(QByteArray, input);
    QCOMPARE(inflate(input, kPlenty).status, InflateStatus::Invalid);
}

void TestInflate::truncatedAnywhere() {
    std::mt19937 random(5);
    for (int round = 0; round < 40; ++round) {
        const QByteArray data = sample(random, round, 300 + round * 20);
        for (const int level : {0, 1, 9}) {
            const QByteArray raw = rawFromQt(qCompress(data, level));
            for (qsizetype size = 0; size < raw.size(); size += 1 + raw.size() / 100) {
                const Inflated result = inflate(QByteArrayView(raw).first(size), kPlenty);
                QCOMPARE(result.status, InflateStatus::Truncated);
                QVERIFY(data.startsWith(result.bytes));
            }
        }
    }
}

void TestInflate::limit() {
    std::mt19937 random(6);
    for (int round = 0; round < 200; ++round) {
        const QByteArray data = sample(random, round, 1 + round * 7);
        const QByteArray raw = rawFromQt(qCompress(data, round % 10));
        const Inflated exact = inflate(raw, data.size());
        QCOMPARE(exact.status, InflateStatus::Done);
        QCOMPARE(exact.bytes, data);
        const Inflated less = inflate(raw, data.size() - 1);
        QCOMPARE(less.status, InflateStatus::TooLarge);
        QCOMPARE(less.bytes, data.first(data.size() - 1));
    }
    QCOMPARE(inflate(rawFromQt(qCompress(QByteArray("a"), 9)), -1).status, InflateStatus::TooLarge);
}

void TestInflate::smallInputLargeOutput() {
    // About 1000 to 1, the most DEFLATE can do.
    const QByteArray raw = rawFromQt(qCompress(QByteArray(100'000'000, 'a'), 9));
    QVERIFY(raw.size() < 100'000);
    const Inflated result = inflate(raw, 1000);
    QCOMPARE(result.status, InflateStatus::TooLarge);
    QCOMPARE(result.bytes, QByteArray(1000, 'a'));
    QVERIFY(result.bytes.capacity() < 10'000);
}

void TestInflate::againstQt_data() {
    QTest::addColumn<int>("level");
    for (int level = 0; level <= 9; ++level)
        QTest::newRow(qPrintable(QString::number(level))) << level;
}

void TestInflate::againstQt() {
    QFETCH(int, level);
    std::mt19937 random(std::uint32_t(100 + level));
    for (int round = 0; round < 16; ++round) {
        const QByteArray data = sample(random, round, qsizetype(random() % 200'000));
        const QByteArray packed = qCompress(data, level);
        const Inflated result = inflate(rawFromQt(packed), data.size());
        QCOMPARE(result.status, InflateStatus::Done);
        QCOMPARE(result.used, packed.size() - 10);
        QVERIFY(result.bytes == data);
        QCOMPARE(adler32(data), bigEndian(QByteArrayView(packed).last(4)));
    }
}

void TestInflate::damaged() {
    std::mt19937 random(9);
    int accepted = 0;
    for (int round = 0; round < 20'000; ++round) {
        const QByteArray data = sample(random, round, qsizetype(1 + random() % 400));
        const QByteArray packed = qCompress(data, int(random() % 10));
        QByteArray raw = rawFromQt(packed);
        for (std::uint32_t change = 0; change <= random() % 3; ++change) {
            const qsizetype at = qsizetype(random() % std::uint32_t(raw.size()));
            raw[at] = char(std::uint8_t(raw[at]) ^ (1U << (random() % 8)));
        }
        const Inflated result = inflate(raw, 5000);
        QVERIFY(result.bytes.size() <= 5000);
        QVERIFY(result.used <= raw.size());
        if (result.status != InflateStatus::Done)
            continue;
        ++accepted;
        // What we take, zlib must take too, and give the same bytes.
        const QByteArray again = fourBytes(quint32(result.bytes.size())) + "\x78\x9c" +
                                 raw.first(result.used) + fourBytes(adler32(result.bytes));
        QVERIFY(qUncompress(again) == result.bytes);
    }
    QVERIFY2(accepted > 500, qPrintable(QString::number(accepted)));
}

void TestInflate::checksums() {
    // The check values that the definitions of both name.
    QCOMPARE(crc32("123456789"), 0xcbf43926U);
    QCOMPARE(crc32(""), 0U);
    QCOMPARE(crc32("6789", crc32("12345")), 0xcbf43926U);
    // a = 1 + 87 + 105 + ... = 920, b = 4582 for "Wikipedia".
    QCOMPARE(adler32("Wikipedia"), 0x11e60398U);
    QCOMPARE(adler32(""), 1U);
    QCOMPARE(adler32("pedia", adler32("Wiki")), 0x11e60398U);
    // The sums must not overflow on the largest bytes.
    const QByteArray high(1'000'000, '\xff');
    QCOMPARE(adler32(high), bigEndian(qCompress(high, 1).last(4)));
}

void TestInflate::storedBetweenOthers() {
    // A stored block starts on the next byte, but the reader has already looked further.
    // The bits skipped are ones here, and bytes follow the end.
    for (int letters = 0; letters < 20; ++letters) {
        BitWriter bits;
        bits.number(0, 1).number(1, 2);
        for (int i = 0; i < letters; ++i)
            bits.code("111001000"); // 200, nine bits, so every bit position comes up
        bits.code("0000000").number(0, 1).number(0, 2);
        const int filled = (3 + 9 * letters + 7 + 3) % 8;
        bits.number(0xff, filled == 0 ? 0 : 8 - filled);
        bits.number(3, 16).number(0xfffc, 16).number('x', 8).number('y', 8).number('z', 8);
        bits.number(1, 1).number(1, 2).code("10010001").code("0000000");
        const QByteArray raw = bits.bytes();
        const Inflated result = inflate(raw + "following bytes", kPlenty);
        QCOMPARE(result.status, InflateStatus::Done);
        QCOMPARE(result.bytes, QByteArray(letters, char(200)) + "xyza");
        QCOMPARE(result.used, raw.size());
    }
}

void TestInflate::farthestDistance() {
    // Distance 32768 is symbol 29 (11101) with 13 extra bits, all ones. zlib never writes
    // it. It may reach the very first byte, but not the one before.
    for (const int size : {32767, 32768, 32769}) {
        QByteArray data(size, 'a');
        data[size - 32767] = 'c';
        if (size >= 32768)
            data[size - 32768] = 'b';
        BitWriter bits;
        bits.number(0, 1).number(0, 2).number(0, 5);
        bits.number(std::uint32_t(size), 16).number(std::uint32_t(size) ^ 0xffff, 16);
        for (const char byte : data)
            bits.number(std::uint8_t(byte), 8);
        bits.number(1, 1).number(1, 2);
        bits.code("0000001").code("11101").number(0x1fff, 13).code("0000000");
        const Inflated result = inflate(bits.bytes(), kPlenty);
        QCOMPARE(result.status, size < 32768 ? InflateStatus::Invalid : InflateStatus::Done);
        QVERIFY(result.bytes == (size < 32768 ? data : data + "bca"));
    }
}

void TestInflate::repeatedLengthAcrossTheLists() {
    // 2 bits for 'x', the end, 257, 258 and four distances. A symbol 16 begins in the first
    // list, or exactly where the second starts, and gives all lengths from there on. zlib
    // never writes either.
    for (const int single : {0, 1, 2}) {
        BitWriter bits;
        bits.number(1, 1).number(2, 2);
        lengthCode(bits, 259, 4);
        zeros(bits, 'x');
        lengthSymbol(bits, 2);
        zeros(bits, 256 - 'x' - 1);
        lengthSymbol(bits, 2);
        for (int i = 0; i < single; ++i)
            lengthSymbol(bits, 2);
        lengthSymbol(bits, 16);
        bits.number(std::uint32_t(6 - single - 3), 2);
        // x 00, end 01, length 3 10, length 4 11. Distance 3 is 10, distance 4 is 11.
        bits.code("00").code("00").code("00").code("10").code("10").code("11").code("11");
        const Inflated result = inflate(bits.code("01").bytes(), kPlenty);
        QCOMPARE(result.status, InflateStatus::Done);
        QCOMPARE(result.bytes, QByteArray(10, 'x'));
    }
}

void TestInflate::longDistanceCode() {
    // Distances 0 to 15 with 1 to 15 bits, the last two with 15. Distance symbol 14 is
    // 129 + 6 extra bits, symbol 15 is 193 + 6.
    BitWriter bits;
    bits.number(1, 1).number(2, 2);
    lengthCode(bits, 258, 16);
    zeros(bits, 'x');
    lengthSymbol(bits, 2);
    lengthSymbol(bits, 2);
    zeros(bits, 256 - 'x' - 2);
    lengthSymbol(bits, 2);
    lengthSymbol(bits, 2);
    for (int length = 1; length <= 15; ++length)
        lengthSymbol(bits, length);
    lengthSymbol(bits, 15);
    // x 00, y 01, end 10, length 3 11.
    bits.code("01");
    for (int i = 0; i < 199; ++i)
        bits.code("00");
    bits.code("11").code("111111111111111").number(7, 6);  // 200 back: yxx
    bits.code("11").code("111111111111110").number(63, 6); // 192 back: xxx
    bits.code("10");
    const Inflated result = inflate(bits.bytes(), kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.bytes, 'y' + QByteArray(199, 'x') + "yxxxxx");
}

void TestInflate::truncatedKeepsAllThatWasRead() {
    // Every whole symbol before the cut must be there, not just some beginning.
    BitWriter bits;
    bits.number(1, 1).number(1, 2);
    for (int i = 0; i < 100; ++i)
        bits.code("10010001"); // 'a'
    const QByteArray raw = bits.bytes();
    for (qsizetype size = 1; size < raw.size(); ++size) {
        const Inflated result = inflate(QByteArrayView(raw).first(size), kPlenty);
        QCOMPARE(result.status, InflateStatus::Truncated);
        QCOMPARE(result.bytes.size(), (size * 8 - 3) / 8);
    }
    const Inflated stored = inflate(QByteArrayView("\x01\x05\x00\xfa\xff"
                                                   "abc",
                                                   8),
                                    kPlenty);
    QCOMPARE(stored.status, InflateStatus::Truncated);
    QCOMPARE(stored.bytes, QByteArray("abc"));
}

void TestInflate::wrongLastBitIsInvalid() {
    // As "distance code that does not exist", but with nothing after the wrong bit. No
    // further input could make this valid.
    BitWriter bits;
    bits.number(1, 1).number(2, 2);
    lengthCode(bits, 258, 1);
    zeros(bits, 'x');
    lengthSymbol(bits, 1);
    zeros(bits, 256 - 'x' - 1);
    lengthSymbol(bits, 2);
    lengthSymbol(bits, 2);
    lengthSymbol(bits, 1);
    bits.code("0").code("11").code("1");
    QEXPECT_FAIL("", "Reported in the review of 06fd26d: gives Truncated", Continue);
    QCOMPARE(inflate(bits.bytes(), kPlenty).status, InflateStatus::Invalid);
}

void TestInflate::capacity() {
    // The header promises about twice the size. One byte more than a power of two, all
    // literals, is the worst case.
    constexpr qsizetype size = (1 << 20) + 1;
    BitWriter bits;
    bits.number(1, 1).number(1, 2);
    for (qsizetype i = 0; i < size; ++i)
        bits.code("10010001");
    bits.code("0000000");
    const Inflated result = inflate(bits.bytes(), kPlenty);
    QCOMPARE(result.status, InflateStatus::Done);
    QCOMPARE(result.bytes.size(), size);
    QEXPECT_FAIL("", "Reported in the review of 06fd26d: four times the size", Continue);
    QVERIFY(result.bytes.capacity() < 2 * size + size / 4);
}

HOBEL_TEST_MAIN(TestInflate)
#include "tst_inflate.moc"
