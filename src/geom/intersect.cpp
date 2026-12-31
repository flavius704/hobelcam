// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"

#include "geom/compare.h"
#include "geom/overlap.h"
#include "geom/polynomial.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

namespace hobel::geom {

namespace {

// Pieces that bend less than this are treated as straight when two segments are
// nearly parallel. A share of kSamePoint, so that it does not decide the outcome.
constexpr double kStraight = tol::kSamePoint / 8.0;

double nearestOnLine(Vec2 start, Vec2 end, Vec2 p) {
    const Vec2 along = end - start;
    const double size = dot(along, along);
    return size > 0.0 ? std::clamp(dot(p - start, along) / size, 0.0, 1.0) : 0.0;
}

double nearestOnArc(const Segment& arc, Vec2 p) {
    // From there all of it is equally near.
    if (isSame(p, arc.centre()))
        return 0.0;
    // Measured from the middle of the arc and with the curvature instead of the
    // radius, so that nothing grows without limit when the arc is nearly flat.
    const Vec2 chord = arc.end() - arc.start();
    const Vec2 along = chord / length(chord);
    const Vec2 towardsCentre = arc.bulge() > 0.0 ? perpendicular(along) : -perpendicular(along);
    const double curvature = 1.0 / arc.radius();
    const Vec2 fromMiddle = p - arc.pointAt(0.5);
    const double angle = std::atan2(curvature * dot(fromMiddle, along),
                                    1.0 - curvature * dot(fromMiddle, towardsCentre));
    const double t = 0.5 + angle / std::abs(arc.sweep());
    if (t >= 0.0 && t <= 1.0)
        return t;
    return isAtMost(distance(p, arc.start()), distance(p, arc.end())) ? 0.0 : 1.0;
}

// Part of a segment inside the four corners `hull`. The first and last are its ends,
// and its direction always lies between those of the three sides.
struct Piece {
    std::array<Vec2, 4> hull;
    double bulge = 0.0; // arcs only
    double from = 0.0;
    double to = 1.0;

