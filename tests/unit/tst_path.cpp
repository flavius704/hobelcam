// SPDX-License-Identifier: EUPL-1.2
#include "geom/compare.h"
#include "geom/intersect.h"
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

// Lengths and areas here are sums of a few terms of size 10, exact to rounding.
constexpr double kSlack = 1e-9;

Contour polyline(std::initializer_list<Vec2> points) {
    ContourBuilder build(*points.begin());
    for (auto it = points.begin() + 1; it != points.end(); ++it)
        build.lineTo(*it);
    return *build.open();
}

Contour polygon(std::initializer_list<Vec2> points) {
    ContourBuilder build(*points.begin());
    for (auto it = points.begin() + 1; it != points.end(); ++it)
        build.lineTo(*it);
    return *build.close();
}

Contour square() {
    return polygon({{0, 0}, {10, 0}, {10, 10}, {0, 10}});
}

Contour circle(Vec2 centre, double radius) {
    return *ContourBuilder(centre + Vec2{radius, 0})
                .arcTo(centre - Vec2{radius, 0}, 1.0)
                .arcTo(centre + Vec2{radius, 0}, 1.0)
                .close();
}

bool near(Vec2 a, Vec2 b) {
    return distance(a, b) < tol::kSamePoint;
}

bool near(double a, double b) {
    return std::abs(a - b) < kSlack;
}

// Each segment ends exactly where the next starts: Contour guarantees it, so this
// checks the ends of a whole contour and its length.
bool runs(const Contour& c, Vec2 from, Vec2 to, double length) {
    return near(c.start(), from) && near(c.end(), to) && near(c.length(), length);
}

} // namespace

class TestPath : public QObject {
    Q_OBJECT

private slots:
    void nearestPlaceTakesTheFirstOfEquals() {
        const Contour path = polyline({{0, 0}, {10, 0}, {10, 10}});
        const ContourPlace first = nearestPlace(path, {4, 3});
        QCOMPARE(first.segment, std::size_t{0});
        QVERIFY(near(first.t, 0.4));
        const ContourPlace second = nearestPlace(path, {12, 5});
        QCOMPARE(second.segment, std::size_t{1});
        QVERIFY(near(second.t, 0.5));
        // (11, -1) is equally near the end of segment 0 and the start of segment 1.
        QCOMPARE(nearestPlace(path, {11, -1}), (ContourPlace{0, 1.0}));
    }

    // On both sides of the start of a closed contour as at any other node: from 70 beside it the
    // start is within tol::kSamePoint of the nearest, 0.01 away from it along the line.
    void nearestPlaceFindsTheLineBeforeTheStart() {
        const auto shape = *ContourBuilder({0, 0})
                                .lineTo({100, 0})
                                .lineTo({100, 90})
                                .lineTo({-100, 90})
                                .lineTo({-100, 0})
                                .close();
        const auto distanceFrom = [](const Contour& contour, Vec2 wanted, Vec2 p) {
            const ContourPlace place = nearestPlace(contour, p);
            return distance(contour.segments()[place.segment].pointAt(place.t), wanted);
        };
        for (const double beside : {-0.01, -0.001, 0.001, 0.01})
            QVERIFY2(isNothing(distanceFrom(shape, {beside, 0}, {beside, -70})),
                     QByteArray::number(beside));
    }

    // The far end of the last segment is as near as the start, but it is not the same place.
    void nearestPlaceStaysAtTheStart() {
        for (int i = 0; i < 400; ++i) {
            const Vec2 by{0.1 * i, 0.3 * i};
            const auto shape = *ContourBuilder(Vec2{0, 0} + by)
                                    .lineTo(Vec2{0, 200} + by)
                                    .lineTo(Vec2{100, 200} + by)
                                    .lineTo(Vec2{100, 0} + by)
                                    .arcTo(Vec2{0, 0} + by, 1.0)
                                    .close();
            QCOMPARE(nearestPlace(shape, Vec2{50, -40} + by), (ContourPlace{0, 0.0}));
        }
    }

    // From its centre every place on an arc is equally near, up to the last digits of the
    // distance. They must not choose: not before the start, behind a node or on the first arc.
    void nearestPlaceFromTheCentreOfAnArc() {
        for (int i = 0; i < 400; ++i) {
            const Vec2 by{0.1 * i + 0.3, 0.7 * i + 0.1};
            const Vec2 below = Vec2{0, -12} + by;
            const Vec2 above = Vec2{0, 12} + by;
            const Vec2 farBelow = Vec2{40, -12} + by;
            const Vec2 farAbove = Vec2{40, 12} + by;
            const auto arcLast = *ContourBuilder(below)
                                      .lineTo(farBelow)
                                      .lineTo(farAbove)
                                      .lineTo(above)
                                      .arcTo(below, 1.0)
                                      .close();
            QCOMPARE(nearestPlace(arcLast, by), (ContourPlace{0, 0.0}));
            const auto arcSecond =
                *ContourBuilder(farAbove).lineTo(above).arcTo(below, 1.0).lineTo(farBelow).close();
            const ContourPlace place = nearestPlace(arcSecond, by);
            QVERIFY2(isSame(arcSecond.segments()[place.segment].pointAt(place.t), above),
                     QByteArray::number(i));
            const double quarter = std::sqrt(2.0) - 1.0;
            const auto circle = *ContourBuilder(below)
                                     .arcTo(Vec2{12, 0} + by, quarter)
                                     .arcTo(above, quarter)
                                     .arcTo(Vec2{-12, 0} + by, quarter)
                                     .arcTo(below, quarter)
                                     .close();
            QCOMPARE(nearestPlace(circle, by), (ContourPlace{0, 0.0}));
        }
    }

    // Wherever it lies on the sheet: the last digits of the two distances differ there.
    void nearestPlaceTakesTheFirstOfEqualsAnywhere() {
        for (int i = 0; i < 400; ++i) {
            const Vec2 at{0.1 * i + 0.3, 0.7 * i + 0.1};
            const Contour path = polyline({at, at + Vec2{10, 0}, at + Vec2{10, 10}});
            QVERIFY2(nearestPlace(path, at + Vec2{7, 3}).segment == 0, QByteArray::number(i));
        }
    }

    void splitOpen() {
        const Contour path = polyline({{0, 0}, {10, 0}, {10, 10}});
        const PathOutcome one = split(path, {{0, 0.5}});
        QCOMPARE(one.result, R::Done);
        QCOMPARE(one.contours.size(), std::size_t{2});
        QVERIFY(runs(one.contours[0], {0, 0}, {5, 0}, 5));
        QVERIFY(runs(one.contours[1], {5, 0}, {10, 10}, 15));
        QCOMPARE(one.contours[1].segments().size(), std::size_t{2});

        // Any order; the ends of an open contour and repeats are skipped.
        const PathOutcome many = split(path, {{1, 0.5}, {0, 0.5}, {0, 0.0}, {1, 1.0}, {0, 0.5}});
        QCOMPARE(many.result, R::Done);
        QCOMPARE(many.contours.size(), std::size_t{3});
        QVERIFY(runs(many.contours[0], {0, 0}, {5, 0}, 5));
        QVERIFY(runs(many.contours[1], {5, 0}, {10, 5}, 10));
        QVERIFY(runs(many.contours[2], {10, 5}, {10, 10}, 5));
    }

    void splitAtAndNearVertices() {
        const Contour path = polyline({{0, 0}, {10, 0}, {10, 10}});
        // The end of segment 0, the start of segment 1 and a place 1e-7 before the
        // vertex are all the vertex, so the original segments come back unchanged.
        for (const ContourPlace place :
             {ContourPlace{0, 1.0}, ContourPlace{1, 0.0}, ContourPlace{0, 1.0 - 1e-8}}) {
            const PathOutcome out = split(path, {place});
            QCOMPARE(out.result, R::Done);
            QCOMPARE(out.contours.size(), std::size_t{2});
            QCOMPARE(out.contours[0].segments().front(), path.segments()[0]);
            QCOMPARE(out.contours[1].segments().front(), path.segments()[1]);
        }
        QCOMPARE(split(path, {{0, 1e-8}}).result, R::Unchanged);
    }

    void splitClosed() {
        // One place: the contour opens there and runs once round.
        const PathOutcome one = split(square(), {{2, 0.5}});
        QCOMPARE(one.result, R::Done);
        QCOMPARE(one.contours.size(), std::size_t{1});
        QVERIFY(!one.contours[0].closed());
        QVERIFY(runs(one.contours[0], {5, 10}, {5, 10}, 40));
        QCOMPARE(one.contours[0].segments().size(), std::size_t{5});

        // Two places, given backwards: the first piece starts at the first along it.
        const PathOutcome two = split(square(), {{3, 0.5}, {1, 0.5}});
        QCOMPARE(two.contours.size(), std::size_t{2});
        QVERIFY(runs(two.contours[0], {10, 5}, {0, 5}, 20));
        QVERIFY(runs(two.contours[1], {0, 5}, {10, 5}, 20));

        // At the start vertex, from either side of it.
        const PathOutcome start = split(square(), {{3, 1.0}});
        QCOMPARE(start.contours.size(), std::size_t{1});
        QCOMPARE(start.contours[0].segments(), square().segments());
    }

    void splitCurves() {
        const Contour half = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1.0).open();
        const PathOutcome arcs = split(half, {{0, 0.5}});
        QCOMPARE(arcs.contours.size(), std::size_t{2});
        for (const Contour& c : arcs.contours) {
            QCOMPARE(c.segments().front().kind(), Segment::Kind::Arc);
            QVERIFY(near(c.segments().front().radius(), 5.0));
            QVERIFY(near(c.segments().front().sweep(), pi / 2.0));
        }
        QVERIFY(near(arcs.contours[0].end(), {0, 5}));

