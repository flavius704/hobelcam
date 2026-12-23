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

    std::vector<doc::Id> all() const;
    std::vector<doc::Id> among(const IdSet& ids) const;

private:
    struct Shape {
        proto::DrawablePtr drawable; // also keeps the address, by which it is found, in use
        geom::Bounds bounds;
        // Of a few segments each, contour after contour.
        std::vector<geom::Bounds> runs;
    };
    static std::shared_ptr<const Shape> shapeOf(const proto::DrawablePtr& drawable);
    static bool touches(const Shape& shape, const geom::Bounds& frame);

    std::unordered_map<const proto::Drawable*, std::shared_ptr<const Shape>> m_known;
    std::vector<std::shared_ptr<const Shape>> m_shapes; // back to front
};

} // namespace hobel::shell
