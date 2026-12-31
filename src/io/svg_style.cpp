// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_style.h"

#include "geom/compare.h"

#include <algorithm>
#include <utility>

namespace hobel::io {

enum class SvgStyles::Property : std::uint8_t {
    Display,
    Visibility,
    Opacity,
    Color,
    Fill,
    FillOpacity,
    Stroke,
    StrokeOpacity,
    StrokeWidth,
    StrokeDasharray,
    ClipPath,
    Overflow,
    Mask,
    Marker,
    MarkerStart,
    MarkerMid,
    MarkerEnd,
    Transform,
    TransformOrigin,
    TransformBox,
    Count,
};

namespace {

constexpr std::size_t kMostUnread = 1000;
// Reading this much of an attribute counts as much as looking at one rule.
constexpr qsizetype kLettersPerWork = 32;
constexpr qsizetype kLettersReadPerWork = 4; // of what is taken apart, not only looked at
// What an element's own style weighs. All selectors weigh less.
constexpr int kStyle = 1 << 26;
constexpr int kHeaviest = kStyle - 2;

bool isSpace(QChar c) {
    return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == u'\f';
}

bool isHexadecimal(QChar c) {
    return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F');
}

bool isIdentifier(QChar c) {
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') ||
           c == u'-' || c == u'_' || c.unicode() >= 0x80;
}

// Where the text from `at` on first has one of `wanted` outside of quotes and brackets, or
// its end.
qsizetype find(QStringView text, qsizetype at, QStringView wanted) {
    QChar quote;
    int depth = 0;
    for (; at < text.size(); ++at) {
        const QChar c = text[at];
        if (c == u'\\') {
            ++at;
        } else if (!quote.isNull()) {
            if (c == quote)
                quote = QChar();
        } else if (depth == 0 && wanted.contains(c)) {
            return at;
        } else if (c == u'"' || c == u'\'') {
            quote = c;
        } else if (c == u'(' || c == u'[' || c == u'{') {
            ++depth;
        } else if ((c == u')' || c == u']' || c == u'}') && depth > 0) {
            --depth;
        }
    }
    return text.size();
}

QString withoutComments(const QString& sheet) {
    QString result;
    result.reserve(sheet.size());
    qsizetype from = 0;
    while (true) {
        const qsizetype comment = sheet.indexOf(u"/*", from);
        result += QStringView(sheet).sliced(from, (comment < 0 ? sheet.size() : comment) - from);
        const qsizetype end = comment < 0 ? -1 : sheet.indexOf(u"*/", comment + 2);
        if (end < 0)
            break;
        from = end + 2;
    }
    // Old programs hide the sheet from older ones with these.
    return result.replace(QStringLiteral("<!--"), QStringLiteral(" "))
        .replace(QStringLiteral("-->"), QStringLiteral(" "));
}

// Reads a name with its escapes, "\31 st" for "1st". Empty if there is none.
QString identifier(QStringView text, qsizetype& at) {
    QString name;
    while (at < text.size()) {
        if (isIdentifier(text[at])) {
            name += text[at++];
        } else if (text[at] == u'\\' && at + 1 < text.size()) {
            ++at;
            if (!isHexadecimal(text[at])) {
                name += text[at++];
                continue;
            }
            char32_t code = 0;
            for (int i = 0; i < 6 && at < text.size() && isHexadecimal(text[at]); ++i)
                code = code * 16 + text.sliced(at++, 1).toUInt(nullptr, 16);
            if (at < text.size() && isSpace(text[at]))
                ++at;
            if (code > 0 && code <= QChar::LastValidCodePoint)
                name += QString::fromUcs4(&code, 1);
        } else {
            break;
        }
    }
    return name;
}

bool isNone(QStringView value) {
    return value.compare(u"none", Qt::CaseInsensitive) == 0;
}

// Also for a percentage. What cannot be read counts as something.
bool isMoreThanZero(QStringView value) {
    const std::optional<double> number = SvgScanner(value).number();
    return !number || *number > 0;
}

bool isDashed(QStringView value) {
    if (isNone(value))
        return false;
    SvgScanner scanner(value);
    while (!scanner.atEnd()) {
        const std::optional<double> number = scanner.number();
        if (!number || *number > 0)
            return number.has_value();
        while (!scanner.atEnd() && scanner.peek() != u',' && !isSpace(scanner.peek()))
            scanner.skip(); // the unit
        scanner.skipSpaceAndComma();
    }
    return false;
}

// Only what needs no box around the element.
std::optional<geom::Vec2> originOf(QStringView value) {
    const qsizetype space = value.indexOf(u' ');
    const QStringView across = space < 0 ? value : value.first(space);
    const QStringView down = space < 0 ? QStringView() : value.sliced(space).trimmed();
    if ((across == u"left" && down == u"top") || (across == u"top" && down == u"left"))
        return geom::Vec2{};
    const std::optional<SvgLength> x = svgLength(across);
    const std::optional<SvgLength> y = svgLength(down);
    const auto isKnown = [](const std::optional<SvgLength>& length) {
        return length &&
               (length->unit != SvgLength::Unit::Percent || geom::isExactly(length->value, 0.0));
    };
    if (!isKnown(x) || !isKnown(y))
        return {};
    return geom::Vec2{x->of(0), y->of(0)};
}

} // namespace

std::optional<SvgStyles::Property> SvgStyles::propertyOf(QStringView name) {
    static const QHash<QString, Property> kNames{
        {QStringLiteral("display"), Property::Display},
        {QStringLiteral("visibility"), Property::Visibility},
        {QStringLiteral("opacity"), Property::Opacity},
        {QStringLiteral("color"), Property::Color},
        {QStringLiteral("fill"), Property::Fill},
        {QStringLiteral("fill-opacity"), Property::FillOpacity},
        {QStringLiteral("stroke"), Property::Stroke},
        {QStringLiteral("stroke-opacity"), Property::StrokeOpacity},
        {QStringLiteral("stroke-width"), Property::StrokeWidth},
        {QStringLiteral("stroke-dasharray"), Property::StrokeDasharray},
        {QStringLiteral("clip-path"), Property::ClipPath},
        {QStringLiteral("mask"), Property::Mask},
        {QStringLiteral("overflow"), Property::Overflow},
        {QStringLiteral("marker"), Property::Marker},
        {QStringLiteral("marker-start"), Property::MarkerStart},
        {QStringLiteral("marker-mid"), Property::MarkerMid},
        {QStringLiteral("marker-end"), Property::MarkerEnd},
        {QStringLiteral("transform"), Property::Transform},
        {QStringLiteral("transform-origin"), Property::TransformOrigin},
        {QStringLiteral("transform-box"), Property::TransformBox},
    };
    const auto found = kNames.constFind(name.toString());
    return found != kNames.cend() ? std::optional(*found) : std::nullopt;
}

std::vector<SvgStyles::Declaration> SvgStyles::declarationsOf(QStringView block) {
    std::vector<Declaration> result;
    for (qsizetype at = 0; at < block.size();) {
        const qsizetype end = find(block, at, u";");
        const QStringView one = block.sliced(at, end - at);
        at = end + 1;
        const qsizetype colon = one.indexOf(u':');
        if (colon < 0)
            continue;
        const std::optional<Property> property =
            propertyOf(one.first(colon).trimmed().toString().toLower());
        if (!property)
            continue;
        QStringView value = one.sliced(colon + 1).trimmed();
        bool important = false;
        if (const qsizetype mark = value.lastIndexOf(u'!'); mark >= 0) {
            important =
                value.sliced(mark + 1).trimmed().compare(u"important", Qt::CaseInsensitive) == 0;
            value = value.first(mark).trimmed();
        }
        if (!value.isEmpty())
            result.push_back({*property, value.toString(), important});
    }
    return result;
}

std::optional<SvgStyles::Rule> SvgStyles::ruleOf(QStringView selector) {
    Rule rule{{}, 0, 0};
    qsizetype at = 0;
    const auto skipSpace = [&] {
        while (at < selector.size() && isSpace(selector[at]))
            ++at;
    };
    skipSpace();
    while (at < selector.size()) {
        Compound compound;
        const qsizetype from = at;
        if (selector[at] == u'*') {
            ++at;
        } else if (compound.type = identifier(selector, at); !compound.type.isEmpty()) {
            rule.specificity += 1;
        }
        while (at < selector.size() && (selector[at] == u'.' || selector[at] == u'#')) {
            const bool isClass = selector[at++] == u'.';
            const QString name = identifier(selector, at);
            if (name.isEmpty())
                return {};
            if (isClass)
                compound.classes << name;
            else if (compound.id.isEmpty() || compound.id == name)
                compound.id = name;
            else
                return {};
            // More than this many names in one selector do not occur in earnest.
            rule.specificity = std::min(rule.specificity + (isClass ? 1 << 8 : 1 << 16), kHeaviest);
        }
        if (at == from)
            return {};
        const qsizetype after = at;
        skipSpace();
        if (at < selector.size()) {
            if (selector[at] == u'>') {
                compound.parentOnly = true;
                ++at;
                skipSpace();
                if (at == selector.size())
                    return {};
            } else if (at == after) {
                return {};
            }
        }
        rule.compounds.push_back(std::move(compound));
    }
    if (rule.compounds.empty())
        return {};
    return rule;
}

void SvgStyles::readSheet(const QString& sheet) {
    const auto unread = [&](QStringView what) {
        if (static_cast<std::size_t>(m_unread.size()) < kMostUnread)
            m_unread << what.toString().simplified();
    };
    const QString text = withoutComments(sheet);
    for (qsizetype at = 0; at < text.size();) {
        if (isSpace(text[at])) {
            ++at;
            continue;
        }
        const qsizetype open = find(text, at, text[at] == u'@' ? u"{;" : u"{");
        const QStringView head = QStringView(text).sliced(at, open - at).trimmed();
        if (open == text.size() || text[open] == u';') {
            if (head.startsWith(u"@import"))
                unread(head);
            at = open + 1;
            continue;
        }
        const qsizetype end = find(text, open + 1, u"}");
        const QStringView block = QStringView(text).sliced(open + 1, end - open - 1);
        at = end + 1;
        if (head.startsWith(u'@')) {
            if (!head.startsWith(u"@font-face") && !head.startsWith(u"@page") &&
                !head.contains(u"keyframes"))
                unread(head);
            continue;
        }
        std::vector<Declaration> declarations = declarationsOf(block);
        if (declarations.empty())
            continue;
        for (qsizetype from = 0; from < head.size();) {
            const qsizetype comma = find(head, from, u",");
            const QStringView selector = head.sliced(from, comma - from).trimmed();
            from = comma + 1;
            std::optional<Rule> rule = ruleOf(selector);
            if (!rule) {
                // What only happens under the mouse changes nothing here.
                if (!selector.contains(u":hover") && !selector.contains(u":active") &&
                    !selector.contains(u":focus"))
                    unread(selector);
                continue;
            }
            rule->block = m_blocks.size();
            const Compound& last = rule->compounds.back();
            const std::size_t index = m_rules.size();
            if (!last.id.isEmpty())
                m_byId[last.id].push_back(index);
            else if (!last.classes.isEmpty())
                m_byClass[last.classes.front()].push_back(index);
            else if (!last.type.isEmpty())
                m_byType[last.type].push_back(index);
            else
                m_forAny.push_back(index);
            m_rules.push_back(*std::move(rule));
        }
        m_blocks.push_back(std::move(declarations));
    }
}

SvgStyles::SvgStyles(const SvgTree& tree) : m_tree(tree), m_isRead(tree.nodes.size()) {
    static_assert(static_cast<std::size_t>(Property::Count) == kProperties);
    for (const SvgNode& node : tree.nodes) {
        if (!node.is(u"style"))
            continue;
        const QString type = node.value(u"type").trimmed().toLower();
        if (type.isEmpty() || type == u"text/css")
            readSheet(node.text);
    }
}

bool SvgStyles::matches(const Compound& compound, const SvgNode& node) {
    m_work += compound.classes.isEmpty() ? 1 : 1 + compound.classes.size();
    return node.space == SvgNamespace::Svg &&
           (compound.type.isEmpty() || compound.type == node.name) &&
           (compound.id.isEmpty() || compound.id == node.id) &&
           std::all_of(compound.classes.begin(), compound.classes.end(),
                       [&](const QString& name) { return node.classes.contains(name); });
}

bool SvgStyles::matches(const Rule& rule, std::size_t node) {
    const std::vector<Compound>& compounds = rule.compounds;
    if (!matches(compounds.back(), m_tree.nodes[node]))
        return false;
    if (compounds.size() == 1)
        return true;
    std::vector<std::size_t> above;
    for (std::size_t up = m_tree.nodes[node].parent; up != SvgNode::kNone;
         up = m_tree.nodes[up].parent)
        above.push_back(up);
    // From the element outwards: where in `above` the compounds so far can end. Trying one
    // way after the other instead could take ages for a selector made for that.
    std::vector<char> here(above.size() + 1, 0);
    here[0] = 1; // the element itself, then its parent and so on
    for (std::size_t i = compounds.size() - 1; i-- > 0;) {
        m_work += static_cast<qint64>(here.size());
        std::vector<char> next(here.size(), 0);
        bool any = false;
        bool below = false;
        for (std::size_t level = 1; level < here.size(); ++level) {
            below = below || here[level - 1] != 0;
            const bool reached = compounds[i].parentOnly ? here[level - 1] != 0 : below;
            if (reached && matches(compounds[i], m_tree.nodes[above[level - 1]])) {
                next[level] = 1;
                any = true;
            }
        }
        if (!any)
            return false;
        here = std::move(next);
    }
    return true;
}

SvgLook SvgStyles::look(std::size_t index, const SvgLook& around) {
    const SvgNode& node = m_tree.nodes[index];
    // Selectors are not all there is to an element that is copied a million times.
    ++m_work;
    for (const SvgAttribute& attribute : node.attributes)
        m_work += attribute.value.size() / kLettersPerWork;
    // What the element says itself is only as long as the file, until it is copied.
    const bool isCopy = m_isRead[index];
    m_isRead[index] = true;

    std::array<Winner, kProperties> winners;
    const auto winner = [&](Property p) -> Winner& { return winners[static_cast<std::size_t>(p)]; };
    // Later ones win if they weigh the same.
    const auto set = [&](Property p, QStringView value, int weight, bool isFromSheet = false) {
        if (weight >= winner(p).weight)
            winner(p) = {weight, value, isFromSheet};
    };
    for (const SvgAttribute& attribute : node.attributes)
        if (attribute.space == SvgNamespace::Svg && attribute.name != u"marker")
            if (const std::optional<Property> property = propertyOf(attribute.name))
                set(*property, attribute.value, 0);

    std::vector<std::size_t> rules;
    const auto collect = [&](const std::vector<std::size_t>& candidates) {
        for (const std::size_t rule : candidates)
            if (matches(m_rules[rule], index))
                rules.push_back(rule);
    };
    const auto collectOf = [&](const QHash<QString, std::vector<std::size_t>>& all,
                               const QString& key) {
        if (const auto found = all.constFind(key); found != all.cend())
            collect(*found);
    };
    if (!m_rules.empty() && node.space == SvgNamespace::Svg) {
        collect(m_forAny);
        collectOf(m_byType, node.name);
        m_work += node.classes.size();
        for (const QString& name : node.classes)
            collectOf(m_byClass, name);
        if (!node.id.isEmpty())
            collectOf(m_byId, node.id);
        std::sort(rules.begin(), rules.end());
    }
    constexpr int kSheet = 1;
    constexpr int kImportant = 1 << 27;
    for (const std::size_t rule : rules) {
        m_work += static_cast<qint64>(m_blocks[m_rules[rule].block].size());
        const int weight = kSheet + std::min(m_rules[rule].specificity, kHeaviest);
        for (const Declaration& d : m_blocks[m_rules[rule].block])
            set(d.property, d.value, weight + (d.important ? kImportant : 0), true);
    }
    std::vector<Declaration> own;
    if (const QString* style = node.attribute(u"style")) {
        if (isCopy)
            m_work += style->size() / kLettersReadPerWork;
        own = declarationsOf(style->contains(u"/*") ? withoutComments(*style) : *style);
    }
    for (const Declaration& d : own)
        set(d.property, d.value, kStyle + (d.important ? kImportant : 0));
    for (const Winner& each : winners)
        if (isCopy || each.isFromSheet)
            m_work += each.value.size() / kLettersReadPerWork;

    SvgLook look = around;
    look.displayed = true;
    look.clipped = false;
    look.overflows = false;
    look.transform = {};
    look.transformWrong = false;
    // Empty if it is not set, or as it is around.
    const auto value = [&](Property p) {
        const QStringView v = winner(p).value.trimmed();
        return v == u"inherit" || v == u"unset" ? QStringView() : v;
    };
    const auto setPaint = [&](SvgPaint& paint, Property p) {
        if (const QStringView v = value(p); !v.isEmpty())
            if (const std::optional<SvgPaint> read = svgPaint(v))
                paint = *read;
    };
    const auto setOpaque = [&](bool& opaque, Property p) {
        if (const QStringView v = value(p); !v.isEmpty())
            opaque = isMoreThanZero(v);
    };
    look.displayed = !isNone(value(Property::Display));
    if (const QStringView v = value(Property::Overflow); !v.isEmpty())
        look.overflows = v == u"visible" || v == u"auto";
    if (const QStringView v = value(Property::Visibility); !v.isEmpty())
        look.visible = v != u"hidden" && v != u"collapse";
    if (const QStringView v = value(Property::Opacity); !v.isEmpty())
        look.transparent = look.transparent || !isMoreThanZero(v);
    SvgPaint current{SvgPaint::Kind::Current, {}};
    setPaint(current, Property::Color);
    if (current.kind == SvgPaint::Kind::Colour)
        look.current = current.colour;
    setPaint(look.fill, Property::Fill);
    setPaint(look.stroke, Property::Stroke);
    setOpaque(look.fillOpaque, Property::FillOpacity);
    setOpaque(look.strokeOpaque, Property::StrokeOpacity);
    setOpaque(look.strokeWide, Property::StrokeWidth);
    if (const QStringView v = value(Property::StrokeDasharray); !v.isEmpty())
        look.dashed = isDashed(v);
    // One of them set to none leaves the others, which are rarely used apart.
    for (const Property p :
         {Property::Marker, Property::MarkerStart, Property::MarkerMid, Property::MarkerEnd})
        if (const QStringView v = value(p); !v.isEmpty())
            look.markers = !isNone(v) || (look.markers && p != Property::Marker);
    for (const Property p : {Property::ClipPath, Property::Mask})
        if (const QStringView v = value(p); !v.isEmpty() && !isNone(v))
            look.clipped = true;
    if (const QStringView v = value(Property::Transform); !v.isEmpty()) {
        const std::optional<geom::Transform> transform = svgTransform(v);
        std::optional<geom::Vec2> origin = geom::Vec2{};
        if (const QStringView o = value(Property::TransformOrigin); !o.isEmpty())
            origin = originOf(o);
        // Measured from a corner of the element, then. Only a shift is the same from anywhere.
        const QStringView box = value(Property::TransformBox);
        if (!box.isEmpty() && box != u"view-box" && transform &&
            !(geom::isExactly(transform->a, 1.0) && geom::isExactly(transform->b, 0.0) &&
              geom::isExactly(transform->c, 0.0) && geom::isExactly(transform->d, 1.0)))
            origin.reset();
        look.transformWrong = !transform || !origin;
        if (!look.transformWrong)
            look.transform =
                compose(geom::Transform::translation(*origin),
                        compose(*transform, geom::Transform::translation(*origin * -1)));
    }
    return look;
}

} // namespace hobel::io
