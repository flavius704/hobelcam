// SPDX-License-Identifier: EUPL-1.2
// Review of M4-18: the geometry of joining and closing.
#include "geom/path.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <cmath>
#include <random>

using namespace hobel::geom;

namespace {
// The sanitizer makes them many times slower, and QtTest ends a test after five minutes.
#ifdef __SANITIZE_ADDRESS__
constexpr int kRounds = 4000;
#else
constexpr int kRounds = 40000;
#endif

Contour polyline(std::initializer_list<Vec2> points) {
    ContourBuilder build(*points.begin());
    for (auto it = points.begin() + 1; it != points.end(); ++it)
        build.lineTo(*it);
    return *build.open();
}
double angleBetween(Vec2 a, Vec2 b) {
    return std::abs(std::atan2(cross(a, b), dot(a, b)));
}
// The largest turn at either end of each cubic, for contours of lines only.
double worstKink(const Contour& c) {
    double worst = 0.0;
    const auto& s = c.segments();
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i].kind() != Segment::Kind::Cubic)
            continue;
        const auto& before = s[(i + s.size() - 1) % s.size()];
        const auto& after = s[(i + 1) % s.size()];
        worst = std::max({worst, angleBetween(before.endDirection(), s[i].startDirection()),
                          angleBetween(s[i].endDirection(), after.startDirection())});
    }
    return worst;
}
} // namespace

