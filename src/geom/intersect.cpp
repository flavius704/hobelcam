// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"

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
    return distance(p, arc.start()) <= distance(p, arc.end()) ? 0.0 : 1.0;
}

template <std::size_t N> double evaluate(const std::array<double, N>& polynomial, double t) {
    double value = 0.0;
    for (std::size_t i = N; i-- > 0;)
        value = value * t + polynomial[i];
    return value;
}

// Where a polynomial changes sign between 0 and 1, lowest power first. Between two
// neighbouring roots of its derivative it only rises or only falls, so halving
// the range finds every sign change.
template <std::size_t N> std::vector<double> signChanges(const std::array<double, N>& polynomial) {
    std::vector<double> stops{0.0};
    if constexpr (N > 2) {
        std::array<double, N - 1> derivative{};
        for (std::size_t i = 1; i < N; ++i)
            derivative[i - 1] = polynomial[i] * static_cast<double>(i);
        for (double t : signChanges(derivative))
            stops.push_back(t);
    }
    stops.push_back(1.0);
    std::vector<double> found;
    for (std::size_t i = 1; i < stops.size(); ++i) {
        double low = stops[i - 1];
        double high = stops[i];
        const bool rises = evaluate(polynomial, high) > 0.0;
        if ((evaluate(polynomial, low) > 0.0) == rises)
            continue;
        constexpr int kHalvings = 60;
        for (int k = 0; k < kHalvings && low < high; ++k) {
            const double mid = 0.5 * (low + high);
            if (mid == low || mid == high)
                break;
            ((evaluate(polynomial, mid) > 0.0) == rises ? high : low) = mid;
        }
        found.push_back(0.5 * (low + high));
    }
    return found;
}

double nearestOnCubic(const Segment& cubic, Vec2 p) {
    // The connection to the nearest point is square to the curve: the product of
    // B(t) - p and B'(t) is zero there, which is a polynomial of degree five.
    const Vec2 d = cubic.start() - p;
    const Vec2 c = (cubic.control1() - cubic.start()) * 3.0;
    const Vec2 b = (cubic.control2() - cubic.control1()) * 3.0 - c;
    const Vec2 a = cubic.end() - cubic.start() - b - c;
    const std::array<double, 6> slope{dot(d, c),
                                      dot(c, c) + 2.0 * dot(d, b),
                                      3.0 * dot(c, b) + 3.0 * dot(d, a),
                                      2.0 * dot(b, b) + 4.0 * dot(c, a),
                                      5.0 * dot(b, a),
                                      3.0 * dot(a, a)};
    double best = distance(p, cubic.start()) <= distance(p, cubic.end()) ? 0.0 : 1.0;
    double bestDistance = distance(p, cubic.pointAt(best));
    for (double t : signChanges(slope)) {
        const double here = distance(p, cubic.pointAt(t));
        if (here < bestDistance) {
            bestDistance = here;
            best = t;
        }
    }
    return best;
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
        if (std::max(lowB - highA, lowA - highB) > tol::kSamePoint * length(axis))
            return true;
    }
    return false;
}

// True if no direction found in one piece is found in the other. They can then cross
// only once: the line through two crossings would have a direction of both.
bool crossAtMostOnce(const Piece& a, const Piece& b) {
    const Vec2 chordA = a.chord();
    const Vec2 chordB = b.chord();
    const bool left = cross(chordA, chordB) > 0.0;
    for (std::size_t i = 0; i < 3; ++i) {
        const Vec2 sideA = a.hull[i + 1] - a.hull[i];
        if (sideA != Vec2{} && !(dot(sideA, chordA) > 0.0))
            return false;
        for (std::size_t j = 0; j < 3; ++j) {
            const Vec2 sideB = b.hull[j + 1] - b.hull[j];
            if (sideB != Vec2{} && !(dot(sideB, chordB) > 0.0))
                return false;
            if (sideA == Vec2{} || sideB == Vec2{})
                continue;
            const double turn = cross(sideA, sideB);
            if (turn == 0.0 || (turn > 0.0) != left)
                return false;
        }
    }
    return true;
}

