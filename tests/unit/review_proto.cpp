// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-34, from docs/protocol.md.
#include "proto/frame.h"
#include "proto/message.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <random>

using namespace hobel::proto;
using namespace Qt::StringLiterals;

namespace {

constexpr qint64 kExact = 9007199254740991;

QByteArray header(quint32 size, int kind) {
    QByteArray bytes;
    for (int shift = 0; shift < 32; shift += 8)
        bytes += char((size >> shift) & 0xFF);
    return bytes + char(kind);
}

QByteArray call(const QByteArray& id, const QByteArray& value) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"method\":\"m\",\"params\":{\"v\":" + value +
           "}}";
}

// "" for a request that was accepted.
QString codeOf(const QByteArray& payload, std::int64_t lastId = 0) {
    const auto read = readRequest(payload, lastId);
    const auto* bad = std::get_if<BadRequest>(&read);
    return bad ? bad->error.code() : QString();
}

// The value of params.v, or undefined if the request was refused.
QJsonValue valueOf(const QByteArray& text) {
    const auto read = readRequest(call("1", text), 0);
    const auto* request = std::get_if<Request>(&read);
    return request ? request->params.value(u"v") : QJsonValue(QJsonValue::Undefined);
}

RpcError errorIn(const QByteArray& payload) {
    const auto read = readFromHost(payload);
    const auto* response = std::get_if<Response>(&read);
    const auto* error = response ? std::get_if<RpcError>(&response->outcome) : nullptr;
    return error ? *error : RpcError{};
}

QByteArray nested(int depth, char open, char close) {
    return QByteArray(depth, open) + QByteArray(depth, close);
}

// Goes through the members one by one. Qt orders names above U+FFFF differently in an object it
// read than in one put together, so neither == nor value() finds all of them.
bool same(const QJsonValue& a, const QJsonValue& b) {
    if (a.type() != b.type())
        return false;
    if (a.isArray()) {
        const QJsonArray x = a.toArray(), y = b.toArray();
        for (qsizetype i = 0; i < std::min(x.size(), y.size()); ++i)
            if (!same(x[i], y[i]))
                return false;
        return x.size() == y.size();
    }
    if (a.isObject()) {
        const QJsonObject x = a.toObject(), y = b.toObject();
        std::map<QString, QJsonValue> members;
        for (auto it = x.begin(); it != x.end(); ++it)
            members.emplace(it.key(), it.value());
        for (auto it = y.begin(); it != y.end(); ++it)
            if (const auto found = members.find(it.key());
                found == members.end() || !same(found->second, it.value()))
                return false;
        return x.size() == y.size() && members.size() == std::size_t(x.size());
    }
    return a.isString() ? a.toString() == b.toString() : a == b;
}

// JSON text and the value it stands for, in spellings that Hobel itself never writes.
class Generator {
public:
    explicit Generator(unsigned seed) : m_random(seed) {}

    std::pair<QByteArray, QJsonValue> value(int depth) {
        switch (pick(depth > 5 ? 4 : 6)) {
        case 0: {
            const bool yes = pick(2);
            return {yes ? "true" : "false", yes};
        }
        case 1:
            return {"null", QJsonValue::Null};
        case 2: {
            const QString text = characters(pick(8));
            return {spelled(text), text};
        }
        case 3:
            return number();
        case 4: {
            QByteArray text = "[" + space();
            QJsonArray array;
            for (int i = 0, n = pick(5); i < n; ++i) {
                const auto [part, item] = value(depth + 1);
                text += (i ? "," + space() : QByteArray()) + part + space();
                array.append(item);
            }
            return {text + "]", array};
        }
        default: {
            QByteArray text = "{" + space();
            QJsonObject object;
            for (int i = 0, n = pick(5); i < n; ++i) {
                const QString name = characters(pick(4)) + QString::number(i);
                const auto [part, item] = value(depth + 1);
                text += (i ? "," + space() : QByteArray()) + spelled(name) + space() + ":" +
                        space() + part + space();
                object.insert(name, item);
            }
            return {text + "}", object};
        }
        }
    }

private:
    int pick(int below) { return int(m_random() % unsigned(below)); }

    QByteArray space() {
        QByteArray text;
        while (pick(4) == 0)
            text += " \t\r\n"[pick(4)];
        return text;
    }

