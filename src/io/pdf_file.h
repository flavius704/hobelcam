// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/pdf_filters.h"
#include "io/pdf_objects.h"

#include <QByteArrayView>
#include <QHash>
#include <QSet>

#include <optional>
#include <utility>
#include <vector>

// Finds the objects, streams and pages of a PDF file (ISO 32000-1, 7.5 and 7.7).
namespace hobel::io::pdf {

struct Stream {
    std::shared_ptr<const Dictionary> dictionary;
    QByteArrayView packed;
};

struct Page {
    std::shared_ptr<const Dictionary> dictionary;
    // From the page or from what it is part of. Null if nobody has it.
    Value resources, mediaBox, cropBox, rotate;
};

// Where each object is. There can be millions of them in a small file, so each takes 16 bytes.
class Places {
public:
    struct Place {
        bool isInStream = false;
        qint64 at = 0;    // in the file, or the number of the stream of objects. Below 0 if deleted
        qint64 index = 0; // in that stream
    };

    // Nothing for numbers that no object can have.
    std::optional<Place> find(qint64 number) const;
    bool contains(qint64 number) const { return find(number).has_value(); }
    // Leaves such numbers out.
    void set(qint64 number, const Place& place);
    void clear() { m_all.clear(); }
    std::vector<qint32> numbers() const; // from the lowest

private:
    QHash<qint32, quint64> m_all;
};

class File {
public:
    // The bytes must outlive this. `mostWork` limits the bytes packed and unpacked in all.
    File(QByteArrayView bytes, qint64 mostWork) : m_bytes(bytes), m_workLeft(mostWork) {}

    enum class Opened { Yes, NotPdf, Encrypted, Damaged };
    Opened open();

    // Looks for the objects in the whole file, if something was not where the table says and that
    // has not been done. False if there is nothing new, otherwise all has to be read again.
    bool repair();
    // It was done, here or in open().
    bool isRepaired() const { return m_isRepaired; }
    // Some stream was left out because of `mostWork`.
    bool isTooLarge() const { return m_isTooLarge; }

    const Dictionary& catalog() const { return *m_catalog; }
    const std::vector<Page>& pages() const { return m_pages; }

    // For what is read again for each use, in bytes of the text of an object. False if too much was
    // read in all.
    bool charge(qint64 bytes);

    // The object itself, or the one it refers to. Null if that is missing.
    Value resolved(const Value& value);
    // The entry of a dictionary, resolved.
    Value resolved(const Dictionary& dictionary, const char* key) {
        return resolved(entry(dictionary, key));
    }
    std::optional<Stream> stream(const Value& reference);
    // Nothing if it is packed in a way that is not known.
    std::optional<Unpacked> unpacked(const Stream& stream);

private:
    using Place = Places::Place;
    struct Object {
        Value value;
        std::optional<QByteArrayView> packed;
    };
    struct ObjectStream {
        QByteArray bytes;
        // Number, and where in the bytes. -1 and behind the end if there can be no such object.
        std::vector<std::pair<qint32, qint32>> objects;
    };

    bool pay(qint64 work);
    // The next value, paid for with all that was looked at for it.
    std::optional<Value> read(Lexer& lexer, qint64 workForByte);
    bool readTables();
    bool readTable(Lexer& lexer, Dictionary& trailer, std::vector<qint64>& deleted);
    bool readTableStream(const Stream& stream);
    std::optional<Stream> tableStreamAt(qint64 at);
    void lookForObjects();
    bool findCatalog();
    void findPages();

    Object object(qint64 number);
    std::optional<Object> objectAt(qint64 at, qint64 number);
    std::optional<Object> objectIn(const Place& place, qint64 number);
    const ObjectStream* objectStream(qint64 number);
    QByteArrayView packedAt(qsizetype at, const Dictionary& dictionary, qsizetype* end = nullptr);
    std::optional<qsizetype> endOfStreamFrom(qsizetype at);

    QByteArrayView m_bytes;
    qint64 m_workLeft;
    qsizetype m_start = 0; // of the header
    bool m_isRepaired = false;
    bool m_isTooLarge = false;
    bool m_isStrange = false; // an object was not where the table says
    Places m_places;
    QHash<qint64, Object> m_objects;
    QSet<qint64> m_reading;
    QHash<qint64, std::shared_ptr<const ObjectStream>> m_objectStreams;
    std::optional<std::vector<qsizetype>> m_endsOfStreams;
    Dictionary m_trailer;
    std::shared_ptr<const Dictionary> m_catalog;
    std::vector<Page> m_pages;
};

} // namespace hobel::io::pdf
