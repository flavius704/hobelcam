// SPDX-License-Identifier: EUPL-1.2
#include "io/xml.h"

#include "doc/document.h"
#include "io/hbl_format.h"

#include <QUtf8StringView>

#include <algorithm>
#include <cstring>
#include <utility>

namespace hobel::io {

namespace {

constexpr int kDeepest = 64;

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// Everything a name can hold, and more: isXmlName() decides.
bool endsName(char c) {
    return isSpace(c) || c == '=' || c == '/' || c == '>' || c == '<' || c == '"' || c == '\'' ||
           c == '&';
}

bool isXmlCharacter(char32_t c) {
    return c == U'\t' || c == U'\n' || c == U'\r' || (c >= 0x20 && c <= 0xD7FF) ||
           (c >= 0xE000 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0x10FFFF);
}

struct QualifiedName {
    QByteArrayView prefix;
    QByteArrayView name;
};
std::optional<QualifiedName> parts(QByteArrayView qualified) {
    const qsizetype colon = qualified.indexOf(':');
    const QByteArrayView prefix = colon < 0 ? QByteArrayView() : qualified.first(colon);
    const QByteArrayView name = qualified.sliced(colon + 1);
    if ((colon >= 0 && !isXmlName(QString::fromUtf8(prefix))) ||
        !isXmlName(QString::fromUtf8(name)))
        return std::nullopt;
    return QualifiedName{prefix, name};
}

bool isDeclaration(const XmlAttribute& attribute) {
    return attribute.prefix == "xmlns" || (attribute.prefix.isEmpty() && attribute.name == "xmlns");
}

} // namespace

XmlReader::XmlReader(QByteArrayView text) : m_text(text) {}

XmlReader::Token XmlReader::fail(const char* code, const QString& message, qint64 at) {
    if (!m_error) {
        m_error = FileError{QString::fromLatin1(code), message, {}};
        m_error->offset = at;
    }
    return Token::Failed;
}

XmlReader::Token XmlReader::wrong(const char* problem, qint64 at) {
    return fail("invalid_xml", QStringLiteral("This is not XML: %1.").arg(QLatin1String(problem)),
                at);
}

bool XmlReader::at(const char* text) const {
    return m_text.sliced(m_at).startsWith(QByteArrayView(text));
}

bool XmlReader::skipSpace() {
    const qint64 before = m_at;
    while (m_at < m_text.size() && isSpace(m_text[m_at]))
        ++m_at;
    return m_at > before;
}

QByteArrayView XmlReader::readName() {
    const qint64 begin = m_at;
    while (m_at < m_text.size() && !endsName(m_text[m_at]))
        ++m_at;
    return m_text.sliced(begin, m_at - begin);
}

// Characters no XML may hold, wherever they are.
bool XmlReader::checkText() {
    if (!QUtf8StringView(m_text.data(), m_text.size()).isValidUtf8()) {
        wrong("it is not valid UTF-8", 0);
        return false;
    }
    if (m_text.startsWith("\xEF\xBB\xBF")) {
        wrong("it starts with a byte order mark", 0);
        return false;
    }
    for (qint64 i = 0; i < m_text.size(); ++i) {
        const auto byte = static_cast<unsigned char>(m_text[i]);
        const bool control = byte < 0x20 && !isSpace(m_text[i]);
        // U+FFFE and U+FFFF. The text is valid, so there are two more bytes.
        const bool noncharacter = byte == 0xEF && m_text[i + 1] == '\xBF' &&
                                  static_cast<unsigned char>(m_text[i + 2]) >= 0xBE;
        if (control || noncharacter) {
            wrong("it has a character that XML does not allow", i);
            return false;
        }
    }
    return true;
}

// <?xml version="1.0" encoding="UTF-8" standalone="yes"?>, where only the version is
// required.
bool XmlReader::readDeclaration() {
    const qint64 begin = m_at;
    const qsizetype end = m_text.indexOf("?>", m_at);
    if (end < 0) {
        wrong("the XML declaration has no end", begin);
        return false;
    }
    m_at += qint64(std::strlen("<?xml"));
    const char* const names[] = {"version", "encoding", "standalone"};
    int next = 0; // of the names
    while (true) {
        const bool space = skipSpace();
        if (m_at >= end)
            break;
        const QByteArrayView name = readName();
        int which = next;
        while (which < 3 && name != QByteArrayView(names[which]))
            ++which;
        skipSpace();
        const bool equals = m_at < end && m_text[m_at] == '=';
        m_at += equals ? 1 : 0;
        skipSpace();
        const char quote = m_at < end ? m_text[m_at] : '\0';
        const qsizetype close =
            quote == '"' || quote == '\'' ? m_text.indexOf(quote, m_at + 1) : -1;
        if (!space || !equals || close < 0 || close >= end || which == 3 ||
            (next == 0 && which != 0)) {
            wrong("the XML declaration is wrong", begin);
            return false;
        }
        const QByteArrayView value = m_text.sliced(m_at + 1, close - m_at - 1);
        if (which == 0 && value != "1.0") {
            fail("unsupported", QStringLiteral("Only XML 1.0 can be read."), m_at + 1);
            return false;
        }
        if (which == 1 && value.compare("UTF-8", Qt::CaseInsensitive) != 0) {
            fail("unsupported", QStringLiteral("Only XML in UTF-8 can be read."), m_at + 1);
            return false;
        }
        if (which == 2 && value != "yes" && value != "no") {
            wrong("the XML declaration is wrong", m_at + 1);
            return false;
        }
        m_at = close + 1;
        next = which + 1;
    }
    if (next == 0) {
        wrong("the XML declaration has no version", begin);
        return false;
    }
    m_at = end + 2;
    return true;
}

bool XmlReader::readComment() {
    const qint64 begin = m_at;
    m_at += qint64(std::strlen("<!--"));
    const qsizetype dashes = m_text.indexOf("--", m_at);
    if (dashes < 0 || dashes + 2 >= m_text.size() || m_text[dashes + 2] != '>') {
        wrong(dashes < 0 ? "a comment has no end" : "a comment contains \"--\"", begin);
        return false;
    }
    m_at = dashes + 3;
    m_comments = true;
    return true;
}

XmlReader::Token XmlReader::next() {
    if (m_error)
        return Token::Failed;
    if (!m_started) {
        m_started = true;
        if (!checkText())
            return Token::Failed;
        if (at("<?xml") && m_text.size() > 5 && isSpace(m_text[5]) && !readDeclaration())
            return Token::Failed;
    }
    if (m_empty) {
        m_empty = false;
        m_closing = true;
        return Token::End;
    }
    if (m_closing) {
        m_closing = false;
        for (; m_bindings.size() > m_open.back().bindings; m_bindings.pop_back())
            m_uris[m_bindings.back()].pop_back();
        m_open.pop_back();
    }

    while (true) {
        skipSpace();
        if (m_at >= m_text.size()) {
            if (m_rootSeen && m_open.empty())
                return Token::Finished;
            return wrong(m_rootSeen ? "an element has no end" : "it has no root element", m_at);
        }
        if (!at("<!--"))
            break;
        if (!readComment())
            return Token::Failed;
    }

    m_offset = m_at;
    if (m_text[m_at] != '<') {
        if (m_open.empty())
            return wrong("there is text outside the root element", m_at);
        return fail("unsupported", QStringLiteral("There is text between the elements."), m_at);
    }
    if (at("<?"))
        return fail("unsupported", QStringLiteral("Processing instructions cannot be read."), m_at);
    if (at("<!DOCTYPE"))
        return fail("unsupported", QStringLiteral("Document types cannot be read."), m_at);
    if (at("<![CDATA[") && !m_open.empty())
        return fail("unsupported", QStringLiteral("There is text between the elements."), m_at);

    if (at("</")) {
        m_at += 2;
        const QByteArrayView name = readName();
        skipSpace();
        if (m_open.empty() || name != m_open.back().qualified)
            return wrong("an element ends that is not open", m_offset);
        if (m_at >= m_text.size() || m_text[m_at] != '>')
            return wrong("the end of an element is wrong", m_offset);
        ++m_at;
        m_closing = true;
        return Token::End;
    }

    ++m_at;
    if (m_rootSeen && m_open.empty())
        return wrong("it has a second root element", m_offset);
    if (depth() >= kDeepest) {
        fail("limit",
             QStringLiteral("Elements are nested deeper than the %1 levels allowed.").arg(kDeepest),
             m_offset);
        m_error->measured = kDeepest + 1;
        m_error->allowed = kDeepest;
        return Token::Failed;
    }
    m_rootSeen = true;
    Element element;
    element.qualified = readName();
    element.bindings = m_bindings.size();
    if (!parts(element.qualified))
        return wrong("an element has no valid name", m_offset);
    m_open.push_back(std::move(element));
    if (!readAttributes(m_empty) || !resolve())
        return Token::Failed;
    return Token::Start;
}

bool XmlReader::readAttributes(bool& empty) {
    m_attributes.clear();
    while (true) {
        const bool space = skipSpace();
        if (at(">")) {
            ++m_at;
            return true;
        }
        if (at("/>")) {
            m_at += 2;
            empty = true;
            return true;
        }
        const qint64 begin = m_at;
        const auto name = parts(readName());
        if (!space || !name) {
            wrong("the start of an element is wrong", begin);
            return false;
        }
        skipSpace();
        if (!at("=")) {
            wrong("an attribute has no value", begin);
            return false;
        }
        ++m_at;
        skipSpace();
        if (qint64(m_attributes.size()) >= kMostAttributes) {
            fail("limit",
                 QStringLiteral("An element has more than the %1 attributes allowed.")
                     .arg(kMostAttributes),
                 begin);
            m_error->measured = kMostAttributes + 1;
            m_error->allowed = kMostAttributes;
            return false;
        }
        XmlAttribute attribute;
        attribute.prefix = name->prefix;
        attribute.name = name->name;
        if (!readValue(attribute))
            return false;
        m_attributes.push_back(std::move(attribute));
    }
}

bool XmlReader::readValue(XmlAttribute& attribute) {
    if (!at("\"") && !at("'")) {
        wrong("the value of an attribute has no quotes", m_at);
        return false;
    }
    const qint64 begin = m_at + 1;
    const qsizetype end = m_text.indexOf(m_text[m_at], begin);
    if (end < 0) {
        wrong("the value of an attribute has no end", m_at);
        return false;
    }
    attribute.offset = begin;
    attribute.size = end - begin;
    if (attribute.size > kLargestAttribute) {
        fail("limit",
             QStringLiteral("An attribute has %1 bytes, and at most %2 are allowed.")
                 .arg(QString::number(attribute.size), QString::number(kLargestAttribute)),
             begin);
        m_error->measured = attribute.size;
        m_error->allowed = kLargestAttribute;
        return false;
    }
    const QByteArrayView raw = m_text.sliced(begin, attribute.size);
    if (const qsizetype less = raw.indexOf('<'); less >= 0) {
        wrong("the value of an attribute contains \"<\"", begin + less);
        return false;
    }
    const bool plain = std::ranges::none_of(
        raw, [](char c) { return c == '&' || c == '\t' || c == '\n' || c == '\r'; });
    if (plain) {
        // Outlines are most of a file, so they are not copied.
        attribute.value = QByteArray::fromRawData(raw.data(), raw.size());
        m_at = end + 1;
        return true;
    }
    attribute.value.reserve(raw.size());
    for (m_at = begin; m_at < end;) {
        const char c = m_text[m_at];
        if (c == '&') {
            if (!readReference(end, attribute.value))
                return false;
            continue;
        }
        // A line end is one LF, and what is not written as a reference becomes a space.
        if (c == '\r' && m_at + 1 < end && m_text[m_at + 1] == '\n')
            ++m_at;
        attribute.value += isSpace(c) ? ' ' : c;
        ++m_at;
    }
    ++m_at;
    return true;
}

bool XmlReader::readReference(qint64 end, QByteArray& out) {
    const qint64 begin = m_at;
    const auto refuse = [&] {
        wrong("an attribute has a wrong reference", begin);
        return false;
    };
    const qsizetype semicolon = m_text.first(end).indexOf(';', begin);
    if (semicolon < 0)
        return refuse();
    const QByteArrayView name = m_text.sliced(begin + 1, semicolon - begin - 1);
    m_at = semicolon + 1;
    constexpr std::pair<const char*, char> kNamed[] = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}};
    for (const auto& [known, character] : kNamed) {
        if (name == QByteArrayView(known)) {
            out += character;
            return true;
        }
    }
    if (!name.startsWith('#'))
        return refuse();
    const bool hex = name.startsWith("#x");
    const QByteArrayView digits = name.sliced(hex ? 2 : 1);
    char32_t character = 0;
    for (const char digit : digits) {
        const int value = digit >= '0' && digit <= '9'          ? digit - '0'
                          : hex && digit >= 'a' && digit <= 'f' ? digit - 'a' + 10
                          : hex && digit >= 'A' && digit <= 'F' ? digit - 'A' + 10
                                                                : -1;
        if (value < 0 || character > 0x10FFFF)
            return refuse();
        character = character * (hex ? 16 : 10) + char32_t(value);
    }
    if (digits.isEmpty() || !isXmlCharacter(character))
        return refuse();
    out += QString::fromUcs4(&character, 1).toUtf8();
    return true;
}