    QString characters(int count) {
        static constexpr char32_t kSome[] = {0,       0x1F,    ' ',     '"',    '\\',   '/',
                                             'a',     0x7F,    0x80,    0x7FF,  0x800,  0x2028,
                                             0xD7FF,  0xE000,  0xFEFF,  0xFFFD, 0xFFFE, 0xFFFF,
                                             0x10000, 0x1FAB5, 0x10FFFF};
        QString text;
        for (int i = 0; i < count; ++i)
            text += QChar::fromUcs4(kSome[pick(int(std::size(kSome)))]);
        return text;
    }

    QByteArray spelled(const QString& text) {
        QByteArray out = "\"";
        for (qsizetype i = 0; i < text.size(); ++i) {
            const char16_t unit = text[i].unicode();
            const bool pair = text[i].isHighSurrogate();
            if (unit < 0x20 || unit == u'"' || unit == u'\\' || pick(3) == 0) {
                for (int k = 0; k <= int(pair); ++k) {
                    QByteArray digits = QByteArray::number(text[i + k].unicode(), 16);
                    out += "\\u" + (pick(2) ? digits.toUpper() : digits).rightJustified(4, '0');
                }
            } else {
                out += QStringView(text).sliced(i, pair ? 2 : 1).toUtf8();
            }
            i += pair;
        }
        return out + "\"";
    }

    std::pair<QByteArray, QJsonValue> number() {
        double value = 0;
        do
            value = std::bit_cast<double>((quint64(m_random()) << 32) | m_random());
        while (!std::isfinite(value) || value == 0.0);
        if (pick(2))
            value = pick(2000001) - 1000000;
        char buffer[64];
        const auto end =
            std::to_chars(buffer, buffer + 64, value, std::chars_format::scientific, 16 + pick(20));
        QByteArray text(buffer, end.ptr - buffer);
        return {pick(2) ? text.toUpper() : text, value};
    }

    std::mt19937 m_random;
};

} // namespace

class ReviewProto : public QObject {
    Q_OBJECT

private slots:
    // One byte too many in the header is seen with the fifth byte, before any payload.
    void frameLimits_data() {
        QTest::addColumn<quint32>("size");
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("host");
        QTest::addColumn<bool>("good");
        const quint32 message = 8388608, chunk = 1048576;
        QTest::newRow("message 0") << 0U << 1 << true << false;
        QTest::newRow("message 1") << 1U << 1 << true << true;
        QTest::newRow("message max") << message << 1 << true << true;
        QTest::newRow("message max+1") << message + 1 << 1 << true << false;
        QTest::newRow("message max to client") << message << 1 << false << true;
        QTest::newRow("message max+1 to client") << message + 1 << 1 << false << false;
        QTest::newRow("sign bit") << 0x80000000U << 1 << true << false;
        QTest::newRow("sign bit and 2") << 0x80000002U << 1 << true << false;
        QTest::newRow("all bits") << 0xFFFFFFFFU << 1 << true << false;
        QTest::newRow("big endian 2") << 0x02000000U << 1 << true << false;
        QTest::newRow("chunk 0") << 0U << 2 << false << false;
        QTest::newRow("chunk 1") << 1U << 2 << false << true;
        QTest::newRow("chunk max") << chunk << 2 << false << true;
        QTest::newRow("chunk max+1") << chunk + 1 << 2 << false << false;
        QTest::newRow("chunk to host") << 1U << 2 << true << false;
        QTest::newRow("kind 0") << 1U << 0 << false << false;
        QTest::newRow("kind 3") << 1U << 3 << false << false;
        QTest::newRow("kind 129") << 1U << 129 << false << false;
    }
    void frameLimits() {
        QFETCH(const quint32, size);
        QFETCH(const int, kind);
        QFETCH(const bool, host);
        QFETCH(const bool, good);
        FrameReader reader(host ? FrameReader::End::Host : FrameReader::End::Client);
        const QByteArray head = header(size, kind);
        for (qsizetype i = 0; i < head.size(); ++i) {
            QVERIFY(reader.problem().isEmpty());
            QByteArrayView byte = QByteArrayView(head).sliced(i, 1);
            QVERIFY(!reader.read(byte));
            QVERIFY(byte.isEmpty());
        }
        QCOMPARE(reader.problem().isEmpty(), good);
        if (!good)
            return;
        // The frame comes with its last byte, and the bytes after it are left alone.
        QByteArray body(qsizetype(size), 'b');
        body.front() = 'a';
        body.back() = 'c';
        QByteArrayView most = QByteArrayView(body).chopped(1);
        QVERIFY(!reader.read(most));
        QVERIFY(reader.isPartial());
        const QByteArray last = body.last(1) + "next";
        QByteArrayView rest = last;
        const auto frame = reader.read(rest);
        QVERIFY(frame);
        QCOMPARE(int(frame->kind), kind);
        QVERIFY(frame->payload == body);
        QCOMPARE(rest.toByteArray(), "next");
        QVERIFY(!reader.isPartial());
        QVERIFY(reader.problem().isEmpty());
    }

