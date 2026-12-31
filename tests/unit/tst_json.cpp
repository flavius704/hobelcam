// SPDX-License-Identifier: EUPL-1.2
#include "io/json.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <limits>
#include <random>

using namespace hobel::io;
using Kind = JsonValue::Kind;

namespace {

QString str(const char* utf8) {
    return QString::fromUtf8(utf8);
}

JsonValue parsed(const QByteArray& text) {
    const ParsedJson result = parseJson(text);
    if (result.error)
        qWarning() << text.left(200) << result.error->message << *result.error->offset;
    QTest::qVerify(!result.error, "accepted", "", __FILE__, __LINE__);
    return result.root;
}

FileError errorOf(const QByteArray& text) {
    return parseJson(text).error.value_or(FileError());
}

JsonValue member(const JsonValue& object, const char* name) {
    for (const auto& [key, value] : object.members())
        if (key == str(name))
            return value;
    return {};
}

// The same value again, through the writer. Numbers are kept as they were.
void copy(const JsonValue& value, JsonWriter& to) {
    switch (value.kind()) {
    case Kind::Object:
        to.beginObject();
        for (const auto& [name, inner] : value.members()) {
            to.name(name);
            copy(inner, to);
        }
        to.endObject();
        break;
    case Kind::Array:
        to.beginArray();
        for (const JsonValue& inner : value.items())
            copy(inner, to);
        to.endArray();
        break;
    case Kind::String:
        to.string(*value.string());
        break;
    case Kind::Boolean:
        to.boolean(*value.boolean());
        break;
    case Kind::Number:
    case Kind::Null:
        to.kept(value.text());
        break;
    }
}

QByteArray copied(const JsonValue& value) {
    JsonWriter writer;
    copy(value, writer);
    return writer.take().value_or("refused");
}

QJsonValue asQt(const JsonValue& value) {
    switch (value.kind()) {
    case Kind::Object: {
        QJsonObject object;
        for (const auto& [name, inner] : value.members())
            object.insert(name, asQt(inner));
        return object;
    }
    case Kind::Array: {
        QJsonArray array;
        for (const JsonValue& inner : value.items())
            array.append(asQt(inner));
        return array;
    }
    case Kind::String:
        return *value.string();
    case Kind::Boolean:
        return *value.boolean();
    case Kind::Number:
        return value.number().value_or(0.0);
    case Kind::Null:
        break;
    }
    return QJsonValue::Null;
}

QByteArray nested(int depth) {
    return QByteArray(depth, '[') + QByteArray(depth, ']');
}

// An entry may have 8 MiB. That takes minutes with the sanitizers.
#ifdef __SANITIZE_ADDRESS__
constexpr qsizetype kLargeText = 1 << 20;
#else
constexpr qsizetype kLargeText = 8 << 20;
#endif

// Not as a raw string: moc loses the class after one with escaped quotes.
const char* const kSheet = "{\"id\":\"s1\",\"name\":\"Front \\\"A\\\" \\\\ \\/ \\b\\f\\n\\r\\t "
                           "\\u0041\\u00e9\\ud83d\\ude00 ė😀\","
                           "\"size\":[600,400.50],\"active\":\"l1\",\"layers\":[{\"id\":\"l1\","
                           "\"visible\":true,\"locked\":false}],"
                           "\"vendor\":{\"speed\":1.50E+3, \"none\":null}}";

} // namespace

