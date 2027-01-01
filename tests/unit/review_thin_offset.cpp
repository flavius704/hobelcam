// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for thin shapes that are offset with path.offset, as a user does it. The
// command merges the contours of an object before geom::offset() sees them.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"

#include <QJsonArray>

#include <cmath>
#include <cstdio>
#include <vector>

using namespace hobel::doc;
using namespace hobel::geom;

namespace {

int failures = 0;

void expect(const char* what, double got, double wanted) {
    if (std::abs(got - wanted) <= tol::kCurve)
        return;
    ++failures;
    std::printf("FAIL %s: %.9g, expected %.9g\n", what, got, wanted);
}

// 18.2 long. Its right third is about 0.000005 wide, the rest up to 0.00003.
Contour thin(Vec2 at) {
    constexpr double kOff = 2.5e-6;
    return *ContourBuilder(at)
                .cubicTo(at + Vec2{5.0, -5.0 * kOff}, at + Vec2{13.2, 5.0 * kOff},
                         at + Vec2{18.2, 0.0})
                .cubicTo(at + Vec2{12.2, 0.0}, at + Vec2{6.0, 6.0 * kOff}, at)
                .close();
}

Project sample() {
    using hobel::test::layer;
    using hobel::test::sheet;
    const auto path = [](const QString& id, std::vector<Contour> contours) {
        return std::make_shared<const Object>(
            Object{id, Path{std::move(contours), {}, {}, {}}, {}});
    };
    const auto group = [](const QString& id, std::vector<ObjectPtr> children) {
        return std::make_shared<const Object>(Object{id, Group{std::move(children)}, {}});
    };
    Project p;
    p.name = "Thin";
    p.defaultSize = {600, 400};
    p.next = {2, 2, 12};
    p.sheets = {sheet(
        "s1", "Front",
        {layer("l1", "Cut",
               {path("v1", {thin({0, 0})}),
                path("v2", {*rectangleOutline({100, 0}, 60, 40, 0), thin({120, 20})}),
                group("v3", {path("v4", {thin({0, 200})}), path("v5", {thin({0, 250})})}),
                group("v6", {path("v7", {*rectangleOutline({200, 0}, 60, 40, 0), thin({220, 20})}),
                             path("v8", {*rectangleOutline({100, 300}, 10, 10, 0)})}),
                group("v9", {path("v10", {*rectangleOutline({300, 0}, 60, 40, 0), thin({320, 20})}),
                             path("v11", {*rectangleOutline({310, 10}, 40, 20, 0)})})})})};
    return p;
}

// What lies furthest to the right among the contours that do not go around the whole plate.
double rightEnd(const Project& project, const QString& id, double widest) {
    double x = -1e9;
    for (const Contour& contour :
         std::get<Path>(findObject(project, id)->object->content).contours) {
        const Bounds box = contour.bounds();
        if (box.max.x - box.min.x < widest)
            x = std::max(x, box.max.x);
    }
    return x;
}

} // namespace

int main() {
    Registry registry;
    if (!addStructureCommands(registry) || !addShapeCommands(registry))
        return 1;
    for (const char* corners : {"round", "bevel"}) {
        Session session(registry, sample());
        const auto offset = [&](const char* object, double distance) {
            const auto reply = session.run(
                "path.offset", {{"objects", object}, {"distance", distance}, {"corners", corners}},
                Author::Mcp);
            return reply ? reply.value().value["ids"].toArray().at(0).toString()
                         : reply.error().code;
        };
        std::printf("%s\n", corners);
        // A bevelled end may stop at the end of the line.
        const bool isRound = corners[0] == 'r';
        const QString around = offset("v1", 2.85);
        const QString inside = offset("v2", -2.85);
        if (!findObject(session.project(), around) || !findObject(session.project(), inside)) {
            ++failures;
            std::printf("FAIL: %s, %s\n", qPrintable(around), qPrintable(inside));
            continue;
        }
        const double grown = rightEnd(session.project(), around, 1e9);
        const double gap = rightEnd(session.project(), inside, 40.0);
        if (isRound) {
            expect("end of a thin shape", grown, 18.2 + 2.85);
            expect("end of a thin hole", gap, 120.0 + 18.2 + 2.85);
            const QString both = offset("v3", 2.85);
            const QString grouped = offset("v6", -2.85);
            const QString covered = offset("v9", -2.85);
            expect("thin shapes of a group", rightEnd(session.project(), both, 1e9), 18.2 + 2.85);
            expect("thin hole in a group", rightEnd(session.project(), grouped, 40.0),
                   220.0 + 18.2 + 2.85);
            // Another of the group lies over the hole, so there is nothing to keep away from.
            const auto& whole =
                std::get<Path>(findObject(session.project(), covered)->object->content).contours;
            expect("contours of a covered hole", double(whole.size()), 1.0);
        } else if (grown < 18.2 - tol::kCurve || gap < 138.2 - tol::kCurve) {
            ++failures;
            std::printf("FAIL the line ends inside: %.9g of 18.2, %.9g of 138.2\n", grown, gap);
        }
    }
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
