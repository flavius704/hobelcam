// SPDX-License-Identifier: EUPL-1.2
#include "json/json.h"

#include "geom/number.h"

#include <QJsonDocument>
#include <QStringDecoder>

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <string_view>

namespace hobel::strictjson {

namespace {

constexpr int kDeepest = 64;
constexpr qint64 kLongestString = qint64(16) << 20; // bytes between the quotes
constexpr qint64 kLongestNumber = 64;
constexpr qint64 kLargestInteger = 9007199254740991;

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

int hexDigit(char c) {
    if (isDigit(c))
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// The code unit of four hexadecimal digits, or -1.
int hexUnit(QByteArrayView digits) {
    if (digits.size() < 4)
        return -1;
    int unit = 0;
    for (int i = 0; i < 4; ++i) {
        const int digit = hexDigit(digits[i]);
        if (digit < 0)
            return -1;
        unit = unit * 16 + digit;
    }
    return unit;
}

// The character a one-letter escape stands for, or 0.
char simpleEscape(char letter) {
    switch (letter) {
    case '"':
    case '\\':
    case '/':
        return letter;
    case 'b':
        return '\b';
    case 'f':
        return '\f';
    case 'n':
        return '\n';
    case 'r':
        return '\r';
    case 't':
        return '\t';
    default:
        return 0;
    }
}

// Reads the content of a string the parser accepted.
QString decoded(QByteArrayView content) {
    QString result;
    result.reserve(content.size());
    qsizetype at = 0;
    while (at < content.size()) {
        qsizetype plain = content.indexOf('\\', at);
        if (plain < 0)
            plain = content.size();
        if (plain > at) {
            // A mark at the start of a string is a character like any other.
            QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom);
            result += decoder.decode(content.sliced(at, plain - at));
        }
        at = plain;
        if (at == content.size())
            break;
        if (content[at + 1] == 'u') {
            result += QChar(char16_t(hexUnit(content.sliced(at + 2))));
            at += 6;
        } else {
            result += QLatin1Char(simpleEscape(content[at + 1]));
            at += 2;
        }
    }
    return result;
}

bool isInteger(const JsonValue& number) {
    const QByteArrayView text = number.text();
    return !text.contains('.') && !text.contains('e') && !text.contains('E');
}

} // namespace

class JsonValue::Parser {
public:
    explicit Parser(QByteArray text) : m_data(std::make_shared<Data>()) {
        m_data->text = std::move(text);
        m_text = m_data->text;
    }

    std::shared_ptr<const Data> data() const { return m_data; }
    std::optional<JsonError> error() const { return m_error; }

    bool all() {
        // Offsets are kept in 32 bits. No entry of the format comes near.
        constexpr qint64 most = std::numeric_limits<std::int32_t>::max();
        if (m_text.size() > most)
            return tooMuch(0, QStringLiteral("The JSON text is too long."), m_text.size(), most);
        if (m_text.startsWith("\xEF\xBB\xBF"))
            return wrong(0, QStringLiteral("JSON must not start with a byte order mark."));
        space();
        if (!value(0))
            return false;
        space();
        return m_at == m_text.size() ||
               wrong(m_at, QStringLiteral("There is something after the end of the JSON value."));
    }

private:
    bool wrong(qsizetype at, QString message) {
        m_error = JsonError{QStringLiteral("invalid_json"), std::move(message), at};
        return false;
    }

    bool tooMuch(qsizetype at, QString message, qint64 measured, qint64 allowed) {
        m_error = JsonError{QStringLiteral("limit"), std::move(message), at, measured, allowed};
        return false;
    }

    // The next byte, or 0 at the end. A NUL in the text fits nowhere, so it needs no care.
    char peek() const { return m_at < m_text.size() ? m_text[m_at] : '\0'; }

    bool take(char c) {
        if (peek() != c || m_at == m_text.size())
            return false;
        ++m_at;
        return true;
    }

    void space() {
        while (peek() == ' ' || peek() == '\n' || peek() == '\r' || peek() == '\t')
            ++m_at;
    }

    std::size_t begin() {
        m_data->nodes.push_back({std::uint32_t(m_at), 0, 0});
        return m_data->nodes.size() - 1;
    }

