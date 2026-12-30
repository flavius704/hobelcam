// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_file.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace hobel::io::pdf {
namespace {

constexpr qsizetype kHeaderWithin = 1024; // where readers look for it, says the specification
constexpr qsizetype kMostOfOneStream = qsizetype(256) << 20;
constexpr int kMostFilters = 8;
// The specification names it as the limit of one well known reader, and no file comes near it.
constexpr qint64 kLargestNumber = 8'388'607;
// An object takes about so many times the memory its text does, if it does not say more itself.
constexpr qint64 kWorkForText = 16;
constexpr qint64 kWorkForObject = 64; // to keep it, beside what it is made of
constexpr qint64 kWorkForTable = 2; // a byte of a table, of which little is kept
constexpr qint64 kWorkForRow = 16;  // of a table that is in a stream
constexpr int kLongestChain = 32; // of references to references
constexpr qint64 kKid = 16;       // bytes that an entry of a list of kids costs
constexpr int kMostAtOnce = 32;   // objects that are read for one another

using DictionaryPointer = std::shared_ptr<const Dictionary>;

DictionaryPointer pointerTo(const Value& value) {
    const auto* const it = std::get_if<DictionaryPointer>(&value.value);
    return it ? *it : nullptr;
}

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

struct Header {
    qsizetype at = 0;
    qint64 number = 0;
};

// The number before "obj", going backwards from it: "12 0 obj".
std::optional<Header> headerBefore(QByteArrayView bytes, qsizetype obj) {
    qsizetype at = obj;
    const auto passSpace = [&] {
        const qsizetype before = at;
        // Nobody writes more, and a file of spaces must not be gone through again and again.
        while (at > 0 && before - at < 16 && isSpace(bytes[at - 1]))
            --at;
        return at < before;
    };
    const auto passDigits = [&]() -> std::optional<qint64> {
        const qsizetype end = at;
        while (at > 0 && end - at < 11 && isDigit(bytes[at - 1]))
            --at;
        if (at == end || end - at == 11)
            return {};
        return bytes.sliced(at, end - at).toLongLong();
    };
    if (!passSpace() || !passDigits() || !passSpace())
        return {};
    const auto number = passDigits();
    return number ? std::optional(Header{at, *number}) : std::nullopt;
}

} // namespace

File::Opened File::open() {
    const qsizetype header =
        m_bytes.first(std::min(m_bytes.size(), kHeaderWithin)).indexOf("%PDF-");
    if (header < 0)
        return Opened::NotPdf;
    m_start = header;
    const bool isGood = readTables() && findCatalog();
    if (isGood && entry(m_trailer, "Encrypt").isNull())
        findPages();
    if (m_pages.empty() && entry(m_trailer, "Encrypt").isNull()) {
        m_isStrange = true;
        repair();
    }
    if (!entry(m_trailer, "Encrypt").isNull())
        return Opened::Encrypted;
    return m_pages.empty() ? Opened::Damaged : Opened::Yes;
}

bool File::repair() {
    if (!m_isStrange || m_isRepaired)
        return false;
    m_isRepaired = true;
    lookForObjects();
    if (findCatalog())
        findPages();
    else
        m_catalog = std::make_shared<const Dictionary>();
    if (!m_pages.empty())
        return true;
    // The tree is missing, but perhaps not what hangs on it.
    for (const qint64 number : m_places.numbers())
        if (const auto page = pointerTo(object(number).value);
            page && resolved(*page, "Type").name() == "Page")
            m_pages.push_back({page, resolved(*page, "Resources"), resolved(*page, "MediaBox"),
                               resolved(*page, "CropBox"), resolved(*page, "Rotate")});
    return true;
}

// ---- Where the objects are

// The place in the file as it is, or with the highest bit the number of a stream and the index in
// it. All bits are set for what is deleted.
constexpr quint64 kIsInStream = quint64(1) << 63;
constexpr quint64 kIsDeleted = ~quint64(0);
constexpr qint64 kMostStream = 0x7ffffffe; // more than any object has
constexpr qint64 kMostIndex = 0xffffffff;

