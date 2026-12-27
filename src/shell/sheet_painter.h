// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/transform.h"
#include "proto/view.h"
#include "shell/camera.h"
#include "shell/sheet_index.h"

#include <QColor>
#include <QRectF>

#include <atomic>
#include <memory>
#include <span>

class QPainter;

namespace hobel::shell {

// Draws a sheet of a view. The only thing a canvas knows of how that is done, so that another
// way, such as OpenGL, can take the place of this one. Used in one thread, any one.
class SheetPainter {
public:
    SheetPainter() = default;
    virtual ~SheetPainter() = default;
    SheetPainter(const SheetPainter&) = delete;
    SheetPainter& operator=(const SheetPainter&) = delete;

    // Null for nothing. What it has made for objects that are in the new view too is kept.
    virtual void show(proto::ViewPtr view, const doc::Id& sheet) = 0;
    // `area` is the part of the canvas to paint, in the pixels of the camera. Gives up early,
    // with a part of the picture, once `stop` is true.
    virtual void paint(QPainter& painter, const Camera& camera, const QRectF& area,
                       const std::atomic<bool>& stop) = 0;

    // The selected objects that the person can do something to, once more and in one colour,
    // moved, turned or sized.
    struct Marks {
        SelectionPtr ids;
        geom::Transform way;
        QColor colour;
    };
    virtual void paintMarks(QPainter& painter, const Camera& camera, const QRectF& area,
                            const Marks& marks, const std::atomic<bool>& stop) = 0;
    // Around those objects, where they are before that.
    virtual geom::Bounds boundsOf(const IdSet& ids) const = 0;
};

std::unique_ptr<SheetPainter> makeSheetPainter();

// One that is not in the view, looking like the selected ones.
void paintOutline(QPainter& painter, const Camera& camera, const geom::Contour& outline,
                  const QColor& colour);
// Several, moved to there.
void paintOutlines(QPainter& painter, const Camera& camera, std::span<const geom::Contour> outlines,
                   geom::Vec2 at, const QColor& colour);

} // namespace hobel::shell
