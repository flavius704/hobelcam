// SPDX-License-Identifier: EUPL-1.2
// Tests by the reviewer of M5-08: what a client sees of the commands for nodes.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <limits>
#include <numbers>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::ContourBuilder;
using geom::Segment;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addDrawCommands, addTransformCommands,
                               addArrangeCommands, addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("%s", qPrintable(added.error().message));
        return made;
    }();
    return r;
}

ObjectPtr path(const char* id, std::vector<Contour> contours, Live live = {}) {
    return std::make_shared<const Object>(
        Object{str(id), Path{std::move(contours), std::move(live), {}, {}}, {}});
}

// On l1: v1, a circle of two arcs and an open curve without a handle at its start. The group v2
// of v3, a live rectangle. v4, a closed curve with one node. v5, a line and a curve that turns
// back in the line's direction beyond its end.
Project sample() {
    Project p;
    p.name = str("Nodes");
    p.defaultSize = {600.0, 400.0};
    p.next = {2, 2, 6};
    p.sheets = {sheet(
        str("s1"), str("Front"),
        {layer(str("l1"), str("Cut"),
               {path("v1", {*ContourBuilder({5, 0}).arcTo({-5, 0}, 1).arcTo({5, 0}, 1).close(),
                            *ContourBuilder({20, 0}).cubicTo({20, 0}, {30, 10}, {40, 0}).open()}),
                group(str("v2"), {path("v3", {*geom::rectangleOutline({60, 0}, 10, 10, 0)},
                                       RectangleShape{60, 0, 10, 10, 0})}),
                path("v4", {*Contour::fromSegments(
                               {Segment::cubic({0, 50}, {10, 50}, {0, 60}, {0, 50})}, true)}),
                path("v5", {*ContourBuilder({0, 80})
                                 .lineTo({10, 80})
                                 .cubicTo({40, 80}, {40, 80}, {20, 80})
                                 .cubicTo({20, 90}, {30, 90}, {30, 80})
                                 .open()})})})};
    return p;
}

QJsonArray at(double x, double y) {
    return {x, y};
}

struct Drawing {
    Session session{registry(), sample()};
    QJsonObject value;

    QString run(const char* name, QJsonObject args, ClientId client = 0) {
        const auto reply = session.run(str(name), args, Author::Mcp, client);
        value = reply ? reply.value().merged() : QJsonObject();
        if (!reply)
            return reply.error().code;
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
    bool has(const char* id) const { return findObject(session.project(), str(id)).has_value(); }
    const Path& path(const char* id) const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
    bool isLive(const char* id) const {
        return !std::holds_alternative<std::monostate>(path(id).live);
    }
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

// One call of each command, on v1 with its nodes 0 to 3 and segments 0 to 2.
std::vector<std::pair<const char*, QJsonObject>> oneOfEach() {
    const QString v1 = str("v1");
    return {
        {"node.move", {{"object", v1}, {"nodes", QJsonArray{1, 1, 3}}, {"by", at(1, 2)}}},
        {"node.move-handle", {{"object", v1}, {"node", 3}, {"side", "in"}, {"to", at(33, 9)}}},
        {"node.set-type", {{"object", v1}, {"nodes", QJsonArray{0, 1}}, {"type", "corner"}}},
        {"node.add", {{"object", v1}, {"at", at(0, 5)}}},
        {"node.remove", {{"object", v1}, {"nodes", QJsonArray{3}}}},
        {"node.set-kind", {{"object", v1}, {"segments", QJsonArray{0}}, {"kind", "line"}}},
        {"node.set-start", {{"object", v1}, {"node", 1}}},
        {"node.reverse", {{"objects", v1}}},
    };
}

} // namespace

class NodeCommandsReview : public QObject {
    Q_OBJECT

private slots:
    void eachIsOneStep() {
        for (const auto& [name, args] : oneOfEach()) {
            if (str(name) == str("node.set-type"))
                continue; // two arcs have no handles, so that nothing changes
            Drawing d;
            const Project before = d.session.project();
            QJsonObject dry = args;
            dry["dry_run"] = true;
            ACCEPTED(d.run(name, dry));
            QVERIFY(sameContent(d.session.project(), before));
            QCOMPARE(d.session.revision(), 0);

            ACCEPTED(d.run(name, args));
            QCOMPARE(d.session.revision(), 1);
            QVERIFY2(!sameContent(d.session.project(), before), name);
            ACCEPTED(d.run("project.undo", {}));
            QVERIFY2(sameContent(d.session.project(), before), name);
            QVERIFY(!d.session.canUndo());
        }
    }

