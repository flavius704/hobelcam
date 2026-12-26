// SPDX-License-Identifier: EUPL-1.2
#include "geom/corner.h"
#include "geom/tolerance.h"
#include "oracle/oracle.h"
#include <cmath>
#include <cstdio>
#include <numbers>

namespace {
using namespace hobel::geom;
oracle::Point point(Vec2 p) {
    return {p.x, p.y};
}

oracle::Region region(const Contour& c) {
    oracle::Contour out{point(c.start()), {}};
    using K = oracle::Segment::Kind;
    for (const auto& s : c.segments()) {
        const auto end = point(s.end());
        switch (s.kind()) {
        case Segment::Kind::Line:
            out.segments.push_back({K::line, end});
            break;
        case Segment::Kind::Arc:
            out.segments.push_back({K::arc, end, s.bulge()});
            break;
        case Segment::Kind::Cubic:
            out.segments.push_back({K::cubic, end, 0, point(s.control1()), point(s.control2())});
            break;
        }
    }
    return {out};
}

oracle::Report disc(const Contour& input, Vec2 centre, double r, const Contour& output) {
    const auto left = centre - Vec2{r, 0}, right = centre + Vec2{r, 0};
    const oracle::Region circle{{point(left),
                                 {{oracle::Segment::Kind::arc, point(right), 1},
                                  {oracle::Segment::Kind::arc, point(left), 1}}}};
    return oracle::booleanOp(region(input), circle, oracle::Operation::unite, region(output));
}

int cases = 0, failed = 0;
void check(bool ok, const char* what, double angle = 0) {
    ++cases;
    if (!ok) {
        ++failed;
        std::printf("%s %.12g\n", what, angle);
    }
}
void compare(oracle::Report report, double angle) {
    const bool ok = report.verdict == oracle::Verdict::pass;
    if (!ok)
        std::printf("%s near (%.9g,%.9g)\n", report.reason, report.witness.x, report.witness.y);
    check(ok, "oracle failure at angle", angle);
}
bool treated(const CornerOutcome& result) {
    return result.corners.size() == 1 && result.corners.front().result == CornerResult::Treated;
}

void wedges() {
    constexpr double rad = std::numbers::pi / 180;
    for (double angle : {30., 60., 80., 89.9999, 89.99999, 90., 90.00001, 100., 120., 150., 170.})
        for (bool reverse : {false, true}) {
            const double turn = reverse ? .73 : 0.;
            const Vec2 p = reverse ? Vec2{113, -227} : Vec2{0, 0};
            const auto ray = [&](double offset) {
                return Vec2{std::cos(turn + offset), std::sin(turn + offset)};
            };
            const auto lower = ray(-angle * rad / 2), upper = ray(angle * rad / 2);
            const auto before = p + upper * 10, after = p + lower * 8;
            const auto c = *ContourBuilder(p)
                                .lineTo(after)
                                .lineTo(after + ray(0) * 4)
                                .lineTo(before + ray(0) * 4)
                                .lineTo(before)
                                .close();
            const auto input = reverse ? c.reversed() : c;
            const CornerOptions opt{reverse ? Side::Right : Side::Left, 1., 175 * rad, {0}};
            const auto dog = dogbone(input, opt);
            check(treated(dog), "skipped dogbone", angle);
            compare(oracle::dogbone(region(input), point(before), point(p), point(after), 1,
                                    region(dog.contour)),
                    angle);
            if (angle >= 80 && angle <= 100) {
                for (bool longer : {false, true}) {
                    const auto tee = tbone(
                        input, opt, longer ? TboneEdge::Longer : TboneEdge::Shorter, 11 * rad);
                    check(treated(tee), "skipped T-bone", angle);
                    compare(disc(input, p + (longer ? upper : lower), 1, tee.contour), angle);
                }
            }
        }
}

// These isolated corners have ample room. Rotation and translation
// must not turn a relief into a refusal near the slot threshold.
void sweep() {
    constexpr double rad = std::numbers::pi / 180;
    for (double base : {0., 128., 0x1p20, 0x1p28})
        for (double angle : {20., 30., 60., 80., 89., 89.99, 89.999, 89.9999, 89.99997, 89.99999,
                             90., 90.00001, 95., 100., 120., 160., 170.})
            for (int rot = 0; rot < 180; ++rot) {
                const double alpha = rad * rot;
                const auto p = [&](double phi, double r) {
                    return Vec2{base + std::cos(phi) * r, -base + std::sin(phi) * r};
                };
                const auto c = *ContourBuilder(p(alpha + angle * rad, 10))
                                    .lineTo({base, -base})
                                    .lineTo(p(alpha, 12))
                                    .open();
                const CornerOptions opt{Side::Left, 1., 3.1, {1}};
                check(treated(dogbone(c, opt)), "rotated dogbone", angle);
                if (angle >= 80 && angle <= 100)
                    check(treated(tbone(c, opt, TboneEdge::Longer, .2)), "rotated T-bone", angle);
            }
}

void competing() {
    // Same physical rectangle, different starting point. At r=1 only
    // one of the two lower corners has room on their shared edge.
    const auto a = *ContourBuilder({0, 0}).lineTo({2.5, 0}).lineTo({2.5, 6}).lineTo({0, 6}).close();
    const auto b = *ContourBuilder({2.5, 0}).lineTo({2.5, 6}).lineTo({0, 6}).lineTo({0, 0}).close();
    const auto x = dogbone(a, {Side::Left, 1., 2., {1, 0}});
    const auto y = dogbone(b, {Side::Left, 1., 2., {0, 3}});
    check(x.corners == std::vector<CornerReport>{{0, CornerResult::Treated},
                                                 {1, CornerResult::EdgeTooShort}} &&
              y.corners == std::vector<CornerReport>{{0, CornerResult::EdgeTooShort},
                                                     {3, CornerResult::Treated}},
          "place priority");
    for (const auto* out : {&x, &y})
        compare(oracle::dogbone(region(a), {0, 6}, {0, 0}, {2.5, 0}, 1, region(out->contour)), 90);
}

void curved() {
    // The outgoing cubic is (-4t²,3t-4t³) on 0 <= t <= 3/4.
    // Distance squared to (-1,0) minus 1 is t²(1-4t²)². It touches
    // the disc again at t=1/2, but never enters it. A correct union
    // adds only the lower half-disc and preserves the entire cubic.
    const auto c = *ContourBuilder({-10, 0})
                        .lineTo({0, 0})
                        .cubicTo({0, .75}, {-.75, 1.5}, {-2.25, .5625})
                        .lineTo({-10, 2})
                        .close();
    for (bool reverse : {false, true}) {
        const auto input = reverse ? c.reversed() : c;
        const auto result =
            tbone(input, {reverse ? Side::Right : Side::Left, 1., 2., {reverse ? 3u : 1u}},
                  TboneEdge::Horizontal, .2);
        // Refused today, which is right too. The area counts once such a corner is made.
        if (treated(result)) {
            compare(disc(input, {-1, 0}, 1, result.contour), 90);
            const double gained = std::abs(result.contour.signedArea()) - c.signedArea();
            std::printf("tangent case area gain %.12g\n", gained);
            check(std::abs(gained - std::numbers::pi / 2) <= tol::kSamePoint * c.length(),
                  "tangent treated as exit");
        } else
            check(result.contour == input && result.corners.size() == 1 &&
                      result.corners[0].result == CornerResult::CutsContour,
                  "unexpected tangent refusal");
    }
    // Conversely this edge starts inside, touches at (-1,1) from
    // inside, then exits later. The extra meeting must not become
    // the splice point. x=-2t, y=4.5t-6t²+2t³.
    const auto inside = *ContourBuilder({-10, 0})
                             .lineTo({0, 0})
                             .cubicTo({-2. / 3, 1.5}, {-4. / 3, 1}, {-2, .5})
                             .open();
    for (bool reverse : {false, true}) {
        const auto input = reverse ? inside.reversed() : inside;
        const auto result = tbone(input, {reverse ? Side::Right : Side::Left, 1., 2., {1}},
                                  TboneEdge::Horizontal, .5);
        check(result.contour == input && result.corners.size() == 1 &&
                  result.corners.front().result == CornerResult::CutsContour,
              "inside touch mistaken for an exit");
    }
    // Starts outside the same disc, then enters it and ends strictly inside.
    const auto open =
        *ContourBuilder({-10, 0}).lineTo({0, 0}).cubicTo({0, 1}, {-1, 1}, {-1, .5}).open();
    const auto tee = tbone(open, {Side::Left, 1., 2., {1}}, TboneEdge::Horizontal, .2);
    check(tee.contour == open && tee.corners.size() == 1 &&
              tee.corners[0].result == CornerResult::EdgeTooShort,
          "entry mistaken for exit");
}
} // namespace
int main() {
    sweep();
    wedges();
    competing();
    curved();
    std::printf("%d checks, %d failures\n", cases, failed);
    return failed != 0;
}
