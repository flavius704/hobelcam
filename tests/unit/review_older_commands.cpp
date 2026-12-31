// SPDX-License-Identifier: EUPL-1.2
// What the first commands on shapes and paths promise together: nothing moves farther than the
// tolerance, nothing is lost, one call is one step, and what is locked is left alone.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/intersect.h"
#include "geom/shapes.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <random>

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
    QJsonObject value;

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            value = {};
            return reply.error().code + u'@' + reply.error().argument;
        }
        value = reply.value().value;
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
    std::vector<Contour> contours() const {
        std::vector<Contour> all;
        const auto add = [&](const auto& self, const std::vector<ObjectPtr>& objects) -> void {
            for (const ObjectPtr& o : objects) {
                if (const auto* group = std::get_if<Group>(&o->content))
                    self(self, group->children);
                else if (const auto* path = std::get_if<Path>(&o->content))
                    all.insert(all.end(), path->contours.begin(), path->contours.end());
            }
        };
        for (const auto& s : session.project().sheets)
            for (const auto& l : s->layers)
                add(add, l->objects);
        return all;
    }
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

ObjectPtr object(int id, std::vector<Contour> contours) {
    return std::make_shared<Object>(
        Object{QStringLiteral("v%1").arg(id), Path{std::move(contours), {}, {}, {}}, {}});
}

Drawing drawing(std::vector<ObjectPtr> cut, std::vector<ObjectPtr> mark = {}) {
    Project p = blank();
    p.next.object = int(cut.size() + mark.size()) + 1;
    p.sheets[0] = sheet(str("s1"), str("Front"),
                        {layer(str("l1"), str("Cut"), std::move(cut)),
                         layer(str("l2"), str("Mark"), std::move(mark))});
    return Drawing{Session{registry(), std::move(p)}, {}};
}

// Drawings tried in the slower tests.
#ifdef __SANITIZE_ADDRESS__
const int kRuns = 15;
#else
const int kRuns = 150;
#endif

double distanceTo(const std::vector<Contour>& contours, Vec2 p) {
    double nearest = 1e300;
    for (const Contour& contour : contours)
        for (const Segment& s : contour.segments())
            nearest = std::min(nearest, geom::distance(p, s.pointAt(geom::nearestParameter(s, p))));
    return nearest;
}

// The farthest that a point of one is from the other, looked at `each` times a segment.
double farthest(const std::vector<Contour>& from, const std::vector<Contour>& to, int each) {
    double worst = 0.0;
    for (const Contour& contour : from)
        for (const Segment& s : contour.segments())
            for (int i = 0; i <= each; ++i)
                worst = std::max(worst, distanceTo(to, s.pointAt(double(i) / each)));
    return worst;
}

double lengthOf(const std::vector<Contour>& contours) {
    double sum = 0.0;
    for (const Contour& contour : contours)
        for (const Segment& s : contour.segments())
            sum += s.length();
    return sum;
}

} // namespace

class ReviewOlderCommands : public QObject {
    Q_OBJECT

private slots:
    // Walks of short and long lines, some closed, some far from the origin.
    void simplifyStaysNear() {
        std::mt19937 random(4061);
        std::uniform_real_distribution<double> u(-1.0, 1.0);
        for (int run = 0; run < kRuns; ++run) {
            const double tolerance = std::pow(10.0, -1.5 + 1.5 * u(random));
            const double step = std::pow(10.0, u(random));
            const Vec2 origin = run % 3 ? Vec2{} : Vec2{90000.0 * u(random), 90000.0 * u(random)};
            std::vector<Vec2> points{origin};
            Vec2 way{step, 0.0};
            for (int i = 0; i < 60; ++i) {
                if (i % 7 == 0)
                    way = Vec2{u(random), u(random)} * step;
                points.push_back(points.back() + way +
                                 Vec2{u(random), u(random)} * (1.5 * tolerance));
            }
            std::vector<Segment> segments;
            for (std::size_t i = 1; i < points.size(); ++i)
                segments.push_back(Segment::line(points[i - 1], points[i]));
            const bool closed = run % 2 == 1;
            if (closed)
                segments.push_back(Segment::line(points.back(), points.front()));
            const Contour old = *Contour::fromSegments(segments, closed);
            Drawing d = drawing({object(1, {old})});
            ACCEPTED(d.run("path.simplify",
                           {{str("objects"), str("all")}, {str("tolerance"), tolerance}}));
            const std::vector<Contour> now = d.contours();
            QCOMPARE(now.size(), std::size_t(1));
            QCOMPARE(now[0].closed(), closed);
            QCOMPARE(now[0].start(), old.start());
            QCOMPARE(now[0].end(), old.end());
            QVERIFY(now[0].segments().size() < old.segments().size());
            const double off = std::max(farthest({old}, now, 8), farthest(now, {old}, 40));
            QVERIFY2(
                off <= tolerance * (1.0 + 1e-6) + 1e-9,
                qPrintable(QStringLiteral("run %1: %2 > %3").arg(run).arg(off).arg(tolerance)));
        }
    }