    Vec2 chord() const { return hull[3] - hull[0]; }
    double middle() const { return 0.5 * (from + to); }
    double bend() const {
        double most = 0.0;
        for (int i : {1, 2}) {
            const Vec2 corner = hull[static_cast<std::size_t>(i)];
            const Vec2 foot = hull[0] + chord() * nearestOnLine(hull[0], hull[3], corner);
            most = std::max(most, distance(corner, foot));
        }
        return most;
    }
    // Whether every side of the hull goes the way of the chord.
    bool forward() const {
        for (std::size_t i = 0; i < 3; ++i) {
            const Vec2 side = hull[i + 1] - hull[i];
            if (side != Vec2{} && !(dot(side, chord()) > 0.0))
                return false;
        }
        return true;
    }
    // How far the piece is from a line that is passed through once at even speed. A
    // cubic can run back and forth on a straight line, and then its bend says nothing.
    // Where it does not run evenly, a share of the chord is a poor guess of the
    // parameter. Arcs always run evenly.
    double excess(Segment::Kind kind) const {
        if (!forward()) {
            double most = 0.0;
            for (std::size_t i = 1; i < hull.size(); ++i)
                most = std::max(most, distance(hull[0], hull[i]));
            return most;
        }
        if (kind != Segment::Kind::Cubic)
            return bend();
        const Vec2 third = chord() / 3.0;
        return std::max(
            {bend(), distance(hull[1], hull[0] + third), distance(hull[2], hull[3] - third)});
    }
};

// For arcs of up to half a circle: both end tangents, cut off by the tangent in the
// middle.
Piece arcPiece(Vec2 start, Vec2 end, double bulge, double from, double to) {
    const Vec2 chord = end - start;
    const Vec2 rise = perpendicular(chord) * (-0.5 * bulge);
    const Vec2 inset = chord * (0.25 * (1.0 - bulge * bulge));
    return {{start, start + inset + rise, end - inset + rise, end}, bulge, from, to};
}

std::pair<Piece, Piece> halves(const Piece& piece, Segment::Kind kind) {
    const auto& h = piece.hull;
    const double mid = piece.middle();
    if (kind == Segment::Kind::Arc) {
        const double b = piece.bulge;
        const Vec2 top = midpoint(h[0], h[3]) + perpendicular(piece.chord()) * (-0.5 * b);
        const double half = b / (1.0 + std::sqrt(1.0 + b * b)); // tan(x/2) from tan(x)
        return {arcPiece(h[0], top, half, piece.from, mid),
                arcPiece(top, h[3], half, mid, piece.to)};
    }
    const Vec2 a = midpoint(h[0], h[1]);
    const Vec2 b = midpoint(h[1], h[2]);
    const Vec2 c = midpoint(h[2], h[3]);
    const Vec2 ab = midpoint(a, b);
    const Vec2 bc = midpoint(b, c);
    const Vec2 top = midpoint(ab, bc);
    return {Piece{{h[0], a, ab, top}, 0.0, piece.from, mid},
            Piece{{top, bc, c, h[3]}, 0.0, mid, piece.to}};
}

// The part of a cubic between two parameters, backwards if the first is larger.
Piece cubicPart(const Segment& s, double from, double to) {
    const std::array<Vec2, 4> all{s.start(), s.control1(), s.control2(), s.end()};
    // Corner i is the point where i of the three steps go to `to`, the others to `from`.
    const auto corner = [&](int second) {
        std::array<Vec2, 4> p = all;
        for (int step = 0; step < 3; ++step) {
            const double t = step < second ? to : from;
            for (std::size_t k = 0; k + static_cast<std::size_t>(step) < 3; ++k)
                p[k] = p[k] * (1.0 - t) + p[k + 1] * t;
        }
        return p[0];
    };
    return {{corner(0), corner(1), corner(2), corner(3)}, 0.0, from, to};
}

// The product of B(t) - p and B'(t) on the part of a cubic with these corners, in
// Bernstein form. It is zero where the connection from p is square to the curve.
std::array<double, 6> squareness(const std::array<Vec2, 4>& corners, Vec2 p) {
    constexpr std::array<double, 4> kThree{1.0, 3.0, 3.0, 1.0}; // binomials
    constexpr std::array<double, 3> kTwo{1.0, 2.0, 1.0};
    constexpr std::array<double, 6> kFive{1.0, 5.0, 10.0, 10.0, 5.0, 1.0};
    std::array<double, 6> product{};
    for (std::size_t i = 0; i < corners.size(); ++i)
        for (std::size_t k = 0; k + 1 < corners.size(); ++k)
            product[i + k] += kThree[i] * kTwo[k] / kFive[i + k] *
                              dot(corners[i] - p, corners[k + 1] - corners[k]);
    return product;
}

int signChanges(const std::array<double, 6>& values) {
    int count = 0;
    double last = 0.0;
    for (double value : values) {
        if (isExactly(value, 0.0))
            continue;
        count += !isExactly(last, 0.0) && (value > 0.0) != (last > 0.0);
        last = value;
    }
    return count;
}

// Both ends and every place where the distance from p to the cubic stops rising or
// falling, in rising order: where the squareness changes sign. Its coefficients for
// the whole cubic lose digits where the curve is slow and far from its control
// points, so they are made again from the corners of each half.
// Some other places are among them, so a neighbour in the list need not be a turn.
std::vector<double> distanceTurns(const Segment& cubic, Vec2 p) {
    struct Range {
        double from, to;
        std::array<double, 6> values;
        bool noise;
        int depth;
    };
    double largest = 0.0; // coordinate
    for (Vec2 v : {cubic.start(), cubic.control1(), cubic.control2(), cubic.end(), p})
        largest = std::max({largest, std::abs(v.x), std::abs(v.y)});
    const auto range = [&](double from, double to, int depth) {
        const std::array<Vec2, 4> hull = cubicPart(cubic, from, to).hull;
        double farthest = 0.0;
        for (Vec2 corner : hull)
            farthest = std::max(farthest, distance(corner, p));
        // A side of the hull is only known to some units in the last place of the
        // coordinates, and the values to that times the distance.
        constexpr double kUnits = 16.0;
        const double error =
            kUnits * std::numeric_limits<double>::epsilon() * largest * farthest;
        const std::array<double, 6> values = squareness(hull, p);
        const bool noise = std::all_of(values.begin(), values.end(),
                                       [&](double v) { return isNothing(std::abs(v), error); });
        return Range{from, to, values, noise, depth};
    };
    const auto squareAt = [&](double t) {
        return dot(cubic.pointAt(t) - p, cubic.derivativeAt(t));
    };
    constexpr int kDeepest = 52; // digits of a double
    std::vector<double> turns{0.0, 1.0};
    std::vector<Range> open{range(0.0, 1.0, 0)};
    while (!open.empty()) {
        const Range r = open.back();
        open.pop_back();
        const int count = signChanges(r.values);
        if (count == 0)
            continue;
        if (count == 1) {
            // Exactly one turn. The squareness at single points is known to all
            // digits of the curve, so halving on its sign finds it.
            double low = r.from, high = r.to;
            const double atLow = squareAt(low);
            const double atHigh = squareAt(high);
            if (!isExactly(atLow, 0.0) && !isExactly(atHigh, 0.0) &&
                (atLow > 0.0) != (atHigh > 0.0)) {
                for (;;) {
                    const double mid = 0.5 * (low + high);
                    if (mid <= low || mid >= high)
                        break;
                    ((squareAt(mid) > 0.0) == (atLow > 0.0) ? low : high) = mid;
                }
                turns.push_back(0.5 * (low + high));
                continue;
            }
        }
        const double mid = 0.5 * (r.from + r.to);
        // A turn at the middle, or so near that rounding decides, may change the sign
        // in neither half or in one of their halves. So every middle is taken. It costs
        // one distance, and a place that is no turn cannot hide one.
        turns.push_back(mid);
        // Where all values are noise, as around the centre of a circle, the distance
        // is the same all along the range as far as it can be known.
        if (r.noise || r.depth >= kDeepest || mid <= r.from || mid >= r.to)
            continue;
        open.push_back(range(r.from, mid, r.depth + 1));
        open.push_back(range(mid, r.to, r.depth + 1));
    }
    std::sort(turns.begin(), turns.end());
    turns.erase(std::unique(turns.begin(), turns.end()), turns.end());
    return turns;
}

double nearestOnCubic(const Segment& cubic, Vec2 p) {
    const std::vector<double> turns = distanceTurns(cubic, p);
    std::vector<double> distances;
    for (double t : turns)
        distances.push_back(distance(p, cubic.pointAt(t)));
    // Of places equally near the first, wherever the curve lies on the sheet, and there the very
    // nearest: between neighbouring turns the distance only rises or only falls.
    const double least = std::ranges::min(distances);
    std::size_t best = 0;
    while (best + 1 < distances.size() && !isAtMost(distances[best], least))
        ++best;
    while (best + 1 < turns.size() && isExactlyLess(distances[best + 1], distances[best]))
        ++best;
    return turns[best];
}

// The nearest point that is reached from `hint` by going downhill, so on the same
// pass if a cubic passes p more than once.
double nearestFrom(const Segment& s, Vec2 p, double hint) {
    if (s.kind() != Segment::Kind::Cubic)
        return nearestParameter(s, p);
    const std::vector<double> turns = distanceTurns(s, p);
    std::vector<double> gaps;
    for (double t : turns)
        gaps.push_back(distance(p, s.pointAt(t)));
    // Between neighbouring turns the distance only rises or only falls. Where the cubic
    // stands still, or p is a centre of its curvature, many turns lie so close together
    // that rounding decides which of them is nearer. A rise that small does not end the way.
    const Bounds box = s.bounds();
    const double size = std::max({std::abs(box.min.x), std::abs(box.min.y), std::abs(box.max.x),
                                  std::abs(box.max.y), std::abs(p.x), std::abs(p.y)});
    const double rounding = 64.0 * std::numeric_limits<double>::epsilon() * size;
    const auto walk = [&](std::size_t from, int step) {
        std::size_t best = from;
        for (std::size_t k = from; k < turns.size() && gaps[k] <= gaps[best] + rounding;
             k += static_cast<std::size_t>(step))
            if (gaps[k] < gaps[best])
                best = k;
        return best;
    };
    const auto after = std::upper_bound(turns.begin(), turns.end(), hint);
    const std::size_t right =
        after == turns.end() ? turns.size() - 1 : static_cast<std::size_t>(after - turns.begin());
    const std::size_t left = right > 0 ? right - 1 : 0;
    const std::size_t back = walk(left, -1);
    const std::size_t on = walk(right, 1);
    const double rise = gaps[right] - gaps[left];
    if (isNothing(std::abs(rise), rounding))
        return turns[gaps[back] < gaps[on] ? back : on];
    return turns[rise > 0.0 ? back : on];
}

// Every place where s comes within kSamePoint of p and is nearer than on both sides:
// at most once on a line or arc, as often as it comes back on a cubic.
std::vector<double> passesNear(const Segment& s, Vec2 p) {
    std::vector<double> found;
    if (s.kind() != Segment::Kind::Cubic) {
        const double t = nearestParameter(s, p);
        if (isSame(p, s.pointAt(t)))
            found.push_back(t);
        return found;
    }
    const std::vector<double> turns = distanceTurns(s, p);
    std::vector<double> gaps;
    for (double t : turns)
        gaps.push_back(distance(p, s.pointAt(t)));
    for (std::size_t k = 0; k < turns.size(); ++k) {
        if (isNothing(gaps[k]) && (k == 0 || gaps[k] <= gaps[k - 1]) &&
            (k + 1 == turns.size() || gaps[k] <= gaps[k + 1]))
            found.push_back(turns[k]);
    }
    return found;
}

std::vector<Piece> firstPieces(const Segment& s) {
    switch (s.kind()) {
    case Segment::Kind::Line: {
        const Vec2 third = (s.end() - s.start()) / 3.0;
        return {Piece{{s.start(), s.start() + third, s.end() - third, s.end()}, 0.0, 0.0, 1.0}};
    }
    case Segment::Kind::Cubic:
        return {Piece{{s.start(), s.control1(), s.control2(), s.end()}, 0.0, 0.0, 1.0}};
    case Segment::Kind::Arc:
        break;
    }
    // Quarters, because arcPiece() is only right up to half a circle.
    const double bulge = std::tan(std::atan(s.bulge()) / 4.0);
    std::vector<Piece> pieces;
    for (int i = 0; i < 4; ++i)
        pieces.push_back(arcPiece(s.pointAt(0.25 * i), s.pointAt(0.25 * (i + 1)), bulge, 0.25 * i,
                                  0.25 * (i + 1)));
    return pieces;
}

// True if a line keeps the pieces more than kSamePoint apart.
bool apart(const Piece& a, const Piece& b) {
    for (Vec2 axis :
         {Vec2{1.0, 0.0}, Vec2{0.0, 1.0}, perpendicular(a.chord()), perpendicular(b.chord())}) {
        double lowA = std::numeric_limits<double>::infinity(), highA = -lowA;
        double lowB = lowA, highB = highA;
        for (std::size_t i = 0; i < 4; ++i) {
            // From a common point nearby, to keep the digits.
            const double pa = dot(a.hull[i] - a.hull[0], axis);
            const double pb = dot(b.hull[i] - a.hull[0], axis);
            lowA = std::min(lowA, pa);
            highA = std::max(highA, pa);
            lowB = std::min(lowB, pb);
            highB = std::max(highB, pb);
        }
        if (isSomething(std::max(lowB - highA, lowA - highB), tol::kSamePoint * length(axis)))
            return true;
    }
    return false;
}

// True if no direction found in one piece is found in the other. They can then cross
// only once: the line through two crossings would have a direction of both.
bool crossAtMostOnce(const Piece& a, const Piece& b) {
    if (!a.forward() || !b.forward())
        return false;
    const bool left = cross(a.chord(), b.chord()) > 0.0;
    for (std::size_t i = 0; i < 3; ++i) {
        const Vec2 sideA = a.hull[i + 1] - a.hull[i];
        for (std::size_t j = 0; j < 3; ++j) {
            const Vec2 sideB = b.hull[j + 1] - b.hull[j];
            if (isExactly(sideA, {}) || isExactly(sideB, {}))
                continue;
            const double turn = cross(sideA, sideB);
            if (isExactly(turn, 0.0) || (turn > 0.0) != left)
                return false;
        }
    }
    return true;
}

// Where the straight lines through both chords cross, as shares of the chords.
std::optional<Vec2> chordsCross(const Piece& a, const Piece& b) {
    const double turn = cross(a.chord(), b.chord());
    if (isExactly(turn, 0.0))
        return std::nullopt;
    const Vec2 between = b.hull[0] - a.hull[0];
    return Vec2{cross(between, b.chord()) / turn, cross(between, a.chord()) / turn};
}

// A line or an arc seen from its middle, so that nothing grows without limit as an
// arc gets flat: the point at arc length s from the middle is
// start + middle + along * sin(k s) / k + left * (1 - cos(k s)) / k for curvature k.
struct Carrier {
    Vec2 start;
    Vec2 middle; // from the start: rounding the sum would lose digits far from the origin
    Vec2 along;  // unit, the direction of travel at the middle
    Vec2 left;
    double curvature = 0.0; // positive where it turns left
    double length = 0.0;

