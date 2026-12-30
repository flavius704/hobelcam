// SPDX-License-Identifier: EUPL-1.2
#include "shell/tool_icon.h"

#include "geom/shapes.h"

#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>

#include <cmath>

namespace hobel::shell {
namespace {

constexpr int kSide = 24;
constexpr double kDot = 1.8;

void paintPoints(QPainter& painter, const QPolygonF& points) {
    painter.save();
    painter.setBrush(painter.pen().color());
    for (const QPointF point : points)
        painter.drawEllipse(point, kDot, kDot);
    painter.restore();
}

QPolygonF corners(const std::optional<geom::Contour>& contour) {
    QPolygonF all;
    if (contour)
        for (const geom::Segment& segment : contour->segments())
            all << QPointF(segment.start().x, kSide - segment.start().y);
    return all;
}

void paintArrow(QPainter& painter) {
    painter.drawPolygon(
        QPolygonF({{6, 3}, {6, 19}, {10, 15.5}, {12.7, 21}, {15.2, 19.8}, {12.5, 14.4}, {18, 14}}));
}

void paintScissors(QPainter& painter) {
    painter.drawLine(QPointF(8.2, 14.6), QPointF(16.5, 3));
    painter.drawLine(QPointF(15.8, 14.6), QPointF(7.5, 3));
    painter.drawEllipse(QPointF(6.5, 17.5), 3.2, 3.2);
    painter.drawEllipse(QPointF(17.5, 17.5), 3.2, 3.2);
}

// The box around something, with its corners and its centre.
void paintBox(QPainter& painter) {
    painter.drawRect(QRectF(5, 5, 14, 14));
    painter.drawLine(QPointF(12, 9), QPointF(12, 15));
    painter.drawLine(QPointF(9, 12), QPointF(15, 12));
    paintPoints(painter, QPolygonF({{5, 5}, {19, 5}, {5, 19}, {19, 19}}));
}

// A rectangle with one side that is to be longer.
void paintLonger(QPainter& painter) {
    painter.drawRect(QRectF(3, 7, 10, 10));
    painter.drawLine(QPointF(13, 12), QPointF(21, 12));
    painter.drawPolyline(QPolygonF({{17.5, 8.5}, {21, 12}, {17.5, 15.5}}));
}

void paintShape(QPainter& painter, const DrawTool& tool) {
    const geom::Vec2 middle{12.0, 11.0};
    switch (tool.shape) {
    case DrawTool::Shape::Rectangle:
        painter.drawRect(QRectF(3, 6, 18, 12));
        break;
    case DrawTool::Shape::Circle:
        painter.drawEllipse(QPointF(12, 12), 8.5, 8.5);
        break;
    case DrawTool::Shape::Arc: {
        // From one end over the top to the other, which are 8 beside the centre and 3 below it.
        const double radius = std::hypot(8.0, 3.0);
        painter.drawArc(QRectF(12 - radius, 15 - radius, 2 * radius, 2 * radius), -329, 3538);
        paintPoints(painter, QList<QPointF>{{4, 18}, {20, 18}});
        break;
    }
    case DrawTool::Shape::Ellipse:
        painter.drawEllipse(QPointF(12, 12), 9.5, 5.5);
        break;
    case DrawTool::Shape::Polygon:
        painter.drawPolygon(corners(geom::polygonOutline(middle, 9.5, 5, 90.0)));
        break;
    case DrawTool::Shape::Star:
        painter.drawPolygon(corners(geom::starOutline(middle, 10.0, 4.2, 5, 90.0)));
        break;
    case DrawTool::Shape::Text:
    case DrawTool::Shape::CurveText:
        painter.drawPolyline(QPolygonF({{4, 20}, {12, 4}, {20, 20}}));
        painter.drawLine(QPointF(7, 14), QPointF(17, 14));
        break;
    case DrawTool::Shape::Line: {
        const QPolygonF points({{4, 18}, {10, 7}, {20, 14}});
        painter.drawPolyline(points);
        paintPoints(painter, points);
        break;
    }
    case DrawTool::Shape::Curve: {
        QPainterPath path(QPointF(4, 18));
        path.cubicTo({6, 0}, {16, 26}, {20, 6});
        painter.drawPath(path);
        paintPoints(painter, QList<QPointF>{{4, 18}, {20, 6}});
        break;
    }
    }
}

// A curve with a handle.
void paintNodes(QPainter& painter) {
    QPainterPath path(QPointF(4, 20));
    path.cubicTo({5, 10}, {9, 8}, {13, 8});
    path.cubicTo({17, 8}, {20, 11}, {20, 20});
    painter.drawPath(path);
    painter.drawLine(QPointF(5, 4), QPointF(20, 4));
    painter.drawLine(QPointF(12.5, 4), QPointF(12.5, 8));
    paintPoints(painter, QPolygonF({{4, 20}, {12.5, 8}, {20, 20}}));
}

void paintIcon(QPainter& painter, const Tool& tool) {
    switch (tool.kind) {
    case Tool::Kind::Select:
        return paintArrow(painter);
    case Tool::Kind::Cut:
        return paintScissors(painter);
    case Tool::Kind::Transform:
        return paintBox(painter);
    case Tool::Kind::Shape:
        return paintLonger(painter);
    case Tool::Kind::Nodes:
        return paintNodes(painter);
    case Tool::Kind::Draw:
        return paintShape(painter, *tool.draw);
    }
}

} // namespace

QIcon toolIcon(const Tool& tool, const QColor& colour) {
    QIcon icon;
    for (const int ratio : {1, 2, 3}) {
        QPixmap pixmap(kSide * ratio, kSide * ratio);
        pixmap.setDevicePixelRatio(ratio);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(colour, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        paintIcon(painter, tool);
        painter.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}

} // namespace hobel::shell