std::optional<Places::Place> Places::find(qint64 number) const {
    if (number < 0 || number > kLargestNumber)
        return {};
    const auto it = m_all.constFind(static_cast<qint32>(number));
    if (it == m_all.cend())
        return {};
    if (*it == kIsDeleted)
        return Place{false, -1, 0};
    if ((*it & kIsInStream) == 0)
        return Place{false, static_cast<qint64>(*it), 0};
    return Place{true, static_cast<qint64>((*it & ~kIsInStream) >> 32),
                 static_cast<qint64>(*it & quint64(kMostIndex))};
}

void Places::set(qint64 number, const Place& place) {
    if (number < 0 || number > kLargestNumber)
        return;
    quint64 packed = kIsDeleted;
    if (place.at >= 0 && !place.isInStream)
        packed = static_cast<quint64>(place.at);
    else if (place.at >= 0) // what is too large leads nowhere, and so does the largest
        packed =
            kIsInStream | static_cast<quint64>(std::min(place.at, kMostStream)) << 32 |
            static_cast<quint64>(place.index < 0 ? kMostIndex : std::min(place.index, kMostIndex));
    m_all.insert(static_cast<qint32>(number), packed);
}

std::vector<qint32> Places::numbers() const {
    std::vector<qint32> all(m_all.keyBegin(), m_all.keyEnd());
    std::ranges::sort(all);
    return all;
}

bool File::charge(qint64 bytes) {
    return pay(kWorkForText * bytes);
}

bool File::pay(qint64 work) {
    m_workLeft -= work;
    m_isTooLarge = m_isTooLarge || m_workLeft < 0;
    return m_workLeft >= 0;
}

std::optional<Value> File::read(Lexer& lexer, qint64 workForByte) {
    const qint64 before = lexer.at() + lexer.readAgain();
    const qint64 takenBefore = lexer.taken();
    // One value can take hundreds of megabytes, so it is not paid only when it is complete.
    lexer.takeAtMost(std::max<qint64>(m_workLeft, 0));
    auto value = lexer.next();
    pay(std::max(workForByte * (lexer.at() + lexer.readAgain() - before),
                 lexer.taken() - takenBefore));
    return value;
}

bool File::readTables() {
    const qsizetype word = m_bytes.lastIndexOf("startxref");
    if (word < 0)
        return false;
    Lexer lexer(m_bytes, Lexer::References::Unread, word + qsizetype(qstrlen("startxref")));
    const auto first = read(lexer, kWorkForTable);
    std::vector<qint64> next;
    if (const auto at = first ? first->integer() : std::nullopt)
        next.push_back(*at);
    QSet<qint64> seen;
    bool isFirst = true;
    // The newest table comes first, so what is there already stays.
    while (!next.empty()) {
        const qint64 at = next.back();
        next.pop_back();
        if (m_workLeft < 0)
            return false;
        if (seen.contains(at))
            continue;
        seen.insert(at);
        if (at < 0 || at >= m_bytes.size() - m_start)
            return false;
        const qsizetype place = m_start + at;
        Dictionary trailer;
        std::vector<qint64> deleted;
        Lexer table(m_bytes, Lexer::References::Unread, place);
        const auto start = read(table, kWorkForTable);
        if (start && start->word() == "xref") {
            if (!readTable(table, trailer, deleted))
                return false;
            // What the table calls deleted can be in a stream beside it, for newer programs.
            if (const auto beside = entry(trailer, "XRefStm").integer())
                if (const auto stream = tableStreamAt(*beside);
                    !stream || !readTableStream(*stream))
                    return false;
        } else {
            const auto stream = tableStreamAt(at);
            if (!stream || !readTableStream(*stream))
                return false;
            trailer = *stream->dictionary;
        }
        for (const qint64 number : deleted)
            if (!m_places.contains(number)) // then no older table counts either
                m_places.set(number, {false, -1, 0});
        for (const char* const key : {"Root", "Encrypt"})
            if (const Value& value = entry(trailer, key); !value.isNull())
                m_trailer.try_emplace(QByteArray(key), value);
        isFirst = false;
        if (const auto older = entry(trailer, "Prev").integer())
            next.push_back(*older);
    }
    return !isFirst;
}