// Where the straight lines through both chords cross, as shares of the chords.
std::optional<Vec2> chordsCross(const Piece& a, const Piece& b) {
    const double turn = cross(a.chord(), b.chord());
    if (turn == 0.0)
        return std::nullopt;
    const Vec2 between = b.hull[0] - a.hull[0];
    return Vec2{cross(between, b.chord()) / turn, cross(between, a.chord()) / turn};
}

class Search {
public:
    Search(const Segment& a, const Segment& b) : m_a(a), m_b(b) {}

    std::vector<Meeting> run() {
        if (!nearEachOther())
            return {};
        findEnds();
        findShared();
        for (const Piece& a : firstPieces(m_a)) {
            for (const Piece& b : firstPieces(m_b))
                divide(a, b, 0);
        }
        keepSeparateTouches();
        std::erase_if(m_found, [this](const Meeting& m) { return insideShared(m); });
        std::sort(m_found.begin(), m_found.end(), [](const Meeting& x, const Meeting& y) {
            return x.ta != y.ta ? x.ta < y.ta : x.tb < y.tb;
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
        return gap <= tol::kSamePoint;
    }

    // The same place, not only the same point: a cubic can pass a point twice.
    static bool samePlace(const Segment& s, double t, double u) {
        const Vec2 p = s.pointAt(t);
        return distance(p, s.pointAt(u)) <= tol::kSamePoint &&
               distance(p, s.pointAt(0.5 * (t + u))) <= 2.0 * tol::kSamePoint;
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

    void findEnds() {
        for (double end : {0.0, 1.0}) {
            const Vec2 onA = m_a.pointAt(end);
            const double tb = snapToEnd(m_b, nearestParameter(m_b, onA));
            if (distance(onA, m_b.pointAt(tb)) <= tol::kSamePoint)
                add(end, tb, onA);
            const Vec2 onB = m_b.pointAt(end);
            const double ta = snapToEnd(m_a, nearestParameter(m_a, onB));
            if (distance(onB, m_a.pointAt(ta)) <= tol::kSamePoint)
                add(ta, end, onB);
        }
    }

    // Whether a stays within kSamePoint of b between two places where it does. Curves of
    // these kinds that agree at seven places in between do not leave each other
    // elsewhere by more than a trace.
    bool togetherBetween(double from, double to) const {
        constexpr int kChecks = 8;
        for (int k = 1; k < kChecks; ++k) {
            const Vec2 p = m_a.pointAt(std::lerp(from, to, double(k) / kChecks));
            if (distance(p, m_b.pointAt(nearestParameter(m_b, p))) > tol::kSamePoint)
                return false;
        }
        return true;
    }

    // A shared stretch always starts and stops at an end of one of the segments.
    void findShared() {
        std::vector<Meeting> ends = m_found;
        std::sort(ends.begin(), ends.end(),
                  [](const Meeting& x, const Meeting& y) { return x.ta < y.ta; });
        for (std::size_t i = 1; i < ends.size(); ++i) {
            const Meeting& from = ends[i - 1];
            const Meeting& to = ends[i];
            const bool together =
                !samePlace(m_a, from.ta, to.ta) && togetherBetween(from.ta, to.ta);
            if (together)
                m_shared.push_back(
                    {from.ta, to.ta, std::min(from.tb, to.tb), std::max(from.tb, to.tb)});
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
        const double bendA = a.bend();
        const double bendB = b.bend();
        constexpr int kDeepest = 100;
        if ((bendA <= kStraight && bendB <= kStraight) || depth >= kDeepest) {
            compareStraight(a, b);
            return;
        }
        if (bendA >= bendB) {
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
        // Near a touch every step only halves the distance, hence so many.
        constexpr int kSteps = 40;
        constexpr double kSettled = 1e-15;
        constexpr double kGoodEnough = 1e-9;
        double step = 1.0;
        for (int i = 0; i < kSteps; ++i) {
            const Vec2 gap = m_b.pointAt(tb) - m_a.pointAt(ta);
            const Vec2 alongA = m_a.derivativeAt(ta);
            const Vec2 alongB = m_b.derivativeAt(tb);
            const double turn = cross(alongA, alongB);
            if (turn == 0.0)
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
        if (step > kGoodEnough || distance(m_a.pointAt(ta), m_b.pointAt(tb)) > kStraight)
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
            if (exact && std::abs(exact->x - ta) <= kReach * (a.to - a.from) &&
                std::abs(exact->y - tb) <= kReach * (b.to - b.from) && exact->x >= 0.0 &&
                exact->x <= 1.0 && exact->y >= 0.0 && exact->y <= 1.0)
                add(exact->x, exact->y, m_a.pointAt(exact->x));
            else
                m_touches.push_back({a.from, a.to, b.from, b.to, 0.0, ta, tb});
            return;
        }
        // Straight pieces that do not cross are nearest at an end of one of them.
        Touch touch{a.from, a.to, b.from, b.to, std::numeric_limits<double>::infinity(), 0.0, 0.0};
        const auto consider = [&touch](double gap, double ta, double tb) {
            if (gap < touch.gap) {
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
        if (touch.gap <= tol::kSamePoint + 2.0 * kStraight)
            m_touches.push_back(touch);
    }

    // Moves a touch found on the chords to the curves, by going to the nearest point of
    // the other one in turn. Returns false if they are too far apart after all.
    bool settle(Touch& touch) const {
        constexpr int kRounds = 8;
        for (int i = 0; i < kRounds; ++i) {
            const double tb = nearestParameter(m_b, m_a.pointAt(touch.ta));
            const double ta = nearestParameter(m_a, m_b.pointAt(tb));
            const double gap = distance(m_a.pointAt(ta), m_b.pointAt(tb));
            if (i > 0 && gap >= touch.gap)
                break;
            touch.ta = ta;
            touch.tb = tb;
            touch.gap = gap;
        }
        return touch.gap <= tol::kSamePoint;
    }

    // Neighbouring pieces report the same touch, so only the narrowest place of each
    // group counts. It is not a meeting of its own if the segments stay together from
    // there to a crossing or an end.
    void keepSeparateTouches() {
        std::sort(m_touches.begin(), m_touches.end(),
                  [](const Touch& x, const Touch& y) { return x.fromA < y.fromA; });
        const std::vector<Meeting> certain = m_found;
        std::vector<bool> used(m_touches.size(), false);
        for (std::size_t first = 0; first < m_touches.size(); ++first) {
            if (used[first])
                continue;
            used[first] = true;
            std::vector<std::size_t> group{first};
            for (std::size_t next = 0; next < group.size(); ++next) {
                const Touch here = m_touches[group[next]];
                for (std::size_t i = first; i < m_touches.size(); ++i) {
                    const Touch& other = m_touches[i];
                    if (other.fromA > here.toA)
                        break;
                    if (!used[i] && other.toA >= here.fromA && other.fromB <= here.toB &&
                        other.toB >= here.fromB) {
                        used[i] = true;
                        group.push_back(i);
                    }
                }
            }
            Touch best = m_touches[first];
            for (std::size_t i : group) {
                if (m_touches[i].gap < best.gap)
                    best = m_touches[i];
            }
            if (!settle(best))
                continue;
            const bool explained =
                std::any_of(certain.begin(), certain.end(),
                            [&](const Meeting& m) { return togetherBetween(best.ta, m.ta); });
            if (!explained)
                add(best.ta, best.tb, m_a.pointAt(best.ta));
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

} // namespace hobel::geom
