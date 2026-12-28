// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/bounds.h"
#include "proto/view.h"

#include <QSet>

#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace hobel::shell {

using IdSet = QSet<doc::Id>;
// Never null and never changed, so that a picture being painted can share it.
using SelectionPtr = std::shared_ptr<const IdSet>;

// A place that a person most likely means who points near it.
struct Snap {
    // The first is taken if two of them are as good as one place.
    enum class Kind {
        End, // of a segment, so also a corner
        Crossing,
        Middle, // of a line or an arc
        Centre, // of an arc, or of the box around an object with an inside
        Outline // the nearest point of one, if there is none of the others
    };
    Kind kind = Kind::Outline;
    geom::Vec2 point;

    friend bool operator==(const Snap&, const Snap&) = default;
};

// Finds the objects of a sheet that a person points at. Only those on visible layers that are
// not locked, as nothing can be done to the others.
class SheetIndex {
public:
    // What it knows of objects that are in the new view too is kept. Null for nothing.
    void show(const proto::ViewPtr& view, const doc::Id& sheet);

    // The object whose outline is nearest, if that is within reach. Of those that lie on each
    // other, the one in front. With `among` only objects in it count.
    std::optional<doc::Id> at(geom::Vec2 point, double reach, const IdSet* among = nullptr) const;

    enum class Take {
        Whole,  // what lies in the frame as a whole
        Touched // and what a part of the outline of does
    };
    std::vector<doc::Id> in(const geom::Bounds& frame, Take take) const;

    // One contour of an object.
    struct Outline {
        proto::DrawablePtr drawable;
        std::size_t contour = 0;

        const geom::Contour& operator*() const { return drawable->contours[contour]; }
        friend bool operator==(const Outline&, const Outline&) = default;
    };
    // The contour nearest to the point, by the rule of the commands that take a sheet and a
    // point. Unlike at() it takes the nearer of two however little that is, so that both mean
    // the same one.
    std::optional<Outline> outlineAt(geom::Vec2 point, double reach) const;
    // All that come within reach of the point, the one in front first.
    std::vector<Outline> outlinesAt(geom::Vec2 point, double reach) const;
    // The same for what is only read: one on a locked layer too, where there is no other.
    std::optional<Outline> lineAt(geom::Vec2 point, double reach) const;
    // The contour of the same object with the same number, locked or not. The object may have
    // been changed since, or be gone.
    std::optional<Outline> now(const Outline& before) const;
    // The nearest place where a contour turns by at least so much, in radians. Vertex i is where
    // segment i starts.
    struct Corner {
        Outline outline;
        std::size_t vertex = 0;
    };
    std::optional<Corner> cornerAt(geom::Vec2 point, double reach, double leastTurn) const;
    // Whether this very object, unchanged, can be pointed at.
    bool has(const proto::DrawablePtr& drawable) const;
    // Whether there is a locked one within reach.
    bool isLockedAt(geom::Vec2 point, double reach) const;
    // All the others that something on this one can meet, also the locked ones.
    std::vector<Outline> around(const Outline& outline) const;

    std::vector<doc::Id> all() const;
    std::vector<doc::Id> among(const IdSet& ids) const;
    struct Object {
        proto::DrawablePtr drawable;
        geom::Bounds bounds;
    };
    std::vector<Object> objects(const IdSet& ids) const; // the same ones

    // The best place within reach on the visible objects, also the locked ones, but none of
    // `without`, and on the sheet itself.
    std::optional<Snap> snap(geom::Vec2 point, double reach, const IdSet* without = nullptr) const;
    // The same on these objects only, and no mere outline.
    std::optional<Snap> grip(geom::Vec2 point, double reach, const IdSet& of) const;

private:
    struct Shape {
        proto::DrawablePtr drawable; // also keeps the address, by which it is found, in use
        geom::Bounds bounds;
        // Of a few segments each, contour after contour.
        std::vector<geom::Bounds> runs;
        // To snap to. They can be far from every segment.
        std::vector<geom::Vec2> centres;
    };
    class Nearest;
    static std::shared_ptr<const Shape> shapeOf(const proto::DrawablePtr& drawable);
    static bool touches(const Shape& shape, const geom::Bounds& frame);
    // Calls visit(outline, distance) for each outline within reach, from back to front.
    template <typename Visit>
    static void eachNear(const std::vector<std::shared_ptr<const Shape>>& shapes, geom::Vec2 point,
                         double reach, Visit&& visit);
    static std::optional<Outline> nearestOf(const std::vector<std::shared_ptr<const Shape>>& shapes,
                                            geom::Vec2 point, double reach);
    template <typename Wanted> void look(Nearest& nearest, Wanted&& isWanted) const;

    std::unordered_map<const proto::Drawable*, std::shared_ptr<const Shape>> m_known;
    std::vector<std::shared_ptr<const Shape>> m_shapes; // back to front
    std::vector<std::shared_ptr<const Shape>> m_locked;
    std::optional<doc::Size> m_sheet;
};

} // namespace hobel::shell
