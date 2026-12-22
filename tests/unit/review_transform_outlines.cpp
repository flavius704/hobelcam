// SPDX-License-Identifier: EUPL-1.2
// What the outline of a live shape may not lose in transform.* and arrange.copy:
//   - no piece may be rounded away to length 0, as putOnTop refuses it for draw.*;
//   - an ellipse stays within tol::kCurve of the true one its parameters and matrix
//     describe (HANDOFF section 7), however it got its size.
#include "doc/commands.h"
#include "doc/selector.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/tolerance.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

using namespace hobel::doc;
using namespace hobel::geom;

namespace {

int failed = 0;
Registry registry;

struct Call {
    const char* name;
    QJsonObject args;
};

int lostPieces(const Object& object) {
    if (const auto* group = std::get_if<Group>(&object.content)) {
        int lost = 0;
        for (const ObjectPtr& child : group->children)
            lost += lostPieces(*child);
        return lost;
    }
    int lost = 0;
    for (const Contour& contour : std::get<Path>(object.content).contours)
        lost += int(std::ranges::count_if(contour.segments(),
                                          [](const Segment& s) { return s.length() == 0.0; }));
    return lost;
}

// A refusal with degenerate is right, and so is an outline with every piece left.
void keepsPieces(const char* what, const std::vector<Call>& before, const Call& last) {
    Session session(registry, hobel::test::emptyProject());
    for (const Call& call : before) {
        if (!session.run(call.name, call.args, Author::Cli)) {
            std::printf("FAIL %s: %s was refused\n", what, call.name);
            ++failed;
            return;
        }
    }
    const ProjectPtr version = session.version();
    const auto reply = session.run(last.name, last.args, Author::Cli);
    if (!reply) {
        if (reply.error().code != "degenerate" || session.version() != version) {
            std::printf("FAIL %s: refused with %s\n", what, qPrintable(reply.error().code));
            ++failed;
        }
        return;
    }
    int lost = 0;
    for (const ObjectPtr& object : session.project().sheets.front()->layers.front()->objects)
        lost += lostPieces(*object);
    if (lost) {
        std::printf("FAIL %s: accepted with %d pieces of length 0\n", what, lost);
        ++failed;
    }
}

// The largest distance from the outline to the true ellipse. The nearest point is
// searched around the one at the same angle, which is close since the error is small.
double ellipseError(const Path& path) {
    const auto& shape = std::get<EllipseShape>(path.live);
    const Transform back = *path.matrix.inverse();
    const auto on = [&](double t) {
        return path.matrix(
            Vec2{shape.cx + shape.rx * std::cos(t), shape.cy + shape.ry * std::sin(t)});
    };
    double worst = 0.0;
    for (const Segment& segment : path.contours.front().segments()) {
        for (int i = 0; i <= 64; ++i) {
            const Vec2 p = segment.pointAt(i / 64.0);
            const Vec2 local = back(p);
            const double t =
                std::atan2((local.y - shape.cy) / shape.ry, (local.x - shape.cx) / shape.rx);
            double low = t - 0.05, high = t + 0.05;
            for (int step = 0; step < 100; ++step) {
                const double a = low + (high - low) / 3.0, b = high - (high - low) / 3.0;
                if (distance(on(a), p) < distance(on(b), p))
                    high = b;
                else
                    low = a;
            }
            worst = std::max(worst, distance(on(0.5 * (low + high)), p));
        }
    }
    return worst;
}

void keepsEllipse(const char* what, const std::vector<Call>& calls) {
    Session session(registry, hobel::test::emptyProject());
    for (const Call& call : calls) {
        if (!session.run(call.name, call.args, Author::Cli)) {
            std::printf("FAIL %s: %s was refused\n", what, call.name);
            ++failed;
            return;
        }
    }
    const Object& object = *session.project().sheets.front()->layers.front()->objects.front();
    const Path& path = std::get<Path>(object.content);
    const double error = ellipseError(path);
    // The search and the sampling round a little themselves.
    if (error > tol::kCurve + tol::kSamePoint) {
        std::printf("FAIL %s: %d pieces, %.5f mm from the true ellipse\n", what,
                    int(path.contours.front().segments().size()), error);
        ++failed;
    }
}

} // namespace

int main() {
    if (!addDrawCommands(registry) || !addTransformCommands(registry) ||
        !addArrangeCommands(registry))
        return 2;
    const QJsonArray origin{0, 0};
    const QJsonArray far{0x1p29, 0x1p29};
    const auto scaled = [&](double x, double y) {
        return Call{"transform.scale", {{"objects", "v1"}, {"x", x}, {"y", y}, {"about", origin}}};
    };

    const Call tiny{"draw.circle", {{"on", "s1"}, {"centre", origin}, {"radius", 0x1p-26}}};
    keepsPieces("move of a tiny circle", {tiny},
                {"transform.move", {{"objects", "v1"}, {"by", far}}});
    keepsPieces("copy of a tiny circle", {tiny},
                {"arrange.copy", {{"objects", "v1"}, {"by", far}}});
    keepsPieces("array of a tiny circle", {tiny},
                {"transform.array",
                 {{"objects", "v1"}, {"kind", "grid"}, {"columns", 2}, {"spacing", far}}});
    keepsPieces("move of a tiny circle in a group", {tiny, {"arrange.group", {{"objects", "v1"}}}},
                {"transform.move", {{"objects", "v2"}, {"by", far}}});
    // The shape itself is 1 by 0.5 mm here, and only its round corners are tiny.
    keepsPieces(
        "move of small round corners",
        {{"draw.rectangle",
          {{"on", "s1"}, {"corner", origin}, {"size", QJsonArray{100, 50}}, {"radius", 1.5e-6}}},
         scaled(0.01, 0.01)},
        {"transform.move", {{"objects", "v1"}, {"by", QJsonArray{5e8, 5e8}}}});

    const auto ellipse = [&](double rx, double ry) {
        return Call{"draw.ellipse",
                    {{"on", "s1"}, {"centre", origin}, {"radii", QJsonArray{rx, ry}}}};
    };
    // The measure itself: drawn at full size, and scaled down, these are right.
    keepsEllipse("ellipse drawn large", {ellipse(1000, 1500)});
    keepsEllipse("ellipse scaled down", {ellipse(1000, 1500), scaled(0.01, 0.01)});
    keepsEllipse("ellipse scaled by 20", {ellipse(10, 15), scaled(20, 20)});
    keepsEllipse("ellipse scaled by 1000", {ellipse(1, 1.5), scaled(1000, 1000)});
    keepsEllipse("circle squashed, then made round and large",
                 {{"draw.circle", {{"on", "s1"}, {"centre", origin}, {"radius", 1}}},
                  scaled(2, 1),
                  scaled(500, 1000)});

    std::printf("%d failures\n", failed);
    return failed != 0;
}
