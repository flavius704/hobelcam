// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for path.offset on objects that have closed and open contours together: holes,
// groups in groups, several objects at once, undo and redo, and refusals.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace hobel::doc;
using namespace hobel::geom;

namespace {

int failures = 0;

void expect(const char* what, const QString& got, const QString& wanted) {
    if (got == wanted)
        return;
    ++failures;
    std::printf("FAIL %s: %s, expected %s\n", what, qPrintable(got), qPrintable(wanted));
}

void expect(const char* what, double got, double wanted) {
    if (std::abs(got - wanted) <= 1e-6)
        return;
    ++failures;
    std::printf("FAIL %s: %.9g, expected %.9g\n", what, got, wanted);
}

ObjectPtr path(const QString& id, std::vector<Contour> contours) {
    return std::make_shared<const Object>(Object{id, Path{std::move(contours), {}, {}, {}}, {}});
}

ObjectPtr group(const QString& id, std::vector<ObjectPtr> children) {
    return std::make_shared<const Object>(Object{id, Group{std::move(children)}, {}});
}

Contour line(Vec2 from, Vec2 to) {
    return *ContourBuilder(from).lineTo(to).open();
}

// v1: a square of 40 with a hole of 20 and two lines, one of them through both. v2: a line. v3: a
// square. v6: a group of v4, a line, and of the group v5 of v7, a square and a line across it.
Project sample() {
    using hobel::test::layer;
    using hobel::test::sheet;
    Project p;
    p.name = "Offsets";
    p.defaultSize = {600, 400};
    p.next = {2, 2, 8};
    p.sheets = {sheet(
        "s1", "Front",
        {layer("l1", "Cut",
               {path("v1", {*rectangleOutline({0, 0}, 40, 40, 0), line({-10, 20}, {50, 20}),
                            *rectangleOutline({10, 10}, 20, 20, 0), line({100, 0}, {100, 30})}),
                path("v2", {line({200, 0}, {260, 0})}),
                path("v3", {*rectangleOutline({300, 0}, 10, 10, 0)}),
                group("v6", {path("v4", {line({400, 0}, {400, 50})}),
                             group("v5", {path("v7", {*rectangleOutline({420, 0}, 30, 30, 0),
                                                      line({410, 15}, {460, 15})})})})})})};
    return p;
}

struct Drawing {
    explicit Drawing(const Registry& registry) : session(registry, sample()) {}

    // The new ids, the vanished ones after a bar, or the code of the refusal.
    QString offset(const char* objects, QJsonObject args) {
        args["objects"] = objects;
        const auto reply = session.run("path.offset", args, Author::Mcp);
        if (!reply)
            return reply.error().code;
        const QStringList unsound = problems(session.project());
        if (!unsound.isEmpty())
            return unsound.join("; ");
        QStringList ids;
        for (const QJsonValue& id : reply.value().value["ids"].toArray())
            ids << id.toString();
        const QJsonArray vanished = reply.value().value["vanished"].toArray();
        if (!vanished.isEmpty())
            ids << "|";
        for (const QJsonValue& id : vanished)
            ids << id.toString();
        return ids.join(" ");
    }

    const std::vector<Contour>& contours(const char* id) const {
        return std::get<Path>(findObject(session.project(), id)->object->content).contours;
    }
    double area(const char* id) const {
        double sum = 0.0;
        for (const Contour& contour : contours(id))
            sum += contour.closed() ? contour.signedArea() : 1e9;
        return sum;
    }
    double length(const char* id) const {
        double sum = 0.0;
        for (const Contour& contour : contours(id))
            sum += contour.closed() ? 1e9 : contour.length();
        return sum;
    }
    QString top() const {
        QStringList ids;
        for (const ObjectPtr& object : findLayer(session.project(), "l1")->layer->objects)
            ids << object->id;
        return ids.join(" ");
    }

    Session session;
};

} // namespace