std::optional<Stream> File::tableStreamAt(qint64 at) {
    const auto it = objectAt(at, -1);
    const auto dictionary = it ? pointerTo(it->value) : nullptr;
    return dictionary && it->packed ? std::optional(Stream{dictionary, *it->packed}) : std::nullopt;
}

bool File::readTable(Lexer& lexer, Dictionary& trailer, std::vector<qint64>& deleted) {
    while (true) {
        const auto first = read(lexer, kWorkForTable);
        if (!first)
            return false;
        if (first->word() == "trailer")
            break;
        const auto start = first->integer();
        const auto second = read(lexer, kWorkForTable);
        const auto count = second ? second->integer() : std::nullopt;
        if (!start || !count || *start < 0 || *start > kLargestNumber)
            return false;
        for (qint64 i = 0; i < *count; ++i) {
            const auto at = read(lexer, kWorkForTable);
            const auto generation = read(lexer, kWorkForTable);
            const auto kind = read(lexer, kWorkForTable);
            if (!at || !generation || !kind || !at->integer() || kind->word().isEmpty())
                return false;
            const qint64 number = *start + i;
            if (kind->word() == "n" && !m_places.contains(number))
                m_places.set(number, {false, *at->integer(), 0});
            else if (kind->word() == "f")
                deleted.push_back(number);
        }
    }
    Lexer rest(m_bytes, Lexer::References::Read, lexer.at());
    const auto all = read(rest, kWorkForText);
    if (!all || !all->dictionary())
        return false;
    trailer = *all->dictionary();
    return true;
}

bool File::readTableStream(const Stream& stream) {
    const auto content = unpacked(stream);
    const Array* const widths = entry(*stream.dictionary, "W").array();
    if (!content || !widths || widths->size() < 3)
        return false;
    std::vector<qsizetype> sizes;
    qsizetype row = 0;
    for (const Value& width : *widths) {
        const auto size = width.integer();
        if (!size || *size < 0 || *size > 8)
            return false;
        sizes.push_back(*size);
        row += *size;
    }
    if (row == 0)
        return false;
    std::vector<std::pair<qint64, qint64>> ranges;
    if (const Array* const index = entry(*stream.dictionary, "Index").array()) {
        for (std::size_t i = 0; i + 1 < index->size(); i += 2)
            if (const auto start = (*index)[i].integer(), count = (*index)[i + 1].integer();
                start && count && *start >= 0 && *start <= kLargestNumber)
                ranges.emplace_back(*start, *count);
    } else {
        ranges.emplace_back(0, std::numeric_limits<qint64>::max());
    }
    qsizetype at = 0;
    const auto field = [&](std::size_t which, qint64 otherwise) {
        if (sizes[which] == 0)
            return otherwise;
        quint64 value = 0;
        for (qsizetype i = 0; i < sizes[which]; ++i)
            value = value * 256 + static_cast<unsigned char>(content->bytes[at++]);
        return value > quint64(m_bytes.size()) + 0xffffffffU ? qint64(-1)
                                                             : static_cast<qint64>(value);
    };
    for (const auto& [start, count] : ranges) {
        const qint64 rows = std::min<qint64>(count, (content->bytes.size() - at) / row);
        const qsizetype end = at + std::max<qint64>(rows, 0) * row;
        for (qint64 i = 0; i < rows && start + i <= kLargestNumber; ++i) {
            if (!pay(kWorkForRow))
                return false;
            const qsizetype begin = at;
            const qint64 kind = field(0, 1);
            const qint64 second = field(1, 0);
            const qint64 third = field(2, 0);
            at = begin + row;
            if (m_places.contains(start + i))
                continue;
            if (kind == 1)
                m_places.set(start + i, {false, second, 0});
            else if (kind == 2)
                m_places.set(start + i, {true, second, third});
            else if (kind == 0)
                m_places.set(start + i, {false, -1, 0});
        }
        at = end; // also behind those that cannot count
    }
    return true;
}

