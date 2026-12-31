// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/rounding.h"
#include <QJsonArray>
#include <cstdio>

int main() {
    using namespace hobel::doc;
    using namespace hobel::geom;
    Registry registry;
    if (!addDrawCommands(registry))
        return 2;
    int failed = 0;
    const auto reject = [&](QString name, QJsonObject args) {
        Session s(registry, hobel::test::emptyProject());
        const auto initial = s.version();
        args["on"] = "s1";
        auto r = s.run(name, args, Author::Cli);
        if (r || r.error().code != "degenerate" || s.version() != initial || s.lastCommit()) {
            const auto leaf = findObject(s.project(), "v1");
            std::printf("expected refusal as degenerate for %s", qPrintable(name));
            if (!r)
                std::printf(", got %s", qPrintable(r.error().code));
            if (leaf) {
                const auto& contour = std::get<Path>(leaf->object->content).contours.front();
                std::printf(", committed length %.12g area %.12g", contour.length(),
                            contour.signedArea());
            }
            std::puts("");
            ++failed;
        }
    };
    QJsonArray a{0, 0}, b{1, 1};
    for (auto points : {QJsonArray{a, b, a, a}, QJsonArray{a, b, a, b}})
        reject("draw.polyline", {{"closed", true}, {"points", points}});
    const QJsonArray far{0x1p29, 0x1p29};
    // So far out these vanish in the rounding, but only if it goes to the nearest number.
    if (hobel::test::roundsToNearest()) {
        reject("draw.circle", {{"centre", far}, {"radius", 0x1p-26}});
        reject("draw.rectangle", {{"corner", far}, {"size", QJsonArray{0x1p-26, 1}}});
        reject("draw.arc", {{"centre", far}, {"radius", 1}, {"sweep", 0x1p-26}});
    }
    auto project = hobel::test::emptyProject();
    auto locked = std::make_shared<Layer>(*project.sheets.front()->layers.front());
    locked->locked = true;
    if (!replaceLayer(project, locked))
        return 2;
    Session blocked(registry, project);
    const auto refused = blocked.run(
        "draw.circle", {{"on", "s1"}, {"centre", far}, {"radius", 0x1p-26}}, Author::Cli);
    if (refused || refused.error().code != "locked" || blocked.revision() != 0 ||
        blocked.project().next.object != 1) {
        ++failed;
        std::puts("collapsed circle did not respect layer lock");
    }
    auto arc = arcPath({0, 0}, 1, 0, 270);
    if (!arc || arc->end() != Vec2{0, -1} || arc->segments().size() != 2)
        ++failed;
    const auto ellipse = ellipseOutline({0x1p29, 0x1p29}, 2048, 512);
    if (!ellipse || ellipse->start() != Vec2{0x1p29 + 2048, 0x1p29} || !ellipse->closed())
        ++failed;
    std::printf("%d failures\n", failed);
    return failed != 0;
}
