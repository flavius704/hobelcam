// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <map>
#include <numbers>
#include <vector>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Segment;
using geom::Vec2;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

constexpr double kPi = std::numbers::pi;

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addDrawCommands, addTransformCommands,
                               addArrangeCommands, addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1 with l1 Cut and l2 Mark, s2 with l3. Objects drawn count from v1.
Project blank() {
    Project p;
    p.name = str("Shapes");
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 4, 1};
    p.sheets = {sheet(str("s1"), str("Front"),
                      {layer(str("l1"), str("Cut")), layer(str("l2"), str("Mark"))}),
                sheet(str("s2"), str("Back"), {layer(str("l3"), str("Cut"))})};
    return p;
}

// Cancels at the question `stop`.
struct Watch final : RunWatch {
    bool isCancelled() const override { return asked >= stop; }
    void progress(std::optional<double> fraction, const QString&) override {
        ++asked;
        rises = rises && fraction && *fraction >= last && *fraction <= 1.0;
        last = fraction.value_or(0.0);
    }
    std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
    int stop = 1'000'000'000;
    int asked = 0;
    double last = 0.0;
    bool rises = true;
};

struct Drawing {
    Session session{registry(), blank()};

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            value = {};
            return reply.error().argument.isEmpty()
                       ? reply.error().code
                       : reply.error().code + u'@' + reply.error().argument;
        }
        value = reply.value().value;
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
    QString on(const char* name, const char* objects, QJsonObject args = {}) {
        args[str("objects")] = str(objects);
        return run(name, args);
    }
    void rectangle(double x, double y, double width, double height, const char* on = "l1") {
        QCOMPARE(run("draw.rectangle", {{str("on"), str(on)},
                                        {str("corner"), QJsonArray{x, y}},
                                        {str("size"), QJsonArray{width, height}}}),
                 str("accepted"));
    }
    void circle(double x, double y, double radius) {
        QCOMPARE(run("draw.circle", {{str("on"), str("l1")},
                                     {str("centre"), QJsonArray{x, y}},
                                     {str("radius"), radius}}),
                 str("accepted"));
    }
    void line(const QJsonArray& points, bool closed) {
        QCOMPARE(run("draw.polyline",
                     {{str("on"), str("l1")}, {str("points"), points}, {str("closed"), closed}}),
                 str("accepted"));
    }
    // The ids on a layer, bottom to top, a group's in brackets.
    QString ids(const char* layerId = "l1") const {
        QStringList all;
        for (const ObjectPtr& o : findLayer(session.project(), str(layerId))->layer->objects) {
            QString text = o->id;
            if (const auto* g = std::get_if<Group>(&o->content)) {
                QStringList children;
                for (const ObjectPtr& child : g->children)
                    children << child->id;
                text += u'(' + children.join(u' ') + u')';
            }
            all << text;
        }
        return all.join(u' ');
    }
    const Path& path(const char* id) const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
    // Outer contours run counter-clockwise and holes clockwise in what the commands make.
    double area(const char* id) const {
        double all = 0.0;
        for (const Contour& contour : path(id).contours)
            all += contour.signedArea();
        return all;
    }
    std::size_t segments(const char* id) const {
        std::size_t all = 0;
        for (const Contour& contour : path(id).contours)
            all += contour.segments().size();
        return all;
    }
    bool isLive(const char* id) const {
        return !std::holds_alternative<std::monostate>(path(id).live);
    }
    int treated() const { return value.value(str("treated")).toInt(-1); }
    // "v1 0,10 edge_too_short; ..."
    QString skipped() const {
        QStringList all;
        for (const QJsonValue& one : value.value(str("skipped")).toArray()) {
            const QJsonArray at = one[str("at")].toArray();
            all << QStringLiteral("%1 %2,%3 %4")
                       .arg(one[str("object")].toString())
                       .arg(at[0].toDouble())
                       .arg(at[1].toDouble())
                       .arg(one[str("reason")].toString());
        }
        all.sort();
        if (value.value(str("skipped_total")).toInt(-1) != all.size())
            return str("the total is wrong");
        return all.join(str("; "));
    }

    QJsonObject value;
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

bool same(double a, double b) {
    return std::abs(a - b) <= 1e-6;
}

#define NEAR(actual, expected)                                                                     \
    QVERIFY2(same(actual, expected), qPrintable(QStringLiteral("%1 instead of %2")                 \
                                                    .arg(actual, 0, 'g', 12)                       \
                                                    .arg(double(expected), 0, 'g', 12)))

// Where a right-angled corner gets a dogbone of radius r, the disc goes through the corner with
// its centre r away on the bisector, so r / sqrt 2 from both edges. Each edge cuts off a segment
// of the disc with half the angle pi / 4: r^2 (pi/4 - 1/2). Two of them make r^2 (pi/2 - 1).
double dogboneArea(double r) {
    return r * r * (kPi / 2.0 - 1.0);
}

} // namespace

