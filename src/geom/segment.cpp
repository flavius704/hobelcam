// SPDX-License-Identifier: EUPL-1.2
#include "geom/segment.h"

#include "geom/compare.h"
#include "geom/polynomial.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <numbers>

namespace hobel::geom {

namespace {

constexpr double kHalfPi = std::numbers::pi / 2.0;

Vec2 unit(Vec2 v) {
    const double size = length(v);
    return size > 0.0 ? v / size : Vec2{};
}

Vec2 firstNonZero(Vec2 a, Vec2 b, Vec2 c) {
    if (a != Vec2{})
        return a;
    return b != Vec2{} ? b : c;
}

// Sine of half the angle of an arc, which is also chord / (2 radius). Calculated from
// the angle it would lose most digits when the arc is almost a full circle.
double sineOfHalf(double bulge) {
    return 2.0 * bulge / (1.0 + bulge * bulge);
}

// Area between an arc and its chord, divided by the chord squared.
double arcAreaFactor(double bulge) {
    const double sweep = 4.0 * std::atan(bulge);
    // Below this angle, sweep - sin(sweep) loses too many digits, and the first
    // two terms of the series are exact to 1e-11.
    constexpr double kSeriesBelow = 1e-2;
    if (isExactlyLess(std::abs(sweep), kSeriesBelow))
        return sweep / 12.0 * (1.0 + sweep * sweep / 30.0);
    const double s = sineOfHalf(bulge);
    return (sweep - std::sin(sweep)) / (8.0 * s * s);
}

struct Cubic {
    Vec2 p0, p1, p2, p3;

