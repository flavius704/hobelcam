// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/transform.h"
#include "geom/vec2.h"

#include <utility>
#include <vector>

namespace hobel::geom {

// One piece of a contour: a line, a circular arc or a cubic Bezier.
//
// An arc is stored as its end points and its bulge, the tangent of a quarter of
// the angle it covers, positive for counter-clockwise. So neighbours share
// their end points exactly, a half circle has its centre exactly, and moving, turning or
// scaling it evenly never wears an arc down. Angle and radius are calculated.
//
// The parameter t runs from 0 to 1. On lines and arcs it is proportional to the
// length, on cubics it is not.
class Segment {
public:
    enum class Kind { Line, Arc, Cubic };

    static Segment line(Vec2 start, Vec2 end);
    // Gives a line if the arc is flat (tol::kFlatArc) or the end points are equal. A
    // full circle needs two arcs.
    static Segment arc(Vec2 start, Vec2 end, double bulge);
    static Segment cubic(Vec2 start, Vec2 control1, Vec2 control2, Vec2 end);

    Kind kind() const { return m_kind; }
    Vec2 start() const { return m_start; }
    Vec2 end() const { return m_end; }

    // Arcs only.
    double bulge() const;
    // More than half a circle, by more than rounding: tan(pi / 4) is 1 only but for the last digit.
    bool isMoreThanHalf() const;
    double sweep() const; // Radians, positive for counter-clockwise.
    double radius() const;
    Vec2 centre() const;

    // Cubics only.
    Vec2 control1() const;
    Vec2 control2() const;
    // Where the speed, the length of derivativeAt(), is lowest or highest, in rising order and
    // without the ends. A cusp is such a place.
    std::vector<double> speedTurns() const;

    // Exactly start() at 0 and end() at 1.
    Vec2 pointAt(double t) const;
    // Rate of change with t. Can be zero on a cubic.
    Vec2 derivativeAt(double t) const;
    // Unit vectors along the direction of travel. They also work when control
    // points lie on the end points. Zero only if the whole segment is one point.
    Vec2 startDirection() const;
    Vec2 endDirection() const;

    double length() const;
    Bounds bounds() const;
    // Signed area between the segment and `origin`. Summed over a closed contour
    // this is the enclosed area, positive for counter-clockwise.
    double areaFrom(Vec2 origin) const;

    // The two parts share the point exactly. t must lie between 0 and 1, exclusive.
    std::pair<Segment, Segment> split(double t) const;
    Segment reversed() const;
    // With its ends at other points, a little way off: for closing the gaps that rounding
    // leaves. An arc keeps its bulge, and each handle of a cubic moves with its end.
    Segment withEnds(Vec2 start, Vec2 end) const;
    // One segment, except for arcs under a transform that does not keep circles.
    // Those become cubics that stay within tol::kCurve. The transform must not
    // flatten the plane.
    std::vector<Segment> transformed(const Transform& transform) const;
    // The same shape as cubics: one, or for an arc as many as tol::kCurve asks for.
    std::vector<Segment> asCubics() const;
    // Puts the same segments at the end of a list, which saves a list for each segment.
    void addTransformed(const Transform& transform, std::vector<Segment>& to) const;

    friend bool operator==(const Segment&, const Segment&) = default;

private:
    Segment(Kind kind, Vec2 start, Vec2 end) : m_kind(kind), m_start(start), m_end(end) {}

    std::vector<Segment> arcInCubics(int count) const;
    void addArcAsCubics(const Transform& transform, std::vector<Segment>& to) const;

    Kind m_kind;
    Vec2 m_start;
    Vec2 m_end;
    double m_bulge = 0.0;
    Vec2 m_control1;
    Vec2 m_control2;
};

} // namespace hobel::geom