// Goes through the whole file and notes every "12 0 obj". Later ones count, as they are newer.
void File::lookForObjects() {
    m_places.clear();
    m_objects.clear();
    m_objectStreams.clear();
    m_trailer.clear();
    m_catalog.reset();
    m_pages.clear();
    m_start = 0; // the places are now those in the file
    const auto takeTrailer = [&](const Dictionary& trailer) {
        for (const char* const key : {"Root", "Encrypt"})
            if (const Value& value = entry(trailer, key); !value.isNull())
                m_trailer.insert_or_assign(QByteArray(key), value);
    };
    std::vector<qint64> objectStreams;
    qint64 catalog = -1;
    // Each is looked for again only once it is passed, as that can go through all the rest.
    qsizetype obj = m_bytes.indexOf("obj");
    qsizetype word = m_bytes.indexOf("trailer");
    // What looks like an object can reach over many others, in a damaged file.
    qint64 mostRead = 8 * qint64(m_bytes.size());
    for (qsizetype at = 0; at < m_bytes.size() && mostRead > 0;) {
        if (obj >= 0 && obj < at)
            obj = m_bytes.indexOf("obj", at);
        if (word >= 0 && word < at)
            word = m_bytes.indexOf("trailer", at);
        if (word >= 0 && (obj < 0 || word < obj)) {
            Lexer lexer(m_bytes, Lexer::References::Read, word + qsizetype(qstrlen("trailer")));
            const auto all = lexer.next();
            if (all && all->dictionary())
                takeTrailer(*all->dictionary());
            mostRead -= lexer.at() - word + lexer.readAgain();
            at = word + 1;
            continue;
        }
        if (obj < 0)
            break;
        at = obj + 1;
        const auto header = headerBefore(m_bytes, obj);
        if (!header)
            continue;
        m_places.set(header->number, {false, header->at, 0});
        Lexer lexer(m_bytes, Lexer::References::Read, obj + qsizetype(qstrlen("obj")));
        const auto value = lexer.next();
        mostRead -= lexer.at() - obj + lexer.readAgain();
        const auto dictionary = value ? pointerTo(*value) : nullptr;
        if (!dictionary)
            continue;
        const QByteArray type = entry(*dictionary, "Type").name();
        if (type == "Catalog")
            catalog = header->number;
        if (type == "XRef")
            takeTrailer(*dictionary);
        if (type == "ObjStm")
            objectStreams.push_back(header->number);
        const qsizetype after = lexer.at();
        const qint64 before = after + lexer.readAgain();
        const auto next = lexer.next();
        mostRead -= lexer.at() + lexer.readAgain() - before;
        if (next && next->word() == "stream") {
            // Its bytes can look like anything. A length in another object is not known yet.
            qsizetype end = lexer.at();
            if (entry(*dictionary, "Length").number())
                packedAt(after, *dictionary, &end);
            else
                end = endOfStreamFrom(end).value_or(end);
            at = std::max(at, end);
        }
    }
    for (const qint64 number : objectStreams)
        if (const ObjectStream* const all = objectStream(number))
            for (std::size_t i = 0; i < all->objects.size(); ++i) {
                const qint64 inner = all->objects[i].first;
                if (const auto known = m_places.find(inner); !known || known->isInStream)
                    m_places.set(inner, {true, number, qint64(i)});
            }
    m_objects.clear();
    if (entry(m_trailer, "Root").isNull() || !resolved(m_trailer, "Root").dictionary()) {
        if (catalog < 0)
            for (const qint32 number : m_places.numbers()) {
                if (!m_places.find(number)->isInStream) // these have been looked at
                    continue;
                const auto one = pointerTo(object(number).value);
                if (one && entry(*one, "Type").name() == "Catalog") {
                    catalog = number;
                    break;
                }
            }
        m_trailer.insert_or_assign(QByteArray("Root"), Value{Reference{catalog, 0}});
    }
}

// ---- Objects