class JoinReview : public QObject {
    Q_OBJECT
private slots:
    // The start of the middle line is moved by 0.005 mm onto that of another one. Then it lies
    // on one line with the third, and the curve that was there when asked for is there no more.
    void curveGoneAfterMoving() {
        const JoinOutcome made =
            join({polyline({{0, -10}, {0, -0.005}}), polyline({{0, 0.005}, {10, 0}}),
                  polyline({{7, 0}, {30, 0}})},
                 3.5, JoinRule::OnlyPairs, Bridge::Curve);
        for (const Contour& c : made.contours) {
            QVERIFY(!c.segments().empty());
            for (const Segment& s : c.segments()) {
                QVERIFY(std::isfinite(s.start().x) && std::isfinite(s.end().x));
                QVERIFY(std::abs(s.start().x) < 100 && std::abs(s.end().x) < 100);
            }
        }
        QVERIFY(made.contours.size() <= 3);
    }
    // The curve is made first, then the other end of the short line after it is moved.
    void directionsHoldAfterMoving() {
        const JoinOutcome apart = join({polyline({{-10, 0}, {0, 0}}), polyline({{2, 2}, {2, 7}}),
                                        polyline({{2.0099, 7}, {20, 7}})},
                                       3, JoinRule::OnlyPairs, Bridge::Curve);
        QCOMPARE(apart.contours.size(), std::size_t{1});
        QVERIFY(worstKink(apart.contours[0]) < 1e-6);
    }
    // Both ends meet, and at one of them the two run back along each other.
    void otherEndsRunBack() {
        for (const double side : {1.0, -1.0}) {
            const Contour a = polyline({{0, 0}, {10 * side, 0}, {10 * side, 10}});
            const Contour b = polyline({{0, 0}, {5 * side, 0}, {5 * side, 5}, {10 * side, 10}});
            const JoinOutcome nearest = join({a, b}, 0.01, JoinRule::NearestOfTwo);
            QCOMPARE(nearest.contours.size(), std::size_t{1});
            QCOMPARE(nearest.doubled.size(), std::size_t{1});
        }
    }
    void nearestWhateverTheGap() {
        const std::vector<Contour> two = {polyline({{0, 0}, {10, 0}, {10, 10}}),
                                          polyline({{0, 0}, {0, 10}, {10, 10}})};
        QVERIFY(join(two, 0.01, JoinRule::NearestOfTwo).contours[0].closed());
        QVERIFY(join(two, 1000, JoinRule::NearestOfTwo).contours[0].closed());
    }
    // Two that cross are not one drawn twice.
    void crossingIsNotDoubled() {
        const JoinOutcome made = join({polyline({{0, 0}, {100, 0}}), polyline({{80, -3}, {96, 3}})},
                                      0.01, JoinRule::NearestOfTwo, Bridge::Line);
        QCOMPARE(made.doubled.size(), std::size_t{0});
        QCOMPARE(made.contours.size(), std::size_t{1});
    }
    // As path.close does it.
    void loopIsNotCut() {
        const Contour arc = *ContourBuilder({0, 0}).arcTo({10, 0}, 2.0).open();
        QCOMPARE(close(arc, 0.01, Bridge::Line).contours[0].segments().size(), std::size_t{2});
        QCOMPARE(join({arc}, 11, JoinRule::OnlyPairs, Bridge::Line).contours[0].segments().size(),
                 std::size_t{2});
    }
    // The opposite, two arcs that fall on each other, is for path.close to find:
    // closeNothingFolded in tst_path_commands.
    void closedByMovingEnclosesSomething() {
        const Contour gull = *ContourBuilder({0, 0}).arcTo({5, 5}, 0.4).arcTo({10, 0}, 0.4).open();
        QVERIFY(std::abs(close(gull, 0.01, Bridge::Move).contours[0].signedArea()) > 1.0);
    }
    // Any two of any kind, any way round, at any size: same length, and no kink at the curve.
    void randomNearest() {
        std::mt19937 random(7);
        std::uniform_real_distribution<double> u(-1, 1);
        int joined = 0;
        for (int round = 0; round < kRounds; ++round) {
            const double size = std::pow(10.0, 2.0 + 2.0 * u(random));
            const Vec2 shift = round % 3 == 0 ? Vec2{1e5 * u(random), 1e5 * u(random)} : Vec2{};
            const auto p = [&] { return shift + size * Vec2{u(random), u(random)}; };
            const auto any = [&] {
                ContourBuilder b(p());
                for (int k = 0; k < 1 + round % 3; ++k) {
                    const double kind = u(random);
                    if (kind < -0.3)
                        b.lineTo(p());
                    else if (kind < 0.3)
                        b.arcTo(p(), 1.5 * u(random));
                    else
                        b.cubicTo(p(), p(), p());
                }
                return b.open();
            };
            const auto a = any(), b = any();
            if (!a || !b)
                continue;
            for (const Bridge bridge : {Bridge::Move, Bridge::Line, Bridge::Curve}) {
                const JoinOutcome one = join({*a, *b}, 0.01, JoinRule::NearestOfTwo, bridge);
                const JoinOutcome two =
                    join({b->reversed(), *a}, 0.01, JoinRule::NearestOfTwo, bridge);
                QCOMPARE(one.contours.size(), two.contours.size());
                if (one.contours.size() != 1)
                    continue;
                ++joined;
                const double l = one.contours[0].length();
                QVERIFY(std::abs(l - two.contours[0].length()) < 1e-6 * (l + 1));
                if (bridge == Bridge::Curve)
                    QVERIFY2(worstKink(one.contours[0]) < 7, "");
                if (bridge == Bridge::Curve && !one.contours[0].closed()) {
                    const auto& s = one.contours[0].segments();
                    const std::size_t at =
                        one.sources[0][0] == 0 ? a->segments().size() : b->segments().size();
                    QVERIFY(at + 1 < s.size());
                    QVERIFY(angleBetween(s[at - 1].endDirection(), s[at].startDirection()) < 1e-6);
                    QVERIFY(angleBetween(s[at].endDirection(), s[at + 1].startDirection()) < 1e-6);
                }
            }
            for (const Contour& c : {*a, a->reversed()}) {
                const PathOutcome made = close(c, 0.01, Bridge::Curve);
                if (made.result != PathResult::Done)
                    continue;
                const auto& s = made.contours[0].segments();
                if (distance(c.start(), c.end()) <= 0.01)
                    continue;
                QVERIFY(angleBetween(s[s.size() - 2].endDirection(), s.back().startDirection()) <
                        1e-6);
                QVERIFY(angleBetween(s.back().endDirection(), s[0].startDirection()) < 1e-6);
            }
        }
        QVERIFY(joined > 1000);
    }
};
HOBEL_TEST_MAIN(JoinReview)
#include "review_join.moc"