    void refusedAfterAnotherClient() {
        for (const auto& [name, args] : oneOfEach()) {
            Drawing d;
            ACCEPTED(d.run("node.move",
                           {{"object", "v1"}, {"nodes", QJsonArray{2}}, {"by", at(0, 1)}}, 1));
            const Project before = d.session.project();
            QJsonObject guarded = args;
            guarded["unchanged_since"] = 0;
            guarded["unchanged_ids"] = QJsonArray{"v1"};
            QCOMPARE(d.run(name, guarded, 2), str("items_changed"));
            QVERIFY(sameContent(d.session.project(), before));
            QCOMPARE(d.session.revision(), 1);
            // The guard is for the others only.
            ACCEPTED(d.run(name, guarded, 1));
        }
    }

    // Two ends of what can be stored are 2e9 mm apart: no move is longer.
    void movedFartherThanAnything() {
        Drawing d;
        for (const double much : {1.999e9, 2.1e9, -2.1e9, 1e300})
            QCOMPARE(d.run("node.move",
                           {{"object", "v1"}, {"nodes", QJsonArray{0}}, {"by", at(0, much)}}),
                     str("out_of_range"));
    }

    // From one end of what can be stored to the other and back.
    void longestMove() {
        Drawing d;
        const auto move = [&](double by) {
            return d.run("node.move",
                         {{"object", "v1"}, {"nodes", QJsonArray{0}}, {"by", at(by, 0)}});
        };
        ACCEPTED(move(-1e9 - 5));
        ACCEPTED(move(2e9));
        QCOMPARE(d.path("v1").contours.at(0).start(), (geom::Vec2{1e9, 0}));
        QCOMPARE(move(-2e9 - 1), str("out_of_range"));
        ACCEPTED(move(-2e9));
        QCOMPARE(d.path("v1").contours.at(0).start(), (geom::Vec2{-1e9, 0}));
        QCOMPARE(d.path("v1").contours.size(), std::size_t(2));
    }

    // Numbers no place can have: refused with nothing changed, or done with no contour lost.
    void farPlacesLoseNothing() {
        for (const double much :
             {3e9, 1e154, 1e200, 1e300, 1.797e308, std::numeric_limits<double>::max()}) {
            for (const auto& to : {at(much, 0), at(0, -much), at(-much, much), at(much, much)}) {
                std::vector<std::pair<const char*, QJsonObject>> calls;
                for (int i = 0; i < 4; ++i)
                    calls.push_back({"node.move", {{"nodes", QJsonArray{i}}, {"by", to}}});
                calls.push_back({"node.move", {{"nodes", QJsonArray{0, 1, 2, 3}}, {"by", to}}});
                for (const bool alone : {false, true}) {
                    for (int i = 0; i < 3; ++i)
                        calls.push_back(
                            {"node.bend",
                             {{"segment", i}, {"t", 0.3}, {"to", to}, {"alone", alone}}});
                    calls.push_back({"node.move-handle",
                                     {{"node", 2}, {"side", "out"}, {"to", to}, {"alone", alone}}});
                    calls.push_back({"node.move-handle",
                                     {{"node", 3}, {"side", "in"}, {"to", to}, {"alone", alone}}});
                }
                calls.push_back({"node.add", {{"at", to}, {"radius", 1e9}}});
                for (auto& [name, args] : calls) {
                    Drawing d;
                    const Project before = d.session.project();
                    args["object"] = "v1";
                    if (d.run(name, args) != str("accepted")) {
                        QVERIFY2(sameContent(d.session.project(), before), name);
                        continue;
                    }
                    QVERIFY2(d.path("v1").contours.size() == 2, name);
                }
                for (const char* name : {"transform.move", "transform.rotate", "transform.scale"}) {
                    Drawing d;
                    const Project before = d.session.project();
                    QJsonObject args{{"objects", "v1 v3 v4 v5"}};
                    args[str(name) == str("transform.move") ? "by" : "about"] = to;
                    if (str(name) == str("transform.rotate"))
                        args["angle"] = 30;
                    if (str(name) == str("transform.scale"))
                        args["x"] = 2;
                    QCOMPARE_NE(d.run(name, args), str("missing_argument"));
                    if (!sameContent(d.session.project(), before))
                        for (const char* id : {"v1", "v3", "v4", "v5"})
                            QVERIFY2(d.path(id).contours.size() == (str(id) == str("v1") ? 2 : 1),
                                     name);
                }
            }
        }
    }

