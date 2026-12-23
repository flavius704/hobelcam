// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_filters.h"
#include "io/pdf_objects.h"
#include "support/test_main.h"

#include <QTest>

#include <cstdlib>
#include <random>

using namespace hobel::io::pdf;
using namespace Qt::StringLiterals;

namespace {

// Texts in quotes, with what is no letter as "\x0a", so that nothing is lost.
QString plain(const QByteArray& text) {
    QString result;
    for (const char c : text) {
        const auto code = static_cast<unsigned char>(c);
        if (code < 0x20 || code > 0x7e)
            result += u"\\x%1"_s.arg(code, 2, 16, QLatin1Char('0'));
        else
            result += QLatin1Char(c);
    }
    return result;
}

QString shown(const Value& value) {
    if (value.isNull())
        return u"null"_s;
    if (const auto number = value.number())
        return QString::number(*number, 'g', 12);
    if (const auto boolean = value.boolean())
        return *boolean ? u"true"_s : u"false"_s;
    if (const QByteArray* const text = value.string())
        return u'(' + plain(*text) + u')';
    if (const Reference* const to = value.reference())
        return u"%1:%2"_s.arg(to->number).arg(to->generation);
    if (const Array* const all = value.array()) {
        QStringList parts;
        for (const Value& each : *all)
            parts << shown(each);
        return u'[' + parts.join(u' ') + u']';
    }
    if (const Dictionary* const all = value.dictionary()) {
        QStringList parts;
        for (const auto& [key, each] : *all)
            parts << u'/' + plain(key) + u' ' + shown(each);
        return u"<<"_s + parts.join(u' ') + u">>"_s;
    }
    if (!value.word().isEmpty())
        return plain(value.word());
    return u'/' + plain(value.name());
}

// All that is in the bytes, one after another.
QString all(QByteArrayView bytes, Lexer::References references = Lexer::References::Read) {
    Lexer lexer(bytes, references);
    QStringList parts;
    while (const auto value = lexer.next())
        parts << shown(*value);
    return parts.join(u' ');
}

QByteArray flate(const QByteArray& bytes) {
    return qCompress(bytes).sliced(4); // without the length Qt puts in front
}

// "whole", "damaged" or "too large", and the bytes.
QString shown(const Unpacked& unpacked) {
    return (unpacked.isTooLarge ? u"too large "_s
            : unpacked.isWhole  ? u"whole "_s
                                : u"damaged "_s) +
           plain(unpacked.bytes);
}

constexpr qsizetype kEnough = 1 << 20;

QByteArray randomBytes(std::mt19937& random, int size, unsigned different = 256) {
    QByteArray bytes;
    for (int i = 0; i < size; ++i)
        bytes += static_cast<char>(random() % different);
    return bytes;
}

// Packs as the specification says (7.4.4), with codes as long as the table needs them.
QByteArray lzw(const QByteArray& bytes, bool early) {
    QByteArray packed;
    unsigned waiting = 0;
    int bits = 0;
    int width = 9;
    const auto put = [&](int code) {
        waiting = (waiting << width) | static_cast<unsigned>(code);
        for (bits += width; bits >= 8; bits -= 8)
            packed += static_cast<char>((waiting >> (bits - 8)) & 0xffU);
    };
    QHash<QByteArray, int> table;
    const auto clear = [&] {
        put(256);
        table.clear();
        for (int i = 0; i < 256; ++i)
            table.insert(QByteArray(1, static_cast<char>(i)), i);
        width = 9;
    };
    clear();
    int next = 258;
    QByteArray now;
    for (const char c : bytes) {
        if (table.contains(now + c)) {
            now += c;
            continue;
        }
        put(table.value(now));
        table.insert(now + c, next++);
        // The reader is one entry behind.
        const int reached = next - 1 + (early ? 1 : 0);
        width = reached >= 2048 ? 12 : reached >= 1024 ? 11 : reached >= 512 ? 10 : 9;
        if (next == 4095) {
            clear();
            next = 258;
        }
        now = QByteArray(1, c);
    }
    if (!now.isEmpty()) {
        put(table.value(now));
        const int reached = next + (early ? 1 : 0);
        width = reached >= 2048 ? 12 : reached >= 1024 ? 11 : reached >= 512 ? 10 : 9;
    }
    put(257);
    if (bits > 0)
        packed += static_cast<char>((waiting << (8 - bits)) & 0xffU);
    return packed;
}

// Row by row with the filter each is to have, as the PNG specification says (9.2 to 9.4).
QByteArray png(const QByteArray& bytes, int row, int pixel, const std::vector<int>& kinds) {
    QByteArray packed;
    for (int at = 0, line = 0; at < bytes.size(); at += row, ++line) {
        const int kind = kinds[static_cast<std::size_t>(line) % kinds.size()];
        packed += static_cast<char>(kind);
        for (int i = 0; i < row && at + i < bytes.size(); ++i) {
            const auto value = [&](int up, int left) {
                return line < up || i < left * pixel
                           ? 0
                           : int(static_cast<unsigned char>(
                                 bytes[at + i - up * row - left * pixel]));
            };
            const int a = value(0, 1);
            const int b = value(1, 0);
            const int c = line < 1 || i < pixel ? 0 : value(1, 1);
            int from = 0;
            if (kind == 1) {
                from = a;
            } else if (kind == 2) {
                from = b;
            } else if (kind == 3) {
                from = (a + b) / 2;
            } else if (kind == 4) {
                const int p = a + b - c;
                const int pa = std::abs(p - a);
                const int pb = std::abs(p - b);
                const int pc = std::abs(p - c);
                from = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            packed += static_cast<char>((value(0, 0) - from) & 0xff);
        }
    }
    return packed;
}

} // namespace

class TestPdfParts : public QObject {
    Q_OBJECT
private slots:
    void objects_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char* name, const QByteArray& bytes, const char* expected) {
            QTest::newRow(name) << bytes << QString::fromLatin1(expected);
        };
        row("nothing", "", "");
        row("only space", " \t\r\n\f" + QByteArray(1, '\0'), "");
        row("whole numbers", "0 12 +7 -9 007", "0 12 7 -9 7");
        row("points", ".5 -.5 +.25 4. -4. 1.50", "0.5 -0.5 0.25 4 -4 1.5");
        row("signs", "--5 +-5 -+5", "-5 -5 -5");
        row("a sign inside", "1.2-3 7-", "1.2 7");
        row("not a number", "1x 1.2.3 1e5 - . -. +", "0 0 0 0 0 0 0");
        row("words", "true false null obj f* T' \"", "true false null obj f* T' \"");
        row("side by side", "1[2]/a/b(c)<64>true", "1 [2] /a /b (c) (d) true");
        row("comments", "1 % 2 (\n3 % 4\r5 %", "1 3 5");