const QString* XmlReader::uriOf(QByteArrayView prefix) const {
    const auto uris = m_uris.constFind(prefix);
    return uris == m_uris.cend() || uris->empty() ? nullptr : &uris->back();
}

namespace {

constexpr qsizetype kShortUri = 64; // characters

// Of an element's attributes. A URI can be megabytes long and stand for thousands of
// elements, so only short ones are compared by their characters.
bool isSameUri(const QString& a, const QString& b) {
    return a.constData() == b.constData() || (a.size() <= kShortUri && a == b);
}

} // namespace

// Gives the element and its attributes their namespaces.
bool XmlReader::resolve() {
    const QString xml = QLatin1String(kXmlNamespace);
    const QString xmlns = QLatin1String(doc::kXmlnsNamespace);
    for (XmlAttribute& attribute : m_attributes) {
        if (!isDeclaration(attribute))
            continue;
        const bool standard = attribute.prefix.isEmpty(); // for names without a prefix
        const QByteArrayView prefix = standard ? QByteArrayView() : attribute.name;
        const QString uri = QString::fromUtf8(attribute.value);
        const bool isXml = prefix == "xml";
        if (prefix == "xmlns" || uri == xmlns || (uri == xml) != isXml ||
            (uri.isEmpty() && !standard)) {
            wrong("a namespace cannot be declared like that", attribute.offset);
            return false;
        }
        attribute.namespaceUri = xmlns;
        if (!isXml) {
            m_bindings.push_back(prefix);
            m_uris[prefix].push_back(uri.size() > kShortUri ? *m_longUris.insert(uri) : uri);
        }
    }
    const auto find = [&](QByteArrayView prefix, QString& uri) {
        if (prefix == "xml") {
            uri = xml;
            return true;
        }
        if (const QString* bound = uriOf(prefix)) {
            uri = *bound;
            return true;
        }
        return prefix.isEmpty();
    };
    Element& element = m_open.back();
    const auto own = parts(element.qualified);
    element.name = own->name;
    if (!find(own->prefix, element.namespaceUri)) {
        wrong("a namespace prefix is not declared", m_offset);
        return false;
    }
    for (std::size_t i = 0; i < m_attributes.size(); ++i) {
        XmlAttribute& attribute = m_attributes[i];
        if (!isDeclaration(attribute) && !attribute.prefix.isEmpty() &&
            !find(attribute.prefix, attribute.namespaceUri)) {
            wrong("a namespace prefix is not declared", attribute.offset);
            return false;
        }
        // At most kMostAttributes, so comparing each with each is fine.
        for (std::size_t before = 0; before < i; ++before) {
            const XmlAttribute& other = m_attributes[before];
            if (other.name == attribute.name &&
                isSameUri(other.namespaceUri, attribute.namespaceUri)) {
                wrong("an attribute is there twice", attribute.offset);
                return false;
            }
        }
    }
    return true;
}

} // namespace hobel::io
