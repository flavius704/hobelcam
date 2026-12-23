// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_tree.h"

#include <QXmlStreamReader>

#include <algorithm>
#include <utility>

namespace hobel::io {

namespace {

// Drawing goes down the tree with a function that calls itself.
constexpr std::size_t kDeepestNode = 256;

SvgNamespace spaceOf(QStringView uri) {
    if (uri == u"http://www.w3.org/2000/svg")
        return SvgNamespace::Svg;
    if (uri == u"http://www.w3.org/1999/xlink")
        return SvgNamespace::XLink;
    if (uri == u"http://www.inkscape.org/namespaces/inkscape")
        return SvgNamespace::Inkscape;
    if (uri == u"http://sodipodi.sourceforge.net/DTD/sodipodi-0.dtd")
        return SvgNamespace::Sodipodi;
    if (uri.startsWith(u"http://ns.adobe.com/AdobeIllustrator/"))
        return SvgNamespace::Illustrator;
    if (uri == u"http://www.serif.com/")
        return SvgNamespace::Serif;
    return SvgNamespace::Other;
}

// What a prefix means that nobody declared, which happens in files edited by hand or put
// together by scripts.
SvgNamespace usualMeaning(QStringView prefix) {
    if (prefix.isEmpty() || prefix == u"svg")
        return SvgNamespace::Svg;
    if (prefix == u"xlink")
        return SvgNamespace::XLink;
    if (prefix == u"inkscape")
        return SvgNamespace::Inkscape;
    if (prefix == u"sodipodi")
        return SvgNamespace::Sodipodi;
    if (prefix == u"serif")
        return SvgNamespace::Serif;
    return SvgNamespace::Other;
}

class Namespaces {
public:
    void declare(const QString& prefix, QStringView uri) {
        m_declared.emplace_back(prefix, spaceOf(uri));
    }
    SvgNamespace of(QStringView prefix) const {
        const auto found = std::find_if(m_declared.rbegin(), m_declared.rend(),
                                        [&](const auto& d) { return d.first == prefix; });
        return found != m_declared.rend() ? found->second : usualMeaning(prefix);
    }
    std::size_t count() const { return m_declared.size(); }
    void backTo(std::size_t count) { m_declared.resize(count); }

private:
    std::vector<std::pair<QString, SvgNamespace>> m_declared;
};

std::pair<QStringView, QStringView> parts(QStringView qualified) {
    const qsizetype colon = qualified.indexOf(u':');
    if (colon < 0)
        return {QStringView(), qualified};
    return {qualified.first(colon), qualified.sliced(colon + 1)};
}

struct Open {
    std::size_t node;
    std::size_t lastChild = SvgNode::kNone;
    std::size_t declared; // before it
};

FileError failure(const char* code, const QString& message) {
    return {QString::fromLatin1(code), message, {}};
}

} // namespace

const QString* SvgNode::attribute(QStringView wanted, SvgNamespace in) const {
    const auto found =
        std::find_if(attributes.begin(), attributes.end(),
                     [&](const SvgAttribute& a) { return a.space == in && a.name == wanted; });
    return found != attributes.end() ? &found->value : nullptr;
}

QString SvgNode::value(QStringView wanted, SvgNamespace in) const {
    const QString* found = attribute(wanted, in);
    return found ? *found : QString();
}

SvgTree readSvgTree(QByteArrayView file, qint64 mostNodes) {
    SvgTree tree;
    // Without a copy; it lives as long as the reader.
    QXmlStreamReader xml(QByteArray::fromRawData(file.data(), file.size()));
    xml.setNamespaceProcessing(false);
    Namespaces namespaces;
    std::vector<Open> open;
    while (!xml.atEnd()) {
        switch (xml.readNext()) {
        case QXmlStreamReader::StartElement: {
            const std::size_t index = tree.nodes.size();
            if (static_cast<qint64>(index) >= mostNodes || open.size() >= kDeepestNode) {
                const bool deep = open.size() >= kDeepestNode;
                const qint64 allowed = deep ? static_cast<qint64>(kDeepestNode) : mostNodes;
                tree.error = failure(
                    "limit",
                    (deep ? QStringLiteral("The file has elements nested more than %1 deep.")
                          : QStringLiteral("The file has more than %1 elements."))
                        .arg(allowed));
                tree.error->measured = allowed + 1;
                tree.error->allowed = allowed;
                return tree;
            }
            const std::size_t declared = namespaces.count();
            const QXmlStreamAttributes attributes = xml.attributes();
            for (const QXmlStreamAttribute& a : attributes) {
                const bool isDefault = a.qualifiedName() == u"xmlns";
                if (!isDefault && !a.qualifiedName().startsWith(u"xmlns:"))
                    continue;
                namespaces.declare(isDefault ? QString() : a.qualifiedName().sliced(6).toString(),
                                   a.value());
                if (open.empty())
                    tree.namespaces << a.value().toString();
            }
            SvgNode node;
            const auto [prefix, name] = parts(xml.qualifiedName());
            node.space = namespaces.of(prefix);
            node.name = name.toString();
            for (const QXmlStreamAttribute& a : attributes) {
                const auto [ofPrefix, ofName] = parts(a.qualifiedName());
                if (ofPrefix == u"xmlns" || a.qualifiedName() == u"xmlns")
                    continue;
                // The default namespace is for elements only.
                const SvgNamespace space =
                    ofPrefix.isEmpty() ? SvgNamespace::Svg : namespaces.of(ofPrefix);
                if (space == SvgNamespace::Other)
                    continue;
                node.attributes.push_back({space, ofName.toString(), a.value().toString()});
            }
            if (open.empty() && !node.is(u"svg")) {
                tree.error = failure(
                    "not_svg", QStringLiteral("This is an XML file, but not an SVG drawing."));
                return tree;
            }
            node.id = node.value(u"id");
            node.classes = node.value(u"class").simplified().split(u' ', Qt::SkipEmptyParts);
            if (!node.id.isEmpty() && !tree.byId.contains(node.id))
                tree.byId.insert(node.id, index);
            if (!open.empty()) {
                Open& around = open.back();
                node.parent = around.node;
                if (around.lastChild == SvgNode::kNone)
                    tree.nodes[around.node].firstChild = index;
                else
                    tree.nodes[around.lastChild].nextSibling = index;
                around.lastChild = index;
            }
            tree.nodes.push_back(std::move(node));
            open.push_back({index, SvgNode::kNone, declared});
            break;
        }
        case QXmlStreamReader::EndElement:
            namespaces.backTo(open.back().declared);
            open.pop_back();
            break;
        case QXmlStreamReader::Characters:
            if (!open.empty() && tree.nodes[open.back().node].is(u"style"))
                tree.nodes[open.back().node].text += xml.text();
            break;
        case QXmlStreamReader::Comment:
            if (tree.nodes.empty())
                tree.comments += xml.text();
            break;
        default:
            break;
        }
    }
    if (!xml.hasError())
        return tree;
    if (tree.nodes.empty()) {
        tree.error = failure("not_svg", QStringLiteral("This is not an SVG file."));
    } else if (xml.error() == QXmlStreamReader::PrematureEndOfDocumentError) {
        tree.cutShort = true;
    } else {
        tree.error = failure("damaged", QStringLiteral("Line %1 cannot be read: %2")
                                            .arg(xml.lineNumber())
                                            .arg(xml.errorString()));
        tree.error->offset = xml.characterOffset();
    }
    return tree;
}

} // namespace hobel::io
