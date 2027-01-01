// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/zip.h"

#include <QByteArrayView>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>

#include <cstddef>
#include <optional>
#include <vector>

// The elements of an SVG file of another program. The strict reader for .hbl files is in
// xml.h; this one takes what programs write: document types with entities, other encodings,
// prefixes nobody declared, and files that end too early.
namespace hobel::io {

enum class SvgNamespace { Svg, XLink, Inkscape, Sodipodi, Illustrator, Serif, Hobel, Other };

struct SvgAttribute {
    SvgNamespace space; // Svg for a name without a prefix
    QString name;
    QString value;
};

struct SvgNode {
    static constexpr std::size_t kNone = static_cast<std::size_t>(-1);

    SvgNamespace space = SvgNamespace::Svg;
    QString name;
    std::vector<SvgAttribute> attributes;
    bool hasOthers = false; // attributes of programs that are not in SvgNamespace
    QString text;           // only of <style>
    QString id;
    QSet<QString> classes;
    std::size_t parent = kNone;
    std::size_t firstChild = kNone;
    std::size_t nextSibling = kNone;

    // Null if there is none.
    const QString* attribute(QStringView wanted, SvgNamespace in = SvgNamespace::Svg) const;
    // Empty if there is none.
    QString value(QStringView wanted, SvgNamespace in = SvgNamespace::Svg) const;
    bool is(QStringView wanted) const { return space == SvgNamespace::Svg && name == wanted; }
};

struct SvgTree {
    std::vector<SvgNode> nodes;       // in the order of the file, the root first
    QHash<QString, std::size_t> byId; // the first one with that id
    QString comments;                 // before the root. Programs put their name there
    QStringList namespaces;           // declared at the root
    bool cutShort = false;
    std::optional<FileError> error;
};

// Codes: not_svg, damaged with the line, limit.
SvgTree readSvgTree(QByteArrayView file, qint64 mostNodes);

} // namespace hobel::io