    void badNumbers() {
        Drawing d;
        const Project before = d.session.project();
        const double huge = std::numeric_limits<double>::max();
        const auto move = [&](const QJsonValue& number, const QJsonArray& by) {
            return d.run("node.move",
                         {{"object", "v1"}, {"nodes", QJsonArray{number}}, {"by", by}});
        };
        for (const QJsonValue& number :
             {QJsonValue(0.5), QJsonValue("0"), QJsonValue(1e300), QJsonValue(), QJsonValue(-1),
              QJsonValue(4), QJsonValue(true)})
            QVERIFY(move(number, at(1, 1)) != str("accepted"));
        for (const double much : {1e10, 1e200, huge, -huge})
            QVERIFY(move(0, at(much, 0)) != str("accepted"));
        for (const double much : {1e10, 1e200, huge}) {
            QVERIFY(d.run("node.add", {{"object", "v1"}, {"at", at(much, much)}}) !=
                    str("accepted"));
            QVERIFY(d.run("node.move-handle",
                          {{"object", "v1"}, {"node", 3}, {"side", "in"}, {"to", at(0, much)}}) !=
                    str("accepted"));
        }
        QVERIFY(sameContent(d.session.project(), before));
        QCOMPARE(d.session.revision(), 0);
    }

    void liveUntilItChanges() {
        Drawing d;
        ACCEPTED(
            d.run("node.move", {{"object", "v3"}, {"nodes", QJsonArray{0}}, {"by", at(0, 0)}}));
        ACCEPTED(d.run("node.set-start", {{"object", "v3"}, {"node", 0}}));
        QVERIFY(d.isLive("v3"));
        QCOMPARE(d.session.revision(), 0);
        ACCEPTED(d.run("node.add", {{"object", "v3"}, {"at", at(65, 0)}}));
        QVERIFY(!d.isLive("v3"));
        QCOMPARE(d.path("v3").contours[0].segments().size(), 5u);
    }

    void hiddenLayer() {
        Drawing d;
        ACCEPTED(d.run("layer.show", {{"id", "l1"}, {"visible", false}}));
        ACCEPTED(d.run("query.nodes", {{"object", "v1"}}));
        ACCEPTED(
            d.run("node.move", {{"object", "v1"}, {"nodes", QJsonArray{0}}, {"by", at(1, 1)}}));
    }

    // The task: adding and removing a node gives the same shape within 0.001 mm.
    void addedAndRemovedOnALoop() {
        Drawing d;
        ACCEPTED(d.run("node.add", {{"object", "v4"}, {"at", at(3.75, 53.75)}}));
        const int node = d.value["node"].toInt();
        ACCEPTED(d.run("node.remove", {{"object", "v4"}, {"nodes", QJsonArray{node}}}));
        QVERIFY2(d.has("v4"), "the object is gone");
    }

    void addedAndRemovedWithoutAHandle() {
        Drawing d;
        // The middle: (20 + 3 * 20 + 3 * 30 + 40) / 8 = 26.25 and 3 * 10 / 8 = 3.75.
        ACCEPTED(d.run("node.add", {{"object", "v1"}, {"at", at(26.25, 3.75)}}));
        const int node = d.value["node"].toInt();
        QCOMPARE(node, 3);
        ACCEPTED(d.run("node.remove", {{"object", "v1"}, {"nodes", QJsonArray{node}}}));
        const Segment& s = d.path("v1").contours[1].segments()[0];
        // A cubic is the same curve only with the same control points.
        QVERIFY2(
            std::hypot(s.control1().x - 20, s.control1().y) < 0.01,
            qPrintable(QStringLiteral("handle at %1,%2").arg(s.control1().x).arg(s.control1().y)));
    }

