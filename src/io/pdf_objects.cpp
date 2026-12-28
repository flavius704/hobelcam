// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_objects.h"

#include "geom/number.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

namespace hobel::io::pdf {
namespace {

// Deeper ones are not written by any program, and would use up the stack.
constexpr int kDeepest = 64;
constexpr int kMostParts = 2'000'000; // of one object
// The largest whole number a double holds without gaps.
constexpr double kLargestInteger = 9007199254740992.0;

bool isRegular(char c) {
    return !isSpace(c) && !isDelimiter(c);
}

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

// Some programs write "--5" or "+-5", which others read as -5, and
// "1.2-3", of which the end is dropped.
std::optional<double> numberFrom(QByteArrayView text, bool mayHaveExponent) {
    std::string plain;
    qsizetype at = 0;
    while (at < text.size() && (text[at] == '+' || text[at] == '-')) {
        if (text[at] == '-')
            plain = "-";
        ++at;
    }
    bool hasDigit = false;
    bool hasPoint = false;
    for (; at < text.size(); ++at) {
        const char c = text[at];
        if (isDigit(c)) {
            hasDigit = true;
        } else if (c == '.' && !hasPoint) {
            hasPoint = true;
        } else if (c == '-' && hasDigit) {
            break;
        } else if ((c == 'e' || c == 'E') && hasDigit && mayHaveExponent) {
            plain.append(text.data() + at, static_cast<std::size_t>(text.size() - at));
            break;
        } else {
            return {};
        }
        plain += c;
    }
    if (!hasDigit)
        return {};
    return geom::parseNumber(plain);
}

} // namespace

bool isSpace(char c) {
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0';
}

bool isDelimiter(char c) {
    return std::string_view("()<>[]{}/%").find(c) != std::string_view::npos;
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

std::optional<double> Value::number() const {
    const auto* const it = std::get_if<double>(&value);
    return it ? std::optional(*it) : std::nullopt;
}

std::optional<qint64> Value::integer() const {
    const auto it = number();
    if (!it || std::abs(*it) > kLargestInteger || *it != std::floor(*it))
        return {};
    return static_cast<qint64>(*it);
}

std::optional<bool> Value::boolean() const {
    const auto* const it = std::get_if<bool>(&value);
    return it ? std::optional(*it) : std::nullopt;
}

const Array* Value::array() const {
    const auto* const it = std::get_if<std::shared_ptr<const Array>>(&value);
    return it ? it->get() : nullptr;
}

const Dictionary* Value::dictionary() const {
    const auto* const it = std::get_if<std::shared_ptr<const Dictionary>>(&value);
    return it ? it->get() : nullptr;
}

QByteArray Value::name() const {
    const auto* const it = std::get_if<Name>(&value);
    return it ? it->text : QByteArray();
}

QByteArray Value::word() const {
    const auto* const it = std::get_if<Word>(&value);
    return it ? it->text : QByteArray();
}

const Value& entry(const Dictionary& dictionary, const char* key) {
    static const Value null;
    const auto found = dictionary.find(QByteArray(key));
    return found == dictionary.end() ? null : found->second;
}

void Lexer::skipSpace() {
    while (m_at < m_bytes.size()) {
        if (m_bytes[m_at] == '%') {
            while (m_at < m_bytes.size() && m_bytes[m_at] != '\n' && m_bytes[m_at] != '\r')
                ++m_at;
        } else if (isSpace(m_bytes[m_at])) {
            ++m_at;
        } else {
            return;
        }
    }
}

std::optional<Value> Lexer::next() {
    m_parts = 0;
    return read(0);
}

std::optional<Value> Lexer::read(int depth) {
    ++m_reads;
    while (true) {
        skipSpace();
        if (m_at >= m_bytes.size())
            return {};
        const char c = m_bytes[m_at];
        const bool isDouble = m_at + 1 < m_bytes.size() && m_bytes[m_at + 1] == c;
        switch (c) {
        case '(':
            ++m_at;
            return Value{literal()};
        case '/':
            ++m_at;
            return Value{Name{nameText()}};
        case '<':
            if (!isDouble) {
                ++m_at;
                return Value{hexadecimal()};
            }
            m_at += 2;
            return dictionaryOf(depth + 1);
        case '[':
            ++m_at;
            return arrayOf(depth + 1);
        case ']':
            ++m_at;
            return Value{Word{"]"}};
        case '>':
            m_at += isDouble ? 2 : 1;
            if (isDouble)
                return Value{Word{">>"}};
            continue;
        case '{':
        case '}':
            ++m_at;
            return Value{Word{QByteArray(1, c)}};
        case ')':
            ++m_at;
            continue;
        default:
            return numberOrWord();
        }
    }
}

// An array or dictionary that is not closed ends where the bytes do, or at a word that can only
// come after it.
Value Lexer::arrayOf(int depth) {
    auto all = std::make_shared<Array>();
    while (depth <= kDeepest) {
        skipSpace(); // not again by each one around this, if it goes back
        const qsizetype before = m_at;
        auto item = read(depth);
        if (!item)
            break;
        const QByteArray word = item->word();
        if (word == "]")
            break;
        if (word == ">>" || word == "endobj" || word == "stream") {
            m_at = before;
            break;
        }
        if (word.isEmpty() && ++m_parts <= kMostParts)
            all->push_back(std::move(*item));
    }
    return {std::shared_ptr<const Array>(std::move(all))};
}

Value Lexer::dictionaryOf(int depth) {
    auto all = std::make_shared<Dictionary>();
    while (depth <= kDeepest) {
        skipSpace();
        const qsizetype before = m_at;
        const auto key = read(depth);
        if (!key)
            break;
        const QByteArray word = key->word();
        if (word == ">>")
            break;
        if (word == "endobj" || word == "stream") {
            m_at = before;
            break;
        }
        const auto* const name = std::get_if<Name>(&key->value);
        if (!name)
            continue;
        skipSpace();
        const qsizetype beforeValue = m_at;
        auto item = read(depth);
        if (!item)
            break;
        if (!item->word().isEmpty()) { // a key without a value
            m_at = beforeValue;
            continue;
        }
        if (++m_parts <= kMostParts)
            all->insert_or_assign(name->text, std::move(*item));
    }
    return {std::shared_ptr<const Dictionary>(std::move(all))};
}

QByteArray Lexer::literal() {
    QByteArray text;
    int open = 1;
    while (m_at < m_bytes.size()) {
        const char c = m_bytes[m_at++];
        if (c == '(') {
            ++open;
        } else if (c == ')') {
            if (--open == 0)
                break;
        } else if (c == '\\' && m_at < m_bytes.size()) {
            const char escaped = m_bytes[m_at++];
            switch (escaped) {
            case 'n':
                text += '\n';
                break;
            case 'r':
                text += '\r';
                break;
            case 't':
                text += '\t';
                break;
            case 'b':
                text += '\b';
                break;
            case 'f':
                text += '\f';
                break;
            case '\r': // the line goes on
                if (m_at < m_bytes.size() && m_bytes[m_at] == '\n')
                    ++m_at;
                break;
            case '\n':
                break;
            default:
                if (escaped < '0' || escaped > '7') {
                    text += escaped;
                    break;
                }
                int code = escaped - '0';
                for (int i = 0;
                     i < 2 && m_at < m_bytes.size() && m_bytes[m_at] >= '0' && m_bytes[m_at] <= '7';
                     ++i)
                    code = code * 8 + (m_bytes[m_at++] - '0');
                text += static_cast<char>(static_cast<unsigned char>(code & 0xff));
            }
            continue;
        }
        text += c;
    }
    return text;
}

QByteArray Lexer::hexadecimal() {
    QByteArray text;
    int high = -1;
    while (m_at < m_bytes.size()) {
        const char c = m_bytes[m_at++];
        if (c == '>')
            break;
        const int digit = hexDigit(c);
        if (digit < 0)
            continue;
        if (high < 0) {
            high = digit;
        } else {
            text += static_cast<char>(static_cast<unsigned char>(high * 16 + digit));
            high = -1;
        }
    }
    if (high >= 0)
        text += static_cast<char>(static_cast<unsigned char>(high * 16));
    return text;
}

QByteArray Lexer::nameText() {
    QByteArray text;
    while (m_at < m_bytes.size() && isRegular(m_bytes[m_at])) {
        const char c = m_bytes[m_at++];
        if (c == '#' && m_at + 1 < m_bytes.size()) {
            const int high = hexDigit(m_bytes[m_at]);
            const int low = hexDigit(m_bytes[m_at + 1]);
            if (high >= 0 && low >= 0) {
                text += static_cast<char>(static_cast<unsigned char>(high * 16 + low));
                m_at += 2;
                continue;
            }
        }
        text += c;
    }
    return text;
}

Value Lexer::numberOrWord() {
    const qsizetype start = m_at;
    while (m_at < m_bytes.size() && isRegular(m_bytes[m_at]))
        ++m_at;
    const QByteArrayView text = m_bytes.sliced(start, m_at - start);
    const char first = text.front();
    if (isDigit(first) || first == '+' || first == '-' || first == '.') {
        const auto number = numberFrom(text, m_numbers == Numbers::PostScript);
        // A number that is none must not become an operator.
        if (!number) {
            m_isBadNumber = true;
            return {0.0};
        }
        if (m_references == References::Read)
            if (const auto reference = referenceFrom(*number))
                return {*reference};
        return {*number};
    }
    if (text == "true")
        return {true};
    if (text == "false")
        return {false};
    if (text == "null")
        return {};
    return {Word{text.toByteArray()}};
}

std::optional<Reference> Lexer::referenceFrom(double number) {
    const auto whole = Value{number}.integer();
    if (!whole || *whole < 0)
        return {};
    skipSpace();
    const qsizetype before = m_at;
    qint64 generation = 0;
    int digits = 0;
    while (m_at < m_bytes.size() && isDigit(m_bytes[m_at]) && digits < 6) {
        generation = generation * 10 + (m_bytes[m_at++] - '0');
        ++digits;
    }
    if (digits > 0) {
        skipSpace();
        if (m_at < m_bytes.size() && m_bytes[m_at] == 'R' &&
            (m_at + 1 == m_bytes.size() || !isRegular(m_bytes[m_at + 1]))) {
            ++m_at;
            return Reference{*whole, generation};
        }
    }
    m_at = before;
    return {};
}

} // namespace hobel::io::pdf
