// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <numbers>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::ContourBuilder;
using geom::Segment;
using geom::Vec2;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

const double kQuarter = std::tan(std::numbers::pi / 8.0); // bulge of a quarter circle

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

ObjectPtr path(const char* id, std::vector<Contour> contours, Live live = {}) {
    return std::make_shared<const Object>(
        Object{str(id), Path{std::move(contours), std::move(live), {}, {}}, {}});
}

// Three contours: a square with the nodes and segments 0 to 3, a line and a quarter circle with
// the nodes 4 to 6 and the segments 4 and 5, and a square with the nodes 7 to 10 and the segments
// 6 to 9.
ObjectPtr three(const char* id) {
    return path(id, {*geom::rectangleOutline({0, 0}, 10, 10, 0),
                     *ContourBuilder({20, 0}).lineTo({30, 0}).arcTo({35, 5}, kQuarter).open(),
                     *geom::rectangleOutline({40, 0}, 10, 10, 0)});
}

// On l1: v1, three contours. The group v2 with the group v3 of v4, again three contours, and with
// v5, a live rectangle. On l2: v6, a wave of two curves.
Project sample() {
    Project p;
    p.name = str("Nodes");
    p.defaultSize = {600.0, 400.0};
    p.next = {2, 3, 7};
    p.sheets = {
        sheet(str("s1"), str("Front"),
              {layer(str("l1"), str("Cut"),
                     {three("v1"),
                      group(str("v2"), {group(str("v3"), {three("v4")}),
                                        path("v5", {*geom::rectangleOutline({60, 0}, 10, 10, 0)},
                                             RectangleShape{60, 0, 10, 10, 0})})}),
               layer(str("l2"), str("Mark"),
                     {path("v6", {*ContourBuilder({0, 0})
                                       .cubicTo({0, 4}, {7, 0}, {10, 0})
                                       .cubicTo({16, 0}, {20, 5}, {20, 10})
                                       .open()})})})};
    return p;
}

QJsonArray at(double x, double y) {
    return {x, y};
}

struct Drawing {
    Session session{registry(), sample()};

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const char* object, QJsonObject args = {}) {
        args[str("object")] = str(object);
        return run(name, args);
    }
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            value = {};
            return reply.error().argument.isEmpty()
                       ? reply.error().code
                       : reply.error().code + u'@' + reply.error().argument;
        }
        value = reply.value().merged();
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
    const Path& path(const char* id) const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
    bool isLive(const char* id) const {
        return !std::holds_alternative<std::monostate>(path(id).live);
    }
    // "0,0 10,0 ~20,0 z | ...": the points of each contour, with ~ before the end of an arc, ^
    // before that of a Bézier curve, and z for the way back to the start.
    QString shape(const char* id) const {
        const auto point = [](Vec2 p) {
            const auto rounded = [](double x) { return std::round(x * 1e6) / 1e6 + 0.0; };
            return QStringLiteral("%1,%2").arg(rounded(p.x)).arg(rounded(p.y));
        };
        QStringList all;
        for (const Contour& contour : path(id).contours) {
            QStringList points{point(contour.start())};
            for (const Segment& s : contour.segments())
                points << (s.kind() == Segment::Kind::Line  ? QString()
                           : s.kind() == Segment::Kind::Arc ? str("~")
                                                            : str("^")) +
                              point(s.end());
            if (contour.closed())
                points.back().replace(point(contour.start()), str("z"));
            all << points.join(u' ');
        }
        return all.join(str(" | "));
    }
    QString undo() { return run("project.undo", QJsonObject()); }
    // What query.nodes says about one of them: "5 smooth 30,0 in 27,0 out 33,0 >5", with the
    // segment that starts there last.
    QString node(const char* object, int number) {
        if (const QString said =
                run("query.nodes", object, {{str("offset"), number}, {str("limit"), 1}});
            said != str("accepted"))
            return said;
        const QJsonObject one = value[str("nodes")][0].toObject();
        const auto point = [&](const char* name) {
            const QJsonArray p = one[str(name)].toArray();
            return QStringLiteral("%1,%2").arg(p[0].toDouble()).arg(p[1].toDouble());
        };
        QString text = QStringLiteral("%1 %2 %3")
                           .arg(one[str("node")].toInt(-1))
                           .arg(one[str("type")].toString(), point("at"));
        for (const char* side : {"in", "out"})
            if (one.contains(str(side)))
                text += u' ' + str(side) + u' ' + point(side);
        if (one.contains(str("segment")))
            text += str(" >") + QString::number(one[str("segment")].toInt(-1));
        return text;
    }
    // "4 end; 5 no_handles"
    QString skipped(const char* what) const {
        QStringList all;
        for (const QJsonValue& one : value[str("skipped")].toArray())
            all << QString::number(one[str(what)].toInt(-1)) + u' ' + one[str("reason")].toString();
        if (value[str("skipped_total")].toInt(-1) != all.size())
            return str("the total is wrong");
        return all.join(str("; "));
    }
    int count() const { return value[str("nodes")].toInt(-1); }
    // Ids that were given out are not used again after an undo.
    bool isAgain(Project before) const {
        before.next = session.project().next;
        return sameContent(session.project(), before);
    }

    QJsonObject value;
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

