// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/segment.h"

#include <optional>
#include <vector>

namespace hobel::geom {

// A connected run of segments, open or closed. Each segment starts at exactly
// the point where the one before it ends, and a closed contour ends exactly
// where it starts. Contours cannot be changed after they are made.
class Contour {
public:
    // Nothing if there are no segments, if the ends do not match exactly, or if
    // a coordinate or bulge is not finite.
    static std::optional<Contour> fromSegments(std::vector<Segment> segments, bool closed);

    const std::vector<Segment>& segments() const { return m_segments; }
    bool closed() const { return m_closed; }
    Vec2 start() const { return m_segments.front().start(); }
    Vec2 end() const { return m_segments.back().end(); }

    double length() const;
    Bounds bounds() const;
    // Positive for counter-clockwise. Zero for an open contour. Parts that
    // overlap themselves count more than once.
    double signedArea() const;

    Contour reversed() const;
    Contour transformed(const Transform& transform) const;

    friend bool operator==(const Contour&, const Contour&) = default;

private:
    Contour(std::vector<Segment> segments, bool closed)
        : m_segments(std::move(segments)), m_closed(closed) {}

    std::vector<Segment> m_segments;
    bool m_closed;
};

// Collects segments into a contour, starting at a point.
class ContourBuilder {
public:
    explicit ContourBuilder(Vec2 start) : m_start(start), m_current(start) {}

    ContourBuilder& lineTo(Vec2 end);
    ContourBuilder& arcTo(Vec2 end, double bulge);
    ContourBuilder& cubicTo(Vec2 control1, Vec2 control2, Vec2 end);

    // Both return nothing in the cases listed at Contour::fromSegments. close()
    // adds a line back to the start if the last point is not already there.
    std::optional<Contour> open() const;
    std::optional<Contour> close() const;

private:
    Vec2 m_start;
    Vec2 m_current;
    std::vector<Segment> m_segments;
};

} // namespace hobel::geom
