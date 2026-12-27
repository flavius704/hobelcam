// SPDX-License-Identifier: EUPL-1.2
// The commands for merging and offset against what the drawn shapes cover, worked out point by
// point here and not with the geometry of the program.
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

#ifdef __SANITIZE_ADDRESS__
const int kRuns = 15;
#else
const int kRuns = 100;
#endif

double distanceTo(const std::vector<Contour>& contours, Vec2 p) {
    double nearest = 1e300;
    for (const Contour& contour : contours)
        for (const Segment& s : contour.segments())
            nearest = std::min(nearest, geom::distance(p, s.pointAt(geom::nearestParameter(s, p))));
    return nearest;
}

bool isInside(const std::vector<Contour>& contours, Vec2 p) {
    bool inside = false;
    for (const Contour& contour : contours)
        for (const Segment& s : contour.segments()) {
            const int parts = s.kind() == Segment::Kind::Line ? 1 : 64;
            for (int i = 0; i < parts; ++i) {
                const Vec2 a = s.pointAt(double(i) / parts);
                const Vec2 b = s.pointAt(double(i + 1) / parts);
                if ((a.y > p.y) != (b.y > p.y) &&
                    p.x < a.x + (p.y - a.y) / (b.y - a.y) * (b.x - a.x))
                    inside = !inside;
            }
        }
    return inside;
}

// What each top-level object covers: a path by even-odd, a group by any of its members.
using Shape = std::vector<std::vector<Contour>>;

void collect(const Object& o, Shape& all) {
    if (const auto* group = std::get_if<Group>(&o.content))
        for (const ObjectPtr& child : group->children)
            collect(*child, all);
    else
        all.push_back(std::get<Path>(o.content).contours);
}

bool covers(const Shape& shape, Vec2 p) {
    return std::ranges::any_of(shape, [&](const auto& c) { return isInside(c, p); });
}

double toEdge(const Shape& shape, Vec2 p) {
    double nearest = 1e300;
    for (const auto& contours : shape)
        nearest = std::min(nearest, distanceTo(contours, p));
    return nearest;
}

Shape shapeOf(const Drawing& d, const QString& id) {
    Shape all;
    if (const auto place = findObject(d.session.project(), id))
        collect(*place->object, all);
    return all;
}

} // namespace

class ReviewShapeCommands : public QObject {
    Q_OBJECT

private slots:
    void againstPoints_data() {
        QTest::addColumn<int>("kind");
        QTest::newRow("union") << 0;
        QTest::newRow("intersect") << 1;
        QTest::newRow("subtract") << 2;
        QTest::newRow("offset") << 3;
    }
    void againstPoints() {
        QFETCH(int, kind);
        std::mt19937 random(unsigned(4150 + kind));
        std::uniform_real_distribution<double> u(0.0, 1.0);
        int looked = 0;
        int refused = 0;
        for (int run = 0; run < kRuns; ++run) {
            const QByteArray which = QByteArray::number(run);
            std::vector<ObjectPtr> objects;
            const auto path = [&] {
                const Vec2 a{60.0 * u(random), 60.0 * u(random)};
                const double w = 12.0 + 30.0 * u(random);
                const double h = 12.0 + 30.0 * u(random);
                std::vector<Contour> contours{*geom::rectangleOutline(a, w, h, 0.0)};
                const double r = 0.25 * std::min(w, h);
                const Vec2 c = a + Vec2{0.5 * w, 0.5 * h};
                if (random() % 2) // a hole, or a bulge that overlaps the edge
                    contours.push_back(
                        *geom::ellipseOutline(random() % 2 ? c : a + Vec2{w, 0.5 * h}, r, r));
                return contours;
            };
            int next = 1;
            for (int i = 0; i < 3; ++i)
                objects.push_back(object(next++, path()));
            Drawing d = drawing(objects);
            // Three objects, the first one of them a group of two in half of the cases.
            QStringList ids{str("v1"), str("v2"), str("v3")};
            if (random() % 2) {
                ACCEPTED(d.run("arrange.group", {{str("objects"), str("v1 v2")}}));
                ids = {d.value.value(str("id")).toString(), str("v3")};
            }
            std::vector<Shape> old;
            for (const QString& id : ids)
                old.push_back(shapeOf(d, id));

            const double distance = 0.5 + 5.0 * u(random);
            const QString all = ids.join(u' ');
            QString said;
            switch (kind) {
            case 0:
                said = d.run("boolean.union", {{str("objects"), all}});
                break;
            case 1:
                said = d.run("boolean.intersect", {{str("objects"), all}});
                break;
            case 2:
                said = d.run("boolean.subtract",
                             {{str("objects"), QStringList(ids.mid(0, ids.size() - 1)).join(u' ')},
                              {str("cutters"), ids.back()}});
                break;
            default:
                said = d.run("path.offset", {{str("objects"), ids[0]},
                                             {str("distance"), distance},
                                             {str("side"), str("both")}});
            }
            const auto inAll = [&](Vec2 p) {
                return std::ranges::all_of(old, [&](const Shape& s) { return covers(s, p); });
            };
            const auto points = [&](const auto& look) {
                for (int i = 0; i < 250; ++i)
                    look(Vec2{-10.0 + 130.0 * u(random), -10.0 + 130.0 * u(random)});
            };
            if (kind == 1 && said == str("nothing_left@objects")) {
                points([&](Vec2 p) { QVERIFY2(!inAll(p), which); });
                ++refused;
                continue;
            }
            QCOMPARE(said, str("accepted"));
            if (kind == 3) {
                const QJsonArray ids2 = d.value.value(str("ids")).toArray();
                const bool vanished = !d.value.value(str("vanished")).toArray().isEmpty();
                QCOMPARE(ids2.size(), vanished ? 1 : 2);
                const Shape outer = shapeOf(d, ids2[0].toString());
                const Shape inner = vanished ? Shape{} : shapeOf(d, ids2[1].toString());
                points([&](Vec2 p) {
                    // Edges inside the group are none of the outline, so only what follows from
                    // the distance to all edges is compared.
                    const bool in = covers(old[0], p);
                    const double edge = toEdge(old[0], p);
                    if (std::abs(edge - distance) < 0.05 || edge < 0.05)
                        return;
                    ++looked;
                    QVERIFY2(covers(outer, p) == (in || edge < distance), which);
                    if (!in || edge > distance)
                        QVERIFY2(covers(inner, p) == in, which);
                });
                continue;
            }
            if (kind < 2)
                QCOMPARE(d.value.value(str("id")).toString(), ids[0]);
            std::vector<Shape> now;
            for (const QString& id : ids)
                now.push_back(shapeOf(d, id));
            points([&](Vec2 p) {
                for (const Shape& s : old)
                    if (toEdge(s, p) < 0.02)
                        return;
                ++looked;
                if (kind == 2) {
                    for (std::size_t i = 0; i + 1 < old.size(); ++i)
                        QVERIFY2(covers(now[i], p) == (covers(old[i], p) && !covers(old.back(), p)),
                                 which);
                    QVERIFY2(!covers(now.back(), p), which);
                    return;
                }
                const bool expected =
                    kind == 1
                        ? inAll(p)
                        : std::ranges::any_of(old, [&](const Shape& s) { return covers(s, p); });
                QVERIFY2(covers(now[0], p) == expected, which);
            });
        }
        QVERIFY2(looked > 40 * kRuns, QByteArray::number(looked));
        QVERIFY(refused < kRuns * 9 / 10);
    }

