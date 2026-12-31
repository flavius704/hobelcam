// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_path.h"

#include "geom/compare.h"
#include "geom/contour.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "io/svg_values.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace hobel::io {

using geom::Segment;
using geom::Transform;
using geom::Vec2;

namespace {

double degrees(double radians) {
    return radians * 180 / std::numbers::pi;
}

class Pen {
public:
    Pen(const Transform& toSheet, std::size_t most) : m_toSheet(toSheet), m_most(most) {}

    Vec2 at() const { return m_at; }
    bool full() const { return m_count > m_most; }

    void moveTo(Vec2 p) {
        finish(false);
        m_start = m_at = p;
    }
    void lineTo(Vec2 p) {
        push(Segment::line(m_toSheet(m_at), m_toSheet(p)));
        m_at = p;
    }
    void cubicTo(Vec2 c1, Vec2 c2, Vec2 p) {
        push(Segment::cubic(m_toSheet(m_at), m_toSheet(c1), m_toSheet(c2), m_toSheet(p)));
        m_at = p;
    }
    void arcTo(double rx, double ry, double tilt, bool large, bool positive, Vec2 p);
    void close() {
        const Vec2 from = m_toSheet(m_at);
        const Vec2 to = m_toSheet(m_start);
        // What rounding leaves between two points that are the same is no line.
        if (!geom::isSame(from, to) || m_segments.empty())
            push(Segment::line(from, to));
        finish(true);
        m_at = m_start;
    }
    std::vector<SvgSubpath> take() {
        finish(false);
        return std::move(m_subpaths);
    }

private:
    void push(const Segment& segment) {
        m_segments.push_back(segment);
        ++m_count;
    }
    void finish(bool closed) {
        if (!m_segments.empty())
            m_subpaths.push_back({std::move(m_segments), closed});
        m_segments.clear();
    }

    Transform m_toSheet;
    std::size_t m_most;
    std::size_t m_count = 0;
    Vec2 m_start;
    Vec2 m_at;
    std::vector<Segment> m_segments;
    std::vector<SvgSubpath> m_subpaths;
};

// The way from the ends of an arc to its centre is that of the implementation notes of
// SVG 1.1, F.6.
void Pen::arcTo(double rx, double ry, double tilt, bool large, bool positive, Vec2 p) {
    const Vec2 from = m_at;
    if (from == p)
        return;
    rx = std::abs(rx);
    ry = std::abs(ry);
    if (geom::isExactly(rx, 0.0) || geom::isExactly(ry, 0.0)) {
        lineTo(p);
        return;
    }
    const Transform turned = Transform::rotationDegrees(tilt);
    const Transform back = Transform::rotationDegrees(-tilt);
    // Half the way between the ends, where the ellipse is a circle of radius 1.
    Vec2 half = back.applyToVector((from - p) * 0.5);
    half = {half.x / rx, half.y / ry};
    const double size = geom::length(half);
    if (!std::isfinite(size) || geom::isExactly(size, 0.0)) {
        lineTo(p);
        return;
    }
    // Too small to reach: as much larger as needed, with the centre half way.
    double aside = 0;
    if (size >= 1) {
        rx *= size;
        ry *= size;
        half = half * (1 / size);
    } else {
        aside = std::sqrt((1 - size) * (1 + size)) / size;
        if (large == positive)
            aside = -aside;
    }
    const Vec2 centre{half.y * aside, -half.x * aside};
    const Vec2 first = half - centre;
    const Vec2 last = half * -1 - centre;
    const double start = std::atan2(first.y, first.x);
    double sweep = std::atan2(last.y, last.x) - start;
    if (positive && sweep < 0)
        sweep += 2 * std::numbers::pi;
    else if (!positive && sweep > 0)
        sweep -= 2 * std::numbers::pi;
    // A full turn but for the last digit can come out as none, and the other way round.
    if (large && std::abs(sweep) < std::numbers::pi / 2)
        sweep = positive ? 2 * std::numbers::pi : -2 * std::numbers::pi;
    else if (!large && std::abs(sweep) > 3 * std::numbers::pi / 2)
        sweep = 0;

    // From a circle of about the size it has on the sheet, so that the tolerances fit.
    const Vec2 middle = (from + p) * 0.5 + turned.applyToVector({centre.x * rx, centre.y * ry});
    Transform map = compose(m_toSheet, compose(Transform::translation(middle),
                                               compose(turned, Transform::scaling(rx, ry))));
    const double radius = map.largestScale();
    map = compose(map, Transform::scaling(1 / radius, 1 / radius));
    std::vector<Segment> pieces;
    const int parts = large ? 2 : 1;
    for (int part = 0; part < parts; ++part) {
        const std::optional<geom::Contour> arc = geom::arcPath(
            {}, radius, degrees(start + sweep * part / parts), degrees(sweep / parts));
        if (!arc) {
            lineTo(p);
            return;
        }
        for (const Segment& segment : arc->segments())
            for (const Segment& mapped : segment.transformed(map))
                pieces.push_back(mapped);
    }
    pieces.front() = pieces.front().withEnds(m_toSheet(from), pieces.front().end());
    pieces.back() = pieces.back().withEnds(pieces.back().start(), m_toSheet(p));
    for (const Segment& piece : pieces)
        push(piece);
    m_at = p;
}

} // namespace