    // A hatch in one stroke: every vertex is as far from the line between the ends as every other.
    void simplifyALongHatch() {
        std::vector<Segment> segments;
        Vec2 at{0.0, 0.0};
        for (int i = 1; i <= 40000; ++i) {
            const Vec2 next{i * 0.1, i % 2 ? 50.0 : 0.0};
            segments.push_back(Segment::line(at, next));
            at = next;
        }
        Drawing d = drawing({object(1, {*Contour::fromSegments(std::move(segments), false)})});
        const hobel::test::WorkTimer timer;
        ACCEPTED(d.run("path.simplify", {{str("objects"), str("all")}}));
        const qint64 took = timer.elapsed();
        QCOMPARE(d.value.value(str("after")).toInt(), 40000);
#ifdef __SANITIZE_ADDRESS__
        const qint64 most = 30000;
#else
        const qint64 most = 3000;
#endif
        QVERIFY2(took < most, QByteArray::number(took));
    }

    // The same for curves, measured far more closely than the fit itself looks.
    void fitArcsStaysNear() {
        std::mt19937 random(4062);
        std::uniform_real_distribution<double> u(-1.0, 1.0);
        for (int run = 0; run < kRuns; ++run) {
            const double tolerance = std::pow(10.0, -2.0 + u(random));
            const Vec2 origin = run % 3 ? Vec2{} : Vec2{90000.0 * u(random), 90000.0 * u(random)};
            const auto any = [&] { return origin + Vec2{u(random), u(random)} * 40.0; };
            std::vector<Segment> segments;
            Vec2 at = any();
            for (int i = 0; i < 3; ++i) {
                const Vec2 end = any();
                segments.push_back(Segment::cubic(at, any(), any(), end));
                at = end;
            }
            const Contour old = *Contour::fromSegments(segments, false);
            Drawing d = drawing({object(1, {old})});
            ACCEPTED(d.run("path.fit-arcs",
                           {{str("objects"), str("all")}, {str("tolerance"), tolerance}}));
            const std::vector<Contour> now = d.contours();
            QCOMPARE(now[0].start(), old.start());
            QCOMPARE(now[0].end(), old.end());
            for (const Segment& s : now[0].segments())
                QVERIFY(s.kind() != Segment::Kind::Cubic);
            const double off = std::max(farthest({old}, now, 300), farthest(now, {old}, 12));
            QVERIFY2(
                off <= tolerance * 1.05 + 1e-9,
                qPrintable(QStringLiteral("run %1: %2 > %3").arg(run).arg(off).arg(tolerance)));
        }
    }

