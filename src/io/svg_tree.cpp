// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_tree.h"

#include <QByteArray>
#include <QHash>
#include <QStringConverter>
#include <QXmlStreamReader>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <utility>

namespace hobel::io {

namespace {

// Drawing goes down the tree with a function that calls itself.
constexpr std::size_t kDeepestNode = 256;
constexpr qsizetype kMostAttributes = 1000; // of one element; no program writes nearly as many
// How many letters the entities may add to a file. One of a few letters can stand for thousands.
constexpr qsizetype kMostAdded = qsizetype(16) << 20;
constexpr qsizetype kLongestEntity = 4096; // with those it uses
// That the DTD gives to elements, with or without a value.
constexpr qsizetype kMostDeclared = 10'000;
// What one that comes from the DTD takes in memory, in letters. It takes nothing in the file.
constexpr qsizetype kDefaultAttribute = 64;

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
    if (uri == u"urn:hobelcam:1")
        return SvgNamespace::Hobel;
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
    if (prefix == u"h")
        return SvgNamespace::Hobel;
    return SvgNamespace::Other;
}

class Namespaces {
public:
    void declare(const QString& prefix, QStringView uri) {
        m_meanings[prefix].push_back(spaceOf(uri));
        m_declared.push_back(prefix);
    }
    SvgNamespace of(QStringView prefix) const {
        const auto found = m_meanings.find(prefix);
        return found != m_meanings.end() ? found->second.back() : usualMeaning(prefix);
    }
    std::size_t count() const { return m_declared.size(); }
    void backTo(std::size_t count) {
        for (; m_declared.size() > count; m_declared.pop_back()) {
            const auto found = m_meanings.find(m_declared.back());
            found->second.pop_back();
            if (found->second.empty())
                m_meanings.erase(found);
        }
    }

private:
    std::vector<QString> m_declared;
    // The last one counts. A file can declare a great many.
    std::map<QString, std::vector<SvgNamespace>, std::less<>> m_meanings;
};

std::pair<QStringView, QStringView> parts(QStringView qualified) {
    const qsizetype colon = qualified.indexOf(u':');
    if (colon < 0)
        return {QStringView(), qualified};
    return {qualified.first(colon), qualified.sliced(colon + 1)};
}

// Qt compares each attribute of an element with all others of it, and nothing stops it on the
// way. So they are counted before it reads the file, by the equals signs in a tag. Only what is
// needed to know tags from other text is looked at; whether it is XML at all, Qt says.
// The same goes for the attributes that the DTD declares, for all elements together.
class AttributeCounter {
public:
    explicit AttributeCounter(QByteArrayView file) : m_file(file), m_count(file.size()) {}

    // About as many as the DTD declares, rather too many than too few.
    qsizetype declared() const {
        qsizetype all = 0;
        InEntities inEntities;
        for (qsizetype at = 0; at < m_count;) {
            if (letter(at) == '%')
                all += usedAt(at, inEntities);
            else if (letter(at) != '<')
                ++at;
            else if (isAt(at, "<!--"))
                at = after(at + 4, "-->");
            else if (isAt(at, "<?"))
                at = after(at + 2, "?>");
            else if (isAt(at, "<!"))
                all += declaredIn(at, inEntities);
            else
                break; // the first element, behind the DTD
        }
        return all;
    }
    bool isAnyOver(qsizetype most) const {
        qsizetype at = 0;
        while (at < m_count) {
            if (letter(at) != '<')
                ++at;
            else if (isAt(at, "<!--"))
                at = after(at + 4, "-->");
            else if (isAt(at, "<![CDATA["))
                at = after(at + 9, "]]>");
            else if (isAt(at, "<?"))
                at = after(at + 2, "?>");
            else if (!isOver(at, most))
                continue;
            else
                return true;
        }
        return false;
    }

private:
    // 0 for all that is not ASCII.
    char letter(qsizetype at) const {
        const char c = m_file[at];
        return static_cast<unsigned char>(c) < 0x80 ? c : '\0';
    }
    bool isAt(qsizetype at, QLatin1StringView text) const {
        if (text.size() > m_count - at)
            return false;
        for (qsizetype i = 0; i < text.size(); ++i)
            if (letter(at + i) != text[i].toLatin1())
                return false;
        return true;
    }
    bool isAt(qsizetype at, const char* text) const { return isAt(at, QLatin1StringView(text)); }
    qsizetype after(qsizetype at, const char* text) const {
        const QLatin1StringView end(text);
        for (; at < m_count; ++at)
            if (letter(at) == end.front().toLatin1() && isAt(at, end))
                return at + end.size();
        return m_count;
    }
    // How many attributes the text of each parameter entity declares. They are declared anew
    // each time it is used.
    struct InEntities {
        QHash<QByteArray, qsizetype> known;
        // A character written as its number can be a "%" or "<" that counts only when the entity is
        // used. Then none of the numbers above says enough.
        bool isAnyWritten = false;
    };