    static Carrier of(const Segment& s) {
        const Vec2 chord = s.end() - s.start();
        const double size = geom::length(chord);
        const Vec2 along = chord / size;
        const Vec2 left = perpendicular(along);
        double curvature = 0.0;
        double rise = 0.0; // of the middle to the right of the chord
        if (s.kind() == Segment::Kind::Arc) {
            const double b = s.bulge();
            curvature = 4.0 * b / (size * (1.0 + b * b));
            rise = 0.5 * b * size;
        }
        return {s.start(), 0.5 * chord - left * rise, along, left, curvature, s.length()};
    }

    double parameter(double arcLength) const { return 0.5 + arcLength / length; }

    // sin(k s) / k, which is s on a line.
    double sine(double s) const {
        return isExactly(curvature, 0.0) ? s : std::sin(curvature * s) / curvature;
    }

    // These take a point as its offset d from the middle, which keeps the digits that
    // absolute coordinates far from the origin would round away.

    // Zero on the line or the whole circle, negative on its left. Near it, this is
    // the distance with its sign.
    double level(Vec2 d) const { return 0.5 * curvature * dot(d, d) - dot(d, left); }

    // Arc length from the middle to the point of the line or the whole circle
    // nearest to d, between -pi / k and pi / k on a circle.
    double arcLengthOf(Vec2 d) const {
        if (isExactly(curvature, 0.0))
            return dot(d, along);
        return std::atan2(curvature * dot(d, along), 1.0 - curvature * dot(d, left)) / curvature;
    }
};

class Search {
public:
    Search(const Segment& a, const Segment& b) : m_a(a), m_b(b) {}