    void frameByteByByte() {
        QByteArray stream;
        for (int size = 1; size < 300; ++size)
            stream += *frameBytes(FrameKind::Message, QByteArray(size, char(size)));
        FrameReader reader(FrameReader::End::Host);
        int next = 1;
        for (const char& c : std::as_const(stream)) {
            QByteArrayView byte(&c, 1);
            if (const auto frame = reader.read(byte)) {
                QCOMPARE(frame->payload, QByteArray(next, char(next)));
                ++next;
            }
            QVERIFY(byte.isEmpty());
        }
        QCOMPARE(next, 300);
        QByteArrayView nothing;
        QVERIFY(!reader.read(nothing));
        QVERIFY(!reader.isPartial());
    }

    void ids_data() {
        QTest::addColumn<QByteArray>("id");
        QTest::addColumn<qint64>("last");
        QTest::addColumn<bool>("good");
        QTest::addColumn<QString>("code");
        const QString invalid = u"invalid_request"_s, parse = u"parse_error"_s;
        QTest::newRow("first") << QByteArray("1") << qint64(0) << true << QString();
        QTest::newRow("same") << QByteArray("1") << qint64(1) << false << invalid;
        QTest::newRow("gap") << QByteArray("7") << qint64(1) << true << QString();
        QTest::newRow("largest") << QByteArray("9007199254740991") << kExact - 1 << true
                                 << QString();
        QTest::newRow("exhausted") << QByteArray("9007199254740991") << kExact << false << invalid;
        QTest::newRow("2^53") << QByteArray("9007199254740992") << qint64(0) << false << parse;
        QTest::newRow("2^64+1") << QByteArray("18446744073709551617") << qint64(0) << false
                                << parse;
        QTest::newRow("1.0") << QByteArray("1.0") << qint64(0) << false << invalid;
        QTest::newRow("1e0") << QByteArray("1e0") << qint64(0) << false << invalid;
        QTest::newRow("-0") << QByteArray("-0") << qint64(0) << false << invalid;
        QTest::newRow("01") << QByteArray("01") << qint64(0) << false << parse;
        QTest::newRow("+1") << QByteArray("+1") << qint64(0) << false << parse;
        QTest::newRow("true") << QByteArray("true") << qint64(0) << false << invalid;
        QTest::newRow("[1]") << QByteArray("[1]") << qint64(0) << false << invalid;
    }
    void ids() {
        QFETCH(const QByteArray, id);
        QFETCH(const qint64, last);
        QFETCH(const bool, good);
        QFETCH(const QString, code);
        const auto read = readRequest(call(id, "0"), last);
        QCOMPARE(std::holds_alternative<Request>(read), good);
        if (good) {
            QCOMPARE(QByteArray::number(qint64(std::get<Request>(read).id)), id);
            return;
        }
        const auto& bad = std::get<BadRequest>(read);
        QCOMPARE(bad.error.code(), code);
        QVERIFY(!bad.id);
        QVERIFY(bad.error.closes());
        QVERIFY(errorPayload(bad.id, bad.error, std::nullopt).contains("\"id\":null"));
    }

