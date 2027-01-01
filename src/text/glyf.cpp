// SPDX-License-Identifier: EUPL-1.2
// By the chapters "glyf", "loca", "hmtx" and "head" of the OpenType specification.
#include "text/glyf.h"

#include "text/font_table.h"

#include <QRawFont>

#include <cmath>
#include <utility>

namespace hobel::text {

namespace {

// A glyph can be joined from others, and these from others again. Real fonts go two or three deep.
constexpr int kDeepest = 16;

// Of one letter with all its parts. The format itself cannot number more.
constexpr std::size_t kMostPoints = 65535;
constexpr int kMostParts = 4096;

// Of the points of a simple glyph.
constexpr unsigned kOnCurve = 0x01;
constexpr unsigned kShortX = 0x02;
constexpr unsigned kShortY = 0x04;
constexpr unsigned kRepeated = 0x08;
constexpr unsigned kSameX = 0x10; // or the sign, if it is short
constexpr unsigned kSameY = 0x20;

// Of the parts of a joined one.
constexpr qsizetype kWords = 0x0001;
constexpr qsizetype kIsPlace = 0x0002; // otherwise two points that come together
constexpr qsizetype kScale = 0x0008;
constexpr qsizetype kGoesOn = 0x0020;
constexpr qsizetype kTwoScales = 0x0040;
constexpr qsizetype kMatrix = 0x0080;
constexpr qsizetype kItsBearing = 0x0200;
constexpr qsizetype kScaledPlace = 0x0800;
constexpr qsizetype kUnscaledPlace = 0x1000;

double signedIn(QByteArrayView table, qsizetype at) {
    return static_cast<qint16>(numberIn(table, at));
}

unsigned byteIn(QByteArrayView table, qsizetype at) {
    return static_cast<unsigned char>(table[at]);
}

// 2 bits before the point and 14 behind it.
double fractionIn(QByteArrayView table, qsizetype at) {
    return signedIn(table, at) / 16384.0;
}

} // namespace

struct GlyfOutlines::Work {
    int parts = 0;
};

GlyfTables GlyfTables::of(const QRawFont& font) {
    // The smallest first: what follows can be many MB, and most fonts of other kinds have none.
    if (!font.fontTable("fvar").isEmpty())
        return {};
    GlyfTables tables;
    tables.loca = font.fontTable("loca");
    if (tables.loca.isEmpty())
        return {};
    tables.head = font.fontTable("head");
    tables.hhea = font.fontTable("hhea");
    tables.hmtx = font.fontTable("hmtx");
    tables.glyf = font.fontTable("glyf");
    return tables;
}

GlyfOutlines::GlyfOutlines(GlyfTables tables)
    : m_tables(std::move(tables)), m_advances(numberIn(m_tables.hhea, 34)),
      m_isLong(numberIn(m_tables.head, 50) != 0) {}

std::optional<QByteArrayView> GlyfOutlines::data(quint32 glyph) const {
    const auto placeOf = [&](qsizetype which) {
        return m_isLong ? 65536 * numberIn(m_tables.loca, 4 * which) +
                              numberIn(m_tables.loca, 4 * which + 2)
                        : 2 * numberIn(m_tables.loca, 2 * which);
    };
    const qsizetype size = m_isLong ? 4 : 2;
    if (size * (qsizetype(glyph) + 2) > m_tables.loca.size())
        return std::nullopt;
    const qsizetype from = placeOf(glyph);
    const qsizetype to = placeOf(qsizetype(glyph) + 1);
    if (from > to || to > m_tables.glyf.size())
        return std::nullopt;
    return QByteArrayView(m_tables.glyf).sliced(from, to - from);
}

double GlyfOutlines::leftBearing(quint32 glyph) const {
    const qsizetype which = glyph;
    return which < m_advances ? signedIn(m_tables.hmtx, 4 * which + 2)
                              : signedIn(m_tables.hmtx, 4 * m_advances + 2 * (which - m_advances));
}

std::optional<QPainterPath> GlyfOutlines::path(quint32 glyph) const {
    Work work;
    Glyph whole;
    if (m_tables.head.size() < 54 || !read(glyph, 0, work, whole))
        return std::nullopt;
    QPainterPath path;
    const auto& points = whole.points;
    for (std::size_t first = 0; first < points.size();) {
        std::size_t end = first;
        while (!points[end].isLast)
            ++end;
        ++end;
        const std::size_t count = end - first;
        const auto at = [&](std::size_t i) { return points[first + i % count]; };
        const auto placeOf = [&](const Point& point) {
            return QPointF(point.x + whole.shift, -point.y);
        };
        // Between two points beside the curve there is one on it, halfway.
        const auto between = [&](const Point& a, const Point& b) {
            return placeOf({(a.x + b.x) / 2.0, (a.y + b.y) / 2.0});
        };
        // It begins with its first point if that is on the curve, else with the last, else
        // between them.
        const std::size_t begin = at(0).isOnCurve ? 0 : count - 1;
        const bool isBetween = !at(begin).isOnCurve;
        path.moveTo(isBetween ? between(at(count - 1), at(0)) : placeOf(at(begin)));
        // The steps that are left, up to the one that leads back to the beginning.
        const std::size_t next = isBetween ? count : begin + 1;
        const std::size_t steps = isBetween ? count : count - 1;
        for (std::size_t i = 0; i < steps; ++i) {
            const Point point = at(next + i);
            if (point.isOnCurve) {
                path.lineTo(placeOf(point));
                continue;
            }
            const Point after = at(next + i + 1);
            path.quadTo(placeOf(point), after.isOnCurve ? placeOf(after) : between(point, after));
            if (after.isOnCurve)
                ++i;
        }
        path.closeSubpath();
        first = end;
    }
    return path;
}

bool GlyfOutlines::read(quint32 glyph, int depth, Work& work, Glyph& into) const {
    if (depth > kDeepest || ++work.parts > kMostParts)
        return false;
    const auto bytes = data(glyph);
    if (!bytes)
        return false;
    if (bytes->isEmpty())
        return true; // a blank
    if (bytes->size() < 10)
        return false;
    into.shift = leftBearing(glyph) - signedIn(*bytes, 2);
    const double contours = signedIn(*bytes, 0);
    return contours < 0.0 ? readJoined(*bytes, depth, work, into)
                          : readSimple(*bytes, numberIn(*bytes, 0), into.points);
}

bool GlyfOutlines::readSimple(QByteArrayView data, qsizetype contours,
                              std::vector<Point>& into) const {
    if (contours == 0)
        return true;
    qsizetype at = 10 + 2 * contours;
    if (at + 2 > data.size())
        return false;
    const qsizetype count = numberIn(data, at - 2) + 1;
    if (into.size() + std::size_t(count) > kMostPoints)
        return false;
    at += 2 + numberIn(data, at); // over the program
    std::vector<unsigned> flags;
    flags.reserve(std::size_t(count));
    while (std::ssize(flags) < count) {
        if (at >= data.size())
            return false;
        const unsigned flag = byteIn(data, at++);
        flags.push_back(flag);
        if (!(flag & kRepeated))
            continue;
        if (at >= data.size())
            return false;
        const unsigned more = byteIn(data, at++);
        if (std::ssize(flags) + qsizetype(more) > count)
            return false;
        flags.insert(flags.end(), more, flag);
    }
    // Each is told from the one before.
    const auto readAll = [&](unsigned isShort, unsigned isSame, double Point::* which,
                             std::size_t start) {
        double value = 0.0;
        for (std::size_t i = 0; i < flags.size(); ++i) {
            const unsigned flag = flags[i];
            if (flag & isShort) {
                if (at >= data.size())
                    return false;
                const double step = byteIn(data, at++);
                value += flag & isSame ? step : -step;
            } else if (!(flag & isSame)) {
                if (at + 2 > data.size())
                    return false;
                value += signedIn(data, at);
                at += 2;
            }
            into[start + i].*which = value;
        }
        return true;
    };
    const std::size_t start = into.size();
    into.resize(start + flags.size());
    for (std::size_t i = 0; i < flags.size(); ++i)
        into[start + i].isOnCurve = flags[i] & kOnCurve;
    qsizetype before = -1;
    for (qsizetype i = 0; i < contours; ++i) {
        const qsizetype last = numberIn(data, 10 + 2 * i);
        if (last <= before || last >= count)
            return false;
        into[start + std::size_t(last)].isLast = true;
        before = last;
    }
    return readAll(kShortX, kSameX, &Point::x, start) && readAll(kShortY, kSameY, &Point::y, start);
}

bool GlyfOutlines::readJoined(QByteArrayView data, int depth, Work& work, Glyph& into) const {
    qsizetype at = 10;
    qsizetype flags = kGoesOn;
    while (flags & kGoesOn) {
        const qsizetype size = [&] {
            const qsizetype f = numberIn(data, at);
            return 4 + (f & kWords ? 4 : 2) +
                   (f & kScale       ? 2
                    : f & kTwoScales ? 4
                    : f & kMatrix    ? 8
                                     : 0);
        }();
        if (at + size > data.size())
            return false;
        flags = numberIn(data, at);
        Glyph part;
        if (!read(quint32(numberIn(data, at + 2)), depth + 1, work, part))
            return false;
        qsizetype behind = at + (flags & kWords ? 8 : 6);

        // (x, y) goes to (xx x + yx y, xy x + yy y).
        double xx = 1.0;
        double xy = 0.0;
        double yx = 0.0;
        double yy = 1.0;
        if (flags & kScale) {
            xx = yy = fractionIn(data, behind);
        } else if (flags & kTwoScales) {
            xx = fractionIn(data, behind);
            yy = fractionIn(data, behind + 2);
        } else if (flags & kMatrix) {
            xx = fractionIn(data, behind);
            xy = fractionIn(data, behind + 2);
            yx = fractionIn(data, behind + 4);
            yy = fractionIn(data, behind + 6);
        }
        for (Point& point : part.points)
            point = {xx * point.x + yx * point.y, xy * point.x + yy * point.y, point.isOnCurve,
                     point.isLast};

        double x = 0.0;
        double y = 0.0;
        if (flags & kIsPlace) {
            x = flags & kWords ? signedIn(data, at + 4) : qint8(data[at + 4]);
            y = flags & kWords ? signedIn(data, at + 6) : qint8(data[at + 5]);
            if ((flags & kScaledPlace) && !(flags & kUnscaledPlace)) {
                x *= std::hypot(xx, xy);
                y *= std::hypot(yx, yy);
            }
        } else {
            const auto there = std::size_t(flags & kWords ? numberIn(data, at + 4)
                                                          : qsizetype(byteIn(data, at + 4)));
            const auto here = std::size_t(flags & kWords ? numberIn(data, at + 6)
                                                         : qsizetype(byteIn(data, at + 5)));
            if (there >= into.points.size() || here >= part.points.size())
                return false;
            x = into.points[there].x - part.points[here].x;
            y = into.points[there].y - part.points[here].y;
        }
        if (into.points.size() + part.points.size() > kMostPoints)
            return false;
        for (Point& point : part.points) {
            point.x += x;
            point.y += y;
        }
        into.points.insert(into.points.end(), part.points.begin(), part.points.end());
        if (flags & kItsBearing)
            into.shift = part.shift;
        at += size;
    }
    return true;
}

} // namespace hobel::text
