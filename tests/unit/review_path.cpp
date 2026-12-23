// SPDX-License-Identifier: EUPL-1.2
// Tests by the reviewer of M4-05. The crossings are worked out here with line and
// circle formulas of their own, not with meetings().
#include "geom/path.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel::geom;
using std::numbers::pi;
using R = PathResult;

namespace {

Contour polyline(std::initializer_list<Vec2> points) {
    ContourBuilder build(*points.begin());
    for (auto it = points.begin() + 1; it != points.end(); ++it)
        build.lineTo(*it);
    return *build.open();
}

// An arc round the origin that leaves a slot of this width open on the right.
Contour slotted(double radius, double slot) {
    const double half = std::asin(slot / 2.0 / radius);
    const double sweep = 2.0 * pi - 2.0 * half;
    const Vec2 start{radius * std::cos(half), radius * std::sin(half)};
    return *ContourBuilder(start).arcTo({start.x, -start.y}, std::tan(sweep / 4.0)).open();
}

double cross2(Vec2 a, Vec2 b) {
    return a.x * b.y - a.y * b.x;
}

double dot2(Vec2 a, Vec2 b) {
    return a.x * b.x + a.y * b.y;
}

// Share of the segment's length at p, a point on its line or circle; outside 0 to 1
// if p is not on the segment.
double shareAt(const Segment& s, Vec2 p) {
    if (s.kind() == Segment::Kind::Line) {
        const Vec2 d = s.end() - s.start();
        return dot2(p - s.start(), d) / dot2(d, d);
    }
    const Vec2 a = s.start() - s.centre();
    const Vec2 b = p - s.centre();
    double angle = std::atan2(cross2(a, b), dot2(a, b));
    if (s.sweep() < 0.0)
        angle = -angle;
    if (angle < 0.0)
        angle += 2.0 * pi;
    return angle / std::abs(s.sweep());
}

// Crossing points of the whole lines or circles that two segments lie on.
std::vector<Vec2> carrierCrossings(const Segment& a, const Segment& b) {
    const bool lineA = a.kind() == Segment::Kind::Line;
    const bool lineB = b.kind() == Segment::Kind::Line;
    if (!lineA && lineB)
        return carrierCrossings(b, a);
    if (lineA && lineB) {
        const Vec2 d = a.end() - a.start();
        const Vec2 e = b.end() - b.start();
        const double k = cross2(d, e);
        if (k == 0.0)
            return {};
        return {a.start() + d * (cross2(b.start() - a.start(), e) / k)};
    }
    // The line a, or the common chord of two circles, cut with circle b.
    Vec2 foot;
    Vec2 along;
    const Vec2 c = b.centre();
    if (lineA) {
        const Vec2 d = a.end() - a.start();
        along = d * (1.0 / length(d));
        foot = a.start() + along * dot2(c - a.start(), along);
    } else {
        const Vec2 d = a.centre() - c;
        const double far = length(d);
        const double r = b.radius();
        const double q = a.radius();
        foot = c + d * ((far * far + r * r - q * q) / (2.0 * far * far));
        along = Vec2{-d.y, d.x} * (1.0 / far);
    }
    const double h = b.radius() * b.radius() - dot2(foot - c, foot - c);
    if (h < 0.0)
        return {};
    return {foot + along * std::sqrt(h), foot - along * std::sqrt(h)};
}

// Lengths along the contour at which it crosses the cutters or itself, and a flag if
// one is too near an end of a segment to judge.
struct Crossings {
    std::vector<double> at;
    bool doubtful = false;
};

Crossings crossingsOf(const Contour& target, const std::vector<Contour>& cutters) {
    Crossings result;
    const auto& s = target.segments();
    std::vector<double> before{0.0};
    for (const Segment& one : s)
        before.push_back(before.back() + one.length());
    const auto add = [&](std::size_t i, const Segment& other, bool neighbour, double otherBefore,
                         bool own) {
        for (const Vec2 p : carrierCrossings(s[i], other)) {
            const double u = shareAt(s[i], p);
            const double v = shareAt(other, p);
            if (neighbour && std::min({distance(p, s[i].start()), distance(p, s[i].end())}) < 1e-4)
                continue;
            constexpr double kEdge = 1e-4;
            if (u < -kEdge || u > 1.0 + kEdge || v < -kEdge || v > 1.0 + kEdge)
                continue;
            if (u < kEdge || u > 1.0 - kEdge || v < kEdge || v > 1.0 - kEdge) {
                result.doubtful = true;
                continue;
            }
            result.at.push_back(before[i] + u * s[i].length());
            if (own)
                result.at.push_back(otherBefore + v * other.length());
        }
    };
    for (std::size_t i = 0; i < s.size(); ++i) {
        for (const Contour& cutter : cutters)
            for (const Segment& other : cutter.segments())
                add(i, other, false, 0.0, false);
        for (std::size_t j = i + 1; j < s.size(); ++j)
            add(i, s[j], j == i + 1 || (target.closed() && i == 0 && j + 1 == s.size()), before[j],
                true);
    }
    std::sort(result.at.begin(), result.at.end());
    return result;
}

double distanceTo(const Contour& contour, Vec2 p) {
    const ContourPlace place = nearestPlace(contour, p);
    return distance(contour.segments()[place.segment].pointAt(place.t), p);
}

double farthestFrom(const Contour& piece, const Contour& original) {
    double worst = 0.0;
    for (const Segment& s : piece.segments())
        for (int k = 0; k <= 16; ++k)
            worst = std::max(worst, distanceTo(original, s.pointAt(k / 16.0)));
    return worst;
}

class Random {
public:
    explicit Random(unsigned seed) : m_engine(seed) {}
    double in(double low, double high) {
        return low + (high - low) * (static_cast<double>(m_engine()) / 4294967296.0);
    }
    std::size_t below(std::size_t n) { return m_engine() % n; }

