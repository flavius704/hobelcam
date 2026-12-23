// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/vec2.h"

#include <QJsonObject>
#include <QString>

#include <span>
#include <vector>

namespace hobel::shell {

// What the menu Path does with the selected objects. Each is one command of the project, and
// all that the window knows about it is here.
struct PathTool {
    enum class Asks {
        Nothing,
        Number,       // the argument `number`, in mm
        WhatIsDoubled // whole_only and across_layers
    };
    const char* title; // in the menu, not translated yet
    const char* command;
    const char* into = nullptr; // the argument of that name, if it has one
    Asks asks = Asks::Nothing;
    const char* number = nullptr;
    const char* label = nullptr; // of the number
    double usual = 0.0;
    bool canBeZero = false;
    const char* failed = nullptr;  // said after a reason
    const char* nothing = nullptr; // when there is nothing for it to do
};

std::span<const PathTool> pathTools();

// About the value of the command, for a preview as well as for what was done: one sentence for
// each thing that it says. Empty if it changes nothing.
QString pathResult(const QJsonObject& value);
// What it left as it was, and why. Empty if there is nothing of that kind.
QString pathLeft(const QJsonObject& value);
// Places to look at: what was left alone, or what goes.
std::vector<geom::Vec2> pathPlaces(const QJsonObject& value);

} // namespace hobel::shell