Value File::resolved(const Value& value) {
    Value now = value;
    for (int i = 0; i < kLongestChain; ++i) {
        const Reference* const reference = now.reference();
        if (!reference)
            return now;
        // The first is part of what names it. The others are looked up again each time.
        if (i > 0 && !pay(kWorkForText))
            return {};
        now = object(reference->number).value;
    }
    return {};
}

std::optional<Stream> File::stream(const Value& reference) {
    Value now = reference;
    for (int i = 0; i < kLongestChain && now.reference(); ++i) {
        if (i > 0 && !pay(kWorkForText))
            return {};
        const Object it = object(now.reference()->number);
        if (it.packed)
            return Stream{pointerTo(it.value), *it.packed};
        now = it.value;
    }
    return {};
}

File::Object File::object(qint64 number) {
    if (const auto known = m_objects.constFind(number); known != m_objects.cend())
        return *known;
    // Nothing more is read, and noting that for each of millions takes memory too.
    if (m_workLeft < 0)
        return {};
    const auto place = m_places.find(number);
    // The length of a stream can be said to be in the stream itself, or in another one whose length
    // is in the next, and so on.
    if (!place || place->at < 0 || m_reading.contains(number) || m_reading.size() >= kMostAtOnce)
        return {};
    const Place where = *place;
    m_reading.insert(number);
    const auto it = where.isInStream ? objectIn(where, number) : objectAt(where.at, number);
    m_reading.remove(number);
    if (!it) {
        m_isStrange = true;
        return {};
    }
    pay(kWorkForObject);
    m_objects.insert(number, *it);
    return *it;
}

// With any number if it is -1.
std::optional<File::Object> File::objectAt(qint64 at, qint64 number) {
    if (at < 0 || at >= m_bytes.size() - m_start)
        return {};
    // An object can reach to the end of the file, so it is not even begun.
    if (m_workLeft < 0)
        return Object{};
    Lexer header(m_bytes, Lexer::References::Unread, m_start + at);
    const auto first = read(header, kWorkForText);
    const auto generation = read(header, kWorkForText);
    const auto word = read(header, kWorkForText);
    if (m_workLeft < 0)
        return Object{};
    if (!word || word->word() != "obj" || !generation->integer() || !first->integer() ||
        (number >= 0 && *first->integer() != number))
        return {};
    Lexer lexer(m_bytes, Lexer::References::Read, header.at());
    auto value = read(lexer, kWorkForText);
    if (m_workLeft < 0)
        return Object{};
    if (!value)
        return {};
    Object result;
    if (!value->word().isEmpty()) // "endobj": there is nothing in it
        return result;
    result.value = std::move(*value);
    if (const auto dictionary = pointerTo(result.value)) {
        const qsizetype after = lexer.at();
        const auto next = read(lexer, kWorkForText);
        if (m_workLeft < 0)
            return Object{};
        if (next && next->word() == "stream")
            result.packed = packedAt(after, *dictionary);
    }
    return result;
}

// `at` is before the word "stream".
QByteArrayView File::packedAt(qsizetype at, const Dictionary& dictionary, qsizetype* end) {
    qsizetype start = m_bytes.indexOf("stream", at) + qsizetype(qstrlen("stream"));
    if (start < m_bytes.size() && m_bytes[start] == '\r')
        ++start;
    if (start < m_bytes.size() && m_bytes[start] == '\n')
        ++start;
    const auto isEndAt = [&](qsizetype place) {
        for (int i = 0; i < 4 && place < m_bytes.size() && isSpace(m_bytes[place]); ++i)
            ++place;
        return m_bytes.sliced(place).startsWith("endstream");
    };
    const auto length = resolved(dictionary, "Length").integer();
    if (length && *length >= 0 && *length <= m_bytes.size() - start && isEndAt(start + *length)) {
        if (end)
            *end = start + *length;
        return m_bytes.sliced(start, *length);
    }
    // The length is often wrong in files that were edited by hand or sent as text.
    const qsizetype found = endOfStreamFrom(start).value_or(m_bytes.size());
    if (end)
        *end = found;
    qsizetype last = found;
    if (last > start && m_bytes[last - 1] == '\n')
        --last;
    if (last > start && m_bytes[last - 1] == '\r')
        --last;
    return m_bytes.sliced(start, last - start);
}