    // Boxes, lines and arcs on a coarse grid, so that much of it lies on one another. Everything
    // that was drawn is still drawn, nothing new is, and a second call finds nothing.
    void nothingLostWithTheDoubled() {
        std::mt19937 random(4171);
        const auto pick = [&](int n) {
            return double(std::uniform_int_distribution<int>(0, n)(random)) * 10.0;
        };
        for (int run = 0; run < kRuns; ++run) {
            std::vector<ObjectPtr> objects;
            for (int i = 1; i <= 14; ++i) {
                const Vec2 a{pick(4), pick(4)};
                const Vec2 b{a.x + 10.0 + pick(2), a.y + 10.0 + pick(2)};
                switch (random() % 4) {
                case 0:
                    objects.push_back(
                        object(i, {*geom::rectangleOutline(a, b.x - a.x, b.y - a.y, 0.0)}));
                    break;
                case 1:
                    objects.push_back(
                        object(i, {*Contour::fromSegments({Segment::line(b, {a.x, b.y})}, false)}));
                    break;
                case 2: // half circles and quarters of them
                    objects.push_back(object(
                        i, {*Contour::fromSegments(
                               {Segment::arc(a, {a.x + 20.0, a.y}, random() % 2 ? 1.0 : -1.0)},
                               false)}));
                    break;
                default: {
                    const Segment half = Segment::arc(a, {a.x + 20.0, a.y}, 1.0);
                    objects.push_back(
                        object(i, {*Contour::fromSegments({half.split(0.5).first}, false),
                                   *Contour::fromSegments({Segment::line(a, b)}, false)}));
                }
                }
            }
            Drawing d = drawing(objects);
            const std::vector<Contour> before = d.contours();
            ACCEPTED(d.run("path.remove-doubled", {{str("objects"), str("all")}}));
            const std::vector<Contour> after = d.contours();
            const QByteArray which = QByteArray::number(run);
            QVERIFY2(farthest(before, after, 23) < 0.02, which);
            QVERIFY2(farthest(after, before, 23) < 0.002, which);
            const double gone = d.value.value(str("length")).toDouble();
            QVERIFY2(std::abs(lengthOf(before) - lengthOf(after) - gone) < 0.05, which);
            const auto revision = d.session.revision();
            ACCEPTED(d.run("path.remove-doubled", {{str("objects"), str("all")}}));
            QVERIFY2(d.session.revision() == revision, which);
        }
    }

    // Lines and arcs on a coarse grid, on two layers and in a group: many ends meet, by twos and
    // more. Joined, cut at any place and taken apart, each layer and the group still have what
    // they had.
    void pathsLoseNothing() {
        std::mt19937 random(4161);
        const auto pick = [&](int n) {
            return double(std::uniform_int_distribution<int>(0, n)(random)) * 10.0;
        };
        const auto within = [](const Drawing& d, const char* layerId, bool grouped) {
            std::vector<Contour> all;
            for (const ObjectPtr& o :
                 findLayer(d.session.project(), str(layerId))->layer->objects) {
                const auto* group = std::get_if<Group>(&o->content);
                if ((group != nullptr) != grouped)
                    continue;
                for (const ObjectPtr& child : group ? group->children : std::vector<ObjectPtr>{o}) {
                    const auto& contours = std::get<Path>(child->content).contours;
                    all.insert(all.end(), contours.begin(), contours.end());
                }
            }
            return all;
        };
        int joined = 0;
        for (int run = 0; run < kRuns; ++run) {
            std::vector<ObjectPtr> cut;
            std::vector<ObjectPtr> mark;
            for (int i = 1; i <= 24; ++i) {
                const Vec2 a{pick(6), pick(6)};
                const Vec2 b = random() % 2 ? a + Vec2{10.0, pick(1)} : a + Vec2{-pick(1), 10.0};
                const Segment s = random() % 3 ? Segment::line(a, b)
                                               : Segment::arc(a, b, random() % 2 ? 0.4 : -0.7);
                (i <= 16 ? cut : mark).push_back(object(i, {*Contour::fromSegments({s}, false)}));
            }
            Drawing d = drawing(cut, mark);
            ACCEPTED(d.run("arrange.group", {{str("objects"), str("v1 v2 v3 v4 v5 v6 v7 v8")}}));
            const auto parts = [&] {
                return std::vector{within(d, "l1", false), within(d, "l1", true),
                                   within(d, "l2", false)};
            };
            const auto before = parts();
            const auto same = [&](const char* after) {
                const auto now = parts();
                for (std::size_t i = 0; i < now.size(); ++i) {
                    const QByteArray which =
                        QByteArray::number(run) + ' ' + after + ' ' + QByteArray::number(int(i));
                    QVERIFY2(std::abs(lengthOf(now[i]) - lengthOf(before[i])) < 1e-6, which);
                    QVERIFY2(farthest(before[i], now[i], 7) < 1e-6, which);
                    QVERIFY2(farthest(now[i], before[i], 7) < 1e-6, which);
                }
            };
            ACCEPTED(d.run("path.join", {{str("objects"), str("all")}}));
            joined += d.value.value(str("joined")).toInt();
            same("join");
            const auto revision = d.session.revision();
            ACCEPTED(d.run("path.join", {{str("objects"), str("all")}}));
            QCOMPARE(d.session.revision(), revision);
            for (int i = 1; i <= 24; ++i) {
                const QString id = QStringLiteral("v%1").arg(i);
                const auto place = findObject(d.session.project(), id);
                if (!place)
                    continue;
                const Segment& s = std::get<Path>(place->object->content).contours[0].segments()[0];
                const Vec2 at = s.pointAt(0.3);
                ACCEPTED(d.run("path.split",
                               {{str("object"), id},
                                {str("at"), QJsonArray{QJsonValue(QJsonArray{at.x, at.y})}}}));
            }
            same("split");
            ACCEPTED(d.run("path.break-apart",
                           {{str("objects"), str("all")}, {str("into"), str("segments")}}));
            same("break-apart");
        }
        QVERIFY2(joined > kRuns, QByteArray::number(joined));
    }

