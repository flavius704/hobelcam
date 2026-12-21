// SPDX-License-Identifier: EUPL-1.2
#include "geom/contour.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace hobel::geom {

namespace {

bool finite(Vec2 p) {
    return std::isfinite(p.x) && std::isfinite(p.y);
}

bool finite(const Segment& s) {
    return finite(s.start()) && finite(s.end()) &&
           (s.kind() != Segment::Kind::Arc || std::isfinite(s.bulge())) &&
           (s.kind() != Segment::Kind::Cubic || (finite(s.control1()) && finite(s.control2())));
}

} // namespace

std::optional<Contour> Contour::fromSegments(std::vector<Segment> segments, bool closed) {
    if (segments.empty())
        return std::nullopt;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (!finite(segments[i]) || (i > 0 && segments[i - 1].end() != segments[i].start()))
            return std::nullopt;
    }
    if (closed && segments.back().end() != segments.front().start())
        return std::nullopt;
    return Contour(std::move(segments), closed);
}

double Contour::length() const {
    double sum = 0.0;
    for (const Segment& segment : m_segments)
        sum += segment.length();
    return sum;
}

Bounds Contour::bounds() const {
    Bounds box;
    for (const Segment& segment : m_segments)
        box.include(segment.bounds());
    return box;
}

double Contour::signedArea() const {
    if (!m_closed)
        return 0.0;
    // Measured from a point on the contour. From the sheet origin, a small
    // contour far away would lose digits.
    double sum = 0.0;
    for (const Segment& segment : m_segments)
        sum += segment.areaFrom(start());
    return sum;
}

Contour Contour::reversed() const {
    std::vector<Segment> result;
    result.reserve(m_segments.size());
    for (auto it = m_segments.rbegin(); it != m_segments.rend(); ++it)
        result.push_back(it->reversed());
    return {std::move(result), m_closed};
}

Contour Contour::transformed(const Transform& transform) const {
    // Neighbours keep sharing their points exactly, because equal input to the
    // transform gives equal output.
    std::vector<Segment> result;
    result.reserve(m_segments.size());
    for (const Segment& segment : m_segments) {
        for (const Segment& part : segment.transformed(transform))
            result.push_back(part);
    }
    return {std::move(result), m_closed};
}

ContourBuilder& ContourBuilder::lineTo(Vec2 end) {
    m_segments.push_back(Segment::line(m_current, end));
    m_current = end;
    return *this;
}

ContourBuilder& ContourBuilder::arcTo(Vec2 end, double bulge) {
    m_segments.push_back(Segment::arc(m_current, end, bulge));
    m_current = end;
    return *this;
}

ContourBuilder& ContourBuilder::cubicTo(Vec2 control1, Vec2 control2, Vec2 end) {
    m_segments.push_back(Segment::cubic(m_current, control1, control2, end));
    m_current = end;
    return *this;
}

std::optional<Contour> ContourBuilder::open() const {
    return Contour::fromSegments(m_segments, false);
}

std::optional<Contour> ContourBuilder::close() const {
    std::vector<Segment> segments = m_segments;
    if (!segments.empty() && m_current != m_start)
        segments.push_back(Segment::line(m_current, m_start));
    return Contour::fromSegments(std::move(segments), true);
}

} // namespace hobel::geom
