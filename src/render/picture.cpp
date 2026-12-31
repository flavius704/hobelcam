// SPDX-License-Identifier: EUPL-1.2
#include "render/picture.h"

#include "doc/selector.h"
#include "doc/session.h"
#include "geom/compare.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace hobel::render {
namespace {

using geom::Bounds;
using geom::Segment;
using geom::Vec2;

using GoesOn = std::function<bool()>;

// All in pixels.
constexpr double kLineWidth = 1.5;
// How far a drawn curve may be from the true one. Less cannot be seen.
constexpr double kDeviation = 0.1;
// An object smaller than this is drawn as a dot.
constexpr double kDot = 1.0;
constexpr double kDotSize = 3.0;
constexpr int kLetters = 12;
constexpr double kBetweenGridLines = 70.0;
constexpr double kAroundLabel = 2.0;
constexpr int kPreviewSide = 256;

constexpr QRgb kAround = qRgb(0xd8, 0xda, 0xdd);
constexpr QRgb kEdge = qRgb(0x80, 0x84, 0x88);
constexpr QRgb kGrid = qRgb(0xd4, 0xe2, 0xf0);
constexpr QRgb kWriting = qRgb(0x20, 0x20, 0x20);

bool overlaps(const Bounds& a, const Bounds& b) {
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y;
}

// Where things are in the picture, which has its origin at the top left and Y down.
struct Mapping {
    double scale = 1.0; // pixels per mm
    Vec2 origin;        // the place in mm at the lower left corner of the picture
    int width = 0;
    int height = 0;

    QPointF at(Vec2 p) const {
        return {(p.x - origin.x) * scale, height - (p.y - origin.y) * scale};
    }
    Bounds shown() const {
        Bounds bounds;
        bounds.include(origin);
        bounds.include(origin + (1.0 / scale) * Vec2{double(width), double(height)});
        return bounds;
    }
};

// The part of the line that is inside, or nothing. Qt is not made for coordinates millions of
// pixels away, and a sheet can have those.
std::optional<QLineF> clipped(QPointF from, QPointF to, const QRectF& inside) {
    double first = 0.0;
    double last = 1.0;
    const QPointF way = to - from;
    // Each side as: from + t way is inside where t step <= room.
    const auto cut = [&](double step, double room) {
        if (geom::isExactly(step, 0.0))
            return room >= 0.0;
        const double t = room / step;
        if (step < 0.0)
            first = std::max(first, t);
        else
            last = std::min(last, t);
        return first <= last;
    };
    if (!cut(-way.x(), from.x() - inside.left()) || !cut(way.x(), inside.right() - from.x()) ||
        !cut(-way.y(), from.y() - inside.top()) || !cut(way.y(), inside.bottom() - from.y()))
        return std::nullopt;
    // Not computed where nothing is cut, so that lines go on where the last one ended.
    return QLineF(first > 0.0 ? from + first * way : from, last < 1.0 ? from + last * way : to);
}

// Draws contours as lines, in pixels and only what shows.
class Pen {
public:
    Pen(QPainter& painter, const Mapping& mapping, const GoesOn& goesOn)
        : m_painter(painter), m_mapping(mapping), m_goesOn(goesOn), m_shown(mapping.shown()),
          m_inside(QRectF(0, 0, mapping.width, mapping.height).adjusted(-8, -8, 8, 8)) {}

    void draw(const geom::Contour& contour) {
        std::size_t count = 0;
        for (const Segment& segment : contour.segments()) {
            if (count++ % 256 == 0 && !m_goesOn())
                break;
            draw(segment);
        }
        flush();
    }

private:
    // A painter takes much longer for one long line than for its parts.
    static constexpr qsizetype kMostPoints = 64;

    void draw(const Segment& segment) {
        const Bounds bounds = boundsOf(segment);
        if (!overlaps(bounds, m_shown))
            return;
        if (isFlat(segment, bounds))
            return line(m_mapping.at(segment.start()), m_mapping.at(segment.end()));
        const auto [first, second] = segment.split(0.5);
        draw(first);
        draw(second);
    }