    // Letters that are not ASCII all look the same, so of two such names the larger one counts.
    QByteArray nameAt(qsizetype& at) const {
        QByteArray name;
        for (; at < m_count; ++at) {
            const char c = letter(at);
            if (c == ';' || c == '%' || c == '<' || c == '>' || c == '"' || c == '\'' ||
                (c != 0 && c <= ' '))
                break;
            name += c;
        }
        return name;
    }
    // Moves `at`, which is at a "%", behind the name.
    qsizetype usedAt(qsizetype& at, const InEntities& inEntities) const {
        const qsizetype known = inEntities.known.value(nameAt(++at));
        return inEntities.isAnyWritten ? std::max(known, kMostInOneUse) : known;
    }
    // Moves `at` behind the declaration. Each attribute has a value or a word that begins with "#".
    qsizetype declaredIn(qsizetype& at, InEntities& inEntities) const {
        const bool isList = isAt(at, "<!ATTLIST");
        const bool isEntity = isAt(at, "<!ENTITY");
        char quote = 0;
        qsizetype count = 0;
        qsizetype from = 0;
        bool isParameter = false;
        QByteArray name;
        for (at += 2; at < m_count; ++at) {
            const char c = letter(at);
            if (quote != 0) {
                if (c == '%') {
                    count += usedAt(at, inEntities);
                    --at; // which may be the quote
                    continue;
                }
                if (c == '&' && isParameter && isAt(at, "&#"))
                    inEntities.isAnyWritten = true;
                if (c != quote)
                    continue;
                quote = 0;
                // Its text can hold declarations, written in ways that take a parser to see.
                if (isParameter) {
                    count += (at - from) / kShortestDeclared;
                    qsizetype& known = inEntities.known[name];
                    known = std::clamp(count, known, kEnough);
                }
            } else if (c == '"' || c == '\'') {
                quote = c;
                from = at;
                count += isList ? 1 : 0;
            } else if (c == '#') {
                count += isList ? 1 : 0;
            } else if (c == '%' && isEntity) {
                isParameter = true;
                for (++at; at < m_count && letter(at) != 0 && letter(at) <= ' ';)
                    ++at;
                name = nameAt(at);
                --at;
            } else if (c == '%') {
                count += usedAt(at, inEntities);
                --at;
            } else if (c == '>' || c == '<') {
                break;
            }
        }
        return count;
    }
    // Moves `at` behind the tag.
    bool isOver(qsizetype& at, qsizetype most) const {
        char quote = 0;
        qsizetype count = 0;
        for (++at; at < m_count; ++at) {
            const char c = letter(at);
            if (quote != 0) {
                if (c == quote)
                    quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '=') {
                if (++count > most)
                    return true;
            } else if (c == '>' || c == '<') {
                return false; // a "<" begins the next one
            }
        }
        return false;
    }

    static constexpr qsizetype kEnough = 1'000'000;    // entities in entities grow fast
    static constexpr qsizetype kShortestDeclared = 11; // a ID "", with a space before it
    static constexpr qsizetype kMostInOneUse = kLongestEntity / kShortestDeclared;