QJsonObject numbers(const char* name, std::initializer_list<int> all, QJsonObject more = {}) {
    QJsonArray list;
    for (const int number : all)
        list.append(number);
    more[str(name)] = list;
    return more;
}

QJsonObject nodes(std::initializer_list<int> all, QJsonObject more = {}) {
    return numbers("nodes", all, std::move(more));
}

const QJsonObject kRight{{str("by"), at(1, 0)}};

const char* const kThree = "0,0 10,0 10,10 0,10 z | 20,0 30,0 ~35,5 | 40,0 50,0 50,10 40,10 z";

} // namespace

class NodeCommandsTest : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        QStringList names;
        for (const Command* c : registry().all()) {
            if (!c->name.startsWith(str("node.")) && c->name != str("query.nodes"))
                continue;
            names << c->name;
            QCOMPARE(declarationProblems(*c), QStringList());
            QVERIFY(canBeStep(*c));
        }
        QCOMPARE(names.join(u' '), str("node.add node.bend node.move node.move-handle node.remove "
                                       "node.remove-segments node.reverse node.set-kind "
                                       "node.set-start node.set-type query.nodes"));
    }

    void lists() {
        Drawing d;
        const auto revision = d.session.revision();
        ACCEPTED(d.run("query.nodes", "v1"));
        QCOMPARE(d.value[str("total")].toInt(), 11);
        const QJsonArray all = d.value[str("nodes")].toArray();
        QCOMPARE(all.size(), 11);
        QStringList text;
        for (const QJsonValue& one : all)
            text << QString::number(one[str("node")].toInt(-1)) + u'/' +
                        QString::number(one[str("contour")].toInt(-1)) +
                        (one[str("closed")].toBool() ? u'z' : u'-') +
                        QString::number(one[str("segment")].toInt(-1));
        QCOMPARE(text.join(u' '),
                 str("0/0z0 1/0z1 2/0z2 3/0z3 4/1-4 5/1-5 6/1--1 7/2z6 8/2z7 9/2z8 10/2z9"));
        // Pages, also across contours.
        ACCEPTED(d.run("query.nodes", "v1", {{str("offset"), 3}, {str("limit"), 5}}));
        QCOMPARE(d.value[str("nodes")].toArray(),
                 QJsonArray({all[3], all[4], all[5], all[6], all[7]}));
        ACCEPTED(d.run("query.nodes", "v1", {{str("offset"), 11}}));
        QCOMPARE(d.value[str("nodes")].toArray(), QJsonArray());
        QCOMPARE(d.run("query.nodes", "v1", {{str("offset"), 12}}), str("out_of_range@offset"));

        QCOMPARE(d.node("v1", 2), str("2 corner 10,10 >2"));
        QCOMPARE(d.node("v1", 4), str("4 end 20,0 >4"));
        QCOMPARE(d.node("v1", 5), str("5 smooth 30,0 >5"));
        QCOMPARE(d.node("v6", 0), str("0 end 0,0 out 0,4 >0"));
        QCOMPARE(d.node("v6", 1), str("1 smooth 10,0 in 7,0 out 16,0 >1"));
        ACCEPTED(d.run("node.set-type", "v6", nodes({1}, {{str("type"), str("symmetric")}})));
        QCOMPARE(d.node("v6", 1), str("1 symmetric 10,0 in 5.5,0 out 14.5,0 >1"));

        QCOMPARE(d.run("query.nodes", "v9"), str("not_found@object"));
        QCOMPARE(d.run("query.nodes", "v2"), str("not_a_path@object"));
        QCOMPARE(d.session.revision(), revision + 1);
    }

    void moves() {
        Drawing d;
        const Project before = d.session.project();
        ACCEPTED(d.run("node.move", "v1", nodes({6, 1, 7, 1}, {{str("by"), at(2, -1)}})));
        QCOMPARE(d.shape("v1"), str("0,0 12,-1 10,10 0,10 z | 20,0 30,0 ~37,4 | "
                                    "42,-1 50,0 50,10 40,10 z"));
        QCOMPARE(d.path("v1").contours[1].segments()[1].bulge(), kQuarter);
        QCOMPARE(d.count(), 11);
        QCOMPARE(d.value[str("id")].toString(), str("v1"));
        QCOMPARE(d.value[str("changed")].toArray(), QJsonArray{str("v1")});
        ACCEPTED(d.run("node.move", "v1", nodes({1, 6, 7}, {{str("by"), at(-2, 1)}})));
        QVERIFY(d.isAgain(before));
        ACCEPTED(d.undo());
        ACCEPTED(d.undo());
        QVERIFY(d.isAgain(before));
    }

    void movesInGroups() {
        Drawing d;
        ACCEPTED(d.run("node.move", "v4", nodes({0}, kRight)));
        QCOMPARE(d.shape("v4"), str(kThree).replace(0, 3, str("1,0")));
        QCOMPARE(d.shape("v1"), str(kThree));
        QVERIFY(d.isLive("v5"));
        QCOMPARE(findObject(d.session.project(), str("v4"))->group->id, str("v3"));
        QCOMPARE(findObject(d.session.project(), str("v3"))->group->id, str("v2"));
        QCOMPARE(findObject(d.session.project(), str("v2"))->position, 1u);
    }

    void liveShapes() {
        Drawing d;
        const auto revision = d.session.revision();
        // As long as nothing changes it stays one.
        ACCEPTED(d.run("node.move", "v5", nodes({0}, {{str("by"), at(0, 0)}})));
        ACCEPTED(d.run("node.set-start", "v5", {{str("node"), 0}}));
        ACCEPTED(d.run("node.set-type", "v5", nodes({0}, {{str("type"), str("corner")}})));
        ACCEPTED(
            d.run("node.set-kind", "v5", numbers("segments", {0}, {{str("kind"), str("line")}})));
        QVERIFY(d.isLive("v5"));
        QCOMPARE(d.session.revision(), revision);
        ACCEPTED(d.run("node.add", "v5", {{str("at"), at(65, 0)}}));
        QVERIFY(!d.isLive("v5"));
        QCOMPARE(d.shape("v5"), str("60,0 65,0 70,0 70,10 60,10 z"));
    }

    // A side that has no length any more, a contour that is gone, and a path that would be.
    void movesTogether() {
        Drawing d;
        ACCEPTED(d.run("node.move", "v1", nodes({1}, {{str("by"), at(-10, 0)}})));
        QCOMPARE(d.shape("v1").section(str(" | "), 0, 0), str("0,0 10,10 0,10 z"));
        QCOMPARE(d.count(), 10);
        // The second one: its line goes first, then its arc, which is all that is left of it.
        ACCEPTED(d.run("node.move", "v1", nodes({3}, {{str("by"), at(10, 0)}})));
        QCOMPARE(d.count(), 9);
        ACCEPTED(d.run("node.move", "v1", nodes({3}, {{str("by"), at(5, 5)}})));
        QCOMPARE(d.shape("v1"), str("0,0 10,10 0,10 z | 40,0 50,0 50,10 40,10 z"));

        ACCEPTED(d.run("draw.line",
                       {{str("on"), str("l2")}, {str("from"), at(0, 0)}, {str("to"), at(5, 0)}}));
        QCOMPARE(d.run("node.move", "v7", nodes({1}, {{str("by"), at(-5, 0)}})),
                 str("degenerate@by"));
        QCOMPARE(d.shape("v7"), str("0,0 5,0"));
    }

    void movesHandles() {
        Drawing d;
        const auto handle = [](int node, const char* side, double x, double y, bool alone = false) {
            QJsonObject args{{str("node"), node}, {str("side"), str(side)}, {str("to"), at(x, y)}};
            if (alone)
                args[str("alone")] = true;
            return args;
        };
        ACCEPTED(d.run("node.move-handle", "v6", handle(1, "in", 10, 5)));
        QCOMPARE(d.node("v6", 1), str("1 smooth 10,0 in 10,5 out 10,-6 >1"));
        ACCEPTED(d.run("node.move-handle", "v6", handle(1, "out", 13, 0, true)));
        QCOMPARE(d.node("v6", 1), str("1 corner 10,0 in 10,5 out 13,0 >1"));
        ACCEPTED(d.run("node.move-handle", "v6", handle(2, "in", 15, 15)));
        QCOMPARE(d.node("v6", 2), str("2 end 20,10 in 15,15"));

        QCOMPARE(d.run("node.move-handle", "v6", handle(0, "in", 1, 1)), str("no_handle@side"));
        QCOMPARE(d.run("node.move-handle", "v1", handle(5, "out", 1, 1)), str("no_handle@side"));
        QCOMPARE(d.run("node.move-handle", "v6", handle(3, "in", 1, 1)), str("out_of_range@node"));
        QCOMPARE(d.run("node.move-handle", "v6", handle(1, "left", 1, 1)),
                 str("invalid_choice@side"));

        // A loop whose handles both go to its only node would be a point.
        ACCEPTED(d.run("draw.curve",
                       {{str("on"), str("l2")},
                        {str("points"), QJsonArray{at(0, 0), at(5, 0), at(0, 5), at(0, 0)}},
                        {str("closed"), true}}));
        ACCEPTED(d.run("node.move-handle", "v7", handle(0, "out", 0, 0)));
        QCOMPARE(d.run("node.move-handle", "v7", handle(0, "in", 0, 0)), str("degenerate@to"));
        QCOMPARE(d.node("v7", 0), str("0 corner 0,0 in 0,5 out 0,0 >0"));
    }

    void bends() {
        Drawing d;
        const auto pull = [](int segment, double x, double y, QJsonObject more = {}) {
            more[str("segment")] = segment;
            more[str("to")] = at(x, y);
            return more;
        };
        ACCEPTED(d.run("node.bend", "v1", pull(6, 45, -5)));
        QCOMPARE(d.shape("v1"),
                 str("0,0 10,0 10,10 0,10 z | 20,0 30,0 ~35,5 | 40,0 ~50,0 50,10 40,10 z"));
        QVERIFY(std::abs(d.path("v1").contours[2].segments()[0].bulge() - 1.0) < 1e-12);
        QCOMPARE(d.count(), 11);
        QCOMPARE(d.value[str("changed")].toArray(), QJsonArray{str("v1")});

        const auto reaches = [&](double t, Vec2 to) {
            return geom::distance(d.path("v6").contours[0].segments()[0].pointAt(t), to) < 1e-9;
        };
        // In the middle, and with the curve beyond the smooth node.
        ACCEPTED(d.run("node.bend", "v6", pull(0, 5, 7)));
        QVERIFY(reaches(0.5, {5, 7}));
        QVERIFY(d.node("v6", 1).startsWith(str("1 smooth ")));
        const auto beyond = d.path("v6").contours[0].segments()[1];
        ACCEPTED(d.run("node.bend", "v6", pull(0, 8, 3, {{str("t"), 0.75}, {str("alone"), true}})));
        QVERIFY(reaches(0.75, {8, 3}));
        QCOMPARE(d.path("v6").contours[0].segments()[1], beyond);

        // Where a side is already it is not changed, and the shape stays a live one.
        const auto revision = d.session.revision();
        ACCEPTED(d.run("node.bend", "v5", pull(0, 65, 0)));
        QVERIFY(d.isLive("v5"));
        QCOMPARE(d.session.revision(), revision);
        ACCEPTED(d.run("node.bend", "v5", pull(0, 65, 1)));
        QVERIFY(!d.isLive("v5"));

        QCOMPARE(d.run("node.bend", "v1", pull(1, 10, 12)), str("degenerate@to"));
        QCOMPARE(d.run("node.bend", "v1", pull(10, 1, 1)), str("out_of_range@segment"));
        QCOMPARE(d.run("node.bend", "v1", pull(1, 1, 1, {{str("t"), 1.5}})), str("out_of_range@t"));
        QCOMPARE(d.run("node.bend", "v2", pull(0, 1, 1)), str("not_a_path@object"));
    }

    void setsTypes() {
        Drawing d;
        const auto to = [](std::initializer_list<int> which, const char* type) {
            return nodes(which, {{str("type"), str(type)}});
        };
        ACCEPTED(d.run("node.set-type", "v1", to({1, 4, 6, 8}, "smooth")));
        QCOMPARE(d.shape("v1"), str("0,0 ^10,0 ^10,10 0,10 z | 20,0 30,0 ~35,5 | "
                                    "40,0 ^50,0 ^50,10 40,10 z"));
        QCOMPARE(d.skipped("node"), str("4 end; 6 end"));
        QCOMPARE(d.count(), 11);
        QVERIFY(d.node("v1", 8).startsWith(str("8 symmetric 50,0 in ")));
        ACCEPTED(d.run("node.set-type", "v1", to({5}, "symmetric")));
        QCOMPARE(d.skipped("node"), str("5 no_handles"));
        ACCEPTED(d.run("node.set-type", "v1", to({0, 1, 2, 7, 8, 9}, "corner")));
        QCOMPARE(d.skipped("node"), QString());
        QCOMPARE(d.run("node.set-type", "v1", to({1}, "end")), str("invalid_choice@type"));
    }

    void adds() {
        Drawing d;
        ACCEPTED(d.run("node.add", "v1", {{str("at"), at(45, 0.5)}}));
        QCOMPARE(d.value[str("node")].toInt(), 8);
        QCOMPARE(d.value[str("at")].toArray(), at(45, 0));
        QCOMPARE(d.count(), 12);
        QCOMPARE(d.node("v1", 8), str("8 smooth 45,0 >7"));
        ACCEPTED(d.run("node.add", "v1", {{str("at"), at(25, 0)}}));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 0,10 z | 20,0 25,0 30,0 ~35,5 | "
                                    "40,0 45,0 50,0 50,10 40,10 z"));
        QCOMPARE(d.run("node.add", "v1", {{str("at"), at(25, 0.2)}}), str("node_there@at"));
        QCOMPARE(d.run("node.add", "v1", {{str("at"), at(5, 1.1)}}), str("not_found@at"));
        ACCEPTED(d.run("node.add", "v1", {{str("at"), at(5, 1.1)}, {str("radius"), 1.2}}));
        QCOMPARE(d.value[str("node")].toInt(), 1);
        QCOMPARE(d.run("node.add", "v2", {{str("at"), at(5, 0)}}), str("not_a_path@object"));
    }

    // A point does not say which of several segments at one place is meant.
    void addsToASegment() {
        Drawing d;
        ACCEPTED(d.run("node.add", "v1", {{str("segment"), 6}}));
        QCOMPARE(d.value[str("node")].toInt(), 8);
        QCOMPARE(d.value[str("at")].toArray(), at(45, 0));
        ACCEPTED(d.run("node.add", "v1", {{str("segment"), 0}, {str("t"), 0.25}}));
        QCOMPARE(d.value[str("node")].toInt(), 1);
        QCOMPARE(d.value[str("at")].toArray(), at(2.5, 0));
        const auto add = [&](const QJsonObject& how) { return d.run("node.add", "v1", how); };
        QCOMPARE(add({{str("segment"), 0}, {str("t"), 0}}), str("node_there@t"));
        QCOMPARE(add({{str("segment"), 0}, {str("t"), 1}}), str("node_there@t"));
        QCOMPARE(add({{str("segment"), 0}, {str("t"), 1.1}}), str("out_of_range@t"));
        QCOMPARE(add({{str("segment"), 100}}), str("out_of_range@segment"));
        QCOMPARE(add({}), str("missing_argument@at"));
        QCOMPARE(add({{str("segment"), 0}, {str("at"), at(5, 0)}}), str("invalid_format@segment"));
        QCOMPARE(add({{str("segment"), 0}, {str("radius"), 2}}), str("invalid_format@radius"));
        QCOMPARE(add({{str("at"), at(5, 0)}, {str("t"), 0.5}}), str("invalid_format@t"));
    }

    void removes() {
        Drawing d;
        const Project before = d.session.project();
        ACCEPTED(d.run("node.remove", "v1", nodes({1, 5, 9})));
        QCOMPARE(d.shape("v1"), str("0,0 10,10 0,10 z | 20,0 ^35,5 | 40,0 50,0 40,10 z"));
        QCOMPARE(d.count(), 8);
        ACCEPTED(d.undo());
        QVERIFY(d.isAgain(before));
        // Whole contours, and then the path.
        ACCEPTED(d.run("node.remove", "v1", nodes({0, 1, 2, 3, 4, 6})));
        QCOMPARE(d.shape("v1"), str("40,0 50,0 50,10 40,10 z"));
        ACCEPTED(d.run("node.remove", "v1", nodes({0, 1, 2})));
        QCOMPARE(d.count(), 0);
        QCOMPARE(d.value[str("id")].toString(), str("v1"));
        QCOMPARE(d.value[str("deleted")].toArray(), QJsonArray{str("v1")});
        QVERIFY(!findObject(d.session.project(), str("v1")));
        // A group that is then empty goes too, the one around it only if it is.
        ACCEPTED(d.run("node.remove", "v4", nodes({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10})));
        QVERIFY(!findObject(d.session.project(), str("v3")));
        QVERIFY(findObject(d.session.project(), str("v2")));
        ACCEPTED(d.run("node.remove", "v5", nodes({0, 1, 2, 3})));
        QVERIFY(d.session.project().sheets[0]->layers[0]->objects.empty());
        for (int i = 0; i < 3; ++i)
            ACCEPTED(d.undo());
        ACCEPTED(d.undo());
        QVERIFY(d.isAgain(before));
    }

    void removesSegments() {
        Drawing d;
        const Project before = d.session.project();
        // The start of a closed one, the end of an open one, and one in another contour.
        ACCEPTED(d.run("node.remove-segments", "v1", numbers("segments", {0, 5, 7, 7})));
        QCOMPARE(d.shape("v1"), str("10,0 10,10 0,10 0,0 | 20,0 30,0 | 50,10 40,10 40,0 50,0"));
        QCOMPARE(d.count(), 10);
        QCOMPARE(d.value[str("id")].toString(), str("v1"));
        QCOMPARE(d.value[str("changed")].toArray(), QJsonArray{str("v1")});
        // One in the middle leaves two contours. The numbers are those of now.
        ACCEPTED(d.run("node.remove-segments", "v1", numbers("segments", {1})));
        QCOMPARE(d.shape("v1"), str("10,0 10,10 | 0,10 0,0 | 20,0 30,0 | 50,10 40,10 40,0 50,0"));
        QCOMPARE(d.count(), 10);
        ACCEPTED(d.undo());
        ACCEPTED(d.undo());
        QVERIFY(d.isAgain(before));

        // In a group. With the last one the path goes, and so do the groups that are then empty.
        ACCEPTED(d.run("node.remove-segments", "v4", numbers("segments", {4, 5})));
        QCOMPARE(d.shape("v4"), str("0,0 10,0 10,10 0,10 z | 40,0 50,0 50,10 40,10 z"));
        QCOMPARE(findObject(d.session.project(), str("v4"))->group->id, str("v3"));
        ACCEPTED(
            d.run("node.remove-segments", "v4", numbers("segments", {0, 1, 2, 3, 4, 5, 6, 7})));
        QCOMPARE(d.count(), 0);
        QCOMPARE(d.value[str("id")].toString(), str("v4"));
        QVERIFY(!findObject(d.session.project(), str("v4")));
        QVERIFY(!findObject(d.session.project(), str("v3")));
        ACCEPTED(d.undo());
        ACCEPTED(d.undo());

        // A live one becomes an ordinary path.
        QVERIFY(d.isLive("v5"));
        ACCEPTED(d.run("node.remove-segments", "v5", numbers("segments", {3})));
        QVERIFY(!d.isLive("v5"));
        QCOMPARE(d.shape("v5"), str("60,0 70,0 70,10 60,10"));
        ACCEPTED(d.undo());
        QVERIFY(d.isAgain(before));

        const auto refused = [&](const char* object, std::initializer_list<int> which) {
            return d.run("node.remove-segments", object, numbers("segments", which));
        };
        QCOMPARE(refused("v1", {0, 10}), str("out_of_range@segments"));
        QCOMPARE(refused("v1", {}), str("out_of_range@segments"));
        QCOMPARE(refused("v2", {0}), str("not_a_path@object"));
        QCOMPARE(refused("v9", {0}), str("not_found@object"));
        QVERIFY(d.isAgain(before));
    }

    void setsKinds() {
        Drawing d;
        const auto to = [](std::initializer_list<int> which, const char* kind) {
            return numbers("segments", which, {{str("kind"), str(kind)}});
        };
        ACCEPTED(d.run("node.set-kind", "v1", to({5, 0, 9}, "curve")));
        // One curve is not close enough to this arc.
        QCOMPARE(d.shape("v1"), str("0,0 ^10,0 10,10 0,10 z | 20,0 30,0 ^33.5355,1.46447 ^35,5 | "
                                    "40,0 50,0 50,10 40,10 ^z"));
        QCOMPARE(d.skipped("segment"), QString());
        ACCEPTED(d.run("node.set-kind", "v1", to({5, 6, 7, 10}, "arc")));
        QCOMPARE(d.skipped("segment"), str("7 straight; 10 straight"));
        QVERIFY(d.shape("v1").contains(str("20,0 30,0 ~33.5355,1.46447 ~35,5 |")));
        ACCEPTED(d.run("node.set-kind", "v1", to({0, 5, 6, 10}, "line")));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 0,10 z | 20,0 30,0 33.5355,1.46447 35,5 | "
                                    "40,0 50,0 50,10 40,10 z"));

        // A loop is nothing as a line.
        ACCEPTED(d.run("draw.curve",
                       {{str("on"), str("l2")},
                        {str("points"), QJsonArray{at(0, 0), at(5, 0), at(0, 5), at(0, 0)}},
                        {str("closed"), true}}));
        QCOMPARE(d.run("node.set-kind", "v7", to({0}, "line")), str("degenerate@segments"));
        QCOMPARE(d.run("node.set-kind", "v6", to({2}, "line")), str("out_of_range@segments"));
        QCOMPARE(d.run("node.set-kind", "v6", to({1}, "cubic")), str("invalid_choice@kind"));
    }

    void setsStarts() {
        Drawing d;
        ACCEPTED(d.run("node.set-start", "v1", {{str("node"), 9}}));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 0,10 z | 20,0 30,0 ~35,5 | "
                                    "50,10 40,10 40,0 50,0 z"));
        QCOMPARE(d.value[str("node")].toInt(), 7);
        QCOMPARE(d.count(), 11);
        QCOMPARE(d.run("node.set-start", "v1", {{str("node"), 5}}), str("open_contour@node"));
        QCOMPARE(d.run("node.set-start", "v1", {{str("node"), 11}}), str("out_of_range@node"));
    }

    void reverses() {
        Drawing d;
        const Project before = d.session.project();
        ACCEPTED(d.run("node.reverse", {{str("objects"), str("v1 v2")}}));
        const QString turned =
            str("0,0 0,10 10,10 10,0 z | 35,5 ~30,0 20,0 | 40,0 40,10 50,10 50,0 z");
        QCOMPARE(d.shape("v1"), turned);
        QCOMPARE(d.shape("v4"), turned);
        QCOMPARE(d.shape("v5"), str("60,0 60,10 70,10 70,0 z"));
        QVERIFY(!d.isLive("v5"));
        QCOMPARE(d.path("v1").contours[1].segments()[0].bulge(), -kQuarter);
        QCOMPARE(d.value[str("ids")].toArray(), QJsonArray({str("v1"), str("v2")}));
        ACCEPTED(d.undo());
        QVERIFY(d.isAgain(before));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l2")}, {str("locked"), true}}));
        QCOMPARE(d.run("node.reverse", {{str("objects"), str("all")}}), str("locked@objects"));
    }

    // Each is refused as a whole, and the drawing stays as it was.
    void refuses() {
        Drawing d;
        const Project before = d.session.project();
        struct Call {
            const char* name;
            QJsonObject args;
        };
        const std::vector<Call> calls{
            {"node.move", nodes({0, 11}, kRight)},
            {"node.set-type", nodes({0, 11}, {{str("type"), str("smooth")}})},
            {"node.remove", nodes({0, 11})},
        };
        for (const Call& call : calls) {
            QCOMPARE(d.run(call.name, "v1", call.args), str("out_of_range@nodes"));
            QCOMPARE(d.run(call.name, "v2", call.args), str("not_a_path@object"));
            QCOMPARE(d.run(call.name, "v9", call.args), str("not_found@object"));
            QJsonObject none = call.args;
            none[str("nodes")] = QJsonArray();
            QCOMPARE(d.run(call.name, "v1", none), str("out_of_range@nodes"));
            none[str("nodes")] = QJsonArray{-1};
            QCOMPARE(d.run(call.name, "v1", none), str("out_of_range@nodes"));
        }
        // Too far away to be stored.
        QCOMPARE(d.run("node.move", "v1", nodes({0}, {{str("by"), at(2e9, 0)}})),
                 str("out_of_range@by"));
        // The curve itself would reach to 0.6e9 only, but the handle has to be stored too.
        QCOMPARE(d.run("node.move-handle", "v6",
                       {{str("node"), 0}, {str("side"), str("out")}, {str("to"), at(1.3e9, 0)}}),
                 str("out_of_range@to"));
        QVERIFY(d.isAgain(before));

        ACCEPTED(d.run("layer.lock", {{str("id"), str("l1")}, {str("locked"), true}}));
        for (const Call& call : calls)
            QCOMPARE(d.run(call.name, "v4", nodes({0}, call.args)), str("locked@object"));
        QCOMPARE(d.run("node.add", "v1", {{str("at"), at(5, 0)}}), str("locked@object"));
        QCOMPARE(d.run("node.set-start", "v1", {{str("node"), 1}}), str("locked@object"));
        QCOMPARE(
            d.run("node.set-kind", "v1", numbers("segments", {0}, {{str("kind"), str("curve")}})),
            str("locked@object"));
        QCOMPARE(d.run("node.move-handle", "v1",
                       {{str("node"), 0}, {str("side"), str("out")}, {str("to"), at(9, 0)}}),
                 str("locked@object"));
        // Reading is allowed.
        ACCEPTED(d.run("query.nodes", "v1"));
    }
    // ---- Review of e55ff8d

    void bendsNothingBadly() {
        const auto pull = [](QJsonValue segment, QJsonValue to, QJsonObject more = {}) {
            more[str("segment")] = segment;
            more[str("to")] = to;
            return more;
        };
        const QJsonArray fine{45, -5};
        Drawing d;
        const auto revision = d.session.revision();
        const auto before = d.shape("v1");
        const auto curve = d.shape("v6");
        for (const QJsonValue& to :
             {QJsonValue(str("45,-5,1")), QJsonValue(str("45,5;1")), QJsonValue(str("nan,1")),
              QJsonValue(str("inf,1")), QJsonValue(str("1,-inf")), QJsonValue(str("a,b")),
              QJsonValue(str("")), QJsonValue(5), QJsonValue(QJsonArray{1}),
              QJsonValue(QJsonArray{1, str("2")}), QJsonValue(QJsonArray{1, QJsonValue()}),
              QJsonValue(QJsonArray{1, 2, 3}), QJsonValue(QJsonArray{1e300, 1e300}),
              QJsonValue(QJsonArray{1e200, -1e200}), QJsonValue(QJsonArray{1.7e308, 1.7e308}),
              QJsonValue(QJsonArray{45, 1e10})}) {
            for (const char* id : {"v1", "v6"}) {
                const QString said = d.run("node.bend", id, pull(0, to));
                QVERIFY(said != str("accepted"));
            }
        }
        for (const QJsonValue& t : {QJsonValue(str("nan")), QJsonValue(str("0,5")),
                                    QJsonValue(-0.1), QJsonValue(1.0000001), QJsonValue(1e300)})
            QVERIFY(d.run("node.bend", "v6", pull(0, fine, {{str("t"), t}})) != str("accepted"));
        for (const QJsonValue& segment :
             {QJsonValue(-1), QJsonValue(0.5), QJsonValue(1e18), QJsonValue(str("0,1"))})
            QVERIFY(d.run("node.bend", "v1", pull(segment, fine)) != str("accepted"));
        QCOMPARE(d.session.revision(), revision);
        QCOMPARE(d.shape("v1"), before);
        QCOMPARE(d.shape("v6"), curve);
        // On the ends, and in line with them beyond.
        QCOMPARE(d.run("node.bend", "v1", pull(0, QJsonArray{0, 0})), str("degenerate@to"));
        QCOMPARE(d.run("node.bend", "v1", pull(0, QJsonArray{10, 0})), str("degenerate@to"));
        QCOMPARE(d.run("node.bend", "v1", pull(0, QJsonArray{-3, 0})), str("degenerate@to"));
        for (const double off : {1e-3, 1e-6, 1e-9, 1e-12, 1e-15})
            for (const double x : {-3.0, 12.0, 1e6, 0.0, 1e-9}) {
                Drawing one;
                const QString said = one.run("node.bend", "v1", pull(0, QJsonArray{x, off}));
                QVERIFY(said == str("accepted") || said.startsWith(str("degenerate")) ||
                        said.startsWith(str("out_of_range")));
            }
        // One undo step.
        ACCEPTED(d.run("node.bend", "v6", pull(0, QJsonArray{5, 7})));
        QCOMPARE(d.session.revision(), revision + 1);
        ACCEPTED(d.undo());
        QCOMPARE(d.shape("v6"), curve);
    }
};

HOBEL_TEST_MAIN(NodeCommandsTest)
#include "tst_node_commands.moc"