int main() {
    Registry registry;
    if (!addStructureCommands(registry) || !addShapeCommands(registry))
        return 1;
    constexpr double kPi = std::numbers::pi;
    const double round = 4.0 * kPi; // both ends, or the four corners, at a distance of 2

    {
        Drawing d(registry);
        const auto before = d.session.project().sheets;
        expect("open refused", d.offset("v1", {{"distance", 2}}), "open_contour");
        expect("one of many refused", d.offset("v3 v6", {{"distance", 2}}), "open_contour");
        expect("nothing left behind", d.top(), "v1 v2 v3 v6");
        // The area keeps its hole and does not see the line through it.
        expect("both", d.offset("v1", {{"distance", 2}, {"side", "outwards"}, {"lines", "both"}}),
               "v8 v9 v10");
        expect("both, area", d.area("v8"), 40.0 * 48.0 + round - 16.0 * 16.0);
        expect("both, left", d.length("v9"), 90.0);
        expect("both, right", d.length("v10"), 90.0);
        expect("both, left place", d.contours("v9").at(0).start().y, 22.0);
        expect("both, left place", d.contours("v9").at(1).start().x, 98.0);
        const auto after = d.session.project().sheets;
        expect("undo", d.session.run("project.undo", {}, Author::Mcp) ? d.top() : "refused",
               "v1 v2 v3 v6");
        expect("undo, all", d.session.project().sheets == before ? "same" : "other", "same");
        expect("redo", d.session.run("project.redo", {}, Author::Mcp) ? "done" : "refused", "done");
        expect("redo, all", d.session.project().sheets == after ? "same" : "other", "same");
    }
    {
        Drawing d(registry);
        expect(
            "both sides",
            d.offset("v1",
                     {{"distance", 2}, {"side", "both"}, {"lines", "outline"}, {"ends", "flat"}}),
            "v8 v9 v10");
        expect("outline, flat", d.area("v10"), 4.0 * 90.0);
        // More than half the width: the area is gone, its lines are not.
        expect("vanished", d.offset("v1", {{"distance", -6}, {"lines", "left"}}), "v11 | v1");
        expect("vanished, left", d.length("v11"), 90.0);
        // Groups in groups give one area, one path for a side and one outline.
        expect("group", d.offset("v6", {{"distance", 2}, {"lines", "outline"}}), "v12 v13");
        expect("group, area", d.area("v12"), 30.0 * 38.0 + round);
        expect("group, outline", d.area("v13"), 4.0 * 100.0 + 2.0 * round);
        expect("group, sides", d.offset("v6", {{"distance", 2}, {"lines", "right"}}), "v14 v15");
        expect("group, right", d.length("v15"), 100.0);
        // Several objects, each by itself and in document order.
        expect("several", d.offset("v3 v2", {{"distance", 2}, {"lines", "both"}}), "v16 v17 v18");
        expect("several, line", d.length("v16"), 60.0);
        expect("several, square", d.area("v18"), 14.0 * 14.0 - 16.0 + round);
        expect("order", d.top(), "v1 v11 v8 v9 v10 v2 v16 v17 v3 v18 v6 v14 v15 v12 v13");
    }
    // Closed contours do not mind the new arguments.
    for (const double distance : {2.0, -2.0})
        for (const char* corners : {"round", "sharp", "bevel"}) {
            Drawing d(registry);
            const QJsonObject plain{{"distance", distance}, {"corners", corners}};
            expect("plain", d.offset("v3", plain), "v8");
            for (const char* lines : {"left", "right", "both", "outline"}) {
                QJsonObject more = plain;
                more["lines"] = lines;
                more["ends"] = "flat";
                d.offset("v3", more);
            }
            for (const char* id : {"v9", "v10", "v11", "v12"})
                expect(corners, d.contours(id) == d.contours("v8") ? "same" : "other", "same");
        }
    if (failures == 0)
        std::puts("ok");
    return failures == 0 ? 0 : 1;
}