    Vec2 at(double t) const {
        const double u = 1.0 - t;
        return p0 * (u * u * u) + p1 * (3.0 * u * u * t) + p2 * (3.0 * u * t * t) +
               p3 * (t * t * t);
    }
    Vec2 derivative(double t) const {
        const double u = 1.0 - t;
        return ((p1 - p0) * (u * u) + (p2 - p1) * (2.0 * u * t) + (p3 - p2) * (t * t)) * 3.0;
    }
};

// Five-point Gauss-Legendre rule for the length between two parameters.
double gaussLength(const Cubic& cubic, double from, double to) {
    static const double inner = std::sqrt(5.0 - 2.0 * std::sqrt(10.0 / 7.0)) / 3.0;
    static const double outer = std::sqrt(5.0 + 2.0 * std::sqrt(10.0 / 7.0)) / 3.0;
    static const double innerWeight = (322.0 + 13.0 * std::sqrt(70.0)) / 900.0;
    static const double outerWeight = (322.0 - 13.0 * std::sqrt(70.0)) / 900.0;
    const double mid = 0.5 * (from + to);
    const double half = 0.5 * (to - from);
    const auto speed = [&](double x) { return length(cubic.derivative(mid + half * x)); };
    return half * (128.0 / 225.0 * speed(0.0) + innerWeight * (speed(-inner) + speed(inner)) +
                   outerWeight * (speed(-outer) + speed(outer)));
}

double adaptiveLength(const Cubic& cubic, double from, double to, double whole, double allowed,
                      int depth) {
    const double mid = 0.5 * (from + to);
    const double left = gaussLength(cubic, from, mid);
    const double right = gaussLength(cubic, mid, to);
    // Not the other way round: numbers too large to reckon with must end it too.
    if (depth == 0 || !isSomething(std::abs(left + right - whole), allowed))
        return left + right;
    return adaptiveLength(cubic, from, mid, left, 0.5 * allowed, depth - 1) +
           adaptiveLength(cubic, mid, to, right, 0.5 * allowed, depth - 1);
}

// Where a cubic is slowest, and between two such places fastest: the sign changes of the dot
// product of its first two derivatives.
std::vector<double> speedTurns(const Cubic& cubic) {
    const Vec2 c = cubic.p1 - cubic.p0;
    const Vec2 b = (cubic.p2 - cubic.p1) - c;
    const Vec2 a = (cubic.p3 - cubic.p2) - (cubic.p2 - cubic.p1) - b;
    // A third of the derivative is c + 2 b t + a t^2.
    return signChanges(
        std::array<double, 4>{dot(c, b), dot(c, a) + 2.0 * dot(b, b), 3.0 * dot(b, a), dot(a, a)});
}

double cubicLength(const Cubic& cubic) {
    // Where the speed is lowest the curve can turn back so sharply that samples on
    // both sides miss it. The pieces therefore meet there.
    std::vector<double> stops{0.0};
    for (const double t : speedTurns(cubic))
        stops.push_back(t);
    stops.push_back(1.0);

    // Several pieces each, so that a symmetric one does not look finished by
    // coincidence. Next to a sharp turn the error left is larger than the last
    // improvement, hence the margin. The depth only matters there, where the pieces
    // are tiny by then.
    constexpr int kPieces = 4;
    constexpr int kDepth = 40;
    constexpr double kMargin = 64.0;
    // Rounding changes the result for a piece by up to a few units in the last place. Asking
    // for less would halve the pieces of a large curve down to the full depth.
    constexpr double kUnits = 16.0;
    const double fastest = 3.0 * std::max({length(cubic.p1 - cubic.p0), length(cubic.p2 - cubic.p1),
                                           length(cubic.p3 - cubic.p2)});
    const double rounding = kUnits * std::numeric_limits<double>::epsilon() * fastest;
    double sum = 0.0;
    for (std::size_t stop = 1; stop < stops.size(); ++stop) {
        double from = stops[stop - 1];
        for (int i = 1; i <= kPieces; ++i) {
            const double to = std::lerp(stops[stop - 1], stops[stop], double(i) / kPieces);
            const double allowed =
                std::max(tol::kLength / (kMargin * kPieces), rounding * (to - from));
            sum += adaptiveLength(cubic, from, to, gaussLength(cubic, from, to), allowed, kDepth);
            from = to;
        }
    }
    return sum;
}

// Real solutions of a t^2 + b t + c = 0. Unused places hold NaN, which fails
// every comparison. The form avoids subtracting nearly equal numbers and still
// works when a is zero or tiny.
std::array<double, 2> quadraticRoots(double a, double b, double c) {
    const double none = std::nan("");
    const double discriminant = b * b - 4.0 * a * c;
    if (discriminant < 0.0)
        return {none, none};
    const double q = -0.5 * (b + std::copysign(std::sqrt(discriminant), b));
    return {!isExactly(a, 0.0) ? q / a : none, !isExactly(q, 0.0) ? c / q : none};
}

// Number of cubics needed for an arc so that the error stays within tol::kCurve
// after everything grows by `scale`.
int cubicsForArc(double sweep, double radius, double scale) {
    const double angle = std::abs(sweep);
    // Enough for a radius of 1000 km. The limit and the way the comparison is
    // written keep absurd input from looping forever.
    constexpr int kMost = 4096;
    int count = partsOfAngle(angle, kHalfPi);
    for (; count < kMost; ++count) {
        // Largest radial error of the usual cubic for an arc.
        const double quarter = 0.25 * angle / count;
        const double s = std::sin(quarter);
        const double c = std::cos(quarter);
        const double cube = s * s * s;
        const double error = radius * scale * (2.0 / 27.0) * cube * cube / (c * c);
        if (!isSomething(error, tol::kCurve))
            break;
    }
    return count;
}

} // namespace

Segment Segment::line(Vec2 start, Vec2 end) {
    return {Kind::Line, start, end};
}

Segment Segment::arc(Vec2 start, Vec2 end, double bulge) {
    const double height = std::abs(bulge) * 0.5 * distance(start, end);
    // Without a tolerance: the .hbl format says at which rise an arc begins, and what is stored as
    // one must be read as one. False for NaN, which Contour then refuses.
    if (isExactlyLess(height, tol::kFlatArc))
        return line(start, end);
    Segment result(Kind::Arc, start, end);
    result.m_bulge = bulge;
    return result;
}

Segment Segment::cubic(Vec2 start, Vec2 control1, Vec2 control2, Vec2 end) {
    Segment result(Kind::Cubic, start, end);
    result.m_control1 = control1;
    result.m_control2 = control2;
    return result;
}

double Segment::bulge() const {
    assert(m_kind == Kind::Arc);
    return m_bulge;
}

bool Segment::isMoreThanHalf() const {
    // The bulge is the tangent of a quarter of the sweep, so near 1 it changes half as fast.
    return isMore(std::abs(bulge()), 1.0, 0.5 * tol::kSameWay);
}

double Segment::sweep() const {
    assert(m_kind == Kind::Arc);
    return 4.0 * std::atan(m_bulge);
}

double Segment::radius() const {
    assert(m_kind == Kind::Arc);
    return distance(m_start, m_end) * (1.0 + m_bulge * m_bulge) / (4.0 * std::abs(m_bulge));
}

Vec2 Segment::centre() const {
    assert(m_kind == Kind::Arc);
    const double offset = (1.0 - m_bulge * m_bulge) / (4.0 * m_bulge);
    return midpoint(m_start, m_end) + perpendicular(m_end - m_start) * offset;
}

Vec2 Segment::control1() const {
    assert(m_kind == Kind::Cubic);
    return m_control1;
}

Vec2 Segment::control2() const {
    assert(m_kind == Kind::Cubic);
    return m_control2;
}

Vec2 Segment::pointAt(double t) const {
    if (isExactly(t, 0.0))
        return m_start;
    if (isExactly(t, 1.0))
        return m_end;
    const Vec2 chord = m_end - m_start;
    switch (m_kind) {
    case Kind::Line:
        return m_start + chord * t;
    case Kind::Arc: {
        // Turns and shortens the chord instead of going through the centre,
        // which is far away for flat arcs and would cost digits.
        const double half = 0.5 * sweep();
        return m_start +
               rotated(chord, (t - 1.0) * half) * (std::sin(t * half) / sineOfHalf(m_bulge));
    }
    case Kind::Cubic:
        break;
    }
    return Cubic{m_start, m_control1, m_control2, m_end}.at(t);
}

Vec2 Segment::derivativeAt(double t) const {
    const Vec2 chord = m_end - m_start;
    switch (m_kind) {
    case Kind::Line:
        return chord;
    case Kind::Arc: {
        const double half = 0.5 * sweep();
        return rotated(chord, (2.0 * t - 1.0) * half) * (half / sineOfHalf(m_bulge));
    }
    case Kind::Cubic:
        break;
    }
    return Cubic{m_start, m_control1, m_control2, m_end}.derivative(t);
}

Vec2 Segment::startDirection() const {
    if (m_kind != Kind::Cubic)
        return unit(derivativeAt(0.0));
    return unit(firstNonZero(m_control1 - m_start, m_control2 - m_start, m_end - m_start));
}

Vec2 Segment::endDirection() const {
    if (m_kind != Kind::Cubic)
        return unit(derivativeAt(1.0));
    return unit(firstNonZero(m_end - m_control2, m_end - m_control1, m_end - m_start));
}

std::vector<double> Segment::speedTurns() const {
    assert(m_kind == Kind::Cubic);
    return geom::speedTurns({m_start, m_control1, m_control2, m_end});
}

double Segment::length() const {
    switch (m_kind) {
    case Kind::Line:
        return distance(m_start, m_end);
    case Kind::Arc: {
        const double b = std::abs(m_bulge);
        return distance(m_start, m_end) * (1.0 + b * b) * std::atan(b) / b;
    }
    case Kind::Cubic:
        break;
    }
    return cubicLength({m_start, m_control1, m_control2, m_end});
}

Bounds Segment::bounds() const {
    Bounds box;
    box.include(m_start);
    box.include(m_end);
    if (m_kind == Kind::Arc) {
        // The arc is furthest out where its direction is parallel to an axis.
        const double angle = sweep();
        const Vec2 chord = m_end - m_start;
        const double first = std::atan2(chord.y, chord.x) - 0.5 * angle;
        const double low = std::min(first, first + angle) / kHalfPi;
        const double high = std::max(first, first + angle) / kHalfPi;
        for (double quarter = std::ceil(low); quarter <= high; quarter += 1.0) {
            const double t = (quarter * kHalfPi - first) / angle;
            if (t > 0.0 && t < 1.0)
                box.include(pointAt(t));
        }
    } else if (m_kind == Kind::Cubic) {
        const Vec2 d0 = m_control1 - m_start;
        const Vec2 d1 = m_control2 - m_control1;
        const Vec2 d2 = m_end - m_control2;
        const Vec2 a = d0 - d1 * 2.0 + d2;
        const Vec2 b = (d1 - d0) * 2.0;
        const auto xRoots = quadraticRoots(a.x, b.x, d0.x);
        const auto yRoots = quadraticRoots(a.y, b.y, d0.y);
        for (double t : {xRoots[0], xRoots[1], yRoots[0], yRoots[1]}) {
            if (t > 0.0 && t < 1.0)
                box.include(pointAt(t));
        }
    }
    return box;
}

double Segment::areaFrom(Vec2 origin) const {
    const Vec2 p0 = m_start - origin;
    const Vec2 p3 = m_end - origin;
    switch (m_kind) {
    case Kind::Line:
        return 0.5 * cross(p0, p3);
    case Kind::Arc: {
        const Vec2 chord = p3 - p0;
        return 0.5 * cross(p0, p3) + dot(chord, chord) * arcAreaFactor(m_bulge);
    }
    case Kind::Cubic:
        break;
    }
    // Half the integral of x dy - y dx, multiplied out for a cubic.
    const Vec2 p1 = m_control1 - origin;
    const Vec2 p2 = m_control2 - origin;
    return (6.0 * cross(p0, p1) + 3.0 * cross(p0, p2) + cross(p0, p3) + 3.0 * cross(p1, p2) +
            3.0 * cross(p1, p3) + 6.0 * cross(p2, p3)) /
           20.0;
}

std::pair<Segment, Segment> Segment::split(double t) const {
    assert(t > 0.0 && t < 1.0);
    const Vec2 p = pointAt(t);
    switch (m_kind) {
    case Kind::Line:
        return {line(m_start, p), line(p, m_end)};
    case Kind::Arc: {
        const double quarter = std::atan(m_bulge);
        return {arc(m_start, p, std::tan(t * quarter)),
                arc(p, m_end, std::tan((1.0 - t) * quarter))};
    }
    case Kind::Cubic:
        break;
    }
    // A control point at its end has to stay exactly there, or rounding would give the piece a
    // direction of its own.
    const auto between = [t](Vec2 a, Vec2 b) { return a == b ? a : a * (1.0 - t) + b * t; };
    const Vec2 a = between(m_start, m_control1);
    const Vec2 b = between(m_control1, m_control2);
    const Vec2 c = between(m_control2, m_end);
    return {cubic(m_start, a, between(a, b), p), cubic(p, between(b, c), c, m_end)};
}

Segment Segment::reversed() const {
    Segment result = *this;
    std::swap(result.m_start, result.m_end);
    std::swap(result.m_control1, result.m_control2);
    result.m_bulge = -m_bulge;
    return result;
}

Segment Segment::withEnds(Vec2 start, Vec2 end) const {
    switch (m_kind) {
    case Kind::Arc:
        return arc(start, end, m_bulge);
    case Kind::Cubic: {
        // A control point at its end stays exactly there, as in split().
        const auto moved = [](Vec2 control, Vec2 from, Vec2 to) {
            return control == from ? to : control + (to - from);
        };
        return cubic(start, moved(m_control1, m_start, start), moved(m_control2, m_end, end), end);
    }
    case Kind::Line:
        break;
    }
    return line(start, end);
}

std::vector<Segment> Segment::transformed(const Transform& transform) const {
    std::vector<Segment> result;
    addTransformed(transform, result);
    return result;
}

void Segment::addTransformed(const Transform& transform, std::vector<Segment>& to) const {
    const Vec2 start = transform(m_start);
    const Vec2 end = transform(m_end);
    if (m_kind == Kind::Line) {
        to.push_back(line(start, end));
        return;
    }
    if (m_kind == Kind::Cubic) {
        to.push_back(cubic(start, transform(m_control1), transform(m_control2), end));
        return;
    }
    if (transform.keepsCircles()) {
        to.push_back(arc(start, end, transform.determinant() < 0.0 ? -m_bulge : m_bulge));
        return;
    }
    addArcAsCubics(transform, to);
}

std::vector<Segment> Segment::asCubics() const {
    if (m_kind == Kind::Cubic)
        return {*this};
    // With the handles at thirds the parameter stays proportional to the length.
    if (m_kind == Kind::Line)
        return {cubic(m_start, m_start + (m_end - m_start) / 3.0, m_end - (m_end - m_start) / 3.0,
                      m_end)};
    std::vector<Segment> result;
    addArcAsCubics({}, result);
    return result;
}

std::vector<Segment> Segment::arcInCubics(int count) const {
    // Handle length of the cubic for one piece, relative to the derivative of
    // the whole arc: (4/3) tan(angle/4) r, and the derivative has length sweep r.
    const double handle = 4.0 / 3.0 * std::tan(0.25 * sweep() / count) / sweep();
    std::vector<Segment> result;
    result.reserve(static_cast<std::size_t>(count));
    // Each joint is worked out once for both of its pieces: this is where the time goes.
    Vec2 p0 = m_start;
    Vec2 along = derivativeAt(0.0) * handle;
    for (int i = 1; i <= count; ++i) {
        const double t = static_cast<double>(i) / count;
        const Vec2 p3 = pointAt(t);
        const Vec2 next = derivativeAt(t) * handle;
        result.push_back(cubic(p0, p0 + along, p3 - next, p3));
        p0 = p3;
        along = next;
    }
    return result;
}

void Segment::addArcAsCubics(const Transform& transform, std::vector<Segment>& to) const {
    const auto add = [&](const std::vector<Segment>& pieces) {
        for (const Segment& piece : pieces)
            piece.addTransformed(transform, to);
    };
    const int count = cubicsForArc(sweep(), radius(), transform.largestScale());
    // Every ellipse is made of the two halves of the unit circle, so a sheet full of them asks
    // for the same few pieces again and again. 8 for a half are enough for a radius of 15 m.
    constexpr int kKept = 8;
    using Kept = std::array<std::vector<Segment>, kKept>;
    const auto keep = [](const Segment& half) {
        Kept kept;
        for (int i = 0; i < kKept; ++i)
            kept[static_cast<std::size_t>(i)] = half.arcInCubics(i + 1);
        return kept;
    };
    static const Segment upper = arc({1.0, 0.0}, {-1.0, 0.0}, 1.0);
    static const Segment lower = arc({-1.0, 0.0}, {1.0, 0.0}, 1.0);
    if (count <= kKept && (*this == upper || *this == lower)) {
        static const Kept uppers = keep(upper);
        static const Kept lowers = keep(lower);
        add((*this == upper ? uppers : lowers)[static_cast<std::size_t>(count - 1)]);
        return;
    }
    add(arcInCubics(count));
}

} // namespace hobel::geom