    std::vector<Meeting> run() {
        if (!nearEachOther())
            return {};
        findEnds();
        findShared();
        // A line or arc lies on one line or circle, and their distance is known in
        // closed form. Dividing cannot settle where they stay close for long.
        const auto carried = [](const Segment& s) {
            return s.kind() != Segment::Kind::Cubic && !isExactly(s.start(), s.end());
        };
        if (carried(m_a) && carried(m_b)) {
            meetCarriers();
        } else {
            for (const Piece& a : firstPieces(m_a)) {
                for (const Piece& b : firstPieces(m_b))
                    divide(a, b, 0);
            }
            keepSeparateTouches();
        }
        std::erase_if(m_found, [this](const Meeting& m) { return insideShared(m); });
        std::sort(m_found.begin(), m_found.end(), [](const Meeting& x, const Meeting& y) {
            return !isExactly(x.ta, y.ta) ? x.ta < y.ta : x.tb < y.tb;
        });
        return m_found;
    }

private:
    // Two stretches, one on each segment, that run along each other.
    struct Shared {
        double fromA, toA, fromB, toB; // each pair in rising order
    };
    // Nearly parallel pieces less than kSamePoint apart that do not cross.
    struct Touch {
        double fromA, toA, fromB, toB;
        double gap;
        double ta, tb;
    };

    bool nearEachOther() const {
        const Bounds a = m_a.bounds();
        const Bounds b = m_b.bounds();
        const double gap =
            std::max({a.min.x - b.max.x, b.min.x - a.max.x, a.min.y - b.max.y, b.min.y - a.max.y});
        return isNothing(gap);
    }

    // The same place, not only the same point: a cubic can pass a point more than once,
    // so it must stay near between the two.
    static bool samePlace(const Segment& s, double t, double u) {
        const Vec2 p = s.pointAt(t);
        if (!isSame(p, s.pointAt(u)))
            return false;
        constexpr double kNear = 2.0 * tol::kSamePoint;
        if (s.kind() != Segment::Kind::Cubic)
            return isSame(p, s.pointAt(0.5 * (t + u)), kNear);
        const double low = std::min(t, u);
        const double high = std::max(t, u);
        const Piece part = cubicPart(s, low, high);
        if (std::all_of(part.hull.begin(), part.hull.end(),
                        [&](Vec2 corner) { return isSame(p, corner, kNear); }))
            return true;
        const std::vector<double> turns = distanceTurns(s, p);
        return std::none_of(turns.begin(), turns.end(), [&](double v) {
            return v > low && v < high && !isSame(p, s.pointAt(v), kNear);
        });
    }

    void add(double ta, double tb, Vec2 point) {
        for (const Meeting& m : m_found) {
            if (samePlace(m_a, m.ta, ta) && samePlace(m_b, m.tb, tb))
                return;
        }
        m_found.push_back({ta, tb, point});
    }

    // Gives 0 or 1 if t is as good as there.
    static double snapToEnd(const Segment& s, double t) {
        if (samePlace(s, t, 0.0))
            return 0.0;
        return samePlace(s, t, 1.0) ? 1.0 : t;
    }

    // Where p lies on s, if it does, near the pass t. The end of s if p is on it too,
    // so that ends that meet are reported as exactly that. An end can be in reach of
    // t and out of reach of p, and then p still lies on s at t.
    static std::optional<double> placeOn(const Segment& s, double t, Vec2 p) {
        for (const double u : {snapToEnd(s, t), t}) {
            if (isSame(p, s.pointAt(u)))
                return u;
        }
        return std::nullopt;
    }

    // Every pass of each segment through an end of the other.
    void findEnds() {
        for (double end : {0.0, 1.0}) {
            const Vec2 onA = m_a.pointAt(end);
            for (const double pass : passesNear(m_b, onA)) {
                if (const auto tb = placeOn(m_b, pass, onA))
                    add(end, *tb, onA);
            }
            const Vec2 onB = m_b.pointAt(end);
            for (const double pass : passesNear(m_a, onB)) {
                if (const auto ta = placeOn(m_a, pass, onB))
                    add(*ta, end, onB);
            }
        }
    }

    // Where a cubic turns back along the other segment, near it. A cubic can run along
    // a line and turn back in the middle of it, and the shared stretch ends there.
    // Only a straight segment has one direction to turn back along. A cubic can follow
    // a curve back only for a moment, at a sharp point.
    std::vector<Meeting> turnsNearOther() const {
        std::vector<Meeting> found;
        for (const bool first : {true, false}) {
            const Segment& s = first ? m_a : m_b;
            const Segment& other = first ? m_b : m_a;
            for (double t : turnsAlong(s, other)) {
                const Vec2 p = s.pointAt(t);
                for (double u : passesNear(other, p))
                    found.push_back(first ? Meeting{t, u, p} : Meeting{u, t, p});
            }
        }
        return found;
    }

    // Where a cubic turns back along a straight other segment, near it or not.
    static std::vector<double> turnsAlong(const Segment& s, const Segment& other) {
        const auto along = straightDirection(other);
        if (s.kind() != Segment::Kind::Cubic || !along)
            return {};
        const std::array<Vec2, 4> c{s.start(), s.control1(), s.control2(), s.end()};
        const std::array<double, 3> speed{dot(c[1] - c[0], *along), dot(c[2] - c[1], *along),
                                          dot(c[3] - c[2], *along)};
        return bernsteinSignChanges(speed);
    }