    void numbers() {
        // Integers are those without a point or an exponent.
        QCOMPARE(valueOf("9007199254740991").toInteger(), kExact);
        QCOMPARE(valueOf("-9007199254740991").toInteger(), -kExact);
        for (const char* text : {"9007199254740992", "-9007199254740992", "9223372036854775808",
                                 "18446744073709551616", "100000000000000000000000000000"})
            QCOMPARE(codeOf(call("1", text)), u"parse_error"_s);
        // Reals may be larger, in any spelling.
        for (const char* text : {"9007199254740992.0", "9007199254740992e0", "9007199254740992E+0",
                                 "9.007199254740992e15", "90071992547409920E-1"})
            QCOMPARE(valueOf(text).toDouble(), 9007199254740992.0);
        for (const char* text : {"100.0", "1e2", "1E2", "1e+2", "1E+02", "1000e-1", "0.1e3"})
            QCOMPARE(valueOf(text).toDouble(), 100.0);
        for (const char* text : {"0", "-0", "0.0", "-0.0", "0e0", "0e-999", "0E+999", "0.000e5"}) {
            QVERIFY(valueOf(text).isDouble());
            QCOMPARE(valueOf(text).toDouble(), 0.0);
        }
        QCOMPARE(valueOf("1.7976931348623157e308").toDouble(), std::numeric_limits<double>::max());
        QCOMPARE(valueOf("4.9e-324").toDouble(), std::numeric_limits<double>::denorm_min());
        QCOMPARE(valueOf("2.2250738585072011e-308").toDouble(), 2.2250738585072011e-308);
        for (const char* text : {"1.7976931348623159e308", "1e309", "-1e309", "1e-400",
                                 "1e99999999999999999999", "1e-99999999999999999999"})
            QCOMPARE(codeOf(call("1", text)), u"parse_error"_s);
        for (const char* text : {"1.", ".5", "-", "-.5", "1e", "1e+", "1.e1", "00", "-01", "0x10",
                                 "1_000", "1,5", "Infinity", "-Infinity", "nan", "1f", "1 2"})
            QCOMPARE(codeOf(call("1", text)), u"parse_error"_s);
    }

    void badText_data() {
        QTest::addColumn<QByteArray>("value");
        int count = 0;
        for (const QByteArray& value :
             {QByteArray("\"\xC0\x80\""),     // overlong
              QByteArray("\"\xE0\x80\xAF\""), // overlong
              QByteArray("\"\xED\xA0\x80\""), // a surrogate
              QByteArray("\"\xED\xA0\xBD\xED\xB8\x80\""),
              QByteArray("\"\xF4\x90\x80\x80\""), // above U+10FFFF
              QByteArray("\"\xF5\x80\x80\x80\""), QByteArray("\"\x80\""),
              QByteArray("\"\xE2\x82\""),        // cut off by the quote
              QByteArray("\"\xE2\x82\\u0041\""), // and by an escape
              QByteArray(R"("\udc00")"), QByteArray(R"("\ud800\ud800")"),
              QByteArray(R"("\ud800x")"), QByteArray(R"("\ud800\n")"), QByteArray(R"("\ud800\u")"),
              QByteArray(R"("\udc00\ud800")"), QByteArray(R"("\u12G4")"), QByteArray(R"("\u 123")"),
              QByteArray(R"("\u-123")"), QByteArray(R"("\U0041")"), QByteArray(R"("\x41")"),
              QByteArray("\"\\'\""), QByteArray("\"a\tb\""), QByteArray("\"a\nb\""),
              QByteArray("\"a\0b\"", 5), QByteArray("\0", 1), QByteArray("'a'"), QByteArray("True"),
              QByteArray("nul"), QByteArray("truefalse"), QByteArray("[1,]"), QByteArray("[,1]"),
              QByteArray("[1 2]"), QByteArray("[}"), QByteArray("{\"a\":1,}"),
              QByteArray("{\"a\"}"), QByteArray("{a:1}"), QByteArray("{1:1}"), QByteArray("1/**/"),
              QByteArray("\xC2\xA0"
                         "1"),
              QByteArray("\xEF\xBB\xBF"
                         "1"),
              QByteArray("\v1"),
              // The same name, spelled differently, and deeper down.
              QByteArray(R"([{"é":1,"\u00e9":2}])"), QByteArray(R"({"/":1,"\/":2})"),
              QByteArray(R"({"a":{"🪵":1,"b":0,"\ud83e\udeb5":2}})"), QByteArray(R"({"":1,"":2})")})
            QTest::newRow(qPrintable(QString::number(++count))) << value;
    }
    void badText() {
        QFETCH(const QByteArray, value);
        const auto read = readRequest(call("1", value), 0);
        const auto* bad = std::get_if<BadRequest>(&read);
        QVERIFY(bad);
        QCOMPARE(bad->error.number, -32700);
        QVERIFY(!bad->id);
        // The reply says the same whatever was in the text.
        QCOMPARE(errorIn(errorPayload(bad->id, bad->error, 3)).number, -32700);
        QVERIFY(std::holds_alternative<BadMessage>(
            readFromHost(R"({"jsonrpc":"2.0","id":1,"result":{"v":)" + value + "}}")));
    }

