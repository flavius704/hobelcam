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
    enum class Kind { Number, Whole, Flag, Choice };
    enum class Unit { Millimetres, Degrees, Percent, None };
    enum class Range { Any, NotNegative, Positive, Between };
    // Two numbers can be one point.
    enum class Part { Whole, X, Y };
    Kind kind;
    const char* name;     // of the widget
    const char* argument; // of the command
    const char* label;
    const char* tip = nullptr;
    // Of a number, as a person types it. The command takes a factor instead of percent.
    Unit unit = Unit::Millimetres;
    Range range = Range::Positive;
    double least = 0.0; // these two with Between
    double most = 0.0;
    double usual = 0.0; // a flag is set if it is not 0
    // The first one is the usual one.
    std::span<const PathChoice> choices = {};
    // Whether the next time begins with what was used the last time.
    bool isRemembered = true;
    // Whether a number may be left out, as it usually is.
    bool isOptional = false;
    Part part = Part::Whole;
};

// Titles, labels and tips in the language of the person.
QString toolText(const char* source);
bool fits(double value, const PathField& field);
// Said to the person if it does not.
QString whatItNeeds(const PathField& field);
QString unitOf(const PathField& field); // empty if it has none

// What the menus Path, Shape and Transform and a part of Arrange do with the selected objects.
// Each is one command of the project, and all that the window knows about it is here.
struct PathTool {
    enum class Selects {
        TheSame,      // the objects, and all of them are left
        WhatIsLeft,   // of the objects, as some can go
        PiecesToo,    // and what was made of them
        OnlyWhatIsNew // instead of the objects
    };
    // Whether a click in the picture can say one corner to do it at, also of an object that is
    // not selected.
    enum class Clicks {
        None,
        Corner,
        Sides // first one side of it and then the other
    };
    const char* title; // in the menu
    const char* command;
    const char* fixed = nullptr;            // arguments that are always the same, as JSON
    std::span<const PathField> fields = {}; // without any it is done at once
    Selects selects = Selects::TheSame;
    bool measures = false;         // shows how large everything will be together
    const char* failed = nullptr;  // said after a reason
    const char* nothing = nullptr; // when there is nothing for it to do
    const char* made = nullptr;    // of what is new, with the number, if the command counts nothing
    const char* keys = nullptr;
    Clicks clicks = Clicks::None;
    bool isAboutSheet = false;  // and takes no objects, whatever is selected
    const char* menu = nullptr; // the one inside the menu that it is in, with others of its kind
};

std::span<const PathTool> pathTools();
std::span<const PathTool> shapeTools();
std::span<const PathTool> transformTools();
std::span<const PathTool> arrangeTools();

QJsonObject fixedArguments(const PathTool& tool);

// The argument `cutters` is not a list of objects in a field, but one of these.
inline constexpr const char* kTopmost = "topmost";
inline constexpr const char* kAllButLowest = "all_but_lowest";
// The arguments with the objects in them, which are in the order of the drawing from the back.
// Nothing if one of them is to cut and no other is left to be cut.
std::optional<QJsonObject> pathArguments(QJsonObject chosen, const std::vector<doc::Id>& objects);
// What to say if so many of the selected ones are on hidden or locked layers. Empty for none.
QString leftOutText(int count);
// The same for a tool that may be about a sheet instead, which is then the only one of `about`.
std::optional<QJsonObject> toolArguments(const PathTool& tool, QJsonObject chosen,
                                         const std::vector<doc::Id>& about);

// What a preview runs: the command, and for one that measures also the measuring after it.
struct PathPreview {
    QString command;
    QJsonObject args;
};
PathPreview pathPreview(const PathTool& tool, const QJsonObject& args);
// The result that the command itself would have had.
QJsonObject previewed(const PathTool& tool, QJsonObject result);

// About the result of the command, for a preview as well as for what was done: one sentence for
// each thing that it says. Empty if it changes nothing, and also if there is no more to say than
// that it is done.
QString pathResult(const PathTool& tool, const QJsonObject& result);
// Said if it changes nothing.
QString pathNothing(const PathTool& tool, const QJsonObject& value);
// What it left as it was, and why. Empty if there is nothing of that kind.
QString pathLeft(const QJsonObject& value);
// Places to look at: what was left alone, or what goes.
std::vector<geom::Vec2> pathPlaces(const QJsonObject& value);

} // namespace hobel::shell
