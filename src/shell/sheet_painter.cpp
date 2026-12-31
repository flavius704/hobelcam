// SPDX-License-Identifier: EUPL-1.2
#include "shell/sheet_painter.h"

#include "geom/compare.h"

#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hobel::shell {
namespace {

// How far a drawn curve may be from the true one, in pixels. Less cannot be seen.
constexpr double kDeviation = 0.2;
constexpr double kMostPieces = 20000.0;
// An object smaller than this, in pixels, is drawn as a dot.
constexpr double kDot = 1.0;
// In pixels. Wide enough to cover the line under it.
constexpr double kMarkWidth = 2.0;
// More outlines than this follow the pointer as lines of one pixel, which take a quarter of the
// time.
constexpr std::size_t kMostWide = 300;

std::size_t pieces(double wanted) {
    return static_cast<std::size_t>(std::clamp(std::ceil(wanted), 1.0, kMostPieces));
}

std::size_t piecesOf(const geom::Segment& segment, double deviation) {
    if (segment.kind() == geom::Segment::Kind::Arc) {
        const double radius = segment.radius();
        if (geom::isExactlyAtMost(radius, deviation))
            return pieces(std::abs(segment.sweep()) / (0.5 * std::numbers::pi));
        // The height of an arc over its chord is r (1 - cos(angle / 2)).
        const double angle = 2.0 * std::acos(1.0 - deviation / radius);
        return pieces(std::abs(segment.sweep()) / angle);
    }
    // A chord over 1/n of the parameter is at most max|B''| / (8 n^2) away, and B'' of a cubic
    // is between 6 times these two differences.
    const geom::Vec2 a = segment.start() - 2.0 * segment.control1() + segment.control2();
    const geom::Vec2 b = segment.control1() - 2.0 * segment.control2() + segment.end();
    return pieces(std::sqrt(0.75 * std::max(geom::length(a), geom::length(b)) / deviation));
}

// A few segments of a contour as lines, in mm. Of a long contour only those runs are made and
// drawn that show.
struct Run {
    const geom::Contour* contour;
    std::size_t first;
    std::size_t last; // one past it
    geom::Bounds bounds;
    double deviation = 0.0; // the lines were made for this. Zero before that
    QPolygonF points;
};
constexpr std::size_t kLongestRun = 32;

struct Lines {
    proto::DrawablePtr drawable; // also keeps the address, by which it is found, in use
    geom::Bounds bounds;
    std::vector<Run> runs;
};

Lines linesOf(const proto::DrawablePtr& drawable) {
    Lines lines{drawable, {}, {}};
    for (const geom::Contour& contour : drawable->contours) {
        const std::size_t size = contour.segments().size();
        for (std::size_t first = 0; first < size; first += kLongestRun) {
            Run run{&contour, first, std::min(first + kLongestRun, size), {}, 0.0, {}};
            for (std::size_t i = run.first; i < run.last; ++i)
                run.bounds.include(contour.segments()[i].bounds());
            lines.bounds.include(run.bounds);
            lines.runs.push_back(std::move(run));
        }
    }
    return lines;
}

QPolygonF pointsOf(std::span<const geom::Segment> segments, double deviation) {
    const auto at = [](geom::Vec2 p) { return QPointF(p.x, p.y); };
    QPolygonF points;
    points << at(segments.front().start());
    for (const geom::Segment& segment : segments) {
        if (segment.kind() != geom::Segment::Kind::Line) {
            const std::size_t n = piecesOf(segment, deviation);
            for (std::size_t i = 1; i < n; ++i)
                points << at(segment.pointAt(static_cast<double>(i) / static_cast<double>(n)));
        }
        points << at(segment.end());
    }
    return points;
}

void makePoints(Run& run, double deviation) {
    run.deviation = deviation;
    run.points = pointsOf(
        std::span(run.contour->segments()).subspan(run.first, run.last - run.first), deviation);
}

bool overlaps(const geom::Bounds& a, const geom::Bounds& b) {
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y;
}

class LinePainter : public SheetPainter {
public:
    void show(proto::ViewPtr view, const doc::Id& sheet) override;
    void paint(QPainter& painter, const Camera& camera, const QRectF& area,
               const std::atomic<bool>& stop) override;
    void paintMarks(QPainter& painter, const Camera& camera, const QRectF& area, const Marks& marks,
                    const std::atomic<bool>& stop) override;
    geom::Bounds boundsOf(const IdSet& ids) const override;

private:
    struct Brushwork {
        geom::Bounds shown;
        double pixel = 1.0; // in mm
        double deviation = 0.0;
    };
    static Brushwork begin(QPainter& painter, const Camera& camera, const QRectF& area,
                           const geom::Transform& way);
    static void setPen(QPainter& painter, const QColor& colour, double width);
    void draw(QPainter& painter, const Brushwork& work, const proto::DrawablePtr& drawable);
    template <typename F> void forMarked(const IdSet& ids, F&& f) const;

