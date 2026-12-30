// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/shape_numbers.h"

#include <QJsonArray>
#include <QStringList>

#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace hobel::shell {

// What a person did to the fields of one shape and has not applied.
struct ShapeTyping {
    const DrawTool* tool = nullptr;
    std::vector<std::optional<QString>> lines; // those that something was typed in
    std::optional<ShapeNumbers::Rewritten> text;

    bool isAny() const;
    bool hasWords() const; // others than the text has
    ShapeTyping withoutWords() const;
};

bool isSameFont(const Lettering& one, const Lettering& other);
// What was typed since, without its words if they are blank and older ones wait. An empty box is no
// text that could take their place.
ShapeTyping laterThan(const ShapeTyping& before, const ShapeTyping& since);

// The parts of a text that the person has touched. Says whether the font is one of them.
bool putTouched(const ShapeNumbers::Rewritten& written, Lettering& into);

// What was typed about shapes that the strip does not show now. It is given back when it shows them
// again, also if the strip was closed in between.
class WaitingTyping {
public:
    void put(const doc::Id& shape, const ShapeTyping& typed);
    // An object that has become another kind of shape has other fields. Undo makes it the old one.
    std::optional<ShapeTyping> take(const doc::Id& shape, const DrawTool& tool);

    // On its way to the host, which can still refuse it.
    struct Sent {
        ShapeNumbers shape;
        ShapeTyping typed;
    };
    std::optional<Sent> sent;
    // It was refused, and the strip does not show that shape. What was typed since is newer.
    void takeBack();

    bool isEmpty() const { return m_typed.empty(); }
    bool isAnyButWords() const;
    QString words(const doc::Id& shape, const DrawTool& tool) const; // empty if not written anew
    QStringList words() const;
    QStringList takeWords();  // The rest stays.
    QJsonArray parts() const; // all of it, to be compared

private:
    std::map<std::pair<doc::Id, const DrawTool*>, ShapeTyping> m_typed;
};

} // namespace hobel::shell