    bool end(std::size_t node) {
        m_data->nodes[node].end = std::uint32_t(m_at);
        m_data->nodes[node].next = std::uint32_t(m_data->nodes.size());
        return true;
    }

    // `depth` counts the arrays and objects around the value.
    bool value(int depth) {
        const char first = peek();
        if (first == '{' || first == '[') {
            if (depth == kDeepest)
                return tooMuch(m_at, QStringLiteral("The JSON is nested too deeply."), depth + 1,
                               kDeepest);
            return first == '{' ? object(depth + 1) : array(depth + 1);
        }
        if (first == '"')
            return string();
        if (first == '-' || isDigit(first))
            return number();
        for (const char* word : {"true", "false", "null"}) {
            if (m_text.sliced(m_at).startsWith(word)) {
                const std::size_t node = begin();
                m_at += qsizetype(std::string_view(word).size());
                return end(node);
            }
        }
        return wrong(m_at, m_at == m_text.size() ? QStringLiteral("The JSON ends too early.")
                                                 : QStringLiteral("A JSON value should be here."));
    }

    bool array(int depth) {
        const std::size_t node = begin();
        ++m_at;
        space();
        if (take(']'))
            return end(node);
        for (;;) {
            if (!value(depth))
                return false;
            space();
            if (take(']'))
                return end(node);
            if (!take(','))
                return wrong(m_at, QStringLiteral("A comma or ] should be here."));
            space();
        }
    }

    bool object(int depth) {
        const std::size_t node = begin();
        ++m_at;
        space();
        if (take('}'))
            return end(node);
        for (;;) {
            if (peek() != '"')
                return wrong(m_at, QStringLiteral("The name of a member should be here."));
            if (!string())
                return false;
            space();
            if (!take(':'))
                return wrong(m_at, QStringLiteral("A colon should be here."));
            space();
            if (!value(depth))
                return false;
            space();
            if (take('}'))
                return end(node) && namesDiffer(node);
            if (!take(','))
                return wrong(m_at, QStringLiteral("A comma or } should be here."));
            space();
        }
    }

    // Names are the same if their characters are, however they are escaped.
    bool namesDiffer(std::size_t object) {
        const std::vector<Node>& nodes = m_data->nodes;
        std::deque<QByteArray> unescaped;
        std::vector<std::pair<QByteArrayView, std::uint32_t>> names;
        for (std::size_t i = object + 1; i < nodes[object].next; i = nodes[i + 1].next) {
            QByteArrayView name =
                m_text.sliced(nodes[i].begin + 1, nodes[i].end - nodes[i].begin - 2);
            if (name.contains('\\'))
                name = unescaped.emplace_back(decoded(name).toUtf8());
            names.emplace_back(name, nodes[i].begin);
        }
        std::sort(names.begin(), names.end());
        const auto same =
            std::adjacent_find(names.begin(), names.end(),
                               [](const auto& a, const auto& b) { return a.first == b.first; });
        if (same == names.end())
            return true;
        return wrong((same + 1)->second, QStringLiteral("The object has two members named \"%1\".")
                                             .arg(QString::fromUtf8(same->first.first(
                                                 std::min<qsizetype>(same->first.size(), 100)))));
    }

    bool digits() {
        const qsizetype start = m_at;
        while (isDigit(peek()))
            ++m_at;
        return m_at > start || wrong(m_at, QStringLiteral("A digit should be here."));
    }

    bool number() {
        const std::size_t node = begin();
        const qsizetype start = m_at;
        take('-');
        if (take('0')) {
            if (isDigit(peek()))
                return wrong(m_at, QStringLiteral("A number must not start with a needless 0."));
        } else if (!digits()) {
            return false;
        }
        if (take('.') && !digits())
            return false;
        if (take('e') || take('E')) {
            if (!take('+'))
                take('-');
            if (!digits())
                return false;
        }
        if (m_at - start > kLongestNumber)
            return tooMuch(start, QStringLiteral("The number has too many digits."), m_at - start,
                           kLongestNumber);
        return end(node);
    }