class TestJson : public QObject {
    Q_OBJECT

private slots:
    void values() {
        const QByteArray text = QByteArray("\r\n ") + kSheet + "\t\n";
        const JsonValue root = parsed(text);
        QCOMPARE(root.kind(), Kind::Object);
        QCOMPARE(root.text(), QByteArrayView(kSheet));
        QCOMPARE(root.offset(), 3);

        QStringList names;
        for (const auto& [name, value] : root.members())
            names << name;
        QCOMPARE(names.join(u' '), str("id name size active layers vendor"));

        QCOMPARE(member(root, "name").string(),
                 str("Front \"A\" \\ / \b\f\n\r\t A\u00e9\U0001F600 \u0117\U0001F600"));
        const auto size = member(root, "size").items();
        QCOMPARE(size.size(), std::size_t{2});
        QCOMPARE(size[0].integer(), 600);
        QCOMPARE(size[1].number(), 400.5);
        QCOMPARE(size[1].text(), QByteArrayView("400.50"));
        QCOMPARE(size[1].offset(), text.indexOf("400.50"));
        const auto layers = member(root, "layers").items();
        QCOMPARE(layers.size(), std::size_t{1});
        QCOMPARE(member(layers[0], "visible").boolean(), true);
        QCOMPARE(member(layers[0], "locked").boolean(), false);

        // Kept values keep their spelling, spaces inside included.
        const JsonValue vendor = member(root, "vendor");
        QCOMPARE(vendor.text(), QByteArrayView(R"({"speed":1.50E+3, "none":null})"));
        QCOMPARE(member(vendor, "speed").number(), 1500.0);
        QCOMPARE(member(vendor, "none").kind(), Kind::Null);
    }

    void otherKindsGiveNothing() {
        const JsonValue root = parsed(R"([1,"1",true,null,[],{}])");
        const auto all = root.items();
        QCOMPARE(all.size(), std::size_t{6});
        for (std::size_t i = 0; i < all.size(); ++i) {
            QCOMPARE(bool(all[i].number()), i == 0);
            QCOMPARE(bool(all[i].integer()), i == 0);
            QCOMPARE(bool(all[i].string()), i == 1);
            QCOMPARE(bool(all[i].boolean()), i == 2);
            QVERIFY(all[i].items().empty() && all[i].members().empty());
        }
        QCOMPARE(root.members().size(), std::size_t{0});
        QCOMPARE(JsonValue().kind(), Kind::Null);
        QCOMPARE(JsonValue().text(), QByteArrayView("null"));
        QVERIFY(JsonValue().items().empty() && !JsonValue().number());
    }

    void escapesInEitherCase() {
        QCOMPARE(parsed(R"("\uABCD\uEF09\uabcd\uef09\uD83D\uDE00\uDbFf\udFfF")").string(),
                 str("\uabcd\uef09\uabcd\uef09\U0001F600\U0010FFFF"));
    }

    void spaceAnywhereBetween() {
        const QByteArray space = " \t\r\n";
        QByteArray text;
        for (const char* token : {"{", "\"a\"", ":", "[", "1", ",", "[", "]", ",", "{", "}", "]",
                                  ",", "\"b\"", ":", "null", "}"})
            text += space + token;
        QCOMPARE(copied(parsed(text + space)), QByteArray("{\"a\":[1,[],{}],\"b\":null}"));
    }

    void valuesOutliveTheRest() {
        JsonValue inner;
        {
            const JsonValue root = parsed(QByteArray("[[\"deep\"]") + ']');
            inner = root.items()[0].items()[0];
        }
        QCOMPARE(inner.string(), str("deep"));
        QCOMPARE(inner.text(), QByteArrayView("\"deep\""));
    }