class TestShapeCommands : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        QStringList names;
        for (const Command* c : registry().all()) {
            if (!c->name.startsWith(str("boolean.")) && !c->name.startsWith(str("corner.")) &&
                c->name != str("path.offset"))
                continue;
            names << c->name;
            QCOMPARE(declarationProblems(*c), QStringList());
            QVERIFY(canBeStep(*c));
        }
        QCOMPARE(names, str("boolean.intersect boolean.subtract boolean.union corner.chamfer "
                            "corner.dogbone corner.fillet corner.t-bone path.offset")
                            .split(u' '));
    }

    // ---- Merging

    void unite() {
        Drawing d;
        d.rectangle(100, 100, 1, 1);    // v1, stays below
        d.rectangle(0, 0, 10, 10);      // v2
        d.rectangle(200, 100, 1, 1);    // v3, stays between
        d.rectangle(5, 5, 10, 10);      // v4
        d.rectangle(30, 0, 2, 2, "l2"); // v5, on another layer and apart
        const Project before = d.session.project();
        ACCEPTED(d.on("boolean.union", "v5 v4 v2"));
        QCOMPARE(d.value, (QJsonObject{{str("id"), str("v2")}}));
        QCOMPARE(d.ids(), str("v1 v2 v3"));
        QCOMPARE(d.ids("l2"), QString());
        // 100 + 100 - 25 with eight corners, and the small one with four.
        QCOMPARE(d.path("v2").contours.size(), std::size_t(2));
        NEAR(d.area("v2"), 179.0);
        QCOMPARE(d.segments("v2"), std::size_t(12));
        QVERIFY(!d.isLive("v2"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(sameContent(d.session.project(), before));
    }

    void uniteKeepsHolesAndArcs() {
        Drawing d;
        // A ring in one object, by the even-odd rule, and a bar across half of it.
        d.circle(0, 0, 10);
        d.circle(0, 0, 6);
        ACCEPTED(d.on("boolean.subtract", "v1", {{str("cutters"), str("v2")}}));
        NEAR(d.area("v1"), kPi * 64.0);
        QCOMPARE(d.path("v1").contours.size(), std::size_t(2));
        d.rectangle(-20, 0, 40, 20); // v3
        ACCEPTED(d.on("boolean.union", "v1 v3"));
        // The bar, and the lower half of the ring, which close off half a disc between them.
        NEAR(d.area("v1"), 800.0 + kPi * 32.0);
        QCOMPARE(d.path("v1").contours.size(), std::size_t(2));
        for (const Segment& s : d.path("v1").contours[0].segments())
            if (s.kind() == Segment::Kind::Arc)
                QVERIFY(same(s.radius(), 10.0) || same(s.radius(), 6.0));
            else
                QCOMPARE(s.kind(), Segment::Kind::Line);
    }

    // A path that winds twice around a part of itself is empty there, as it is drawn.
    void selfOverlaps() {
        Drawing d;
        // 350 in all, and the loop from 5,5 to 15,10 lies in it once more.
        d.line({QJsonArray{0, 0}, QJsonArray{20, 0}, QJsonArray{20, 20}, QJsonArray{5, 20},
                QJsonArray{5, 5}, QJsonArray{15, 5}, QJsonArray{15, 10}, QJsonArray{0, 10}},
               true);
        ACCEPTED(d.on("boolean.union", "v1"));
        NEAR(d.area("v1"), 300.0);
    }

    // A group counts as everything in it, also where its members overlap an even number of times.
    void uniteGroups() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);                // v1
        d.rectangle(5, 0, 10, 10);                // v2
        ACCEPTED(d.on("arrange.group", "v1 v2")); // v3
        d.rectangle(5, 0, 5, 20);                 // v4
        ACCEPTED(d.on("boolean.union", "v3 v4"));
        QCOMPARE(d.ids(), str("v3"));
        NEAR(d.area("v3"), 150.0 + 50.0);
        QCOMPARE(d.path("v3").contours.size(), std::size_t(1));
        // One object is enough.
        ACCEPTED(d.on("boolean.union", "v3"));
        NEAR(d.area("v3"), 200.0);
    }

    void intersect() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.rectangle(5, 0, 10, 10);
        d.rectangle(0, 7, 20, 10);
        ACCEPTED(d.on("boolean.intersect", "all"));
        QCOMPARE(d.ids(), str("v1"));
        NEAR(d.area("v1"), 5.0 * 3.0);

        // A group is one of the two, whatever its members have in common.
        d.rectangle(100, 0, 10, 10);              // v4
        d.rectangle(120, 0, 10, 10);              // v5
        ACCEPTED(d.on("arrange.group", "v4 v5")); // v6
        d.rectangle(105, 0, 20, 5);               // v7
        ACCEPTED(d.on("boolean.intersect", "v6 v7"));
        QCOMPARE(d.ids(), str("v1 v6"));
        NEAR(d.area("v6"), 50.0);
        QCOMPARE(d.path("v6").contours.size(), std::size_t(2));

        const auto revision = d.session.revision();
        QCOMPARE(d.on("boolean.intersect", "v1 v6"), str("nothing_left@objects"));
        QCOMPARE(d.on("boolean.intersect", "v1"), str("out_of_range@objects"));
        QCOMPARE(d.session.revision(), revision);
    }

    void subtract() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);                // v1, loses a corner
        d.rectangle(50, 0, 10, 10);               // v2, not reached
        d.rectangle(9, 9, 1, 1);                  // v3, gone altogether
        d.rectangle(0, 20, 10, 10);               // v4, in a group with v5, which goes
        d.rectangle(11, 11, 1, 1);                // v5
        ACCEPTED(d.on("arrange.group", "v4 v5")); // v6
        d.rectangle(8, 8, 4, 4);                  // v7
        d.rectangle(12, 0, 2, 2);                 // v8, only beside v1
        const Project before = d.session.project();
        ACCEPTED(d.on("boolean.subtract", "v1 v2 v3 v6", {{str("cutters"), str("v7 v8")}}));
        QCOMPARE(d.value, (QJsonObject{{str("cut"), 2}, {str("removed"), 1}}));
        QCOMPARE(d.ids(), str("v1 v2 v6(v4)"));
        NEAR(d.area("v1"), 96.0);
        QCOMPARE(d.segments("v1"), std::size_t(6));
        QVERIFY(!d.isLive("v1") && d.isLive("v2") && d.isLive("v4"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(sameContent(d.session.project(), before));

        // A cutter that stays may be locked.
        d.rectangle(0, 0, 5, 5, "l2"); // v9
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l2")}}));
        QCOMPARE(d.on("boolean.subtract", "v1", {{str("cutters"), str("v9")}}),
                 str("locked@cutters"));
        ACCEPTED(d.on("boolean.subtract", "v1",
                      {{str("cutters"), str("v9")}, {str("keep_cutters"), true}}));
        QCOMPARE(d.ids("l2"), str("v9"));
        NEAR(d.area("v1"), 75.0);
    }

    // Everything is put back in one go, wherever it lies: what is changed, what goes and the
    // cutters.
    void subtractAcrossLayers() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);                  // v1, loses a corner
        d.rectangle(8, 8, 4, 4);                    // v2, a cutter between the objects
        d.rectangle(300, 0, 10, 10);                // v3, not named
        d.rectangle(9, 9, 1, 1, "l2");              // v4, gone altogether
        d.rectangle(100, 0, 10, 10, "l2");          // v5, in a group in a group with v6, which goes
        d.rectangle(108, 8, 1, 1, "l2");            // v6
        ACCEPTED(d.on("arrange.group", "v5 v6"));   // v7
        d.rectangle(109, 109, 1, 1, "l2");          // v8
        ACCEPTED(d.on("arrange.group", "v7 v8"));   // v9
        d.rectangle(107, 7, 5, 5, "l2");            // v10, a cutter on top of the objects
        d.rectangle(200, 0, 10, 10, "l2");          // v11, not reached
        d.rectangle(150, 0, 1, 1);                  // v12, in a group of cutters with v13
        d.rectangle(160, 0, 1, 1);                  // v13
        ACCEPTED(d.on("arrange.group", "v12 v13")); // v14
        QCOMPARE(d.ids("l2"), str("v4 v9(v7 v8) v10 v11"));
        const Project before = d.session.project();
        const QJsonObject cutters{{str("cutters"), str("v14 v10 v2")}};
        const QJsonObject kept{{str("cutters"), str("v14 v10 v2")}, {str("keep_cutters"), true}};
        const QJsonObject counts{{str("cut"), 2}, {str("removed"), 1}};

        ACCEPTED(d.on("boolean.subtract", "v11 v9 v4 v1", cutters));
        QCOMPARE(d.value, counts);
        QCOMPARE(d.ids(), str("v1 v3"));
        QCOMPARE(d.ids("l2"), str("v9(v7 v8) v11"));
        const auto inner = findObject(d.session.project(), str("v7"))->object;
        QCOMPARE(std::get<Group>(inner->content).children.size(), std::size_t(1));
        NEAR(d.area("v1"), 96.0);
        NEAR(d.area("v5"), 91.0);
        QVERIFY(d.isLive("v3") && d.isLive("v8") && d.isLive("v11"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(sameContent(d.session.project(), before));

        ACCEPTED(d.on("boolean.subtract", "v11 v9 v4 v1", kept));
        QCOMPARE(d.value, counts);
        QCOMPARE(d.ids(), str("v1 v2 v3 v14(v12 v13)"));
        QCOMPARE(d.ids("l2"), str("v9(v7 v8) v10 v11"));
        ACCEPTED(d.run("project.undo", {}));

        // Nothing to put back at all.
        const auto revision = d.session.revision();
        ACCEPTED(d.on("boolean.subtract", "v3 v11", kept));
        QCOMPARE(d.value, (QJsonObject{{str("cut"), 0}, {str("removed"), 0}}));
        QCOMPARE(d.session.revision(), revision);
        QVERIFY(sameContent(d.session.project(), before));
    }

    // Edges in common are no area in common.
    void subtractNeighbours() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.rectangle(10, 0, 10, 10);
        ACCEPTED(d.on("boolean.subtract", "v1", {{str("cutters"), str("v2")}}));
        QCOMPARE(d.value, (QJsonObject{{str("cut"), 0}, {str("removed"), 0}}));
        QVERIFY(d.isLive("v1"));
        QCOMPARE(d.ids(), str("v1"));
    }

    // ---- Offset

    void offset() {
        Drawing d;
        d.rectangle(0, 0, 10, 10); // v1
        d.rectangle(50, 0, 4, 40); // v2
        ACCEPTED(d.on("path.offset", "v1 v2", {{str("distance"), 2}}));
        QCOMPARE(d.value, (QJsonObject{{str("ids"), QJsonArray{str("v3"), str("v4")}},
                                       {str("vanished"), QJsonArray()}}));
        // Each directly above its own.
        QCOMPARE(d.ids(), str("v1 v3 v2 v4"));
        QVERIFY(d.isLive("v1"));
        // Four sides of 10 x 2, and the four corners together a disc.
        NEAR(d.area("v3"), 100.0 + 80.0 + 4.0 * kPi);
        QCOMPARE(d.segments("v3"), std::size_t(8));
        ACCEPTED(d.on("path.offset", "v1 v2", {{str("distance"), -2}}));
        QCOMPARE(d.value, (QJsonObject{{str("ids"), QJsonArray{str("v5")}},
                                       {str("vanished"), QJsonArray{str("v2")}}}));
        NEAR(d.area("v5"), 36.0);
        const auto revision = d.session.revision();
        ACCEPTED(d.on("path.offset", "v1", {{str("distance"), -6}}));
        QCOMPARE(d.session.revision(), revision);
    }

    void offsetToASide() {
        Drawing d;
        d.rectangle(0, 0, 10, 10); // v1
        d.rectangle(50, 0, 4, 40); // v2
        const auto by = [](double distance, const char* side, const char* corners) {
            return QJsonObject{{str("distance"), distance},
                               {str("side"), str(side)},
                               {str("corners"), str(corners)}};
        };
        ACCEPTED(d.on("path.offset", "v1", by(2, "outwards", "sharp"))); // v3
        NEAR(d.area("v3"), 14.0 * 14.0);
        QCOMPARE(d.segments("v3"), std::size_t(4));
        ACCEPTED(d.on("path.offset", "v1", by(2, "outwards", "bevel"))); // v4
        NEAR(d.area("v4"), 14.0 * 14.0 - 8.0);
        QCOMPARE(d.segments("v4"), std::size_t(8));
        ACCEPTED(d.on("path.offset", "v1", by(2, "inwards", "round"))); // v5
        NEAR(d.area("v5"), 36.0);
        // The sign goes on saying it where no side does.
        ACCEPTED(d.on("path.offset", "v1",
                      {{str("distance"), -2}, {str("corners"), str("sharp")}})); // v6
        NEAR(d.area("v6"), 36.0);
        ACCEPTED(d.on("arrange.delete", "v3 v4 v5 v6"));
        // The outer one below the inner one, and v2 is too narrow for one of them.
        ACCEPTED(d.on("path.offset", "v1 v2", by(2, "both", "sharp")));
        QCOMPARE(d.value, (QJsonObject{{str("ids"), QJsonArray{str("v7"), str("v8"), str("v9")}},
                                       {str("vanished"), QJsonArray{str("v2")}}}));
        QCOMPARE(d.ids(), str("v1 v7 v8 v2 v9"));
        NEAR(d.area("v7"), 14.0 * 14.0);
        NEAR(d.area("v8"), 36.0);
        NEAR(d.area("v9"), 8.0 * 44.0);
    }

    void offsetOpenLines() {
        Drawing d;
        d.line({QJsonArray{0, 0}, QJsonArray{50, 0}}, false); // v1
        const auto by = [](double distance, const char* lines, const char* ends = "round") {
            return QJsonObject{
                {str("distance"), distance}, {str("lines"), str(lines)}, {str("ends"), str(ends)}};
        };
        const auto startOf = [&](const char* id) { return d.path(id).contours.at(0).start(); };
        ACCEPTED(d.on("path.offset", "v1", by(5, "left"))); // v2
        QCOMPARE(startOf("v2"), (geom::Vec2{0, 5}));
        // The sign is for areas.
        ACCEPTED(d.on("path.offset", "v1", by(-5, "right"))); // v3
        QCOMPARE(startOf("v3"), (geom::Vec2{0, -5}));
        ACCEPTED(d.on("path.offset", "v1", by(5, "both"))); // v4 v5
        QCOMPARE(d.value.value(str("ids")).toArray(), (QJsonArray{str("v4"), str("v5")}));
        QCOMPARE(startOf("v4"), (geom::Vec2{0, 5}));
        QCOMPARE(startOf("v5"), (geom::Vec2{0, -5}));
        ACCEPTED(d.on("path.offset", "v1", by(5, "outline", "flat"))); // v6
        NEAR(d.area("v6"), 500.0);
        ACCEPTED(d.on("path.offset", "v1", by(5, "outline"))); // v7
        NEAR(d.area("v7"), 500.0 + 25.0 * kPi);
        QCOMPARE(d.ids(), str("v1 v7 v6 v4 v5 v3 v2"));
        // A side with nothing left is told, as with areas.
        ACCEPTED(d.run("draw.arc", {{str("on"), str("l1")}, // v8
                                    {str("centre"), QJsonArray{100, 0}},
                                    {str("radius"), 4},
                                    {str("start"), 0},
                                    {str("sweep"), 180}}));
        ACCEPTED(d.on("path.offset", "v8", by(5, "both"))); // v9
        QCOMPARE(d.value, (QJsonObject{{str("ids"), QJsonArray{str("v9")}},
                                       {str("vanished"), QJsonArray{str("v8")}}}));
        NEAR(startOf("v9").x, 109.0);
    }

    // What is closed goes on by side and sign, what is open by lines.
    void offsetOpenAndClosedTogether() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);                               // v1
        d.line({QJsonArray{100, 0}, QJsonArray{150, 0}}, false); // v2
        ACCEPTED(d.on("arrange.group", "v1 v2"));                // v3
        ACCEPTED(d.on("path.offset", "v3",
                      {{str("distance"), 2},
                       {str("side"), str("inwards")},
                       {str("lines"), str("right")}})); // v4 v5
        QCOMPARE(d.value.value(str("ids")).toArray(), (QJsonArray{str("v4"), str("v5")}));
        NEAR(d.area("v4"), 36.0);
        QCOMPARE(d.path("v5").contours.at(0).start(), (geom::Vec2{100, -2}));
        // And alone, an area does not mind.
        d.rectangle(0, 50, 10, 10); // v6
        ACCEPTED(d.on("path.offset", "v6", {{str("distance"), 2}, {str("lines"), str("both")}}));
        QCOMPARE(d.value.value(str("ids")).toArray(), (QJsonArray{str("v7")}));
    }

    // A group is one area: what its members have in common gets no line.
    void offsetGroupsAndHoles() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.rectangle(10, 0, 10, 10);
        ACCEPTED(d.on("arrange.group", "v1 v2"));                     // v3
        ACCEPTED(d.on("path.offset", "v3", {{str("distance"), -1}})); // v4
        NEAR(d.area("v4"), 18.0 * 8.0);
        d.rectangle(100, 0, 20, 20); // v5
        d.rectangle(105, 5, 10, 10); // v6
        ACCEPTED(d.on("boolean.subtract", "v5", {{str("cutters"), str("v6")}}));
        ACCEPTED(d.on("path.offset", "v5", {{str("distance"), 2}})); // v7
        NEAR(d.area("v7"), 400.0 + 160.0 + 4.0 * kPi - 36.0);
    }

    // ---- Corners

    void fillet() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.rectangle(20, 0, 10, 10);
        ACCEPTED(d.on("arrange.group", "v1 v2")); // v3
        const Project before = d.session.project();
        ACCEPTED(d.on("corner.fillet", "v3", {{str("radius"), 2}}));
        QCOMPARE(d.treated(), 8);
        QCOMPARE(d.skipped(), QString());
        QCOMPARE(d.ids(), str("v3(v1 v2)"));
        // Each corner loses a square of 2 without a quarter disc.
        NEAR(d.area("v1"), 100.0 - 4.0 * (4.0 - kPi));
        QCOMPARE(d.segments("v2"), std::size_t(8));
        QVERIFY(!d.isLive("v1"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(sameContent(d.session.project(), before));

        // Named corners of one square only, one of them twice; the other square stays.
        ACCEPTED(d.on(
            "corner.fillet", "v3",
            {{str("radius"), 2},
             {str("at"), QJsonArray{QJsonArray{10, 10}, QJsonArray{0.004, 0}, QJsonArray{0, 0}}}}));
        QCOMPARE(d.treated(), 2);
        NEAR(d.area("v1"), 100.0 - 2.0 * (4.0 - kPi));
        QVERIFY(d.isLive("v2"));
    }

    // Two squares in a group that touch at a corner, and a corner named by the number of its
    // segment.
    void cornersByNumber() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.rectangle(10, 10, 10, 10);
        ACCEPTED(d.on("arrange.group", "v1 v2")); // v3
        d.rectangle(100, 0, 10, 10);              // v4
        const Project before = d.session.project();
        const auto numbers = [](std::initializer_list<int> all) {
            QJsonArray made;
            for (const int number : all)
                made.append(number);
            return made;
        };
        // Counted as query.segments does, through one square and then the other.
        std::vector<int> shared;
        int count = 0;
        for (const char* id : {"v1", "v2"})
            for (const Segment& segment : d.path(id).contours[0].segments()) {
                if (segment.start() == Vec2{10, 10})
                    shared.push_back(count);
                ++count;
            }
        QCOMPARE(shared.size(), std::size_t(2));
        QVERIFY(shared[0] < 4 && shared[1] >= 4);

        const std::map<const char*, QJsonObject> all{
            {"corner.fillet", {{str("radius"), 2}}},
            {"corner.chamfer", {{str("distance"), 2}}},
            {"corner.dogbone", {{str("radius"), 2}, {str("side"), str("inside")}}},
            {"corner.t-bone", {{str("radius"), 2}, {str("side"), str("inside")}}}};
        for (const auto& [command, given] : all) {
            QJsonObject args = given;
            args.insert(str("at"), QJsonArray{QJsonValue(QJsonArray{10, 10})});
            ACCEPTED(d.on(command, "v3", args));
            QCOMPARE(d.treated(), 2);
            ACCEPTED(d.run("project.undo", {}));
            for (const int which : {0, 1}) {
                args = given;
                args.insert(str("segments"), numbers({shared[std::size_t(which)]}));
                ACCEPTED(d.on(command, "v3", args));
                QCOMPARE(d.treated(), 1);
                QCOMPARE(d.segments(which ? "v1" : "v2"), std::size_t(4));
                QVERIFY(d.segments(which ? "v2" : "v1") > 4);
                ACCEPTED(d.run("project.undo", {}));
            }
            QVERIFY(sameContent(d.session.project(), before));

            const auto revision = d.session.revision();
            args.insert(str("segments"), numbers({7, 8}));
            QCOMPARE(d.on(command, "v3", args), str("not_found@segments"));
            args.insert(str("segments"), numbers({0}));
            args.insert(str("at"), QJsonArray{QJsonValue(QJsonArray{0, 0})});
            QCOMPARE(d.on(command, "v3", args), str("invalid_params@segments"));
            args.remove(str("at"));
            QCOMPARE(d.on(command, "v3 v4", args), str("invalid_params@segments"));
            args.insert(str("segments"), numbers({-1}));
            QCOMPARE(d.on(command, "v3", args), str("out_of_range@segments"));
            QCOMPARE(d.session.revision(), revision);
        }
        // Several, one of them twice, and the last there is.
        ACCEPTED(d.on("corner.fillet", "v3",
                      {{str("radius"), 2}, {str("segments"), numbers({7, 0, 7})}}));
        QCOMPARE(d.treated(), 2);
        QCOMPARE(d.segments("v1"), std::size_t(5));
        QCOMPARE(d.segments("v2"), std::size_t(5));
        // The start of an open contour is no corner.
        d.line({QJsonArray{0, 50}, QJsonArray{10, 50}, QJsonArray{10, 60}}, false); // v5
        ACCEPTED(
            d.on("corner.fillet", "v5", {{str("radius"), 3}, {str("segments"), numbers({0, 1})}}));
        QCOMPARE(d.treated(), 1);
        QCOMPARE(d.skipped(), str("v5 0,50 no_corner"));
    }

    // Numbers go on through groups in groups, and an open contour's end has none.
    void cornersByNumberInGroups() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);                                                 // v1
        d.line({QJsonArray{20, 0}, QJsonArray{30, 0}, QJsonArray{30, 10}}, false); // v2
        d.rectangle(40, 0, 10, 10);                                                // v3
        d.rectangle(60, 0, 10, 10);                                                // v4
        ACCEPTED(d.on("arrange.group", "v2 v3"));                                  // v5
        ACCEPTED(d.on("arrange.group", "v5 v1 v4"));                               // v6
        Registry reading;
        QVERIFY(addQueryCommands(reading));
        Session reader(reading, d.session.project());
        const auto listed =
            reader.run(str("query.segments"), {{str("object"), str("v6")}}, Author::Mcp);
        QVERIFY(listed);
        const QJsonArray all = listed.value().value.value(str("segments")).toArray();
        QCOMPARE(all.size(), 14);
        for (int i = 0; i < 14; ++i) {
            const auto revision = d.session.revision();
            ACCEPTED(d.on("corner.chamfer", "v6",
                          {{str("distance"), 2}, {str("segments"), QJsonArray{i}}}));
            const QString owner = all[i][str("object")].toString();
            const bool isEnd = !all[i][str("closed")].toBool() && d.treated() == 0;
            if (isEnd) {
                QCOMPARE(owner, str("v2"));
                QCOMPARE(d.session.revision(), revision);
                continue;
            }
            QCOMPARE(d.treated(), 1);
            for (const char* id : {"v1", "v2", "v3", "v4"})
                QCOMPARE(d.segments(id),
                         std::size_t(str(id) == str("v2") ? 2 : 4) + std::size_t(owner == str(id)));
            const QJsonArray from = all[i][str("from")].toArray();
            const Vec2 at{from[0].toDouble(), from[1].toDouble()};
            for (const Segment& s : d.path(owner.toLatin1()).contours[0].segments())
                QVERIFY(s.start() != at);
            ACCEPTED(d.run("project.undo", {}));
        }
        const auto revision = d.session.revision();
        const auto refused = [&](const QJsonValue& numbers) {
            return d.on("corner.chamfer", "v6", {{str("distance"), 2}, {str("segments"), numbers}});
        };
        for (const QJsonValue& wrong :
             {QJsonValue(1), QJsonValue(QJsonArray{1.5}), QJsonValue(QJsonArray{str("1")}),
              QJsonValue(QJsonArray{QJsonValue()}), QJsonValue(QJsonArray{1e300})})
            QCOMPARE(refused(wrong), str("wrong_type@segments"));
        QCOMPARE(refused(QJsonArray{}), str("out_of_range@segments"));
        QCOMPARE(refused(QJsonArray{14}), str("not_found@segments"));
        QCOMPARE(refused(QJsonArray{9007199254740991.0}), str("not_found@segments"));
        QCOMPARE(d.session.revision(), revision);
    }

    // Two corners of a side of 10 cannot both have a radius of 6. The one further left is kept,
    // then the lower one, so the corner at 10,10 finds both its sides free.
    void filletWithoutRoom() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        ACCEPTED(d.on("corner.fillet", "v1", {{str("radius"), 6}}));
        QCOMPARE(d.treated(), 2);
        QCOMPARE(d.skipped(), str("v1 0,10 edge_too_short; v1 10,0 edge_too_short"));
        NEAR(d.area("v1"), 100.0 - 2.0 * (36.0 - 9.0 * kPi));
        // Nothing done makes no step, and a live shape stays one.
        d.rectangle(20, 0, 10, 10); // v2
        const auto revision = d.session.revision();
        ACCEPTED(d.on("corner.fillet", "v2", {{str("radius"), 11}}));
        QCOMPARE(d.treated(), 0);
        QCOMPARE(d.session.revision(), revision);
        QVERIFY(d.isLive("v2"));
    }

    void filletOfOpenLines() {
        Drawing d;
        d.line({QJsonArray{0, 0}, QJsonArray{10, 0}, QJsonArray{10, 10}}, false);
        ACCEPTED(d.on("corner.fillet", "v1", {{str("radius"), 3}}));
        QCOMPARE(d.treated(), 1);
        QVERIFY(same(d.path("v1").contours[0].length(), 14.0 + 1.5 * kPi));
        // Its ends are no corners.
        ACCEPTED(d.on(
            "corner.chamfer", "v1",
            {{str("distance"), 1}, {str("at"), QJsonArray{QJsonArray{10, 10}, QJsonArray{0, 0}}}}));
        QCOMPARE(d.skipped(), str("v1 0,0 no_corner; v1 10,10 no_corner"));
    }

    void chamfer() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        ACCEPTED(d.on("corner.chamfer", "v1", {{str("distance"), 2}}));
        QCOMPARE(d.treated(), 4);
        NEAR(d.area("v1"), 100.0 - 4.0 * 2.0);
    }

    void dogbone_data() {
        QTest::addColumn<QString>("side");
        QTest::addColumn<int>("outer");
        QTest::addColumn<int>("hole");
        QTest::addColumn<int>("island");
        QTest::addColumn<int>("notched");
        // How many corners of each are cut. The first three are squares within each other. The
        // last is an L with five corners that point out and one that points in.
        QTest::newRow("inside") << str("inside") << 4 << 4 << 4 << 5;
        QTest::newRow("outside") << str("outside") << 0 << 0 << 0 << 1;
        QTest::newRow("nesting") << str("nesting") << 0 << 4 << 0 << 1;
    }

    void dogbone() {
        QFETCH(QString, side);
        QFETCH(int, outer);
        QFETCH(int, hole);
        QFETCH(int, island);
        QFETCH(int, notched);
        Drawing d;
        d.rectangle(0, 0, 100, 100);
        d.rectangle(20, 20, 60, 60);
        d.rectangle(40, 40, 20, 20);
        d.line({QJsonArray{200, 0}, QJsonArray{240, 0}, QJsonArray{240, 20}, QJsonArray{220, 20},
                QJsonArray{220, 40}, QJsonArray{200, 40}},
               true);
        // Drawn on the other sheet, the same squares have nothing around them.
        d.rectangle(20, 20, 60, 60, "l3"); // v5
        // The direction of a contour means nothing.
        ACCEPTED(d.on("transform.mirror", "v2", {{str("about"), QJsonArray{50, 50}}}));
        ACCEPTED(d.on("transform.mirror", "v4", {{str("about"), QJsonArray{220, 0}}}));
        const auto area = [&](const char* id) { return std::abs(d.area(id)); };
        QCOMPARE(area("v4"), 1200.0);
        ACCEPTED(d.on("corner.dogbone", "all",
                      {{str("radius"), 2.5}, {str("clearance"), 0.5}, {str("side"), side}}));
        QCOMPARE(d.skipped(), QString());
        QCOMPARE(d.treated(), outer + hole + island + notched + (side == u"inside" ? 4 : 0));
        const double cut = dogboneArea(3.0);
        // Inside, the cutter makes a contour larger, and outside smaller.
        NEAR(area("v1"), 10000.0 + outer * cut);
        NEAR(area("v2"), 3600.0 + hole * cut);
        NEAR(area("v3"), 400.0 + island * cut);
        NEAR(area("v4"), 1200.0 + (side == u"inside" ? 1 : -1) * notched * cut);
        QCOMPARE(d.isLive("v5"), side != u"inside");
    }

    // 0.1 + 0.2 is not the same number as 0.3 to the last digit, and has to do the same.
    void numbersAtTheirLimits() {
        Drawing d;
        d.rectangle(0, 0, 40, 0.6);
        ACCEPTED(d.run("shape.rectangle", {{str("object"), str("v1")}, {str("radius"), 0.1 + 0.2}}));
        QCOMPARE(d.run("shape.rectangle", {{str("object"), str("v1")}, {str("radius"), 0.301}}),
                 str("out_of_range@radius"));

        const auto star = [&](double outer, double inner) {
            return d.run("draw.star", {{str("on"), str("l1")},
                                       {str("centre"), QJsonArray{100, 0}},
                                       {str("outer"), outer},
                                       {str("inner"), inner},
                                       {str("tips"), 5}});
        };
        QCOMPARE(star(0.1 + 0.2, 0.3), str("out_of_range@inner"));
        QCOMPARE(star(0.3, 0.1 + 0.2), str("out_of_range@inner"));
        ACCEPTED(star(0.3, 0.299));
    }

    // Drawn a thousandth of a millimetre large and enlarged after that. The sizes are still those
    // from before, and a difference of 0.05 mm on the sheet is one in the tenth digit there.
    void sizesBeforeTheMatrix() {
        Drawing d;
        ACCEPTED(d.run("draw.star", {{str("on"), str("l1")},
                                     {str("centre"), QJsonArray{0, 0}},
                                     {str("outer"), 0.001},
                                     {str("inner"), 0.0005},
                                     {str("tips"), 5}}));
        d.rectangle(0, 0, 0.002, 0.002);
        ACCEPTED(d.on("transform.scale", "all",
                      {{str("x"), 100000}, {str("about"), QJsonArray{0, 0}}}));
        ACCEPTED(d.run("shape.star", {{str("object"), str("v1")}, {str("inner"), 0.0009995}}));
        QCOMPARE(d.run("shape.star", {{str("object"), str("v1")}, {str("inner"), 0.001}}),
                 str("out_of_range@inner"));
        ACCEPTED(d.run("shape.rectangle", {{str("object"), str("v2")}, {str("radius"), 0.001}}));
        QCOMPARE(d.run("shape.rectangle", {{str("object"), str("v2")}, {str("radius"), 0.0010005}}),
                 str("out_of_range@radius"));
    }

    // docs/limits.md: lengths count as the same up to 0.000001 mm. That is a length on the sheet,
    // whatever a matrix did to the sizes before.
    void theSameLengthOnTheSheet_data() {
        QTest::addColumn<double>("scale");
        QTest::newRow("as drawn") << 1.0;
        QTest::newRow("made smaller") << 1e-3;
        QTest::newRow("made larger") << 1e5;
    }
    void theSameLengthOnTheSheet() {
        QFETCH(double, scale);
        const auto said = [&](double side, double radius, double outer, double inner) {
            Drawing d;
            d.rectangle(0, 0, side / scale, side / scale);
            const QString made = d.run("draw.star", {{str("on"), str("l1")},
                                                     {str("centre"), QJsonArray{0, 0}},
                                                     {str("outer"), outer / scale},
                                                     {str("inner"), 0.5 * inner / scale},
                                                     {str("tips"), 5}});
            const QString scaled = d.on("transform.scale", "all",
                                        {{str("x"), scale}, {str("about"), QJsonArray{0, 0}}});
            if (made != u"accepted" || scaled != u"accepted")
                return made + u' ' + scaled;
            return d.run("shape.rectangle",
                         {{str("object"), str("v1")}, {str("radius"), radius / scale}}) +
                   u' ' +
                   d.run("shape.star", {{str("object"), str("v2")}, {str("inner"), inner / scale}});
        };
        // A side and its half, both written with six digits.
        QCOMPARE(said(2.116667, 1.058334, 10, 9.9999995), str("accepted out_of_range@inner"));
        QCOMPARE(said(10, 5.000002, 10, 9.999998), str("out_of_range@radius accepted"));
    }
    void theSameLengthWhereItIsDrawn() {
        Drawing d;
        const auto round = [&](double radius) {
            return d.run("draw.rectangle", {{str("on"), str("l1")},
                                            {str("corner"), QJsonArray{0, 0}},
                                            {str("size"), QJsonArray{2.116667, 9}},
                                            {str("radius"), radius}});
        };
        ACCEPTED(round(1.058334));
        QCOMPARE(round(1.058336), str("out_of_range@radius"));
        const auto star = [&](double inner) {
            return d.run("draw.star", {{str("on"), str("l1")},
                                       {str("centre"), QJsonArray{0, 0}},
                                       {str("outer"), 10},
                                       {str("inner"), inner},
                                       {str("tips"), 5}});
        };
        QCOMPARE(star(9.9999995), str("out_of_range@inner"));
        ACCEPTED(star(9.999998));
    }

    // Stretched to one side or slanted, a size grows by more in one direction than in another. What
    // is taken as the same moves nothing by more than 0.000001 mm in any of them.
    void theSameLengthInEveryDirection_data() {
        QTest::addColumn<double>("x");
        QTest::addColumn<double>("y");
        QTest::addColumn<double>("slant");
        QTest::newRow("larger along x") << 1e4 << 1.0 << 0.0;
        QTest::newRow("larger along y") << 1.0 << 1e4 << 0.0;
        QTest::newRow("smaller along y") << 1.0 << 1e-3 << 0.0;
        QTest::newRow("one larger, one smaller") << 1e-3 << 1e3 << 0.0;
        QTest::newRow("slanted") << 1.0 << 1.0 << 80.0;
        QTest::newRow("slanted and larger") << 30.0 << 2e3 << -60.0;
        QTest::newRow("slanted and smaller") << 0.01 << 0.002 << 45.0;
    }
    void theSameLengthInEveryDirection() {
        QFETCH(double, x);
        QFETCH(double, y);
        QFETCH(double, slant);
        Drawing d;
        d.rectangle(0, 0, 10, 16);
        ACCEPTED(d.run("draw.star", {{str("on"), str("l1")},
                                     {str("centre"), QJsonArray{0, 0}},
                                     {str("outer"), 10},
                                     {str("inner"), 5},
                                     {str("tips"), 5}}));
        const QJsonArray about{0, 0};
        ACCEPTED(
            d.on("transform.scale", "all", {{str("x"), x}, {str("y"), y}, {str("about"), about}}));
        ACCEPTED(d.on("transform.rotate", "all", {{str("angle"), 27}, {str("about"), about}}));
        if (slant < 0.0 || slant > 0.0)
            ACCEPTED(d.on("transform.skew", "all", {{str("x"), slant}, {str("about"), about}}));
        // The most that a length grows, looked for in all directions.
        double grows = 0.0;
        for (int i = 0; i < 36000; ++i)
            grows = std::max(grows, geom::length(d.path("v1").matrix.applyToVector(
                                        geom::directionDegrees(i / 200.0))));
        for (const double off : {0.0, 0.5, 0.99, 1.01, 2.0, 1000.0}) {
            const double here = off * 1e-6 / grows;
            const bool same = off < 1.0;
            QCOMPARE(
                d.run("shape.rectangle", {{str("object"), str("v1")}, {str("radius"), 5.0 + here}}),
                same ? str("accepted") : str("out_of_range@radius"));
            QCOMPARE(std::get<RectangleShape>(d.path("v1").live).radius, 5.0);
            QCOMPARE(d.run("shape.star", {{str("object"), str("v2")}, {str("inner"), 10.0 - here}}),
                     same ? str("out_of_range@inner") : str("accepted"));
        }
    }

    // The nesting is read from every contour chosen, whatever objects they are in.
    void nestingWithinOneObject() {
        Drawing d;
        d.rectangle(0, 0, 100, 100);
        d.rectangle(20, 20, 60, 60);
        ACCEPTED(d.on("boolean.subtract", "v1", {{str("cutters"), str("v2")}}));
        ACCEPTED(d.on("corner.dogbone", "v1", {{str("radius"), 3}, {str("side"), str("nesting")}}));
        QCOMPARE(d.treated(), 4);
        NEAR(d.area("v1"), 6400.0 - 4.0 * dogboneArea(3.0));

        // Contours that cross are neither inside nor outside each other. Others go on.
        Drawing crossing;
        crossing.rectangle(0, 0, 20, 20);
        crossing.rectangle(10, 10, 20, 20);
        crossing.rectangle(100, 0, 50, 50);
        crossing.rectangle(110, 10, 20, 20);
        ACCEPTED(crossing.on("corner.dogbone", "all",
                             {{str("radius"), 3}, {str("side"), str("nesting")}}));
        QCOMPARE(crossing.treated(), 4);
        QCOMPARE(crossing.skipped(), str("v1 0,0 unclear_side; v2 10,10 unclear_side"));
    }

    // The triangle goes through two corners of the square and covers its upper right half, so
    // the square's edges stay whole, two with the part inside and two with it outside.
    void sidesThatDiffer() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.line({QJsonArray{-10, 20}, QJsonArray{20, -10}, QJsonArray{20, 20}}, true);
        ACCEPTED(
            d.on("corner.dogbone", "all", {{str("radius"), 1}, {str("side"), str("nesting")}}));
        QCOMPARE(d.treated(), 0);
        QCOMPARE(d.skipped(), str("v1 0,0 unclear_side; v2 -10,20 unclear_side"));
    }

    // One exactly on another leaves nothing of either.
    void nestingOfDuplicates() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.rectangle(0, 0, 10, 10);
        ACCEPTED(
            d.on("corner.dogbone", "all", {{str("radius"), 1}, {str("side"), str("nesting")}}));
        QCOMPARE(d.treated(), 0);
        QCOMPARE(d.skipped(), str("v1 0,0 unclear_side; v2 0,0 unclear_side"));
    }

    void flatCorners() {
        Drawing d;
        // An octagon has corners of 135 degrees, one with nine sides of 140, with ten of 144.
        for (const int sides : {8, 10})
            ACCEPTED(d.run("draw.polygon", {{str("on"), str("l1")},
                                            {str("centre"), QJsonArray{100 * sides, 0}},
                                            {str("radius"), 40},
                                            {str("vertices"), sides}}));
        const QJsonObject args{{str("radius"), 1}, {str("side"), str("inside")}};
        ACCEPTED(d.on("corner.dogbone", "v1", args));
        QCOMPARE(d.treated(), 8);
        ACCEPTED(d.on("corner.dogbone", "v2", args));
        QCOMPARE(d.treated(), 0);
        ACCEPTED(
            d.on("corner.dogbone", "v2",
                 {{str("radius"), 1}, {str("side"), str("inside")}, {str("largest_angle"), 145}}));
        QCOMPARE(d.treated(), 10);
    }

    void tbone_data() {
        QTest::addColumn<QString>("edge");
        QTest::addColumn<double>("width");
        QTest::addColumn<double>("height");
        // How far the discs reach out of a rectangle of 30 x 20 with its corner at 0,0.
        QTest::newRow("horizontal") << str("horizontal") << 30.0 << 24.0;
        QTest::newRow("vertical") << str("vertical") << 34.0 << 20.0;
        QTest::newRow("longer") << str("longer") << 30.0 << 24.0;
        QTest::newRow("shorter") << str("shorter") << 34.0 << 20.0;
    }

    void tbone() {
        QFETCH(QString, edge);
        QFETCH(double, width);
        QFETCH(double, height);
        Drawing d;
        d.rectangle(0, 0, 30, 20);
        ACCEPTED(d.on("corner.t-bone", "v1",
                      {{str("radius"), 2}, {str("side"), str("inside")}, {str("edge"), edge}}));
        QCOMPARE(d.treated(), 4);
        // Half a disc at each corner.
        NEAR(d.area("v1"), 600.0 + 8.0 * kPi);
        NEAR(d.path("v1").contours[0].bounds().width(), width);
        NEAR(d.path("v1").contours[0].bounds().height(), height);
    }

    // At the top right corner of a square, out of the top or out of the right side.
    void tboneEdgeByPlace() {
        QJsonObject args{{str("radius"), 2},
                         {str("side"), str("inside")},
                         {str("at"), QJsonArray{QJsonValue(QJsonArray{20, 20})}}};
        for (const bool isTop : {true, false}) {
            Drawing d;
            d.rectangle(0, 0, 20, 20);
            args[str("edge_near")] = isTop ? QJsonArray{8, 20} : QJsonArray{20, 8};
            // Which says nothing then.
            args[str("edge")] = isTop ? str("vertical") : str("horizontal");
            ACCEPTED(d.on("corner.t-bone", "v1", args));
            QCOMPARE(d.treated(), 1);
            NEAR(d.path("v1").contours[0].bounds().width(), isTop ? 20.0 : 22.0);
            NEAR(d.path("v1").contours[0].bounds().height(), isTop ? 22.0 : 20.0);
        }
    }

    // A corner of 80 degrees and one of 100 are ten away from a right angle.
    void tboneNearRightAngles() {
        Drawing d;
        const double lean = 20.0 / std::tan(80.0 * kPi / 180.0);
        d.line({QJsonArray{0, 0}, QJsonArray{40, 0}, QJsonArray{40, 20}, QJsonArray{lean, 20}},
               true);
        QJsonObject args{{str("radius"), 2}, {str("side"), str("inside")}};
        ACCEPTED(d.on("corner.t-bone", "v1", args));
        QCOMPARE(d.treated(), 2);
        QCOMPARE(d.value[str("skipped_total")].toInt(), 2);
        QVERIFY(d.skipped().contains(str("v1 0,0 not_right_angle")));
        ACCEPTED(d.run("project.undo", {}));
        args[str("largest_deviation")] = 11;
        ACCEPTED(d.on("corner.t-bone", "v1", args));
        QCOMPARE(d.treated(), 4);
        // Outside a convex shape the cutter reaches every corner, which only a named one says.
        ACCEPTED(d.run("project.undo", {}));
        args[str("side")] = str("outside");
        ACCEPTED(d.on("corner.t-bone", "v1", args));
        QCOMPARE(d.skipped(), QString());
        args[str("at")] = QJsonArray{QJsonValue(QJsonArray{40, 0})};
        ACCEPTED(d.on("corner.t-bone", "v1", args));
        QCOMPARE(d.skipped(), str("v1 40,0 reachable"));
    }

    // ---- Refusals

    void refusedCallsChangeNothing() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);                                             // v1
        d.line({QJsonArray{0, 0}, QJsonArray{5, 5}, QJsonArray{9, 0}}, false); // v2, open
        d.rectangle(0, 0, 10, 10, "l2");                                       // v3, locked
        d.rectangle(0, 0, 10, 10, "l3");                                       // v4, other sheet
        ACCEPTED(d.run("draw.rectangle", {{str("on"), str("l1")},
                                          {str("corner"), QJsonArray{999999990, 0}},
                                          {str("size"), QJsonArray{10, 10}}})); // v5, far away
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l2")}}));
        const Project before = d.session.project();
        const auto revision = d.session.revision();
        const QJsonObject cutBy2{{str("cutters"), str("v2")}};
        const QJsonObject inside{{str("radius"), 1}, {str("side"), str("inside")}};
        const QJsonObject far{{str("radius"), 1},
                              {str("at"), QJsonArray{QJsonValue(QJsonArray{0, 0.02})}}};
        const std::vector<std::tuple<const char*, const char*, QJsonObject, const char*>> calls{
            {"boolean.union", "v1 v2", {}, "open_contour@objects"},
            {"boolean.union", "v1 v3", {}, "locked@objects"},
            {"boolean.union", "v1 v4", {}, "other_sheet@objects"},
            {"boolean.union", "kind=text", {}, "not_found@objects"},
            {"boolean.intersect", "v1 v2", {}, "open_contour@objects"},
            {"boolean.intersect", "v1 v4", {}, "other_sheet@objects"},
            {"boolean.subtract", "v1", {}, "missing_argument@cutters"},
            {"boolean.subtract", "v1", cutBy2, "open_contour@cutters"},
            {"boolean.subtract", "v2", {{str("cutters"), str("v1")}}, "open_contour@objects"},
            {"boolean.subtract", "v1", {{str("cutters"), str("v1")}}, "out_of_range@cutters"},
            {"boolean.subtract", "v1", {{str("cutters"), str("v4")}}, "other_sheet@cutters"},
            {"boolean.subtract", "v1", {{str("cutters"), str("kind=text")}}, "not_found@cutters"},
            {"boolean.subtract", "v3", {{str("cutters"), str("v1")}}, "locked@objects"},
            {"path.offset", "v2", {{str("distance"), 1}}, "open_contour@objects"},
            {"path.offset", "v3", {{str("distance"), 1}}, "locked@objects"},
            {"path.offset", "v1", {{str("distance"), 0}}, "out_of_range@distance"},
            {"path.offset",
             "v1",
             {{str("distance"), -1}, {str("side"), str("inwards")}},
             "out_of_range@distance"},
            {"path.offset",
             "v1",
             {{str("distance"), 0}, {str("side"), str("both")}},
             "out_of_range@distance"},
            {"path.offset", "v5", {{str("distance"), 15}}, "not_computable@objects"},
            {"corner.fillet", "v1", {{str("radius"), 0}}, "out_of_range@radius"},
            {"corner.fillet", "v3", {{str("radius"), 1}}, "locked@objects"},
            {"corner.fillet", "v1", far, "not_found@at"},
            {"corner.chamfer", "v1", {}, "missing_argument@distance"},
            {"corner.dogbone", "v1", {{str("radius"), 1}}, "missing_argument@side"},
            {"corner.dogbone", "v1 v2", inside, "open_contour@objects"},
            {"corner.dogbone",
             "v5",
             {{str("radius"), 4}, {str("side"), str("inside")}},
             "out_of_range@objects"},
            {"corner.t-bone", "v2", inside, "open_contour@objects"},
            {"corner.t-bone", "v3", inside, "locked@objects"},
        };
        for (const auto& [name, objects, args, expected] : calls) {
            QCOMPARE(
                QStringLiteral("%1 %2 %3").arg(str(name), str(objects), d.on(name, objects, args)),
                QStringLiteral("%1 %2 %3").arg(str(name), str(objects), str(expected)));
            QCOMPARE(d.session.revision(), revision);
        }
        QVERIFY(sameContent(d.session.project(), before));
    }

    // Putting the results back is part of what a person waits for, and nobody can stop it there.
    void doesNotStallAfterTheLastQuestion_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        QTest::newRow("union") << str("boolean.union") << QJsonObject{};
        QTest::newRow("fillet") << str("corner.fillet") << QJsonObject{{str("radius"), 0.3}};
        QTest::newRow("dogbone") << str("corner.dogbone")
                                 << QJsonObject{{str("radius"), 0.3}, {str("side"), str("inside")}};
        QTest::newRow("subtract") << str("boolean.subtract")
                                  << QJsonObject{{str("cutters"), str("layer=Strip")}};
    }
    void doesNotStallAfterTheLastQuestion() {
        QFETCH(QString, name);
        QFETCH(QJsonObject, args);
        // Processor time, since the machine can be busy with something else.
        struct Clock final : RunWatch {
            bool isCancelled() const override { return false; }
            void progress(std::optional<double>, const QString&) override { asked = std::clock(); }
            std::optional<Error> admit(const Reply&, const Project*) override {
                admitted = std::clock();
                return {};
            }
            std::clock_t begun = std::clock();
            std::clock_t asked = 0;
            std::clock_t admitted = 0;
        };
        constexpr int kCount = 6000;
        std::vector<ObjectPtr> squares;
        for (int i = 0; i < kCount; ++i)
            squares.push_back(
                hobel::test::square(QStringLiteral("v%1").arg(i + 1), 3.0 * i, 0.0, 2.0));
        Project many = blank();
        many.next.object = kCount + 2;
        many.next.layer = 3;
        // One strip through the lower half of every square.
        const auto strip = hobel::test::square(QStringLiteral("v%1").arg(kCount + 1), -1.0,
                                               1.0 - 3.0 * kCount, 3.0 * kCount);
        many.sheets[0] = sheet(str("s1"), str("Front"),
                               {layer(str("l1"), str("Cut"), std::move(squares)),
                                layer(str("l2"), str("Strip"), {strip})});
        Session session(registry(), std::move(many));
        args[str("objects")] = str("layer=Cut");
        Clock clock;
        const auto reply = session.run(name, args, Author::Mcp, 0, &clock);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        const auto after = clock.admitted - clock.asked;
        const auto before = clock.asked - clock.begun;
        QVERIFY2(after < before, qPrintable(QStringLiteral("%1 s after %2 s of work")
                                                .arg(double(after) / CLOCKS_PER_SEC)
                                                .arg(double(before) / CLOCKS_PER_SEC)));
    }

    // An open line has no inside to a boolean command. Here it is often what is to be moved.
    void hintsNameWhatHelps() {
        Drawing d;
        d.rectangle(0, 0, 100, 60);
        d.line({QJsonArray{0, 100}, QJsonArray{50, 100}}, false);
        const auto hint = [&](const char* name, const QJsonObject& args) {
            const auto reply = d.session.run(str(name), args, Author::Mcp);
            return reply ? str("accepted") : reply.error().code + u": " + reply.error().hint;
        };
        const QString open =
            hint("path.offset", {{str("objects"), str("v2")}, {str("distance"), 1}});
        QVERIFY2(open.startsWith(u"open_contour") && open.contains(u"\"lines\""), qPrintable(open));
        const QString merged = hint("boolean.union", {{str("objects"), str("v1 v2")}});
        QVERIFY2(merged.startsWith(u"open_contour: Close it") && !merged.contains(u"lines"),
                 qPrintable(merged));
        const QString far =
            hint("path.offset", {{str("objects"), str("v1")}, {str("distance"), 1e9}});
        QVERIFY2(far.startsWith(u"not_computable") && far.contains(u"smaller distance"),
                 qPrintable(far));
    }

    // Many small shapes as well as few large ones, wherever it is stopped.
    void stopsWithoutATrace_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        const QString shapes = str("v1 v2 v3 v4 v5 v6"), lines = str("v7 v8");
        const auto row = [](const char* label, const char* name, const QJsonObject& args) {
            QTest::newRow(label) << str(name) << args;
        };
        row("union", "boolean.union", {{str("objects"), shapes}});
        row("intersect", "boolean.intersect", {{str("objects"), shapes}});
        row("subtract", "boolean.subtract",
            {{str("objects"), str("v1 v2 v3 v4 v5")}, {str("cutters"), str("v6")}});
        row("offset", "path.offset",
            {{str("objects"), shapes}, {str("distance"), 1}, {str("side"), str("both")}});
        row("offset lines", "path.offset",
            {{str("objects"), lines}, {str("distance"), 1}, {str("lines"), str("both")}});
        row("offset both", "path.offset",
            {{str("objects"), shapes + u' ' + lines},
             {str("distance"), 1},
             {str("lines"), str("outline")}});
        row("fillet", "corner.fillet", {{str("objects"), shapes}, {str("radius"), 2}});
        row("chamfer", "corner.chamfer", {{str("objects"), shapes}, {str("distance"), 2}});
        row("dogbone", "corner.dogbone",
            {{str("objects"), shapes}, {str("radius"), 2}, {str("side"), str("inside")}});
        row("T-bone", "corner.t-bone",
            {{str("objects"), shapes}, {str("radius"), 2}, {str("side"), str("nesting")}});
    }
    void stopsWithoutATrace() {
        QFETCH(QString, name);
        QFETCH(QJsonObject, args);
        Drawing d;
        for (int i = 0; i < 6; ++i)
            d.rectangle(i, i, 50, 40);
        for (int i = 0; i < 2; ++i)
            d.line({QJsonArray{0, 100 + 10 * i}, QJsonArray{50, 100}, QJsonArray{90, 130}}, false);
        const Project before = d.session.project();
        const auto revision = d.session.revision();
        int asked = 1;
        for (int stop = 1; stop <= asked; ++stop) {
            Watch watch;
            watch.stop = stop;
            const auto reply = d.session.run(name, args, Author::Mcp, 0, &watch);
            QVERIFY(!reply);
            QCOMPARE(reply.error().code, str("cancelled"));
            QCOMPARE(watch.asked, stop);
            QCOMPARE(d.session.revision(), revision);
            QVERIFY(sameContent(d.session.project(), before));
            if (stop == 1) {
                Drawing other;
                for (int i = 0; i < 6; ++i)
                    other.rectangle(i, i, 50, 40);
                for (int i = 0; i < 2; ++i)
                    other.line(
                        {QJsonArray{0, 100 + 10 * i}, QJsonArray{50, 100}, QJsonArray{90, 130}},
                        false);
                Watch whole;
                QVERIFY(other.session.run(name, args, Author::Mcp, 0, &whole));
                QVERIFY(whole.rises);
                asked = whole.asked;
                QVERIFY(asked >= 2);
            }
        }
    }
};

HOBEL_TEST_MAIN(TestShapeCommands)
#include "tst_shape_commands.moc"
