// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <random>
#include <set>
#include <tuple>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Segment;
using geom::Vec2;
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
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1 with l1 Cut and l2 Mark, s2 with l3. Objects drawn count from v1.
Project blank() {
    Project p;
    p.name = str("Paths");
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 4, 1};
    p.sheets = {sheet(str("s1"), str("Front"),
                      {layer(str("l1"), str("Cut")), layer(str("l2"), str("Mark"))}),
                sheet(str("s2"), str("Back"), {layer(str("l3"), str("Cut"))})};
    return p;
}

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
    // "0,0 10,0 10,5"
    void line(const char* points, bool closed = false, const char* on = "l1") {
        QJsonArray all;
        for (const QString& point : str(points).split(u' '))
            all.append(QJsonArray{point.section(u',', 0, 0).toDouble(),
                                  point.section(u',', 1, 1).toDouble()});
        QCOMPARE(run("draw.polyline",
                     {{str("on"), str(on)}, {str("points"), all}, {str("closed"), closed}}),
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
    bool isLive(const char* id) const {
        return !std::holds_alternative<std::monostate>(path(id).live);
    }
    // "v1 0,10 straight; ..."
    QString skipped() const {
        QStringList all;
        for (const QJsonValue& one : value.value(str("skipped")).toArray()) {
            const QJsonArray at = one[str("at")].toArray();
            QString text = QStringLiteral("%1,%2 %3")
                               .arg(at[0].toDouble())
                               .arg(at[1].toDouble())
                               .arg(one[str("reason")].toString());
            if (one[str("object")].isString())
                text = one[str("object")].toString() + u' ' + text;
            all << text;
        }
        all.sort();
        if (value.value(str("skipped_total")).toInt(-1) != all.size())
            return str("the total is wrong");
        return all.join(str("; "));
    }

    // "0,0 10,0 ~20,0 z | ...": the points of each contour, with ~ before the end of an arc, ^
    // before that of a Bézier curve, and z for the way back to the start.
    QString shape(const char* id) const {
        const auto point = [](Vec2 p) {
            const auto rounded = [](double x) { return std::round(x * 1e6) / 1e6 + 0.0; };
            return QStringLiteral("%1,%2")
                .arg(rounded(p.x), 0, 'g', 10)
                .arg(rounded(p.y), 0, 'g', 10);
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
    // Ids that were given out are not used again after an undo.
    bool isAgain(Project before) const {
        before.next = session.project().next;
        return sameContent(session.project(), before);
    }
    // What a result field with ids holds.
    QString made(const char* field = "ids") const {
        QStringList all;
        for (const QJsonValue& id : value.value(str(field)).toArray())
            all << id.toString();
        return all.join(u' ');
    }
    // Numbers of the result, in the order they are named.
    QString counts(const char* fields) const {
        QStringList all;
        for (const QString& field : str(fields).split(u' '))
            all << QString::number(value.value(field).toInt(-1));
        return all.join(u' ');
    }

    QJsonObject value;
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

} // namespace

namespace {

Contour open(std::vector<Vec2> points) {
    std::vector<Segment> segments;
    for (std::size_t i = 1; i < points.size(); ++i)
        segments.push_back(Segment::line(points[i - 1], points[i]));
    return *Contour::fromSegments(std::move(segments), false);
}

Contour box(double x, double y, double side) {
    return *geom::rectangleOutline({x, y}, side, side, 0.0);
}

// v1 on l1, with these contours.
Project withPath(std::vector<Contour> contours) {
    Project p = blank();
    p.next.object = 2;
    Object object{str("v1"), Path{std::move(contours), {}, {}, {}}, {}};
    p.sheets[0] = sheet(str("s1"), str("Front"),
                        {layer(str("l1"), str("Cut"), {std::make_shared<Object>(object)}),
                         layer(str("l2"), str("Mark"))});
    return p;
}

QJsonObject atPoint(const char* key, const char* name, double x, double y) {
    return {{str(key), str(name)}, {str("at"), QJsonArray{x, y}}};
}

QJsonObject atPoints(const char* id, const std::vector<Vec2>& points) {
    QJsonArray all;
    for (const Vec2 p : points)
        all.append(QJsonArray{p.x, p.y});
    return {{str("object"), str(id)}, {str("at"), all}};
}

QJsonObject with(QJsonObject args, const char* name, const QJsonValue& value) {
    args[str(name)] = value;
    return args;
}

} // namespace

class TestPathCommands : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        QStringList names;
        for (const Command* c : registry().all()) {
            if (!c->name.startsWith(str("path.")))
                continue;
            names << c->name;
            QCOMPARE(declarationProblems(*c), QStringList());
            QVERIFY(canBeStep(*c));
        }
        QCOMPARE(names,
                 str("path.break-apart path.chop-contour path.close path.cut-leftover path.extend "
                     "path.fit-arcs path.join "
                     "path.offset path.remove-doubled path.simplify path.split path.trim")
                     .split(u' '));
    }

    // ---- Joining

    void join() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("50,50 60,50");
        d.line("10,10 10,0");
        d.line("10,10 0,0");
        const Project before = d.session.project();
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.ids(), str("v1 v2"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 z"));
        QCOMPARE(d.made(), str("v1"));
        QCOMPARE(d.counts("joined closed open"), str("3 1 1"));
        QCOMPARE(d.skipped(), QString());
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(d.isAgain(before));

        // Only the objects named.
        ACCEPTED(d.on("path.join", "v3 v4"));
        QCOMPARE(d.ids(), str("v1 v2 v3"));
        QCOMPARE(d.counts("joined closed open"), str("1 0 1"));
    }

    void joinWithinTheGap() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("10.008,0 20,0");
        const auto revision = d.session.revision();
        ACCEPTED(d.on("path.join", "all", {{str("gap"), 0.007}}));
        ACCEPTED(d.on("path.join", "all", {{str("gap"), 0}}));
        QCOMPARE(d.counts("joined closed open"), str("0 0 2"));
        QCOMPARE(d.session.revision(), revision);
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.shape("v1"), str("0,0 10.004,0 20,0"));
        QCOMPARE(d.on("path.join", "all", {{str("gap"), -1}}), str("out_of_range@gap"));
    }

    // Three ends at one point, and a line drawn twice: what an importer must not guess about.
    void joinGuessesNothing() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("10,0 20,0");
        d.line("10,0 10,10");
        d.line("100,0 110,0");
        d.line("100,0 110,0");
        const auto revision = d.session.revision();
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.skipped(), str("10,0 several_ends; 100,0 doubled; 110,0 doubled"));
        QCOMPARE(d.made(), QString());
        QCOMPARE(d.counts("joined closed open"), str("0 0 5"));
        QCOMPARE(d.session.revision(), revision);
        // Without one of the three there is no doubt.
        ACCEPTED(d.on("path.join", "v1 v3"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10"));
    }

    // What closes a gap can be chosen, and what is written nowhere is as it always was.
    void joinWith() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("14,0 14,10");
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.counts("joined"), str("0"));
        const auto revision = d.session.revision();
        const QJsonObject wide{{str("gap"), 5}};
        const auto with = [&](const char* way, QJsonObject args) {
            args[str("with")] = str(way);
            return d.on("path.join", "all", args);
        };
        ACCEPTED(d.on("path.join", "all", wide));
        QCOMPARE(d.shape("v1"), str("0,0 12,0 14,10"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(with("move", wide));
        QCOMPARE(d.shape("v1"), str("0,0 12,0 14,10"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(with("line", wide));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 14,0 14,10"));
        QCOMPARE(d.ids(), str("v1"));
        QCOMPARE(d.counts("joined closed open"), str("1 0 1"));
        ACCEPTED(d.run("project.undo", {}));
        QCOMPARE(d.ids(), str("v1 v2"));
        ACCEPTED(with("curve", wide));
        QCOMPARE(d.path("v1").contours.at(0).segments().at(1).kind(),
                 hobel::geom::Segment::Kind::Cubic);
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(d.session.revision() > revision);
        QCOMPARE(with("glue", wide), str("invalid_choice@with"));
    }

    void joinTheNearest() {
        Drawing d;
        const QJsonObject line{{str("nearest"), true}, {str("with"), str("line")}};
        d.line("0,0 10,0");
        QCOMPARE(d.on("path.join", "all", line), str("not_two@objects"));
        d.line("90,50 90,30");
        d.rectangle(200, 0, 5, 5);
        ACCEPTED(d.on("path.join", "all", line));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 90,30 90,50"));
        QVERIFY(d.isLive("v3"));
        ACCEPTED(d.run("project.undo", {}));
        d.line("0,90 10,90");
        QCOMPARE(d.on("path.join", "all", line), str("not_two@objects"));
        ACCEPTED(d.on("path.join", "v1 v4", line));
        QCOMPARE(d.shape("v1"), str("10,90 0,90 0,0 10,0"));
        ACCEPTED(d.on("path.close", "v1"));
        QCOMPARE(d.shape("v1"), str("10,90 0,90 0,0 10,0 z"));
    }

    void joinTheNearestOnlyTogether() {
        Drawing d;
        const QJsonObject nearest{{str("nearest"), true}};
        d.line("0,0 10,0");
        d.line("20,0 30,0", false, "l2");
        QCOMPARE(d.on("path.join", "all", nearest), str("not_together@objects"));
        d.line("0,50 10,50");
        d.line("20,50 30,50");
        ACCEPTED(d.on("arrange.group", "v3 v4"));
        QCOMPARE(d.on("path.join", "v1 v5", nearest), str("not_two@objects"));
        ACCEPTED(d.on("path.join", "v5", nearest));
        QCOMPARE(d.ids(), str("v1 v5(v3)"));
        QCOMPARE(d.shape("v3"), str("0,50 15,50 30,50"));
    }

    void joinTheNearestEquallyNear() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("15,5 40,0 15,-5");
        ACCEPTED(d.on("path.join", "all", {{str("nearest"), true}, {str("with"), str("line")}}));
        QCOMPARE(d.counts("joined skipped_total"), str("0 1"));
        QCOMPARE(d.value[str("skipped")][0][str("reason")].toString(), str("equally_near"));
    }

    void joinWithNoCurve() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("7,0 30,0");
        ACCEPTED(d.on("path.join", "all", {{str("nearest"), true}, {str("with"), str("curve")}}));
        QCOMPARE(d.skipped(), str("8.5,0 no_curve"));
        QCOMPARE(d.counts("joined closed open skipped_total"), str("0 0 2 1"));
    }

    // The first gap is closed by moving, and that puts the second line onto the third.
    void joinWithACurveThatIsGone() {
        Drawing d;
        d.line("0,-10 0,-0.005");
        d.line("0,0.005 10,0");
        d.line("7,0 30,0");
        ACCEPTED(d.on("path.join", "all", {{str("gap"), 3.5}, {str("with"), str("curve")}}));
        QCOMPARE(d.counts("joined closed open"), str("1 0 2"));
        QCOMPARE(d.skipped(), str("8.5,0 no_curve"));
        QCOMPARE(d.shape("v1"), str("0,-10 0,0 10,0"));
    }

    void joinStaysInItsGroup() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("10,0 10,10");
        d.line("10,10 0,0");
        ACCEPTED(d.on("arrange.group", "v1 v2"));
        d.line("0,0 0,-5");
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.ids(), str("v4(v1) v3"));
        QCOMPARE(d.made(), str("v4 v3"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10"));
        QCOMPARE(d.shape("v3"), str("10,10 0,0 0,-5"));
        QCOMPARE(d.counts("joined closed open"), str("2 0 2"));
    }

    void joinLeavesOtherGroupsAlone() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("50,0 60,0");
        ACCEPTED(d.on("arrange.group", "v1 v2")); // v3
        d.line("0,20 10,20");
        d.line("10,20 20,20");
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.ids(), str("v3(v1 v2) v4"));
        QCOMPARE(d.made(), str("v4"));
    }

    // Its two ends are an unambiguous pair, too.
    void joinClosesOneAlone() {
        Drawing d;
        d.line("0,0 10,0 10,10 0,0.008");
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.shape("v1"), str("0,0.004 10,0 10,10 z"));
        QCOMPARE(d.made(), str("v1"));
        QCOMPARE(d.counts("joined closed open"), str("1 1 0"));
    }

    void joinStaysOnItsLayer() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("10,0 20,0", false, "l2");
        d.line("20,0 30,0", false, "l2");
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.ids(), str("v1"));
        QCOMPARE(d.ids("l2"), str("v2"));
        QCOMPARE(d.counts("joined closed open"), str("1 0 2"));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l2")}}));
        QCOMPARE(d.on("path.join", "all"), str("locked@objects"));
    }

    void joinContoursOfOneObject() {
        Drawing d{Session{registry(), withPath({box(50, 0, 5), open({{0, 0}, {10, 0}}),
                                                box(60, 0, 5), open({{20, 0}, {10, 0}})})},
                  {}};
        d.circle(0, 0, 5);
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.shape("v1"),
                 str("50,0 55,0 55,5 50,5 z | 0,0 10,0 20,0 | 60,0 65,0 65,5 60,5 z"));
        QCOMPARE(d.made(), str("v1"));
        QVERIFY(d.isLive("v2"));
    }

    // ---- Closing

    void close() {
        Drawing d;
        d.line("0,0 10,0 10,10");
        d.line("20,0 30,0 30,10 20,0.008");
        d.rectangle(50, 0, 5, 5);
        ACCEPTED(d.on("path.close", "all"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 z"));
        QCOMPARE(d.shape("v2"), str("20,0.004 30,0 30,10 z"));
        QVERIFY(d.isLive("v3"));
        QCOMPARE(d.made(), str("v1 v2"));
        QCOMPARE(d.counts("closed"), str("2"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(d.on("path.close", "v2", {{str("gap"), 0.001}}));
        QCOMPARE(d.shape("v2"), str("20,0 30,0 30,10 20,0.008 z"));
    }

    // Only what nearly meets, and the others are named.
    void closeOnlyWhatMeets() {
        Drawing d;
        d.line("0,0 10,0 10,10 0,0.5");
        d.line("20,0 30,0 30,10 20,3");
        const auto within = [&](double gap) {
            return d.on("path.close", "all", {{str("with"), str("none")}, {str("gap"), gap}});
        };
        ACCEPTED(within(0.5));
        QCOMPARE(d.shape("v1"), str("0,0.25 10,0 10,10 z"));
        QCOMPARE(d.shape("v2"), str("20,0 30,0 30,10 20,3"));
        QCOMPARE(d.counts("closed"), str("1"));
        QCOMPARE(d.counts("skipped_total"), str("1"));
        QCOMPARE(d.value[str("skipped")][0][str("reason")].toString(), str("too_far"));
        QCOMPARE(d.value[str("skipped")][0][str("object")].toString(), str("v2"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(within(0.4));
        QCOMPARE(d.counts("closed"), str("0"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 0,0.5"));

        // Ends on one point meet, also when no gap is allowed.
        d.line("40,0 50,0 50,10 40,0.0000005");
        ACCEPTED(within(0));
        QCOMPARE(d.made(), str("v3"));
    }

    void closeWith() {
        Drawing d;
        d.line("0,0 10,0 10,10 0,10");
        const auto with = [&](const char* way) {
            return d.on("path.close", "all", {{str("with"), str(way)}});
        };
        ACCEPTED(with("move"));
        QCOMPARE(d.shape("v1"), str("0,5 10,0 10,10 z"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(with("line"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 0,10 z"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(with("curve"));
        QCOMPARE(d.path("v1").contours.at(0).segments().at(3).kind(),
                 hobel::geom::Segment::Kind::Cubic);
        QCOMPARE(d.counts("closed skipped_total"), str("1 0"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(!d.path("v1").contours.at(0).closed());
    }

    // Two edges whose far ends are moved together fall on each other, and between ends that point
    // away from each other on one line no curve encloses anything.
    void closeWithNothingToEnclose() {
        Drawing d;
        d.line("0,0 5,10 10,0");
        ACCEPTED(d.on("path.close", "v1", {{str("with"), str("move")}}));
        QCOMPARE(d.skipped(), str("v1 0,0 straight"));
        QCOMPARE(d.shape("v1"), str("0,0 5,10 10,0"));
        d.line("0,0 -5,0 -5,10 15,10 15,0 10,0");
        ACCEPTED(d.on("path.close", "v2", {{str("with"), str("curve")}}));
        QCOMPARE(d.counts("closed"), str("1"));
        d.line("10,0 15,0 15,10 -5,10 -5,0 0,0");
        d.line("0,0 5,0 5,10 -5,10 -5,0 -2,0 3,0");
        ACCEPTED(d.on("path.close", "v4", {{str("with"), str("curve")}}));
        QCOMPARE(d.skipped(), str("v4 0,0 no_curve"));
    }

    // There and back over the same way, which no straight line shows.
    void closeNothingFolded() {
        const auto closedByMoving = [](Contour contour) {
            Drawing d{Session{registry(), withPath({std::move(contour)})}, {}};
            const QString reply = d.on("path.close", "all", {{str("with"), str("move")}});
            return reply == str("accepted") ? d.counts("closed skipped_total") : reply;
        };
        using Build = geom::ContourBuilder;
        QCOMPARE(closedByMoving(*Build({0, 0}).arcTo({5, 5}, 0.4).arcTo({10, 0}, -0.4).open()),
                 str("0 1"));
        QCOMPARE(closedByMoving(*Build({0, 0})
                                     .arcTo({5, 5}, 0.4)
                                     .lineTo({5, 9})
                                     .lineTo({5, 5})
                                     .arcTo({10, 0}, -0.4)
                                     .open()),
                 str("0 1"));
        // The way back is cut elsewhere.
        QCOMPARE(closedByMoving(*Build({0, 0})
                                     .lineTo({10, 0})
                                     .lineTo({10, 10})
                                     .lineTo({10, 0})
                                     .lineTo({5, 0})
                                     .lineTo({0, 0})
                                     .open()),
                 str("0 1"));
        // Straight only once its ends are moved, and it does not go back over whole segments.
        QCOMPARE(
            closedByMoving(*Build({0, 1}).lineTo({10, 0}).lineTo({3, 0}).lineTo({0, -1}).open()),
            str("0 1"));
        // One that only has such a part does enclose something.
        QCOMPARE(closedByMoving(*Build({0, 0})
                                     .lineTo({5, 0})
                                     .lineTo({5, 9})
                                     .lineTo({5, 0})
                                     .lineTo({10, 0})
                                     .lineTo({10, 9})
                                     .lineTo({0, 9})
                                     .open()),
                 str("1 0"));
        // So does the other way round of the two arcs.
        QCOMPARE(closedByMoving(*Build({0, 0}).arcTo({5, 5}, 0.4).arcTo({10, 0}, 0.4).open()),
                 str("1 0"));
        // And one of very many short lines, each of which is near to the next. Their number is
        // even, so that they would cancel each other out in pairs.
        Build ring({0.02, 0});
        for (int i = 1; i <= 400; ++i)
            ring.lineTo({0.02 * std::cos(i * 0.0157), 0.02 * std::sin(i * 0.0157)});
        QCOMPARE(closedByMoving(*ring.open()), str("1 0"));
    }

    // The same curve twice, one a hair beside the other as a file with few decimals has it.
    void joinLeavesDoubledCurves() {
        for (const double off : {0.0, 0.001, 0.005}) {
            std::vector<Contour> two;
            for (const double y : {0.0, off})
                two.push_back(*geom::ContourBuilder({0, y})
                                   .cubicTo({40, y}, {40, 10 + y}, {0, 10 + y})
                                   .open());
            Drawing d{Session{registry(), withPath(std::move(two))}, {}};
            QCOMPARE(d.on("path.join", "all", {}), str("accepted"));
            QCOMPARE(d.counts("closed skipped_total"), str("0 2"));
        }
    }

    void closeNothingStraight() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("0,5 10,5 0,5");
        d.line("0,9 -5,9 20,9.0005 10,9");
        d.line("0,20 10,20 5,20.01");
        ACCEPTED(d.on("path.close", "v1 v2 v3"));
        QCOMPARE(d.skipped(), str("v1 0,0 straight; v2 0,5 straight; v3 0,9 straight"));
        QCOMPARE(d.counts("closed"), str("0"));
        QCOMPARE(d.made(), QString());
        ACCEPTED(d.on("path.close", "v4"));
        QCOMPARE(d.counts("closed skipped_total"), str("1 0"));
        // An arc encloses something with the line back.
        ACCEPTED(d.run("draw.arc", {{str("on"), str("l1")},
                                    {str("centre"), QJsonArray{5, 0}},
                                    {str("radius"), 5},
                                    {str("start"), 180},
                                    {str("sweep"), -180}}));
        ACCEPTED(d.on("path.close", "v5"));
        QCOMPARE(d.shape("v5"), str("0,0 ~10,0 z"));
    }

    // The list has an end, the count has not.
    void manySkipped() {
        std::vector<Contour> lines;
        for (int i = 0; i < 1030; ++i)
            lines.push_back(open({{0, double(i)}, {10, double(i)}}));
        Drawing d{Session{registry(), withPath(std::move(lines))}, {}};
        ACCEPTED(d.on("path.close", "all"));
        QCOMPARE(d.value.value(str("skipped")).toArray().size(), 1024);
        QCOMPARE(d.counts("skipped_total"), str("1030"));
    }

    // The farthest place tells the direction, and not the end.
    void closeNothingThatRunsBack() {
        Drawing d;
        d.line("0,0 10,0 0.0005,0.0005");
        ACCEPTED(d.on("path.close", "v1"));
        QCOMPARE(d.skipped(), str("v1 0,0 straight"));
    }

    // ---- Taking apart

    void breakApart() {
        Drawing d{Session{registry(), withPath({box(0, 0, 10), box(2, 2, 3)})}, {}};
        d.rectangle(50, 0, 5, 5);
        const Project before = d.session.project();
        ACCEPTED(d.on("path.break-apart", "all"));
        QCOMPARE(d.ids(), str("v1 v3 v2"));
        QCOMPARE(d.made(), str("v1 v3"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 0,10 z"));
        QCOMPARE(d.shape("v3"), str("2,2 5,2 5,5 2,5 z"));
        QVERIFY(d.isLive("v2"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(d.isAgain(before));

        ACCEPTED(d.on("arrange.group", "v1 v2"));
        ACCEPTED(d.on("path.break-apart", "all"));
        QCOMPARE(d.ids().count(u' '), 2);
        QCOMPARE(d.ids().section(u'(', 0, 0), d.made());
    }

    void breakApartWhatIsWhole() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("20,0 30,0");
        ACCEPTED(d.on("arrange.group", "v1 v2")); // v3
        const auto revision = d.session.revision();
        ACCEPTED(d.on("path.break-apart", "all"));
        QCOMPARE(d.made(), QString());
        QCOMPARE(d.session.revision(), revision);
    }

    void breakIntoSegments() {
        Drawing d;
        d.rectangle(0, 0, 10, 5);
        d.line("20,0 30,0");
        ACCEPTED(d.on("path.break-apart", "all", {{str("into"), str("segments")}}));
        QCOMPARE(d.ids(), str("v1 v3 v4 v5 v2"));
        QCOMPARE(d.made(), str("v1 v3 v4 v5"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0"));
        QCOMPARE(d.shape("v5"), str("0,5 0,0"));
        QCOMPARE(d.on("path.break-apart", "all", {{str("into"), str("points")}}),
                 str("invalid_choice@into"));
        // And back.
        ACCEPTED(d.on("path.join", "all"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,5 0,5 z"));
    }

    void breakIntoTooMany() {
        std::vector<Segment> all;
        Vec2 at{0, 0};
        for (std::int64_t i = 0; i <= kMostObjects; ++i) {
            const Vec2 next{double(i + 1) * 0.001, double(i % 2)};
            all.push_back(Segment::line(at, next));
            at = next;
        }
        Drawing d{Session{registry(), withPath({*Contour::fromSegments(std::move(all), false)})},
                  {}};
        QCOMPARE(d.on("path.break-apart", "all", {{str("into"), str("segments")}}),
                 str("out_of_range@objects"));
        QCOMPARE(d.ids(), str("v1"));
    }

    // ---- Splitting

    void split() {
        Drawing d;
        d.line("0,0 10,0 10,10");
        d.rectangle(50, 0, 10, 10);
        const Project before = d.session.project();
        ACCEPTED(d.run("path.split", atPoints("v1", {{10, 5.5}, {4, 0.5}, {4, -0.5}})));
        QCOMPARE(d.ids(), str("v1 v3 v4 v2"));
        QCOMPARE(d.made(), str("v1 v3 v4"));
        QCOMPARE(d.shape("v1"), str("0,0 4,0"));
        QCOMPARE(d.shape("v3"), str("4,0 10,0 10,5.5"));
        QCOMPARE(d.shape("v4"), str("10,5.5 10,10"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(d.isAgain(before));

        ACCEPTED(d.run("path.split", atPoints("v2", {{55, 0}})));
        QCOMPARE(d.made(), str("v2"));
        QCOMPARE(d.shape("v2"), str("55,0 60,0 60,10 50,10 50,0 55,0"));
        QVERIFY(!d.isLive("v2"));
    }

    void splitOneOfSeveralInAGroup() {
        Drawing d{Session{registry(), withPath({box(0, 0, 10), open({{20, 0}, {30, 0}}),
                                                open({{20, 5}, {30, 5}})})},
                  {}};
        d.line("50,0 60,0");
        ACCEPTED(d.on("arrange.group", "v1 v2")); // v3
        ACCEPTED(d.run("path.split", atPoints("v1", {{25, 1}})));
        QCOMPARE(d.ids(), str("v3(v1 v4 v2)"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 0,10 z | 20,0 25,0 | 20,5 30,5"));
        QCOMPARE(d.shape("v4"), str("25,0 30,0"));
    }

    // The path goes through its fifth node once more, and the box begins and ends at its first.
    void splitAtNodes() {
        Drawing d{Session{registry(),
                          withPath({open({{0, 0}, {10, 0}, {10, 10}, {5, 10}, {5, 0}, {5, -5}}),
                                    box(20, 0, 10)})},
                  {}};
        const Project before = d.session.project();
        const auto cut = [&](const QJsonArray& nodes) {
            return d.run("path.split", {{str("object"), str("v1")}, {str("nodes"), nodes}});
        };
        ACCEPTED(cut({4}));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 5,10 5,0 | 20,0 30,0 30,10 20,10 z"));
        QCOMPARE(d.shape("v2"), str("5,0 5,-5"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(cut({6, 8}));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 5,10 5,0 5,-5 | 20,0 30,0 30,10"));
        QCOMPARE(d.made(), str("v1 v3")); // ids are not used again after an undo
        QCOMPARE(d.shape("v3"), str("30,10 20,10 20,0"));
        ACCEPTED(d.run("project.undo", {}));
        QCOMPARE(cut({0, 5}), str("nothing_to_cut@nodes"));
        QCOMPARE(cut({10}), str("out_of_range@nodes"));
        QCOMPARE(d.run("path.split", {{str("object"), str("v1")}}), str("missing_argument@at"));
        QVERIFY(d.isAgain(before));
        // Both at once: the point is on the first segment.
        ACCEPTED(d.run("path.split", with(atPoints("v1", {{2, 0}}), "nodes", QJsonArray{4})));
        QCOMPARE(d.shape("v1"), str("0,0 2,0 | 20,0 30,0 30,10 20,10 z"));
    }

    void splitCutsTheNearest() {
        Drawing d{Session{registry(), withPath({open({{0, 0}, {10, 0}}), open({{0, 1}, {10, 1}})})},
                  {}};
        ACCEPTED(d.run("path.split", with(atPoints("v1", {{5, 0.2}}), "radius", 5)));
        QCOMPARE(d.shape("v1"), str("0,0 5,0 | 0,1 10,1"));
        QCOMPARE(d.shape("v2"), str("5,0 10,0"));
    }

    void splitRefusals() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("0,5 10,5");
        ACCEPTED(d.on("arrange.group", "v2")); // v3
        const auto revision = d.session.revision();
        QCOMPARE(d.run("path.split", atPoints("v9", {{5, 0}})), str("not_found@object"));
        QCOMPARE(d.run("path.split", atPoints("v3", {{5, 5}})), str("not_a_path@object"));
        QCOMPARE(d.run("path.split", atPoints("v1", {{5, 0}, {5, 1.1}})), str("not_found@at"));
        QCOMPARE(d.run("path.split", with(atPoints("v1", {{5, 0.2}}), "radius", 0.1)),
                 str("not_found@at"));
        QCOMPARE(d.run("path.split", atPoints("v1", {{0, 0}, {10.5, 0}})),
                 str("nothing_to_cut@at"));
        QCOMPARE(d.run("path.split", atPoints("v1", {})), str("out_of_range@at"));
        QCOMPARE(d.session.revision(), revision);
        // An end next to a real cut does not matter.
        ACCEPTED(d.run("path.split", atPoints("v1", {{0, 0}, {5, 0}})));
        QCOMPARE(d.made(), str("v1 v4"));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l1")}}));
        QCOMPARE(d.run("path.split", atPoints("v2", {{5, 5}})), str("locked@object"));
    }

    // ---- Trimming

    void trim() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("10,-5 10,5");
        d.line("20,-5 20,5", false, "l2");
        const Project before = d.session.project();
        ACCEPTED(d.run("path.trim", atPoint("sheet", "s1", 15, 0.4)));
        QCOMPARE(d.ids(), str("v1 v4 v2"));
        QCOMPARE(d.made(), str("v1 v4"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0"));
        QCOMPARE(d.shape("v4"), str("20,0 30,0"));
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(d.isAgain(before));

        // To its end, where nothing is met on that side.
        ACCEPTED(d.run("path.trim", atPoint("object", "v1", 25, 0)));
        QCOMPARE(d.made(), str("v1"));
        QCOMPARE(d.shape("v1"), str("0,0 20,0"));
        ACCEPTED(d.run("project.undo", {}));

        ACCEPTED(d.run("path.trim", with(atPoint("object", "v1", 25, 0), "cutters", str("v2"))));
        QCOMPARE(d.shape("v1"), str("0,0 10,0"));
        ACCEPTED(d.run("project.undo", {}));

        // What is hidden cuts only if it is named, and what is locked cuts.
        ACCEPTED(d.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}));
        ACCEPTED(d.run("path.trim", atPoint("object", "v1", 15, 0)));
        QCOMPARE(d.shape("v1"), str("0,0 10,0"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(d.run("path.trim", with(atPoint("object", "v1", 15, 0), "cutters", str("v2 v3"))));
        QCOMPARE(d.made(), str("v1 v5"));
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(d.run("layer.show", {{str("id"), str("l2")}, {str("visible"), true}}));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l2")}}));
        ACCEPTED(d.run("path.trim", atPoint("object", "v1", 15, 0)));
        QCOMPARE(d.made(), str("v1 v6"));
    }

    // The other contours of the path itself count on a hidden layer too.
    void itselfOnAHiddenLayer() {
        for (const bool visible : {true, false}) {
            Drawing d{
                Session{registry(), withPath({open({{0, 0}, {30, 0}}), open({{10, -5}, {10, 5}}),
                                              open({{40, -5}, {40, 5}})})},
                {}};
            if (!visible)
                ACCEPTED(d.run("layer.show", {{str("id"), str("l1")}, {str("visible"), false}}));
            ACCEPTED(d.run("path.trim", atPoint("object", "v1", 25, 0)));
            QCOMPARE(d.shape("v1"), str("0,0 10,0 | 10,-5 10,5 | 40,-5 40,5"));
            ACCEPTED(d.run("project.undo", {}));
            ACCEPTED(d.run("path.extend", atPoint("object", "v1", 30, 0)));
            QCOMPARE(d.shape("v1"), str("0,0 40,0 | 10,-5 10,5 | 40,-5 40,5"));
        }
    }

    void trimClosedAndItself() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        d.line("5,-5 5,15");
        ACCEPTED(d.run("path.trim", atPoint("sheet", "s1", 10, 5)));
        QCOMPARE(d.made(), str("v1"));
        QCOMPARE(d.shape("v1"), str("5,10 0,10 0,0 5,0"));
        // A line that crosses itself, whose tail goes.
        d.line("100,0 110,0 110,10 105,10 105,-5");
        ACCEPTED(d.run("path.trim", atPoint("sheet", "s1", 105, -3)));
        QCOMPARE(d.shape("v3"), str("100,0 110,0 110,10 105,10 105,0"));
    }

    void trimWithTheRestOfItsObject() {
        Drawing d{Session{registry(), withPath({open({{0, 0}, {30, 0}}), open({{10, -5}, {10, 5}}),
                                                open({{20, -5}, {20, 5}})})},
                  {}};
        ACCEPTED(d.on("arrange.group", "v1")); // v2
        ACCEPTED(d.run("path.trim", atPoint("sheet", "s1", 15, 0)));
        QCOMPARE(d.ids(), str("v2(v1 v3)"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 | 10,-5 10,5 | 20,-5 20,5"));
        QCOMPARE(d.shape("v3"), str("20,0 30,0"));
        // The named cutters are all there is, and a contour never cuts itself off.
        QCOMPARE(d.run("path.trim", with(atPoint("object", "v3", 25, 0), "cutters", str("v2"))),
                 str("nothing_left@at"));
    }

    void trimPicksWhatIsSeen() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("0,0.3 30,0.3");
        d.line("0,0.2 30,0.2", false, "l2");
        d.line("10,-5 10,5");
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l2")}}));
        ACCEPTED(d.run("path.trim", atPoint("sheet", "s1", 20, 0.2)));
        QCOMPARE(d.made(), str("v2"));
        // Equally far: the upper one, of which only this piece is left.
        QCOMPARE(d.run("path.trim", atPoint("sheet", "s1", 5, 0.15)), str("nothing_left@at"));
        QCOMPARE(d.run("path.trim", atPoint("sheet", "s1", 20, 5)), str("not_found@at"));
        ACCEPTED(d.run("path.trim", with(atPoint("sheet", "s1", 20, 5), "radius", 5)));
        QCOMPARE(d.made(), str("v1"));
        QCOMPARE(d.run("path.trim", atPoint("object", "v3", 20, 0.2)), str("locked@object"));
    }

    // Two lines on each other, as many drawings have them. One is in pieces of its own, so that the
    // distances to them differ in the last digit.
    void trimPicksTheUpperOfTwoOnEachOther() {
        int lower = 0;
        for (int i = 0; i < 40; ++i) {
            const double slope = 0.13 + 0.017 * i;
            const auto at = [&](double x) {
                return str("%1,%2").arg(x, 0, 'g', 17).arg(slope * x, 0, 'g', 17);
            };
            Drawing d;
            d.line(qPrintable(at(0) + u' ' + at(30)));
            d.line(qPrintable(at(-3) + u' ' + at(33.7)));
            d.line("10,-50 10,50");
            ACCEPTED(d.run("path.trim", atPoint("sheet", "s1", 20.3, slope * 20.3)));
            lower += d.made().contains(str("v1")) ? 1 : 0;
        }
        QCOMPARE(lower, 0);
    }

    // The point is in the box of the upper line, but nearer to the lower one.
    void trimPicksTheNearest() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("10,-5 10,5");
        d.line("18,-3 25,4"); // crosses the first at 21,0
        ACCEPTED(d.run("path.trim", with(atPoint("sheet", "s1", 20, 0), "radius", 5)));
        QCOMPARE(d.made(), str("v1 v4"));
        QCOMPARE(d.shape("v4"), str("21,0 30,0"));
    }

    void trimPicksNothingHidden() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("0,0.2 30,0.2", false, "l2");
        d.line("10,-5 10,5");
        ACCEPTED(d.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}));
        ACCEPTED(d.run("path.trim", atPoint("sheet", "s1", 20, 0.2)));
        QCOMPARE(d.made(), str("v1"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0"));
    }

    // One that ends on the line, from each side.
    void trimWhereOthersEnd() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("10,0 10,5");
        d.line("20,0 20,-5");
        ACCEPTED(d.run("path.trim", atPoint("object", "v1", 15, 0)));
        QCOMPARE(d.made(), str("v1 v4"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0"));
        QCOMPARE(d.shape("v4"), str("20,0 30,0"));
    }

    void trimRefusals() {
        Drawing d;
        d.rectangle(0, 0, 10, 10);
        const auto revision = d.session.revision();
        QCOMPARE(d.run("path.trim", atPoint("sheet", "s1", 0, 5)), str("no_intersection@at"));
        QCOMPARE(d.run("path.trim", atPoint("sheet", "s2", 0, 5)), str("not_found@at"));
        QCOMPARE(d.run("path.trim", atPoint("sheet", "s9", 0, 5)), str("not_found@sheet"));
        QCOMPARE(d.run("path.trim", {{str("at"), QJsonArray{0, 5}}}),
                 str("missing_argument@object"));
        QCOMPARE(d.run("path.trim", with(atPoint("sheet", "s1", 0, 5), "object", str("v1"))),
                 str("invalid_format@sheet"));
        QCOMPARE(d.session.revision(), revision);
        d.line("10,5 20,5");
        QCOMPARE(d.run("path.trim", atPoint("sheet", "s1", 0, 5)), str("nothing_left@at"));
        QCOMPARE(d.run("path.trim", atPoint("object", "v1", 10, 5)), str("at_intersection@at"));
        d.line("0,0 5,0", false, "l3");
        QCOMPARE(d.run("path.trim", with(atPoint("object", "v1", 0, 5), "cutters", str("v3"))),
                 str("other_sheet@cutters"));
        QCOMPARE(d.run("path.trim", with(atPoint("object", "v1", 0, 5), "cutters", str("v9"))),
                 str("not_found@cutters"));
    }

    // ---- Extending

    void extend() {
        Drawing d;
        d.line("0,0 5,0");
        d.line("10,-5 10,5");
        d.line("-10,-5 -10,5");
        d.line("20,-5 20,5");
        const Project before = d.session.project();
        ACCEPTED(d.run("path.extend", atPoint("sheet", "s1", 5.2, 0.2)));
        QCOMPARE(d.shape("v1"), str("0,0 10,0"));
        QCOMPARE(d.value.value(str("id")), QJsonValue(str("v1")));
        QCOMPARE(d.value.value(str("to"))[0].toDouble(), 10.0);
        QCOMPARE(d.value.value(str("to"))[1].toDouble(), 0.0);
        ACCEPTED(d.run("project.undo", {}));
        QVERIFY(d.isAgain(before));

        ACCEPTED(d.run("path.extend", atPoint("object", "v1", 0.4, 0)));
        QCOMPARE(d.shape("v1"), str("-10,0 5,0"));
        QCOMPARE(d.value.value(str("to"))[0].toDouble(), -10.0);
        QCOMPARE(d.value.value(str("to"))[1].toDouble(), 0.0);
        ACCEPTED(
            d.run("path.extend", with(atPoint("object", "v1", 5, 0), "boundaries", str("v4"))));
        QCOMPARE(d.shape("v1"), str("-10,0 20,0"));
    }

    void extendArcInAGroup() {
        Drawing d;
        ACCEPTED(d.run("draw.arc", {{str("on"), str("l1")},
                                    {str("centre"), QJsonArray{0, 0}},
                                    {str("radius"), 10},
                                    {str("start"), 0},
                                    {str("sweep"), 180}}));
        d.line("0,-20 0,-5");
        ACCEPTED(d.on("arrange.group", "v1"));
        ACCEPTED(d.run("path.extend", atPoint("sheet", "s1", -10, 0)));
        QCOMPARE(d.shape("v1"), str("10,0 ~0,-10"));
        QCOMPARE(d.ids(), str("v3(v1) v2"));
    }

    void extendRefusals() {
        Drawing d;
        d.line("0,0 5,0");
        d.rectangle(-5, 20, 5, 5);
        QCOMPARE(d.run("path.extend", atPoint("sheet", "s1", 5, 0)), str("no_boundary@at"));
        // Along the line, but not near an end; and a closed contour has none.
        QCOMPARE(d.run("path.extend", atPoint("sheet", "s1", 2.5, 0)), str("not_found@at"));
        QCOMPARE(d.run("path.extend", atPoint("object", "v2", 0, 20)), str("not_found@at"));
        ACCEPTED(d.run("draw.curve",
                       {{str("on"), str("l1")},
                        {str("points"), QJsonArray{QJsonArray{0, 50}, QJsonArray{0, 60},
                                                   QJsonArray{10, 60}, QJsonArray{10, 50}}}}));
        QCOMPARE(d.run("path.extend", atPoint("sheet", "s1", 10, 50)), str("cubic_edge@at"));
        QCOMPARE(d.run("path.extend", {{str("at"), QJsonArray{0, 0}}}),
                 str("missing_argument@object"));
    }

    // ---- Fewer segments

    void simplify() {
        Drawing d;
        d.line("0,0 5,0.005 10,0 10,10");
        d.rectangle(50, 0, 5, 5);
        ACCEPTED(d.on("path.simplify", "all"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10"));
        QCOMPARE(d.made(), str("v1"));
        QCOMPARE(d.counts("before after"), str("7 6"));
        QVERIFY(d.isLive("v2"));
        const auto revision = d.session.revision();
        ACCEPTED(d.on("path.simplify", "all"));
        QCOMPARE(d.session.revision(), revision);
        ACCEPTED(d.run("project.undo", {}));
        ACCEPTED(d.on("path.simplify", "all", {{str("tolerance"), 0.004}}));
        QCOMPARE(d.counts("before after"), str("7 7"));
        QCOMPARE(d.on("path.simplify", "all", {{str("tolerance"), 0}}),
                 str("out_of_range@tolerance"));
    }

    void fitArcs() {
        Drawing d;
        // 90 sides on a circle of radius 10 are at most 10 (1 - cos 2 degrees) = 0.0061 inside.
        QStringList points;
        for (int i = 0; i < 90; ++i) {
            const double angle = double(i) * std::acos(-1.0) / 45.0;
            points << QStringLiteral("%1,%2")
                          .arg(10.0 * std::cos(angle), 0, 'g', 15)
                          .arg(10.0 * std::sin(angle), 0, 'g', 15);
        }
        d.line(points.join(u' ').toLatin1().constData(), true);
        ACCEPTED(d.run("draw.ellipse", {{str("on"), str("l1")},
                                        {str("centre"), QJsonArray{50, 0}},
                                        {str("radii"), QJsonArray{10, 5}}}));
        const std::size_t ellipse = d.path("v2").contours[0].segments().size();
        ACCEPTED(d.on("arrange.group", "v2"));
        ACCEPTED(d.on("path.fit-arcs", "all"));
        QCOMPARE(d.made(), str("v1 v3"));
        QVERIFY2(d.path("v1").contours[0].segments().size() <= 4, qPrintable(d.shape("v1")));
        QVERIFY(std::abs(d.path("v1").contours[0].signedArea() - 314.159) < 0.7);
        QVERIFY(!d.isLive("v2"));
        QVERIFY(!d.shape("v2").contains(u'^'));
        QVERIFY(d.path("v2").contours[0].closed());
        const int before = d.value.value(str("before")).toInt();
        const int after = d.value.value(str("after")).toInt();
        QCOMPARE(before, 90 + int(ellipse));
        QCOMPARE(std::size_t(after), d.path("v1").contours[0].segments().size() +
                                         d.path("v2").contours[0].segments().size());
    }

    // ---- Together

    void inABatch() {
        Drawing d;
        d.line("0,0 10,0");
        d.line("10,0 10,10");
        const auto step = [](const char* name, const QJsonObject& args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        ACCEPTED(d.run(
            "project.batch",
            {{str("steps"), QJsonArray{step("path.join", {{str("objects"), str("all")}}),
                                       step("path.close", {{str("objects"), str("$0.ids")}})}}}));
        QCOMPARE(d.ids(), str("v1"));
        QCOMPARE(d.shape("v1"), str("0,0 10,0 10,10 z"));
    }

    // Many separate lines, as from a DXF, must not take time by the square of their number.
    void joinMany() {
        Project p = blank();
        const int count = 40000;
        std::vector<ObjectPtr> lines;
        for (int i = 0; i < count; ++i) {
            const double x = double(i % 200) * 5.0;
            const double y = double(i / 200) * 5.0;
            Object line{QStringLiteral("v%1").arg(i + 1),
                        Path{{open({{x, y}, {x + 5.0, y}})}, {}, {}, {}},
                        {}};
            lines.push_back(std::make_shared<Object>(line));
        }
        p.next.object = count + 1;
        p.sheets[0] = sheet(str("s1"), str("Front"), {layer(str("l1"), str("Cut"), lines)});
        Drawing d{Session{registry(), p}, {}};
#ifdef __SANITIZE_ADDRESS__
        const qint64 most = 30000; // about 7 s there, and half a second otherwise
#else
        const qint64 most = 5000;
#endif
        hobel::test::WorkTimer timer;
        ACCEPTED(d.on("path.join", "all"));
        QVERIFY2(timer.elapsed() < most, QByteArray::number(timer.elapsed()));
        QCOMPARE(d.counts("joined closed open"), str("39800 0 200"));
        QCOMPARE(findLayer(d.session.project(), str("l1"))->layer->objects.size(),
                 std::size_t(200));
    }

    // Every piece begins and ends where it was cut, and nothing is lost or turned round. The
    // second outline lies on the first, so points could not tell them apart.
    void splitAtAnyNodes() {
        std::mt19937 random(20261225);
        const auto pick = [&](std::size_t n) {
            return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
        };
        const Contour way = open({{0, 0}, {10, 0}, {10, 10}, {5, 10}, {5, 0}, {5, -5}, {0, 0}});
        const std::vector<Contour> all{way, box(0, 0, 10), box(0, 0, 10), way};
        const std::vector<std::size_t> firsts{0, 7, 11, 15, 22};
        for (int run = 0; run < 200; ++run) {
            Drawing d{Session{registry(), withPath(all)}, {}};
            QJsonArray nodes;
            std::vector<std::set<std::size_t>> cuts(all.size());
            for (std::size_t i = 0, n = 1 + pick(6); i < n; ++i) {
                const std::size_t node = pick(firsts.back());
                nodes.append(qint64(node)); // some of them twice
                std::size_t c = 0;
                while (node >= firsts[c + 1])
                    ++c;
                const std::size_t index = node - firsts[c];
                if (all[c].closed() || (index > 0 && index < all[c].segments().size()))
                    cuts[c].insert(index);
            }
            const QString said =
                d.run("path.split", {{str("object"), str("v1")}, {str("nodes"), nodes}});
            std::vector<Contour> first;
            std::vector<Contour> rest;
            for (std::size_t c = 0; c < all.size(); ++c) {
                if (cuts[c].empty()) {
                    first.push_back(all[c]);
                    continue;
                }
                const auto& segments = all[c].segments();
                std::vector<std::vector<Segment>> pieces;
                const std::size_t begin = all[c].closed() ? *cuts[c].begin() : 0;
                for (std::size_t i = 0; i < segments.size(); ++i) {
                    const std::size_t at = (begin + i) % segments.size();
                    if (i == 0 || cuts[c].contains(at))
                        pieces.emplace_back();
                    pieces.back().push_back(segments[at]);
                }
                first.push_back(*Contour::fromSegments(pieces.front(), false));
                for (std::size_t i = 1; i < pieces.size(); ++i)
                    rest.push_back(*Contour::fromSegments(pieces[i], false));
            }
            if (std::ranges::all_of(cuts, [](const auto& each) { return each.empty(); })) {
                QCOMPARE(said, str("nothing_to_cut@nodes"));
                continue;
            }
            QCOMPARE(said, str("accepted"));
            QCOMPARE(d.path("v1").contours, first);
            const QStringList made = d.made().split(u' ');
            QCOMPARE(std::size_t(made.size()), rest.size() + 1);
            for (std::size_t i = 0; i < rest.size(); ++i)
                QCOMPARE(d.path(qPrintable(made[qsizetype(i) + 1])).contours,
                         std::vector<Contour>{rest[i]});
        }
    }

    // A node and a point at the same place are one cut, also at the start of a closed outline.
    void splitAtANodeAndItsPoint() {
        for (const auto& [node, x, y] : {std::tuple(0, 0.0, 0.0), std::tuple(2, 10.0, 10.0)})
            for (const double off : {0.0, 1e-10}) {
                Drawing d{Session{registry(), withPath({box(0, 0, 10)})}, {}};
                ACCEPTED(d.run("path.split", with(atPoints("v1", {{x + off, y}}), "nodes",
                                                  QJsonArray{node, node})));
                QCOMPARE(d.made(), str("v1"));
                QCOMPARE(d.path("v1").contours[0].segments().size(), std::size_t(4));
                QVERIFY(!d.path("v1").contours[0].closed());
            }
        for (const QJsonValue& nodes :
             {QJsonValue(QJsonArray{}), QJsonValue(QJsonArray{-1}), QJsonValue(QJsonArray{0.5}),
              QJsonValue(QJsonArray{1e18}), QJsonValue(QJsonArray{str("x")}), QJsonValue(1.5),
              QJsonValue(QJsonArray{1, 4})}) {
            Drawing d{Session{registry(), withPath({box(0, 0, 10)})}, {}};
            const auto revision = d.session.revision();
            QVERIFY(d.run("path.split", {{str("object"), str("v1")}, {str("nodes"), nodes}}) !=
                    str("accepted"));
            QCOMPARE(d.session.revision(), revision);
        }
    }

    // ---- Stopping

    void stopsWithoutATrace_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        QTest::addColumn<int>("least"); // times it asks at the least
        const auto row = [](const char* title, const char* name, const QJsonObject& args,
                            int least) { QTest::newRow(title) << str(name) << args << least; };
        // v1 is one path of curves, v2 one hatch, v3 has many short lines, and v4 has long ones
        // across the hatch.
        row("simplify", "path.simplify", {{str("objects"), str("v2")}}, 5);
        row("fit arcs", "path.fit-arcs", {{str("objects"), str("v1")}}, 5);
        row("fit arcs to lines", "path.fit-arcs", {{str("objects"), str("v2")}}, 2);
        row("join", "path.join", {{str("objects"), str("v3")}}, 3);
        row("close", "path.close", {{str("objects"), str("v3")}}, 3000);
        row("break apart", "path.break-apart", {{str("objects"), str("v3")}}, 3000);
        row("break into segments", "path.break-apart",
            {{str("objects"), str("v2")}, {str("into"), str("segments")}}, 3000);
        QJsonArray points;
        for (int i = 1; i <= 5; ++i)
            points.append(QJsonArray{i * 10.0, 0.0});
        row("split", "path.split", {{str("object"), str("v1")}, {str("at"), points}}, 5);
        row("trim", "path.trim",
            {{str("object"), str("v2")}, {str("at"), QJsonArray{100.054, -28.0}}}, 20);
    }
    void stopsWithoutATrace() {
        QFETCH(QString, name);
        QFETCH(QJsonObject, args);
        QFETCH(int, least);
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
        std::vector<Segment> curves;
        for (int i = 0; i < 600; ++i)
            curves.push_back(Segment::cubic({i * 10.0, 0.0}, {i * 10.0 + 4.0, 9.0},
                                            {i * 10.0 + 6.0, -9.0}, {i * 10.0 + 10.0, 0.0}));
        std::vector<Vec2> hatch;
        for (int i = 0; i < 40000; ++i)
            hatch.push_back({i * 0.1, i % 2 ? -5.0 : -55.0});
        std::vector<Contour> lines;
        for (int i = 0; i < 6000; ++i)
            lines.push_back(open({{i * 1.0, 100.0 + i % 2}, {i + 1.0, 100.0 + (i + 1) % 2}}));
        std::vector<Contour> across;
        for (int i = 0; i < 10; ++i)
            across.push_back(open({{-1.0, -10.0 - i * 4.0}, {4001.0, -10.0 - i * 4.0}}));
        Project drawn = blank();
        drawn.next.object = 5;
        std::vector<ObjectPtr> objects;
        for (auto& contours : {std::vector{*Contour::fromSegments(curves, false)},
                               std::vector{open(hatch)}, lines, across})
            objects.push_back(std::make_shared<Object>(Object{
                QStringLiteral("v%1").arg(objects.size() + 1), Path{contours, {}, {}, {}}, {}}));
        drawn.sheets[0] =
            sheet(str("s1"), str("Front"),
                  {layer(str("l1"), str("Cut"), objects), layer(str("l2"), str("Mark"))});

        Watch whole;
        Session all{registry(), drawn};
        const auto done = all.run(name, args, Author::Mcp, 0, &whole);
        QVERIFY2(done, done ? "" : qPrintable(done.error().message));
        QVERIFY(whole.rises);
        QVERIFY2(whole.asked >= least, QByteArray::number(whole.asked));

        Session session{registry(), drawn};
        const auto revision = session.revision();
        for (const int stop : std::set{1, 2, whole.asked / 2, whole.asked}) {
            Watch watch;
            watch.stop = stop;
            const auto reply = session.run(name, args, Author::Mcp, 0, &watch);
            QVERIFY(!reply);
            QCOMPARE(reply.error().code, str("cancelled"));
            QCOMPARE(watch.asked, stop);
            QCOMPARE(session.revision(), revision);
            QVERIFY(sameContent(session.project(), drawn));
        }
    }
};

HOBEL_TEST_MAIN(TestPathCommands)
#include "tst_path_commands.moc"
