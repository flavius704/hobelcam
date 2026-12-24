// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/path.h"
#include "shell/sheet_index.h"

#include <optional>
#include <vector>

namespace hobel::shell {

// Says what path.trim would take away at a place of the sheet, so that the person sees it before
// the click. It goes by the rules of that command.
class Scissors {
public:
    struct Cut {
        enum class Kind {
            Nothing,   // there is no contour
            Locked,    // only one that nothing can be done to
            Piece,     // up to where it meets something
            Object,    // all of the object, as it meets something at its ends only
            Contour,   // the same with one contour of several
            NoMeeting, // it meets nothing
            AtMeeting  // the point is where it does
        };
        Kind kind = Kind::Nothing;
        std::optional<geom::Contour> piece; // that goes with a click, if any does
        // The object that is cut, and then those that it can meet.
        std::vector<doc::Id> objects;
    };

    // `index` shows this view.
    Cut at(const proto::ViewPtr& view, const SheetIndex& index, geom::Vec2 point, double reach);

private:
    // The contour that the pointer was at last. Mostly it stays at one for a while.
    struct Target {
        proto::ViewPtr view;
        SheetIndex::Outline outline;
        std::vector<doc::Id> objects;
        geom::Trimmer trimmer;
    };
    std::optional<Target> m_target;
};

} // namespace hobel::shell