    // Not the smallest ones for a cubic, but enough here and quick.
    static Bounds boundsOf(const Segment& segment) {
        if (segment.kind() == Segment::Kind::Arc)
            return segment.bounds();
        Bounds bounds;
        bounds.include(segment.start());
        bounds.include(segment.end());
        if (segment.kind() == Segment::Kind::Cubic) {
            bounds.include(segment.control1());
            bounds.include(segment.control2());
        }
        return bounds;
    }

    // Whether the line from end to end is as good.
    bool isFlat(const Segment& segment, const Bounds& bounds) const {
        if (segment.kind() == Segment::Kind::Line)
            return true;
        const double most = kDeviation / m_mapping.scale;
        // Also the end for one that cannot be split any finer, far away from the origin.
        if (std::max(bounds.width(), bounds.height()) <= most)
            return true;
        if (segment.kind() == Segment::Kind::Arc)
            return std::abs(segment.bulge()) * geom::distance(segment.start(), segment.end()) <=
                   2.0 * most;
        // The chord of a cubic is at most max|B''| / 8 away, and B'' is between 6 times these.
        const Vec2 a = segment.start() - 2.0 * segment.control1() + segment.control2();
        const Vec2 b = segment.control1() - 2.0 * segment.control2() + segment.end();
        return 0.75 * std::max(geom::length(a), geom::length(b)) <= most;
    }

    void line(QPointF from, QPointF to) {
        const auto part = clipped(from, to, m_inside);
        if (!part)
            return;
        if (m_points.isEmpty() || m_points.back() != part->p1() || m_points.size() >= kMostPoints) {
            flush();
            m_points << part->p1();
        }
        m_points << part->p2();
    }

    void flush() {
        if (m_points.size() > 1)
            m_painter.drawPolyline(m_points);
        m_points.clear();
    }

    QPainter& m_painter;
    const Mapping& m_mapping;
    const GoesOn& m_goesOn;
    const Bounds m_shown;
    const QRectF m_inside;
    QPolygonF m_points;
};

QPen linePen(QColor colour, double width) {
    QPen pen(colour, width);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    return pen;
}

// ---- The grid

// Lines at whole multiples of 1, 2 or 5 and a power of ten.
struct Step {
    int digit = 1;
    int power = 0;