        row("text", "(abc) () (a b  c)", "(abc) () (a b  c)");
        row("brackets in a text", "(a(b(c))d) (\\() (\\))", "(a(b(c))d) (() ())");
        row("a comment in a text", "(a % b)", "(a % b)");
        row("escapes", "(\\n\\r\\t\\b\\f\\\\\\q)", "(\\x0a\\x0d\\x09\\x08\\x0c\\q)");
        row("octal", "(\\101\\7b\\0538\\18)", "(A\\x07b+8\\x018)");
        row("octal, too large", "(\\501)", "(A)");
        row("no octal", "(\\8)", "(8)");
        row("the line goes on", "(a\\\nb\\\rc\\\r\nd)", "(abcd)");
        row("the line ends", "(a\nb)", "(a\\x0ab)");
        row("open text", "(abc", "(abc)");
        row("open text after a mark", "(abc\\", "(abc\\)");

        row("hexadecimal", "<48656C6c6f> <>", "(Hello) ()");
        row("hexadecimal with space", "<48 65\n6c>", "(Hel)");
        row("odd hexadecimal", "<484>", "(H@)");
        row("strange hexadecimal", "<4x8>", "(H)");
        row("open hexadecimal", "<48", "(H)");

        row("names", "/a /A.b-c_d+1 /", "/a /A.b-c_d+1 /");
        row("codes in names", "/a#20b /#41#2f", "/a b /A/");
        row("no codes in names", "/a#g0 /a#2 /a#", "/a#g0 /a#2 /a#");

