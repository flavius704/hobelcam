// SPDX-License-Identifier: EUPL-1.2
// Tests by the reviewer of M4-05. The crossings are worked out here with line and
// circle formulas of their own, not with meetings().
#include "geom/intersect.h"
#include "geom/path.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <tuple>
#include <utility>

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
        QCOMPARE(out.result, R::Done);
        // The same in trim, with a line leading in. The cutter crosses the curve at
        // (0, 0) both times, so a point on the loop takes off the loop only.
        const Contour path = *ContourBuilder({-10, 0}).lineTo({0, 0}).cubicTo(p1, p2, p3).open();
        const PathOutcome rest =
            trim(path, {polyline({{-1, 1}, {1, -1}})}, loop.segments()[0].pointAt(0.4));
        QCOMPARE(rest.result, R::Done);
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
        QCOMPARE(out.result, R::Done);
    }

    // Beside the loop of a cubic, the crossing bounds the piece on either side.
    void trimTheTailsOfOneCubic() {
        const Contour loop = *ContourBuilder({0, 0}).cubicTo({30, 20}, {-20, 20}, {10, 0}).open();
        const Segment& s = loop.segments().front();
        const auto crossing = selfMeeting(s);
        QVERIFY(crossing);
        const PathOutcome first = trim(loop, {}, s.pointAt(crossing->ta / 2.0));
        const PathOutcome last = trim(loop, {}, s.pointAt((1.0 + crossing->tb) / 2.0));
        QCOMPARE(first.result, R::Done);
        QCOMPARE(last.result, R::Done);
        QCOMPARE(first.contours.size(), 1U);
        QCOMPARE(last.contours.size(), 1U);
        QVERIFY(std::abs(first.contours[0].length() - s.split(crossing->ta).second.length()) <
                1e-5);
        QVERIFY(std::abs(last.contours[0].length() - s.split(crossing->tb).first.length()) < 1e-5);
    }

    // A closed contour that is one cubic does not meet itself where it closes, wherever
    // it lies. The same drop drawn as two cubics is trimmed alike.
    void trimClosedDrops() {
        Random random(131);
        const auto left = [](const PathOutcome& out) {
            double sum = 0.0;
            for (const Contour& c : out.contours)
                sum += c.length();
            return sum;
        };
        int misread = 0;
        int different = 0;
        int trimmed = 0;
        for (int round = 0; round < 500; ++round) {
            const auto point = [&] { return Vec2{random.in(-50, 50), random.in(-50, 50)}; };
            const Vec2 start = point();
            const Segment drop = Segment::cubic(start, point(), point(), start);
            const auto [first, second] = drop.split(0.5);
            const Contour one = *Contour::fromSegments({drop}, true);
            const Contour two = *Contour::fromSegments({first, second}, true);
            misread += trim(one, {}, drop.pointAt(0.5)).result != R::NoIntersection;

            const std::vector<Contour> cutters{polyline({point(), point()}),
                                               polyline({point(), point()})};
            const Vec2 near = drop.pointAt(random.in(0, 1));
            const PathOutcome a = trim(one, cutters, near);
            const PathOutcome b = trim(two, cutters, near);
            different += a.result != b.result || std::abs(left(a) - left(b)) > 1e-4;
            trimmed += b.result == R::Done;
        }
        QVERIFY(trimmed > 50);
        QCOMPARE(misread, 0);
        QCOMPARE(different, 0);
    }

    // intersect.h: "Not reported ... if the whole cubic lies on a line".
    void selfMeetingLeavesFoldedLinesAlone() {
        Random random(137);
        int reported = 0;
        for (int round = 0; round < 500; ++round) {
            const Vec2 start{random.in(-50, 50), random.in(-50, 50)};
            const Vec2 way{random.in(-1, 1), random.in(-1, 1)};
            const auto on = [&] { return start + way * random.in(-50, 50); };
            const Vec2 control1 = on();
            const Vec2 control2 = on();
            reported += selfMeeting(Segment::cubic(start, control1, control2, on())).has_value();
        }
        QCOMPARE(reported, 0);
    }

    // Cubics made to pass one point at two chosen parameters, also at their ends and with
    // small loops: from a (u^2 - v) + b u + c = 0 with u the sum, v the product.
    void selfMeetingFindsKnownCrossings() {
        Random random(139);
        for (int round = 0; round < 5000; ++round) {
            const double far = round % 2 ? 1e6 : 0.0;
            double first = random.in(0, 0.9);
            double second = random.in(first + 0.001, 1.0);
            if (round % 5 == 0)
                first = 0.0;
            if (round % 5 == 1)
                second = 1.0;
            const auto vector = [&] { return Vec2{random.in(-50, 50), random.in(-50, 50)}; };
            const Vec2 a = vector();
            const Vec2 b = vector();
            const double u = first + second;
            const Vec2 c = (a * (u * u - first * second) + b * u) * -1.0;
            const Vec2 start = vector() + Vec2{far, -far};
            const Vec2 control1 = start + c * (1.0 / 3.0);
            const Vec2 control2 = control1 + (b + c) * (1.0 / 3.0);
            const Segment s = Segment::cubic(start, control1, control2, start + a + b + c);
            const double loop = second < 1.0 ? s.split(second).first.length() : s.length();
            const double before = first > 0.0 ? s.split(first).first.length() : 0.0;
            if (loop - before < 1e-5)
                continue;
            const auto found = selfMeeting(s);
            QVERIFY(found);
            QVERIFY(distance(s.pointAt(found->ta), s.pointAt(first)) < 1e-4);
            QVERIFY(distance(s.pointAt(found->tb), s.pointAt(second)) < 1e-4);
        }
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

    // Arcs of any size and any slot, with a line at each end and gaps up to 1 mm: the
    // result stays within the gap of the inputs, and the inputs within it of the result.
    void joinStaysWithinTheGapOnLongArcs() {
        Random random(149);
        int chains = 0;
        for (int round = 0; round < 600; ++round) {
            const double gap = std::pow(10.0, random.in(-4, 0));
            const double radius = std::pow(10.0, random.in(-1, 3));
            const double sweep = 2.0 * pi - std::pow(10.0, random.in(-6, 0.7));
            const Vec2 centre = round % 4 == 0 ? Vec2{1e6, 1e6} : Vec2{};
            const Vec2 out = rotated(Vec2{radius, 0}, random.in(0, 2.0 * pi));
            const Contour arc = *ContourBuilder(centre + out)
                                     .arcTo(centre + rotated(out, sweep), std::tan(sweep / 4.0))
                                     .open();
            const auto leg = [&](Vec2 end) {
                const Vec2 aside = rotated(Vec2{random.in(0, 0.99) * gap, 0}, random.in(0, 7));
                return polyline(
                    {end + aside, end + rotated(Vec2{5.0 * radius + 10.0, 0}, random.in(0, 7))});
            };
            const std::vector<Contour> inputs{leg(arc.start()), round % 2 ? arc : arc.reversed(),
                                              leg(arc.end())};
            const JoinOutcome joined = join(inputs, gap);
            chains += joined.contours.size() == 1;
            const auto within = [&](const std::vector<Contour>& these,
                                    const std::vector<Contour>& those) {
                for (const Contour& c : these)
                    for (const Segment& s : c.segments())
                        for (int k = 0; k <= 16; ++k) {
                            double nearest = std::numeric_limits<double>::infinity();
                            for (const Contour& other : those)
                                nearest = std::min(nearest, distanceTo(other, s.pointAt(k / 16.0)));
                            if (nearest > gap)
                                return false;
                        }
                return true;
            };
            QVERIFY(within(inputs, joined.contours));
            QVERIFY(within(joined.contours, inputs));
        }
        QVERIFY(chains > 200);
    }

    // A long arc at the place where the chain closes, first or last in it.
    void joinClosesOverALongArc() {
        const double bulge = 3.0;
        const Contour arc = *ContourBuilder({0, 0}).arcTo({10, 0}, bulge).open();
        const Contour lid = polyline({{10.006, 0}, {-0.006, 0}});
        for (const Contour& a : {arc, arc.reversed()})
            for (const Contour& b : {lid, lid.reversed()})
                for (const auto& inputs : {std::vector{a, b}, std::vector{b, a}}) {
                    const JoinOutcome joined = join(inputs, 0.01);
                    QCOMPARE(joined.contours.size(), 1U);
                    QVERIFY(joined.contours[0].closed());
                    for (int k = 0; k <= 64; ++k)
                        QVERIFY(distanceTo(joined.contours[0],
                                           arc.segments()[0].pointAt(k / 64.0)) < 0.01);
                    for (const Segment& s : joined.contours[0].segments())
                        for (int k = 0; k <= 16; ++k)
                            QVERIFY(std::min(distanceTo(arc, s.pointAt(k / 16.0)),
                                             distanceTo(lid, s.pointAt(k / 16.0))) < 0.01);
                }
    }

    // The same with one contour, whose long arc has not been cut by a join before.
    void closeOverALongArc() {
        const Contour open = *ContourBuilder({10.006, 0}).lineTo({0, 0}).arcTo({10, 0}, 3.0).open();
        for (const Contour& c : {open, open.reversed()}) {
            const PathOutcome out = close(c, 0.01);
            QCOMPARE(out.result, R::Done);
            QVERIFY(out.contours[0].closed());
            QVERIFY(std::abs(out.contours[0].length() - open.length()) < 0.05);
            for (const Segment& s : open.segments())
                for (int k = 0; k <= 64; ++k)
                    QVERIFY(distanceTo(out.contours[0], s.pointAt(k / 64.0)) < 0.01);
        }
    }

    // Below kSamePoint the ends of a line are one point whatever the gap is.
    void joinWithoutAGapLeavesASpeckOpen() {
        const JoinOutcome joined = join({polyline({{0, 0}, {0.5 * tol::kSamePoint, 0}})}, 0.0);
        QCOMPARE(joined.contours.size(), 1U);
        QVERIFY(!joined.contours[0].closed());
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
        QVERIFY(worst < tol::kJoinGap);
    }

    // A line shorter than the gap is no loop. It must not become a closed contour
    // without area. Between two longer lines, its own ends are near each other too, so nobody can
    // say which belong together: they stay apart, and the place is named.
    void joinDoesNotCloseATinyLineOntoItself() {
        const Contour tiny = polyline({{10.008, 0}, {10.013, 0}});
        const JoinOutcome alone = join({tiny}, tol::kJoinGap);
        QVERIFY(!alone.contours[0].closed());
        const std::vector<Contour> inputs{polyline({{0, 0}, {10, 0}}), tiny,
                                          polyline({{10.021, 0}, {20, 0}})};
        const JoinOutcome chain = join(inputs, tol::kJoinGap);
        QCOMPARE(chain.contours, inputs);
        QVERIFY(!chain.crowded.empty());
    }

    // The input order must not decide which ends are joined. A grid of points with a
    // few ends near each, at random distances.
    void joinDoesNotDependOnTheOrder() {
        Random random(127);
        std::size_t joined = 0;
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
            joined += inputs.size() - expected.size();
            for (int k = 0; k < 5; ++k) {
                for (std::size_t i = order.size() - 1; i > 0; --i)
                    std::swap(order[i], order[random.below(i + 1)]);
                QCOMPARE(groups(), expected);
            }
        }
        // Most places have more or fewer than two ends. It must not be all of them.
        QVERIFY(joined > 200);
    }

    // Three ends near each other stay apart in any order, also where two of them are nearer or
    // where the pairs are equally far.
    void joinLeavesThreeEndsApartInAnyOrder() {
        const Contour left = polyline({{-1, 0}, {0, 0}});
        for (const auto& [b, c] :
             {std::pair{polyline({{0.003, 0}, {1, 0}}), polyline({{0, 0.002}, {0, 1}})},
              {polyline({{0.002, 0.001}, {1, 0}}), polyline({{0.002, -0.001}, {1, -1}})}}) {
            const std::vector<Contour> inputs{left, b, c};
            std::vector<std::size_t> order{0, 1, 2};
            do {
                for (unsigned turned = 0; turned < 8; ++turned) {
                    std::vector<Contour> shuffled;
                    for (const std::size_t i : order)
                        shuffled.push_back(turned >> i & 1U ? inputs[i].reversed() : inputs[i]);
                    const JoinOutcome out = join(shuffled, tol::kJoinGap);
                    QCOMPARE(out.contours, shuffled);
                    QCOMPARE(out.crowded.size(), std::size_t{1});
                }
            } while (std::next_permutation(order.begin(), order.end()));
        }
    }

    // Of two pairs at the same distance the left one, then the lower one, however they are given.
    void nearestOfTwoTiesInAnyOrder() {
        for (const auto& [a, b, at] :
             {std::tuple{polyline({{0, 0}, {10, 0}}), polyline({{0, 5}, {10, 5}}), Vec2{0, 2.5}},
              std::tuple{polyline({{0, 0}, {0, 10}}), polyline({{5, 0}, {5, 10}}), Vec2{2.5, 0}}})
            for (const Contour& one : {a, a.reversed()})
                for (const Contour& other : {b, b.reversed()})
                    for (const bool swapped : {false, true}) {
                        const JoinOutcome out =
                            join(swapped ? std::vector{other, one} : std::vector{one, other}, 0.0,
                                 JoinRule::NearestOfTwo);
                        QCOMPARE(out.contours.size(), std::size_t{1});
                        QCOMPARE(out.contours[0].segments().size(), std::size_t{2});
                        QVERIFY(distance(out.contours[0].segments()[0].end(), at) < 1e-9);
                    }
    }

    // The middle of the gap is where the short first piece ends, so moving would leave nothing of
    // it. That can happen to a pair that nothing else is near, too.
    void onlyPairsBridgesWhenMovingWouldCollapse() {
        const Contour a = polyline({{-1, 0}, {0, 0}});
        const Contour b = polyline({{0.004, 0}, {0.002, 0}, {0.002, 1}});
        const JoinOutcome out = join({a, b}, tol::kJoinGap);
        QCOMPARE(out.contours.size(), std::size_t{1});
        QCOMPARE(out.contours[0].segments().size(), std::size_t{4});
        QCOMPARE(out.contours[0].segments()[1], Segment::line({0, 0}, {0.004, 0}));
    }

    // The circle through (0, 0) and (c, 0) that rises h between them has the equation
    // x² + y² - c x - k y = 0, which gives the height at any x without its centre.
    void extendFlatArcsAgainstTheEquation() {
        const double c = 100.0;
        for (const double h : {3e-9, 1e-8, 1e-6, 1e-4, 1e-2, 1.0, 20.0})
            for (const double on : {5e-6, 0.5, 20.0, 300.0, 2e5}) {
                const double k = (c * c / 4.0 - h * h) / h;
                const double x = c + on;
                const double q = x * (x - c);
                if (k * k < 4.5 * q)
                    continue; // The circle does not get there, or runs along the wall.
                const double y = 2.0 * q / (k + std::sqrt(k * k - 4.0 * q));
                for (const double side : {1.0, -1.0}) {
                    const Contour arc =
                        *ContourBuilder({0, 0}).arcTo({c, 0}, side * 2.0 * h / c).open();
                    const double tall = 2.0 * y + 10.0;
                    for (const bool atStart : {false, true}) {
                        // Beyond the start it is the same, the other way round.
                        const double wallAt = atStart ? c - x : x;
                        const Contour wall = polyline({{wallAt, -tall}, {wallAt, tall}});
                        const PathOutcome out =
                            extend(arc, atStart ? ContourEnd::Start : ContourEnd::End, {wall});
                        QCOMPARE(out.result, R::Done);
                        const Contour& longer = out.contours[0];
                        const Vec2 met = atStart ? longer.start() : longer.end();
                        QVERIFY(distance(met, {wallAt, side * y}) < 1e-8 * std::max(1.0, x / 1e3));
                        QCOMPARE(atStart ? longer.end() : longer.start(),
                                 atStart ? arc.end() : arc.start());
                        const double radius = std::hypot(c, k) / 2.0;
                        QVERIFY(std::abs(longer.segments()[0].radius() / radius - 1.0) < 1e-6);
                    }
                }
            }
    }

    // The same with the wall behind the other end, where the arc comes to all round the circle.
    void extendFlatArcsAllRoundToTheBoundary() {
        double worst = 0.0;
        for (const double h : {3e-9, 1e-8, 3e-8, 1e-7})
            for (int turn = 0; turn < 12; ++turn) {
                const Vec2 way = rotated(Vec2{1, 0}, turn * pi / 6.0 + 0.1);
                const Vec2 across{-way.y, way.x};
                const Contour arc =
                    *ContourBuilder({0, 0}).arcTo(way * 100.0, 2.0 * h / 100.0).open();
                const Vec2 foot = way * -50.0;
                const PathOutcome out =
                    extend(arc, ContourEnd::End,
                           {polyline({foot + across * 5000.0, foot - across * 5000.0})});
                QCOMPARE(out.result, R::Done);
                worst = std::max(worst, std::abs(dot2(out.contours[0].end() - foot, way)));
            }
        QVERIFY(worst < tol::kSamePoint);
    }

    // path.h: "An arc stops before it becomes a full circle." With a line before the arc that
    // runs into it smoothly, as at every rounded corner, the end of the stretch where circle and
    // line are within tol::kSamePoint counts as a place where the arc meets the line.
    void extendRoundedEndsWithNothingInTheWay() {
        int closedRound = 0;
        for (const double radius : {5.0, 100.0, 1000.0, 1e5})
            for (int turn = 0; turn < 24; ++turn) {
                const Vec2 way = rotated(Vec2{1, 0}, turn * pi / 12.0 + 0.1);
                const Vec2 tip = rotated(way, 0.25) * (2.0 * radius * std::sin(0.25));
                const Contour path =
                    *ContourBuilder(way * -50.0).lineTo({0, 0}).arcTo(tip, std::tan(0.125)).open();
                closedRound += extend(path, ContourEnd::End, {}).result != R::NoBoundary;
            }
        QCOMPARE(closedRound, 0);
    }

    // A smooth touch is one place even where rounding finds it a little further on, but that
    // must not hide a wall that really crosses a few thousandths of a millimetre away.
    void extendStopsAtWallsCloseToTheEnds() {
        const double radius = 40.0;
        const auto on = [&](double angle) {
            return Vec2{std::cos(angle), std::sin(angle)} * radius;
        };
        const Contour arc = *ContourBuilder(on(0.0)).arcTo(on(2.0), std::tan(0.5)).open();
        const Contour line = polyline({{0, 0}, {radius, 0}});
        for (const double gap : {5e-6, 1e-4, 2e-3, 0.009, 0.011, 0.1}) {
            for (const bool before : {false, true}) {
                const double angle = before ? -gap / radius : 2.0 + gap / radius;
                const Contour wall = polyline({on(angle) * 0.9, on(angle) * 1.1});
                const PathOutcome atEnd = extend(arc, ContourEnd::End, {wall});
                const PathOutcome atStart = extend(arc.reversed(), ContourEnd::Start, {wall});
                QCOMPARE(atEnd.result, R::Done);
                QCOMPARE(atStart.result, R::Done);
                QVERIFY(distance(atEnd.contours[0].end(), on(angle)) < tol::kSamePoint);
                QVERIFY(distance(atStart.contours[0].start(), on(angle)) < tol::kSamePoint);
            }
            const Vec2 foot{radius + gap, 0.0};
            const Contour wall = polyline({foot - Vec2{3, 5}, foot + Vec2{3, 5}});
            const PathOutcome longer = extend(line, ContourEnd::End, {wall});
            QCOMPARE(longer.result, R::Done);
            QVERIFY(distance(longer.contours[0].end(), foot) < tol::kSamePoint);
        }
    }

    // A few thousandths of a millimetre short of a full circle, half of what is left is so flat
    // that Segment::arc() makes a line of it. It still has to end on the wall and stay round.
    void extendInTheSlotOfAnAlmostFullCircle() {
        for (const double radius : {10.0, 100.0, 1000.0})
            for (const double slot : {2e-5 * std::sqrt(radius), 1e-4 * std::sqrt(radius), 0.02})
                for (const double share : {0.3, 0.7}) {
                    const Contour arc = slotted(radius, slot);
                    // From the lower edge of the slot up to the upper one.
                    const double y = slot * (share - 0.5);
                    const Contour wall = polyline({{0.9 * radius, y}, {1.1 * radius, y}});
                    const PathOutcome out = extend(arc, ContourEnd::End, {wall});
                    QCOMPARE(out.result, R::Done);
                    const Segment& made = out.contours[0].segments().back();
                    QCOMPARE(made.kind(), Segment::Kind::Arc);
                    QVERIFY(std::abs(made.end().y - y) < tol::kSamePoint);
                    QVERIFY(distance(made.pointAt(0.5), {-radius, 0}) < slot);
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

    // Thin shapes just wider than what counts as beside each other, small, large and far away.
    void enclosesNothingSparesWhatHasAnArea() {
        for (const Vec2 at : {Vec2{0, 0}, Vec2{-3e3, 2e3}, Vec2{1e5, -7e4}})
            for (const double size : {1e-3, 0.05, 1.0, 100.0, 1e4}) {
                // Below 0.1 mm of length the tolerance shrinks with the contour.
                const double beside = tol::kCurve * std::min(1.0, 2.0 * size / 0.1);
                const double width = std::min(1.5 * beside, size);
                const auto place = [&](double x, double y) {
                    return at + rotated(Vec2{x, y}, 0.7);
                };
                const Contour strip = *ContourBuilder(place(0, 0))
                                           .lineTo(place(0.3 * size, 0))
                                           .lineTo(place(size, 0))
                                           .lineTo(place(size, width))
                                           .lineTo(place(0, width))
                                           .close();
                QVERIFY2(!enclosesNothing(strip), qPrintable(QString::number(size)));
                const double bulge = 3.0 * beside / size;
                const Contour lens = *ContourBuilder(place(0, 0))
                                          .arcTo(place(size, 0), bulge)
                                          .arcTo(place(0, 0), bulge)
                                          .close();
                QVERIFY2(!enclosesNothing(lens), qPrintable(QString::number(size)));
            }
    }

    // Lines, arcs and cubics out and back again, cut in other places on the way back.
    void enclosesNothingFindsEveryWayBack() {
        std::mt19937 random(421);
        const auto from = [&](double low, double high) {
            return std::uniform_real_distribution<double>(low, high)(random);
        };
        for (int i = 0; i < 400; ++i) {
            const double size = std::pow(10.0, from(-1.0, 3.0));
            Vec2 at{from(-1e4, 1e4), from(-1e4, 1e4)};
            std::vector<Segment> out;
            for (int k = 0; k < 1 + i % 4; ++k) {
                const Vec2 next = at + Vec2{size, size * from(-1.0, 1.0)};
                const Vec2 aside{0, size * from(-0.5, 0.5)};
                out.push_back(k % 3 == 0   ? Segment::arc(at, next, from(0.1, 0.9))
                              : k % 3 == 1 ? Segment::line(at, next)
                                           : Segment::cubic(at, at + (next - at) * 0.3 + aside,
                                                            at + (next - at) * 0.7 - aside, next));
                at = next;
            }
            std::vector<Segment> all = out;
            for (auto it = out.rbegin(); it != out.rend(); ++it) {
                const auto [first, second] = it->reversed().split(from(0.1, 0.9));
                all.push_back(first);
                all.push_back(second);
            }
            const auto turned = static_cast<std::ptrdiff_t>(random() % all.size());
            std::rotate(all.begin(), all.begin() + turned, all.end());
            const auto contour = Contour::fromSegments(all, true);
            QVERIFY(contour);
            QVERIFY2(enclosesNothing(*contour), qPrintable(QString::number(i)));
        }
    }

    // The parts of a way out and back stay open in whatever order they come. With one arc
    // bulging to the other side there is an area, and they close.
    void joinTellsAWayBackFromAnOutline() {
        const Segment arc = Segment::arc({0, 0}, {10, 0}, 0.5);
        const auto [back1, back2] = arc.reversed().split(0.3);
        const Segment other = Segment::arc({10, 0}, {0, 0}, 0.5);
        const auto alone = [](const Segment& s) { return *Contour::fromSegments({s}, false); };
        std::vector<Contour> way{alone(arc), alone(back1), alone(back2)};
        for (int i = 0; i < 3; ++i) {
            const JoinOutcome out = join(way, tol::kJoinGap);
            QVERIFY(std::ranges::none_of(out.contours, &Contour::closed));
            QVERIFY(!out.doubled.empty());
            std::ranges::rotate(way, way.begin() + 1);
        }
        const JoinOutcome ring = join({alone(arc), alone(other)}, tol::kJoinGap);
        QCOMPARE(ring.contours.size(), std::size_t{1});
        QVERIFY(ring.contours[0].closed() && ring.doubled.empty());
    }
};

HOBEL_TEST_MAIN(ReviewPath)
#include "review_path.moc"