    double size() const { return digit * std::pow(10.0, power); }
    QString label(double value) const { return QString::number(value, 'f', std::max(-power, 0)); }
};

Step stepOver(double least) {
    const int power = int(std::floor(std::log10(least)));
    for (const int digit : {1, 2, 5})
        if (const Step step{digit, power}; step.size() >= least)
            return step;
    return {1, power + 1};
}

QFont font() {
    QFont font;
    font.setPixelSize(kLetters);
    return font;
}

// How the area fits into a picture, with room for the numbers of a grid at the left and below.
struct Layout {
    Mapping mapping;
    QRectF plot;
    Step step;
};

Layout layoutFor(const Bounds& area, int longSide, bool hasGrid) {
    const QFontMetricsF metrics(font());
    const double longest = std::max(area.width(), area.height());
    // At least an eighth, or a long strip would be a line.
    const double width = std::max(area.width(), longest / 8.0);
    const double height = std::max(area.height(), longest / 8.0);
    double left = 0.0;
    const double below = hasGrid ? std::ceil(metrics.height()) + 4.0 : 0.0;

    Layout layout;
    const auto fit = [&] {
        layout.mapping.scale = std::min((longSide - left) / width, (longSide - below) / height);
        const double scale = layout.mapping.scale;
        layout.mapping.width = std::clamp(int(std::lround(width * scale + left)), 1, longSide);
        layout.mapping.height = std::clamp(int(std::lround(height * scale + below)), 1, longSide);
        layout.plot = QRectF(left, 0, layout.mapping.width - left, layout.mapping.height - below);
        const Vec2 centre = geom::midpoint(area.min, area.max);
        layout.mapping.origin = centre - (1.0 / scale) * Vec2{left + layout.plot.width() / 2.0,
                                                              below + layout.plot.height() / 2.0};
    };
    fit();
    if (!hasGrid)
        return layout;
    // How wide the numbers are depends on the step, and the step on the room they leave.
    for (int round = 0; round < 3; ++round) {
        const Bounds shown = layout.mapping.shown();
        const double pixel = 1.0 / layout.mapping.scale;
        const auto widest = [&](double from, double to) {
            return std::max(metrics.horizontalAdvance(layout.step.label(from)),
                            metrics.horizontalAdvance(layout.step.label(to)));
        };
        layout.step = stepOver(kBetweenGridLines * pixel);
        layout.step =
            stepOver(std::max(kBetweenGridLines, widest(shown.min.x, shown.max.x) + 12.0) * pixel);
        // Long numbers in a small picture must leave some of it for the drawing.
        left =
            std::min(std::ceil(widest(shown.min.y, shown.max.y)) + 6.0, std::floor(longSide / 2.0));
        fit();
    }
    return layout;
}

// Draws what is at every line in the range.
template <typename F> void eachLine(const Step& step, double from, double to, F&& draw) {
    const double size = step.size();
    const double last = std::floor(to / size);
    for (double n = std::ceil(from / size); n <= last; n += 1.0)
        draw(n * size);
}

void drawGrid(QPainter& painter, const Layout& layout) {
    const Bounds shown = layout.mapping.shown();
    painter.setPen(QPen(QColor(kGrid), 1.0));
    const auto isIn = [&](double at, double from, double to) { return at >= from && at <= to; };
    eachLine(layout.step, shown.min.x, shown.max.x, [&](double x) {
        const double at = layout.mapping.at({x, 0.0}).x();
        if (isIn(at, layout.plot.left(), layout.plot.right()))
            painter.drawLine(QPointF(at, layout.plot.top()), QPointF(at, layout.plot.bottom()));
    });
    eachLine(layout.step, shown.min.y, shown.max.y, [&](double y) {
        const double at = layout.mapping.at({0.0, y}).y();
        if (isIn(at, layout.plot.top(), layout.plot.bottom()))
            painter.drawLine(QPointF(layout.plot.left(), at), QPointF(layout.plot.right(), at));
    });
}

// Over what the lines have left there.
void drawNumbers(QPainter& painter, const Layout& layout) {
    const Bounds shown = layout.mapping.shown();
    const QRectF& plot = layout.plot;
    const double width = layout.mapping.width;
    const double height = layout.mapping.height;
    painter.fillRect(QRectF(0, 0, plot.left(), height), Qt::white);
    painter.fillRect(QRectF(0, plot.bottom(), width, height - plot.bottom()), Qt::white);
    painter.setPen(QColor(kWriting));
    painter.drawLine(plot.bottomLeft(), plot.topLeft());
    painter.drawLine(plot.bottomLeft(), plot.bottomRight());
    const QFontMetricsF metrics(painter.font());
    eachLine(layout.step, shown.min.x, shown.max.x, [&](double x) {
        const QString label = layout.step.label(x);
        const double at = layout.mapping.at({x, 0.0}).x();
        const double half = metrics.horizontalAdvance(label) / 2.0;
        if (at >= plot.left() && at - half >= 0.0 && at + half <= width)
            painter.drawText(QPointF(at - half, height - 2.0 - metrics.descent()), label);
    });
    eachLine(layout.step, shown.min.y, shown.max.y, [&](double y) {
        const QString label = layout.step.label(y);
        const double at = layout.mapping.at({0.0, y}).y();
        const double half = (metrics.ascent() - metrics.descent()) / 2.0;
        // A number without its first digits would be a wrong one.
        const double start = plot.left() - 3.0 - metrics.horizontalAdvance(label);
        if (at <= plot.bottom() && at - half >= 0.0 && start >= 0.0)
            painter.drawText(QPointF(start, at + half), label);
    });
}

// ---- Ids beside the objects

// Which parts of a picture have a label already. In squares of a few pixels, as there can be
// thousands of labels.
class Taken {
public:
    explicit Taken(const QRectF& area)
        : m_area(area), m_columns(int(std::ceil(area.width() / kSquare))),
          m_rows(int(std::ceil(area.height() / kSquare))),
          m_squares(std::size_t(std::max(m_columns, 0)) * std::size_t(std::max(m_rows, 0))) {}