        const Contour curve = *ContourBuilder({0, 0}).cubicTo({0, 10}, {10, 10}, {10, 0}).open();
        const PathOutcome cubics = split(curve, {{0, 0.25}, {0, 0.75}});
        QCOMPARE(cubics.contours.size(), std::size_t{3});
        double total = 0.0;
        for (const Contour& c : cubics.contours) {
            QCOMPARE(c.segments().front().kind(), Segment::Kind::Cubic);
            total += c.length();
        }
        QVERIFY(std::abs(total - curve.length()) < tol::kCurve);
        // B(1/2) of this cubic is (5, 7.5).
        QVERIFY(near(cubics.contours[1].segments().front().pointAt(0.5), {5, 7.5}));
    }

    void splitRefusals() {
        const Contour path = polyline({{0, 0}, {10, 0}});
        QCOMPARE(split(path, {{1, 0.5}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, 1.5}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, -0.1}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, std::nan("")}}).result, R::BadPlace);
        QCOMPARE(split(path, {{0, 0.0}, {0, 1.0}}).result, R::Unchanged);
        QCOMPARE(split(path, {}).result, R::Unchanged);
    }

    void trimBetweenCutters() {
        const Contour line = polyline({{0, 0}, {10, 0}});
        const std::vector<Contour> cutters{polyline({{3, -1}, {3, 1}}),
                                           polyline({{7, -1}, {7, 1}})};
        const PathOutcome middle = trim(line, cutters, {5, 0.2});
        QCOMPARE(middle.result, R::Done);
        QCOMPARE(middle.contours.size(), std::size_t{2});
        QVERIFY(runs(middle.contours[0], {0, 0}, {3, 0}, 3));
        QVERIFY(runs(middle.contours[1], {7, 0}, {10, 0}, 3));

        // No meeting beyond: to the end.
        const PathOutcome right = trim(line, cutters, {8.5, 0});
        QCOMPARE(right.contours.size(), std::size_t{1});
        QVERIFY(runs(right.contours[0], {0, 0}, {7, 0}, 7));
        const PathOutcome left = trim(line, cutters, {1, -3});
        QCOMPARE(left.contours.size(), std::size_t{1});
        QVERIFY(runs(left.contours[0], {3, 0}, {10, 0}, 7));

        QCOMPARE(trim(line, cutters, {3, 0.5}).result, R::AtIntersection);
        QCOMPARE(trim(line, {}, {5, 0}).result, R::NoIntersection);
        QCOMPARE(trim(line, {polyline({{0, 5}, {10, 5}})}, {5, 0}).result, R::NoIntersection);
        QCOMPARE(trim(line, cutters, {NAN, 0}).result, R::BadPlace);
        // A cutter only at its own end leaves nothing.
        QCOMPARE(trim(line, {polyline({{0, -1}, {0, 1}})}, {5, 0}).result, R::WouldVanish);
    }

    void trimAtASelfCrossing() {
        // Segment 3 crosses segment 0 at (5, 0); trimming at (8, 0) takes off the loop.
        const Contour hook = polyline({{0, 0}, {10, 0}, {10, 5}, {5, 5}, {5, -5}});
        const PathOutcome out = trim(hook, {}, {8, 0});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{2});
        QVERIFY(runs(out.contours[0], {0, 0}, {5, 0}, 5));
        QVERIFY(runs(out.contours[1], {5, 0}, {5, -5}, 5));
        // The shared vertices of neighbouring segments are not meetings.
        QCOMPARE(trim(polyline({{0, 0}, {10, 0}, {10, 10}}), {}, {5, 0}).result, R::NoIntersection);
    }

    // Against crossings between short lines along the curve.
    void selfMeetingOfCubics() {
        constexpr int kLines = 120;
        std::mt19937 random(11);
        std::uniform_real_distribution<double> coordinate(-50.0, 50.0);
        int crossed = 0;
        for (int round = 0; round < 1500; ++round) {
            const auto p = [&] { return Vec2{coordinate(random), coordinate(random)}; };
            const Vec2 far = round % 2 ? Vec2{1e6, -1e6} : Vec2{};
            const Vec2 start = p();
            const Segment s = Segment::cubic(far + start, far + p(), far + p(), far + p());
            std::vector<Vec2> at;
            for (int k = 0; k <= kLines; ++k)
                at.push_back(s.pointAt(double(k) / kLines));
            std::optional<std::pair<int, int>> expected;
            for (std::size_t i = 0; i + 1 < at.size(); ++i)
                for (std::size_t j = i + 2; j + 1 < at.size(); ++j) {
                    const Vec2 u = at[i + 1] - at[i];
                    const Vec2 v = at[j + 1] - at[j];
                    if (cross(u, at[j] - at[i]) * cross(u, at[j + 1] - at[i]) < 0.0 &&
                        cross(v, at[i] - at[j]) * cross(v, at[i + 1] - at[j]) < 0.0)
                        expected = {int(i), int(j)};
                }
            const auto found = selfMeeting(s);
            if (found) {
                QVERIFY(found->ta >= 0.0 && found->ta < found->tb && found->tb <= 1.0);
                QVERIFY(distance(s.pointAt(found->ta), s.pointAt(found->tb)) < 1e-8);
            }
            // Near an end or with a very small loop the lines can miss it or make one up.
            const auto isClear = [](double from, double to) {
                return from > 3.0 / kLines && to < 1.0 - 3.0 / kLines && to - from > 6.0 / kLines;
            };
            if (expected &&
                isClear(double(expected->first) / kLines, double(expected->second) / kLines)) {
                QVERIFY(found);
                QVERIFY(std::abs(found->ta * kLines - expected->first) < 2.0);
                QVERIFY(std::abs(found->tb * kLines - expected->second) < 2.0);
                ++crossed;
            } else if (found) {
                QVERIFY(expected || !isClear(found->ta, found->tb));
            }
        }
        QVERIFY(crossed > 50);
    }

    void selfMeetingAtTheEnds() {
        const auto drop = [](Vec2 end) {
            return selfMeeting(Segment::cubic({0, 0}, {20, 20}, {20, -20}, end));
        };
        for (const Vec2 end : {Vec2{0, 0}, Vec2{-0.5e-6, 0}, Vec2{0.5e-6, 0}, Vec2{0, 0.5e-6}}) {
            const auto found = drop(end);
            QVERIFY(found);
            QVERIFY(found->ta < 1e-6 && found->tb > 1.0 - 1e-6);
        }
        // It arrives from below, so it crosses its beginning only if it ends above.
        for (const double end : {1e-5, 1e-3, 1.0}) {
            QVERIFY(drop({0, end}));
            QVERIFY(!drop({0, -end}));
        }
        // The end stops 0.5e-6 short of the curve's side. The nearest point is what counts.
        const Segment loop = Segment::cubic({0, 0}, {30, 20}, {-20, 20}, {10, 0});
        const auto whole = selfMeeting(loop);
        QVERIFY(whole);
        for (const double nudge : {-0.5e-6, 0.5e-6}) {
            const Segment stem = loop.split(whole->tb).first;
            const auto touch = selfMeeting(Segment::cubic(
                stem.start(), stem.control1(), stem.control2(), stem.end() + Vec2{nudge, 0}));
            QVERIFY(touch);
            QVERIFY(std::abs(touch->ta - whole->ta / whole->tb) < 1e-6);
        }
        // It ends 3e-6 before a crossing at a small angle, so its side is much nearer than
        // the crossing.
        const Segment narrow = Segment::cubic({0, 0}, {10.1, 10}, {-0.1, 10}, {10, 0});
        const auto crossing = selfMeeting(narrow);
        QVERIFY(crossing);
        const Vec2 in = narrow.derivativeAt(crossing->ta);
        const Vec2 out = narrow.derivativeAt(crossing->tb);
        const double sine = std::abs(cross(in, out)) / (length(in) * length(out));
        QVERIFY(sine > 0.02 && sine < 0.3);
        const Segment shortStem = narrow.split(crossing->tb - 3e-6 / length(out)).first;
        for (const Segment& s : {shortStem, shortStem.reversed()}) {
            const auto touch = selfMeeting(s);
            QVERIFY(touch);
            QVERIFY(touch->ta == 0.0 || touch->tb == 1.0);
            QVERIFY(distance(s.pointAt(touch->ta), s.pointAt(touch->tb)) < 1e-6);
        }
        QVERIFY(!selfMeeting(Segment::cubic({0, 0}, {10, 0}, {-5, 0}, {10, 0}))); // on a line
        QVERIFY(!selfMeeting(Segment::cubic({0, 0}, {1, 0}, {2, 0}, {3, 0})));
        QVERIFY(!selfMeeting(Segment::cubic({1, 1}, {1, 1}, {1, 1}, {1, 1})));
        QVERIFY(!selfMeeting(Segment::cubic({0, 0}, {10, 10}, {0, 10}, {10, 0}))); // a cusp
        QVERIFY(!selfMeeting(Segment::arc({0, 0}, {1e-3, 0}, 100.0)));
    }

    // A drop between two lines can be taken out, also when it is one cubic. A closed
    // contour of one cubic does not meet itself where it closes.
    void trimDrops() {
        const Contour path = *ContourBuilder({0, 0})
                                  .lineTo({10, 0})
                                  .cubicTo({30, 20}, {30, -20}, {10, 0})
                                  .lineTo({10, -10})
                                  .open();
        const PathOutcome out = trim(path, {}, {25, 0});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{2});
        QVERIFY(runs(out.contours[0], {0, 0}, {10, 0}, 10));
        QVERIFY(runs(out.contours[1], {10, 0}, {10, -10}, 10));

        const Contour closed =
            *Contour::fromSegments({Segment::cubic({0, 0}, {20, 20}, {20, -20}, {0, 0})}, true);
        QCOMPARE(trim(closed, {}, {15, 0}).result, R::NoIntersection);
        const PathOutcome half = trim(closed, {polyline({{5, -20}, {5, 20}})}, {0, 0});
        QCOMPARE(half.result, R::Done);
        QCOMPARE(half.contours.size(), std::size_t{1});
        QVERIFY(near(half.contours[0].start().x, 5.0) && near(half.contours[0].end().x, 5.0));
        QVERIFY(half.contours[0].bounds().min.x > 4.9);
    }

    // A cubic that runs through its own end, or through its own start.
    void splitWhereACubicMeetsItsEnd() {
        const Segment loop = Segment::cubic({0, 0}, {30, 20}, {-20, 20}, {10, 0});
        const Meeting m = *selfMeeting(loop);
        const Segment stem = loop.split(m.tb).first;
        const double t = m.ta / m.tb;
        const double whole = stem.length();
        const double first = stem.split(t).first.length();
        for (const bool isReversed : {false, true}) {
            const Segment s = isReversed ? stem.reversed() : stem;
            const PathOutcome out =
                split(*Contour::fromSegments({s}, false), {{0, isReversed ? 1.0 - t : t}});
            QCOMPARE(out.result, R::Done);
            QCOMPARE(out.contours.size(), std::size_t{2});
            QVERIFY(near(out.contours[isReversed ? 1 : 0].length(), first));
            QVERIFY(near(out.contours[isReversed ? 0 : 1].length(), whole - first));
        }
    }

    // The last segment is a sliver, so its two ends are one place.
    void splitAtASliverAcrossTheStart() {
        const Contour path = polygon({{0, 0}, {10, 0}, {10, 10}, {0, 0.5e-6}});
        const PathOutcome out = split(path, {{0, 0.0}, {1, 0.0}, {3, 0.0}});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{2});
        QCOMPARE(split(path, {{3, 0.0}, {0, 0.0}}).contours.size(), std::size_t{1});
    }

    void trimClosed() {
        const std::vector<Contour> cutter{polyline({{5, -5}, {5, 15}})};
        const PathOutcome out = trim(square(), cutter, {10, 5});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{1});
        QVERIFY(!out.contours[0].closed());
        QVERIFY(runs(out.contours[0], {5, 10}, {5, 0}, 20));
        // From the other side, across the start vertex.
        const PathOutcome other = trim(square(), cutter, {0, 5});
        QVERIFY(runs(other.contours[0], {5, 0}, {5, 10}, 20));
        // Touched once, nothing would be left.
        QCOMPARE(trim(square(), {polyline({{10, 5}, {20, 5}})}, {0, 5}).result, R::WouldVanish);
    }

    // What goes and what is left are the whole contour, each running from end to end of the other.
    void trimmerShowsWhatGoes() {
        const auto fits = [](const Contour& target, const std::vector<Contour>& cutters, Vec2 at) {
            const Trimmer trimmer(target, cutters);
            const PathOutcome left = trimmer.left(at);
            const PathOutcome removed = trimmer.removed(at);
            QCOMPARE(removed.result, left.result);
            QCOMPARE(trim(target, cutters, at).result, left.result);
            if (left.result != R::Done) {
                QCOMPARE(removed.contours.size(), std::size_t(left.result == R::WouldVanish));
                QVERIFY(left.contours.empty());
                return;
            }
            QCOMPARE(removed.contours.size(), std::size_t{1});
            const Contour& piece = removed.contours[0];
            QVERIFY(!piece.closed());
            double length = piece.length();
            for (const Contour& one : left.contours)
                length += one.length();
            QVERIFY(near(length, target.length()));
            const auto placeOn = [](const Contour& c, Vec2 p) {
                const ContourPlace place = nearestPlace(c, p);
                return c.segments()[place.segment].pointAt(place.t);
            };
            QVERIFY(near(placeOn(piece, at), placeOn(target, at)));
            if (target.closed()) {
                QVERIFY(near(piece.start(), left.contours[0].end()));
                QVERIFY(near(piece.end(), left.contours[0].start()));
            } else {
                const bool hasBefore = near(left.contours[0].start(), target.start()) &&
                                       !near(piece.start(), target.start());
                QVERIFY(near(piece.start(), hasBefore ? left.contours[0].end() : target.start()));
                const bool hasAfter = left.contours.size() > std::size_t(hasBefore);
                QVERIFY(near(piece.end(), hasAfter ? left.contours.back().start() : target.end()));
            }
        };
        const std::vector<Contour> cutters{polyline({{3, -5}, {3, 15}}),
                                           polyline({{-5, 6}, {15, 7}}), circle({5, 5}, 4)};
        const std::vector<Contour> targets{
            square(), circle({4, 4}, 5), polyline({{0, 0}, {10, 0}}),
            polyline({{0, 0}, {10, 0}, {10, 5}, {5, 5}, {5, -5}}),
            *ContourBuilder({0, 0}).cubicTo({20, 10}, {-10, 10}, {10, 0}).open(),
            // Begins and ends where it meets something.
            polyline({{3, 0}, {8, 0}, {8, 9}, {3, 9}})};
        std::mt19937 random(5);
        std::uniform_real_distribution<double> place(-6.0, 16.0);
        for (const Contour& target : targets)
            for (int i = 0; i < 200; ++i) {
                const Vec2 at{place(random), place(random)};
                fits(target, cutters, at);
                fits(target, {cutters[0]}, at);
                fits(target, {}, at);
                if (QTest::currentTestFailed())
                    return;
            }

        const Contour line = polyline({{0, 0}, {10, 0}});
        const Trimmer trimmer(line, {polyline({{3, -1}, {3, 1}}), polyline({{7, -1}, {7, 1}})});
        QVERIFY(runs(trimmer.removed({5, 1}).contours[0], {3, 0}, {7, 0}, 4));
        QVERIFY(runs(trimmer.removed({1, 1}).contours[0], {0, 0}, {3, 0}, 3));
        QVERIFY(runs(trimmer.removed({9, 1}).contours[0], {7, 0}, {10, 0}, 3));
        QCOMPARE(trimmer.removed({NAN, 1}).result, R::BadPlace);
        QCOMPARE(trimmer.removed({3, 1}).result, R::AtIntersection);
        // Across the start of a closed one.
        const Trimmer closed(square(), {polyline({{5, -5}, {5, 15}})});
        QVERIFY(runs(closed.removed({0, 5}).contours[0], {5, 10}, {5, 0}, 20));
    }

    void trimAlongACoincidentEdge() {
        const Contour line = polyline({{0, 0}, {10, 0}});
        const PathOutcome out = trim(line, {polyline({{4, 0}, {6, 0}})}, {5, 0});
        QCOMPARE(out.result, R::Done);
        QCOMPARE(out.contours.size(), std::size_t{2});
        QVERIFY(runs(out.contours[0], {0, 0}, {4, 0}, 4));
        QVERIFY(runs(out.contours[1], {6, 0}, {10, 0}, 4));
    }

    void trimAnArc() {
        // y = 3 meets the circle of radius 5 at (±4, 3).
        const Contour half = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1.0).open();
        const PathOutcome out = trim(half, {polyline({{-10, 3}, {10, 3}})}, {0, 6});
        QCOMPARE(out.contours.size(), std::size_t{2});
        const double side = 5.0 * std::atan2(3.0, 4.0);
        QVERIFY(runs(out.contours[0], {5, 0}, {4, 3}, side));
        QVERIFY(runs(out.contours[1], {-4, 3}, {-5, 0}, side));
        for (const Contour& c : out.contours)
            QVERIFY(near(c.segments().front().centre(), {0, 0}));
    }

    void extendLinesToSuccessiveBoundaries() {
        const std::vector<Contour> walls{polyline({{5, -5}, {5, 5}}), polyline({{8, -5}, {8, 5}})};
        const PathOutcome first = extend(polyline({{0, 0}, {2, 0}}), ContourEnd::End, walls);
        QCOMPARE(first.result, R::Done);
        QVERIFY(runs(first.contours[0], {0, 0}, {5, 0}, 5));
        // Already touching the first wall, it goes on to the next.
        const PathOutcome second = extend(first.contours[0], ContourEnd::End, walls);
        QVERIFY(runs(second.contours[0], {0, 0}, {8, 0}, 8));
        QCOMPARE(second.contours[0].segments().size(), std::size_t{1});
        QCOMPARE(extend(second.contours[0], ContourEnd::End, walls).result, R::NoBoundary);

        // The start runs backwards along its segment.
        const PathOutcome start = extend(polyline({{2, 0}, {4, 0}, {4, 4}}), ContourEnd::Start,
                                         {polyline({{-1, -5}, {-1, 5}})});
        QCOMPARE(start.result, R::Done);
        QVERIFY(runs(start.contours[0], {-1, 0}, {4, 4}, 9));
    }

    void extendLinesToCurves() {
        const Contour line = polyline({{0, 0}, {1, 0}});
        const PathOutcome toCircle = extend(line, ContourEnd::End, {circle({10, 0}, 5)});
        QVERIFY(runs(toCircle.contours[0], {0, 0}, {5, 0}, 5));
        // The cubic is symmetric about (6, 0), its point at t = 1/2.
        const Contour cubic = *ContourBuilder({6, -3}).cubicTo({7, -1}, {5, 1}, {6, 3}).open();
        const PathOutcome toCubic = extend(line, ContourEnd::End, {cubic});
        QCOMPARE(toCubic.result, R::Done);
        QVERIFY(runs(toCubic.contours[0], {0, 0}, {6, 0}, 6));
    }

    void extendArcs() {
        // A quarter of the circle of radius 5 about the origin, from (5, 0) to (0, 5).
        const Contour quarter = *ContourBuilder({5, 0}).arcTo({0, 5}, std::tan(pi / 8.0)).open();
        const PathOutcome out = extend(quarter, ContourEnd::End, {polyline({{-3, 0}, {-3, 10}})});
        QCOMPARE(out.result, R::Done);
        const Segment& arc = out.contours[0].segments().front();
        QCOMPARE(arc.kind(), Segment::Kind::Arc);
        QVERIFY(near(arc.start(), {5, 0}));
        QVERIFY(near(arc.end(), {-3, 4}));
        QVERIFY(near(arc.centre(), {0, 0}));
        QVERIFY(near(arc.sweep(), std::atan2(4.0, -3.0)));

        // x² + y² = 25 and (x + 5)² + y² = 9 meet at x = -4.1, first at y > 0.
        const PathOutcome toCircle = extend(quarter, ContourEnd::End, {circle({-5, 0}, 3)});
        QVERIFY(near(toCircle.contours[0].end(), {-4.1, std::sqrt(25.0 - 4.1 * 4.1)}));
        // This cubic passes (-5, 0), at t = 1/2, and stays outside the circle above.
        const Contour cubic = *ContourBuilder({-5, -3}).cubicTo({-4, -1}, {-6, 1}, {-5, 3}).open();
        const PathOutcome toCubic = extend(quarter, ContourEnd::End, {cubic});
        QCOMPARE(toCubic.result, R::Done);
        QVERIFY(near(toCubic.contours[0].end(), {-5, 0}));
        QVERIFY(near(toCubic.contours[0].segments().front().sweep(), pi));

        // Its own start is never a boundary: an arc does not become a circle.
        QCOMPARE(extend(quarter, ContourEnd::End, {}).result, R::NoBoundary);
        // Its start, extended clockwise, meets the line x = 3 at (3, -4).
        const PathOutcome back = extend(quarter, ContourEnd::Start, {polyline({{3, -10}, {3, 0}})});
        QVERIFY(near(back.contours[0].start(), {3, -4}));
        QVERIFY(near(back.contours[0].segments().front().sweep(), pi / 2.0 + std::atan2(4.0, 3.0)));
    }

    // Their centre is up to 400,000 km away, and the end must still lie on the boundary.
    void extendAlmostFlatArcs() {
        for (const double rise : {3e-9, 1e-8, 1e-6, 1e-4, 1e-2, 1.0})
            for (const double turned : {0.0, 30.0, 180.0})
                for (const double way : {1.0, -1.0})
                    for (const double at : {100.5, 150.0, 1000.0}) {
                        const Transform turn = Transform::rotationDegrees(turned, {40.0, 70.0});
                        const Contour arc = ContourBuilder({0, 0})
                                                .arcTo({100, 0}, way * 2.0 * rise / 100.0)
                                                .open()
                                                ->transformed(turn);
                        const Contour wall = polyline({{at, -5000}, {at, 5000}}).transformed(turn);
                        const PathOutcome out = extend(arc, ContourEnd::End, {wall});
                        QCOMPARE(out.result, R::Done);
                        const Segment longer = out.contours[0].segments().back();
                        QVERIFY(longer.start() == arc.start());
                        const Vec2 end = (*turn.inverse())(longer.end());
                        QVERIFY(std::abs(end.x - at) < tol::kSamePoint);
                        // Where a parabola through both ends is, for the flat ones.
                        const double height = way * 4.0 * rise * at * (at - 100.0) / 1e4;
                        QVERIFY(std::abs(end.y - height) < std::max(0.2 * rise * rise * at, 1e-6));
                    }
    }

    // Past the part beside its end there is still the rest of the circle.
    void extendArcsRoundTheCircle() {
        // Of the circle around (0, 1000), from its lowest point 10 mm to the right.
        const double half = std::asin(10.0 / 1000.0) / 2.0;
        const Vec2 tip{10.0, 1000.0 - std::sqrt(1000.0 * 1000.0 - 100.0)};
        const Contour arc = *ContourBuilder({0, 0}).arcTo(tip, std::tan(half / 2.0)).open();
        // A line that touches nothing on the right of the end, but the circle on its way back.
        const Contour behind = polyline({{-20, -50}, {-20, 50}});
        const PathOutcome out = extend(arc, ContourEnd::End, {behind});
        QCOMPARE(out.result, R::Done);
        const Segment longer = out.contours[0].segments().back();
        QVERIFY(near(longer.end(), {-20.0, 1000.0 - std::sqrt(1000.0 * 1000.0 - 400.0)}));
        QVERIFY(std::abs(longer.radius() - 1000.0) < 1e-6);
        QVERIFY(longer.sweep() > 6.2);
        // The part beside the end is no place where the way ends.
        QCOMPARE(extend(arc, ContourEnd::End, {polyline({{60, -9}, {70, -9}})}).result,
                 R::NoBoundary);
    }

    void extendIntoItself() {
        // Going on round from (0, 5), the arc meets the first line at (0, -5).
        const Contour hook = *ContourBuilder({0, -6})
                                  .lineTo({0, 0})
                                  .lineTo({5, 0})
                                  .arcTo({0, 5}, std::tan(pi / 8.0))
                                  .open();
        const PathOutcome out = extend(hook, ContourEnd::End, {});
        QCOMPARE(out.result, R::Done);
        QVERIFY(near(out.contours[0].end(), {0, -5}));
        QVERIFY(near(out.contours[0].segments().back().sweep(), 1.5 * pi));
    }

    void extendRefusals() {
        QCOMPARE(extend(square(), ContourEnd::End, {}).result, R::Closed);
        const Contour curve = *ContourBuilder({0, 0}).cubicTo({1, 1}, {2, 1}, {3, 0}).open();
        QCOMPARE(extend(curve, ContourEnd::Start, {polyline({{-5, -5}, {-5, 5}})}).result,
                 R::CubicEnd);
    }

    // Rounding must not take the place where a circle touches a line for one further on.
    void extendGoesOnFromASmoothTouch() {
        int stuck = 0;
        for (const double radius : {5.0, 100.0, 1000.0, 1e5})
            for (int turn = 0; turn < 24; ++turn) {
                const double way = turn * std::numbers::pi / 12.0 + 0.1;
                const auto on = [&](double angle) {
                    return Vec2{std::cos(way + angle), std::sin(way + angle)} * radius;
                };
                const Vec2 along{-std::sin(way), std::cos(way)};
                // Ends where the line touches its circle.
                const Contour arc =
                    *ContourBuilder(on(-0.5)).arcTo(on(0.0), std::tan(0.125)).open();
                const Contour touching = *ContourBuilder(on(0.0) - along * (0.7 * radius))
                                              .lineTo(on(0.0) + along * (0.9 * radius))
                                              .open();
                stuck += extend(arc, ContourEnd::End, {touching}).result != PathResult::NoBoundary;
                stuck += extend(arc.reversed(), ContourEnd::Start, {touching.reversed()}).result !=
                         PathResult::NoBoundary;
                // One that crosses the circle further on still stops it.
                const Contour wall = *ContourBuilder(on(1.0) * 0.8).lineTo(on(1.0) * 1.2).open();
                const PathOutcome out = extend(arc, ContourEnd::End, {touching, wall});
                QCOMPARE(out.result, PathResult::Done);
                QVERIFY(distance(out.contours[0].end(), on(1.0)) < tol::kSamePoint);
            }
        QCOMPARE(stuck, 0);
    }

    // On very large circles rounding finds the place where the segment before touches the arc
    // far from where they join.
    void extendNeverRoundToTheOwnStart() {
        int stuck = 0;
        for (const double radius : {1e4, 3e5, 2e6, 7e6, 4e7, 9e8})
            for (int turn = 0; turn < 24; ++turn) {
                const double way = turn * std::numbers::pi / 12.0 + 0.1;
                const auto on = [&](double angle) {
                    return Vec2{std::cos(way + angle), std::sin(way + angle)} * radius;
                };
                const Vec2 along{-std::sin(way), std::cos(way)};
                for (const double sweep : {0.3, 2.5, 5.0}) {
                    const auto from = [&](ContourBuilder before) {
                        return *before.arcTo(on(sweep), std::tan(sweep / 4.0)).open();
                    };
                    const Contour line =
                        from(ContourBuilder(on(0.0) - along * (0.6 * radius)).lineTo(on(0.0)));
                    const Vec2 inner = on(0.0) * 0.4;
                    const Contour arc = from(ContourBuilder(inner + (on(-1.0) - Vec2{}) * 0.6)
                                                 .arcTo(on(0.0), std::tan(0.25)));
                    for (const Contour& c : {line, arc}) {
                        stuck += extend(c, ContourEnd::End, {}).result != R::NoBoundary;
                        stuck +=
                            extend(c.reversed(), ContourEnd::Start, {}).result != R::NoBoundary;
                    }
                }
            }
        QCOMPARE(stuck, 0);
        // The segment before still stops an arc that really runs into it.
        const Contour hook = *ContourBuilder({3e5, -2e5})
                                  .lineTo({3e5, 0})
                                  .lineTo({2e5, 0})
                                  .arcTo({-2e5, 0}, 1.0)
                                  .open();
        const PathOutcome out =
            extend(hook, ContourEnd::End, {polyline({{-1e5, -3e5}, {-1e5, 0}})});
        QCOMPARE(out.result, R::Done);
        QVERIFY(distance(out.contours[0].end(), {-1e5, -1e5 * std::sqrt(3.0)}) < 1e-6);
    }

    // Also with short pieces before it, or with an arc of almost the same size.
    void extendNeverRoundToWhatLeadsToIt() {
        int stuck = 0;
        int missed = 0;
        for (const double radius : {1e3, 1e4, 1e5, 1e6, 1e7, 1e8})
            for (int turn = 0; turn < 24; ++turn) {
                const double way = turn * std::numbers::pi / 12.0 + 0.1;
                const auto on = [&](double angle) {
                    return Vec2{std::cos(way + angle), std::sin(way + angle)} * radius;
                };
                const Vec2 along{-std::sin(way), std::cos(way)};
                std::vector<ContourBuilder> before;
                for (const std::vector<double>& cuts :
                     {std::vector{0.05}, {0.5}, {0.02, 0.05, 0.3, 0.9}, {3.0}}) {
                    before.push_back(ContourBuilder(on(0.0) - along * (0.6 * radius)));
                    for (auto cut = cuts.rbegin(); cut != cuts.rend(); ++cut)
                        before.back().lineTo(on(0.0) - along * *cut);
                    before.back().lineTo(on(0.0));
                }
                for (const double size : {0.99, 0.999, 0.9999, 1.0001, 1.001, 1.01}) {
                    const Vec2 centre = on(0.0) * (1.0 - size);
                    const Vec2 from = centre + (on(-0.7) - Vec2{}) * size;
                    before.push_back(ContourBuilder(from).arcTo(on(0.0), std::tan(0.7 / 4.0)));
                }
                for (ContourBuilder& each : before) {
                    const Contour c = *each.arcTo(on(0.5), std::tan(0.125)).open();
                    stuck += extend(c, ContourEnd::End, {}).result != R::NoBoundary;
                    stuck += extend(c.reversed(), ContourEnd::Start, {}).result != R::NoBoundary;
                    // What crosses the circle shortly before its start still stops it.
                    const Vec2 place = on(-20.0 / radius);
                    const Vec2 out = (on(0.0) - Vec2{}) * (5.0 / radius);
                    const Contour wall = *ContourBuilder(place - out).lineTo(place + out).open();
                    const PathOutcome found = extend(c, ContourEnd::End, {wall});
                    missed +=
                        found.result != R::Done || distance(found.contours[0].end(), place) > 1e-3;
                }
            }
        QCOMPARE(stuck, 0);
        QCOMPARE(missed, 0);
    }

    // Review of M4-31. A short straight piece leads to the arc, and before that a loop goes 0.4 mm
    // to both sides of the circle. That crosses it as clearly as any wall.
    void extendStopsAtALoopBesideItsStart() {
        const double radius = 1e6;
        const Contour c = *ContourBuilder({-4.2, -4.2})
                               .lineTo({-1.4, -0.4})
                               .cubicTo({-1.26, 0.4}, {-1.0, 0.4}, {-0.85, 0.0})
                               .lineTo({0, 0})
                               .arcTo({radius, radius}, std::tan(std::numbers::pi / 8.0))
                               .open();
        const PathOutcome out = extend(c, ContourEnd::End, {});
        QCOMPARE(out.result, R::Done);
        const Vec2 end = out.contours[0].end();
        QVERIFY2(end.x > -1.4 && end.x < -1.2, qPrintable(QString::number(end.x)));
    }

    // Review of M4-31. An S of two arcs with a kink as rounded numbers make it. They meet again
    // shortly before the start and are nowhere more than 0.0000004 mm apart until there.
    void extendNeverRoundToAnSWithATinyKink_data() {
        QTest::addColumn<double>("radius");
        QTest::newRow("100 mm") << 100.0;
        QTest::newRow("1 m") << 1e3;
        QTest::newRow("10 m") << 1e4;
        QTest::newRow("100 m") << 1e5;
    }
    void extendNeverRoundToAnSWithATinyKink() {
        QFETCH(double, radius);
        const double kink = -1.1e-3 / std::sqrt(radius);
        const Vec2 from = rotated({-radius * std::sin(0.5), radius * (std::cos(0.5) - 1.0)}, kink);
        const Contour c = *ContourBuilder(from)
                               .arcTo({0, 0}, -std::tan(0.125))
                               .arcTo({radius, radius}, std::tan(std::numbers::pi / 8.0))
                               .open();
        QCOMPARE(extend(c, ContourEnd::End, {}).result, R::NoBoundary);
    }

    // Review of M4-31. A line, 0.3 mm of an arc of almost the same size, and the arc. All that is
    // less than 0.000001 mm from the circle until the line crosses it 0.31 mm before the start.
    void extendNeverRoundToALineBeforeAShortArc() {
        const double radius = 1e3;
        const double other = 0.999 * radius;
        const double turn = 0.3 / other;
        const Vec2 joint{-other * std::sin(turn), other * (1.0 - std::cos(turn))};
        const Contour c =
            *ContourBuilder(joint - Vec2{std::cos(turn), -std::sin(turn)} * (0.4 * radius))
                 .lineTo(joint)
                 .arcTo({0, 0}, std::tan(turn / 4.0))
                 .arcTo({radius, radius}, std::tan(std::numbers::pi / 8.0))
                 .open();
        QCOMPARE(extend(c, ContourEnd::End, {}).result, R::NoBoundary);
    }

    // Second review of M4-31. Less is left of the circle than the line before the arc stays with
    // it: the two are found to meet in the middle, nearer to the tip than to the start.
    void extendNeverIntoAGapTheLineBeforeFills_data() {
        QTest::addColumn<double>("radius");
        QTest::newRow("1 m") << 1e3;
        QTest::newRow("10 m") << 1e4;
        QTest::newRow("1 km") << 1e6;
    }
    void extendNeverIntoAGapTheLineBeforeFills() {
        QFETCH(double, radius);
        const double gap = 0.5 * std::sqrt(2.0 * radius * tol::kSamePoint);
        const double sweep = 2.0 * std::numbers::pi - gap / radius;
        const Vec2 tip = Vec2{std::sin(sweep), 1.0 - std::cos(sweep)} * radius;
        const Contour c = *ContourBuilder(Vec2{-radius, 0.0})
                               .lineTo({0, 0})
                               .arcTo(tip, std::tan(sweep / 4.0))
                               .open();
        QCOMPARE(extend(c, ContourEnd::End, {}).result, R::NoBoundary);
        QCOMPARE(extend(c.reversed(), ContourEnd::Start, {}).result, R::NoBoundary);
    }

    // Less is left of the circle than twice the length of the short arc before, and the line before
    // that is on the circle too. Neither is in the way.
    void extendNeverIntoAGapAShortArcHalfFills_data() {
        extendNeverIntoAGapTheLineBeforeFills_data();
    }
    void extendNeverIntoAGapAShortArcHalfFills() {
        QFETCH(double, radius);
        const double together = std::sqrt(2.0 * radius * tol::kSamePoint);
        const double sweep = 2.0 * std::numbers::pi - 1.3 * together / radius;
        const Vec2 tip = Vec2{std::sin(sweep), 1.0 - std::cos(sweep)} * radius;
        const double other = 0.999 * radius;
        const double turn = 0.9 * together / other;
        const Vec2 joint = Vec2{-std::sin(turn), 1.0 - std::cos(turn)} * other;
        const Contour c =
            *ContourBuilder(joint - Vec2{std::cos(turn), -std::sin(turn)} * (0.4 * radius))
                 .lineTo(joint)
                 .arcTo({0, 0}, std::tan(turn / 4.0))
                 .arcTo(tip, std::tan(sweep / 4.0))
                 .open();
        QCOMPARE(extend(c, ContourEnd::End, {}).result, R::NoBoundary);
        QCOMPARE(extend(c.reversed(), ContourEnd::Start, {}).result, R::NoBoundary);
    }

    // The end of a quarter circle runs along a boundary on the same circle, to where that ends. It
    // does not stop half way round, at 225 degrees, where nothing is.
    void extendAlongAnArcOnItsCircle_data() {
        QTest::addColumn<double>("from");
        QTest::addColumn<double>("to");
        QTest::addColumn<double>("stop");
        QTest::newRow("begins before the end") << 60.0 << 300.0 << 300.0;
        QTest::newRow("begins at the end") << 90.0 << 300.0 << 300.0;
        QTest::newRow("almost to the start") << 60.0 << 359.0 << 359.0;
        QTest::newRow("less than half way") << 60.0 << 200.0 << 200.0;
        QTest::newRow("ends half way") << 60.0 << 225.0 << 225.0;
        QTest::newRow("begins half way") << 225.0 << 300.0 << 225.0;
        QTest::newRow("begins further on") << 100.0 << 300.0 << 100.0;
    }
    void extendAlongAnArcOnItsCircle() {
        QFETCH(double, from);
        QFETCH(double, to);
        QFETCH(double, stop);
        for (const double radius : {5.0, 1000.0}) {
            const auto on = [&](double degrees) {
                const double angle = degrees * std::numbers::pi / 180.0;
                return Vec2{std::cos(angle), std::sin(angle)} * radius;
            };
            const auto arc = [&](double a, double b) {
                return *ContourBuilder(on(a))
                            .arcTo(on(b), std::tan((b - a) * std::numbers::pi / 720.0))
                            .open();
            };
            const Contour quarter = arc(0.0, 90.0);
            for (const Contour& boundary : {arc(from, to), arc(from, to).reversed()}) {
                const PathOutcome out = extend(quarter, ContourEnd::End, {boundary});
                QCOMPARE(out.result, R::Done);
                QVERIFY(distance(out.contours[0].end(), on(stop)) < tol::kSamePoint);
                const PathOutcome back = extend(quarter.reversed(), ContourEnd::Start, {boundary});
                QCOMPARE(back.result, R::Done);
                QVERIFY(distance(back.contours[0].start(), on(stop)) < tol::kSamePoint);
            }
        }
    }
    // Only what runs along the circle goes on there: one that touches or crosses it half way round
    // is met.
    void extendStopsHalfWayRound() {
        const auto on = [](double radius) {
            return Vec2{std::cos(1.25 * std::numbers::pi), std::sin(1.25 * std::numbers::pi)} *
                   radius;
        };
        const Contour quarter =
            *ContourBuilder({100, 0}).arcTo({0, 100}, std::tan(std::numbers::pi / 8.0)).open();
        const Vec2 along = perpendicular(on(1.0)) * 50.0;
        const std::vector<Contour> boundaries{
            *ContourBuilder(on(100.0) - along).lineTo(on(100.0) + along).open(),
            *ContourBuilder(on(80.0)).lineTo(on(120.0)).open(), circle(on(80.0), 20.0),
            circle(on(120.0), 20.0)};
        for (const Contour& boundary : boundaries) {
            const PathOutcome out = extend(quarter, ContourEnd::End, {boundary});
            QCOMPARE(out.result, R::Done);
            // Where two touch, the last digit of the radius moves the place by its square root.
            QVERIFY(distance(out.contours[0].end(), on(100.0)) < 1e-5);
        }
    }

    // A boundary that goes almost all the way round and ends exactly half way: the end stops there,
    // though the boundary begins again a little further on and goes on to the start.
    void extendStopsWhereAnArcEndsHalfWayRound_data() {
        QTest::addColumn<double>("sweep");
        QTest::addColumn<double>("gap");
        QTest::newRow("quarter circle, 2 degrees") << 90.0 << 2.0;
        QTest::newRow("quarter circle, 30 degrees") << 90.0 << 30.0;
        QTest::newRow("quarter circle, 40 degrees") << 90.0 << 40.0;
        QTest::newRow("half circle, 15 degrees") << 180.0 << 15.0;
        QTest::newRow("three quarters, 10 degrees") << 270.0 << 10.0;
    }
    void extendStopsWhereAnArcEndsHalfWayRound() {
        QFETCH(double, sweep);
        QFETCH(double, gap);
        const double half = 180.0 + sweep / 2.0;
        for (const double side : {1.0, -1.0}) {
            const auto on = [&](double degrees) {
                const double angle = side * degrees * std::numbers::pi / 180.0;
                return Vec2{std::cos(angle), std::sin(angle)} * 100.0;
            };
            const auto arc = [&](double a, double b) {
                return *ContourBuilder(on(a))
                            .arcTo(on(b), side * std::tan((b - a) * std::numbers::pi / 720.0))
                            .open();
            };
            const Contour part = arc(0.0, sweep);
            const Contour boundary = arc(half + gap - 360.0, half);
            for (const Contour& b : {boundary, boundary.reversed()}) {
                const PathOutcome out = extend(part, ContourEnd::End, {b});
                QCOMPARE(out.result, R::Done);
                QVERIFY(distance(out.contours[0].end(), on(half)) < tol::kSamePoint);
                const PathOutcome back = extend(part.reversed(), ContourEnd::Start, {b});
                QCOMPARE(back.result, R::Done);
                QVERIFY(distance(back.contours[0].start(), on(half)) < tol::kSamePoint);
            }
        }
    }

    // The arc before is on the same circle and longer than what is left of it. The end is on it
    // already and meets nothing before its own start.
    void extendNeverIntoAGapOnAnArcOfItsCircle() {
        for (const double radius : {5.0, 1000.0}) {
            const auto on = [&](double angle) {
                return Vec2{std::cos(angle), std::sin(angle)} * radius;
            };
            const double sweep = 2.0 * std::numbers::pi - 0.2;
            const Contour c = *ContourBuilder(on(-0.5))
                                   .arcTo(on(0.0), std::tan(0.125))
                                   .arcTo(on(sweep), std::tan(sweep / 4.0))
                                   .open();
            QCOMPARE(extend(c, ContourEnd::End, {}).result, R::NoBoundary);
            QCOMPARE(extend(c.reversed(), ContourEnd::Start, {}).result, R::NoBoundary);
        }
    }

    // One that lies on the circle up to the start is met where it begins.
    void extendStopsAtAnArcOnItsCircle() {
        const auto on = [](double angle) { return Vec2{std::cos(angle), std::sin(angle)} * 100.0; };
        const Contour arc = *ContourBuilder(on(0.0)).arcTo(on(1.0), std::tan(0.25)).open();
        const Contour before = *ContourBuilder(on(-0.8)).arcTo(on(0.0), std::tan(0.2)).open();
        const PathOutcome out = extend(arc, ContourEnd::End, {before});
        QCOMPARE(out.result, PathResult::Done);
        QVERIFY(distance(out.contours[0].end(), on(-0.8)) < tol::kSamePoint);
    }

    // The same with coordinates as a file has them. They give the arc before a slightly other
    // radius, but it is the same circle still, and the end does not run through its first corner.
    void extendStopsAtAnArcOnItsCircleWhenRounded() {
        const Vec2 corner{-396.95947, 288.28173};
        const auto arcs = [&](ContourBuilder builder) {
            return *builder.arcTo({-394.6283, 289.21893}, std::tan(0.525221137 / 4.0))
                        .arcTo({-398.74817, 288.40114}, std::tan(5.38535701 / 4.0))
                        .open();
        };
        const Contour withALine = arcs(ContourBuilder({-397.1905, 290.20355}).lineTo(corner));
        for (const Contour& c : {withALine, arcs(ContourBuilder(corner))}) {
            const PathOutcome out = extend(c, ContourEnd::End, {});
            QCOMPARE(out.result, R::Done);
            QVERIFY(distance(out.contours[0].end(), corner) < 2.0 * tol::kSamePoint);
            const PathOutcome back = extend(c.reversed(), ContourEnd::Start, {});
            QCOMPARE(back.result, R::Done);
            QVERIFY(distance(back.contours[0].start(), corner) < 2.0 * tol::kSamePoint);
        }
    }

    // A boundary that rounding has moved about as far as tol::kSamePoint beside the circle begins
    // before the end and goes on past the place half way round, where nothing is.
    void extendAlongARoundedArcOnItsCircle() {
        const Vec2 centre{-51998.904512, -16168.052708};
        const auto on = [&](double angle) {
            const double at = 3.4042363392949082 + angle;
            const Vec2 p = centre + Vec2{std::cos(at), std::sin(at)} * 11.393088280291687;
            return Vec2{std::round(p.x * 1e6) / 1e6, std::round(p.y * 1e6) / 1e6};
        };
        const double from = 6.0905261695709889 - 2.0 * std::numbers::pi;
        const double to = 11.203770651584087 - 2.0 * std::numbers::pi;
        const Contour half = *ContourBuilder(on(0.0)).arcTo(on(std::numbers::pi), 1.0).open();
        const Contour boundary =
            *ContourBuilder(on(to)).arcTo(on(from), -std::tan((to - from) / 4.0)).open();
        const PathOutcome out = extend(half, ContourEnd::End, {boundary});
        QCOMPARE(out.result, R::Done);
        QVERIFY(distance(out.contours[0].end(), on(to)) < 2.0 * tol::kSamePoint);
    }

    // An arc that is almost closed, and a boundary that runs along the circle over all that is left
    // of it. Nothing begins or ends in the gap, however small it is.
    void extendAlongAnArcOverASmallGap_data() {
        QTest::addColumn<double>("gap");
        QTest::newRow("0.01 mm") << 0.01;
        QTest::newRow("0.022 mm") << 0.022;
        QTest::newRow("0.03 mm") << 0.03;
        QTest::newRow("0.038 mm") << 0.038;
        QTest::newRow("0.05 mm") << 0.05;
    }
    void extendAlongAnArcOverASmallGap() {
        QFETCH(double, gap);
        constexpr double kRadius = 100.0;
        const double left = gap / kRadius;
        const auto on = [&](double angle) {
            return Vec2{std::cos(angle), std::sin(angle)} * kRadius;
        };
        // The bulge of the arc from what is left, as its own angle is close to a full turn.
        const Contour almost =
            *ContourBuilder(on(0.0)).arcTo(on(-left), 1.0 / std::tan(left / 4.0)).open();
        const Contour boundary = *ContourBuilder(on(-1.0)).arcTo(on(1.0), std::tan(0.5)).open();
        for (const Contour& b : {boundary, boundary.reversed()}) {
            const PathResult result = extend(almost, ContourEnd::End, {b}).result;
            QCOMPARE(result, R::NoBoundary);
            const PathResult back = extend(almost.reversed(), ContourEnd::Start, {b}).result;
            QCOMPARE(back, R::NoBoundary);
        }
    }

    // From the review: a line, then short arcs of the circle of the last one, all rounded to six
    // decimals. Each alone could be a line, all together cannot. The corner is 0.86 nm off.
    void extendStopsAtShortArcsOnItsCircle() {
        constexpr double kShort = -0.00032836730959967032;
        const Contour spiral = *ContourBuilder({88.411673, 369.136163})
                                    .lineTo({89.293819, 369.199782})
                                    .arcTo({89.293405, 369.205576}, kShort)
                                    .arcTo({89.292999, 369.21137}, kShort)
                                    .arcTo({89.2926, 369.217164}, kShort)
                                    .arcTo({89.292209, 369.22296}, kShort)
                                    .arcTo({89.291826, 369.228755}, kShort)
                                    .arcTo({89.29145, 369.234552}, kShort)
                                    .arcTo({97.76691, 367.770604}, -1.2678850907669583)
                                    .open();
        const PathOutcome out = extend(spiral, ContourEnd::End, {});
        QCOMPARE(out.result, R::Done);
        QVERIFY(distance(out.contours[0].end(), {89.293819, 369.199782}) < 2.0 * tol::kSamePoint);
    }

    void joinInAnyOrderAndDirection() {
        const Contour a = polyline({{0, 0}, {1, 0}});
        const Contour b = polyline({{2, 0}, {1, 0}});
        const Contour c = polyline({{2, 0}, {3, 0}});
        const JoinOutcome abc = join({a, b, c}, 0.0);
        QCOMPARE(abc.contours.size(), std::size_t{1});
        QVERIFY(runs(abc.contours[0], {0, 0}, {3, 0}, 3));
        QCOMPARE(abc.sources, (std::vector<std::vector<std::size_t>>{{0, 1, 2}}));

        // The lowest input, c, keeps its direction.
        const JoinOutcome cab = join({c, a, b}, 0.0);
        QVERIFY(runs(cab.contours[0], {0, 0}, {3, 0}, 3));
        QCOMPARE(cab.sources, (std::vector<std::vector<std::size_t>>{{1, 2, 0}}));
        const JoinOutcome reversed = join({c.reversed(), a, b}, 0.0);
        QVERIFY(runs(reversed.contours[0], {3, 0}, {0, 0}, 3));
        QCOMPARE(reversed.sources, (std::vector<std::vector<std::size_t>>{{0, 2, 1}}));

        // Unjoined and closed inputs pass through in order.
        const JoinOutcome mixed = join({square(), polyline({{20, 0}, {30, 0}}), a, b}, 0.0);
        QCOMPARE(mixed.contours.size(), std::size_t{3});
        QCOMPARE(mixed.contours[0], square());
        QCOMPARE(mixed.sources, (std::vector<std::vector<std::size_t>>{{0}, {1}, {2, 3}}));
    }

    void joinClosesGapsAtTheMidpoint() {
        const Contour a = polyline({{0, 0}, {1, 0}});
        const Contour b = polyline({{1.004, 0}, {2, 0}});
        const JoinOutcome joined = join({a, b}, 0.01);
        QCOMPARE(joined.contours.size(), std::size_t{1});
        QVERIFY(near(joined.contours[0].segments()[0].end(), {1.002, 0}));
        QVERIFY(runs(joined.contours[0], {0, 0}, {2, 0}, 2));
        QCOMPARE(join({a, b}, 0.001).contours.size(), std::size_t{2});
        // Not finite or negative counts as 0.
        QCOMPARE(join({a, b}, NAN).contours.size(), std::size_t{2});
        QCOMPARE(join({a, b}, -1.0).contours.size(), std::size_t{2});
        // A gap within kSamePoint joins whatever the gap.
        QCOMPARE(join({a, polyline({{1 + 1e-7, 0}, {2, 0}})}, 0.0).contours.size(), std::size_t{1});
    }

    // Ends exactly as far apart as allowed, wherever they lie: the last digit must not decide.
    void joinAtTheLimit() {
        int joined = 0;
        for (int i = 0; i < 100; ++i) {
            const Vec2 at{10.3 + 0.7 * i, 5.1 + 1.3 * i};
            const Contour one = polyline({at - Vec2{9, 0}, at});
            const Contour next = polyline({at + Vec2{0.1, 0}, at + Vec2{9, 0}});
            joined += join({one, next}, 0.1).contours.size() == 1 ? 1 : 0;
        }
        QCOMPARE(joined, 100);
    }

    void joinClosesChains() {
        // Two half circles with a gap of 0.004 at (-5, 0).
        const Contour upper = *ContourBuilder({5, 0}).arcTo({-5, 0}, 1.0).open();
        const Contour lower = *ContourBuilder({-5, -0.004}).arcTo({5, 0}, 1.0).open();
        const JoinOutcome out = join({upper, lower}, 0.01);
        QCOMPARE(out.contours.size(), std::size_t{1});
        const Contour& ring = out.contours[0];
        QVERIFY(ring.closed());
        QCOMPARE(ring.segments().size(), std::size_t{2});
        for (const Segment& s : ring.segments())
            QCOMPARE(s.kind(), Segment::Kind::Arc);
        QVERIFY(near(ring.segments()[0].end(), {-5, -0.002}));
        QVERIFY(std::abs(ring.signedArea() - 25.0 * pi) < 0.1);

        // One contour whose own ends are within the gap.
        const Contour almost = polyline({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0.004}});
        const JoinOutcome self = join({almost}, 0.01);
        QVERIFY(self.contours[0].closed());
        QCOMPARE(self.contours[0].segments().size(), std::size_t{4});
        QVERIFY(near(self.contours[0].start(), {0, 0.002}));
    }

    void joinKeepsCubicsCubic() {
        const Contour curve = *ContourBuilder({0, 0}).cubicTo({1, 2}, {2, 2}, {3, 0}).open();
        const Contour line = polyline({{3.004, 0}, {5, 0}});
        const JoinOutcome out = join({curve, line}, 0.01);
        const Segment& c = out.contours[0].segments()[0];
        QCOMPARE(c.kind(), Segment::Kind::Cubic);
        QVERIFY(near(c.end(), {3.002, 0}));
        // The end's control point moved with it, so the end direction is the same.
        QVERIFY(near(c.control2(), {2.002, 2}));
        QVERIFY(near(c.control1(), {1, 2}));
    }

    void joinBridgesWhenMovingWouldCollapse() {
        // a's end and b's end are joined first, and both move to 0,0. The middle of the two starts
        // is there too, so moving them would make b a point. A line bridges instead.
        const Contour a = polyline({{-0.001, 0}, {-5, 0}, {-5, 5}, {0, 5}, {0, 0.002}});
        const Contour b = polyline({{0.001, 0}, {0, -0.002}});
        const JoinOutcome out = join({a, b}, 0.0, JoinRule::NearestOfTwo);
        QCOMPARE(out.contours.size(), std::size_t{1});
        QVERIFY(out.contours[0].closed());
        const auto& s = out.contours[0].segments();
        QCOMPARE(s.size(), std::size_t{6});
        const auto has = [&](const Segment& wanted) {
            return std::ranges::any_of(
                s, [&](const Segment& x) { return x == wanted || x.reversed() == wanted; });
        };
        QVERIFY(has(Segment::line({0, 0}, {0.001, 0})));
        QVERIFY(has(Segment::line({-0.001, 0}, {0.001, 0})));
    }

    // An arc of nearly a full circle keeps its size when its ends move by half the gap.
    void joinKeepsTheSizeOfLongArcs() {
        const double gap = 0.01;
        for (const double slot : {2.0, 0.02, 0.009, 1e-4}) {
            const Vec2 a{0, 0};
            const Vec2 b{0, slot};
            // The circle lies to the left, its middle at the height of the slot's.
            const double sweep = 2.0 * pi - 2.0 * std::asin(slot / 100.0);
            const Segment arc = Segment::arc(a, b, std::tan(sweep / 4.0));
            QVERIFY(std::abs(arc.radius() - 50.0) < 1e-6);
            const Contour loop = *Contour::fromSegments({arc}, false);
            const Contour below = polyline({{100, -0.007}, {0, -0.007}});
            const Contour above = polyline({{0, slot + 0.007}, {100, slot + 0.007}});
            const auto isRound = [&](const Contour& c, std::size_t from, std::size_t to) {
                for (std::size_t i = from; i < to; ++i)
                    // The line that closes a slot is a chord, so it lies inside the circle.
                    for (int k = 0; c.segments()[i].kind() == Segment::Kind::Arc && k <= 64; ++k) {
                        const double off =
                            distance(c.segments()[i].pointAt(k / 64.0), arc.centre()) - 50.0;
                        if (std::abs(off) > gap)
                            return false;
                    }
                return true;
            };
            // At the start, at the end, at both, and in the other direction.
            for (const auto& [parts, arcs] :
                 std::vector<std::pair<std::vector<Contour>, std::size_t>>{
                     {{below, loop}, 2},
                     {{below, loop.reversed()}, 2},
                     {{below, loop, above}, 2}}) {
                // At a narrow slot the arc's own ends are near each other, and a third one makes it
                // unclear which belong together, unless it is asked for the nearest of two.
                const bool isNarrow = slot < gap;
                if (isNarrow)
                    QCOMPARE(join(parts, gap).contours.size(), parts.size());
                if (isNarrow && parts.size() > 2)
                    continue;
                const JoinOutcome out =
                    join(parts, gap, isNarrow ? JoinRule::NearestOfTwo : JoinRule::OnlyPairs);
                QCOMPARE(out.contours.size(), std::size_t{1});
                const Contour& c = out.contours[0];
                QCOMPARE(c.segments().size(), parts.size() - 1 + arcs);
                QVERIFY(isRound(c, 1, 1 + arcs));
            }
            // Closed onto itself: by moving its ends, or by a line.
            const Contour closed = close(loop, gap).contours[0];
            QVERIFY(closed.closed());
            QVERIFY(isRound(closed, 0, closed.segments().size()));
        }
        // Nothing is cut when the ends meet exactly.
        const Contour loop = *Contour::fromSegments({Segment::arc({0, 0}, {0, 2}, 40.0)}, false);
        const JoinOutcome out = join({polyline({{9, 0}, {0, 0}}), loop}, gap);
        QCOMPARE(out.contours[0].segments().size(), std::size_t{2});
    }

    // Its two ends are always near each other.
    void joinLeavesShortChainsOpen() {
        const Contour tiny = polyline({{0, 0}, {0.004, 0}});
        const Contour next = polyline({{0.004, 0}, {0.008, 0}});
        QVERIFY(!join({tiny}, 0.01).contours[0].closed());
        const JoinOutcome two = join({tiny, next}, 0.01, JoinRule::NearestOfTwo);
        QCOMPARE(two.contours.size(), std::size_t{1});
        QVERIFY(!two.contours[0].closed());
        // Shorter than the gap all round, and longer.
        QVERIFY(!join({polyline({{0, 0}, {0.004, 0}, {0.002, 0.0015}, {0, 0}})}, 0.01)
                     .contours[0]
                     .closed());
        QVERIFY(join({polyline({{0, 0}, {0.006, 0}, {0.003, 0.004}, {0, 0}})}, 0.01)
                    .contours[0]
                    .closed());
        // Each part is shorter than the gap, but not the chain.
        QVERIFY(join({polyline({{0, 0}, {0.006, 0}}),
                      polyline({{0.006, 0}, {0.005, 0.004}, {0, 0.003}})},
                     0.01, JoinRule::NearestOfTwo)
                    .contours[0]
                    .closed());
        QVERIFY(join({polyline({{0, 0}, {5, 0}}), polyline({{5, 0}, {5, 3}, {0, 0.001}})}, 0.01)
                    .contours[0]
                    .closed());
    }

    // A corner of two is joined; where a third end is near, nobody guesses.
    void joinOnlyPairs() {
        const auto only = [](const std::vector<Contour>& contours, double gap = 0.01) {
            return join(contours, gap, JoinRule::OnlyPairs);
        };
        const Contour a = polyline({{0, 0}, {10, 0}});
        const Contour b = polyline({{10, 0.005}, {10, 10}});
        const Contour c = polyline({{0, 10}, {10, 10}});
        const Contour d = polyline({{0, 10}, {0, 0}});
        const JoinOutcome square = only({a, b, c, d});
        QCOMPARE(square.contours.size(), std::size_t{1});
        QVERIFY(square.contours[0].closed());
        QCOMPARE(square.contours[0].segments().size(), std::size_t{4});
        QVERIFY(square.crowded.empty() && square.doubled.empty());

        // A tee at (10, 0): the other corners are still joined.
        const Contour tee = polyline({{10, 0}, {20, 0}});
        const JoinOutcome open = only({a, b, c, d, tee});
        QCOMPARE(open.contours.size(), std::size_t{2});
        QVERIFY(!open.contours[0].closed());
        QCOMPARE(open.contours[0].segments().size(), std::size_t{4});
        QCOMPARE(open.sources[1], std::vector<std::size_t>{4});
        QCOMPARE(open.crowded.size(), std::size_t{1});
        QVERIFY(distance(open.crowded[0], {10, 0}) < 0.01);

        // In a row the middle one has two near it, and the outer ones only the middle one.
        const JoinOutcome row = only({polyline({{0, 0}, {0, 9}}), polyline({{0.008, 0}, {5, -9}}),
                                      polyline({{0.016, 0}, {9, 0}})});
        QCOMPARE(row.contours.size(), std::size_t{3});
        QCOMPARE(row.crowded.size(), std::size_t{1});
        QVERIFY(near(row.crowded[0], {0.008, 0}));

        // Closed contours have no ends, and nothing is near without a gap.
        QCOMPARE(only({a, polygon({{10, 0}, {12, 0}, {12, 3}}), b}).contours.size(),
                 std::size_t{2});
        QCOMPARE(only({a, b}, 0.0).contours.size(), std::size_t{2});
        // Its own two ends are near each other, and the next one's too.
        const JoinOutcome crumb =
            only({polyline({{0, 0}, {0.004, 0}}), polyline({{0, 0}, {9, 0}})});
        QCOMPARE(crumb.contours.size(), std::size_t{2});
        QCOMPARE(crumb.crowded.size(), std::size_t{1});
        QVERIFY(!only({polyline({{0, 0}, {0.004, 0}})}).contours[0].closed());
    }

    // Also far out and across the borders of whatever the ends are sorted into.
    void joinOnlyPairsAnywhere() {
        std::mt19937 random(5);
        std::uniform_real_distribution<double> place(-1.0, 1.0);
        for (const double size : {1.0, 1000.0, 1e8})
            for (int round = 0; round < 200; ++round) {
                const Vec2 p{place(random) * size, place(random) * size};
                const double angle = place(random) * pi;
                const Vec2 q = p + 0.0099 * Vec2{std::cos(angle), std::sin(angle)};
                const Vec2 r = p + 0.0102 * Vec2{std::cos(angle), std::sin(angle)};
                const Contour first = polyline({p + Vec2{0, 7}, p});
                QCOMPARE(join({first, polyline({q, q + Vec2{7, 0}})}, 0.01, JoinRule::OnlyPairs)
                             .contours.size(),
                         std::size_t{1});
                QCOMPARE(join({first, polyline({r, r + Vec2{7, 0}})}, 0.01, JoinRule::OnlyPairs)
                             .contours.size(),
                         std::size_t{2});
            }
    }

    // Two of the same on top of each other would make a contour without area.
    void joinOnlyPairsThatCrossAgain() {
        // The curve goes through the line halfway, but the two are not one line drawn twice.
        const Contour wave = *ContourBuilder({10, 0}).cubicTo({20, 9}, {30, -9}, {40, 0}).open();
        const JoinOutcome made =
            join({polyline({{60, 0}, {10, 0}}), wave}, 0.01, JoinRule::OnlyPairs);
        QCOMPARE(made.doubled.size(), std::size_t{0});
        QCOMPARE(made.contours.size(), std::size_t{1});
    }

    void joinOnlyPairsThatCrossTwiceMore() {
        // The curve is on the line at a quarter and at three quarters, and 1.25 mm off halfway.
        const Contour wave = *ContourBuilder({0, 0})
                                  .cubicTo({40.0 / 3, 2.5}, {80.0 / 3, -25.0 / 3}, {40, 7.5})
                                  .open();
        QVERIFY(near(wave.segments()[0].pointAt(0.25), {10, 0}));
        QVERIFY(near(wave.segments()[0].pointAt(0.75), {30, 0}));
        const JoinOutcome made =
            join({polyline({{60, 0}, {0, 0}}), wave}, 0.01, JoinRule::OnlyPairs);
        QCOMPARE(made.doubled.size(), std::size_t{0});
        QCOMPARE(made.contours.size(), std::size_t{1});
    }

    // At the nearest point of a copy a tight bend goes another way.
    void joinOnlyPairsLeavesDoubledBends() {
        for (const double high : {10.0, 2.0})
            for (const double off : {0.0, 0.0005, 0.001, 0.005, 0.009})
                for (const bool isTurned : {false, true}) {
                    const auto bend = [&](double y) {
                        return *ContourBuilder({0, y})
                                    .cubicTo({40, y}, {40, high + y}, {0, high + y})
                                    .open();
                    };
                    const Contour copy = isTurned ? bend(off).reversed() : bend(off);
                    const JoinOutcome made = join({bend(0), copy}, 0.01, JoinRule::OnlyPairs);
                    QCOMPARE(made.contours.size(), std::size_t{2});
                    QCOMPARE(made.doubled.size(), std::size_t{2});
                }
    }

    void joinOnlyPairsLeavesDoubledLines() {
        const auto only = [](const std::vector<Contour>& contours) {
            return join(contours, 0.01, JoinRule::OnlyPairs);
        };
        const Contour line = polyline({{0, 0}, {10, 0}});
        const Contour halves = polyline({{10, 0.002}, {5, 0.002}, {0, 0.002}});
        const Contour arc = *Contour::fromSegments({Segment::arc({0, 0}, {10, 0}, 0.4)}, false);
        const Contour cubic =
            *Contour::fromSegments({Segment::cubic({0, 0}, {3, 4}, {7, 4}, {10, 0})}, false);
        for (const auto& [x, y] : {std::pair{line, line},
                                   {line, line.reversed()},
                                   {line, halves},
                                   {halves, line},
                                   {arc, arc},
                                   {arc, arc.reversed()},
                                   {cubic, cubic},
                                   {cubic.reversed(), cubic}}) {
            const JoinOutcome out = only({x, y});
            QCOMPARE(out.contours.size(), std::size_t{2});
            QCOMPARE(out.contours[0], x);
            QCOMPARE(out.contours[1], y);
            QCOMPARE(out.doubled.size(), std::size_t{2});
            QVERIFY(out.crowded.empty());
        }
        // One line partly over the other, from the same end.
        const JoinOutcome part =
            only({line, polyline({{0, 0}, {-3, 0}}), polyline({{10, 0}, {4, 0}})});
        QCOMPARE(part.contours.size(), std::size_t{2});
        QCOMPARE(part.sources[0], (std::vector<std::size_t>{1, 0}));
        QCOMPARE(part.doubled.size(), std::size_t{1});
        QVERIFY(near(part.doubled[0], {10, 0}));

        // What only looks like it: an arc and its chord, a sharp corner, a straight run, short
        // pieces, and a loop of one segment.
        QVERIFY(only({arc, line}).contours[0].closed());
        QVERIFY(only({cubic, line}).contours[0].closed());
        QCOMPARE(only({line, polyline({{10, 0}, {0, 0.5}})}).contours.size(), std::size_t{1});
        QCOMPARE(only({line, polyline({{10, 0}, {25, 0}})}).contours.size(), std::size_t{1});
        QCOMPARE(only({line, polyline({{10, 0}, {10, 0.015}})}).contours.size(), std::size_t{1});
        QCOMPARE(only({polyline({{0, 0}, {0.012, 0}}), polyline({{0.012, 0}, {0.024, 0}})})
                     .contours.size(),
                 std::size_t{1});
        const Contour loop =
            *Contour::fromSegments({Segment::cubic({0, 0}, {30, 20}, {-30, 20}, {0, 0})}, false);
        QVERIFY(only({loop}).contours[0].closed());
        QVERIFY(only({*Contour::fromSegments({Segment::arc({0, 0}, {0, 0.004}, 5000.0)}, false)})
                    .contours[0]
                    .closed());
    }

    void closeAtTheLimit() {
        int within = 0;
        for (int i = 0; i < 100; ++i) {
            const Vec2 at{10.3 + 0.7 * i, 5.1 + 1.3 * i};
            const PathOutcome closed = close(
                polyline({at, at + Vec2{9, 0}, at + Vec2{9, 9}, at + Vec2{0.1, 0}}), 0.1);
            within += closed.contours[0].segments().size() == 3 ? 1 : 0;
        }
        QCOMPARE(within, 100);
    }

    void closeWithinAndBeyondTheGap() {
        const Contour almost = polyline({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0.004}});
        const PathOutcome within = close(almost, 0.01);
        QCOMPARE(within.result, R::Done);
        QVERIFY(within.contours[0].closed());
        QCOMPARE(within.contours[0].segments().size(), std::size_t{4});
        QVERIFY(near(within.contours[0].start(), {0, 0.002}));

        const PathOutcome beyond = close(polyline({{0, 0}, {10, 0}, {10, 10}}), 0.01);
        QCOMPARE(beyond.contours[0].segments().size(), std::size_t{3});
        QVERIFY(near(beyond.contours[0].signedArea(), 50.0));
        QCOMPARE(close(square(), 0.01).result, R::Closed);

        // One arc short of a full circle by 0.001 rad, 0.005 at its ends: it is
        // halved, so that moving both its ends does not leave a point. Both halves
        // keep their bulge, so the gap spreads round the circle and the shape moves
        // by less than half of it.
        const double sweep = 2.0 * pi - 0.001;
        const Contour nearly =
            *ContourBuilder({5, 0}).arcTo(rotated(Vec2{5, 0}, sweep), std::tan(sweep / 4.0)).open();
        const PathOutcome ring = close(nearly, 0.01);
        QCOMPARE(ring.contours[0].segments().size(), std::size_t{2});
        QVERIFY(ring.contours[0].closed());
        for (const Segment& s : ring.contours[0].segments())
            for (int k = 0; k <= 64; ++k)
                QVERIFY(std::abs(length(s.pointAt(k / 64.0)) - 5.0) < 0.0025);
    }

    void closeWithALineOrACurveOrByMoving() {
        const Contour hook = polyline({{0, 0}, {10, 0}, {10, 10}, {0, 10}});
        const Contour moved = close(hook, 0.01, Bridge::Move).contours[0];
        QVERIFY(near(moved.start(), {0, 5}));
        QCOMPARE(moved.segments().size(), std::size_t{3});
        const Contour lined = close(hook, 0.01, Bridge::Line).contours[0];
        QVERIFY(near(lined.signedArea(), 100.0));
        const Contour curved = close(hook, 0.01, Bridge::Curve).contours[0];
        QCOMPARE(curved.segments().size(), std::size_t{4});
        QVERIFY(near(curved.start(), {0, 0}));
        const Segment& curve = curved.segments().back();
        QVERIFY(near(curve.startDirection(), {-1, 0}));
        QVERIFY(near(curve.endDirection(), {1, 0}));
        // Between two parallel lines it is half a circle, as near as one cubic can be: the
        // well-known error is 1.8 % of the radius for the half, on both sides of the arc.
        for (int k = 0; k <= 64; ++k)
            QVERIFY(std::abs(distance(curve.pointAt(k / 64.0), {0, 5}) - 5.0) < 0.1);

        // Within the gap both ends are moved, whatever was asked for.
        const Contour almost = polyline({{0, 0}, {10, 0}, {10, 10}, {0, 0.5}});
        for (const Bridge bridge : {Bridge::Move, Bridge::Line, Bridge::Curve})
            QVERIFY(near(close(almost, 1.0, bridge).contours[0].start(), {0, 0.25}));
        QCOMPARE(close(square(), 0.01, Bridge::Curve).result, R::Closed);
        // Its ends run along one line and point away from each other.
        QCOMPARE(close(polyline({{0, 0}, {10, 0}}), 0.01, Bridge::Curve).result, R::NoCurve);
    }

    // A curve in place of a part of a circle is that part, almost.
    void curveIsNearlyAnArc() {
        for (const double sweep : {0.1, 0.5 * pi, 0.75 * pi}) {
            // What is missing is centred on the x axis.
            const double half = sweep / 2.0;
            const Vec2 from = rotated(Vec2{10, 0}, half);
            const Vec2 to = rotated(Vec2{10, 0}, -half);
            const Contour rest =
                *ContourBuilder(from).arcTo(to, std::tan((2.0 * pi - sweep) / 4.0)).open();
            for (const Contour& each : {rest, rest.reversed()}) {
                const Contour whole = close(each, 0.01, Bridge::Curve).contours[0];
                const Segment& curve = whole.segments().back();
                QCOMPARE(curve.kind(), Segment::Kind::Cubic);
                QVERIFY(length(curve.startDirection() - each.segments().back().endDirection()) <
                        kSlack);
                QVERIFY(length(curve.endDirection() - each.segments().front().startDirection()) <
                        kSlack);
                for (int k = 0; k <= 64; ++k)
                    QVERIFY(std::abs(length(curve.pointAt(k / 64.0)) - 10.0) < 0.04);
            }
        }
    }

    // The ends turn by different angles. Which of them comes first makes no difference.
    void curveIsTheSameFromBothSides() {
        // One end goes on straight and the other one turns by a right angle.
        const Contour open = polyline({{10, 0}, {10, 10}, {-20, 10}, {-20, 0}, {-10, 0}});
        const auto curveOf = [](const Contour& contour) {
            return close(contour, 0.01, Bridge::Curve).contours.at(0).segments().back();
        };
        const Segment curve = curveOf(open);
        const Segment back = curveOf(open.reversed()).reversed();
        QCOMPARE(curve.kind(), Segment::Kind::Cubic);
        QVERIFY(near(curve.control1(), back.control1()) && near(curve.control2(), back.control2()));
    }

    // Both ends point away from each other, almost exactly. The curve turns round behind each of
    // them, but not far away.
    void curveStaysNear() {
        for (const double tilt : {0.001, 0.1, 1.0}) {
            const Contour open = polyline({{20, 0}, {15, 0}, {15, 20}, {5, 20}, {5, tilt}, {0, 0}});
            const Contour whole = close(open, 0.01, Bridge::Curve).contours.at(0);
            const Bounds box = whole.segments().back().bounds();
            QVERIFY(box.width() < 60 && box.height() < 60);
        }
    }

    // Two ends on one line, of which one points away: a line between them would run over it.
    void noCurveBackOverAnEnd() {
        const Contour a = polyline({{0, 0}, {10, 0}});
        const Contour b = polyline({{20, 0}, {15, 0}, {15, 30}});
        for (const Contour& one : {a, a.reversed()})
            for (const Contour& other : {b, b.reversed()})
                for (const bool swapped : {false, true}) {
                    const JoinOutcome made =
                        join(swapped ? std::vector{other, one} : std::vector{one, other}, 0.01,
                             JoinRule::NearestOfTwo, Bridge::Curve);
                    QCOMPARE(made.contours.size(), std::size_t{2});
                    QCOMPARE(made.straight.size(), std::size_t{1});
                    QVERIFY(near(made.straight[0], {15, 0}));
                }
    }

    // Two contours, each drawn either way round, given in either order: the same shape.
    void joinTheNearestOfTwo() {
        const Contour low = polyline({{0, 0}, {10, 0}});
        const Contour high = polyline({{30, 40}, {30, 10}});
        for (const Contour& a : {low, low.reversed()})
            for (const Contour& b : {high, high.reversed()})
                for (const bool swapped : {false, true}) {
                    const std::vector<Contour> both =
                        swapped ? std::vector{b, a} : std::vector{a, b};
                    const auto joined = [&](Bridge bridge) {
                        const JoinOutcome made = join(both, 0.01, JoinRule::NearestOfTwo, bridge);
                        const Contour& c = made.contours.at(0);
                        return made.contours.size() == 1 && c.start().x > c.end().x ? c.reversed()
                                                                                    : c;
                    };
                    const Contour moved = joined(Bridge::Move);
                    QCOMPARE(moved.segments().size(), std::size_t{2});
                    QVERIFY(near(moved.segments()[0].end(), {20, 5}));
                    const Contour lined = joined(Bridge::Line);
                    QVERIFY(runs(lined, {0, 0}, {30, 40}, 40 + std::hypot(20.0, 10.0)));
                    const Contour curved = joined(Bridge::Curve);
                    QCOMPARE(curved.segments().size(), std::size_t{3});
                    QVERIFY(near(curved.segments()[1].startDirection(), {1, 0}));
                    QVERIFY(near(curved.segments()[1].endDirection(), {0, 1}));
                }
    }

    // The way back may turn elsewhere, be cut in other places and lie within the tolerance.
    void enclosesNothingRunsBack() {
        QVERIFY(enclosesNothing(polygon({{0, 0}, {10, 0}, {10, 10}, {10, 0}, {5, 0}})));
        // Three arms, and one of them in two steps.
        QVERIFY(enclosesNothing(
            polygon({{0, 0}, {10, 0}, {10, 10}, {10, 4}, {10, 0}, {17, -3}, {10, 0}, {3, 0}})));
        const auto out = Segment::arc({0, 0}, {10, 0}, 0.7);
        const auto [half, otherHalf] = out.reversed().split(0.3);
        QVERIFY(enclosesNothing(*Contour::fromSegments({out, half, otherHalf}, true)));
        const auto curve = Segment::cubic({0, 0}, {0, 8}, {9, -5}, {10, 3});
        const auto [first, second] = curve.reversed().split(0.6);
        QVERIFY(enclosesNothing(*Contour::fromSegments({curve, first, second}, true)));
        QVERIFY(
            enclosesNothing(polygon({{0, 0}, {10, 0}, {10, 10}, {10.0005, 0.0005}, {5, 0.0005}})));
        // All the way round and back again.
        const std::vector<Segment> round = square().segments();
        std::vector<Segment> both = round;
        for (auto s = round.rbegin(); s != round.rend(); ++s)
            both.push_back(s->reversed());
        QVERIFY(enclosesNothing(*Contour::fromSegments(both, true)));
    }

    void enclosesSomething() {
        QVERIFY(!enclosesNothing(square()));
        QVERIFY(!enclosesNothing(circle({0, 0}, 5)));
        // Twice round the same way, a figure eight, and a square with an arm.
        const std::vector<Segment> round = square().segments();
        std::vector<Segment> twice = round;
        twice.insert(twice.end(), round.begin(), round.end());
        QVERIFY(!enclosesNothing(*Contour::fromSegments(twice, true)));
        QVERIFY(!enclosesNothing(polygon({{0, 0}, {10, 10}, {10, 0}, {0, 10}})));
        QVERIFY(
            !enclosesNothing(polygon({{0, 0}, {10, 0}, {10, 10}, {20, 10}, {10, 10}, {0, 10}})));
        // A long arm with something small at its end.
        QVERIFY(!enclosesNothing(polygon({{0, 0}, {100, 0}, {100, 0.1}, {100.1, 0}, {100, 0}})));
        // Thin ones: a lens 0.01 high, and a strip.
        QVERIFY(!enclosesNothing(*Contour::fromSegments(
            {Segment::arc({0, 0}, {10, 0}, 0.001), Segment::arc({10, 0}, {0, 0}, 0.001)}, true)));
        QVERIFY(!enclosesNothing(polygon({{0, 0}, {10, 0}, {10, 0.003}, {0, 0.003}})));
        // Smaller than the tolerance, far from the origin too.
        for (const double size : {1e-2, 1e-3, 1e-4})
            for (const Vec2 at : {Vec2{0, 0}, Vec2{3000, -2000}})
                QVERIFY(!enclosesNothing(
                    polygon({at, at + Vec2{size, 0}, at + Vec2{size, size}, at + Vec2{0, size}})));
    }

    // It looks at many pairs and gives up, instead of taking hours.
    // The limits path.h names.
    void enclosesNothingUpToItsLimits() {
        // Out and back over a wave of curves.
        const auto wave = [](int count) {
            std::vector<Segment> all;
            for (int i = 0; i < count; ++i)
                all.push_back(Segment::cubic({2.0 * i, 0}, {2.0 * i + 0.6, 3}, {2.0 * i + 1.4, -3},
                                             {2.0 * i + 2, 0}));
            for (int i = count; i-- > 0;)
                all.push_back(all[std::size_t(i)].reversed());
            return *Contour::fromSegments(std::move(all), true);
        };
        QVERIFY(enclosesNothing(wave(1000)));
        // One curve again and again.
        const Segment curve = Segment::cubic({0, 0}, {3, 7}, {6, -5}, {10, 3});
        const auto again = [&](int count) {
            std::vector<Segment> all;
            for (int i = 0; i < count; ++i) {
                all.push_back(curve);
                all.push_back(curve.reversed());
            }
            return *Contour::fromSegments(std::move(all), true);
        };
        QVERIFY(enclosesNothing(again(20)));

        // A zigzag and the way back 0.0005 mm beside it.
        const auto zigzag = [](int turns) {
            std::vector<Vec2> points;
            for (int i = 0; i <= turns + 1; ++i)
                points.push_back({5.0 * i, i % 2 == 0 ? 0.0 : 10.0});
            for (int i = turns + 1; i >= 0; --i)
                points.push_back({5.0 * i, (i % 2 == 0 ? 0.0 : 10.0) + 0.0005});
            ContourBuilder outline(points.front());
            for (std::size_t i = 1; i < points.size(); ++i)
                outline.lineTo(points[i]);
            return *outline.close();
        };
        QVERIFY(enclosesNothing(zigzag(3)));
        QVERIFY(!enclosesNothing(zigzag(100)));

        // A loop on the way back, by its way round.
        const auto withLoop = [](double size, double loop) {
            const double side = loop / 4.0;
            return polygon({{0, 0},
                            {size, 0},
                            {size, side},
                            {size + side, side},
                            {size + side, 0},
                            {size, 0}});
        };
        QVERIFY(enclosesNothing(withLoop(1.0, 0.9 * tol::kJoinGap)));
        QVERIFY(!enclosesNothing(withLoop(1.0, 1.1 * tol::kJoinGap)));
        QVERIFY(!enclosesNothing(withLoop(0.01, 0.5 * tol::kJoinGap)));
    }

    void enclosesNothingEndsSoon() {
        std::vector<Segment> segments;
        const auto there = Segment::arc({0, 0}, {10, 0}, 0.5);
        for (int i = 0; i < 2'000; ++i) {
            segments.push_back(there);
            segments.push_back(there.reversed());
        }
        QVERIFY(!enclosesNothing(*Contour::fromSegments(std::move(segments), true)));
    }

    // Ends that would meet to close something without an area stay apart where the gap is widest.
    void joinClosesNothingWithoutAnArea() {
        const Contour bent = *ContourBuilder({0, 0}).arcTo({5, 5}, 0.4).arcTo({10, 0}, -0.4).open();
        const JoinOutcome one = join({bent}, 11.0);
        QCOMPARE(one.contours, std::vector{bent});
        QCOMPARE(one.doubled.size(), std::size_t{1});
        QVERIFY(near(one.doubled[0], {5, 0}));
        // The same line drawn twice, the second one in two parts and with a small gap.
        const Contour whole = polyline({{0, 0}, {10, 0}, {10, 10}});
        for (const Bridge bridge : {Bridge::Move, Bridge::Line}) {
            const JoinOutcome made =
                join({polyline({{0, 0}, {10, 0}}),
                      polyline({{10, 0}, {4, 0}, {4, 8}, {4, 0.001}, {0, 0.001}})},
                     0.5, JoinRule::OnlyPairs, bridge);
            for (const Contour& contour : made.contours)
                QVERIFY(!contour.closed());
        }
        // These have an area.
        QVERIFY(join({*ContourBuilder({0, 0}).arcTo({5, 5}, 0.4).arcTo({10, 0}, 0.4).open()}, 11.0)
                    .contours[0]
                    .closed());
        QVERIFY(join({whole}, 15.0, JoinRule::OnlyPairs, Bridge::Line).contours[0].closed());
    }

    void joinTheNearestGuessesNothing() {
        const auto nearest = [](const std::vector<Contour>& two, Bridge bridge = Bridge::Line) {
            return join(two, 0.01, JoinRule::NearestOfTwo, bridge);
        };
        // Side by side: the left pair, and of pairs above each other the lower one.
        const Contour left =
            nearest({polyline({{0, 0}, {10, 0}}), polyline({{0, 5}, {10, 5}})}).contours.at(0);
        QVERIFY(near(left.start().x, 10.0) && near(left.end().x, 10.0));
        const Contour lower =
            nearest({polyline({{0, 0}, {0, 10}}), polyline({{5, 0}, {5, 10}})}).contours.at(0);
        QVERIFY(near(lower.start().y, 10.0) && near(lower.end().y, 10.0));
        // One end between the two others.
        const JoinOutcome between =
            nearest({polyline({{0, 0}, {10, 0}}), polyline({{15, 5}, {40, 0}, {15, -5}})});
        QCOMPARE(between.contours.size(), std::size_t{2});
        QCOMPARE(between.crowded.size(), std::size_t{1});
        // The same line twice, which shows at both ends.
        const Contour line = polyline({{0, 0}, {10, 0}});
        const JoinOutcome twice = nearest({line, line.reversed()});
        QCOMPARE(twice.contours.size(), std::size_t{2});
        QCOMPARE(twice.doubled.size(), std::size_t{2});
        // One upon the other, but further along: joined, it would run back over itself.
        const JoinOutcome along = nearest({line, polyline({{1, 0}, {30, 0}})});
        QCOMPARE(along.contours.size(), std::size_t{2});
        QCOMPARE(along.doubled.size(), std::size_t{1});
        // A difference too small to be meant does not decide which pair it is.
        const Contour even = nearest({line, polyline({{0, 5.0000005}, {10, 5}})}).contours.at(0);
        QVERIFY(near(even.start().x, 10.0) && near(even.end().x, 10.0));
        // Along one line: a curve is a line there, but only if the ends point at each other.
        const JoinOutcome ahead = nearest({line, polyline({{20, 0}, {30, 0}})}, Bridge::Curve);
        QCOMPARE(ahead.contours.at(0).segments()[1].kind(), Segment::Kind::Line);
        const JoinOutcome past = nearest({line, polyline({{7, 0}, {30, 0}})}, Bridge::Curve);
        QCOMPARE(past.contours.size(), std::size_t{2});
        QCOMPARE(past.straight.size(), std::size_t{1});
        // Not two.
        QCOMPARE(nearest({line}).contours.size(), std::size_t{1});
        QCOMPARE(nearest({line, square()}).contours.size(), std::size_t{2});
        const Contour third = polyline({{50, 50}, {60, 60}});
        QCOMPARE(nearest({line, polyline({{20, 0}, {30, 0}}), third}).contours.size(),
                 std::size_t{3});
    }

    // Ends that meet get nothing between them, and if the others meet too, the two close.
    void joinTheNearestThatMeet() {
        const std::vector<Contour> two = {polyline({{0, 0}, {10, 0}, {10, 10}}),
                                          polyline({{0, 0.004}, {0, 10}, {10, 10}})};
        for (const Bridge bridge : {Bridge::Move, Bridge::Line, Bridge::Curve}) {
            const JoinOutcome made = join(two, 0.0, JoinRule::NearestOfTwo, bridge);
            QCOMPARE(made.contours.size(), std::size_t{1});
            QVERIFY(made.contours[0].closed());
            QCOMPARE(made.contours[0].segments().size(), std::size_t{4});
        }
    }

    // Other ends are moved first, and that can turn a short line onto the line behind the gap.
    // Then the curve between them is there no more, and only this place stays apart.
    void curveGoneAfterMoving() {
        const Contour below = polyline({{0, -10}, {0, -0.005}});
        const Contour turned = polyline({{0, 0.005}, {10, 0}});
        const JoinOutcome three = join({below, turned, polyline({{7, 0}, {30, 0}})}, 3.5,
                                       JoinRule::OnlyPairs, Bridge::Curve);
        QCOMPARE(three.contours.size(), std::size_t{2});
        QVERIFY(runs(three.contours[0], {0, -10}, {10, 0}, 20.0));
        QCOMPARE(three.straight.size(), std::size_t{1});
        QVERIFY(near(three.straight[0], {8.5, 0}));
        // In a ring the one that stays apart is where the contour then begins and ends.
        const JoinOutcome ring =
            join({below, turned, polyline({{7, 0}, {30, 0}, {30, -10}, {0, -10}})}, 3.5,
                 JoinRule::OnlyPairs, Bridge::Curve);
        QCOMPARE(ring.contours.size(), std::size_t{1});
        QVERIFY(runs(ring.contours[0], {7, 0}, {10, 0}, 83.0));
        QCOMPARE(ring.sources[0], (std::vector<std::size_t>{2, 0, 1}));
        QCOMPARE(ring.straight.size(), std::size_t{1});
        QVERIFY(near(ring.straight[0], {8.5, 0}));
        // Also where the last one meets the first.
        const JoinOutcome last =
            join({polyline({{7, 0}, {30, 0}, {30, -10}, {0, -10}}), below, turned}, 3.5,
                 JoinRule::OnlyPairs, Bridge::Curve);
        QCOMPARE(last.contours.size(), std::size_t{1});
        QVERIFY(runs(last.contours[0], {7, 0}, {10, 0}, 83.0));
        QCOMPARE(last.straight.size(), std::size_t{1});
        QVERIFY(near(last.straight[0], {8.5, 0}));
    }

    // The arc is cut in the middle to move its start, which comes after the gap at its end.
    void lineBehindACutArc() {
        const Contour arc = *ContourBuilder({0, 0}).arcTo({10, 0}, 1.5).open();
        const JoinOutcome made = join({arc, polyline({{10, 5}, {5, 20}, {0, 0.005}})}, 6.0,
                                      JoinRule::OnlyPairs, Bridge::Line);
        QCOMPARE(made.contours.size(), std::size_t{1});
        QVERIFY(made.contours[0].closed());
        const auto& segments = made.contours[0].segments();
        QCOMPARE(segments.size(), std::size_t{5});
        QCOMPARE(segments[1].kind(), Segment::Kind::Arc);
        QCOMPARE(segments[2].kind(), Segment::Kind::Line);
        QVERIFY(near(segments[2].start(), {10, 0}));
        QVERIFY(near(segments[2].end(), {10, 5}));
    }

    // A curve that turns back within hardly any width would run over the ends.
    void noCurveInNoWidth() {
        const auto curved = [](double off, double from) {
            return join({polyline({{0, 0}, {10, 0}}), polyline({{from, off}, {30, off}})}, 0.01,
                        JoinRule::NearestOfTwo, Bridge::Curve);
        };
        QCOMPARE(curved(0.0002, 7).straight.size(), std::size_t{1});
        QCOMPARE(curved(0.1, 7).contours.size(), std::size_t{1});
        // Between ends that point at each other it does no harm.
        QCOMPARE(curved(0.0002, 13).contours.at(0).segments()[1].kind(), Segment::Kind::Cubic);
    }

    // Both ends of a slot within the gap. Moved, its sides would fall on each other.
    void joinTheSidesOfASlot() {
        const std::vector<Contour> sides = {polyline({{0, 0}, {50, 0}}),
                                            polyline({{0, 4}, {50, 4}})};
        QCOMPARE(join(sides, 5.0, JoinRule::OnlyPairs, Bridge::Move).doubled.size(),
                 std::size_t{2});
        for (const Bridge bridge : {Bridge::Line, Bridge::Curve}) {
            const JoinOutcome made = join(sides, 5.0, JoinRule::OnlyPairs, bridge);
            QCOMPARE(made.contours.size(), std::size_t{1});
            QVERIFY(made.contours[0].closed());
            QVERIFY(std::abs(made.contours[0].signedArea()) > 199.0);
        }
    }

    // A random polyline cut at random places and joined again gives back its shape;
    // reversed, every piece comes back reversed and in reverse order.
    void randomSplitAndJoin() {
        std::mt19937 random(11);
        std::uniform_real_distribution<double> coordinate(-10.0, 10.0);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        for (int round = 0; round < 200; ++round) {
            ContourBuilder build({coordinate(random), coordinate(random)});
            const int n = 2 + static_cast<int>(random() % 6);
            for (int i = 0; i < n; ++i) {
                const Vec2 p{coordinate(random), coordinate(random)};
                if (random() % 2)
                    build.lineTo(p);
                else
                    build.arcTo(p, unit(random) * 2.0 - 1.0);
            }
            const bool closed = random() % 2 == 0;
            const Contour contour = closed ? *build.close() : *build.open();
            const std::size_t count = contour.segments().size();
            std::vector<ContourPlace> places;
            for (int k = 0; k < 4; ++k)
                places.push_back({static_cast<std::size_t>(random()) % count, unit(random)});
            const PathOutcome pieces = split(contour, places);
            QCOMPARE(pieces.result, R::Done);
            double total = 0.0;
            for (const Contour& c : pieces.contours)
                total += c.length();
            QVERIFY(std::abs(total - contour.length()) < kSlack * 100.0);

            const JoinOutcome joined = join(pieces.contours, 0.0);
            QCOMPARE(joined.contours.size(), std::size_t{1});
            QCOMPARE(joined.contours[0].closed(), closed);
            QVERIFY(std::abs(joined.contours[0].length() - contour.length()) < kSlack * 100.0);
            if (closed)
                QVERIFY(std::abs(joined.contours[0].signedArea() - contour.signedArea()) <
                        kSlack * 1000.0);

            std::vector<ContourPlace> mirrored;
            for (const ContourPlace& p : places)
                mirrored.push_back({count - 1 - p.segment, 1.0 - p.t});
            const PathOutcome back = split(contour.reversed(), mirrored);
            QCOMPARE(back.contours.size(), pieces.contours.size());
            const std::size_t m = pieces.contours.size();
            for (std::size_t k = 0; k < m; ++k) {
                // A closed contour's pieces start at a different first place.
                const Contour& theirs =
                    closed ? back.contours[(2 * m - k - 2) % m] : back.contours[m - 1 - k];
                QVERIFY(near(theirs.start(), pieces.contours[k].end()));
                QVERIFY(near(theirs.end(), pieces.contours[k].start()));
                QVERIFY(std::abs(theirs.length() - pieces.contours[k].length()) < kSlack * 100.0);
            }
        }
    }

    // Trimming a reversed contour at the same point leaves the same pieces, reversed
    // and in reverse order; what is left and what was taken add up to the whole.
    void randomTrimBothWays() {
        std::mt19937 random(17);
        std::uniform_real_distribution<double> coordinate(-10.0, 10.0);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        int done = 0;
        for (int round = 0; round < 300; ++round) {
            const auto randomContour = [&](int n, bool closed) {
                ContourBuilder build({coordinate(random), coordinate(random)});
                for (int i = 0; i < n; ++i) {
                    const Vec2 p{coordinate(random), coordinate(random)};
                    if (random() % 2)
                        build.lineTo(p);
                    else
                        build.arcTo(p, unit(random) * 1.6 - 0.8);
                }
                return closed ? *build.close() : *build.open();
            };
            const bool closed = random() % 2 == 0;
            const Contour target = randomContour(2 + static_cast<int>(random() % 4), closed);
            const std::vector<Contour> cutters{randomContour(2, false), randomContour(1, false)};
            const Vec2 point{coordinate(random), coordinate(random)};
            const PathOutcome forward = trim(target, cutters, point);
            const PathOutcome backward = trim(target.reversed(), cutters, point);
            if (forward.result == R::AtIntersection || backward.result == R::AtIntersection)
                continue; // a point equally near two places can land differently
            const ContourPlace a = nearestPlace(target, point);
            const ContourPlace b = nearestPlace(target.reversed(), point);
            if (distance(target.segments()[a.segment].pointAt(a.t),
                         target.reversed().segments()[b.segment].pointAt(b.t)) > tol::kSamePoint)
                continue; // two places equally near: either may be taken
            QCOMPARE(forward.result, backward.result);
            if (forward.result != R::Done)
                continue;
            ++done;
            const std::size_t m = forward.contours.size();
            QCOMPARE(backward.contours.size(), m);
            for (std::size_t k = 0; k < m; ++k) {
                const Contour& theirs = backward.contours[m - 1 - k];
                QVERIFY(near(theirs.start(), forward.contours[k].end()));
                QVERIFY(near(theirs.end(), forward.contours[k].start()));
            }
            double left = 0.0;
            for (const Contour& c : forward.contours)
                left += c.length();
            QVERIFY(left < target.length());
        }
        QVERIFY(done > 100);
    }

    // Many pieces of one long chain, shuffled and some reversed, join into one.
    void manyPiecesJoinQuickly() {
        std::mt19937 random(3);
        std::vector<Contour> pieces;
        for (int i = 0; i < 5000; ++i) {
            const double x = i;
            const Contour piece = polyline({{x, 0.001 * (i % 2)}, {x + 0.999, 0.0}});
            pieces.push_back(random() % 2 ? piece.reversed() : piece);
        }
        std::shuffle(pieces.begin(), pieces.end(), random);
        const JoinOutcome out = join(pieces, 0.01);
        QCOMPARE(out.contours.size(), std::size_t{1});
        QCOMPARE(out.sources[0].size(), std::size_t{5000});
        QVERIFY(std::abs(std::min(out.contours[0].start().x, out.contours[0].end().x)) < 0.01);
        QVERIFY(std::abs(std::max(out.contours[0].start().x, out.contours[0].end().x) - 4999.999) <
                0.01);
    }
};

HOBEL_TEST_MAIN(TestPath)
#include "tst_path.moc"