    // Every object has a cutter of its own, as parts with a hole each, and none is near another.
    // Uniting as many takes less than a tenth of a second.
    void subtractMany() {
        std::vector<ObjectPtr> parts;
        std::vector<ObjectPtr> holes;
        for (int i = 0; i < 600; ++i) {
            const Vec2 at{double(i % 30) * 10.0, double(i / 30) * 10.0};
            parts.push_back(object(i + 1, {*geom::rectangleOutline(at, 8.0, 8.0, 0.0)}));
            holes.push_back(
                object(i + 601, {*geom::rectangleOutline(at + Vec2{2.0, 2.0}, 3.0, 3.0, 0.0)}));
        }
        Drawing d = drawing(parts, holes);
        const hobel::test::WorkTimer timer;
        ACCEPTED(d.run("boolean.subtract",
                       {{str("objects"), str("layer=Cut")}, {str("cutters"), str("layer=Mark")}}));
        const qint64 took = timer.elapsed();
        QCOMPARE(d.value.value(str("cut")).toInt(), 600);
        QCOMPARE(d.contours().size(), std::size_t(1200));
#ifdef __SANITIZE_ADDRESS__
        const qint64 most = 30000;
#else
        const qint64 most = 3000;
#endif
        QVERIFY2(took < most, QByteArray::number(took));
    }

    // Out and in again with sharp corners is where it began, and side means what it says.
    void squareOutAndIn() {
        Drawing d = drawing({object(1, {*geom::rectangleOutline({10, 10}, 30, 20, 0.0)})});
        ACCEPTED(d.run("path.offset", {{str("objects"), str("v1")},
                                       {str("distance"), 5},
                                       {str("side"), str("outwards")},
                                       {str("corners"), str("sharp")}}));
        ACCEPTED(d.run("path.offset", {{str("objects"), str("v2")},
                                       {str("distance"), 5},
                                       {str("side"), str("inwards")},
                                       {str("corners"), str("sharp")}}));
        const std::vector<Contour> all = d.contours();
        QCOMPARE(all.size(), std::size_t(3));
        for (const auto& [one, other] : {std::pair{0, 2}, std::pair{2, 0}})
            for (const Segment& s : all[std::size_t(one)].segments())
                QVERIFY(distanceTo({all[std::size_t(other)]}, s.start()) < 1e-6);
        QVERIFY(std::abs(all[1].signedArea()) > 1199.0);
        QCOMPARE(d.run("path.offset", {{str("objects"), str("v1")},
                                       {str("distance"), -5},
                                       {str("side"), str("inwards")}}),
                 str("out_of_range@distance"));
    }
};

HOBEL_TEST_MAIN(ReviewShapeCommands)
#include "review_shape_commands.moc"