    // False if it is not free or not whole inside.
    bool take(const QRectF& label) {
        if (!m_area.contains(label))
            return false;
        const QRectF there = label.translated(-m_area.topLeft());
        const int left = int(there.left() / kSquare);
        const int right = std::min(int(there.right() / kSquare), m_columns - 1);
        const int top = int(there.top() / kSquare);
        const int bottom = std::min(int(there.bottom() / kSquare), m_rows - 1);
        for (int row = top; row <= bottom; ++row)
            for (int column = left; column <= right; ++column)
                if (m_squares[index(row, column)])
                    return false;
        for (int row = top; row <= bottom; ++row)
            for (int column = left; column <= right; ++column)
                m_squares[index(row, column)] = true;
        return true;
    }

private:
    static constexpr double kSquare = 4.0;

    std::size_t index(int row, int column) const {
        return std::size_t(row) * std::size_t(m_columns) + std::size_t(column);
    }

    QRectF m_area;
    int m_columns;
    int m_rows;
    std::vector<bool> m_squares;
};

// Beside the object if there is room, else within it.
std::optional<QRectF> placeFor(QSizeF size, const QRectF& object, const QRectF& plot,
                               Taken& taken) {
    // The part of a large one that shows.
    const QRectF seen = object.intersected(plot.adjusted(-1, -1, 1, 1));
    const double above = seen.top() - size.height() - kAroundLabel;
    const double below = seen.bottom() + kAroundLabel;
    const double inTop = seen.top() + kAroundLabel;
    const double inLeft = seen.left() + kAroundLabel;
    const QPointF places[]{
        {seen.left(), above},
        {seen.right() - size.width(), above},
        {seen.right() + kAroundLabel, seen.top()},
        {seen.left() - size.width() - kAroundLabel, seen.top()},
        {seen.left(), below},
        {seen.right() - size.width(), below},
        {inLeft, inTop},
        {seen.right() - size.width() - kAroundLabel, inTop},
        {seen.center().x() - size.width() / 2.0, seen.center().y() - size.height() / 2.0},
        {inLeft, seen.bottom() - size.height() - kAroundLabel},
    };
    for (const QPointF& place : places)
        if (const QRectF label(place, size); taken.take(label))
            return label;
    return std::nullopt;
}

struct Named {
    QString id;
    QRectF bounds;
};

qint64 drawLabels(QPainter& painter, const Layout& layout, const std::vector<Named>& objects,
                  const GoesOn& goesOn) {
    const QFontMetricsF metrics(painter.font());
    Taken taken(layout.plot);
    qint64 leftOut = 0;
    for (const Named& object : objects) {
        if (!goesOn())
            break;
        const QSizeF size(metrics.horizontalAdvance(object.id) + 4.0,
                          metrics.ascent() + metrics.descent());
        const auto place = placeFor(size, object.bounds, layout.plot, taken);
        if (!place) {
            ++leftOut;
            continue;
        }
        painter.fillRect(*place, QColor(255, 255, 255, 210));
        painter.setPen(QColor(kWriting));
        painter.drawText(QPointF(place->left() + 2.0, place->top() + metrics.ascent()), object.id);
    }
    return leftOut;
}

// ---- The picture

void drawObject(Pen& pen, const doc::Object& object) {
    if (const auto* path = std::get_if<doc::Path>(&object.content))
        for (const geom::Contour& contour : path->contours)
            pen.draw(contour);
    if (const auto* group = std::get_if<doc::Group>(&object.content))
        for (const doc::ObjectPtr& child : group->children)
            drawObject(pen, *child);
}

struct Drawn {
    QImage image; // null if it was stopped
    Mapping mapping;
    qint64 labelsLeftOut = 0;
};

Drawn draw(const doc::Sheet& sheet, const doc::PictureRequest& request, const GoesOn& goesOn) {
    const Layout layout = layoutFor(request.area, request.longSide, request.hasGrid);
    const Mapping& mapping = layout.mapping;
    const Bounds shown = mapping.shown();
    QImage image(mapping.width, mapping.height, QImage::Format_RGB32);
    image.fill(kAround);
    QPainter painter(&image);
    painter.setFont(font());
    painter.setRenderHint(QPainter::Antialiasing);

    const QRectF whole(mapping.at({0.0, sheet.size.height}), mapping.at({sheet.size.width, 0.0}));
    const QRectF seen =
        whole.intersected(QRectF(0, 0, mapping.width, mapping.height).adjusted(-8, -8, 8, 8));
    painter.fillRect(seen, Qt::white);
    if (request.hasGrid)
        drawGrid(painter, layout);
    painter.setPen(QPen(QColor(kEdge), 1.0));
    painter.setBrush(Qt::NoBrush);
    if (!seen.isEmpty())
        painter.drawRect(seen);

    std::vector<Named> named;
    Pen pen(painter, mapping, goesOn);
    for (const doc::LayerPtr& layer : sheet.layers) {
        if (!layer->visible)
            continue;
        const QColor colour(layer->colour.red, layer->colour.green, layer->colour.blue);
        painter.setPen(linePen(colour, kLineWidth));
        for (const doc::ObjectPtr& object : layer->objects) {
            if (!goesOn())
                return {};
            const Bounds bounds = doc::objectBounds(*object);
            if (bounds.empty() || !overlaps(bounds, shown))
                continue;
            const QRectF place(mapping.at({bounds.min.x, bounds.max.y}),
                               mapping.at({bounds.max.x, bounds.min.y}));
            if (std::max(place.width(), place.height()) < kDot) {
                painter.setPen(linePen(colour, kDotSize));
                painter.drawPoint(place.center());
                painter.setPen(linePen(colour, kLineWidth));
            } else {
                drawObject(pen, *object);
            }
            // The numbers of the grid hide what is behind them.
            if (request.hasLabels && place.right() >= layout.plot.left() &&
                place.top() <= layout.plot.bottom())
                named.push_back({object->id, place});
        }
    }
    Drawn drawn;
    if (request.hasLabels)
        drawn.labelsLeftOut = drawLabels(painter, layout, named, goesOn);
    if (request.hasGrid)
        drawNumbers(painter, layout);
    painter.end();
    if (!goesOn())
        return {};
    drawn.image = std::move(image);
    drawn.mapping = mapping;
    return drawn;
}

QByteArray pngOf(const QImage& image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
        return {};
    return bytes;
}

// Asks at once, and then only about every 50 ms, however often it is called. Once it was false
// it stays so.
GoesOn sometimes(GoesOn ask) {
    return [ask = std::move(ask), since = QElapsedTimer(), goesOn = true]() mutable {
        if (goesOn && (!since.isValid() || since.elapsed() >= 50)) {
            goesOn = ask();
            since.start();
        }
        return goesOn;
    };
}

} // namespace