    // The direction of a line, or of a cubic whose control points lie on one line.
    static std::optional<Vec2> straightDirection(const Segment& s) {
        if (s.kind() == Segment::Kind::Line)
            return s.end() - s.start();
        if (s.kind() == Segment::Kind::Arc)
            return std::nullopt;
        const std::array<Vec2, 4> c{s.start(), s.control1(), s.control2(), s.end()};
        Vec2 farthest = c[0];
        for (Vec2 p : c)
            farthest = isExactlyLess(distance(farthest, c[0]), distance(p, c[0])) ? p : farthest;
        const Vec2 along = farthest - c[0];
        if (along == Vec2{})
            return std::nullopt;
        for (Vec2 p : c) {
            if (isSomething(std::abs(cross(p - c[0], along)), kStraight * length(along)))
                return std::nullopt;
        }
        return along;
    }

    // Whether the segments stay within kSamePoint of each other between two places where
    // they do.
    bool togetherBetween(const Meeting& from, const Meeting& to) const {
        const bool cubicA = m_a.kind() == Segment::Kind::Cubic;
        const bool cubicB = m_b.kind() == Segment::Kind::Cubic;
        if (cubicA && cubicB)
            return cubicsTogether(from, to, 0);
        // The distance from a line or circle is a polynomial of low degree in the
        // parameter of the other one, or close to it. It cannot get much larger than it
        // is at this many places. Along a line or arc itself the samples could miss a
        // cubic that is slow in one part.
        constexpr int kChecks = 16;
        for (int k = 1; k < kChecks; ++k) {
            const double share = double(k) / kChecks;
            const Vec2 p = cubicB ? m_b.pointAt(std::lerp(from.tb, to.tb, share))
                                  : m_a.pointAt(std::lerp(from.ta, to.ta, share));
            const Segment& other = cubicB ? m_a : m_b;
            if (!isSame(p, other.pointAt(nearestParameter(other, p))))
                return false;
        }
        return true;
    }

    // Two cubics are never further apart than their control points. For parts of the same
    // curve those agree at once, for others when the parts are small enough.
    bool cubicsTogether(const Meeting& from, const Meeting& to, int depth) const {
        const Piece a = cubicPart(m_a, from.ta, to.ta);
        const Piece b = cubicPart(m_b, from.tb, to.tb);
        double most = 0.0;
        for (std::size_t i = 0; i < a.hull.size(); ++i)
            most = std::max(most, distance(a.hull[i], b.hull[i]));
        constexpr int kDeepest = 40;
        // Straight parts that each go the same way all along pass every point between
        // the shared ends once, whatever their speed.
        const auto straight = [](const Piece& p) {
            return p.forward() && isNothing(p.bend(), kStraight);
        };
        if (isNothing(most) || depth >= kDeepest || (straight(a) && straight(b)))
            return true;
        Meeting middle;
        middle.ta = 0.5 * (from.ta + to.ta);
        middle.point = m_a.pointAt(middle.ta);
        middle.tb = nearestFrom(m_b, middle.point, 0.5 * (from.tb + to.tb));
        return isSame(middle.point, m_b.pointAt(middle.tb)) &&
               middle.tb >= std::min(from.tb, to.tb) && middle.tb <= std::max(from.tb, to.tb) &&
               cubicsTogether(from, middle, depth + 1) && cubicsTogether(middle, to, depth + 1);
    }

    // A shared stretch starts and stops at an end of one of the segments, or where a
    // cubic turns back. Between its ends there is no other such place on both. A cubic
    // can pass the same stretch more than once, so neither parameter alone gives the
    // order.
    void findShared() {
        std::vector<Meeting> ends = m_found;
        const std::size_t segmentEnds = ends.size();
        for (const Meeting& turn : turnsNearOther()) {
            if (std::none_of(ends.begin(), ends.end(), [&](const Meeting& m) {
                    return samePlace(m_a, m.ta, turn.ta) && samePlace(m_b, m.tb, turn.tb);
                }))
                ends.push_back(turn);
        }
        const auto inside = [](double x, double one, double other) {
            return x > std::min(one, other) && x < std::max(one, other);
        };
        struct Stretch {
            std::size_t from, to; // in rising order on the first segment
            bool backwards;       // on the second
        };
        // No stretch has a turn inside it. One near the other segment ends it, and
        // one away from it leaves. A turn away from the other is not among the ends,
        // so it must be checked here, or a stretch from one pass to the next of a
        // cubic that goes on past the other can be taken for shared.
        const std::vector<double> turnsA = turnsAlong(m_a, m_b);
        const std::vector<double> turnsB = turnsAlong(m_b, m_a);
        const auto turnsInside = [&inside](const Segment& s, const std::vector<double>& turns,
                                           double one, double other) {
            return std::any_of(turns.begin(), turns.end(), [&](double t) {
                return inside(t, one, other) && !samePlace(s, t, one) && !samePlace(s, t, other);
            });
        };
        std::vector<Stretch> stretches;
        for (std::size_t i = 0; i < ends.size(); ++i) {
            for (std::size_t j = i + 1; j < ends.size(); ++j) {
                const std::size_t from = ends[i].ta <= ends[j].ta ? i : j;
                const std::size_t to = from == i ? j : i;
                const Meeting& x = ends[from];
                const Meeting& y = ends[to];
                if (samePlace(m_a, x.ta, y.ta) || samePlace(m_b, x.tb, y.tb))
                    continue;
                if (std::any_of(ends.begin(), ends.end(), [&](const Meeting& m) {
                        return inside(m.ta, x.ta, y.ta) && inside(m.tb, x.tb, y.tb);
                    }))
                    continue;
                if (turnsInside(m_a, turnsA, x.ta, y.ta) || turnsInside(m_b, turnsB, x.tb, y.tb))
                    continue;
                if (togetherBetween(x, y))
                    stretches.push_back({from, to, y.tb < x.tb});
            }
        }
        for (const Stretch& s : stretches) {
            m_shared.push_back({ends[s.from].ta, ends[s.to].ta,
                                std::min(ends[s.from].tb, ends[s.to].tb),
                                std::max(ends[s.from].tb, ends[s.to].tb)});
        }
        // A turn of a cubic is a meeting only where a shared stretch stops, not where one
        // goes on in the same direction on both.
        for (std::size_t k = segmentEnds; k < ends.size(); ++k) {
            bool stops = false, goesOn = false;
            for (const Stretch& in : stretches) {
                if (in.to != k && in.from != k)
                    continue;
                stops = true;
                for (const Stretch& out : stretches)
                    goesOn =
                        goesOn || (in.to == k && out.from == k && in.backwards == out.backwards);
            }
            if (stops && !goesOn)
                add(ends[k].ta, ends[k].tb, ends[k].point);
        }
    }