std::optional<qsizetype> File::endOfStreamFrom(qsizetype at) {
    // All at once, or a file with many streams and no end would be searched again for each.
    if (!m_endsOfStreams) {
        m_endsOfStreams.emplace();
        for (qsizetype i = m_bytes.indexOf("endstream"); i >= 0;
             i = m_bytes.indexOf("endstream", i + 1))
            m_endsOfStreams->push_back(i);
    }
    const auto next = std::ranges::lower_bound(*m_endsOfStreams, at);
    return next == m_endsOfStreams->end() ? std::nullopt : std::optional(*next);
}

const File::ObjectStream* File::objectStream(qint64 number) {
    if (const auto known = m_objectStreams.constFind(number); known != m_objectStreams.cend())
        return known->get();
    std::shared_ptr<ObjectStream> result;
    const auto it = stream(Value{Reference{number, 0}});
    if (auto content = it ? unpacked(*it) : std::nullopt) {
        result = std::make_shared<ObjectStream>();
        result->bytes = std::move(content->bytes);
        const qint64 first = resolved(*it->dictionary, "First").integer().value_or(0);
        const qint64 count = resolved(*it->dictionary, "N").integer().value_or(0);
        Lexer lexer(result->bytes, Lexer::References::Unread);
        for (qint64 i = 0; i < count; ++i) {
            const auto inner = read(lexer, 1);
            const auto offset = read(lexer, 1);
            if (!offset || !inner->integer() || !offset->integer() || *offset->integer() < 0 ||
                first < 0)
                break;
            if (!pay(kWorkForText))
                break;
            const qint64 inside = *inner->integer();
            const qint64 at = first + *offset->integer();
            result->objects.emplace_back(
                inside >= 0 && inside <= kLargestNumber ? static_cast<qint32>(inside) : -1,
                static_cast<qint32>(std::min<qint64>(at, std::numeric_limits<qint32>::max())));
        }
    }
    m_objectStreams.insert(number, result);
    return result.get();
}

std::optional<File::Object> File::objectIn(const Place& place, qint64 number) {
    // A stream of objects cannot be in one itself.
    if (const auto outer = m_places.find(place.at); !outer || outer->isInStream)
        return {};
    const ObjectStream* const all = objectStream(place.at);
    if (!all)
        return {};
    const auto isIt = [&](const auto& each) { return each.first == number; };
    auto it = all->objects.end();
    if (place.index >= 0 && place.index < qint64(all->objects.size()))
        it = all->objects.begin() + place.index;
    if (it == all->objects.end() || !isIt(*it))
        return {};
    if (it->second >= all->bytes.size())
        return {};
    if (m_workLeft < 0)
        return Object{};
    Lexer lexer(all->bytes, Lexer::References::Read, it->second);
    auto value = read(lexer, kWorkForText);
    if (m_workLeft < 0)
        return Object{};
    if (!value)
        return {};
    return Object{std::move(*value), {}};
}