    void duplicatesInTheEnvelope() {
        QCOMPARE(codeOf(R"({"jsonrpc":"2.0","id":1,"method":"a","\u0069d":2})"), u"parse_error"_s);
        QCOMPARE(codeOf(R"({"jsonrpc":"2.0","id":1,"method":"a","method":"a"})"), u"parse_error"_s);
        // Names differ by case, and escapes make no difference.
        QCOMPARE(codeOf(R"({"jsonrpc":"2.0","id":1,"method":"a","ID":2})"), u"invalid_request"_s);
        QCOMPARE(codeOf(R"({"jsonrpc":"2\u002e0","\u0069d":1,"method":"a"})"), QString());
    }

    // The message and params are two of the 64.
    void nesting() {
        for (const auto& [open, close] : {std::pair{'[', ']'}}) {
            QCOMPARE(codeOf(call("1", nested(62, open, close))), QString());
            QCOMPARE(codeOf(call("1", nested(63, open, close))), u"parse_error"_s);
        }
        const auto objects = [](int depth) {
            return QByteArray("{\"a\":").repeated(depth) + "0" + QByteArray(depth, '}');
        };
        QCOMPARE(codeOf(call("1", objects(62))), QString());
        QCOMPARE(codeOf(call("1", objects(63))), u"parse_error"_s);
        // Side by side does not count, and hostile depth does not use up the stack.
        QCOMPARE(codeOf(call("1", "[" + QByteArray("[],").repeated(1000) + "[]]")), QString());
        QCOMPARE(codeOf(QByteArray(int(kLargestMessage), '[')), u"parse_error"_s);
        QCOMPARE(codeOf(QByteArray("{\"a\":").repeated(1000000)), u"parse_error"_s);

        // What is sent has the same limit as what is read.
        const auto sent = [&](int depth) {
            const auto read = readRequest(call("1", objects(depth)), 0);
            QJsonObject params = std::get<Request>(read).params;
            return std::pair{requestPayload({1, u"m"_s, params}),
                             requestPayload({1, u"m"_s, QJsonObject{{u"b"_s, params}}})};
        };
        const auto [fits, deeper] = sent(62);
        QVERIFY(fits);
        QCOMPARE(codeOf(*fits), QString());
        QVERIFY(!deeper);
    }

    void truncated() {
        const QByteArray good = call("1", R"([1.5e3,"a\ud83e\udeb5ė",{"b":[true,null]}])");
        QCOMPARE(codeOf(good), QString());
        for (qsizetype size = 0; size < good.size(); ++size) {
            QCOMPARE(codeOf(good.first(size)), u"parse_error"_s);
            QCOMPARE(codeOf(good.first(size) + '\0'), u"parse_error"_s);
        }
        QCOMPARE(codeOf(good + '\0'), u"parse_error"_s);
        QCOMPARE(codeOf(good + '}'), u"parse_error"_s);
        QCOMPARE(codeOf(good + good), u"parse_error"_s);
    }

    // Texts in unusual spellings mean the same after reading, and after writing and reading.
    void spellings() {
        Generator generator(134);
        for (int round = 0; round < 20000; ++round) {
            const auto [text, expected] = generator.value(0);
            const QJsonValue read = valueOf(text);
            QVERIFY2(same(read, expected), text.constData());
            const auto again = requestPayload({1, u"m"_s, QJsonObject{{u"v"_s, read}}});
            QVERIFY2(again, text.constData());
            const auto second = readRequest(*again, 0);
            QVERIFY2(std::holds_alternative<Request>(second), again->constData());
            QVERIFY2(same(std::get<Request>(second).params.value(u"v"), expected),
                     text.constData());
        }
    }