    bool insideShared(const Meeting& m) const {
        return std::any_of(m_shared.begin(), m_shared.end(), [&m](const Shared& s) {
            return m.ta > s.fromA && m.ta < s.toA && m.tb >= s.fromB && m.tb <= s.toB;
        });
    }

    void divide(const Piece& a, const Piece& b, int depth) {
        if (apart(a, b))
            return;
        for (const Shared& s : m_shared) {
            if (a.from >= s.fromA && a.to <= s.toA && b.from >= s.fromB && b.to <= s.toB)
                return;
        }
        if (crossAtMostOnce(a, b) && solve(a, b))
            return;
        const double excessA = a.excess(m_a.kind());
        const double excessB = b.excess(m_b.kind());
        constexpr int kDeepest = 100;
        if ((isNothing(excessA, kStraight) && isNothing(excessB, kStraight)) || depth >= kDeepest) {
            compareStraight(a, b);
            return;
        }
        // If one piece lies along a shared stretch and a straight one crosses an end of
        // it, the pair cannot be skipped. The excess would keep halving the first down
        // to straight pieces all along the stretch, because the straight one has none.
        // Halving the straight one instead lets its parts fit or leave, so only the
        // parts across the ends go on.
        bool splitA = excessA >= excessB;
        for (const Shared& s : m_shared) {
            const bool aAlong = a.from >= s.fromA && a.to <= s.toA;
            const bool bAlong = b.from >= s.fromB && b.to <= s.toB;
            const bool aAcross = !aAlong && a.from < s.toA && a.to > s.fromA;
            const bool bAcross = !bAlong && b.from < s.toB && b.to > s.fromB;
            if ((aAcross && bAlong && isNothing(excessA, kStraight)) ||
                (bAcross && aAlong && isNothing(excessB, kStraight))) {
                splitA = aAcross;
                break;
            }
        }
        if (splitA) {
            const auto [first, second] = halves(a, m_a.kind());
            divide(first, b, depth + 1);
            divide(second, b, depth + 1);
        } else {
            const auto [first, second] = halves(b, m_b.kind());
            divide(a, first, depth + 1);
            divide(a, second, depth + 1);
        }
    }

    // Newton's method for a(ta) = b(tb), from the crossing of the chords.
    std::optional<Vec2> polish(double ta, double tb) const {
        // It starts so close that each step doubles the digits, and three were always
        // enough in the tests. If it does not settle, smaller pieces give a better start.
        constexpr int kSteps = 8;
        constexpr double kSettled = 1e-15;
        constexpr double kGoodEnough = 1e-9;
        double step = 1.0;
        for (int i = 0; i < kSteps; ++i) {
            const Vec2 gap = m_b.pointAt(tb) - m_a.pointAt(ta);
            const Vec2 alongA = m_a.derivativeAt(ta);
            const Vec2 alongB = m_b.derivativeAt(tb);
            const double turn = cross(alongA, alongB);
            if (isExactly(turn, 0.0))
                return std::nullopt;
            const double stepA = cross(gap, alongB) / turn;
            const double stepB = cross(gap, alongA) / turn;
            ta += stepA;
            tb += stepB;
            step = std::max(std::abs(stepA), std::abs(stepB));
            // Outside this range the segments are no longer the same curves.
            if (!(ta > -1.0 && ta < 2.0 && tb > -1.0 && tb < 2.0))
                return std::nullopt;
            if (step <= kSettled)
                break;
        }
        if (!isNothing(step, kGoodEnough) || !isSame(m_a.pointAt(ta), m_b.pointAt(tb), kStraight))
            return std::nullopt;
        return Vec2{ta, tb};
    }

    // Records the crossing of the pieces if it is found inside both. If not, that
    // says nothing: only apart() may rule a pair out.
    bool solve(const Piece& a, const Piece& b) {
        const auto share = chordsCross(a, b);
        if (!share)
            return false;
        const auto t = polish(std::lerp(a.from, a.to, std::clamp(share->x, 0.0, 1.0)),
                              std::lerp(b.from, b.to, std::clamp(share->y, 0.0, 1.0)));
        // Allows for rounding where two pieces join. A crossing there may be
        // found twice, which add() notices.
        constexpr double kRounding = 1e-12;
        if (!t || t->x < a.from - kRounding || t->x > a.to + kRounding ||
            t->y < b.from - kRounding || t->y > b.to + kRounding)
            return false;
        const double ta = std::clamp(t->x, 0.0, 1.0);
        add(ta, std::clamp(t->y, 0.0, 1.0), m_a.pointAt(ta));
        return true;
    }

    void compareStraight(const Piece& a, const Piece& b) {
        const auto share = chordsCross(a, b);
        if (share && share->x >= 0.0 && share->x <= 1.0 && share->y >= 0.0 && share->y <= 1.0) {
            const double ta = std::lerp(a.from, a.to, share->x);
            const double tb = std::lerp(b.from, b.to, share->y);
            // Nearly parallel, so the real crossing can be a few pieces further on. Beyond
            // that Newton's method has run off to another one.
            constexpr double kReach = 4.0;
            const auto exact = polish(ta, tb);
            if (exact && isNothing(std::abs(exact->x - ta), kReach * (a.to - a.from)) &&
                isNothing(std::abs(exact->y - tb), kReach * (b.to - b.from)) && exact->x >= 0.0 &&
                exact->x <= 1.0 && exact->y >= 0.0 && exact->y <= 1.0)
                add(exact->x, exact->y, m_a.pointAt(exact->x));
            else
                m_touches.push_back({a.from, a.to, b.from, b.to, 0.0, ta, tb});
            return;
        }
        // Straight pieces that do not cross are nearest at an end of one of them.
        Touch touch{a.from, a.to, b.from, b.to, std::numeric_limits<double>::infinity(), 0.0, 0.0};
        const auto consider = [&touch](double gap, double ta, double tb) {
            if (isExactlyLess(gap, touch.gap)) {
                touch.gap = gap;
                touch.ta = ta;
                touch.tb = tb;
            }
        };
        for (std::size_t end : {std::size_t{0}, std::size_t{3}}) {
            const double onB = nearestOnLine(b.hull[0], b.hull[3], a.hull[end]);
            consider(distance(a.hull[end], b.hull[0] + b.chord() * onB), end ? a.to : a.from,
                     std::lerp(b.from, b.to, onB));
            const double onA = nearestOnLine(a.hull[0], a.hull[3], b.hull[end]);
            consider(distance(b.hull[end], a.hull[0] + a.chord() * onA),
                     std::lerp(a.from, a.to, onA), end ? b.to : b.from);
        }
        // The curves can be nearer to each other than their chords by the bend of both.
        if (isNothing(touch.gap, tol::kSamePoint + 2.0 * kStraight))
            m_touches.push_back(touch);
    }