    void changes_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        const auto row = [](const char* name, QJsonObject args) {
            args[str("objects")] = str("v1 v2 v3");
            QTest::newRow(name) << str(name) << args;
        };
        row("path.simplify", {});
        row("path.fit-arcs", {});
        row("path.join", {});
        row("path.close", {{str("with"), str("line")}});
        row("path.break-apart", {});
        row("path.remove-doubled", {});
        row("boolean.union", {});
        row("boolean.intersect", {});
        row("boolean.subtract", {{str("cutters"), str("v4")}});
        row("path.offset", {{str("distance"), 1}, {str("lines"), str("outline")}});
        row("corner.fillet", {{str("radius"), 0.5}});
        row("corner.chamfer", {{str("distance"), 0.5}});
        row("corner.dogbone", {{str("radius"), 0.5}, {str("side"), str("inside")}});
        row("corner.t-bone", {{str("radius"), 0.5}, {str("side"), str("inside")}});
    }
    // One step each, nothing for a dry run, and nothing if any of the objects is locked.
    void changes() {
        QFETCH(QString, name);
        QFETCH(QJsonObject, args);
        const bool lines = name == str("path.join") || name == str("path.close");
        const auto shape = [&](double x, double y) -> std::vector<Contour> {
            const Segment a = Segment::line({x, y}, {x + 20.0, y + 0.001});
            const Segment b = Segment::line({x + 20.0, y + 0.001}, {x + 40.0, y});
            const Segment c = Segment::line({x + 40.0, y}, {x + 40.0, y + 30.0});
            if (lines)
                return {*Contour::fromSegments({a, b, c}, false),
                        *Contour::fromSegments({Segment::line({x + 40.0, y + 30.0}, {x, y + 30.0})},
                                               false)};
            const Segment e = Segment::line({x + 40.0, y + 30.0}, {x, y});
            const Contour whole = *Contour::fromSegments({a, b, c, e}, true);
            if (name == str("path.remove-doubled"))
                return {whole, whole};
            return {whole, *geom::rectangleOutline({x + 25.0, y + 5.0}, 5.0, 5.0, 0.0)};
        };
        const auto drawn = [&] {
            return drawing({object(1, shape(0, 0)), object(2, shape(5, 1))},
                           {object(3, shape(9, 2)),
                            object(4, {*geom::rectangleOutline({20, -5}, 8, 50, 0.0)})});
        };
        const QByteArray command = name.toLatin1();
        Drawing d = drawn();
        const Project before = d.session.project();
        QJsonObject dry = args;
        dry[str("dry_run")] = true;
        ACCEPTED(d.run(command.constData(), dry));
        QVERIFY(sameContent(d.session.project(), before));

        const auto revision = d.session.revision();
        ACCEPTED(d.run(command.constData(), args));
        QCOMPARE(d.session.revision(), revision + 1);
        QVERIFY(!sameContent(d.session.project(), before));
        const Project after = d.session.project();
        ACCEPTED(d.run("project.undo", {}));
        QCOMPARE(d.session.project().sheets, before.sheets);
        ACCEPTED(d.run("project.redo", {}));
        QCOMPARE(d.session.project().sheets, after.sheets);

        Drawing locked = drawn();
        ACCEPTED(locked.run("layer.lock", {{str("id"), str("l2")}}));
        const Project was = locked.session.project();
        const auto refused = locked.session.run(name, args, Author::Mcp);
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, str("locked"));
        QVERIFY2(refused.error().message.contains(str("v3")), qPrintable(refused.error().message));
        QVERIFY(sameContent(locked.session.project(), was));
    }
};

HOBEL_TEST_MAIN(ReviewOlderCommands)
#include "review_older_commands.moc"
