// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QHash>
#include <QSet>
#include <QStringList>

#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

// Reads the objects of a PDF file (ISO 32000-1, chapter 7). An experiment: it knows what
// drawing programs usually write and says what it leaves out.
namespace pdf {

struct Object;
using Array = std::vector<Object>;
using Dict = std::map<QByteArray, Object>;

struct Name {
    QByteArray text;
};
struct Reference {
    int number = 0;
};
// A word that is no object: an operator in a content stream, or "obj", "R", "endobj".
struct Word {
    QByteArray text;
};
struct Stream {
    std::shared_ptr<Dict> dict;
    QByteArray raw;
};

struct Object {
    std::variant<std::monostate, bool, double, QByteArray, Name, Reference, Word,
                 std::shared_ptr<Array>, std::shared_ptr<Dict>, Stream>
        value;

    bool isNull() const { return value.index() == 0; }
    const double* number() const { return std::get_if<double>(&value); }
    QByteArray name() const;
    QByteArray word() const;
    const Array* array() const;
    const Dict* dict() const; // of a stream too
    const Stream* stream() const { return std::get_if<Stream>(&value); }
};

class Lexer {
public:
    explicit Lexer(QByteArrayView bytes, qsizetype at = 0) : m_bytes(bytes), m_at(at) {}

    // Nothing at the end of the bytes. A damaged object becomes null.
    std::optional<Object> next(int depth = 0);
    bool atEnd();
    qsizetype at() const { return m_at; }
    void moveTo(qsizetype at) { m_at = at; }
    // References are two numbers and "R", which content streams do not have.
    void joinReferences(bool join) { m_references = join; }

private:
    void skipSpace();
    QByteArray literalString();
    QByteArray hexString();
    Object numberOrWord();

    QByteArrayView m_bytes;
    qsizetype m_at = 0;
    bool m_references = false;
};

class File {
public:
    explicit File(QByteArray bytes);

    bool isUsable() const { return !m_trailer.empty(); }
    const Dict& trailer() const { return m_trailer; }
    // Follows references. Null for what is not there.
    Object resolve(const Object& object) const;
    Object get(const Dict& dict, const char* key) const;
    // Unpacked, or nothing if a filter is unknown or the data is damaged; notes() says so.
    std::optional<QByteArray> data(const Stream& stream) const;

    const QStringList& notes() const { return m_notes; }
    void note(const QString& text) const;

private:
    struct Place {
        int kind = 0; // 1: at an offset, 2: in an object stream
        qsizetype where = 0;
        int index = 0;
    };

    bool readSection(qsizetype at, QSet<qsizetype>& seen);
    bool readTable(Lexer& lexer, QSet<qsizetype>& seen);
    bool readXrefStream(const Stream& stream, QSet<qsizetype>& seen);
    void scan();
    Object objectAt(qsizetype at, int expected) const;
    Object load(int number) const;

    QByteArray m_bytes;
    qsizetype m_shift = 0; // of "%PDF-" from the start of the file
    QHash<int, Place> m_places;
    Dict m_trailer;
    mutable QHash<int, Object> m_loaded;
    mutable QSet<int> m_loading;
    mutable QStringList m_notes;
};

} // namespace pdf