std::optional<Unpacked> File::unpacked(const Stream& stream) {
    const Dictionary& dictionary = *stream.dictionary;
    const Value filter = resolved(dictionary, "Filter");
    const Value parameters = resolved(dictionary, "DecodeParms");
    std::vector<std::pair<QByteArray, Value>> steps;
    if (const Array* const all = filter.array()) {
        const Array* const each = parameters.array();
        if (all->size() > kMostFilters)
            return {};
        for (std::size_t i = 0; i < all->size(); ++i)
            steps.emplace_back(resolved((*all)[i]).name(),
                               each && i < each->size() ? resolved((*each)[i]) : Value{});
    } else if (!filter.isNull()) {
        steps.emplace_back(filter.name(), parameters.array() && !parameters.array()->empty()
                                              ? resolved(parameters.array()->front())
                                              : parameters);
    }
    Unpacked result{stream.packed.toByteArray()};
    m_workLeft -= stream.packed.size();
    if (m_workLeft < 0) {
        m_isTooLarge = true;
        return Unpacked{{}, false, true};
    }
    for (const auto& [name, wanted] : steps) {
        const qsizetype limit = std::min<qint64>(m_workLeft, kMostOfOneStream);
        if (limit <= 0) {
            m_isTooLarge = true;
            return Unpacked{{}, false, true};
        }
        static const Dictionary none;
        const Dictionary& options = wanted.dictionary() ? *wanted.dictionary() : none;
        const auto option = [&](const char* key, qint64 otherwise) {
            return resolved(options, key).integer().value_or(otherwise);
        };
        Unpacked next;
        if (name == "FlateDecode" || name == "Fl")
            next = fromFlate(result.bytes, limit);
        else if (name == "LZWDecode" || name == "LZW")
            next = fromLzw(result.bytes, option("EarlyChange", 1) != 0, limit);
        else if (name == "ASCII85Decode" || name == "A85")
            next = fromAscii85(result.bytes, limit);
        else if (name == "ASCIIHexDecode" || name == "AHx")
            next = fromAsciiHex(result.bytes, limit);
        else if (name == "RunLengthDecode" || name == "RL")
            next = fromRunLength(result.bytes, limit);
        else if (name == "Crypt") // only "Identity" is possible without encryption
            continue;
        else
            return {};
        m_workLeft -= next.bytes.size();
        if (name == "FlateDecode" || name == "Fl" || name == "LZWDecode" || name == "LZW") {
            const Unpacked plain = unpredicted(
                std::move(next.bytes), {option("Predictor", 1), option("Colors", 1),
                                        option("BitsPerComponent", 8), option("Columns", 1)});
            next.bytes = plain.bytes;
            next.isWhole = next.isWhole && plain.isWhole;
        }
        m_isTooLarge = m_isTooLarge || next.isTooLarge;
        next.isWhole = next.isWhole && result.isWhole;
        next.isTooLarge = next.isTooLarge || result.isTooLarge;
        result = std::move(next);
    }
    return result;
}

// ---- Pages

bool File::findCatalog() {
    m_catalog = pointerTo(resolved(m_trailer, "Root"));
    return m_catalog != nullptr;
}

void File::findPages() {
    struct Node {
        Value value;
        std::shared_ptr<const Page> from; // the same for all kids of one list
    };
    std::vector<Node> next{{entry(*m_catalog, "Pages"), std::make_shared<const Page>()}};
    QSet<qint64> seen;
    // Lists of kids that are done, for a kid inside its own list has no number. They are kept, so
    // that no other list gets the place in memory of one of them.
    std::vector<Value> lists;
    QSet<const Array*> seenLists;
    m_isStrange = false;
    while (!next.empty()) {
        const Node node = std::move(next.back());
        next.pop_back();
        if (const Reference* const reference = node.value.reference()) {
            if (seen.contains(reference->number))
                continue;
            seen.insert(reference->number);
        }
        Page page = *node.from;
        page.dictionary = pointerTo(resolved(node.value));
        if (!page.dictionary)
            continue;
        const auto take = [&](const char* key, Value& into) {
            if (Value own = resolved(*page.dictionary, key); !own.isNull())
                into = std::move(own);
        };
        take("Resources", page.resources);
        take("MediaBox", page.mediaBox);
        take("CropBox", page.cropBox);
        take("Rotate", page.rotate);
        const Value kids = resolved(*page.dictionary, "Kids");
        if (const Array* const all = kids.array()) {
            if (seenLists.contains(all))
                continue;
            seenLists.insert(all);
            lists.push_back(kids);
            // Each waits with all that it takes over from above, also if it turns out to be no
            // page.
            if (!charge(kKid * std::ssize(*all)))
                break;
            const auto from = std::make_shared<const Page>(std::move(page));
            for (auto it = all->rbegin(); it != all->rend(); ++it)
                next.push_back({*it, from});
        } else {
            m_pages.push_back(std::move(page));
        }
    }
    // A page or what it is made of is not where the table says, so nor may the rest be.
    if (m_isStrange && !m_isRepaired)
        m_pages.clear();
}

} // namespace hobel::io::pdf
