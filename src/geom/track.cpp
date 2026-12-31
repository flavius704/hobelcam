// SPDX-License-Identifier: EUPL-1.2
#include "geom/track.h"

#include "geom/compare.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

namespace hobel::geom {

namespace {

// The parameter a cubic has `way` mm from its start, where 0 < way < whole, its length.
double parameterAt(const Segment& cubic, double way, double whole) {
    double low = 0.0;
    double high = 1.0;
    double t = way / whole;
    // Newton's steps, and halves where one would leave the range that is left. Close to where the
    // speed is zero they only halve the error, which the count leaves room for.
    constexpr int kMostSteps = 100;
    // Lengths themselves are this good. The rest is left for the way to the segment.
    constexpr double kNear = 0.1 * tol::kLength;
    for (int step = 0; step < kMostSteps; ++step) {
        if (!(t > low && t < high))
            t = 0.5 * (low + high);
        if (!(t > low && t < high))
            break; // two neighbouring numbers are left
        const double error = cubic.split(t).first.length() - way;
        if (isNothing(std::abs(error), kNear))
            break;
        (error > 0.0 ? high : low) = t;
        t -= error / length(cubic.derivativeAt(t)); // out of the range if the speed is zero
    }
    return std::clamp(t, 0.0, 1.0);
}

} // namespace

Track::Track(const Contour& contour) : m_closed(contour.closed()) {
    m_pieces.reserve(contour.segments().size());
    for (const Segment& segment : contour.segments()) {
        // Where a cubic comes to a stop it can turn as sharply as at a corner, so it is cut
        // there, and what is left of the handles goes: rounding alone would give their direction.
        if (segment.kind() == Segment::Kind::Cubic) {
            Segment rest = segment;
            double before = 0.0;
            for (const double t : segment.speedTurns()) {
                const auto [first, second] = rest.split((t - before) / (1.0 - before));
                if (!isSame(first.control2(), first.end()) ||
                    !isSame(second.control1(), second.start()))
                    continue;
                add(Segment::cubic(first.start(), first.control1(), first.end(), first.end()));
                rest =
                    Segment::cubic(second.start(), second.start(), second.control2(), second.end());
                before = t;
            }
            add(rest);
        } else {
            add(segment);
        }
    }
}

void Track::add(const Segment& segment) {
    const double length = segment.length();
    if (!(length > 0.0))
        return;
    m_pieces.push_back({segment, m_length, length});
    m_length += length;
}

Track::Place Track::at(double way) const {
    assert(!m_pieces.empty());
    if (m_closed) {
        way = std::fmod(way, m_length);
        if (way < 0.0)
            way += m_length;
    }
    const auto piece = std::ranges::partition_point(m_pieces, [way](const Piece& p) {
        return isNothing(p.from + p.length - way, tol::kLength);
    });
    if (piece == m_pieces.end()) {
        const Segment& last = m_pieces.back().segment;
        const Segment& first = m_pieces.front().segment;
        return m_closed ? Place{first.start(), first.startDirection()}
                        : Place{last.end(), last.endDirection()};
    }
    const Segment& segment = piece->segment;
    const double within = way - piece->from;
    // Rounding leaves some 1e-14 mm behind a node. A cubic split there, with its handle on the
    // node, would go off in the direction of the rounding.
    if (!isSomething(within, tol::kLength))
        return {segment.start(), segment.startDirection()};
    if (segment.kind() == Segment::Kind::Cubic) {
        const double t = parameterAt(segment, within, piece->length);
        if (!(t > 0.0 && t < 1.0))
            return t < 1.0 ? Place{segment.start(), segment.startDirection()}
                           : Place{segment.end(), segment.endDirection()};
        const Segment ahead = segment.split(t).second;
        return {ahead.start(), ahead.startDirection()};
    }
    const double t = std::min(within / piece->length, 1.0);
    const Vec2 along = segment.derivativeAt(t);
    return {segment.pointAt(t), along / geom::length(along)};
}

} // namespace hobel::geom
