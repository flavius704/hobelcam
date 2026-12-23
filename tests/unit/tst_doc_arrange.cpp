// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/selector.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Segment;
using geom::Transform;
using geom::Vec2;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

template <typename T> QString code(const Result<T>& result) {
    return result ? QStringLiteral("accepted") : result.error().code;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        auto added = addStructureCommands(made);
        if (added)
            added = addDrawCommands(made);
        if (added)
            added = addTransformCommands(made);
        if (added)
            added = addArrangeCommands(made);
        if (!added)
            qFatal("The commands do not follow the registry rules: %s",
                   qPrintable(added.error().message));
        return made;
    }();
    return r;
}

ObjectPtr textObject(const Id& id) {
    Path path;
    path.contours = std::get<Path>(square(id, 10, 10, 2)->content).contours;
    TextShape text;
    text.text = str("A");
    text.family = str("Sans");
    text.em = 2.0;
    text.x = 10.0;
    text.y = 10.0;
    path.live = text;
    return std::make_shared<const Object>(Object{id, std::move(path), {}});
}

// s1 (600 x 400) with l1 holding v1 (unit square at 0,0), v2 (group of v3 at 10,0 and
// v4 at 20,0), v5 (text) and l2 (locked, holding v6); s2 with l3 holding v7.
Project sample() {
    Project p;
    p.name = str("Sample");
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 4, 8};
    auto l2 = std::make_shared<Layer>(*layer(str("l2"), str("Locked"), {square(str("v6"), 5, 5)}));
    l2->locked = true;
    p.sheets.push_back(sheet(
        str("s1"), str("Front"),
        {layer(str("l1"), str("Cut"),
               {square(str("v1"), 0, 0),
                group(str("v2"), {square(str("v3"), 10, 0), square(str("v4"), 20, 0, 2)}),
                textObject(str("v5"))}),
         l2}));
    p.sheets.push_back(
        sheet(str("s2"), str("Back"), {layer(str("l3"), str("Cut"), {square(str("v7"), 0, 0)})}));
    return p;
}

QJsonArray xy(double x, double y) {
    return QJsonArray{x, y};
}

struct Run {
    Session& session;
    Result<Reply> operator()(const char* name, const QJsonObject& args = {}) const {
        auto reply = session.run(str(name), args, Author::Mcp);
        if (reply) {
            const QString unsound = problems(session.project()).join(u'\n');
            QTest::qVerify(unsound.isEmpty(), "problems() is empty", qPrintable(unsound), __FILE__,
                           __LINE__);
        }
        return reply;
    }
};

const Object& object(const Session& session, const char* id) {
    return *findObject(session.project(), str(id))->object;
}

const Path& pathOf(const Object& object) {
    return std::get<Path>(object.content);
}

const Contour& contourOf(const Session& session, const char* id) {
    return pathOf(object(session, id)).contours.front();
}

std::vector<Vec2> corners(const Contour& contour) {
    std::vector<Vec2> all;
    for (const Segment& s : contour.segments())
        all.push_back(s.start());
    return all;
}

bool near(Vec2 a, Vec2 b, double tolerance = geom::tol::kSamePoint) {
    return std::hypot(a.x - b.x, a.y - b.y) <= tolerance;
}

// The ids of a layer's top-level objects, bottom to top.
QStringList onLayer(const Session& session, const char* layerId) {
    QStringList ids;
    for (const ObjectPtr& o : findLayer(session.project(), str(layerId))->layer->objects)
        ids << o->id;
    return ids;
}

QStringList idsOf(const Result<Reply>& reply) {
    QStringList ids;
    for (const QJsonValue& id : reply.value().value.value(QStringLiteral("ids")).toArray())
        ids << id.toString();
    return ids;
}

QStringList inGroup(const Session& session, const char* id) {
    QStringList ids;
    for (const ObjectPtr& o : std::get<Group>(object(session, id).content).children)
        ids << o->id;
    return ids;
}

QStringList list(const char* text) {
    return str(text).split(u' ', Qt::SkipEmptyParts);
}

} // namespace