    bool string() {
        const std::size_t node = begin();
        const qsizetype start = ++m_at;
        bool ascii = true;
        for (;; ++m_at) {
            if (m_at == m_text.size())
                return wrong(start - 1, QStringLiteral("The string does not end."));
            const char c = m_text[m_at];
            if (c == '"')
                break;
            if (static_cast<unsigned char>(c) < 0x20)
                return wrong(m_at,
                             QStringLiteral("A control character in a string must be escaped."));
            if (static_cast<unsigned char>(c) >= 0x80)
                ascii = false;
            if (c == '\\' && !escape())
                return false;
        }
        const QByteArrayView content = m_text.sliced(start, m_at - start);
        if (content.size() > kLongestString)
            return tooMuch(start - 1, QStringLiteral("The string is too long."), content.size(),
                           kLongestString);
        if (!ascii && !content.isValidUtf8())
            return wrong(start - 1, QStringLiteral("The string is not valid UTF-8."));
        ++m_at;
        return end(node);
    }

    // From the backslash to the last character of the escape, or of the pair of them.
    bool escape() {
        const qsizetype start = m_at++;
        if (peek() != 'u')
            return simpleEscape(peek()) != 0 || wrong(start, QStringLiteral("An unknown escape."));
        const int unit = hexUnit(m_text.sliced(m_at + 1));
        if (unit < 0)
            return wrong(start, QStringLiteral("\\u needs four hexadecimal digits."));
        m_at += 4;
        if (!QChar::isSurrogate(char32_t(unit)))
            return true;
        const QByteArrayView rest = m_text.sliced(m_at + 1);
        const int second = rest.startsWith("\\u") ? hexUnit(rest.sliced(2)) : -1;
        if (!QChar::isHighSurrogate(char32_t(unit)) || second < 0 ||
            !QChar::isLowSurrogate(char32_t(second)))
            return wrong(start, QStringLiteral("Half a surrogate pair is no character."));
        m_at += 6;
        return true;
    }

