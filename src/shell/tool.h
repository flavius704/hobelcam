// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/draw_tool.h"

namespace hobel::shell {

// What the left button does in the picture.
struct Tool {
    enum class Kind {
        Select,
        Draw,
        Cut,
        Transform, // selects and moves too, and there are numbers for it
        Shape,     // the same, with the numbers that one shape was drawn with
        Nodes      // of one object
    };
    Kind kind = Kind::Select;
    const DrawTool* draw = nullptr; // only to draw

    friend bool operator==(const Tool&, const Tool&) = default;
    // Both ways to place a text have one button.
    bool hasButtonOf(const Tool& other) const {
        return *this == other || (draw && other.draw && draw->isText() && other.draw->isText());
    }
};

} // namespace hobel::shell