class TestDocArrange : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        QStringList names;
        for (const Command* c : registry().all())
            if (c->name.startsWith(str("arrange.")) || c->name == u"transform.array" ||
                c->name == u"layer.move-objects") {
                names << c->name;
                QCOMPARE(c->effect, Command::Effect::Modifies);
                QCOMPARE(c->arguments.front().name, str("objects"));
                QVERIFY(!c->details.isEmpty());
            }
        names.sort();
        QCOMPARE(names, list("arrange.convert-to-path arrange.copy arrange.delete arrange.group "
                             "arrange.reorder arrange.ungroup layer.move-objects transform.array"));
    }

    void copy() {
        Session session(registry(), sample());
        const Run run{session};
        const auto copied =
            run("arrange.copy", {{str("objects"), str("v1 v2")}, {str("by"), xy(0, 5)}});
        QVERIFY(copied);
        // New ids at every depth, in document order; each copy directly above its original.
        QCOMPARE(idsOf(copied), list("v8 v9"));
        QCOMPARE(onLayer(session, "l1"), list("v1 v8 v2 v9 v5"));
        QCOMPARE(inGroup(session, "v9"), list("v10 v11"));
        QCOMPARE(corners(contourOf(session, "v8")).front(), (Vec2{0, 5}));
        QCOMPARE(corners(contourOf(session, "v11")).front(), (Vec2{20, 5}));
        QCOMPARE(corners(contourOf(session, "v1")).front(), (Vec2{0, 0}));

        // To another layer: on top, in document order. A locked original may be copied
        // away from its layer.
        const auto moved = run("arrange.copy", {{str("objects"), str("v6 v5")}, {str("to"), str("l3")}});
        QVERIFY(moved);
        QCOMPARE(idsOf(moved), list("v12 v13"));
        QCOMPARE(onLayer(session, "l3"), list("v7 v12 v13"));
        QCOMPARE(pathOf(object(session, "v12")), pathOf(object(session, "v5")));
    }

    void deleteObjects() {
        Session session(registry(), sample());
        const Run run{session};
        const auto removed = run("arrange.delete", {{str("objects"), str("v2 v1")}});
        QVERIFY(removed);
        QCOMPARE(removed.value().value.value(QStringLiteral("removed")).toInt(), 2);
        QCOMPARE(onLayer(session, "l1"), list("v5"));
        QVERIFY(!findObject(session.project(), str("v3")));
    }

    void groupAndUngroup() {
        Session session(registry(), sample());
        const Run run{session};
        // The group goes where the topmost of them was, they keep their order.
        const auto grouped = run("arrange.group", {{str("objects"), str("v5 v1")}});
        QVERIFY(grouped);
        QCOMPARE(grouped.value().value.value(QStringLiteral("id")).toString(), str("v8"));
        QCOMPARE(onLayer(session, "l1"), list("v2 v8"));
        QCOMPARE(inGroup(session, "v8"), list("v1 v5"));

        const auto put = run("arrange.group", {{str("objects"), str("v2")}});
        QVERIFY(put);
        QCOMPARE(onLayer(session, "l1"), list("v9 v8"));
        QCOMPARE(inGroup(session, "v9"), list("v2"));

        // Groups inside stay groups; both groups give back their objects in place.
        const auto ungrouped = run("arrange.ungroup", {{str("objects"), str("v9 v8")}});
        QVERIFY(ungrouped);
        QCOMPARE(idsOf(ungrouped), list("v2 v1 v5"));
        QCOMPARE(onLayer(session, "l1"), list("v2 v1 v5"));
        QCOMPARE(inGroup(session, "v2"), list("v3 v4"));
        QVERIFY(run("arrange.ungroup", {{str("objects"), str("v2")}}));
        QCOMPARE(onLayer(session, "l1"), list("v3 v4 v1 v5"));
    }

    void groupBelowOthersAndUngroupMany() {
        Session session(registry(), sample());
        const Run run{session};
        // The topmost of them is below v5, and the group stays below it too.
        QVERIFY(run("arrange.group", {{str("objects"), str("v2 v1")}}));
        QCOMPARE(onLayer(session, "l1"), list("v8 v5"));
        QCOMPARE(inGroup(session, "v8"), list("v1 v2"));
        QVERIFY(run("arrange.group", {{str("objects"), str("v5")}}));
        // The lower group has two objects, so the upper one's place must be taken first.
        const auto ungrouped = run("arrange.ungroup", {{str("objects"), str("v8 v9")}});
        QCOMPARE(idsOf(ungrouped), list("v1 v2 v5"));
        QCOMPARE(onLayer(session, "l1"), list("v1 v2 v5"));
    }

    // Members of newer versions stay with their object, spelled as they were.
    void unknownMembersAreKept() {
        const Members kept{{str("skew"), "{\"b\":1.50e+0, \"a\":12345678901234567890}"},
                           {str("taper"), "\"\\u0041\""}};
        Project p = test::emptyProject();
        Path path;
        path.contours.push_back(*geom::ellipseOutline({0, 0}, 2, 1));
        path.live = EllipseShape{0, 0, 2, 1};
        path.unknownParams = kept;
        insertObject(p, str("l1"), 0,
                     std::make_shared<const Object>(Object{str("v1"), std::move(path), {}}));
        p.next.object = 2;
        Session session(registry(), p);
        const Run run{session};
        const auto membersOf = [&](const char* id) {
            return pathOf(object(session, id)).unknownParams;
        };
        QVERIFY(run("arrange.copy", {{str("objects"), str("v1")}, {str("by"), xy(5, 0)}}));
        QVERIFY(run("transform.scale",
                    {{str("objects"), str("v2")}, {str("x"), 200}, {str("about"), xy(0, 0)}}));
        QVERIFY(run("arrange.group", {{str("objects"), str("v1 v2")}}));
        QCOMPARE(membersOf("v1"), kept);
        QCOMPARE(membersOf("v2"), kept);
        QVERIFY(run("arrange.convert-to-path", {{str("objects"), str("v3")}}));
        QCOMPARE(membersOf("v2"), Members{});
        QVERIFY(run("project.undo"));
        QCOMPARE(membersOf("v2"), kept);
    }

    void convertToPath() {
        Session session(registry(), sample());
        const Run run{session};
        const auto drawn = run("draw.rectangle", {{str("on"), str("l1")},
                                                  {str("corner"), xy(0, 0)},
                                                  {str("size"), xy(4, 2)}});
        QVERIFY(drawn);
        QVERIFY(run("transform.rotate", {{str("objects"), str("v8")}, {str("angle"), 30}}));
        const Contour turned = contourOf(session, "v8");
        QVERIFY(run("arrange.group", {{str("objects"), str("v5 v8")}}));
        const ObjectPtr square = findObject(session.project(), str("v1"))->object;

        const auto converted = run("arrange.convert-to-path", {{str("objects"), str("v1 v9")}});
        QVERIFY(converted);
        QCOMPARE(converted.value().value.value(QStringLiteral("converted")).toInt(), 2);
        for (const char* id : {"v5", "v8"}) {
            const Path& path = pathOf(object(session, id));
            QVERIFY(std::holds_alternative<std::monostate>(path.live));
            QCOMPARE(path.matrix, Transform{});
            QVERIFY(path.unknownParams.empty());
        }
        QCOMPARE(contourOf(session, "v8"), turned);
        // A path stays the very same object.
        QCOMPARE(findObject(session.project(), str("v1"))->object, square);

        const auto again = run("arrange.convert-to-path", {{str("objects"), str("v9")}});
        QCOMPARE(again.value().value.value(QStringLiteral("converted")).toInt(), 0);
    }

    void convertUnknownKind() {
        Project p = sample();
        Path path = std::get<Path>(square(str("v1"), 0, 0)->content);
        path.live = UnknownShape{str("spiral"), {{str("b"), "1"}}, false};
        const auto contours = path.contours;
        QVERIFY(replaceObject(
            p, std::make_shared<const Object>(Object{
                   str("v1"), std::move(path), {{QString(), str("a"), str("b"), QString()}}})));
        Session session(registry(), p);
        const Run run{session};
        const auto converted = run("arrange.convert-to-path", {{str("objects"), str("v1")}});
        QCOMPARE(converted.value().value.value(QStringLiteral("converted")).toInt(), 1);
        const ObjectPtr plain = findObject(session.project(), str("v1"))->object;
        QVERIFY((std::get<Path>(plain->content) == Path{contours, {}, {}, {}}));
        QCOMPARE(plain->unknown.size(), std::size_t(1));
    }

    void gridArray() {
        Session session(registry(), sample());
        const Run run{session};
        const auto made = run("transform.array", {{str("objects"), str("v1")},
                                                  {str("kind"), str("grid")},
                                                  {str("columns"), 3},
                                                  {str("rows"), 2},
                                                  {str("spacing"), xy(2, -3)}});
        QVERIFY(made);
        QCOMPARE(idsOf(made), list("v8 v9 v10 v11 v12"));
        QCOMPARE(onLayer(session, "l1"), list("v1 v8 v9 v10 v11 v12 v2 v5"));
        const std::vector<Vec2> expected{{2, 0}, {4, 0}, {0, -3}, {2, -3}, {4, -3}};
        for (std::size_t i = 0; i < expected.size(); ++i)
            QCOMPARE(corners(contourOf(session, qPrintable(idsOf(made)[qsizetype(i)]))).front(),
                     expected[i]);

        // A group is copied whole; one by one changes nothing.
        const auto groups = run("transform.array", {{str("objects"), str("v2")},
                                                    {str("kind"), str("grid")},
                                                    {str("rows"), 2},
                                                    {str("spacing"), xy(0, 10)}});
        QCOMPARE(idsOf(groups), list("v13"));
        QCOMPARE(inGroup(session, "v13"), list("v14 v15"));
        QCOMPARE(corners(contourOf(session, "v15")).front(), (Vec2{20, 10}));
        const auto single = run("transform.array", {{str("objects"), str("v5")},
                                                    {str("kind"), str("grid")}});
        QVERIFY(single);
        QVERIFY(idsOf(single).isEmpty());
    }

    void circularArray() {
        Session session(registry(), sample());
        const Run run{session};
        const auto turned = run("transform.array", {{str("objects"), str("v7")},
                                                    {str("kind"), str("circle")},
                                                    {str("count"), 4},
                                                    {str("centre"), xy(0, 0)}});
        QVERIFY(turned);
        QCOMPARE(idsOf(turned), list("v8 v9 v10"));
        // Quarter turns, exact.
        QCOMPARE(corners(contourOf(session, "v8")),
                 (std::vector<Vec2>{{0, 0}, {0, 1}, {-1, 1}, {-1, 0}}));
        QCOMPARE(corners(contourOf(session, "v10")),
                 (std::vector<Vec2>{{0, 0}, {0, -1}, {1, -1}, {1, 0}}));

        // Upright: moved where the turn takes the centre (0.5, 0.5).
        const auto upright = run("transform.array", {{str("objects"), str("v7")},
                                                     {str("kind"), str("circle")},
                                                     {str("count"), 3},
                                                     {str("step"), 90},
                                                     {str("turn"), false},
                                                     {str("centre"), xy(10, 0)}});
        QCOMPARE(idsOf(upright), list("v11 v12"));
        QCOMPARE(corners(contourOf(session, "v11")),
                 (std::vector<Vec2>{{9, -10}, {10, -10}, {10, -9}, {9, -9}}));
        QCOMPARE(corners(contourOf(session, "v12")),
                 (std::vector<Vec2>{{19, -1}, {20, -1}, {20, 0}, {19, 0}}));
        QCOMPARE(onLayer(session, "l3"), list("v7 v11 v12 v8 v9 v10"));

        // An angle that is not a quarter turn.
        const auto thirty = run("transform.array", {{str("objects"), str("v1")},
                                                    {str("kind"), str("circle")},
                                                    {str("count"), 2},
                                                    {str("step"), 30},
                                                    {str("centre"), xy(0, 0)}});
        const double c = std::cos(std::numbers::pi / 6.0);
        const double s = std::sin(std::numbers::pi / 6.0);
        QVERIFY(near(corners(contourOf(session, "v13"))[1], {c, s}));
    }

    void moveToAnotherLayer() {
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(run("layer.add", {{str("sheet"), str("s1")}}));                              // l4
        QVERIFY(run("arrange.copy", {{str("objects"), str("v1")}, {str("to"), str("l4")}})); // v8
        const Project before = session.project();

        // On top of what is there, in document order, whatever order they are named in. v8 is
        // there already.
        const auto moved =
            run("layer.move-objects", {{str("objects"), str("v5 v8 v1")}, {str("to"), str("l4")}});
        QVERIFY(moved);
        QCOMPARE(moved.value().value, (QJsonObject{{str("moved"), 2}}));
        QCOMPARE(onLayer(session, "l1"), list("v2"));
        QCOMPARE(onLayer(session, "l4"), list("v8 v1 v5"));
        QCOMPARE(findObject(session.project(), str("v5"))->object,
                 findObject(before, str("v5"))->object);
        QVERIFY(moved.value().changes.created.empty() && moved.value().changes.deleted.empty());
        for (const char* id : {"l1", "l4", "v1", "v5"})
            QVERIFY2(std::ranges::count(moved.value().changes.changed, str(id)) == 1, id);
        QVERIFY(!std::ranges::count(moved.value().changes.changed, str("v8")));
        QCOMPARE(findLayer(session.project(), str("l1"))->sheet->activeLayer, str("l1"));

        // A group goes as a whole.
        QVERIFY(run("layer.move-objects", {{str("objects"), str("v2")}, {str("to"), str("l4")}}));
        QCOMPARE(onLayer(session, "l1"), QStringList());
        QCOMPARE(inGroup(session, "v2"), list("v3 v4"));
        QCOMPARE(findObject(session.project(), str("v3"))->layer->id, str("l4"));

        QVERIFY(run("project.undo"));
        QVERIFY(run("project.undo"));
        QVERIFY(sameContent(session.project(), before));

        // From several layers at once, and from a hidden one.
        QVERIFY(run("layer.show", {{str("id"), str("l1")}, {str("visible"), false}}));
        QVERIFY(run("layer.lock", {{str("id"), str("l2")}, {str("locked"), false}}));
        QVERIFY(
            run("layer.move-objects", {{str("objects"), str("v6 v8 v2")}, {str("to"), str("l2")}}));
        QCOMPARE(onLayer(session, "l1"), list("v1 v5"));
        QCOMPARE(onLayer(session, "l2"), list("v6 v2 v8"));
        QCOMPARE(onLayer(session, "l4"), QStringList());
    }

    // Nothing to do makes no step to undo.
    void nothingToMove() {
        Session session(registry(), sample());
        const Run run{session};
        const std::vector<std::pair<const char*, QJsonObject>> idle{
            {"layer.move-objects", {{str("objects"), str("v5 v1")}, {str("to"), str("l1")}}},
            {"layer.move-objects",
             {{str("objects"), str("layer=l3 kind=group")}, {str("to"), str("l2")}}},
            {"arrange.reorder", {{str("objects"), str("v5")}, {str("to"), str("front")}}},
            {"arrange.reorder", {{str("objects"), str("v5 v2")}, {str("to"), str("up")}}},
            {"arrange.reorder", {{str("objects"), str("v1 v7")}, {str("to"), str("back")}}},
            {"arrange.reorder", {{str("objects"), str("v1 v2 v5")}, {str("to"), str("down")}}},
        };
        for (const auto& [name, args] : idle) {
            const auto reply = run(name, args);
            QVERIFY2(reply, name);
            QCOMPARE(reply.value().value, (QJsonObject{{str("moved"), 0}}));
            QCOMPARE(session.revision(), 0);
            QCOMPARE(session.history().versions.size(), std::size_t{1});
        }
    }

    // Every choice among up to six objects, against the rule as the details of the command put it.
    void reorder() {
        for (int count = 1; count <= 6; ++count) {
            QStringList ids;
            std::vector<ObjectPtr> objects;
            for (int i = 1; i <= count; ++i) {
                ids << QStringLiteral("v%1").arg(i);
                objects.push_back(square(ids.back(), i, 0));
            }
            Project p;
            p.name = str("Order");
            p.defaultSize = {600.0, 400.0};
            p.next = {2, 2, count + 1};
            p.sheets = {sheet(str("s1"), str("Front"), {layer(str("l1"), str("Cut"), objects)})};
            for (int bits = 1; bits < 1 << count; ++bits)
                for (const QString& to : list("front up down back")) {
                    QStringList chosen, others;
                    for (int i = 0; i < count; ++i)
                        (bits >> i & 1 ? chosen : others) << ids[i];
                    QStringList expected = ids;
                    if (to == u"front") {
                        expected = others + chosen;
                    } else if (to == u"back") {
                        expected = chosen + others;
                    } else {
                        // One place on for each that has one of the others ahead. The others fill
                        // what is left, in their order.
                        const int step = to == u"up" ? 1 : -1;
                        expected.fill(QString());
                        for (int i = 0; i < count; ++i) {
                            bool passes = false;
                            for (int k = i; k >= 0 && k < count; k += step)
                                passes = passes || !(bits >> k & 1);
                            if (bits >> i & 1)
                                expected[passes ? i + step : i] = ids[i];
                        }
                        for (QString& place : expected)
                            if (place.isEmpty())
                                place = others.takeFirst();
                    }
                    int moved = 0;
                    for (const QString& id : chosen)
                        moved += expected.indexOf(id) != ids.indexOf(id);
                    Session session(registry(), p);
                    const auto reply = Run{session}(
                        "arrange.reorder", {{str("objects"), chosen.join(u' ')}, {str("to"), to}});
                    QVERIFY(reply);
                    const QByteArray what = chosen.join(u' ').toLatin1() + " of " +
                                            QByteArray::number(count) + ' ' + to.toLatin1();
                    QVERIFY2(onLayer(session, "l1") == expected, what);
                    QVERIFY2(reply.value().value == (QJsonObject{{str("moved"), moved}}), what);
                }
        }
    }

    // Each layer on its own, also on several sheets.
    void reorderOnSeveralLayers() {
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(run("arrange.copy", {{str("objects"), str("v7")}})); // v8
        const Project before = session.project();
        const auto moved =
            run("arrange.reorder", {{str("objects"), str("v7 v2 v1")}, {str("to"), str("front")}});
        QVERIFY(moved);
        QCOMPARE(moved.value().value, (QJsonObject{{str("moved"), 3}}));
        QCOMPARE(onLayer(session, "l1"), list("v5 v1 v2"));
        QCOMPARE(onLayer(session, "l3"), list("v8 v7"));
        QCOMPARE(moved.value().changes.changed, (std::vector<Id>{str("l1"), str("l3")}));
        QVERIFY(run("project.undo"));
        QVERIFY(sameContent(session.project(), before));
    }

    // In a batch the layers an earlier step made belong to nobody else.
    void moveAndReorderInABatch() {
        Session session(registry(), sample());
        const auto step = [](const char* name, const QJsonObject& args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        QVERIFY(Run{session}(
            "project.batch",
            {{str("steps"),
              QJsonArray{step("layer.add", {{str("sheet"), str("s1")}}),
                         step("arrange.copy", {{str("objects"), str("v1 v7")}}),
                         step("layer.move-objects",
                              {{str("objects"), str("v1 v2 v8")}, {str("to"), str("$0.id")}}),
                         step("arrange.reorder",
                              {{str("objects"), str("layer=l3 v1 v9")}, {str("to"), str("up")}}),
                         step("arrange.reorder",
                              {{str("objects"), str("v7 v2")}, {str("to"), str("back")}})}}}));
        QCOMPARE(onLayer(session, "l1"), list("v5"));
        QCOMPARE(onLayer(session, "l4"), list("v2 v1 v8"));
        QCOMPARE(onLayer(session, "l3"), list("v7 v9"));
        QCOMPARE(session.history().versions.size(), std::size_t{2});
    }

    void refusedCallsChangeNothing() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        const std::vector<std::pair<const char*, QJsonObject>> refused{
            {"arrange.copy", {{str("objects"), str("v6")}}},
            {"arrange.copy", {{str("objects"), str("v1")}, {str("to"), str("l2")}}},
            {"arrange.copy", {{str("objects"), str("v1")}, {str("to"), str("l9")}}},
            {"arrange.copy", {{str("objects"), str("v1 v2")}, {str("by"), xy(0, -2e9)}}},
            {"arrange.delete", {{str("objects"), str("v1 v6")}}},
            {"arrange.delete", {{str("objects"), str("v3")}}},
            {"arrange.group", {{str("objects"), str("v1 v7")}}},
            {"arrange.group", {{str("objects"), str("v6")}}},
            {"arrange.group", {{str("objects"), str("layer=l3 kind=group")}}},
            {"arrange.ungroup", {{str("objects"), str("v2 v1")}}},
            {"arrange.convert-to-path", {{str("objects"), str("v5 v6")}}},
            {"transform.array",
             {{str("objects"), str("v1")}, {str("kind"), str("grid")}, {str("columns"), 2}}},
            {"transform.array", {{str("objects"), str("v1")}, {str("kind"), str("circle")}}},
            {"transform.array",
             {{str("objects"), str("v1")},
              {str("kind"), str("circle")},
              {str("centre"), xy(2e9, 0)}}},
            {"transform.array",
             {{str("objects"), str("v1")},
              {str("kind"), str("grid")},
              {str("columns"), 10001},
              {str("rows"), 10001},
              {str("spacing"), xy(1, 1)}}},
            {"transform.array",
             {{str("objects"), str("v1 v7")},
              {str("kind"), str("circle")},
              {str("count"), 6000},
              {str("centre"), xy(0, 0)}}},
            {"transform.array",
             {{str("objects"), str("v1")},
              {str("kind"), str("grid")},
              {str("columns"), 2},
              {str("spacing"), xy(1e9, 0)}}},
            {"transform.array", {{str("objects"), str("v6")}, {str("kind"), str("grid")}}},
            {"layer.move-objects", {{str("objects"), str("v1")}, {str("to"), str("l2")}}},
            {"layer.move-objects", {{str("objects"), str("v6")}, {str("to"), str("l1")}}},
            {"layer.move-objects", {{str("objects"), str("v1")}, {str("to"), str("l3")}}},
            {"layer.move-objects", {{str("objects"), str("v3")}, {str("to"), str("l1")}}},
            {"layer.move-objects", {{str("objects"), str("v1")}, {str("to"), str("s1")}}},
            {"layer.move-objects", {{str("objects"), str("v1")}}},
            {"arrange.reorder", {{str("objects"), str("v1 v6")}, {str("to"), str("front")}}},
            {"arrange.reorder", {{str("objects"), str("v3")}, {str("to"), str("front")}}},
            {"arrange.reorder", {{str("objects"), str("v1")}, {str("to"), str("top")}}},
            {"arrange.reorder", {{str("objects"), str("v1")}}},
        };
        const QStringList codes =
            list("locked@objects locked@to not_found@to out_of_range@by locked@objects "
                 "not_top_level@objects other_layer@objects locked@objects not_found@objects "
                 "not_a_group@objects locked@objects missing_argument@spacing "
                 "missing_argument@centre out_of_range@centre out_of_range@columns "
                 "out_of_range@objects out_of_range@objects locked@objects "
                 "locked@to locked@objects other_sheet@objects not_top_level@objects "
                 "not_found@to missing_argument@to locked@objects not_top_level@objects "
                 "invalid_choice@to missing_argument@to");
        QStringList got;
        for (const auto& [name, args] : refused) {
            const auto reply = run(name, args);
            got << (reply ? code(reply) : code(reply) + u'@' + reply.error().argument);
            QVERIFY2(sameContent(session.project(), before), name);
            QCOMPARE(session.history().versions.size(), std::size_t{1});
        }
        QCOMPARE(got, codes);
        // A refusal does not use up an id.
        QCOMPARE(idsOf(run("arrange.copy", {{str("objects"), str("v1")}})), list("v8"));
    }

    void deepGroupsAreRefused() {
        Session session(registry(), sample());
        const Run run{session};
        // Each call wraps the last group in a new one.
        QString top = str("v1");
        for (int depth = 1; depth <= 32; ++depth) {
            const auto reply = run("arrange.group", {{str("objects"), top}});
            QVERIFY(reply);
            top = reply.value().value.value(QStringLiteral("id")).toString();
        }
        const Project deep = session.project();
        for (const QString& chosen : {top, top + str(" v5")}) {
            const auto refused = run("arrange.group", {{str("objects"), chosen}});
            QCOMPARE(code(refused), str("out_of_range"));
            QCOMPARE(refused.error().argument, str("objects"));
            QVERIFY(sameContent(session.project(), deep));
        }
        // A copy is as deep as its original, and shallower groups are still fine.
        QVERIFY(run("arrange.copy", {{str("objects"), top}}));
        QVERIFY(run("arrange.group", {{str("objects"), str("v2 v5")}}));
    }

    void projectTotalsAreKept() {
        // Group v1 of 99 squares and square v101 beside it, 101 objects. A 100 by 100
        // grid of the group makes 9999 copies of 100 objects each.
        Project p = hobel::test::emptyProject();
        std::vector<ObjectPtr> squares;
        for (int i = 0; i < 99; ++i)
            squares.push_back(square(QStringLiteral("v%1").arg(i + 2), i, 0));
        p.sheets.front() =
            sheet(str("s1"), str("Front"),
                  {layer(str("l1"), str("Cut"),
                         {group(str("v1"), std::move(squares)), square(str("v101"), 0, 5)})});
        p.next.object = 102;
        {
            Session session(registry(), p);
            const Run run{session};
            const auto refused = run("transform.array", {{str("objects"), str("v1")},
                                                         {str("kind"), str("grid")},
                                                         {str("columns"), 100},
                                                         {str("rows"), 100},
                                                         {str("spacing"), xy(200, 10)}});
            QCOMPARE(code(refused), str("out_of_range"));
            QCOMPARE(refused.error().argument, str("objects"));
            QVERIFY2(refused.error().message.contains(str("1000001 objects")),
                     qPrintable(refused.error().message));
            QCOMPARE(session.history().versions.size(), std::size_t{1});
        }

        // One path of 400,001 segments: ten of it are 4,000,010.
        geom::ContourBuilder zigzag({0, 0});
        for (int i = 1; i <= 400000; ++i)
            zigzag.lineTo({0.01 * i, double(i % 2)});
        Path long_;
        long_.contours.push_back(*zigzag.close());
        p.sheets.front() = sheet(
            str("s1"), str("Front"),
            {layer(str("l1"), str("Cut"),
                   {std::make_shared<const Object>(Object{str("v1"), std::move(long_), {}})})});
        p.next.object = 2;
        Session session(registry(), p);
        const Run run{session};
        const auto refused = run("transform.array", {{str("objects"), str("v1")},
                                                     {str("kind"), str("grid")},
                                                     {str("columns"), 10},
                                                     {str("spacing"), xy(5000, 0)}});
        QCOMPARE(code(refused), str("out_of_range"));
        QVERIFY2(refused.error().message.contains(str("4000010 segments")),
                 qPrintable(refused.error().message));
        QCOMPARE(session.history().versions.size(), std::size_t{1});
        QVERIFY(run("arrange.copy", {{str("objects"), str("v1")}}));
    }

    void dryRunUndoAndBatch() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        QVERIFY(run("arrange.group", {{str("objects"), str("v1 v2")}, {str("dry_run"), true}}));
        QVERIFY(sameContent(session.project(), before));

        const auto batch = run(
            "project.batch",
            {{str("steps"),
              QJsonArray{QJsonObject{{str("name"), str("arrange.group")},
                                     {str("args"), QJsonObject{{str("objects"), str("v1 v2")}}}},
                         QJsonObject{{str("name"), str("transform.array")},
                                     {str("args"), QJsonObject{{str("objects"), str("v8")},
                                                               {str("kind"), str("grid")},
                                                               {str("columns"), 2},
                                                               {str("spacing"), xy(30, 0)}}}},
                         QJsonObject{{str("name"), str("arrange.delete")},
                                     {str("args"), QJsonObject{{str("objects"), str("v5")}}}}}}});
        QVERIFY(batch);
        QCOMPARE(onLayer(session, "l1"), list("v8 v9"));
        QCOMPARE(inGroup(session, "v9"), list("v10 v11"));
        QCOMPARE(session.history().versions.size(), std::size_t{2});
        const Project after = session.project();

        QVERIFY(run("project.undo"));
        Project restored = before;
        restored.next = session.project().next;
        QVERIFY(sameContent(session.project(), restored));
        QVERIFY(run("project.redo"));
        QVERIFY(sameContent(session.project(), after));
    }
};

HOBEL_TEST_MAIN(TestDocArrange)
#include "tst_doc_arrange.moc"