        row("array", "[1 [2 (a)] /b [] null]", "[1 [2 (a)] /b [] null]");
        row("dictionary", "<</b 1/a<</c[2]>>>>", "<</a <</c [2]>> /b 1>>");
        row("the last one counts", "<</a 1 /a 2>>", "<</a 2>>");
        row("key without a value", "<</a>> 5", "<<>> 5");
        row("value without a key", "<<1 /a 2 (b) /c 3>>", "<</a 2 /c 3>>");
        row("words in an array", "[1 what 2]", "[1 2]");
        row("open array", "[1 2", "[1 2]");
        row("open dictionary", "<</a 1", "<</a 1>>");
        row("open array in a dictionary", "<</a [1 2 >> 3", "<</a [1 2]>> 3");
        row("array until the object ends", "[1 2 endobj 3", "[1 2] endobj 3");
        row("array until the stream", "[1 2 stream 3", "[1 2] stream 3");
        row("dictionary until the object ends", "<</a 1 endobj 3", "<</a 1>> endobj 3");
        row("dictionary until the stream", "<</a 1 stream 3", "<</a 1>> stream 3");
        row("closed too often", ") > ] >> { }", "] >> { }");

        row("reference", "12 0 R", "12:0");
        row("references", "[1 0 R 2 3 R]", "[1:0 2:3]");
        row("reference over lines", "12 % a\n0\nR", "12:0");
        row("reference at the end of an array", "[12 0 R]/a", "[12:0] /a");
        row("no references", "1 0 RG 1 0 (a) 1 R -1 0 R 1.5 0 R",
            "1 0 RG 1 0 (a) 1 R -1 0 R 1.5 0 R");
        row("only numbers", "[0 0 612 792]", "[0 0 612 792]");
        row("numbers at the end", "1 0", "1 0");
        row("no number of a version", "1 1234567 R", "1 1234567 R");
    }
    void objects() {
        QFETCH(QByteArray, bytes);
        QFETCH(QString, expected);
        QCOMPARE(all(bytes), expected);
    }

    void noReferencesInContent() { QCOMPARE(all("1 0 R", Lexer::References::Unread), u"1 0 R"_s); }

    void deep() {
        // More would use up the stack.
        for (const char* const open : {"[", "<</a "}) {
            const QByteArray bytes = QByteArray(open).repeated(1'000'000);
            Lexer lexer(bytes, Lexer::References::Read);
            const auto value = lexer.next();
            QVERIFY(value);
            int depth = 0;
            const Value* inner = &*value;
            while (inner) {
                ++depth;
                const Array* const array = inner->array();
                const Dictionary* const dictionary = inner->dictionary();
                inner = array && !array->empty()             ? &array->front()
                        : dictionary && !dictionary->empty() ? &dictionary->begin()->second
                                                             : nullptr;
            }
            QVERIFY2(depth >= 32 && depth <= 100, qPrintable(QString::number(depth)));
        }
    }

    void wholeNumbers() {
        const auto integer = [](double number) { return Value{number}.integer(); };
        QCOMPARE(integer(12.0), std::optional<qint64>(12));
        QCOMPARE(integer(-3.0), std::optional<qint64>(-3));
        QVERIFY(!integer(12.5));
        QVERIFY(!integer(1e300));
        QVERIFY(!Value{true}.integer());
    }

    void inflating() {
        const QByteArray text = "some text, some text, some text";
        const QByteArray packed = flate(text);
        QCOMPARE(shown(fromFlate(packed, kEnough)), u"whole "_s + QLatin1String(text));
        // Without the two bytes in front, and with a wrong checksum.
        QCOMPARE(shown(fromFlate(packed.sliced(2), kEnough)), u"whole "_s + QLatin1String(text));
        QByteArray wrong = packed;
        wrong.back() = static_cast<char>(wrong.back() ^ 1);
        QCOMPARE(shown(fromFlate(wrong, kEnough)), u"whole "_s + QLatin1String(text));
        QCOMPARE(shown(fromFlate(packed, text.size())), u"whole "_s + QLatin1String(text));
        QCOMPARE(shown(fromFlate(packed, 4)), u"too large some"_s);
        const Unpacked half = fromFlate(packed.first(8), kEnough);
        QVERIFY(!half.isWhole && !half.isTooLarge);
        QVERIFY(text.startsWith(half.bytes));
        QCOMPARE(shown(fromFlate("", kEnough)), u"damaged "_s);
    }

    void lzwCodes() {
        // The example of the specification (7.4.4.2).
        const QByteArray packed = QByteArray::fromHex("800b6050220c0c8501");
        QCOMPARE(shown(fromLzw(packed, true, kEnough)), u"whole -----A---B"_s);
        QCOMPARE(shown(fromLzw(packed, true, 10)), u"whole -----A---B"_s);
        QCOMPARE(shown(fromLzw(packed, true, 9)), u"too large -----A---"_s);
        QCOMPARE(shown(fromLzw(packed, true, 6)), u"too large -----A"_s);
        // The end may be missing. A code for what is not there yet is damage: 256, 45, 300.
        QCOMPARE(shown(fromLzw(packed.first(8), true, kEnough)), u"whole -----A---B"_s);
        QCOMPARE(shown(fromLzw(QByteArray::fromHex("800b6580"), true, kEnough)), u"damaged -"_s);
        // The first code after the beginning cannot repeat anything: 256, 258.
        QCOMPARE(shown(fromLzw(QByteArray::fromHex("804080"), true, kEnough)), u"damaged "_s);
        QCOMPARE(shown(fromLzw("", true, kEnough)), u"whole "_s);

        // Long enough for all lengths of codes, and for starting anew.
        std::mt19937 random(20261223);
        for (const bool early : {true, false})
            for (const unsigned different : {1U, 3U, 256U})
                for (const int size : {1, 2, 250, 253, 254, 255, 256, 257, 1000, 2000, 30'000}) {
                    const QByteArray bytes = randomBytes(random, size, different);
                    const Unpacked again = fromLzw(lzw(bytes, early), early, kEnough);
                    QVERIFY2(again.isWhole && again.bytes == bytes,
                             qPrintable(u"%1 of %2, %3"_s.arg(size).arg(different).arg(early)));
                }
    }

    void ascii85() {
        // From Python's base64 module.
        const auto unpacked = [](const QByteArray& packed, qsizetype limit = kEnough) {
            return shown(fromAscii85(packed, limit));
        };
        QCOMPARE(unpacked("87cURD]i,\"Ebo80~>"), u"whole Hello World!"_s);
        QCOMPARE(unpacked("<~87cUR D]i,\"\nEbo80~>"), u"whole Hello World!"_s);
        QCOMPARE(unpacked("87cURD]i,\"Ebo80"), u"whole Hello World!"_s);
        QCOMPARE(unpacked("5l~>"), u"whole A"_s);
        QCOMPARE(unpacked("5sb~>"), u"whole AB"_s);
        QCOMPARE(unpacked("5sdp~>"), u"whole ABC"_s);
        QCOMPARE(unpacked("5sdq,~>"), u"whole ABCD"_s);
        QCOMPARE(unpacked("5sdq,z5l~>"), u"whole ABCD\\x00\\x00\\x00\\x00A"_s);
        QCOMPARE(unpacked("s8W-!~>"), u"whole \\xff\\xff\\xff\\xff"_s);
        QVERIFY(unpacked("s8W-\"~>").startsWith(u"damaged ")); // larger than four bytes can be
        QCOMPARE(unpacked("5sdq,{5l~>"), u"damaged ABCD"_s);
        QCOMPARE(unpacked("5sz~>"), u"damaged A"_s); // in the middle of a group
        QCOMPARE(unpacked("5sdq,5l~>", 5), u"whole ABCDA"_s);
        QCOMPARE(unpacked("5sdq,5l~>", 4), u"too large ABCD"_s);
        QCOMPARE(unpacked("5sdq,z~>", 6), u"too large ABCD\\x00\\x00"_s);
    }

    void asciiHex() {
        const auto unpacked = [](const QByteArray& packed, qsizetype limit = kEnough) {
            return shown(fromAsciiHex(packed, limit));
        };
        QCOMPARE(unpacked("41 42\n4a4B>43"), u"whole ABJK"_s);
        QCOMPARE(unpacked("4142"), u"whole AB"_s);
        QCOMPARE(unpacked("41425>"), u"whole ABP"_s);
        QCOMPARE(unpacked("41x42>"), u"damaged A"_s);
        QCOMPARE(unpacked("414243>", 3), u"whole ABC"_s);
        QCOMPARE(unpacked("414243>", 2), u"too large AB"_s);
        QCOMPARE(unpacked("41424>", 2), u"too large AB"_s);
    }

    void runLengths() {
        const auto unpacked = [](const char* packed, qsizetype limit = kEnough) {
            return shown(fromRunLength(QByteArray::fromHex(packed), limit));
        };
        QCOMPARE(unpacked("02 414243 ff 44 fd 45 80 41"), u"whole ABCDDEEEE"_s);
        QCOMPARE(unpacked("00 41"), u"whole A"_s);
        QCOMPARE(unpacked("02 4142"), u"damaged AB"_s);
        QCOMPARE(unpacked("00 41 fd"), u"damaged A"_s);
        QCOMPARE(unpacked("fd 45", 4), u"whole EEEE"_s);
        QCOMPARE(unpacked("fd 45", 3), u"too large EEE"_s);
        QCOMPARE(unpacked("81 45").size(), qsizetype(qstrlen("whole ")) + 128);
    }

    void pngRows() {
        const auto plainRows = [](const char* hex, qint64 colours, qint64 columns) {
            const Unpacked result =
                unpredicted(QByteArray::fromHex(hex), {12, colours, 8, columns});
            return QString::fromLatin1(result.bytes.toHex(' '));
        };
        // Worked out by hand.
        QCOMPARE(plainRows("00 010203", 1, 3), u"01 02 03"_s);
        QCOMPARE(plainRows("01 010203", 1, 3), u"01 03 06"_s);
        QCOMPARE(plainRows("00 010203 02 010101", 1, 3), u"01 02 03 02 03 04"_s);
        QCOMPARE(plainRows("00 010203 03 010101", 1, 3), u"01 02 03 01 02 03"_s);
        QCOMPARE(plainRows("00 0a1e14 04 010101", 1, 3), u"0a 1e 14 0b 1f 15"_s);
        QCOMPARE(plainRows("01 0102 0103", 2, 2), u"01 02 02 05"_s);
        QCOMPARE(plainRows("02 01 02 ff 02 05", 1, 1), u"01 00 05"_s);
        // The last row may be too short, or only have its filter.
        QCOMPARE(plainRows("00 010203 02 0101", 1, 3), u"01 02 03 02 03"_s);
        QCOMPARE(plainRows("00 010203 02", 1, 3), u"01 02 03"_s);

        // The kind only says that there are such rows; each has its own.
        std::mt19937 random(20261223);
        struct Shape {
            qint64 colours;
            qint64 bits;
            qint64 columns;
            int row;
            int pixel;
        };
        for (const Shape& shape :
             {Shape{1, 8, 5, 5, 1}, Shape{3, 8, 7, 21, 3}, Shape{4, 16, 3, 24, 8},
              Shape{1, 1, 13, 2, 1}, Shape{3, 4, 3, 5, 1}, Shape{1, 8, 1, 1, 1}})
            for (const std::vector<int>& kinds :
                 {std::vector{0}, {1}, {2}, {3}, {4}, {4, 3, 2, 1, 0}})
                // Few different ones, so that the three of kind 4 are often equally near.
                for (const unsigned different : {4U, 256U}) {
                    const QByteArray bytes = randomBytes(random, shape.row * 40, different);
                    const Unpacked again =
                        unpredicted(png(bytes, shape.row, shape.pixel, kinds),
                                    {15, shape.colours, shape.bits, shape.columns});
                    QVERIFY(again.isWhole);
                    QCOMPARE(again.bytes.toHex(), bytes.toHex());
                }
    }

    void otherPredictors() {
        const QByteArray bytes = QByteArray::fromHex("010203 040506");
        const auto result = [&](const Predictor& predictor) {
            const Unpacked all = unpredicted(bytes, predictor);
            return (all.isWhole ? u"whole "_s : u"damaged "_s) +
                   QString::fromLatin1(all.bytes.toHex(' '));
        };
        QCOMPARE(result({1, 0, 0, 0}), u"whole 01 02 03 04 05 06"_s);
        // Each row starts anew.
        QCOMPARE(result({2, 1, 8, 3}), u"whole 01 03 06 04 09 0f"_s);
        QCOMPARE(result({2, 3, 8, 2}), u"whole 01 02 03 05 07 09"_s);
        for (const Predictor& strange : {Predictor{3, 1, 8, 3},
                                         {2, 1, 4, 3},
                                         {2, 0, 8, 3},
                                         {2, 1, 0, 3},
                                         {2, 1, 8, 0},
                                         {2, 1, 8, -1},
                                         {12, 1, 8, qint64(1) << 60},
                                         {12, qint64(1) << 60, 8, 1}})
            QCOMPARE(result(strange), u"damaged 01 02 03 04 05 06"_s);
    }
};

HOBEL_TEST_MAIN(TestPdfParts)
#include "tst_pdf_parts.moc"