    void numbers_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<bool>("isNumber");
        QTest::addColumn<double>("number");
        QTest::addColumn<bool>("isInteger");
        QTest::addColumn<qint64>("integer");
        const auto row = [](const char* text, std::optional<double> number,
                            std::optional<qint64> integer) {
            QTest::newRow(text) << QByteArray(text) << bool(number) << number.value_or(0)
                                << bool(integer) << integer.value_or(0);
        };
        row("0", 0.0, 0);
        row("-0", -0.0, 0);
        row("12", 12.0, 12);
        row("-7", -7.0, -7);
        row("9007199254740991", 9007199254740991.0, 9007199254740991);
        row("-9007199254740991", -9007199254740991.0, -9007199254740991);
        row("9007199254740992", 9007199254740992.0, {});
        row("99999999999999999999999999", 1e26, {});
        row("1.0", 1.0, {});
        row("1e3", 1000.0, {});
        row("0.1", 0.1, {});
        row("-2.5E-3", -0.0025, {});
        row("1e+2", 100.0, {});
        row("1e999", {}, {});
        row("-1e999", {}, {});
        row("0e999", 0.0, {});
        row("1.7976931348623157e308", std::numeric_limits<double>::max(), {});
        row("5e-324", std::numeric_limits<double>::denorm_min(), {});
        row("0.12500000000000000000000000000000000000000000000000000000000000", 0.125, {});
    }
    void numbers() {
        QFETCH(QByteArray, text);
        QFETCH(bool, isNumber);
        QFETCH(double, number);
        QFETCH(bool, isInteger);
        QFETCH(qint64, integer);
        const JsonValue value = parsed(text);
        QCOMPARE(value.kind(), Kind::Number);
        QCOMPARE(value.text(), QByteArrayView(text));
        QCOMPARE(bool(value.number()), isNumber);
        if (isNumber)
            QVERIFY(*value.number() == number);
        QCOMPARE(bool(value.integer()), isInteger);
        if (isInteger)
            QCOMPARE(*value.integer(), integer);
    }

    void refuses_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<qint64>("offset");
        const auto row = [](const char* name, const QByteArray& text, qint64 offset) {
            QTest::newRow(name) << text << offset;
        };
        row("nothing", "", 0);
        row("only space", " \n", 2);
        row("byte order mark", "\xEF\xBB\xBF{}", 0);
        row("UTF-16", QByteArray("\0{\0}", 4), 0);
        row("two values", "{} {}", 3);
        row("something after", "[1]x", 3);
        row("NUL after", QByteArray("[1]\0", 4), 3);
        row("vertical tab as space", "[\v1]", 1);
        row("no-break space",
            "[\xC2\xA0"
            "1]",
            1);
        row("comment", "[/**/1]", 1);
        row("comma at the end of an array", "[1,]", 3);
        row("comma at the end of an object", "{\"a\":1,}", 7);
        row("comma first", "[,1]", 1);
        row("no comma", "[1 2]", 3);
        row("no comma between members", "{\"a\":1 \"b\":2}", 7);
        row("array left open", "[1", 2);
        row("object left open", "{\"a\":1", 6);
        row("wrong bracket", "[1}", 2);
        row("wrong brace", "{\"a\":1]", 6);
        row("name without quotes", "{a:1}", 1);
        row("number as a name", "{1:1}", 1);
        row("no colon", "{\"a\" 1}", 5);
        row("no value", "{\"a\":}", 5);
        row("name left open", "{\"a", 1);
        row("word cut short", "tru", 0);
        row("null cut short", "[nul]", 1);
        row("capital word", "True", 0);
        row("word too long", "nullx", 4);
        row("NaN", "NaN", 0);
        row("Infinity", "[-Infinity]", 2);
        row("plus sign", "+1", 0);
        row("only a minus", "-", 1);
        row("two minus signs", "--1", 1);
        row("needless zero", "01", 1);
        row("needless zero after a minus", "-012", 2);
        row("no digit before the point", ".5", 0);
        row("no digit after the point", "5.", 2);
        row("no digit after the point, but an exponent", "5.e1", 2);
        row("decimal comma", "[1,5.]", 5);
        row("empty exponent", "1e", 2);
        row("empty signed exponent", "1e+", 3);
        row("two exponent signs", "1e+-1", 3);
        row("hexadecimal", "0x10", 1);
        row("single quotes", "'a'", 0);
        row("string left open", "[\"abc]", 1);
        row("ends in a backslash", "\"abc\\", 4);
        row("line break in a string", "\"a\nb\"", 2);
        row("tab in a string", "\"a\tb\"", 2);
        row("NUL in a string", QByteArray("\"a\0b\"", 5), 2);
        row("last control character in a string", "\"a\x1f\"", 2);
        row("unknown escape", R"("a\x41")", 2);
        row("capital U", R"("\U0041")", 1);
        row("three digits", R"("\u041")", 1);
        row("no hexadecimal digit", R"("\u00g1")", 1);
        row("letter after F", R"("\u00G1")", 1);
        row("escape cut off", "\"\\u00", 1);
        row("lone high surrogate", R"("\ud83d")", 1);
        row("lone low surrogate", R"("x\ude00")", 2);
        row("high surrogate and a letter", R"("\ud83dabcdefg")", 1);
        row("high surrogate and another escape", R"("\ud83d\n00000")", 1);
        row("two high surrogates", R"("\ud83d\ud83d")", 1);
        row("two low surrogates", R"("\ude00\ude00")", 1);
        row("high surrogate and n with four digits", R"("\ud83d\nde00")", 1);
        row("surrogates the wrong way", R"("\ude00\ud83d")", 1);
        row("half an escape after a high surrogate", R"("\ud83d\ud")", 1);
        row("Latin-1", "[\"\xE9\"]", 1);
        row("cut UTF-8", "\"\xC4\"", 0);
        row("lone second byte of UTF-8", "\"\x80\"", 0);
        row("UTF-8 broken by an escape", "\"\xC4\\u0097\"", 0);
        row("half a pair escaped, half raw", "\"\\ud83d\xED\xB8\x80\"", 1);
        row("overlong UTF-8", "\"\xC0\xAF\"", 0);
        row("surrogate in UTF-8", "\"\xED\xA0\x80\"", 0);
        row("beyond Unicode", "\"\xF4\x90\x80\x80\"", 0);
        row("the same name twice", R"({"a":1,"b":2,"a":1})", 13);
        row("the same name, escaped", R"({"name":1,"n\u0061me":2})", 10);
        row("the same name above U+FFFF", R"({"😀":1,"\ud83d\ude00":2})", 10);
        row("the same empty name", R"({"":1,"":2})", 6);
        row("the same name three times", R"({"a":1,"a":2,"a":3})", 7);
        row("the same name with a NUL", R"({"a\u0000b":1,"a\u0000b":2})", 14);
        row("the same name in other letters", R"({"\u00eF\n":1,"\u00Ef\u000A":2})", 14);
        row("the same name inside", R"([{"x":{"a":1,"a":2}}])", 13);
    }
    void refuses() {
        QFETCH(QByteArray, text);
        QFETCH(qint64, offset);
        const ParsedJson result = parseJson(text);
        QVERIFY(result.error);
        QCOMPARE(result.error->code, str("invalid_json"));
        QVERIFY(!result.error->message.isEmpty());
        QCOMPARE(result.error->offset, offset);
        QVERIFY(result.error->entry.isEmpty() && !result.error->measured);
        QCOMPARE(result.root.kind(), Kind::Null);
    }

    void namesThatDiffer() {
        // Nesting, case, normal forms and prefixes make other names.
        QCOMPARE(
            parsed(R"({"a":{"a":{"a":1}},"A":[{"a":1},{"a":2}],"aa":1,"":0})").members().size(),
            std::size_t{4});
        QCOMPARE(parsed(R"({"\u00e9":1,"e\u0301":2})").members().size(), std::size_t{2});
        QCOMPARE(parsed(R"({"a\u0000b":1,"a\u0000c":2,"a":3})").members().size(), std::size_t{3});
        const JsonValue mark = parsed("{\"\xEF\xBB\xBFx\":1,\"x\":\"\xEF\xBB\xBF\"}");
        QCOMPARE(mark.members().size(), std::size_t{2});
        QCOMPARE(member(mark, "x").string(), QString(QChar(0xFEFF)));
    }

    void limits() {
        QCOMPARE(copied(parsed(nested(64))), nested(64));
        const FileError deep = errorOf(nested(65));
        QCOMPARE(deep.code, str("limit"));
        QCOMPARE(deep.measured, 65);
        QCOMPARE(deep.allowed, 64);
        QCOMPARE(deep.offset, 64);
        QCOMPARE(errorOf(QByteArray(1'000'000, '[')).code, str("limit"));
        QByteArray objects;
        for (int i = 0; i < 64; ++i)
            objects += "{\"a\":";
        QVERIFY(!parseJson(objects + "1" + QByteArray(64, '}')).error);
        QCOMPARE(errorOf(objects + "[]" + QByteArray(64, '}')).code, str("limit"));

        QVERIFY(!parseJson("[" + QByteArray(64, '1') + "]").error);
        const FileError number = errorOf("[" + QByteArray(65, '1') + "]");
        QCOMPARE(number.code, str("limit"));
        QCOMPARE(number.measured, 65);
        QCOMPARE(number.allowed, 64);
        QCOMPARE(number.offset, 1);

        // The sign and all else in the number count too.
        QVERIFY(!parseJson("-1." + QByteArray(58, '1') + "E-9").error);
        QCOMPARE(errorOf("-1." + QByteArray(59, '1') + "E-9").measured, 65);

        const qsizetype most = 16 * 1024 * 1024;
        QCOMPARE(parsed('"' + QByteArray(most, 'x') + '"').string()->size(), most);
        const FileError string = errorOf('"' + QByteArray(most + 1, 'x') + '"');
        QCOMPARE(string.code, str("limit"));
        QCOMPARE(string.measured, most + 1);
        QCOMPARE(string.allowed, most);
        QCOMPARE(string.offset, 0);
    }

    // The most values and the most names an entry can hold.
    void largeTexts() {
        QByteArray ones = "[1";
        while (ones.size() < kLargeText - 1)
            ones += ",1";
        ones += ']';
        QCOMPARE(parsed(ones).items().size(), std::size_t(ones.size() / 2));

        QByteArray names = "{\"0\":1";
        int count = 1;
        for (; names.size() < kLargeText - 20; ++count)
            names += ",\"" + QByteArray::number(count, 36) + "\":1";
        QCOMPARE(parsed(names + '}').members().size(), std::size_t(count));
        QCOMPARE(errorOf(names + ",\"0\":1}").offset, names.size() + 1);
    }

    void writes() {
        JsonWriter writer;
        writer.beginObject().name(u"major").integer(1).name(u"text").string(
            str("\"\\/\b\n\u001f\u007f\u0117\U0001F600"));
        writer.name(u"noncharacters")
            .string(QString(QChar(0xFFFE)) + QChar(0xFFFF) + QChar(0xFFFD));
        writer.name(u"NUL").string(QString(QChar(0)));
        writer.name(u"list").beginArray().number(0.1).number(-0.0).number(1e30).number(2.0);
        writer.boolean(true).boolean(false).beginArray().endArray().beginObject().endObject();
        writer.endArray().name(u"kept").kept("1.50E+3").name(u"last").integer(-9007199254740991);
        writer.endObject();
        QCOMPARE(writer.take(),
                 QByteArray("{\"major\":1,\"text\":\"\\\"\\\\/\\u0008\\u000a\\u001f\x7Fė😀\","
                            "\"noncharacters\":\"\\ufffe\\uffff\xEF\xBF\xBD\",\"NUL\":\"\\u0000\","
                            "\"list\":[0.1,0,1e+30,2,true,false,[],{}],\"kept\":1.50E+3,"
                            "\"last\":-9007199254740991}"));
        // Taken, it starts afresh.
        writer.beginArray().integer(1).integer(2).endArray();
        QCOMPARE(writer.take(), QByteArray("[1,2]"));
    }

    void refusesToWriteWhatCannotBeRead() {
        const auto text = [](const QString& value) {
            return JsonWriter().beginArray().string(value).endArray().take();
        };
        QVERIFY(text(str("ok")));
        QVERIFY(!text(QString(QChar(0xD83D))));
        QVERIFY(!text(str("a") + QChar(0xDE00) + QChar(0xD83D)));
        QVERIFY(
            !JsonWriter().beginObject().name(QString(QChar(0xD83D))).integer(1).endObject().take());
        QVERIFY(!JsonWriter().number(std::numeric_limits<double>::infinity()).take());
        QVERIFY(!JsonWriter().number(std::numeric_limits<double>::quiet_NaN()).take());
        // A refusal is over once taken.
        JsonWriter writer;
        writer.number(std::numeric_limits<double>::infinity());
        QVERIFY(!writer.take());
        QCOMPARE(writer.integer(1).take(), QByteArray("1"));
    }

    // Every character comes back, and its spelling is the one of the format.
    void everyCharacter() {
        QString all;
        for (char32_t c = 0; c <= 0x10FFFF; ++c)
            if (!QChar::isSurrogate(c))
                all += QStringView(QChar::fromUcs4(c));
        const auto text = JsonWriter().string(all).take();
        QVERIFY(text);
        QVERIFY(*parsed(*text).string() == all);
        QCOMPARE(text->count('\\'), 32 + 2 + 2 + 1); // the backslash itself is there twice
    }

    void order() {
        const QStringList sorted{str(""),           str("A"),          str("a"),
                                 str("aa"),         str("b"),          str("\u00e9"),
                                 str("\u0117"),     str("\ud7ff"),     str("\ue000"),
                                 str("\uffff"),     str("\U00010000"), str("\U00010001"),
                                 str("\U0001F600"), str("\U0010FFFF")};
        for (const QString& a : sorted)
            for (const QString& b : sorted) {
                QCOMPARE(utf8Less(a, b), a.toUtf8() < b.toUtf8());
                QCOMPARE(utf8Less(u'x' + a, u'x' + b), a.toUtf8() < b.toUtf8());
            }
        QVERIFY(std::is_sorted(sorted.begin(), sorted.end(), utf8Less));
    }

    // Changed texts never crash. What is accepted, Qt reads as the same value, and the
    // writer writes it so that it reads the same again. What is refused, Qt refuses too, or
    // it is one of the things only we refuse.
    void damage() {
        std::mt19937 random(20261222);
        const auto pick = [&](qsizetype n) {
            return qsizetype(std::uniform_int_distribution<qint64>(0, n - 1)(random));
        };
        const QByteArray alphabet(
            "{}[]\",:\\/ \n0123456789-+.eEutfnrabl\x00\x1f\x7f\x80\xBB\xC4\xED"
            "\xEF\xF0\xFF",
            45);
        const QByteArray source = kSheet;
        int accepted = 0;
        for (int round = 0; round < 20'000; ++round) {
            QByteArray text = source;
            const qsizetype from = pick(text.size());
            if (round % 3 == 0)
                text = text.sliced(from, pick(text.size() - from) + 1);
            for (qsizetype i = pick(3) + (round % 3 != 0); i > 0; --i) {
                const qsizetype at = pick(text.size());
                const char byte = alphabet[pick(alphabet.size())];
                switch (pick(4)) {
                case 0:
                    text[at] = byte;
                    break;
                case 1:
                    text.insert(at, byte);
                    break;
                case 2:
                    text.remove(at, 1);
                    break;
                default:
                    text.insert(at, source.mid(pick(source.size()), pick(30)));
                }
                if (text.isEmpty())
                    text = "0";
            }
            // Qt's way to read a number depends on the rounding.
            const hobel::test::RoundToNearest toNearest;
            const ParsedJson result = parseJson(text);
            // Qt wants an array or object outside.
            QJsonParseError error;
            const QJsonDocument qt = QJsonDocument::fromJson('[' + text + ']', &error);
            if (result.error) {
                QVERIFY(*result.error->offset >= 0 && *result.error->offset <= text.size());
                continue;
            }
            ++accepted;
            QVERIFY2(error.error == QJsonParseError::NoError, text);
            QVERIFY2(qt.array().size() == 1 && qt.array().at(0) == asQt(result.root), text);
            const QByteArray again = copied(result.root);
            QCOMPARE(copied(parsed(again)), again);
        }
        QVERIFY2(accepted > 700, QByteArray::number(accepted));
    }
};

HOBEL_TEST_MAIN(TestJson)
#include "tst_json.moc"