    Contour contour(std::size_t n, bool closed, double bulge, bool cubics, Vec2 offset = {}) {
        const auto point = [&] { return offset + Vec2{in(-10, 10), in(-10, 10)}; };
        ContourBuilder build(point());
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t kind = below(cubics ? 3 : 2);
            if (kind == 0)
                build.lineTo(point());
            else if (kind == 1)
                build.arcTo(point(), in(-bulge, bulge));
            else
                build.cubicTo(point(), point(), point());
        }
        return closed ? *build.close() : *build.open();
    }

private:
    std::mt19937 m_engine;
};

} // namespace

class ReviewPath : public QObject {
    Q_OBJECT

private slots:
    // The pieces lie on the original, keep its length, and follow each other. Also
    // 1e6 mm from the origin.
    void splitKeepsTheShape() {
        Random random(101);
        for (int round = 0; round < 300; ++round) {
            const double far = round % 3 == 0 ? 1e6 : 0.0;
            const bool closed = random.below(2) == 0;
            const Contour c =
                random.contour(1 + random.below(5), closed, 3.0, true, Vec2{far, -far});
            std::vector<ContourPlace> places;
            for (std::size_t k = 0; k < 5; ++k)
                places.push_back({random.below(c.segments().size()), random.in(0, 1)});
            // One nearly repeated, and one at a vertex.
            places.push_back({places[0].segment, std::min(1.0, places[0].t + 1e-12)});
            places.push_back({places[1].segment, 1.0});
            const PathOutcome out = split(c, places);
            QCOMPARE(out.result, R::Done);
            double total = 0.0;
            for (std::size_t k = 0; k < out.contours.size(); ++k) {
                const Contour& piece = out.contours[k];
                QVERIFY(!piece.closed());
                total += piece.length();
                QVERIFY(farthestFrom(piece, c) < 1e-6);
                if (k > 0)
                    QVERIFY(distance(out.contours[k - 1].end(), piece.start()) < 1e-9);
            }
            QVERIFY(std::abs(total - c.length()) < 1e-5);
            if (closed)
                QVERIFY(distance(out.contours.back().end(), out.contours.front().start()) < 1e-9);
        }
    }