    proto::ViewPtr m_view;
    const proto::ViewSheet* m_sheet = nullptr; // in m_view
    std::unordered_map<const proto::Drawable*, Lines> m_lines;
};

void LinePainter::show(proto::ViewPtr view, const doc::Id& sheet) {
    m_view = std::move(view);
    m_sheet = nullptr;
    std::unordered_map<const proto::Drawable*, Lines> before = std::exchange(m_lines, {});
    if (!m_view)
        return;
    const auto found = std::ranges::find(m_view->sheets, sheet, &proto::ViewSheet::id);
    if (found == m_view->sheets.end())
        return;
    m_sheet = &*found;
    for (const proto::ViewLayer& layer : m_sheet->layers) {
        for (const proto::DrawablePtr& drawable : layer.drawables) {
            if (auto known = before.extract(drawable.get()))
                m_lines.insert(std::move(known));
            else
                m_lines.emplace(drawable.get(), linesOf(drawable));
        }
    }
}

LinePainter::Brushwork LinePainter::begin(QPainter& painter, const Camera& camera,
                                          const QRectF& area, const geom::Transform& way) {
    // Of the objects as they are before they go that way.
    const double pixel = 1.0 / (camera.scale() * way.largestScale());
    // Two pixels more, as drawn lines have a width.
    const QRectF wide = area.adjusted(-2.0, -2.0, 2.0, 2.0);
    Brushwork work;
    if (const auto back = way.inverse())
        for (const QPointF corner :
             {wide.topLeft(), wide.topRight(), wide.bottomLeft(), wide.bottomRight()})
            work.shown.include((*back)(camera.toSheet(corner)));
    work.pixel = pixel;
    // In steps of two, so that a little zooming does not make all lines anew.
    work.deviation = std::exp2(std::floor(std::log2(kDeviation * pixel)));
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setTransform(camera.transform(), true);
    painter.setTransform(QTransform(way.a, way.b, way.c, way.d, way.e, way.f), true);
    painter.setBrush(Qt::NoBrush);
    return work;
}

void LinePainter::setPen(QPainter& painter, const QColor& colour, double width) {
    QPen pen(colour);
    pen.setCosmetic(true);
    // Qt counts the width of such a pen in pixels of the screen, however small they are.
    pen.setWidthF(width * painter.device()->devicePixelRatio());
    painter.setPen(pen);
}

void LinePainter::draw(QPainter& painter, const Brushwork& work,
                       const proto::DrawablePtr& drawable) {
    Lines& lines = m_lines.at(drawable.get());
    if (!overlaps(lines.bounds, work.shown))
        return;
    if (geom::isExactlyLess(std::max(lines.bounds.width(), lines.bounds.height()),
                            kDot * work.pixel)) {
        painter.drawPoint(QPointF(lines.bounds.min.x, lines.bounds.min.y));
        return;
    }
    for (Run& run : lines.runs) {
        if (!overlaps(run.bounds, work.shown))
            continue;
        if (!geom::isExactly(run.deviation, work.deviation))
            makePoints(run, work.deviation);
        painter.drawPolyline(run.points);
    }
}

void LinePainter::paint(QPainter& painter, const Camera& camera, const QRectF& area,
                        const std::atomic<bool>& stop) {
    if (!m_sheet)
        return;
    painter.save();
    const Brushwork work = begin(painter, camera, area, {});
    for (const proto::ViewLayer& layer : m_sheet->layers) {
        if (!layer.visible)
            continue;
        setPen(painter, QColor(layer.colour.red, layer.colour.green, layer.colour.blue), 1.0);
        for (const proto::DrawablePtr& drawable : layer.drawables) {
            if (stop)
                break;
            draw(painter, work, drawable);
        }
    }
    painter.restore();
}

template <typename F> void LinePainter::forMarked(const IdSet& ids, F&& f) const {
    if (!m_sheet || ids.isEmpty())
        return;
    for (const proto::ViewLayer& layer : m_sheet->layers)
        if (layer.visible && !layer.locked)
            for (const proto::DrawablePtr& drawable : layer.drawables)
                if (ids.contains(drawable->id))
                    f(drawable);
}

void LinePainter::paintMarks(QPainter& painter, const Camera& camera, const QRectF& area,
                             const Marks& marks, const std::atomic<bool>& stop) {
    painter.save();
    const Brushwork work = begin(painter, camera, area, marks.way);
    setPen(painter, marks.colour, kMarkWidth);
    forMarked(*marks.ids, [&](const proto::DrawablePtr& drawable) {
        if (!stop)
            draw(painter, work, drawable);
    });
    painter.restore();
}

geom::Bounds LinePainter::boundsOf(const IdSet& ids) const {
    geom::Bounds bounds;
    forMarked(ids, [&](const proto::DrawablePtr& drawable) {
        bounds.include(m_lines.at(drawable.get()).bounds);
    });
    return bounds;
}

} // namespace