    // A circle without one of its two nodes, in a path with another contour: what is left takes
    // every other command, and undoing them gives the circle back.
    void whatIsLeftOfACircle() {
        const std::vector<std::pair<const char*, QJsonObject>> then = {
            {"node.move", {{"object", "v1"}, {"nodes", QJsonArray{0}}, {"by", at(1, 2)}}},
            {"node.move-handle",
             {{"object", "v1"}, {"node", 0}, {"side", "out"}, {"to", at(9, 9)}}},
            {"node.set-type", {{"object", "v1"}, {"nodes", QJsonArray{0}}, {"type", "smooth"}}},
            {"node.set-type", {{"object", "v1"}, {"nodes", QJsonArray{0}}, {"type", "corner"}}},
            {"node.add", {{"object", "v1"}, {"at", at(5, 3)}}},
            {"node.set-kind", {{"object", "v1"}, {"segments", QJsonArray{0}}, {"kind", "arc"}}},
            {"node.set-kind", {{"object", "v1"}, {"segments", QJsonArray{0}}, {"kind", "line"}}},
            {"node.set-start", {{"object", "v1"}, {"node", 0}}},
            {"node.reverse", {{"objects", "v1"}}},
            {"node.remove", {{"object", "v1"}, {"nodes", QJsonArray{0}}}},
            {"path.simplify", {{"objects", "v1"}}},
            {"path.fit-arcs", {{"objects", "v1"}}},
        };
        for (const auto& [name, args] : then) {
            Drawing d;
            const Project circle = d.session.project();
            ACCEPTED(d.run("node.remove", {{"object", "v1"}, {"nodes", QJsonArray{1}}}));
            QCOMPARE(d.value["nodes"].toInt(), 3);
            QCOMPARE(d.path("v1").contours.size(), 2u);
            const Project left = d.session.project();
            const auto revision = d.session.revision();
            ACCEPTED(d.run(name, args));
            if (d.session.revision() != revision)
                ACCEPTED(d.run("project.undo", {}));
            QVERIFY(sameContent(d.session.project(), left));
            ACCEPTED(d.run("project.undo", {}));
            QVERIFY(sameContent(d.session.project(), circle));
        }
    }

    void theGroupGoesWithItsLastPath() {
        Drawing d;
        const Project before = d.session.project();
        ACCEPTED(d.run("node.remove", {{"object", "v3"}, {"nodes", QJsonArray{0, 1, 2}}}));
        QCOMPARE(d.value["nodes"].toInt(), 0);
        QVERIFY(!d.has("v3") && !d.has("v2"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(sameContent(d.session.project(), before));
    }

    // The one curve that is left of a circle cannot be shut to a point, but one handle can go.
    void aLoopIsNotShut() {
        Drawing d;
        ACCEPTED(d.run("node.remove", {{"object", "v1"}, {"nodes", QJsonArray{1}}}));
        QJsonObject shut{{"object", "v1"}, {"node", 0}, {"side", "out"}, {"to", at(5, 0)}};
        QCOMPARE(d.run("node.move-handle", shut), str("degenerate"));
        QCOMPARE(d.session.revision(), 1);
        shut["alone"] = true;
        ACCEPTED(d.run("node.move-handle", shut));
    }

    // "What cannot be an arc, as its middle is in line with its ends, is left out with the reason
    // straight", and the others become arcs.
    void arcsWhereTheyCanBe() {
        Drawing d;
        ACCEPTED(d.run("node.set-kind",
                       {{"object", "v5"}, {"segments", QJsonArray{1, 2}}, {"kind", "arc"}}));
        QCOMPARE(d.value["skipped_total"].toInt(), 1);
        QCOMPARE(d.path("v5").contours[0].segments()[2].kind(), Segment::Kind::Arc);
    }
};

HOBEL_TEST_MAIN(NodeCommandsReview)
#include "review_node_commands.moc"