    // U+FEFF is a character like any other inside a string, first or not.
    void markInStrings() {
        const QString mark(QChar(0xFEFF));
        QCOMPARE(valueOf(R"("\ufeffOak")").toString(), mark + u"Oak"_s);
        QCOMPARE(valueOf("\"Oak\xEF\xBB\xBF\"").toString(), u"Oak"_s + mark);
        for (const QString& text :
             {mark + u"Oak"_s, mark, mark + mark, u"a\""_s + mark, u"\\\""_s + mark}) {
            const auto sent = requestPayload({1, u"m"_s, QJsonObject{{u"v"_s, text}}});
            const auto read = readRequest(*sent, 0);
            QCOMPARE(std::get<Request>(read).params.value(u"v").toString().size(), text.size());
        }
    }
    // Wherever it is: after each escape, after what looks like the end of a string, in names.
    void markAnywhere() {
        const QByteArray raw = "\xEF\xBB\xBF";
        const QString mark(QChar(0xFEFF));
        const std::pair<const char*, QString> before[] = {{"", {}},
                                                          {"\\\"", u"\""_s},
                                                          {"\\\\", u"\\"_s},
                                                          {"\\\\\\\"", u"\\\""_s},
                                                          {"\\n", u"\n"_s},
                                                          {"\\/", u"/"_s},
                                                          {"\\u0022", u"\""_s},
                                                          {"\\ufeff", mark},
                                                          {"\\ud83e\\udeb5", u"🪵"_s},
                                                          {"ė", u"ė"_s},
                                                          {"🪵", u"🪵"_s}};
        for (const auto& [text, value] : before) {
            for (const QByteArray& after :
                 {QByteArray(), QByteArray("b"), raw, QByteArray("\\n")}) {
                const QString end =
                    after == "\\n" ? u"\n"_s : QString::fromUtf8("x" + after).mid(1);
                const QString expected = value + mark + end;
                const QByteArray string = '"' + (text + raw + after) + '"';
                QCOMPARE(valueOf(string).toString(), expected);
                QCOMPARE(valueOf("[0, " + string + "]").toArray().at(1).toString(), expected);
                const QJsonObject object = valueOf('{' + string + ":1}").toObject();
                QCOMPARE(object.size(), 1);
                QCOMPARE(object.begin().key(), expected);
            }
        }
        // With and without the mark are two names.
        const QJsonObject two = valueOf("{\"" + raw + "a\":1,\"a\":2}").toObject();
        QCOMPARE(two.value(mark + u"a"_s).toInt(), 1);
        QCOMPARE(two.value(u"a"_s).toInt(), 2);
        QCOMPARE(codeOf(call("1", "{\"" + raw + "\":1,\"\\ufeff\":2}")), u"parse_error"_s);
        // Outside a string it stays an error.
        for (const QByteArray& text : {raw + "1", "\"a\"" + raw, "[\"a\"" + raw + "]"})
            QCOMPARE(codeOf(call("1", text)), u"parse_error"_s);
    }
    // The largest message of marks, each of which has to be escaped.
    void manyMarks() {
        const QByteArray part = "\"\xEF\xBB\xBF\",";
        QByteArray list = '[' + part.repeated((kLargestMessage - 100) / part.size());
        list.back() = ']';
        QBENCHMARK_ONCE {
            QCOMPARE(valueOf(list).toArray().size(), (kLargestMessage - 100) / part.size());
        }
    }
    void markInResults() {
        const QString text = QChar(0xFEFF) + u"Oak"_s;
        const auto read = readFromHost(*resultPayload(1, QJsonObject{{u"v"_s, text}}));
        const auto& result = std::get<QJsonObject>(std::get<Response>(read).outcome);
        QCOMPARE(result.value(u"v").toString(), text);
    }