    // Done when: "ends that match exactly".
    void splitPiecesShareTheirEndsExactly() {
        Random random(103);
        int differing = 0;
        for (int round = 0; round < 300; ++round) {
            const Contour c = random.contour(1, false, 1.0, true);
            const PathOutcome out =
                split(c, {{0, random.in(0.1, 0.4)}, {0, random.in(0.5, 0.6)}, {0, 0.8}});
            for (std::size_t k = 1; k < out.contours.size(); ++k)
                differing += out.contours[k - 1].end() != out.contours[k].start();
        }
        QEXPECT_FAIL("", "a middle piece is cut twice, so its start is rounded differently",
                     Continue);
        QCOMPARE(differing, 0);
    }

    // Cuts on both sides of the closing point and just outside kSamePoint of it.
    void splitAroundTheClosingPoint() {
        const Contour square =
            *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).lineTo({0, 10}).close();
        const PathOutcome out = split(square, {{0, 1.5e-7}, {3, 1.0 - 1.5e-7}});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{2});
        QVERIFY(std::abs(out.contours[0].length() - 39.999997) < 1e-9);
        QVERIFY(std::abs(out.contours[1].length() - 3e-6) < 1e-9);
        // Within kSamePoint of it on both sides: one cut, at the vertex.
        const PathOutcome one = split(square, {{0, 0.5e-7}, {3, 1.0 - 0.5e-7}, {0, 0.0}});
        QCOMPARE(one.contours.size(), std::size_t{1});
        QCOMPARE(one.contours[0].segments(), square.segments());
    }

    // The two places of a crossing are two cuts: a figure of eight falls into its
    // two loops.
    void splitAtASelfCrossing() {
        const Contour eight =
            *ContourBuilder({0, 0}).lineTo({10, 10}).lineTo({10, 0}).lineTo({0, 10}).close();
        const PathOutcome out = split(eight, {{0, 0.5}, {2, 0.5}});
        QCOMPARE(out.contours.size(), std::size_t{2});
        const double loop = 10.0 + 10.0 * std::numbers::sqrt2;
        QVERIFY(std::abs(out.contours[0].length() - loop) < 1e-9);
        QVERIFY(std::abs(out.contours[1].length() - loop) < 1e-9);
    }

    // The end of a drop drawn as one cubic is not its start, though both are one
    // point. Cutting at the end must keep the drop with the first piece.
    void splitAtTheEndOfADrop() {
        const Contour path = *ContourBuilder({0, 0})
                                  .lineTo({10, 0})
                                  .cubicTo({30, 20}, {30, -20}, {10, 0})
                                  .lineTo({10, -10})
                                  .open();
        const PathOutcome next = split(path, {{2, 0.0}});
        QCOMPARE(next.contours[0].segments().size(), std::size_t{2});
        const PathOutcome end = split(path, {{1, 1.0}});
        QCOMPARE(end.contours.size(), std::size_t{2});
        QEXPECT_FAIL("", "position() takes the end for the start and cuts before the drop",
                     Continue);
        QCOMPARE(end.contours[0].segments().size(), std::size_t{2});
    }

    // A cubic that runs through its own start again at t = 0.7: p3 is worked out so
    // that the curve is at (0, 0) there.
    void splitWhereACubicComesBackToItsStart() {
        const double t = 0.7;
        const Vec2 p1{20, 10};
        const Vec2 p2{-5, 25};
        const Vec2 p3 =
            (p1 * (3 * (1 - t) * (1 - t) * t) + p2 * (3 * (1 - t) * t * t)) * (-1.0 / (t * t * t));
        const Contour loop = *ContourBuilder({0, 0}).cubicTo(p1, p2, p3).open();
        QVERIFY(length(loop.segments()[0].pointAt(t)) < 1e-9);
        const PathOutcome out = split(loop, {{0, t}});
        QEXPECT_FAIL("", "the place is taken for the start, 25 mm of curve away", Continue);
        QCOMPARE(out.result, R::Done);
        // The same in trim, with a line leading in. The cutter crosses the curve at
        // (0, 0) both times, so a point on the loop takes off the loop only.
        const Contour path = *ContourBuilder({-10, 0}).lineTo({0, 0}).cubicTo(p1, p2, p3).open();
        const PathOutcome rest =
            trim(path, {polyline({{-1, 1}, {1, -1}})}, loop.segments()[0].pointAt(0.4));
        QCOMPARE(rest.result, R::Done);
        QEXPECT_FAIL("", "the 38 mm of curve after the loop are removed as well", Continue);
        QCOMPARE(rest.contours.size(), std::size_t{2});
    }

    void trimAgainstTheOracle() {
        Random random(107);
        int done = 0;
        for (int round = 0; round < 1200; ++round) {
            const bool closed = random.below(2) == 0;
            const double far = round % 4 == 0 ? 1e6 : 0.0;
            const Vec2 offset{far, far};
            const Contour target = random.contour(2 + random.below(4), closed, 2.0, false, offset);
            const std::vector<Contour> cutters{random.contour(2, false, 2.0, false, offset),
                                               random.contour(1, false, 0.5, false, offset)};
            const Crossings crossings = crossingsOf(target, cutters);
            const std::size_t segment = random.below(target.segments().size());
            const double t = random.in(0.01, 0.99);
            const Vec2 point = target.segments()[segment].pointAt(t);
            double at = t * target.segments()[segment].length();
            for (std::size_t i = 0; i < segment; ++i)
                at += target.segments()[i].length();
            const bool atOne = std::any_of(crossings.at.begin(), crossings.at.end(),
                                           [&](double c) { return std::abs(c - at) < 1e-3; });
            if (crossings.doubtful || atOne)
                continue;
            const PathOutcome out = trim(target, cutters, point);
            if (crossings.at.empty()) {
                QCOMPARE(out.result, R::NoIntersection);
                continue;
            }
            if (closed && crossings.at.size() == 1) {
                QCOMPARE(out.result, R::WouldVanish);
                continue;
            }
            const auto after = std::upper_bound(crossings.at.begin(), crossings.at.end(), at);
            const double total = target.length();
            std::vector<double> left;
            if (closed) {
                const double next =
                    after == crossings.at.end() ? crossings.at.front() + total : *after;
                const double previous =
                    after == crossings.at.begin() ? crossings.at.back() - total : *(after - 1);
                left = {total - (next - previous)};
            } else {
                if (after != crossings.at.begin())
                    left.push_back(*(after - 1));
                if (after != crossings.at.end())
                    left.push_back(total - *after);
            }
            QCOMPARE(out.result, R::Done);
            QCOMPARE(out.contours.size(), left.size());
            for (std::size_t k = 0; k < left.size(); ++k) {
                QVERIFY(std::abs(out.contours[k].length() - left[k]) < 1e-4);
                QVERIFY(farthestFrom(out.contours[k], target) < 1e-6);
                QVERIFY(distanceTo(out.contours[k], point) > 0.0);
            }
            ++done;
        }
        QVERIFY(done > 400);
    }

    // path.h: "or crosses or touches itself". This cubic crosses itself on x = 5,
    // so its loop can be trimmed off.
    void trimTheLoopOfOneCubic() {
        const Contour loop = *ContourBuilder({0, 0}).cubicTo({30, 20}, {-20, 20}, {10, 0}).open();
        const PathOutcome out = trim(loop, {}, {5, 15});
        QEXPECT_FAIL("", "a cubic's crossing with itself is not looked for, nor said so in path.h",
                     Continue);
        QCOMPARE(out.result, R::Done);
    }

    void extendAgainstTheOracle() {
        Random random(109);
        int done = 0;
        int refused = 0;
        for (int round = 0; round < 1200; ++round) {
            const double far = round % 4 == 0 ? 1e6 : 0.0;
            const Vec2 offset{-far, far};
            const Contour path = random.contour(1, false, 4.0, false, offset);
            const Segment last = path.segments().front();
            const std::vector<Contour> walls{random.contour(1, false, 0.0, false, offset),
                                             random.contour(1, false, 1.5, false, offset)};
            // How far on, as a share of the segment, each wall is met.
            const bool line = last.kind() == Segment::Kind::Line;
            const double limit = line ? 1e300 : 2.0 * pi / std::abs(last.sweep());
            double first = limit;
            bool doubtful = false;
            for (const Contour& wall : walls) {
                const Segment& w = wall.segments().front();
                for (const Vec2 p : carrierCrossings(last, w)) {
                    const double u = shareAt(last, p);
                    const double v = shareAt(w, p);
                    if (v < -1e-4 || v > 1.0 + 1e-4 || u < 1.0 - 1e-4)
                        continue;
                    doubtful = doubtful || v < 1e-4 || v > 1.0 - 1e-4 || u < 1.0 + 1e-4 ||
                               u > limit - 1e-4;
                    first = std::min(first, u);
                }
            }
            if (doubtful)
                continue;
            const PathOutcome out = extend(path, ContourEnd::End, walls);
            const PathOutcome start = extend(path.reversed(), ContourEnd::Start, walls);
            QCOMPARE(start.result, out.result);
            if (first == limit) {
                QCOMPARE(out.result, R::NoBoundary);
                ++refused;
                continue;
            }
            QCOMPARE(out.result, R::Done);
            QCOMPARE(start.contours[0].reversed(), out.contours[0]);
            const Segment& longer = out.contours[0].segments().front();
            QCOMPARE(longer.kind(), last.kind());
            QCOMPARE(longer.start(), last.start());
            QVERIFY(std::abs(longer.length() - first * last.length()) < 1e-5);
            QVERIFY(farthestFrom(path, out.contours[0]) < 1e-6);
            ++done;
        }
        QVERIFY(done > 200);
        QVERIFY(refused > 80);
    }

    // Closing a gap may move the shape by about half of it, never more than the gap.
    void joinStaysWithinTheGap() {
        Random random(113);
        constexpr double kGap = 0.01;
        for (int round = 0; round < 250; ++round) {
            const Contour a = random.contour(1 + random.below(3), false, 1.0, true);
            const double angle = random.in(0, 2 * pi);
            const Vec2 shift = Vec2{std::cos(angle), std::sin(angle)} * random.in(0.0, 0.99 * kGap);
            const Contour b = *ContourBuilder(a.end() + shift)
                                   .arcTo({random.in(20, 30), random.in(20, 30)}, random.in(-1, 1))
                                   .open();
            const JoinOutcome out = join({a, b.reversed()}, kGap);
            QCOMPARE(out.contours.size(), std::size_t{1});
            QCOMPARE(out.sources[0], (std::vector<std::size_t>{0, 1}));
            for (const Contour& original : {a, b})
                QVERIFY(farthestFrom(original, out.contours[0]) < kGap);
        }
    }

    // Just inside and just outside the gap, in every direction.
    void joinKeepsToTheGap() {
        const Contour a = polyline({{-10, 0}, {0, 0}});
        for (int k = 0; k < 16; ++k) {
            const Vec2 way = rotated(Vec2{1, 0}, k * pi / 8.0);
            for (const double share : {0.999, 1.001}) {
                const Vec2 from = way * (share * tol::kJoinGap);
                const Contour b = polyline({from, from + Vec2{3, 20}});
                const std::size_t expected = share < 1.0 ? 1 : 2;
                QCOMPARE(join({a, b}, tol::kJoinGap).contours.size(), expected);
                QCOMPARE(join({b, a}, tol::kJoinGap).contours.size(), expected);
            }
        }
    }

    // A circle of radius 50 with a slot of 2 mm, and a line 0.009 mm from its end. The
    // arc keeps its bulge while its short chord grows, so the whole circle grows.
    void joinKeepsTheRadiusOfALongArc() {
        const Contour arc = slotted(50.0, 2.0);
        const Vec2 end = arc.end();
        const Contour leg = polyline({end + Vec2{0, 0.009}, end + Vec2{100, 0.009}});
        const JoinOutcome out = join({arc, leg}, tol::kJoinGap);
        QCOMPARE(out.contours.size(), std::size_t{1});
        double worst = 0.0;
        for (int k = 0; k <= 256; ++k) {
            const Vec2 p = arc.segments()[0].pointAt(k / 256.0);
            worst = std::max(worst, distanceTo(out.contours[0], p));
        }
        QEXPECT_FAIL("", "0.22 mm off with a gap of 0.01 mm", Continue);
        QVERIFY(worst < tol::kJoinGap);
    }

    // The same without any gap to close: ends 0.9e-6 apart are snapped together.
    void snappingKeepsTheRadiusOfALongArc() {
        const Contour arc = slotted(50.0, 1e-4);
        const Contour leg = polyline({{100, 0}, arc.start() + Vec2{0, -0.9e-6}});
        const JoinOutcome out = join({leg, arc}, 0.0);
        QCOMPARE(out.contours.size(), std::size_t{1});
        double worst = 0.0;
        for (int k = 0; k <= 256; ++k) {
            const Vec2 p = arc.segments()[0].pointAt(k / 256.0);
            worst = std::max(worst, distanceTo(out.contours[0], p));
        }
        QEXPECT_FAIL("", "0.9 mm off after a snap of 1e-6 mm", Continue);
        QVERIFY(worst < tol::kJoinGap);
    }

    // A line shorter than the gap is no loop. It must not become a closed contour
    // without area, and here it is the link between two longer lines.
    void joinDoesNotCloseATinyLineOntoItself() {
        const Contour tiny = polyline({{10.008, 0}, {10.013, 0}});
        const JoinOutcome alone = join({tiny}, tol::kJoinGap);
        QEXPECT_FAIL("", "its own two ends are within the gap, so it is closed", Continue);
        QVERIFY(!alone.contours[0].closed());
        const JoinOutcome chain = join(
            {polyline({{0, 0}, {10, 0}}), tiny, polyline({{10.021, 0}, {20, 0}})}, tol::kJoinGap);
        QEXPECT_FAIL("", "the tiny line closes and the chain falls apart", Continue);
        QCOMPARE(chain.contours.size(), std::size_t{1});
    }

    // The input order must not decide which ends are joined. A grid of points with a
    // few ends near each, at random distances.
    void joinDoesNotDependOnTheOrder() {
        Random random(127);
        for (int round = 0; round < 200; ++round) {
            std::vector<Contour> inputs;
            const auto end = [&] {
                return Vec2{10.0 * static_cast<double>(random.below(3)) + random.in(-0.004, 0.004),
                            10.0 * static_cast<double>(random.below(3)) + random.in(-0.004, 0.004)};
            };
            for (int k = 0; k < 8; ++k) {
                const Vec2 a = end();
                const Vec2 middle{random.in(40, 50), random.in(40, 50)};
                inputs.push_back(*ContourBuilder(a).lineTo(middle).lineTo(end()).open());
            }
            std::vector<std::size_t> order{0, 1, 2, 3, 4, 5, 6, 7};
            const auto groups = [&] {
                std::vector<Contour> shuffled;
                for (const std::size_t i : order)
                    shuffled.push_back(random.below(2) ? inputs[i] : inputs[i].reversed());
                const JoinOutcome out = join(shuffled, tol::kJoinGap);
                std::vector<std::pair<std::vector<std::size_t>, bool>> result;
                std::size_t seen = 0;
                for (std::size_t k = 0; k < out.contours.size(); ++k) {
                    std::vector<std::size_t> members;
                    for (const std::size_t i : out.sources[k])
                        members.push_back(order[i]);
                    seen += members.size();
                    std::sort(members.begin(), members.end());
                    result.emplace_back(members, out.contours[k].closed());
                }
                std::sort(result.begin(), result.end());
                return seen == inputs.size() ? result : decltype(result){};
            };
            const auto expected = groups();
            QVERIFY(!expected.empty());
            for (int k = 0; k < 5; ++k) {
                for (std::size_t i = order.size() - 1; i > 0; --i)
                    std::swap(order[i], order[random.below(i + 1)]);
                QCOMPARE(groups(), expected);
            }
        }
    }

    // What is joined once stays as it is, except where chains newly come together.
    void joinAndCloseAreSettled() {
        const Contour a = polyline({{0, 0}, {10, 0}});
        const Contour b = polyline({{10.004, 0}, {10, 10}});
        const JoinOutcome once = join({a, b}, tol::kJoinGap);
        const JoinOutcome twice = join(once.contours, tol::kJoinGap);
        QCOMPARE(twice.contours, once.contours);
        const PathOutcome ring = close(once.contours[0], tol::kJoinGap);
        QCOMPARE(ring.result, R::Done);
        QCOMPARE(join(ring.contours, tol::kJoinGap).contours, ring.contours);
        QCOMPARE(close(ring.contours[0], tol::kJoinGap).result, R::Closed);
    }
};

HOBEL_TEST_MAIN(ReviewPath)
#include "review_path.moc"