void paintOutline(QPainter& painter, const Camera& camera, const geom::Contour& outline,
                  const QColor& colour) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(colour, kMarkWidth));
    painter.setBrush(Qt::NoBrush);
    painter.drawPolyline(
        camera.transform().map(pointsOf(outline.segments(), kDeviation / camera.scale())));
    painter.restore();
}

void paintOutlines(QPainter& painter, const Camera& camera, std::span<const geom::Contour> outlines,
                   geom::Vec2 at, const QColor& colour) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(colour, outlines.size() > kMostWide ? 1.0 : kMarkWidth));
    painter.setBrush(Qt::NoBrush);
    const QTransform toCanvas = QTransform::fromTranslate(at.x, at.y) * camera.transform();
    const QRectF area =
        QRectF(painter.window()).adjusted(-kMarkWidth, -kMarkWidth, kMarkWidth, kMarkWidth);
    for (const geom::Contour& outline : outlines) {
        const geom::Bounds bounds = outline.bounds();
        const QRectF box = toCanvas.mapRect(
            QRectF(QPointF(bounds.min.x, bounds.min.y), QPointF(bounds.max.x, bounds.max.y)));
        if (box.right() < area.left() || box.left() > area.right() || box.bottom() < area.top() ||
            box.top() > area.bottom())
            continue;
        if (geom::isExactlyLess(box.width(), kDot) && geom::isExactlyLess(box.height(), kDot))
            painter.drawPoint(box.center());
        else
            painter.drawPolyline(
                toCanvas.map(pointsOf(outline.segments(), kDeviation / camera.scale())));
    }
    painter.restore();
}

std::unique_ptr<SheetPainter> makeSheetPainter() {
    return std::make_unique<LinePainter>();
}

} // namespace hobel::shell