doc::Result<doc::SheetPicture> drawSheet(const doc::CommandContext& context,
                                         const doc::Sheet& sheet,
                                         const doc::PictureRequest& request) {
    QElapsedTimer timer;
    timer.start();
    bool isLate = false;
    const Drawn drawn = draw(
        sheet, request, sometimes([&] {
            isLate = timer.hasExpired(request.mostMs);
            return !isLate && context.goesOn(std::nullopt, QStringLiteral("Drawing the picture"));
        }));
    if (isLate)
        return doc::Error{
            QStringLiteral("limit"),
            QStringLiteral("Drawing took longer than %1 s.").arg(request.mostMs / 1000),
            QStringLiteral("Show a smaller part of the sheet, or hide layers."),
            {}};
    if (drawn.image.isNull())
        return doc::CommandContext::cancelled();
    doc::SheetPicture picture;
    picture.png = pngOf(drawn.image);
    if (picture.png.isEmpty())
        return doc::Error{QStringLiteral("internal_error"),
                          QStringLiteral("The picture cannot be made."),
                          {},
                          {}};
    picture.width = drawn.mapping.width;
    picture.height = drawn.mapping.height;
    picture.shown = drawn.mapping.shown();
    picture.labelsLeftOut = drawn.labelsLeftOut;
    return picture;
}

QByteArray previewOf(const doc::Project& project, const std::function<bool()>& goesOn, int mostMs) {
    if (project.sheets.empty())
        return {};
    QElapsedTimer timer;
    timer.start();
    const doc::Sheet& sheet = *project.sheets.front();
    doc::PictureRequest request;
    request.area.include(Vec2{0.0, 0.0});
    request.area.include(Vec2{sheet.size.width, sheet.size.height});
    request.longSide = kPreviewSide;
    const Drawn drawn =
        draw(sheet, request, sometimes([&] { return !timer.hasExpired(mostMs) && goesOn(); }));
    return drawn.image.isNull() ? QByteArray() : pngOf(drawn.image);
}

} // namespace hobel::render