    // A refused request is answered with its own error, whatever the client wrote in it.
    void repliesToUnknownMembers_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("short") << u"extra"_s;
        QTest::newRow("NUL") << QString(QChar(0));
        QTest::newRow("percent") << u"%1 %2 %L1"_s;
        QTest::newRow("100 units") << QString(98, u'a') + u"🪵"_s;
        QTest::newRow("a pair across unit 100") << QString(99, u'a') + u"🪵"_s;
        QTest::newRow("a pair after unit 100") << QString(100, u'a') + u"🪵"_s;
        QTest::newRow("only pairs") << u"🪵"_s.repeated(80);
        QTest::newRow("only pairs, odd") << u"a"_s + u"🪵"_s.repeated(80);
        QTest::newRow("long") << QString(100000, u'"');
    }
    void repliesToUnknownMembers() {
        QFETCH(const QString, name);
        QByteArray payload = *requestPayload({1, u"m"_s, {}});
        const QByteArray other = *notificationPayload(name, {}); // spells the name
        const qsizetype from = other.indexOf("\"method\":") + 9;
        payload.chop(1);
        payload += "," + other.sliced(from, other.lastIndexOf(",\"params\"") - from) + ":0}";
        const auto read = readRequest(payload, 0);
        QVERIFY(std::holds_alternative<BadRequest>(read));
        const auto& bad = std::get<BadRequest>(read);
        QCOMPARE(bad.error.number, -32600);
        const QByteArray reply = errorPayload(bad.id, bad.error, 0);
        QVERIFY(reply.contains("\"id\":1"));
        QCOMPARE(errorIn(reply).number, -32600);
    }
    void repliesToLongNamesTwice() {
        for (int before = 95; before <= 101; ++before) {
            const QByteArray name = '"' + QByteArray(before, 'a') + "🪵\":0";
            const auto read = readRequest(call("1", '{' + name + ',' + name + '}'), 0);
            const auto& bad = std::get<BadRequest>(read);
            QCOMPARE(errorIn(errorPayload(bad.id, bad.error, 0)).number, -32700);
        }
    }

    void idsOfRefusals() {
        const auto idOf = [](const QByteArray& payload) {
            const auto read = readRequest(payload, 4);
            return std::get<BadRequest>(read).id.value_or(-1);
        };
        QCOMPARE(idOf(R"({"jsonrpc":"2.0","id":5,"method":"a","params":[]})"), 5);
        QCOMPARE(idOf(R"({"jsonrpc":"2.0","id":5,"method":null})"), 5);
        QCOMPARE(idOf(R"({"jsonrpc":"2.0","id":4,"method":null})"), -1);
        QCOMPARE(idOf(R"([{"jsonrpc":"2.0","id":5,"method":"a"}])"), -1);
    }

    void errorLimits() {
        // Exactly the largest message still goes out as it is, one byte more does not.
        const RpcError empty = rpcError(u"busy"_s, {});
        const auto room = kLargestMessage - errorPayload(1, empty, 2).size();
        const QByteArray fits = errorPayload(1, rpcError(u"busy"_s, QString(room, u'x')), 2);
        QCOMPARE(fits.size(), kLargestMessage);
        QCOMPARE(errorIn(fits).number, -32002);
        const QByteArray over = errorPayload(1, rpcError(u"busy"_s, QString(room + 1, u'x')), 2);
        QCOMPARE(errorIn(over).number, -32603);
        // Nor can the details of an error break it.
        QJsonValue deep = 0;
        for (int i = 0; i < 70; ++i)
            deep = QJsonArray{deep};
        for (const QJsonValue& bad : {deep, QJsonValue(qInf()), QJsonValue(QString(QChar(0xD800)))})
            QCOMPARE(errorIn(errorPayload(1, rpcError(u"busy"_s, u"x"_s, {}, {{u"a"_s, bad}}), 2))
                         .number,
                     -32603);
        // The stable name cannot be replaced by a detail.
        const RpcError named = rpcError(u"busy"_s, u"x"_s, {}, {{u"code"_s, u"limit"_s}});
        QCOMPARE(named.code(), u"busy"_s);
        QCOMPARE(errorIn(errorPayload(1, named, 2)).number, -32002);
    }

    void fromHost() {
        // An error with id null is the answer to a request that could not be read.
        const RpcError error = rpcError(u"parse_error"_s, u"x"_s);
        const auto read = readFromHost(errorPayload(std::nullopt, error, std::nullopt));
        QVERIFY(std::holds_alternative<Response>(read));
        QVERIFY(!std::get<Response>(read).id);
        // Codes are whole numbers.
        const auto withCode = [](const QByteArray& code) {
            return readFromHost(R"({"jsonrpc":"2.0","id":1,"error":{"code":)" + code +
                                R"(,"message":"x","data":{"code":"busy","new":[1]},"new":1}})");
        };
        QVERIFY(std::holds_alternative<Response>(withCode("-32002")));
        for (const char* code : {"1.5", "null", "\"-32002\"", "1e300", "4294967297"})
            QVERIFY(std::holds_alternative<BadMessage>(withCode(code)));
    }
};

HOBEL_TEST_MAIN(ReviewProto)
#include "review_proto.moc"
