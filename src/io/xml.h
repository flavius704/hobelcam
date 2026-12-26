// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/zip.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QHash>
#include <QSet>
#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

// The XML of vectors.svg in .hbl files: elements and attributes with namespaces, comments
// and white space. Text, CDATA, document types and processing instructions are refused.
//
// Qt's reader cannot be used here. It gives neither the size of an attribute as written,
// which docs/hbl-format.md limits, nor a way to stop before it has stored every attribute of
// an element.
namespace hobel::io {

struct XmlAttribute {
    QByteArrayView prefix; // empty for none. For a declaration "xmlns", or empty with name "xmlns"
    QByteArrayView name;   // without the prefix. For a declaration, what is declared
    QString namespaceUri;  // empty for none, doc::kXmlnsNamespace for a declaration
    // Escapes replaced, valid as long as the text.
    QByteArray value;
    qint64 size = 0;   // as written, between the quotes
    qint64 offset = 0; // of the value
};

class XmlReader {
public:
    enum class Token {
        Start, // of an element. An empty one <a/> gives Start and End
        End,
        Finished, // after the root element
        Failed,
    };

    // The text must outlive the reader.
    explicit XmlReader(QByteArrayView text);

    // After Finished and Failed it gives the same again.
    Token next();

    // Of the element that started or ended.
    const QString& namespaceUri() const { return m_open.back().namespaceUri; }
    QByteArrayView name() const { return m_open.back().name; }
    qint64 offset() const { return m_offset; }
    int depth() const { return int(m_open.size()); } // 1 for the root
    // Of the element that started, in the order written.
    std::vector<XmlAttribute>& attributes() { return m_attributes; }

    // What the prefix stands for in the element that started. Null if it is not declared
    // there or around it, and for "xml".
    const QString* uriOf(QByteArrayView prefix) const;

    bool hadComments() const { return m_comments; }

    // Codes: invalid_xml, limit, and unsupported for XML the format leaves out. With an
    // offset, without an entry.
    const std::optional<FileError>& error() const { return m_error; }

private:
    struct Element {
        QByteArrayView qualified; // as written
        QByteArrayView name;
        QString namespaceUri;
        std::size_t bindings = 0; // how many there were before it
    };

    Token fail(const char* code, const QString& message, qint64 at);
    Token wrong(const char* problem, qint64 at);
    bool at(const char* text) const;
    bool skipSpace();
    // Empty if there is no name.
    QByteArrayView readName();
    bool checkText();
    bool readDeclaration();
    bool readComment();
    bool readAttributes(bool& empty);
    bool readValue(XmlAttribute& attribute);
    bool readReference(qint64 end, QByteArray& out);
    bool resolve();

    QByteArrayView m_text;
    qint64 m_at = 0;
    qint64 m_offset = 0;
    bool m_started = false;
    bool m_rootSeen = false;
    bool m_closing = false; // the last token was End, so its element is still in m_open
    bool m_empty = false;   // the last token was the start of an empty element
    bool m_comments = false;
    std::vector<Element> m_open;
    std::vector<QByteArrayView> m_bindings;             // the prefixes, in the order declared
    QHash<QByteArrayView, std::vector<QString>> m_uris; // by prefix, the innermost last
    QSet<QString> m_longUris;                           // so that equal ones are the same memory
    std::vector<XmlAttribute> m_attributes;
    std::optional<FileError> m_error;
};

} // namespace hobel::io
