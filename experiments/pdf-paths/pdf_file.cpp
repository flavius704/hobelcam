// SPDX-License-Identifier: EUPL-1.2
#include "pdf_file.h"

#include "io/inflate.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace pdf {

namespace {

constexpr int kDeepest = 100;
constexpr qsizetype kLargest = qsizetype{256} << 20;

bool isSpace(char c) {
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0';
}

bool isDelimiter(char c) {
    return QByteArrayView("()<>[]{}/%").contains(c);
}

int hexValue(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int byteAt(QByteArrayView bytes, qsizetype i) {
    return static_cast<unsigned char>(bytes[i]);
}

int integer(const Object& object, int otherwise = 0) {
    const double* n = object.number();
    return n && std::abs(*n) < 2e9 ? static_cast<int>(*n) : otherwise;
}

std::optional<QByteArray> fromAscii85(QByteArrayView in) {
    QByteArray out;
    quint64 group = 0;
    int have = 0;
    for (const char c : in) {
        if (isSpace(c))
            continue;
        if (c == '~')
            break;
        if (c == 'z' && have == 0) {
            out.append(4, '\0');
            continue;
        }
        if (c < '!' || c > 'u')
            return std::nullopt;
        group = group * 85 + static_cast<quint64>(c - '!');
        if (++have == 5) {
            for (int shift = 24; shift >= 0; shift -= 8)
                out.append(static_cast<char>((group >> shift) & 0xFF));
            group = 0;
            have = 0;
        }
    }
    if (have == 1)
        return std::nullopt;
    if (have > 0) {
        for (int i = have; i < 5; ++i)
            group = group * 85 + 84;
        for (int i = 0; i < have - 1; ++i)
            out.append(static_cast<char>((group >> (24 - 8 * i)) & 0xFF));
    }
    return out;
}

QByteArray fromHex(QByteArrayView in) {
    QByteArray out;
    int high = -1;
    for (const char c : in) {
        if (c == '>')
            break;
        const int value = hexValue(c);
        if (value < 0)
            continue;
        if (high < 0) {
            high = value;
        } else {
            out.append(static_cast<char>(high * 16 + value));
            high = -1;
        }
    }
    if (high >= 0)
        out.append(static_cast<char>(high * 16));
    return out;
}

// The predictors of PNG (RFC 2083, chapter 6), one tag byte before every row.
std::optional<QByteArray> withoutPredictor(const QByteArray& in, qsizetype row, qsizetype pixel) {
    if (row <= 0 || pixel <= 0)
        return std::nullopt;
    QByteArray out;
    QByteArray above(row, '\0');
    for (qsizetype at = 0; at + 1 < in.size(); at += row + 1) {
        QByteArray line = in.sliced(at + 1, std::min(row, in.size() - at - 1));
        for (qsizetype i = 0; i < line.size(); ++i) {
            const int left = i >= pixel ? byteAt(line, i - pixel) : 0;
            const int up = byteAt(above, i);
            const int corner = i >= pixel ? byteAt(above, i - pixel) : 0;
            int guess = 0;
            switch (in[at]) {
            case 0:
                break;
            case 1:
                guess = left;
                break;
            case 2:
                guess = up;
                break;
            case 3:
                guess = (left + up) / 2;
                break;
            case 4: {
                const int p = left + up - corner;
                const int a = std::abs(p - left), b = std::abs(p - up), c = std::abs(p - corner);
                guess = a <= b && a <= c ? left : b <= c ? up : corner;
                break;
            }
            default:
                return std::nullopt;
            }
            line[i] = static_cast<char>(byteAt(line, i) + guess);
        }
        out += line;
        line.resize(row, '\0');
        above = line;
    }
    return out;
}

} // namespace

QByteArray Object::name() const {
    const auto* n = std::get_if<Name>(&value);
    return n ? n->text : QByteArray();
}

QByteArray Object::word() const {
    const auto* w = std::get_if<Word>(&value);
    return w ? w->text : QByteArray();
}

const Array* Object::array() const {
    const auto* a = std::get_if<std::shared_ptr<Array>>(&value);
    return a ? a->get() : nullptr;
}

const Dict* Object::dict() const {
    if (const auto* d = std::get_if<std::shared_ptr<Dict>>(&value))
        return d->get();
    const Stream* s = stream();
    return s ? s->dict.get() : nullptr;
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

bool Lexer::atEnd() {
    skipSpace();
    return m_at >= m_bytes.size();
}

QByteArray Lexer::literalString() {
    QByteArray out;
    int open = 1;
    for (++m_at; m_at < m_bytes.size(); ++m_at) {
        char c = m_bytes[m_at];
        if (c == '(') {
            ++open;
        } else if (c == ')') {
            if (--open == 0) {
                ++m_at;
                break;
            }
        } else if (c == '\\' && m_at + 1 < m_bytes.size()) {
            c = m_bytes[++m_at];
            if (c >= '0' && c <= '7') {
                int value = 0;
                for (int i = 0;
                     i < 3 && m_at < m_bytes.size() && m_bytes[m_at] >= '0' && m_bytes[m_at] <= '7';
                     ++i)
                    value = value * 8 + (m_bytes[m_at++] - '0');
                --m_at;
                out.append(static_cast<char>(value & 0xFF));
                continue;
            }
            if (c == '\r' || c == '\n') {
                if (c == '\r' && m_at + 1 < m_bytes.size() && m_bytes[m_at + 1] == '\n')
                    ++m_at;
                continue;
            }
            const qsizetype escape = QByteArrayView("nrtbf").indexOf(c);
            if (escape >= 0)
                c = "\n\r\t\b\f"[escape];
        }
        out.append(c);
    }
    return out;
}

QByteArray Lexer::hexString() {
    const qsizetype end = m_bytes.indexOf('>', m_at);
    const qsizetype stop = end < 0 ? m_bytes.size() : end;
    const QByteArray out = fromHex(m_bytes.sliced(m_at + 1, stop - m_at - 1));
    m_at = std::min(stop + 1, m_bytes.size());
    return out;
}

Object Lexer::numberOrWord() {
    const qsizetype start = m_at;
    while (m_at < m_bytes.size() && !isSpace(m_bytes[m_at]) && !isDelimiter(m_bytes[m_at]))
        ++m_at;
    if (m_at == start) // a stray ")" or "}"
        ++m_at;
    const QByteArray text = m_bytes.sliced(start, m_at - start).toByteArray();
    const char first = text.front();
    if ((first >= '0' && first <= '9') || first == '-' || first == '+' || first == '.') {
        bool isNumber = false;
        const double value = text.toDouble(&isNumber);
        // PDF has neither exponents nor infinity.
        if (isNumber && std::isfinite(value) && !text.contains('e') && !text.contains('E'))
            return {value};
    }
    if (text == "true" || text == "false")
        return {text == "true"};
    if (text == "null")
        return {};
    return {Word{text}};
}

std::optional<Object> Lexer::next(int depth) {
    if (atEnd())
        return std::nullopt;
    const char c = m_bytes[m_at];
    const bool isPair = m_at + 1 < m_bytes.size() && m_bytes[m_at + 1] == c;
    if (c == '/') {
        QByteArray name;
        for (++m_at;
             m_at < m_bytes.size() && !isSpace(m_bytes[m_at]) && !isDelimiter(m_bytes[m_at]);
             ++m_at) {
            if (m_bytes[m_at] == '#' && m_at + 2 < m_bytes.size() &&
                hexValue(m_bytes[m_at + 1]) >= 0 && hexValue(m_bytes[m_at + 2]) >= 0) {
                name.append(static_cast<char>(hexValue(m_bytes[m_at + 1]) * 16 +
                                              hexValue(m_bytes[m_at + 2])));
                m_at += 2;
            } else {
                name.append(m_bytes[m_at]);
            }
        }
        return Object{Name{name}};
    }
    if (c == '(')
        return Object{literalString()};
    if (c == '>' && isPair) {
        m_at += 2;
        return Object{Word{QByteArrayLiteral(">>")}};
    }
    if (c == '[' || (c == '<' && isPair)) {
        if (depth >= kDeepest) {
            m_at = m_bytes.size();
            return Object{};
        }
        m_at += c == '[' ? 1 : 2;
        const QByteArray closing = c == '[' ? QByteArrayLiteral("]") : QByteArrayLiteral(">>");
        auto items = std::make_shared<Array>();
        while (auto item = next(depth + 1)) {
            if (item->word() == closing)
                break;
            items->push_back(*std::move(item));
        }
        if (c == '[')
            return Object{std::move(items)};
        auto dict = std::make_shared<Dict>();
        for (std::size_t i = 0; i + 1 < items->size(); i += 2)
            (*dict)[(*items)[i].name()] = std::move((*items)[i + 1]);
        return Object{std::move(dict)};
    }
    if (c == '<')
        return Object{hexString()};
    Object object = numberOrWord();
    if (m_references && object.number()) {
        const qsizetype after = m_at;
        skipSpace();
        if (m_at < m_bytes.size() && m_bytes[m_at] >= '0' && m_bytes[m_at] <= '9') {
            if (numberOrWord().number()) {
                skipSpace();
                if (m_at < m_bytes.size() && m_bytes[m_at] == 'R' &&
                    (m_at + 1 == m_bytes.size() || isSpace(m_bytes[m_at + 1]) ||
                     isDelimiter(m_bytes[m_at + 1]))) {
                    ++m_at;
                    return Object{Reference{integer(object)}};
                }
            }
        }
        m_at = after;
    }
    return object;
}

File::File(QByteArray bytes) : m_bytes(std::move(bytes)) {
    m_shift = std::max<qsizetype>(
        0, m_bytes.first(std::min<qsizetype>(1024, m_bytes.size())).indexOf("%PDF-"));
    const qsizetype start = m_bytes.lastIndexOf("startxref");
    bool isRead = false;
    if (start >= 0) {
        Lexer lexer(m_bytes, start + 9);
        QSet<qsizetype> seen;
        if (const auto at = lexer.next(); at && at->number())
            isRead = readSection(static_cast<qsizetype>(*at->number()), seen);
    }
    if (!isRead || !get(m_trailer, "Root").dict()) {
        note(QStringLiteral("The cross-reference table is damaged; objects were searched for."));
        scan();
    }
    if (m_trailer.contains("Encrypt"))
        note(QStringLiteral("The file is encrypted, which is not supported."));
}

void File::note(const QString& text) const {
    if (!m_notes.contains(text))
        m_notes << text;
}

bool File::readSection(qsizetype at, QSet<qsizetype>& seen) {
    at += m_shift;
    if (at < 0 || at >= m_bytes.size() || seen.contains(at))
        return false;
    seen.insert(at);
    Lexer lexer(m_bytes, at);
    const auto first = lexer.next();
    if (first && first->word() == "xref")
        return readTable(lexer, seen);
    const Object object = objectAt(at - m_shift, -1);
    return object.stream() && readXrefStream(*object.stream(), seen);
}

// What a newer section says stays, so places and trailer entries are only added.
bool File::readTable(Lexer& lexer, QSet<qsizetype>& seen) {
    while (true) {
        const auto first = lexer.next();
        if (!first)
            return false;
        if (first->word() == "trailer")
            break;
        const auto count = lexer.next();
        if (!first->number() || !count || !count->number())
            return false;
        for (int i = 0; i < integer(*count); ++i) {
            const auto offset = lexer.next(), generation = lexer.next(), kind = lexer.next();
            if (!kind || !offset->number())
                return false;
            const int number = integer(*first) + i;
            if (kind->word() == "n" && !m_places.contains(number))
                m_places.insert(number, {1, static_cast<qsizetype>(*offset->number()), 0});
            else if (!m_places.contains(number))
                m_places.insert(number, {});
        }
    }
    lexer.joinReferences(true);
    const auto trailer = lexer.next();
    if (!trailer || !trailer->dict())
        return false;
    const Dict dict = *trailer->dict();
    m_trailer.insert(dict.begin(), dict.end());
    if (const auto hybrid = dict.find("XRefStm"); hybrid != dict.end())
        readSection(integer(hybrid->second, -1), seen);
    if (const auto previous = dict.find("Prev"); previous != dict.end())
        readSection(integer(previous->second, -1), seen);
    return true;
}

bool File::readXrefStream(const Stream& stream, QSet<qsizetype>& seen) {
    const Dict& dict = *stream.dict;
    const auto bytes = data(stream);
    const Object widths = get(dict, "W");
    if (!bytes || !widths.array() || widths.array()->size() < 3)
        return false;
    int width[3] = {};
    for (std::size_t i = 0; i < 3; ++i) {
        width[i] = integer((*widths.array())[i], -1);
        if (width[i] < 0 || width[i] > 8)
            return false;
    }
    const int row = width[0] + width[1] + width[2];
    Array ranges;
    const Object index = get(dict, "Index");
    if (index.array())
        ranges = *index.array();
    else
        ranges = {Object{0.0}, get(dict, "Size")};
    qsizetype at = 0;
    for (std::size_t r = 0; r + 1 < ranges.size() && row > 0; r += 2) {
        for (int i = 0; i < integer(ranges[r + 1]) && at + row <= bytes->size(); ++i) {
            qint64 field[3] = {width[0] == 0 ? 1 : 0, 0, 0};
            for (int f = 0; f < 3; ++f)
                for (int b = 0; b < width[f]; ++b)
                    field[f] = (field[f] << 8) | byteAt(*bytes, at++);
            const int number = integer(ranges[r]) + i;
            if (!m_places.contains(number))
                m_places.insert(number, {field[0] == 1 || field[0] == 2 ? int(field[0]) : 0,
                                         static_cast<qsizetype>(field[1]), int(field[2])});
        }
    }
    m_trailer.insert(dict.begin(), dict.end());
    if (const auto previous = dict.find("Prev"); previous != dict.end())
        readSection(integer(previous->second, -1), seen);
    return true;
}

// The last object of every number counts.
void File::scan() {
    m_places.clear();
    m_loaded.clear();
    m_trailer.clear();
    std::vector<int> packed;
    for (qsizetype at = m_bytes.indexOf(" obj"); at >= 0; at = m_bytes.indexOf(" obj", at + 4)) {
        qsizetype from = at;
        while (from > 0 && m_bytes[from - 1] >= '0' && m_bytes[from - 1] <= '9')
            --from;
        qsizetype number = from;
        while (number > 0 && isSpace(m_bytes[number - 1]))
            --number;
        const qsizetype end = number;
        while (number > 0 && m_bytes[number - 1] >= '0' && m_bytes[number - 1] <= '9')
            --number;
        if (from == at || number == end || end == from)
            continue;
        const int id = m_bytes.sliced(number, end - number).toInt();
        m_places.insert(id, {1, number - m_shift, 0});
        const Object object = objectAt(number - m_shift, id);
        if (!object.dict())
            continue;
        const QByteArray type = get(*object.dict(), "Type").name();
        if (type == "ObjStm")
            packed.push_back(id);
        if (type == "Catalog")
            m_trailer["Root"] = Object{Reference{id}};
    }
    for (const int id : packed) {
        const Object object = load(id);
        const auto bytes = object.stream() ? data(*object.stream()) : std::nullopt;
        if (!bytes)
            continue;
        Lexer lexer(*bytes);
        for (int i = 0; i < integer(get(*object.dict(), "N")); ++i) {
            const auto number = lexer.next(), offset = lexer.next();
            if (!offset || !number->number())
                break;
            m_places.insert(integer(*number), {2, id, i});
            if (const Object inner = load(integer(*number));
                inner.dict() && get(*inner.dict(), "Type").name() == "Catalog")
                m_trailer["Root"] = Object{Reference{integer(*number)}};
        }
    }
    m_loaded.clear();
}

// expected: the number the object should have, or -1.
Object File::objectAt(qsizetype at, int expected) const {
    at += m_shift;
    if (at < 0 || at >= m_bytes.size())
        return {};
    Lexer lexer(m_bytes, at);
    const auto number = lexer.next(), generation = lexer.next(), word = lexer.next();
    if (!word || word->word() != "obj" || !number->number() ||
        (expected >= 0 && integer(*number, -1) != expected))
        return {};
    lexer.joinReferences(true);
    auto object = lexer.next();
    if (!object)
        return {};
    const auto* dict = std::get_if<std::shared_ptr<Dict>>(&object->value);
    if (!dict)
        return *object;
    if (const auto after = lexer.next(); !after || after->word() != "stream")
        return *object;
    qsizetype start = lexer.at();
    if (start < m_bytes.size() && m_bytes[start] == '\r')
        ++start;
    if (start < m_bytes.size() && m_bytes[start] == '\n')
        ++start;
    qsizetype size = integer(get(**dict, "Length"), -1);
    // A wrong length is common in files changed by hand.
    if (size < 0 || size > m_bytes.size() - start ||
        !m_bytes.sliced(start + size, std::min<qsizetype>(16, m_bytes.size() - start - size))
             .trimmed()
             .startsWith("endstream")) {
        const qsizetype end = m_bytes.indexOf("endstream", start);
        size = (end < 0 ? m_bytes.size() : end) - start;
        note(QStringLiteral("A stream has the wrong length."));
    }
    return {Stream{*dict, m_bytes.sliced(start, size)}};
}

Object File::load(int number) const {
    if (const auto known = m_loaded.constFind(number); known != m_loaded.constEnd())
        return *known;
    const Place place = m_places.value(number);
    if (place.kind == 0 || m_loading.contains(number))
        return {};
    m_loading.insert(number);
    Object object;
    if (place.kind == 1) {
        object = objectAt(place.where, number);
    } else if (const Object holder = load(static_cast<int>(place.where)); holder.stream()) {
        if (const auto bytes = data(*holder.stream())) {
            Lexer lexer(*bytes);
            std::optional<Object> id, offset;
            for (int i = 0; i <= place.index; ++i) {
                id = lexer.next();
                offset = lexer.next();
            }
            if (offset && id->number() && integer(*id) == number) {
                lexer.moveTo(integer(get(*holder.dict(), "First")) + integer(*offset));
                lexer.joinReferences(true);
                if (auto inner = lexer.next())
                    object = *std::move(inner);
            }
        }
    }
    m_loading.remove(number);
    m_loaded.insert(number, object);
    return object;
}

Object File::resolve(const Object& object) const {
    Object now = object;
    for (int i = 0; i < 20; ++i) {
        const auto* reference = std::get_if<Reference>(&now.value);
        if (!reference)
            return now;
        now = load(reference->number);
    }
    return {};
}

Object File::get(const Dict& dict, const char* key) const {
    const auto found = dict.find(QByteArray(key));
    return found == dict.end() ? Object{} : resolve(found->second);
}

std::optional<QByteArray> File::data(const Stream& stream) const {
    const auto listOf = [&](const char* key) {
        const Object found = get(*stream.dict, key);
        Array all;
        if (found.array())
            for (const Object& item : *found.array())
                all.push_back(resolve(item));
        else if (!found.isNull())
            all.push_back(found);
        return all;
    };
    const Array filters = listOf("Filter"), parameters = listOf("DecodeParms");
    QByteArray bytes = stream.raw;
    for (std::size_t i = 0; i < filters.size(); ++i) {
        const QByteArray filter = filters[i].name();
        std::optional<QByteArray> next;
        if (filter == "FlateDecode" || filter == "Fl") {
            // Two bytes of zlib header (RFC 1950). What unpacked before a fault is used.
            auto unpacked = hobel::io::inflate(
                QByteArrayView(bytes).sliced(std::min<qsizetype>(2, bytes.size())), kLargest);
            if (unpacked.status != hobel::io::InflateStatus::Done)
                note(QStringLiteral("A compressed stream is damaged."));
            next = std::move(unpacked.bytes);
            const Dict* how = i < parameters.size() ? parameters[i].dict() : nullptr;
            if (const int predictor = how ? integer(get(*how, "Predictor"), 1) : 1;
                predictor >= 10) {
                const qsizetype bits = qsizetype{integer(get(*how, "Colors"), 1)} *
                                       integer(get(*how, "BitsPerComponent"), 8);
                next = withoutPredictor(*next, (integer(get(*how, "Columns"), 1) * bits + 7) / 8,
                                        std::max<qsizetype>(1, bits / 8));
            } else if (predictor != 1) {
                next.reset();
            }
        } else if (filter == "ASCII85Decode" || filter == "A85") {
            next = fromAscii85(bytes);
        } else if (filter == "ASCIIHexDecode" || filter == "AHx") {
            next = fromHex(bytes);
        }
        if (!next) {
            note(QStringLiteral("A stream packed with %1 cannot be read.")
                     .arg(QString::fromLatin1(filter)));
            return std::nullopt;
        }
        bytes = *std::move(next);
    }
    return bytes;
}

} // namespace pdf