    std::shared_ptr<Data> m_data;
    QByteArrayView m_text;
    qsizetype m_at = 0;
    std::optional<JsonError> m_error;
};

ParsedJson parseJson(QByteArray text) {
    JsonValue::Parser parser(std::move(text));
    if (!parser.all())
        return {parser.error(), {}};
    return {std::nullopt, JsonValue(parser.data(), 0)};
}

QByteArrayView JsonValue::text() const {
    if (!m_data)
        return "null";
    const Node& node = m_data->nodes[m_node];
    return QByteArrayView(m_data->text).sliced(node.begin, node.end - node.begin);
}

qint64 JsonValue::offset() const {
    return m_data ? m_data->nodes[m_node].begin : 0;
}

JsonValue::Kind JsonValue::kind() const {
    switch (text().front()) {
    case '{':
        return Kind::Object;
    case '[':
        return Kind::Array;
    case '"':
        return Kind::String;
    case 't':
    case 'f':
        return Kind::Boolean;
    case 'n':
        return Kind::Null;
    default:
        return Kind::Number;
    }
}

std::optional<bool> JsonValue::boolean() const {
    if (kind() != Kind::Boolean)
        return std::nullopt;
    return text().front() == 't';
}

std::optional<QString> JsonValue::string() const {
    if (kind() != Kind::String)
        return std::nullopt;
    return decoded(text().sliced(1, text().size() - 2));
}

std::optional<double> JsonValue::number() const {
    if (kind() != Kind::Number)
        return std::nullopt;
    return geom::parseNumber(std::string_view(text().data(), std::size_t(text().size())));
}

std::optional<qint64> JsonValue::integer() const {
    if (kind() != Kind::Number)
        return std::nullopt;
    const bool negative = text().front() == '-';
    qint64 value = 0;
    for (const char c : text().sliced(negative ? 1 : 0)) {
        if (!isDigit(c))
            return std::nullopt;
        value = value * 10 + (c - '0');
        if (value > kLargestInteger)
            return std::nullopt;
    }
    return negative ? -value : value;
}

std::vector<JsonValue> JsonValue::items() const {
    std::vector<JsonValue> all;
    if (kind() != Kind::Array)
        return all;
    const std::vector<Node>& nodes = m_data->nodes;
    for (std::uint32_t i = m_node + 1; i < nodes[m_node].next; i = nodes[i].next)
        all.push_back(JsonValue(m_data, i));
    return all;
}

std::vector<std::pair<QString, JsonValue>> JsonValue::members() const {
    std::vector<std::pair<QString, JsonValue>> all;
    if (kind() != Kind::Object)
        return all;
    const std::vector<Node>& nodes = m_data->nodes;
    for (std::uint32_t i = m_node + 1; i < nodes[m_node].next; i = nodes[i + 1].next)
        all.emplace_back(*JsonValue(m_data, i).string(), JsonValue(m_data, i + 1));
    return all;
}

void JsonWriter::separate() {
    if (!m_first)
        m_out += ',';
    m_first = false;
}

JsonWriter& JsonWriter::open(char bracket) {
    separate();
    m_out += bracket;
    m_first = true;
    return *this;
}

JsonWriter& JsonWriter::close(char bracket) {
    m_out += bracket;
    m_first = false;
    return *this;
}

JsonWriter& JsonWriter::name(QStringView name) {
    separate();
    quote(name);
    m_out += ':';
    m_first = true;
    return *this;
}

JsonWriter& JsonWriter::string(QStringView value) {
    separate();
    quote(value);
    return *this;
}

JsonWriter& JsonWriter::number(double value) {
    separate();
    if (std::isfinite(value))
        m_out += geom::formatNumber(value);
    else
        m_valid = false;
    return *this;
}

JsonWriter& JsonWriter::integer(qint64 value) {
    separate();
    m_out += QByteArray::number(value);
    return *this;
}

JsonWriter& JsonWriter::boolean(bool value) {
    separate();
    m_out += value ? "true" : "false";
    return *this;
}

JsonWriter& JsonWriter::kept(QByteArrayView text) {
    separate();
    m_out += text;
    return *this;
}

void JsonWriter::quote(QStringView text) {
    if (!text.isValidUtf16())
        m_valid = false;
    m_out += '"';
    qsizetype plain = 0; // where what needs no escape began
    for (qsizetype i = 0; i < text.size(); ++i) {
        const char16_t unit = text[i].unicode();
        const bool escaped = unit < 0x20 || unit >= 0xFFFE;
        if (!escaped && unit != u'"' && unit != u'\\')
            continue;
        m_out += text.sliced(plain, i - plain).toUtf8();
        plain = i + 1;
        m_out += '\\';
        if (escaped)
            m_out += 'u' + QByteArray::number(unit, 16).rightJustified(4, '0');
        else
            m_out += char(unit);
    }
    m_out += text.sliced(plain).toUtf8();
    m_out += '"';
}

std::optional<QByteArray> JsonWriter::take() {
    std::optional<QByteArray> result;
    if (m_valid)
        result = std::move(m_out);
    *this = JsonWriter();
    return result;
}

std::optional<JsonValue> unusableNumber(const JsonValue& value) {
    switch (value.kind()) {
    case JsonValue::Kind::Number:
        if (isInteger(value) ? !value.integer() : !value.number())
            return value;
        return std::nullopt;
    case JsonValue::Kind::Array:
        for (const JsonValue& item : value.items())
            if (auto bad = unusableNumber(item))
                return bad;
        return std::nullopt;
    case JsonValue::Kind::Object:
        for (const auto& [name, member] : value.members())
            if (auto bad = unusableNumber(member))
                return bad;
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

QJsonObject toQt(const JsonValue& object) {
    // Qt reads large objects much faster than they can be put together member by member.
    // Qt takes U+FEFF at the start of a string for a byte order mark and drops it, unless
    // it is escaped. A mark right after a quote is always in a string, so it can be.
    QByteArray text = object.text().toByteArray();
    text.replace("\"\xEF\xBB\xBF", "\"\\ufeff");
    return QJsonDocument::fromJson(text).object();
}

bool utf8Less(QStringView a, QStringView b) {
    const auto [x, y] = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
    if (x == a.end() || y == b.end())
        return x == a.end() && y != b.end();
    // Surrogates stand for characters above every other unit.
    if (x->isSurrogate() != y->isSurrogate())
        return y->isSurrogate();
    return *x < *y;
}

} // namespace hobel::strictjson
