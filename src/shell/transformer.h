// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/transform.h"
#include "shell/sheet_index.h"

#include <QJsonObject>
#include <QString>

#include <optional>
#include <vector>

namespace hobel::shell {

// A place on the box around the selected objects. In rows from the lower left one.
enum class Anchor {
    LowerLeft,
    Lower,
    LowerRight,
    Left,
    Centre,
    Right,
    UpperLeft,
    Upper,
    UpperRight
};
inline constexpr int kAnchors = 9;
geom::Vec2 placeOf(Anchor anchor, const geom::Bounds& box);

// What a person asks for with numbers, all of it about the reference point.
struct TransformOrder {
    enum class Kind { MoveTo, MoveBy, CopyBy, Turn, Size, Slant, MirrorSides, MirrorHeights };
    Kind kind = Kind::MoveBy;
    // Along x and y as far as it was said: mm, degrees, or percent of the size. An angle to turn
    // by is x. What is left out stays as it is.
    std::optional<double> x = {};
    std::optional<double> y = {};
    bool isPercent = false; // a size
    // The other side of a size goes along. Then only one of the two counts, x before y.
    bool isProportional = false;
};

// The selected objects, the point that numbers about them refer to, and what the commands have
// to be told for it.
class Transformer {
public:
    // Of other objects than before, the point is again where it was last chosen on the box. Of
    // the same ones, it goes along if all of them were moved or sized alike, whoever did it.
    // Otherwise it stays, as it is what they were turned about. Returns whether they are others.
    bool take(std::vector<SheetIndex::Object> objects);
    // Copies that are this far from those that were there, or those that the copies came from.
    // The point goes along.
    void follow(std::vector<SheetIndex::Object> objects, geom::Vec2 by);
    void choose(Anchor anchor);
    void put(geom::Vec2 point);

    bool isEmpty() const { return m_objects.empty(); }
    const geom::Bounds& box() const { return m_box; }
    // Whether it is more than a line, so that it can be given a size in this direction.
    bool hasWidth() const;
    bool hasHeight() const;
    // Nothing without objects.
    const std::optional<geom::Vec2>& point() const { return m_point; }
    Anchor chosen() const { return m_anchor; } // last
    // Nothing if the point is somewhere else.
    std::optional<Anchor> anchor() const;

    struct Call {
        QString command;
        QJsonObject args;             // all but the objects
        std::optional<geom::Vec2> by; // if it only moves them
    };
    // Whether a move or a size would bring something to where no coordinates are. The host refuses
    // that too, but a move shows before it has answered.
    bool isTooFar(const TransformOrder& order) const;
    // Nothing if it would change nothing, or cannot be done.
    std::optional<Call> call(const TransformOrder& order) const;

private:
    // By how much a size makes them larger. Nothing if it cannot be done.
    std::optional<geom::Vec2> factors(const TransformOrder& order) const;
    geom::Vec2 way(const TransformOrder& order) const; // of one that moves
    void goAlong(const std::optional<Anchor>& on, const geom::Transform& way);
    void set(std::vector<SheetIndex::Object> objects);

    std::vector<SheetIndex::Object> m_objects; // by their ids
    geom::Bounds m_box;
    Anchor m_anchor = Anchor::Centre;
    std::optional<geom::Vec2> m_point;
};

} // namespace hobel::shell
