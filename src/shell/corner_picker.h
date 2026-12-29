// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/corner.h"
#include "shell/path_tools.h"
#include "shell/sheet_index.h"

#include <QJsonObject>
#include <QString>

#include <optional>

namespace hobel::shell {

// Which corner a person means who points at it, or at the two sides of it one after the other,
// and what the command of a tool would make of it. It goes by the rules of that command, so that
// the person sees the cut before the click.
class CornerPicker {
public:
    struct Look {
        enum class Kind {
            Nothing, // there is no corner, or no side
            Locked,  // only something that nothing can be done to
            Side,    // a click keeps it as the first of the two
            Same,    // it is the first one again
            Apart,   // the first one has no corner with it
            Open,    // the object has an open outline, which has no inside
            Crossed, // the outline crosses itself so that neither side of it is the inside
            Corner,  // a click treats it
            Left     // a click would leave it as it is
        };
        Kind kind = Kind::Nothing;
        std::optional<geom::Contour> side; // that is pointed at, unless it is the first
        std::optional<geom::Vec2> corner;
        std::optional<geom::Contour> cut;                     // that takes the place of the corner
        geom::CornerResult why = geom::CornerResult::Treated; // it is left
        doc::Id object;
        QJsonObject args; // of the command, all but the objects

        // Whether a click here is about the corner, and not about selecting something.
        bool isPick() const { return kind != Kind::Nothing && kind != Kind::Locked; }
    };

    // `tool` is one that a click can be used with, and `args` are what its command gets for the
    // selected objects. Without them no cut is worked out. `index` shows what is on the sheet.
    Look at(const SheetIndex& index, geom::Vec2 point, double reach, const PathTool& tool,
            const std::optional<QJsonObject>& args);

    // The side that was clicked first. `isChanging` if the sheet is about to be shown anew after
    // something the person did before that. Then it is looked for again at the same point.
    void keep(const SheetIndex& index, geom::Vec2 point, double reach, bool isChanging = false);
    void letGo() { m_first.reset(); }
    void expectChange(); // as if it had been clicked just now, with `isChanging`
    std::optional<geom::Contour> kept() const;
    std::optional<geom::Vec2> keptAt() const; // where it was clicked
    double keptWithin() const;                // and within which reach, 0 without one
    // Lets go of it if it is not on the sheet any more as it was.
    void check(const SheetIndex& index, bool isChanging = false);

private:
    // From one corner of a contour to the next. A line that is made of several is one side.
    struct Side {
        // The halves of an outline with one corner that meet in the middle of a segment: the
        // first ends there with its last one, the second begins there with its first one.
        enum class Part { Whole, FirstHalf, SecondHalf };
        SheetIndex::Outline outline;
        std::size_t first = 0; // segment
        std::size_t count = 0;
        Part part = Part::Whole;

        geom::Contour contour() const;
        friend bool operator==(const Side&, const Side&) = default;
    };
    struct Corner {
        SheetIndex::Outline outline;
        std::size_t vertex = 0;
        std::optional<geom::Vec2> near; // the side of a T-bone

        friend bool operator==(const Corner&, const Corner&) = default;
    };
    struct First {
        Side side;
        geom::Vec2 point;
        double reach = 0.0;
        bool isChanging = false;
    };
    static Side sideOf(const SheetIndex::Outline& outline, geom::Vec2 point);
    static std::optional<Side> sideAt(const SheetIndex& index, geom::Vec2 point, double reach);
    static std::optional<Corner> between(const Side& first, const Side& second, geom::Vec2 point);
    // The same first side of the outline that the second one belongs to, if both have it.
    static Side sharedBy(const First& first, const Side& second);
    // A corner of any outline that both have a part in. `second` becomes the side of that one.
    static std::optional<Corner> inCommon(const SheetIndex& index, const First& first, Side& second,
                                          geom::Vec2 point);
    Look lookAt(const Corner& corner, const PathTool& tool, const std::optional<QJsonObject>& args);

    std::optional<First> m_first;
    // Mostly the pointer stays at one for a while.
    struct Known {
        Corner corner;
        const PathTool* tool;
        QJsonObject args;
        Look look;
    };
    std::optional<Known> m_known;
};

// For the strip of the tool.
QString cornerHint(const PathTool& tool, bool hasFirst, const CornerPicker::Look& look = {});

} // namespace hobel::shell