SvgOutline svgPath(QStringView data, const Transform& toSheet, std::size_t most) {
    SvgOutline result;
    SvgScanner scanner(data);
    Pen pen(toSheet, most);
    QChar command;
    QChar before; // the command before it, in upper case
    Vec2 handle;  // of the last curve, for S and T
    bool stop = false;
    scanner.skipSpace();
    while (!stop && !scanner.atEnd() && !pen.full()) {
        const QChar next = scanner.peek();
        if (next.isLetter()) {
            command = next;
            scanner.skip();
        } else if (command.isNull() || command.toUpper() == u'Z') {
            stop = true;
            break;
        } else if (command == u'M') {
            command = u'L'; // more points after a move are lines
        } else if (command == u'm') {
            command = u'l';
        }
        const QChar kind = command.toUpper();
        if (before.isNull() && kind != u'M') {
            stop = true;
            break;
        }
        const Vec2 at = pen.at();
        const Vec2 origin = command.isLower() ? at : Vec2{};

        // Reading past a mistake is harmless: nothing is drawn then.
        const auto number = [&] {
            const std::optional<double> value = stop ? std::nullopt : scanner.number();
            stop = !value;
            scanner.skipSpaceAndComma();
            return value.value_or(0);
        };
        const auto flag = [&] {
            const std::optional<bool> value = stop ? std::nullopt : scanner.flag();
            stop = !value;
            scanner.skipSpaceAndComma();
            return value.value_or(false);
        };
        const auto point = [&] {
            const double x = number();
            const double y = number();
            return origin + Vec2{x, y};
        };
        scanner.skipSpace();
        switch (kind.unicode()) {
        case u'M': {
            const Vec2 p = point();
            if (!stop)
                pen.moveTo(p);
            break;
        }
        case u'L': {
            const Vec2 p = point();
            if (!stop)
                pen.lineTo(p);
            break;
        }
        case u'H': {
            const double x = number();
            if (!stop)
                pen.lineTo({origin.x + x, at.y});
            break;
        }
        case u'V': {
            const double y = number();
            if (!stop)
                pen.lineTo({at.x, origin.y + y});
            break;
        }
        case u'C':
        case u'S': {
            const bool smooth = kind == u'S';
            const Vec2 first = !smooth                            ? point()
                               : before == u'C' || before == u'S' ? at + (at - handle)
                                                                  : at;
            const Vec2 second = point();
            const Vec2 p = point();
            if (!stop)
                pen.cubicTo(first, second, p);
            handle = second;
            break;
        }
        case u'Q':
        case u'T': {
            const bool smooth = kind == u'T';
            handle = !smooth ? point() : before == u'Q' || before == u'T' ? at + (at - handle) : at;
            const Vec2 p = point();
            if (!stop)
                pen.cubicTo(at + (handle - at) * (2.0 / 3), p + (handle - p) * (2.0 / 3), p);
            break;
        }
        case u'A': {
            const double rx = number();
            const double ry = number();
            const double tilt = number();
            const bool large = flag();
            const bool positive = flag();
            const Vec2 p = point();
            if (!stop)
                pen.arcTo(rx, ry, tilt, large, positive, p);
            break;
        }
        case u'Z':
            if (before != u'Z')
                pen.close();
            break;
        default:
            stop = true;
        }
        before = kind;
    }
    result.wrong = stop;
    result.subpaths = pen.take();
    return result;
}

SvgOutline svgPoints(QStringView points, bool closed, const Transform& toSheet, std::size_t most) {
    SvgOutline result;
    SvgScanner scanner(points);
    Pen pen(toSheet, most);
    bool first = true;
    scanner.skipSpace();
    while (!scanner.atEnd() && !pen.full()) {
        const std::optional<double> x = scanner.number();
        scanner.skipSpaceAndComma();
        const std::optional<double> y = x ? scanner.number() : std::nullopt;
        scanner.skipSpaceAndComma();
        if (!y) {
            result.wrong = true;
            break;
        }
        if (first)
            pen.moveTo({*x, *y});
        else
            pen.lineTo({*x, *y});
        first = false;
    }
    if (closed && !first)
        pen.close();
    result.subpaths = pen.take();
    return result;
}

SvgOutline svgRectangle(Vec2 corner, double width, double height, double rx, double ry,
                        const Transform& toSheet) {
    Pen pen(toSheet, 8);
    const Vec2 far = corner + Vec2{width, height};
    const bool round = rx > 0 && ry > 0;
    if (!round)
        rx = ry = 0;
    // Straight sides that the corners leave nothing of are not drawn.
    const bool across = 2 * rx < width;
    const bool up = 2 * ry < height;
    pen.moveTo({corner.x + rx, corner.y});
    if (across)
        pen.lineTo({far.x - rx, corner.y});
    if (round)
        pen.arcTo(rx, ry, 0, false, true, {far.x, corner.y + ry});
    if (up)
        pen.lineTo({far.x, far.y - ry});
    if (round)
        pen.arcTo(rx, ry, 0, false, true, {far.x - rx, far.y});
    if (across)
        pen.lineTo({corner.x + rx, far.y});
    if (round)
        pen.arcTo(rx, ry, 0, false, true, {corner.x, far.y - ry});
    if (up)
        pen.lineTo({corner.x, corner.y + ry});
    if (round)
        pen.arcTo(rx, ry, 0, false, true, {corner.x + rx, corner.y});
    pen.close();
    return {pen.take(), false};
}

} // namespace hobel::io