    QByteArrayView m_file;
    qsizetype m_count;
};

struct Open {
    std::size_t node;
    std::size_t lastChild = SvgNode::kNone;
    std::size_t declared; // before it
};

FileError failure(const char* code, const QString& message) {
    return {QString::fromLatin1(code), message, {}};
}

FileError tooMuchText(qsizetype size) {
    FileError error = failure(
        "limit", QStringLiteral(
                     "What the file declares at its start stands for far more text than it has."));
    error.measured = size + kMostAdded + 1;
    error.allowed = size + kMostAdded;
    return error;
}

// A file is counted by its bytes before Qt reads it, which says something only if both see the
// same letters. In some encodings "<" is another byte, and in some that byte can be half of another
// letter. So all but UTF-8 and Latin-1 are written anew in UTF-8, and Qt is given that.
struct Letters {
    std::optional<QByteArray> anew; // nothing if the file can be read as it is
    QString encoding;               // that the file names, if it is read as it is
};

Letters lettersOf(QByteArrayView file) {
    constexpr QByteArrayView kStart("<?xml");
    const auto utf8 = [](const QString& text) {
        // Its own first line names the encoding it had. It can go over several lines, and those
        // after it have to keep their numbers.
        const qsizetype found = text.startsWith(u"<?xml") ? text.indexOf(u"?>") : -1;
        const qsizetype end = found < 0 ? 0 : found + 2;
        QString breaks;
        for (const QChar c : QStringView(text).first(end))
            if (c == u'\n' || c == u'\r')
                breaks += c;
        return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>" + breaks.toUtf8() +
               QStringView(text).sliced(end).toUtf8();
    };
    const auto found = QStringConverter::encodingForData(file, u'<');
    if (found && *found != QStringConverter::Utf8)
        return {utf8(QStringDecoder(*found)(file)), {}};
    if (file.startsWith("\xef\xbb\xbf"))
        file = file.sliced(3);
    const qsizetype end = file.startsWith(kStart) ? file.indexOf("?>") : -1;
    if (end < 0)
        return {};
    QXmlStreamReader first(file.first(end + 2).toByteArray());
    first.readNext();
    const QString name = first.documentEncoding().toString();
    const auto known = QStringConverter::encodingForName(name);
    if (name.isEmpty() || known == QStringConverter::Utf8 || known == QStringConverter::Latin1)
        return {{}, name};
    QStringDecoder decoder(name);
    if (!decoder.isValid())
        return {{}, name}; // Qt says so
    return {utf8(QString::fromLatin1(file.first(end + 2)) + QString(decoder(file.sliced(end + 2)))),
            {}};
}

// How many letters the entities add to the file at most. The reader puts a run of text together
// before it shows any of it, so counting what comes out of it would be too late.
qsizetype addedByEntities(QByteArrayView file, const QXmlStreamEntityDeclarations& entities) {
    if (entities.isEmpty())
        return 0;
    QHash<QByteArray, qsizetype> sizes;
    qsizetype longest = 0;
    for (const QXmlStreamEntityDeclaration& entity : entities) {
        // One that uses others may become as long as the reader allows.
        const qsizetype size = entity.value().contains(u'&')
                                   ? std::max(entity.value().size(), kLongestEntity)
                                   : entity.value().size();
        sizes.insert(entity.name().toUtf8(), size);
        longest = std::max(longest, size);
    }
    const auto isPlain = [](char c) { return static_cast<unsigned char>(c) < 0x80; };
    qsizetype added = 0;
    for (qsizetype at = file.indexOf('&'); at >= 0; at = file.indexOf('&', at + 1)) {
        qsizetype end = at + 1;
        while (end < file.size() && file[end] != ';' && file[end] != '&' && file[end] != '<')
            ++end;
        const QByteArrayView name = file.sliced(at + 1, end - at - 1);
        // A name with other letters depends on the encoding of the file.
        added += std::all_of(name.begin(), name.end(), isPlain) ? sizes.value(name.toByteArray())
                                                                : longest;
        if (added > kMostAdded)
            break;
    }
    return added;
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
    const Letters letters = lettersOf(file);
    if (letters.anew)
        file = *letters.anew;
    const AttributeCounter counter(file);
    if (const qsizetype declared = counter.declared(); declared > kMostDeclared) {
        tree.error = failure(
            "limit", QStringLiteral("The file declares more than %1 attributes at its start.")
                         .arg(kMostDeclared));
        tree.error->measured = declared;
        tree.error->allowed = kMostDeclared;
        return tree;
    }
    if (counter.isAnyOver(kMostAttributes)) {
        tree.error =
            failure("limit", QStringLiteral("The file has an element with more than %1 attributes.")
                                 .arg(kMostAttributes));
        tree.error->measured = kMostAttributes + 1;
        tree.error->allowed = kMostAttributes;
        return tree;
    }
    // Without a copy; it lives as long as the reader.
    QXmlStreamReader xml(QByteArray::fromRawData(file.data(), file.size()));
    xml.setNamespaceProcessing(false);
    Namespaces namespaces;
    std::vector<Open> open;
    xml.setEntityExpansionLimit(static_cast<int>(kLongestEntity));
    qsizetype room = file.size() + kMostAdded; // for attributes, which a DTD can add as well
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
                if (a.isDefault())
                    room -= kDefaultAttribute;
                const auto [ofPrefix, ofName] = parts(a.qualifiedName());
                if (ofPrefix == u"xmlns" || a.qualifiedName() == u"xmlns")
                    continue;
                // The default namespace is for elements only.
                const SvgNamespace space =
                    ofPrefix.isEmpty() ? SvgNamespace::Svg : namespaces.of(ofPrefix);
                if (space == SvgNamespace::Other) {
                    node.hasOthers = node.hasOthers || ofPrefix != u"xml";
                    continue;
                }
                node.attributes.push_back({space, ofName.toString(), a.value().toString()});
                room -= a.value().size();
            }
            if (room < 0) {
                tree.error = tooMuchText(file.size());
                return tree;
            }
            if (open.empty() && !node.is(u"svg")) {
                tree.error = failure(
                    "not_svg", QStringLiteral("This is an XML file, but not an SVG drawing."));
                return tree;
            }
            node.id = node.value(u"id");
            const QStringList classes =
                node.value(u"class").simplified().split(u' ', Qt::SkipEmptyParts);
            node.classes = QSet<QString>(classes.begin(), classes.end());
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
        case QXmlStreamReader::StartDocument:
            // Read another way than it was counted, the limits above would mean nothing.
            if (!letters.anew && xml.documentEncoding() != letters.encoding) {
                tree.error = failure("damaged",
                                     QStringLiteral("The first line of the file cannot be read."));
                return tree;
            }
            break;
        case QXmlStreamReader::EndElement:
            namespaces.backTo(open.back().declared);
            open.pop_back();
            break;
        case QXmlStreamReader::DTD:
            if (addedByEntities(file, xml.entityDeclarations()) > kMostAdded) {
                tree.error = tooMuchText(file.size());
                return tree;
            }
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
        if (!letters.anew) // or it would be a place in what was written anew
            tree.error->offset = xml.characterOffset();
    }
    return tree;
}

} // namespace hobel::io