    // Moves a touch found on the chords to the curves, by going to the nearest point of
    // the other one in turn. Returns false if they are too far apart after all.
    bool settle(Touch& touch) const {
        constexpr int kRounds = 8;
        for (int i = 0; i < kRounds; ++i) {
            const double tb = nearestFrom(m_b, m_a.pointAt(touch.ta), touch.tb);
            const double ta = nearestFrom(m_a, m_b.pointAt(tb), touch.ta);
            const double gap = distance(m_a.pointAt(ta), m_b.pointAt(tb));
            if (i > 0 && isExactlyAtMost(touch.gap, gap))
                break;
            touch.ta = ta;
            touch.tb = tb;
            touch.gap = gap;
        }
        return isNothing(touch.gap);
    }

    // Neighbouring pieces report the same touch, so only the narrowest place of each
    // group counts. It is not a meeting of its own if the segments stay together from
    // there to a crossing or an end.
    void keepSeparateTouches() {
        std::sort(m_touches.begin(), m_touches.end(),
                  [](const Touch& x, const Touch& y) { return x.fromA < y.fromA; });
        const std::vector<Meeting> certain = m_found;
        std::vector<bool> used(m_touches.size(), false);
        // Of two curves that nearly coincide there are tens of thousands.
        std::vector<Bounds> stretches;
        for (const Touch& touch : m_touches)
            stretches.push_back({{touch.fromA, touch.fromB}, {touch.toA, touch.toB}});
        const detail::BoxTree tree(std::move(stretches));
        for (std::size_t first = 0; first < m_touches.size(); ++first) {
            if (used[first])
                continue;
            used[first] = true;
            std::vector<std::size_t> group{first};
            for (std::size_t next = 0; next < group.size(); ++next) {
                const std::size_t known = group.size();
                tree.at(tree.box(group[next]), [&](std::size_t i) {
                    if (!used[i]) {
                        used[i] = true;
                        group.push_back(i);
                    }
                    return true;
                });
                // Of equally narrow ones the first counts, whatever the shape of the tree.
                std::sort(group.begin() + std::ptrdiff_t(known), group.end());
            }
            Touch best = m_touches[first];
            for (std::size_t i : group) {
                if (isExactlyLess(m_touches[i].gap, best.gap))
                    best = m_touches[i];
            }
            report(best, certain);
        }
    }

    // A touch is not a meeting of its own if the segments stay together from there to
    // a crossing or an end.
    void report(Touch best, const std::vector<Meeting>& certain) {
        if (!settle(best))
            return;
        const bool explained = std::any_of(certain.begin(), certain.end(), [&](const Meeting& m) {
            return togetherBetween({best.ta, best.tb, {}}, m);
        });
        if (!explained)
            add(best.ta, best.tb, m_a.pointAt(best.ta));
    }

    // For lines and arcs the division of pieces is not needed, and it is slow where
    // they run about kSamePoint apart for a long way: no piece can be ruled out there
    // until it is straight. The level of the line or circle of b along a,
    // G(s) = P + U sin(k s) / k + V (1 - cos(k s)) / k + kb (1 - cos(k s)) / k^2,
    // has the slope G'(s) = U cos(k s) + W sin(k s) / k with W = k V + kb, so it turns
    // where tan(k s) = -k U / W, at most once in every half turn of a. Between turns
    // it only rises or falls, so each crossing is found by halving, and the places
    // where it comes nearest without crossing are its turns. A line or half an arc
    // has at most two, one nearest and one farthest. Each is a touch unless the
    // segments stay together from there to a crossing or an end, as with pieces.
    // Between a turn and its neighbouring crossing or end the gap only grows towards
    // the turn, so they do if the turn is close enough to be a touch.
    void meetCarriers() {
        const Carrier a = Carrier::of(m_a);
        const Carrier b = Carrier::of(m_b);
        const Vec2 between = (a.start - b.start) + (a.middle - b.middle);
        const double u = dot(between * b.curvature - b.left, a.along);
        const double w = a.curvature * dot(between * b.curvature - b.left, a.left) + b.curvature;
        // The point of a at arc length s from its middle, from the middle of b.
        const auto offset = [&](double s) {
            const double k = a.curvature;
            const double rise =
                isExactly(k, 0.0) ? 0.0 : 2.0 * std::pow(std::sin(0.5 * k * s), 2) / k;
            return between + a.along * a.sine(s) + a.left * rise;
        };
        const auto levelAlong = [&](double s) { return b.level(offset(s)); };
        const double half = 0.5 * a.length;
        std::vector<double> turns;
        if (isExactly(a.curvature, 0.0)) {
            if (!isExactly(w, 0.0))
                turns.push_back(-u / w);
        } else {
            const double pi = std::acos(-1.0);
            const double first = std::atan2(-u * a.curvature, w);
            // Between -pi and pi, as are the turns of half an arc.
            for (int k = -1; k <= 1; ++k)
                turns.push_back((first + k * pi) / a.curvature);
        }
        std::erase_if(turns, [half](double s) { return !(s > -half && s < half); });
        std::sort(turns.begin(), turns.end());

        const auto onB = [&](double s) { return b.parameter(b.arcLengthOf(offset(s))); };
        const auto inside = [](double t) { return t >= 0.0 && t <= 1.0; };

        // Crossings, at most one between neighbouring stops.
        std::vector<double> stops{-half};
        stops.insert(stops.end(), turns.begin(), turns.end());
        stops.push_back(half);
        struct Crossing {
            std::size_t after; // the stop before it
            double ta, tb;
        };
        std::vector<Crossing> crossings;
        for (std::size_t i = 1; i < stops.size(); ++i) {
            double low = stops[i - 1];
            double high = stops[i];
            const double atLow = levelAlong(low);
            if (isExactly(atLow, 0.0) || (atLow < 0.0) == (levelAlong(high) < 0.0))
                continue;
            for (;;) {
                const double middle = 0.5 * (low + high);
                if (middle <= low || middle >= high)
                    break;
                ((levelAlong(middle) < 0.0) == (atLow < 0.0) ? low : high) = middle;
            }
            // Halving has found it as exactly as the level can say. Steps of Newton's
            // method in absolute coordinates could not do better, and far from the
            // origin at a shallow angle they do much worse. One that rounding puts
            // just outside b is at an end, which has been found already.
            const double tb = onB(low);
            if (inside(tb))
                crossings.push_back({i - 1, a.parameter(low), tb});
        }
        // Two crossings stay two even when the sliver between them is thinner than
        // kSamePoint, as for a tangent line pushed just below the top of a circle. Below
        // kStraight, where rounding can decide whether they are there at all, a run of
        // them is one crossing if the side changes, which explains the turns between.
        // If the side does not change, the run is one touch, at the turn between them.
        const auto thin = [&](std::size_t turn) {
            return isNothing(std::abs(levelAlong(stops[turn])), kStraight);
        };
        for (std::size_t first = 0; first < crossings.size();) {
            std::size_t last = first;
            while (last + 1 < crossings.size() &&
                   crossings[last + 1].after == crossings[last].after + 1 &&
                   thin(crossings[last + 1].after))
                ++last;
            if ((last - first) % 2 == 0) {
                const Crossing& kept = crossings[first + (last - first) / 2];
                add(kept.ta, kept.tb, m_a.pointAt(kept.ta));
            }
            first = last + 1;
        }
        const std::vector<Meeting> certain = m_found;
        for (double s : turns) {
            const double ta = a.parameter(s);
            const double tb = onB(s);
            if (inside(tb))
                report({ta, ta, tb, tb, distance(m_a.pointAt(ta), m_b.pointAt(tb)), ta, tb},
                       certain);
        }
    }

