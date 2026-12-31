// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/bounds.h"
#include "geom/compare.h"
#include "geom/vec2.h"

#include <QPointF>
#include <QSizeF>
#include <QTransform>

namespace hobel::shell {

// Which part of a sheet a canvas shows. A sheet has its origin at the bottom left and Y up, a
// canvas at the top left and Y down. Pixels are those of the widget, not of the screen.
class Camera {
public:
    double scale() const { return m_scale; } // pixels per mm

    QPointF toCanvas(geom::Vec2 point) const;
    geom::Vec2 toSheet(QPointF point) const;
    QTransform transform() const; // toCanvas() for a painter
    // For roundedTo(): steps of a power of ten below the size of a pixel. The hand is not more
    // exact than that, and the numbers stay ones that a person can read.
    double stepsPerMm() const;

    // The drawing follows the pointer.
    void pan(QPointF by) { m_origin += by; }
    // What is at this point stays there. Does nothing beyond the smallest and largest scale.
    void zoom(double factor, QPointF at);
    // The whole sheet in the middle, with a margin.
    void fit(doc::Size sheet, QSizeF canvas);
    void fitArea(const geom::Bounds& area, QSizeF canvas);

    friend bool operator==(const Camera& a, const Camera& b) {
        // Not that of QPointF, which takes points that are close for equal.
        return geom::isExactly(a.m_scale, b.m_scale) &&
               geom::isExactly(a.m_origin.x(), b.m_origin.x()) &&
               geom::isExactly(a.m_origin.y(), b.m_origin.y());
    }

private:
    double m_scale = 1.0;
    QPointF m_origin; // where the canvas has the origin of the sheet
};

// To so many steps in a mm, which can be less than one. As it is for 0.
double roundedTo(double value, double perMm);

} // namespace hobel::shell
