// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/vec2.h"

#include <QJsonObject>
#include <QString>

#include <optional>
#include <span>
#include <vector>

namespace hobel::shell {

struct PathChoice {
    const char* value; // as the command takes it
    const char* title; // not translated yet, as all titles, labels and tips here
};

// One thing that a tool needs to know.
struct PathField {
    enum class Kind { Number, Flag, Choice };
    enum class Range { Any, NotNegative, Positive };
    Kind kind;
    const char* name;     // of the widget
    const char* argument; // of the command
    const char* label;
    const char* tip = nullptr;
    // Of a number, in mm.
    Range range = Range::Positive;
    double usual = 0.0;
    // The first one is the usual one.
    std::span<const PathChoice> choices = {};
    // Whether the next time begins with what was used the last time.
    bool isRemembered = true;
};

// What the menus Path and Shape do with the selected objects. Each is one command of the
// project, and all that the window knows about it is here.
struct PathTool {
    enum class Selects {
        TheSame,      // what is left of the objects
        PiecesToo,    // and what was made of them
        OnlyWhatIsNew // instead of the objects
    };
    const char* title; // in the menu
    const char* command;
    const char* into = nullptr;             // the argument of that name, if it has one
    std::span<const PathField> fields = {}; // without any it is done at once
    Selects selects = Selects::TheSame;
    const char* failed = nullptr;  // said after a reason
    const char* nothing = nullptr; // when there is nothing for it to do
};

std::span<const PathTool> pathTools();
std::span<const PathTool> shapeTools();

// The argument `cutters` is not a list of objects in a field, but one of these.
inline constexpr const char* kTopmost = "topmost";
inline constexpr const char* kAllButLowest = "all_but_lowest";
// The arguments with the objects in them, which are in the order of the drawing from the back.
// Nothing if one of them is to cut and no other is left to be cut.
std::optional<QJsonObject> pathArguments(QJsonObject chosen, const std::vector<doc::Id>& objects);

// About the value of the command, for a preview as well as for what was done: one sentence for
// each thing that it says. Empty if it changes nothing.
QString pathResult(const QJsonObject& value);
// What it left as it was, and why. Empty if there is nothing of that kind.
QString pathLeft(const QJsonObject& value);
// Places to look at: what was left alone, or what goes.
std::vector<geom::Vec2> pathPlaces(const QJsonObject& value);

} // namespace hobel::shell
