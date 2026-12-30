// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QByteArrayView>

#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

// The objects PDF files are made of (ISO 32000-1, 7.2 and 7.3), and the words between them.
namespace hobel::io::pdf {

struct Value;
using Array = std::vector<Value>;
using Dictionary = std::map<QByteArray, Value>;

struct Name {
    QByteArray text; // without the slash, #20 and the like already read
    friend bool operator==(const Name&, const Name&) = default;
};
struct Reference {
    qint64 number = 0;
    qint64 generation = 0;
    friend auto operator<=>(const Reference&, const Reference&) = default;
};
// Not an object: "obj" or "R", and the operators of what draws a page.
struct Word {
    QByteArray text;
};

struct Value {
    std::variant<std::monostate, bool, double, QByteArray, Name, Reference, Word,
                 std::shared_ptr<const Array>, std::shared_ptr<const Dictionary>>
        value;

    bool isNull() const { return value.index() == 0; }
    // Each gives nothing if the object is of another kind.
    std::optional<double> number() const;
    std::optional<qint64> integer() const; // also a whole number written as 12.0
    std::optional<bool> boolean() const;
    const QByteArray* string() const { return std::get_if<QByteArray>(&value); }
    const Reference* reference() const { return std::get_if<Reference>(&value); }
    const Array* array() const;
    const Dictionary* dictionary() const;
    // Empty if it is no name, or no word.
    QByteArray name() const;
    QByteArray word() const;
};

// Null if there is no such entry.
const Value& entry(const Dictionary& dictionary, const char* key);

// Takes bytes apart into objects and words.
class Lexer {
public:
    enum class References {
        Read,  // "12 0 R" is one object
        Unread // what draws a page has none
    };
    enum class Numbers {
        Plain,     // PDF has no exponents
        PostScript // "2.5E1" is 25
    };
    explicit Lexer(QByteArrayView bytes, References references, qsizetype at = 0,
                   Numbers numbers = Numbers::Plain)
        : m_bytes(bytes), m_at(at), m_references(references), m_numbers(numbers) {}

    // Nothing at the end. What makes no sense is passed over, as other readers do. Of an object
    // with more than two million parts the rest is left out: two bytes make a part of forty.
    std::optional<Value> next();
    // The same, but the limit on parts is for all values since forgetParts(), which are kept
    // together.
    std::optional<Value> nextOfSeveral() { return read(0); }
    void forgetParts() { m_parts = 0; }
    // How many values and words were read so far, by whichever way, with those that were passed
    // over. Each takes time, also if nothing comes of it.
    qint64 reads() const { return m_reads; }
    // About how many bytes of memory the values that were read so far take. That can be far more
    // than their text: "/A" takes eighty.
    qint64 taken() const { return m_taken; }
    // Once the values take more than this from now on, lists keep nothing more, however deep they
    // are. taken() tells the caller that something was left out.
    void takeAtMost(qint64 bytes) { m_mostTaken = m_taken + bytes; }
    // Something that begins like a number was none, and 0 was read. Once for each time.
    bool takeBadNumber() { return std::exchange(m_isBadNumber, false); }

    qsizetype at() const { return m_at; }
    // How many bytes it has gone back over so far, to read them again. With at() that is all it
    // has looked at.
    qint64 readAgain() const { return m_readAgain; }
    void moveTo(qsizetype at) { m_at = at; }

private:
    std::optional<Value> read(int depth);
    QByteArray counted(QByteArray text);
    Value arrayOf(int depth);
    Value dictionaryOf(int depth);
    void skipSpace();
    void goBack(qsizetype to); // the only way back
    QByteArray literal();
    QByteArray hexadecimal();
    QByteArray nameText();
    Value numberOrWord();
    std::optional<Reference> referenceFrom(double number);
    bool hasRoom(); // for one more part, which it counts

    QByteArrayView m_bytes;
    qsizetype m_at;
    qsizetype m_wordAt = 0; // where the last value or word begins, without what is passed over
    qint64 m_readAgain = 0;
    int m_parts = 0; // of the object that is read
    qint64 m_reads = 0;
    qint64 m_taken = 0;
    qint64 m_mostTaken = std::numeric_limits<qint64>::max();
    bool m_isBadNumber = false;
    References m_references;
    Numbers m_numbers;
};

bool isSpace(char c);
bool isDelimiter(char c);
// -1 for anything else.
int hexDigit(char c);

} // namespace hobel::io::pdf