    const Segment& m_a;
    const Segment& m_b;
    std::vector<Meeting> m_found;
    std::vector<Shared> m_shared;
    std::vector<Touch> m_touches;
};

} // namespace

double nearestParameter(const Segment& segment, Vec2 p) {
    switch (segment.kind()) {
    case Segment::Kind::Line:
        return nearestOnLine(segment.start(), segment.end(), p);
    case Segment::Kind::Arc:
        return nearestOnArc(segment, p);
    case Segment::Kind::Cubic:
        break;
    }
    return nearestOnCubic(segment, p);
}

std::vector<Meeting> meetings(const Segment& a, const Segment& b) {
    return Search(a, b).run();
}

bool isOnALine(const Segment& cubic) {
    const std::array<Vec2, 3> ways{cubic.control1() - cubic.start(),
                                   cubic.control2() - cubic.start(), cubic.end() - cubic.start()};
    const Vec2 longest = *std::ranges::max_element(ways, {}, [](Vec2 v) { return dot(v, v); });
    const double reach = tol::kSamePoint * length(longest);
    return std::ranges::all_of(
        ways, [&](Vec2 v) { return isNothing(std::abs(cross(longest, v)), reach); });
}

std::optional<Meeting> selfMeeting(const Segment& segment) {
    // On a line rounding would make up a crossing somewhere.
    if (segment.kind() != Segment::Kind::Cubic || isOnALine(segment))
        return std::nullopt;
    // The curve is a t^3 + b t^2 + c t + start. For two parameters with the same point,
    // the difference divided by (s - t) is a (u^2 - v) + b u + c = 0, where u is their
    // sum and v their product. The cross product with a leaves only u.
    const Vec2 c = 3.0 * (segment.control1() - segment.start());
    const Vec2 b = 3.0 * (segment.control2() - segment.control1()) - c;
    const Vec2 a = segment.end() - segment.start() - b - c;
    const double sum = -cross(a, c) / cross(a, b);
    const double product = sum * sum + (dot(a, b) * sum + dot(a, c)) / dot(a, a);
    const double root = std::sqrt(sum * sum - 4.0 * product);
    // Also if one of the divisors was zero.
    if (!std::isfinite(root) || root <= 0.0)
        return std::nullopt;
    double first = std::clamp(0.5 * (sum - root), 0.0, 1.0);
    double second = std::clamp(0.5 * (sum + root), 0.0, 1.0);
    const double worked[]{first, second};
    // Rounding can put the curve's own end just inside it.
    if (first > 0.0 && isSame(segment.pointAt(first), segment.start()) &&
        isNothing(segment.split(first).first.length()))
        first = 0.0;
    if (second < 1.0 && isSame(segment.pointAt(second), segment.end()) &&
        isNothing(segment.split(second).second.length()))
        second = 1.0;
    // An end that stops just short of the curve touches it. The other parameter is then
    // the point nearest to that end.
    const auto nearest = [&](double t, double end) {
        for (int i = 0; i < 4; ++i) {
            const Vec2 speed = segment.derivativeAt(t);
            const double square = dot(speed, speed);
            if (square > 0.0)
                t = std::clamp(t - dot(segment.pointAt(t) - segment.pointAt(end), speed) / square,
                               0.0, 1.0);
        }
        return t;
    };
    if (isExactly(first, 0.0) && second < 1.0)
        second = nearest(second, first);
    else if (isExactly(second, 1.0) && first > 0.0)
        first = nearest(first, second);
    const auto areOne = [&] {
        return first < second && isSame(segment.pointAt(first), segment.pointAt(second));
    };
    if (!areOne()) {
        // It was no end, only near one.
        first = worked[0];
        second = worked[1];
        if (!areOne())
            return std::nullopt;
    }
    Segment loop = segment;
    if (second < 1.0)
        loop = loop.split(second).first;
    if (first > 0.0)
        loop = loop.split(first / second).second;
    if (isNothing(loop.length()))
        return std::nullopt;
    return Meeting{first, second, segment.pointAt(first)};
}

} // namespace hobel::geom
