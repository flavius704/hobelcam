// SPDX-License-Identifier: EUPL-1.2
#include "shell/snap_mark.h"

#include <QPainter>
#include <QPolygonF>

namespace hobel::shell {
namespace {

constexpr double kSize = 6.0; // from the middle to a side, in pixels
constexpr QColor kColour(0, 140, 60);

void paintShape(QPainter& painter, Snap::Kind kind) {
    switch (kind) {
    case Snap::Kind::End:
        painter.drawRect(QRectF(-kSize, -kSize, 2 * kSize, 2 * kSize));
        break;
    case Snap::Kind::Crossing:
        painter.drawLine(QPointF(-kSize, -kSize), QPointF(kSize, kSize));
        painter.drawLine(QPointF(-kSize, kSize), QPointF(kSize, -kSize));
        break;
    case Snap::Kind::Middle:
        painter.drawPolygon(QPolygonF({{-kSize, kSize}, {kSize, kSize}, {0.0, -kSize}}));
        break;
    case Snap::Kind::Centre:
        painter.drawEllipse(QPointF(), kSize, kSize);
        break;
    case Snap::Kind::Outline:
        painter.drawPolygon(
            QPolygonF({{-kSize, -kSize}, {kSize, -kSize}, {-kSize, kSize}, {kSize, kSize}}));
        break;
    }
}

} // namespace

void paintSnapMark(QPainter& painter, QPointF at, Snap::Kind kind) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    painter.translate(at);
    // On a light edge, as what is below can have any colour.
    for (const QPen& pen : {QPen(Qt::white, 5.0), QPen(kColour, 2.0)}) {
        painter.setPen(pen);
        paintShape(painter, kind);
    }
    painter.restore();
}

} // namespace hobel::shell
