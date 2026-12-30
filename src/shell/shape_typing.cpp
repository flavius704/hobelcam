// SPDX-License-Identifier: EUPL-1.2
#include "shell/shape_typing.h"

#include <algorithm>
#include <tuple>

namespace hobel::shell {
namespace {

ShapeTyping merged(const ShapeTyping& before, const ShapeTyping& since) {
    ShapeTyping all = before;
    for (std::size_t i = 0; i < all.lines.size() && i < since.lines.size(); ++i)
        if (since.lines[i])
            all.lines[i] = since.lines[i];
    if (all.text && since.text) {
        const bool isFontTouched = putTouched(*laterThan(before, since).text, all.text->now);
        all.text->isFontChosen = all.text->isFontChosen || (isFontTouched && !all.text->hasFont);
    }
    return all;
}

} // namespace

bool isSameFont(const Lettering& one, const Lettering& other) {
    const auto fontOf = [](const Lettering& each) {
        return std::tie(each.family, each.style, each.weight, each.isItalic);
    };
    return fontOf(one) == fontOf(other);
}

bool putTouched(const ShapeNumbers::Rewritten& written, Lettering& into) {
    const auto& [shown, now, hasFont, isFontChosen] = written;
    if (now.text != shown.text)
        into.text = now.text;
    if (now.align != shown.align)
        into.align = now.align;
    if (now.side != shown.side)
        into.side = now.side;
    if (!isFontChosen && isSameFont(now, shown))
        return false;
    into.family = now.family;
    into.style = now.style;
    into.weight = now.weight;
    into.isItalic = now.isItalic;
    return true;
}

bool ShapeTyping::isAny() const {
    return (text && (text->isFontChosen || text->now != text->shown)) ||
           std::ranges::any_of(lines, [](const auto& line) { return line.has_value(); });
}

bool ShapeTyping::hasWords() const {
    return text && text->now.text != text->shown.text;
}

ShapeTyping ShapeTyping::withoutWords() const {
    ShapeTyping rest = *this;
    if (rest.text)
        rest.text->now.text = rest.text->shown.text;
    return rest;
}

ShapeTyping laterThan(const ShapeTyping& before, const ShapeTyping& since) {
    const bool isBlank = since.text && since.text->now.text.trimmed().isEmpty();
    return isBlank && before.hasWords() ? since.withoutWords() : since;
}

void WaitingTyping::put(const doc::Id& shape, const ShapeTyping& typed) {
    if (typed.isAny())
        m_typed[{shape, typed.tool}] = typed;
}

std::optional<ShapeTyping> WaitingTyping::take(const doc::Id& shape, const DrawTool& tool) {
    auto node = m_typed.extract({shape, &tool});
    return node ? std::optional(std::move(node.mapped())) : std::nullopt;
}

void WaitingTyping::takeBack() {
    if (!sent)
        return;
    const Sent before = *std::exchange(sent, std::nullopt);
    const auto since = take(before.shape.id(), before.shape.tool());
    put(before.shape.id(), since ? merged(before.typed, *since) : before.typed);
}

bool WaitingTyping::isAnyButWords() const {
    return std::ranges::any_of(m_typed,
                               [](const auto& each) { return each.second.withoutWords().isAny(); });
}

QString WaitingTyping::words(const doc::Id& shape, const DrawTool& tool) const {
    const auto typed = m_typed.find({shape, &tool});
    return typed != m_typed.end() && typed->second.hasWords() ? typed->second.text->now.text
                                                              : QString();
}

QStringList WaitingTyping::words() const {
    QStringList all;
    for (const auto& [shape, typed] : m_typed)
        if (typed.hasWords())
            all += typed.text->now.text;
    return all;
}

QStringList WaitingTyping::takeWords() {
    QStringList all = words();
    for (auto& [shape, typed] : m_typed)
        typed = typed.withoutWords();
    std::erase_if(m_typed, [](const auto& each) { return !each.second.isAny(); });
    return all;
}

QJsonArray WaitingTyping::parts() const {
    QJsonArray parts;
    for (const auto& [shape, typed] : m_typed) {
        parts.append(shape.first);
        for (const auto& line : typed.lines)
            parts.append(line ? QJsonValue(*line) : QJsonValue());
        if (typed.text) {
            const Lettering& now = typed.text->now;
            for (const QString& part : {now.text, now.family, now.style})
                parts.append(part);
            parts.append(static_cast<int>(now.align));
            parts.append(static_cast<int>(now.side));
        }
    }
    return parts;
}

} // namespace hobel::shell
