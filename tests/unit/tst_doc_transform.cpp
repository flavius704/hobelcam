// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/selector.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>

using namespace hobel;
using namespace hobel::doc;
using geom::Bounds;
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

Bounds boundsOf(const Session& session, const char* id) {
    return objectBounds(object(session, id));
}

std::vector<Vec2> corners(const Contour& contour) {
    std::vector<Vec2> all;
    for (const Segment& s : contour.segments())
        all.push_back(s.start());
    return all;
}

QStringList kinds(const Contour& c) {
    QStringList all;
    for (const Segment& s : c.segments())
        all << (s.kind() == Segment::Kind::Line  ? str("L")
                : s.kind() == Segment::Kind::Arc ? str("A")
                                                 : str("C"));
    return all;
}

bool same(const Contour& a, const Contour& b) {
    return a.closed() == b.closed() && std::ranges::equal(a.segments(), b.segments());
}

bool near(Vec2 a, Vec2 b, double tolerance = geom::tol::kSamePoint) {
    return std::hypot(a.x - b.x, a.y - b.y) <= tolerance;
}

} // namespace

class TestDocTransform : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        QStringList names;
        for (const Command* c : registry().all())
            if (c->name.startsWith(str("transform."))) {
                names << c->name;
                QCOMPARE(c->effect, Command::Effect::Modifies);
                QCOMPARE(c->arguments.front().name, str("objects"));
                QVERIFY(!c->details.isEmpty());
            }
        names.sort();
        QCOMPARE(names, (QStringList{str("transform.align"), str("transform.array"),
                                     str("transform.distribute"), str("transform.mirror"),
                                     str("transform.move"), str("transform.rotate"),
                                     str("transform.scale"), str("transform.skew")}));
    }

    void moveKeepsIdsAndPlaces() {
        Session session(registry(), sample());
        const Run run{session};
        const auto ids = test::objectIds(session.project());
        QVERIFY(run("transform.move", {{str("objects"), str("v1 v2")}, {str("by"), xy(3, -2)}}));
        QCOMPARE(test::objectIds(session.project()), ids);
        QCOMPARE(corners(contourOf(session, "v1")),
                 (std::vector<Vec2>{{3, -2}, {4, -2}, {4, -1}, {3, -1}}));
        // Everything inside a group moves with it.
        QCOMPARE(corners(contourOf(session, "v3")).front(), (Vec2{13, -2}));
        QCOMPARE(corners(contourOf(session, "v4")).front(), (Vec2{23, -2}));
        // The others stay.
        QCOMPARE(corners(contourOf(session, "v7")).front(), (Vec2{0, 0}));
        QCOMPARE(session.history().versions.size(), std::size_t{2});
    }

    void quarterTurnsAreExact() {
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(run("transform.rotate", {{str("objects"), str("v1")},
                                         {str("angle"), 90},
                                         {str("about"), xy(0, 0)}}));
        QCOMPARE(corners(contourOf(session, "v1")),
                 (std::vector<Vec2>{{0, 0}, {0, 1}, {-1, 1}, {-1, 0}}));
        // Without `about`, the centre of the box around the objects: (0.5, 0.5) here,
        // after the first turn (-0.5, 0.5).
        QVERIFY(run("transform.rotate", {{str("objects"), str("v1")}, {str("angle"), -180}}));
        QCOMPARE(corners(contourOf(session, "v1")),
                 (std::vector<Vec2>{{-1, 1}, {-1, 0}, {0, 0}, {0, 1}}));
        // Four turns of 90 give back the square exactly.
        for (int i = 0; i < 4; ++i)
            QVERIFY(run("transform.rotate", {{str("objects"), str("v2")},
                                             {str("angle"), 90},
                                             {str("about"), xy(3.25, 7.5)}}));
        QCOMPARE(corners(contourOf(session, "v3")),
                 (std::vector<Vec2>{{10, 0}, {11, 0}, {11, 1}, {10, 1}}));
        QCOMPARE(corners(contourOf(session, "v4")),
                 (std::vector<Vec2>{{20, 0}, {22, 0}, {22, 2}, {20, 2}}));
    }

    void scaleKeepsArcsOnlyWhenUniform() {
        Session session(registry(), sample());
        const Run run{session};
        const auto drawn = run("draw.circle", {{str("on"), str("l1")},
                                               {str("centre"), xy(100, 100)},
                                               {str("radius"), 10}});
        QVERIFY(drawn);
        const QByteArray id = drawn.value().value.value(QStringLiteral("id")).toString().toLatin1();
        QCOMPARE(kinds(contourOf(session, id)), (QStringList{str("A"), str("A")}));

        QVERIFY(run("transform.scale", {{str("objects"), str(id)}, {str("x"), 2}}));
        QCOMPARE(kinds(contourOf(session, id)), (QStringList{str("A"), str("A")}));
        const Bounds doubled = boundsOf(session, id);
        QVERIFY(near(doubled.min, {80, 80}));
        QVERIFY(near(doubled.max, {120, 120}));

        QVERIFY(run("transform.scale",
                    {{str("objects"), str(id)}, {str("x"), 1}, {str("y"), 0.5}}));
        const Contour& squashed = contourOf(session, id);
        QVERIFY(!kinds(squashed).contains(str("A")));
        // Every point is on the ellipse with radii 20 and 10 about (100, 100).
        for (const Segment& s : squashed.segments())
            for (int i = 0; i <= 16; ++i) {
                const Vec2 p = s.pointAt(i / 16.0);
                const double angle = std::atan2((p.y - 100.0) / 10.0, (p.x - 100.0) / 20.0);
                const Vec2 on{100.0 + 20.0 * std::cos(angle), 100.0 + 10.0 * std::sin(angle)};
                QVERIFY2(near(p, on, geom::tol::kCurve), qPrintable(QString::number(i)));
            }
        // The live shape keeps its parameters and gains the matrix.
        const Path& path = pathOf(object(session, id));
        QVERIFY(std::holds_alternative<EllipseShape>(path.live));
        if (hobel::test::roundsToNearest())
            QCOMPARE(path.matrix, (Transform{2, 0, 0, 1, -100, 0}));
    }

    void mirrorFlipsArcs() {
        Session session(registry(), sample());
        const Run run{session};
        const auto drawn = run("draw.arc", {{str("on"), str("l1")},
                                            {str("centre"), xy(0, 0)},
                                            {str("radius"), 5},
                                            {str("sweep"), 90}});
        QVERIFY(drawn);
        const QByteArray id = drawn.value().value.value(QStringLiteral("id")).toString().toLatin1();
        const Contour before = contourOf(session, id);
        const Segment arc = before.segments().front();
        QCOMPARE(arc.kind(), Segment::Kind::Arc);

        // Left and right swap.
        QVERIFY(run("transform.mirror", {{str("objects"), str(id)}, {str("about"), xy(0, 0)}}));
        const Segment flipped = contourOf(session, id).segments().front();
        QCOMPARE(flipped.kind(), Segment::Kind::Arc);
        QCOMPARE(flipped.bulge(), -arc.bulge());
        QCOMPARE(flipped.start(), (Vec2{-arc.start().x, arc.start().y}));
        QCOMPARE(flipped.end(), (Vec2{-arc.end().x, arc.end().y}));
        // Twice in the same line gives back the arc exactly.
        QVERIFY(run("transform.mirror", {{str("objects"), str(id)}, {str("about"), xy(0, 0)}}));
        QCOMPARE(contourOf(session, id), before);

        // In the diagonal, x and y swap exactly.
        QVERIFY(run("transform.mirror", {{str("objects"), str("v7")},
                                         {str("angle"), 45},
                                         {str("about"), xy(0, 0)}}));
        QCOMPARE(corners(contourOf(session, "v7")),
                 (std::vector<Vec2>{{0, 0}, {0, 1}, {1, 1}, {1, 0}}));
        // In the x axis, top and bottom swap.
        QVERIFY(run("transform.mirror", {{str("objects"), str("v1")},
                                         {str("angle"), 0},
                                         {str("about"), xy(0, 3)}}));
        QCOMPARE(corners(contourOf(session, "v1")),
                 (std::vector<Vec2>{{0, 6}, {1, 6}, {1, 5}, {0, 5}}));
    }

    void liveShapesAndTextKeepParameters() {
        Session session(registry(), sample());
        const Run run{session};
        const auto drawn = run("draw.rectangle", {{str("on"), str("l1")},
                                                  {str("corner"), xy(0, 0)},
                                                  {str("size"), xy(4, 2)}});
        QVERIFY(drawn);
        const QByteArray id = drawn.value().value.value(QStringLiteral("id")).toString().toLatin1();
        const Live shape = pathOf(object(session, id)).live;
        QVERIFY(run("transform.rotate", {{str("objects"), str(id)},
                                         {str("angle"), 90},
                                         {str("about"), xy(0, 0)}}));
        QVERIFY(run("transform.move", {{str("objects"), str(id)}, {str("by"), xy(1, 1)}}));
        const Path& path = pathOf(object(session, id));
        QCOMPARE(path.live, shape);
        QCOMPARE(path.matrix, (Transform{0, 1, -1, 0, 1, 1}));
        // The contour is what the matrix makes of the parameters.
        const Bounds box = boundsOf(session, id);
        QCOMPARE(box.min, (Vec2{-1, 1}));
        QCOMPARE(box.max, (Vec2{1, 5}));

        const Live text = pathOf(object(session, "v5")).live;
        QVERIFY(run("transform.scale", {{str("objects"), str("v5")},
                                        {str("x"), 3},
                                        {str("about"), xy(10, 10)}}));
        QCOMPARE(pathOf(object(session, "v5")).live, text);
        QCOMPARE(pathOf(object(session, "v5")).matrix, (Transform{3, 0, 0, 3, -20, -20}));
        QCOMPARE(boundsOf(session, "v5").max, (Vec2{16, 16}));
    }

    void skew() {
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(run("transform.skew", {{str("objects"), str("v1")},
                                       {str("x"), 45},
                                       {str("about"), xy(0, 0)}}));
        const auto slanted = corners(contourOf(session, "v1"));
        QCOMPARE(slanted.size(), std::size_t{4});
        QVERIFY(near(slanted[2], {2, 1}));
        QVERIFY(near(slanted[3], {1, 1}));
        QCOMPARE(slanted[0], (Vec2{0, 0}));

        QVERIFY(run("transform.skew", {{str("objects"), str("v7")},
                                       {str("y"), -30},
                                       {str("about"), xy(0, 0)}}));
        const auto sheared = corners(contourOf(session, "v7"));
        QVERIFY(near(sheared[1], {1, -std::tan(std::numbers::pi / 6.0)}));
        QCOMPARE(sheared[3], (Vec2{0, 1}));
    }

    void alignAndDistribute() {
        Session session(registry(), sample());
        const Run run{session};
        // Together: the box around v1, v2 and v5 runs from (0, 0) to (22, 12).
        QVERIFY(run("transform.align", {{str("objects"), str("v1 v2 v5")}, {str("edge"), str("right")}}));
        QCOMPARE(boundsOf(session, "v1").max.x, 22.0);
        QCOMPARE(boundsOf(session, "v2").max.x, 22.0);
        QCOMPARE(boundsOf(session, "v5").max.x, 22.0);
        // Only along x.
        QCOMPARE(boundsOf(session, "v1").min.y, 0.0);
        QCOMPARE(boundsOf(session, "v5").min.y, 10.0);

        QVERIFY(run("transform.align", {{str("objects"), str("v1 v5")},
                                        {str("edge"), str("top")},
                                        {str("to"), str("sheet")}}));
        QCOMPARE(boundsOf(session, "v1").max.y, 400.0);
        QCOMPARE(boundsOf(session, "v5").max.y, 400.0);

        QVERIFY(run("transform.align", {{str("objects"), str("v1 v5")},
                                        {str("edge"), str("centre-y")}}));
        QCOMPARE(boundsOf(session, "v1").min.y + boundsOf(session, "v1").max.y,
                 boundsOf(session, "v5").min.y + boundsOf(session, "v5").max.y);
    }

    // Each edge, measured on the boxes before and after. Without `as` nothing is different.
    void alignsAsAGroup() {
        const std::vector<const char*> ids{"v1", "v2", "v5", "v7"}; // v7 is on another sheet
        const auto all = [&](const Session& session, std::size_t count) {
            Bounds box;
            for (std::size_t i = 0; i < count; ++i)
                box.include(boundsOf(session, ids[i]));
            return box;
        };
        const auto place = [](const Bounds& box, const QString& edge) {
            const Vec2 middle{(box.min.x + box.max.x) / 2.0, (box.min.y + box.max.y) / 2.0};
            return edge == u"left"       ? Vec2{box.min.x, 0.0}
                   : edge == u"right"    ? Vec2{box.max.x, 0.0}
                   : edge == u"bottom"   ? Vec2{0.0, box.min.y}
                   : edge == u"top"      ? Vec2{0.0, box.max.y}
                   : edge == u"centre-x" ? Vec2{middle.x, 0.0}
                   : edge == u"centre-y" ? Vec2{0.0, middle.y}
                                         : middle;
        };
        for (const char* edge :
             {"left", "right", "bottom", "top", "centre-x", "centre-y", "centre"}) {
            for (const char* to : {"sheet", "together"}) {
                Session session(registry(), sample());
                const Bounds sheet{{0.0, 0.0}, {600.0, 400.0}};
                const Bounds target = str(to) == u"sheet" ? sheet : all(session, 4);
                const Bounds three = all(session, 3);
                std::vector<Vec2> by(4, place(target, str(edge)) - place(three, str(edge)));
                by[3] = place(target, str(edge)) - place(boundsOf(session, "v7"), str(edge));
                std::vector<Bounds> before;
                for (const char* id : ids)
                    before.push_back(boundsOf(session, id));
                // The order in which they are named makes no difference.
                const Run run{session};
                QVERIFY(run("transform.align", {{str("objects"), str("v7 v5 v1 v2")},
                                                {str("edge"), str(edge)},
                                                {str("to"), str(to)},
                                                {str("as"), str("group")}}));
                for (std::size_t i = 0; i < ids.size(); ++i) {
                    const Bounds now = boundsOf(session, ids[i]);
                    QVERIFY2(near(now.min, before[i].min + by[i]), edge);
                    QVERIFY2(near(now.max, before[i].max + by[i]), edge);
                }
                Session plain(registry(), sample());
                Session named(registry(), sample());
                const QJsonObject without{{str("objects"), str("v1 v2 v5 v7")},
                                        {str("edge"), str(edge)},
                                        {str("to"), str(to)}};
                QJsonObject with = without;
                with.insert(str("as"), str("each"));
                QVERIFY(Run{plain}("transform.align", without));
                QVERIFY(Run{named}("transform.align", with));
                for (const char* id : ids) {
                    QCOMPARE(boundsOf(plain, id).min, boundsOf(named, id).min);
                    const Vec2 there = place(boundsOf(plain, id), str(edge));
                    QVERIFY2(near(there, place(target, str(edge))), edge);
                }
            }
        }
    }

    void centreOnTheSheet() {
        Session session(registry(), sample());
        const Run run{session};
        const auto middle = [&](const char* id) {
            const Bounds box = boundsOf(session, id);
            return Vec2{(box.min.x + box.max.x) / 2.0, (box.min.y + box.max.y) / 2.0};
        };
        const auto centred = [&](const char* objects, const char* as) {
            return run("transform.align", {{str("objects"), str(objects)},
                                           {str("edge"), str("centre")},
                                           {str("to"), str("sheet")},
                                           {str("as"), str(as)}});
        };
        // The box around v1, v2 and v5 runs from (0, 0) to (22, 12). v7 is alone on its sheet.
        const Vec2 moved{300.0 - 11.0, 200.0 - 6.0};
        const std::vector<const char*> ids{"v1", "v3", "v4", "v5"};
        std::vector<Vec2> before;
        for (const char* id : ids)
            before.push_back(middle(id));
        const auto first = centred("v1 v2 v5 v7", "group");
        QVERIFY(first);
        for (std::size_t i = 0; i < ids.size(); ++i)
            QVERIFY2(near(middle(ids[i]), before[i] + moved), ids[i]);
        QVERIFY(near(middle("v7"), {300.0, 200.0}));

        // Once more is nothing to undo.
        const auto again = centred("v1 v2 v5 v7", "group");
        QVERIFY(again);
        QCOMPARE(again.value().revision, first.value().revision);

        // A group moves with everything in it.
        QVERIFY(centred("v2", "group"));
        QVERIFY(near(middle("v2"), {300.0, 200.0}));
        QVERIFY(near(middle("v4") - middle("v3"), before[2] - before[1]));

        // Each by itself.
        QVERIFY(centred("v1 v5", "each"));
        QVERIFY(near(middle("v1"), {300.0, 200.0}));
        QVERIFY(near(middle("v5"), {300.0, 200.0}));

        // As a group along one axis only.
        QVERIFY(run("transform.align", {{str("objects"), str("v1 v2")},
                                        {str("edge"), str("left")},
                                        {str("to"), str("sheet")},
                                        {str("as"), str("group")}}));
        QCOMPARE(std::min(boundsOf(session, "v1").min.x, boundsOf(session, "v2").min.x), 0.0);
        QVERIFY(near(middle("v1") - middle("v2"), {0.0, 0.0}));
        QCOMPARE(code(centred("v1 v6", "group")), str("locked"));
    }

    // A small square in the middle of a large one, wherever they lie: the earlier one goes first.
    void distributeWithOneCentre() {
        int others = 0;
        for (int i = 0; i < 60; ++i) {
            Project p = test::emptyProject();
            const double x = 10.1 + 3.7 * i;
            std::vector<ObjectPtr> objects;
            for (const auto& [left, side] : {std::pair(0.0, 1.0), std::pair(x, 6.35),
                                             std::pair(x + 1.7, 2.95), std::pair(900.0, 1.0)})
                objects.push_back(square(test::nextId(p, IdKind::Object), left, 0, side));
            auto l1 = std::make_shared<Layer>(*p.sheets[0]->layers[0]);
            l1->objects = objects;
            replaceLayer(p, l1);
            Session session(registry(), p);
            const Run run{session};
            QVERIFY(run("transform.distribute",
                        {{str("objects"), str("v1 v2 v3 v4")}, {str("axis"), str("x")}}));
            others += boundsOf(session, "v2").min.x < boundsOf(session, "v3").min.x ? 0 : 1;
        }
        QCOMPARE(others, 0);
    }

    void distributeCentresAndGaps() {
        Project p = test::emptyProject();
        // Sizes 1, 3, 1, 2 at uneven places, given out of order.
        const std::vector<std::pair<double, double>> placed{{0, 1}, {40, 2}, {5, 3}, {9, 1}};
        std::vector<ObjectPtr> objects;
        for (const auto& [x, side] : placed)
            objects.push_back(square(test::nextId(p, IdKind::Object), x, 0, side));
        auto l1 = std::make_shared<Layer>(*p.sheets[0]->layers[0]);
        l1->objects = objects;
        replaceLayer(p, l1);

        {
            Session session(registry(), p);
            const Run run{session};
            QVERIFY(run("transform.distribute",
                        {{str("objects"), str("v1 v2 v3 v4")}, {str("axis"), str("x")}}));
            // Centres 0.5 and 41 stay; the others go to 14 and 27.5, in centre order.
            QCOMPARE(boundsOf(session, "v1").min.x, 0.0);
            QCOMPARE(boundsOf(session, "v2").min.x, 40.0);
            QCOMPARE(0.5 * (boundsOf(session, "v3").min.x + boundsOf(session, "v3").max.x), 14.0);
            QCOMPARE(0.5 * (boundsOf(session, "v4").min.x + boundsOf(session, "v4").max.x), 27.5);
            QCOMPARE(boundsOf(session, "v3").min.y, 0.0);
        }
        {
            Session session(registry(), p);
            const Run run{session};
            QVERIFY(run("transform.distribute", {{str("objects"), str("v1 v2 v3 v4")},
                                                 {str("axis"), str("x")},
                                                 {str("by"), str("gaps")}}));
            // From 0 to 42 with 7 mm of objects: three gaps of 35 / 3.
            const double gap = 35.0 / 3.0;
            QCOMPARE(boundsOf(session, "v3").min.x, 1.0 + gap);
            QCOMPARE(boundsOf(session, "v4").min.x, 4.0 + 2.0 * gap);
            QCOMPARE(boundsOf(session, "v2").min.x - boundsOf(session, "v4").max.x, gap);
        }
        {
            // Two objects stay where they are.
            Session session(registry(), p);
            const Run run{session};
            QVERIFY(run("transform.distribute",
                        {{str("objects"), str("v2 v3")}, {str("axis"), str("x")}}));
            QVERIFY(sameContent(session.project(), p));
        }
    }

    void refusedCallsChangeNothing() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        const std::vector<std::pair<const char*, QJsonObject>> refused{
            {"transform.move", {{str("objects"), str("v1 v6")}, {str("by"), xy(1, 0)}}},
            {"transform.move", {{str("objects"), str("v1 v2")}, {str("by"), xy(2e9, 0)}}},
            {"transform.move", {{str("objects"), str("v99")}, {str("by"), xy(1, 0)}}},
            {"transform.move", {{str("objects"), str("v1")}}},
            {"transform.rotate", {{str("objects"), str("v1")}, {str("angle"), 400}}},
            {"transform.rotate",
             {{str("objects"), str("v1")}, {str("angle"), 1}, {str("about"), xy(0, 3e9)}}},
            {"transform.scale", {{str("objects"), str("v1")}, {str("x"), 0}}},
            {"transform.scale", {{str("objects"), str("v1")}, {str("x"), -1}}},
            {"transform.scale", {{str("objects"), str("v2 v1")}, {str("x"), 1e-7}}},
            {"transform.move", {{str("objects"), str("v3")}, {str("by"), xy(1, 0)}}},
            {"transform.skew", {{str("objects"), str("v1")}, {str("x"), 45}, {str("y"), 45}}},
            {"transform.skew", {{str("objects"), str("v1")}, {str("x"), 86}}},
            {"transform.align", {{str("objects"), str("v1")}, {str("edge"), str("middle")}}},
            {"transform.distribute", {{str("objects"), str("v1 v6 v7")}, {str("axis"), str("x")}}},
        };
        const QStringList codes{str("locked"),      str("out_of_range"), str("not_found"),
                                str("missing_argument"), str("out_of_range"), str("out_of_range"),
                                str("out_of_range"), str("out_of_range"), str("degenerate"),
                                str("not_top_level"),  str("degenerate"),   str("out_of_range"),
                                str("invalid_choice"), str("locked")};
        QStringList got;
        for (const auto& [name, args] : refused) {
            const auto reply = run(name, args);
            got << code(reply);
            QVERIFY2(sameContent(session.project(), before), name);
            QCOMPARE(session.history().versions.size(), std::size_t{1});
        }
        QCOMPARE(got, codes);
    }

    // An import can bring contours too small to tell from a point. They may still move
    // and turn with the rest; only a contour that becomes a point is refused.
    // From B's review: every step is invertible, but the stored matrix of a live
    // shape becomes singular. Text is live; so is one inside a group.
    void liveMatrixStaysInvertible() {
        Project p = sample();
        auto l1 = std::make_shared<Layer>(*p.sheets[0]->layers[0]);
        l1->objects.push_back(group(str("v8"), {textObject(str("v9"))}));
        auto s1 = std::make_shared<Sheet>(*p.sheets[0]);
        s1->layers[0] = l1;
        p.sheets[0] = s1;
        p.next.object = 10;
        Session session(registry(), p);
        const Run run{session};
        for (const char* id : {"v5", "v8"}) {
            QVERIFY(run("transform.rotate",
                        {{str("objects"), str(id)}, {str("angle"), 45}, {str("about"), xy(0, 0)}}));
            const QJsonObject squeeze{{str("objects"), str(id)},
                                      {str("x"), 1e-10},
                                      {str("y"), 1},
                                      {str("about"), xy(0, 0)}};
            QVERIFY(run("transform.scale", squeeze));
            const ProjectPtr before = session.version();
            const auto refused = run("transform.scale", squeeze);
            QVERIFY(!refused);
            QCOMPARE(refused.error().code, str("degenerate"));
            QCOMPARE(session.version(), before);
        }
        const Transform matrix = pathOf(object(session, "v9")).matrix;
        QVERIFY(matrix.inverse());
    }

    // From B's re-review: an imported matrix may be invertible but too badly
    // conditioned for inverse(). A rotation rounded its two columns to the same
    // values, so the determinant became 0.
    void importedMatrixStaysRegular() {
        if (!hobel::test::roundsToNearest())
            QSKIP("About what is lost by rounding to the nearest number.");
        Project p = test::emptyProject();
        auto shape = std::make_shared<Object>(*test::square(str("v1"), 0, 0, 10));
        auto& path = std::get<Path>(shape->content);
        path.live = RectangleShape{0, 0, 10, 10, 0};
        path.matrix = {1, 0, 1, 0x1p-60, 0, 0};
        path.contours.front() = path.contours.front().transformed(path.matrix);
        QVERIFY(!path.matrix.inverse() && path.matrix.determinant() != 0.0);
        QVERIFY(insertObject(p, str("l1"), 0, shape));
        p.next.object = 2;
        QVERIFY(problems(p).empty());
        Session session(registry(), p);
        const Run run{session};
        QVERIFY(run("transform.move", {{str("objects"), str("v1")}, {str("by"), xy(1, 2)}}));
        const ProjectPtr before = session.version();
        const auto refused =
            run("transform.rotate",
                {{str("objects"), str("v1")}, {str("angle"), 45}, {str("about"), xy(0, 0)}});
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, str("degenerate"));
        QCOMPARE(session.version(), before);
        QVERIFY(pathOf(object(session, "v1")).matrix.determinant() != 0.0);
    }

    // Cubics made for a small shape are too coarse for a large one.
    void roundPartsAreMadeAgain() {
        Session session(registry(), test::emptyProject());
        const Run run{session};
        QVERIFY(
            run("draw.ellipse",
                {{str("on"), str("l1")}, {str("centre"), xy(3, 4)}, {str("radii"), xy(1, 1.5)}}));
        QVERIFY(run("draw.rectangle", {{str("on"), str("l1")},
                                       {str("corner"), xy(0, 0)},
                                       {str("size"), xy(4, 2)},
                                       {str("radius"), 1}}));
        const auto scale = [&](const char* id, double x, double y) {
            return bool(run("transform.scale", {{str("objects"), str(id)},
                                                {str("x"), x},
                                                {str("y"), y},
                                                {str("about"), xy(0, 0)}}));
        };
        QVERIFY(scale("v1", 1000, 1000));
        QVERIFY(same(contourOf(session, "v1"),
                     *geom::ellipseOutline({3, 4}, 1, 1.5, Transform::scaling(1000, 1000))));
        QVERIFY(contourOf(session, "v1").segments().size() > 4);

        // The corners become quarter ellipses, then large ones.
        QVERIFY(scale("v2", 1, 0.5));
        const auto small = contourOf(session, "v2").segments().size();
        QVERIFY(scale("v2", 1000, 1000));
        QVERIFY(contourOf(session, "v2").segments().size() > small);
        // The lower right corner: radii 1000 and 500 about (3000, 500).
        int checked = 0;
        for (const Segment& s : contourOf(session, "v2").segments())
            for (int i = 0; i <= 16; ++i) {
                const Vec2 p = s.pointAt(i / 16.0) - Vec2{3000, 500};
                if (p.x < 0 || p.y > 0)
                    continue;
                ++checked;
                QVERIFY(std::abs(std::hypot(p.x / 1000, p.y / 500) - 1) * 1000 <=
                        geom::tol::kCurve + geom::tol::kSamePoint);
            }
        QVERIFY(checked > 32);
        // Round again, so arcs again.
        QVERIFY(scale("v2", 1, 2));
        QVERIFY(kinds(contourOf(session, "v2")).contains(str("A")));
        QVERIFY(!kinds(contourOf(session, "v2")).contains(str("C")));
    }

    // The stored outline is what counts, also where the parameters make another.
    void foreignOutlinesAreMapped() {
        const Contour drawn = *geom::ellipseOutline({0, 0}, 2, 1);
        std::vector<Segment> turned(drawn.segments().begin(), drawn.segments().end());
        std::rotate(turned.begin(), turned.begin() + 1, turned.end());
        const Contour other = *Contour::fromSegments(turned, true);
        for (const bool unknown : {false, true}) {
            Path path;
            path.contours.push_back(unknown ? drawn : other);
            path.live = EllipseShape{0, 0, 2, 1};
            if (unknown)
                path.unknownParams = {{str("taper"), "0.5"}};
            const Contour before = path.contours.front();
            Project p = test::emptyProject();
            insertObject(p, str("l1"), 0,
                         std::make_shared<const Object>(Object{str("v1"), std::move(path), {}}));
            p.next.object = 2;
            Session session(registry(), p);
            const Run run{session};
            QVERIFY(run("transform.scale",
                        {{str("objects"), str("v1")}, {str("x"), 100}, {str("about"), xy(0, 0)}}));
            QVERIFY(
                same(contourOf(session, "v1"), before.transformed(Transform::scaling(100, 100))));
            QCOMPARE(pathOf(object(session, "v1")).matrix, Transform::scaling(100, 100));
        }
    }

    // Far from the origin the places a coordinate can take are too coarse for the
    // smallest pieces, though the whole contour is still far from a point.
    void piecesAreNotRoundedAway() {
        if (!hobel::test::roundsToNearest())
            QSKIP("About what is lost by rounding to the nearest number.");
        Project p = test::emptyProject();
        Path path;
        path.contours.push_back(*Contour::fromSegments(
            {Segment::line({0, 0}, {5, 0}), Segment::line({5, 0}, {5, 1e-9})}, false));
        insertObject(p, str("l1"), 0,
                     std::make_shared<const Object>(Object{str("v1"), std::move(path), {}}));
        p.next.object = 2;
        Session session(registry(), p);
        const Run run{session};
        QVERIFY(run("transform.move", {{str("objects"), str("v1")}, {str("by"), xy(10, 10)}}));
        const ProjectPtr before = session.version();
        const auto refused =
            run("transform.move", {{str("objects"), str("v1")}, {str("by"), xy(5e8, 5e8)}});
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, str("degenerate"));
        QCOMPARE(session.version(), before);
    }

    void pointsMayStayPoints() {
        Project p = test::emptyProject();
        Path path;
        path.contours.push_back(
            *Contour::fromSegments({Segment::line({5, 5}, {5, 5 + 1e-7})}, false));
        insertObject(p, str("l1"), 0,
                     std::make_shared<const Object>(Object{str("v1"), std::move(path), {}}));
        p.next.object = 2;
        Session session(registry(), p);
        const Run run{session};
        QVERIFY(run("transform.move", {{str("objects"), str("v1")}, {str("by"), xy(1, 0)}}));
        QVERIFY(run("transform.rotate", {{str("objects"), str("v1")}, {str("angle"), 90}}));
        QVERIFY(run("transform.scale", {{str("objects"), str("v1")}, {str("x"), 0.5}}));
        QCOMPARE(session.history().versions.size(), std::size_t{4});
        QVERIFY(near(contourOf(session, "v1").start(), {6, 5}));
    }

    void dryRunUndoAndBatch() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        QVERIFY(run("transform.rotate", {{str("objects"), str("v1 v2")},
                                         {str("angle"), 30},
                                         {str("dry_run"), true}}));
        QVERIFY(sameContent(session.project(), before));

        const auto batch =
            run("project.batch",
                {{str("steps"),
                  QJsonArray{QJsonObject{{str("name"), str("transform.move")},
                                         {str("args"), QJsonObject{{str("objects"), str("v1")},
                                                                   {str("by"), xy(5, 0)}}}},
                             QJsonObject{{str("name"), str("transform.mirror")},
                                         {str("args"), QJsonObject{{str("objects"), str("v1 v7")},
                                                                   {str("about"), xy(0, 0)}}}}}}});
        QVERIFY(batch);
        QCOMPARE(corners(contourOf(session, "v1")).front(), (Vec2{-5, 0}));
        QCOMPARE(corners(contourOf(session, "v7")).front(), (Vec2{0, 0}));
        QCOMPARE(corners(contourOf(session, "v7"))[1], (Vec2{-1, 0}));
        QCOMPARE(session.history().versions.size(), std::size_t{2});
        const Project after = session.project();

        QVERIFY(run("project.undo"));
        QVERIFY(sameContent(session.project(), before));
        QVERIFY(run("project.redo"));
        QVERIFY(sameContent(session.project(), after));

        // A batch whose second step is refused leaves nothing of the first.
        QVERIFY(!run("project.batch",
                     {{str("steps"),
                       QJsonArray{QJsonObject{{str("name"), str("transform.move")},
                                              {str("args"), QJsonObject{{str("objects"), str("v1")},
                                                                        {str("by"), xy(5, 0)}}}},
                                  QJsonObject{{str("name"), str("transform.move")},
                                              {str("args"), QJsonObject{{str("objects"), str("v6")},
                                                                        {str("by"), xy(1, 0)}}}}}}}));
        QVERIFY(sameContent(session.project(), after));
    }

    void unknownKinds() {
        const auto stored = [](const char* id, bool hasMatrix) {
            Path path = pathOf(*square(str(id), 30, 0));
            path.live = UnknownShape{
                str("spiral"), {{str("b"), "1.0"}, {str("matrix"), "[2,0,0,2,0,0]"}}, hasMatrix};
            if (hasMatrix)
                path.matrix = {2, 0, 0, 2, 0, 0};
            return std::make_shared<const Object>(Object{str(id), std::move(path), {}});
        };
        Project p = sample();
        auto l = std::make_shared<Layer>(*p.sheets[0]->layers[0]);
        l->objects.push_back(stored("v8", true));
        l->objects.push_back(group(str("v9"), {square(str("v10"), 0, 0), stored("v11", false)}));
        l->objects.push_back(stored("v12", false));
        QVERIFY(replaceLayer(p, l));
        p.next.object = 13;
        Session session(registry(), p);
        const Run run{session};

        QVERIFY(run("transform.move", {{str("objects"), str("v8")}, {str("by"), xy(5, 1)}}));
        QVERIFY(run("transform.rotate",
                    {{str("objects"), str("v8")}, {str("angle"), 90}, {str("about"), xy(0, 0)}}));
        const Path& moved = pathOf(object(session, "v8"));
        QCOMPARE(corners(moved.contours.front()).front(), (Vec2{-1, 35}));
        QVERIFY((moved.matrix == Transform{0, 2, -2, 0, -1, 5}));
        // The writer puts Path::matrix in the place of the member.
        QVERIFY(moved.live == pathOf(*stored("v8", true)).live);

        // Without a matrix every transform is refused, also from the group above it.
        const Project before = session.project();
        const std::pair<const char*, const char*> refused[] = {
            {"v12", "v12"}, {"v9", "v11"}, {"v1 v12", "v12"}, {"v1 v9", "v11"}};
        for (const auto& [target, culprit] : refused) {
            const QJsonObject args{{str("objects"), str(target)}};
            const auto with = [&](const char* name, const QJsonValue& value) {
                QJsonObject more = args;
                more.insert(str(name), value);
                return more;
            };
            for (const auto& reply :
                 {run("transform.move", with("by", xy(1, 0))), run("transform.scale", with("x", 2)),
                  run("transform.rotate", with("angle", 90)), run("transform.mirror", args)}) {
                QCOMPARE(code(reply), str("unknown_kind"));
                QVERIFY(reply.error().message.contains(str(culprit)));
                QVERIFY(reply.error().hint.contains(str("arrange.convert-to-path")));
            }
        }
        QVERIFY(sameContent(session.project(), before));

        // The hint works for both, the one inside the group included.
        QVERIFY(run("arrange.convert-to-path", {{str("objects"), str("v9 v12")}}));
        QVERIFY(run("transform.move", {{str("objects"), str("v9 v12")}, {str("by"), xy(1, 0)}}));
    }
};

HOBEL_TEST_MAIN(TestDocTransform)
#include "tst_doc_transform.moc"
