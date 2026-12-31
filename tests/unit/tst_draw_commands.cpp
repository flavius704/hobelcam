// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <numbers>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Segment;
using geom::Vec2;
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
        if (!added)
            qFatal("The commands do not follow the registry rules: %s",
                   qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1 with l1 (active, holding v1) and l2 (locked); s2 with l3.
Project sample() {
    Project p;
    p.name = str("Sample");
    p.defaultSize = {300.0, 200.0};
    p.next = {3, 4, 2};
    auto l2 = std::make_shared<Layer>(*layer(str("l2"), str("Locked")));
    l2->locked = true;
    p.sheets.push_back(sheet(str("s1"), str("Front"),
                             {layer(str("l1"), str("Cut"), {square(str("v1"), 0, 0)}), l2}));
    p.sheets.push_back(sheet(str("s2"), str("Back"), {layer(str("l3"), str("Cut"))}));
    return p;
}

QJsonArray xy(double x, double y) {
    return QJsonArray{x, y};
}

QJsonArray pointsOf(std::initializer_list<Vec2> points) {
    QJsonArray all;
    for (Vec2 p : points)
        all.append(xy(p.x, p.y));
    return all;
}

QString resultProblem(const QString& name, const QJsonObject& value) {
    Command asArguments = *registry().find(name);
    asArguments.arguments = asArguments.results;
    const auto checked = checkArguments(asArguments, value);
    return checked ? QString() : name + str(": ") + checked.error().message;
}

// Runs a call and checks its result against the declaration and the project against
// problems().
struct Run {
    Session& session;
    Result<Reply> operator()(const char* name, const QJsonObject& args = {}) const {
        auto reply = session.run(str(name), args, Author::Mcp);
        if (reply) {
            const QString problem = resultProblem(str(name), reply.value().value);
            QTest::qVerify(problem.isEmpty(), "result matches declaration", qPrintable(problem),
                           __FILE__, __LINE__);
            const QString unsound = problems(session.project()).join(u'\n');
            QTest::qVerify(unsound.isEmpty(), "problems() is empty", qPrintable(unsound), __FILE__,
                           __LINE__);
        }
        return reply;
    }
};

// The object a successful draw made, which must be the top one of its layer.
const Object* drawn(const Session& session, const Result<Reply>& reply, const char* layerId) {
    if (!reply)
        return nullptr;
    const Id id = reply.value().value.value(QStringLiteral("id")).toString();
    const auto place = findObject(session.project(), id);
    if (!place || place->layer->id != str(layerId) || place->layer->objects.back()->id != id)
        return nullptr;
    return place->object.get();
}

const Path& pathOf(const Object* object) {
    return std::get<Path>(object->content);
}

const Contour& contourOf(const Object* object) {
    return pathOf(object).contours.front();
}

bool same(const Contour& a, const Contour& b) {
    return a == b;
}

QStringList kinds(const Contour& c) {
    QStringList all;
    for (const Segment& s : c.segments())
        all << (s.kind() == Segment::Kind::Line  ? str("L")
                : s.kind() == Segment::Kind::Arc ? str("A")
                                                 : str("C"));
    return all;
}

} // namespace

class TestDrawCommands : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        QStringList names;
        for (const Command* c : registry().all())
            if (c->name.startsWith(str("draw."))) {
                names << c->name;
                QCOMPARE(declarationProblems(*c).join(u'\n'), QString());
                QCOMPARE(c->effect, Command::Effect::Modifies);
                QVERIFY(c->allowedInBatch);
                QVERIFY(c->arguments.front().name == str("on") && c->arguments.front().required);
                QCOMPARE(c->results.size(), std::size_t{1});
            }
        Registry twice = registry();
        QCOMPARE(code(addDrawCommands(twice)), str("bad_declaration"));
        QCOMPARE(names.join(u' '), str("draw.arc draw.circle draw.curve draw.ellipse draw.line "
                                       "draw.polygon draw.polyline draw.rectangle draw.star"));
    }

    void target() {
        Session session(registry(), sample());
        const Run run{session};
        const QJsonObject line{{str("from"), xy(0, 0)}, {str("to"), xy(10, 0)}};
        auto onSheet = line;
        onSheet[str("on")] = str("s1");
        const auto a = run("draw.line", onSheet);
        QVERIFY(drawn(session, a, "l1"));
        QCOMPARE(a.value().value, (QJsonObject{{str("id"), str("v2")}}));
        QCOMPARE(a.value().changes.created, std::vector<Id>{str("v2")});
        QCOMPARE(a.value().changes.deleted, std::vector<Id>{});

        auto onLayer = line;
        onLayer[str("on")] = str("l3");
        QVERIFY(drawn(session, run("draw.line", onLayer), "l3"));

        // The active layer at the time of the call.
        QVERIFY(run("layer.add", {{str("sheet"), str("s1")}}));
        QVERIFY(run("layer.set-active", {{str("id"), str("l4")}}));
        QVERIFY(drawn(session, run("draw.line", onSheet), "l4"));

        for (const char* refused : {"s9", "l9", "v1"}) {
            auto args = line;
            args[str("on")] = str(refused);
            const auto reply = run("draw.line", args);
            QCOMPARE(code(reply), str("not_found"));
            QCOMPARE(reply.error().argument, str("on"));
        }
        auto locked = line;
        locked[str("on")] = str("l2");
        QCOMPARE(code(run("draw.line", locked)), str("locked"));
        QVERIFY(run("layer.set-active", {{str("id"), str("l2")}}));
        QCOMPARE(code(run("draw.line", onSheet)), str("locked"));
        QCOMPARE(code(run("draw.line", line)), str("missing_argument"));
    }

    void line() {
        Session session(registry(), sample());
        const Run run{session};
        const auto reply = run(
            "draw.line", {{str("on"), str("l1")}, {str("from"), xy(1, 2)}, {str("to"), xy(-3, 5)}});
        const Object* o = drawn(session, reply, "l1");
        QVERIFY(o);
        QVERIFY(same(contourOf(o), *geom::ContourBuilder({1, 2}).lineTo({-3, 5}).open()));
        QVERIFY(std::holds_alternative<std::monostate>(pathOf(o).live));
        QCOMPARE(pathOf(o).contours.size(), std::size_t{1});
        QCOMPARE(code(run("draw.line", {{str("on"), str("l1")},
                                        {str("from"), xy(1, 2)},
                                        {str("to"), xy(1 + 0.6 * geom::tol::kSamePoint,
                                                       2 + 0.6 * geom::tol::kSamePoint)}})),
                 str("degenerate"));
        QCOMPARE(code(run("draw.line", {{str("on"), str("l1")},
                                        {str("from"), xy(1, 2)},
                                        {str("to"), xy(1, 2.00001)}})),
                 str("accepted"));
        QCOMPARE(
            code(run("draw.line",
                     {{str("on"), str("l1")}, {str("from"), xy(1, 2)}, {str("to"), xy(1.1e9, 2)}})),
            str("out_of_range"));
        const auto farFrom = run(
            "draw.line",
            {{str("on"), str("l1")}, {str("from"), xy(0, -1.0000001e9)}, {str("to"), xy(1, 2)}});
        QCOMPARE(code(farFrom), str("out_of_range"));
        QCOMPARE(farFrom.error().argument, str("from"));
        QCOMPARE(code(run("draw.line", {{str("on"), str("l1")},
                                        {str("from"), xy(-1e9, 1e9)},
                                        {str("to"), xy(1e9, -1e9)}})),
                 str("accepted"));
    }

    void polyline() {
        Session session(registry(), sample());
        const Run run{session};
        const auto draw = [&](QJsonArray points, bool closed) {
            return run("draw.polyline",
                       {{str("on"), str("l1")}, {str("points"), points}, {str("closed"), closed}});
        };
        const QJsonArray zigzag = pointsOf({{0, 0}, {10, 0}, {10, 10}, {20, 10}});
        const Object* open = drawn(session, draw(zigzag, false), "l1");
        QVERIFY(open);
        QVERIFY(!contourOf(open).closed());
        QCOMPARE(kinds(contourOf(open)).join(QString()), str("LLL"));
        QCOMPARE(contourOf(open).end(), (Vec2{20, 10}));

        const Object* closed = drawn(session, draw(zigzag, true), "l1");
        QVERIFY(closed && contourOf(closed).closed());
        QCOMPARE(kinds(contourOf(closed)).join(QString()), str("LLLL"));

        // A last point on the first only repeats it.
        const QJsonArray triangle = pointsOf({{0, 0}, {10, 0}, {0, 10}, {0, 1e-7}});
        const Object* t = drawn(session, draw(triangle, true), "l1");
        QVERIFY(t);
        QVERIFY(same(contourOf(t),
                     *geom::ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({0, 10}).close()));
        // Open, it is an ordinary point.
        QCOMPARE(kinds(contourOf(drawn(session, draw(triangle, false), "l1"))).size(), 3);
        // Two points make a closed path of one line forth and one back: refused.
        QCOMPARE(code(draw(pointsOf({{0, 0}, {5, 0}}), true)), str("degenerate"));
        QCOMPARE(code(draw(pointsOf({{0, 0}, {5, 0}, {0, 0}}), true)), str("degenerate"));
        // From B's review: dropping the closing point hid the repeat before it, and
        // A, B, A, B repeats nothing next to each other but has two points only.
        QCOMPARE(code(draw(pointsOf({{0, 0}, {1, 1}, {0, 0}, {0, 0}}), true)), str("degenerate"));
        QCOMPARE(code(draw(pointsOf({{0, 0}, {1, 1}, {0, 0}, {1, 1}}), true)), str("degenerate"));
        QCOMPARE(code(draw(pointsOf({{0, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 0}}), true)),
                 str("degenerate"));
        QCOMPARE(code(draw(pointsOf({{0, 0}, {5, 0}, {0, 5}, {0, 0}, {0, 1e-7}}), true)),
                 str("degenerate"));
        // A third point anywhere is enough, and a figure of eight of zero area is a shape.
        QVERIFY(
            drawn(session, draw(pointsOf({{0, 0}, {1, 1}, {0, 0}, {1, 1}, {2, 0}}), true), "l1"));
        const Object* bowtie =
            drawn(session, draw(pointsOf({{0, 0}, {1, 1}, {1, 0}, {0, 1}}), true), "l1");
        QVERIFY(bowtie);
        QCOMPARE(contourOf(bowtie).signedArea(), 0.0);
        QCOMPARE(code(draw(pointsOf({{0, 0}, {5, 0}}), false)), str("accepted"));
        QCOMPARE(code(draw(pointsOf({{0, 0}, {5, 0}, {5, 0}, {5, 5}}), false)), str("degenerate"));
        QCOMPARE(code(draw(pointsOf({{0, 0}}), false)), str("out_of_range"));
        // Open unless asked.
        const Object* plain = drawn(
            session, run("draw.polyline", {{str("on"), str("l1")}, {str("points"), zigzag}}), "l1");
        QVERIFY(plain && !contourOf(plain).closed());
        QCOMPARE(code(draw(QJsonArray{xy(0, 0), xy(1, 0), QJsonArray{1}}, false)),
                 str("wrong_type"));
        const auto beyond = draw(pointsOf({{0, 0}, {5, -2e9}}), false);
        QCOMPARE(code(beyond), str("out_of_range"));
        QCOMPARE(beyond.error().argument, str("points"));
    }

    void curve() {
        Session session(registry(), sample());
        const Run run{session};
        const auto draw = [&](QJsonArray points, bool closed) {
            return run("draw.curve",
                       {{str("on"), str("l1")}, {str("points"), points}, {str("closed"), closed}});
        };
        const QJsonArray wave =
            pointsOf({{0, 0}, {1, 2}, {3, 2}, {4, 0}, {5, -2}, {7, -2}, {8, 0}});
        const Object* open = drawn(session, draw(wave, false), "l1");
        QVERIFY(open);
        QVERIFY(same(contourOf(open), *geom::ContourBuilder({0, 0})
                                           .cubicTo({1, 2}, {3, 2}, {4, 0})
                                           .cubicTo({5, -2}, {7, -2}, {8, 0})
                                           .open()));
        const Object* plain = drawn(
            session, run("draw.curve", {{str("on"), str("l1")}, {str("points"), wave}}), "l1");
        QVERIFY(plain && !contourOf(plain).closed());
        // Closed: a line back from the end.
        const Object* closed = drawn(session, draw(wave, true), "l1");
        QVERIFY(closed && contourOf(closed).closed());
        QCOMPARE(kinds(contourOf(closed)).join(QString()), str("CCL"));
        // Closed with the end near the start: ends exactly there.
        const QJsonArray drop = pointsOf({{0, 0}, {5, 5}, {-5, 5}, {1e-7, 0}});
        const Object* d = drawn(session, draw(drop, true), "l1");
        QVERIFY(d);
        QCOMPARE(kinds(contourOf(d)).join(QString()), str("C"));
        QCOMPARE(contourOf(d).end(), (Vec2{0, 0}));
        QVERIFY(contourOf(d).closed());
        QCOMPARE(contourOf(drawn(session, draw(drop, false), "l1")).end(), (Vec2{1e-7, 0}));

        QCOMPARE(code(draw(pointsOf({{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 4}}), false)),
                 str("invalid_format"));
        QCOMPARE(code(draw(pointsOf({{0, 0}, {1, 1}, {2, 2}}), false)), str("out_of_range"));
        QCOMPARE(
            code(draw(pointsOf({{0, 0}, {1, 1}, {2, 2}, {3, 3}, {3, 3}, {3, 3}, {3, 3}}), false)),
            str("degenerate"));
        // Control points away from a piece's ends make it a loop, not a point.
        QCOMPARE(code(draw(pointsOf({{0, 0}, {1, 1}, {-1, 1}, {0, 0}}), false)), str("accepted"));
        // Points may lie beyond the limit only if the curve stays inside it.
        QCOMPARE(code(draw(pointsOf({{0, 0}, {0, 1e9}, {1, 1e9}, {1, 0}}), false)),
                 str("accepted"));
        // Control points are stored, so they have to be in range even when the curve
        // is not near them.
        const auto farControl = draw(pointsOf({{0, 0}, {0, 1.5e9}, {1, -1.5e9}, {1, 0}}), false);
        QCOMPARE(code(farControl), str("out_of_range"));
        QCOMPARE(farControl.error().argument, str("points"));
    }

    void rectangle() {
        Session session(registry(), sample());
        const Run run{session};
        const auto draw = [&](QJsonObject args) {
            args[str("on")] = str("s2");
            return run("draw.rectangle", args);
        };
        const Object* sharp =
            drawn(session, draw({{str("corner"), xy(5, 6)}, {str("size"), xy(40, 30)}}), "l3");
        QVERIFY(sharp);
        QVERIFY(same(contourOf(sharp), *geom::rectangleOutline({5, 6}, 40, 30, 0)));
        QCOMPARE(std::get<RectangleShape>(pathOf(sharp).live), (RectangleShape{5, 6, 40, 30, 0}));
        QCOMPARE(pathOf(sharp).matrix, geom::Transform{});

        const Object* round = drawn(
            session,
            draw({{str("corner"), xy(-5, 6)}, {str("size"), xy(40, 30)}, {str("radius"), 15}}),
            "l3");
        QVERIFY(round);
        QVERIFY(same(contourOf(round), *geom::rectangleOutline({-5, 6}, 40, 30, 15)));
        QCOMPARE(std::get<RectangleShape>(pathOf(round).live), (RectangleShape{-5, 6, 40, 30, 15}));

        const auto tooRound =
            draw({{str("corner"), xy(0, 0)}, {str("size"), xy(40, 30)}, {str("radius"), 15.001}});
        QCOMPARE(code(tooRound), str("out_of_range"));
        QCOMPARE(tooRound.error().argument, str("radius"));
        QCOMPARE(
            code(draw({{str("corner"), xy(0, 0)}, {str("size"), xy(40, 30)}, {str("radius"), -1}})),
            str("out_of_range"));
        QCOMPARE(code(draw({{str("corner"), xy(0, 0)}, {str("size"), xy(0, 30)}})),
                 str("out_of_range"));
        // At most half of 0.6 mm: 0.1 + 0.2 is that, though its last digit is another.
        const Object* half = drawn(session,
                                   draw({{str("corner"), xy(0, 0)},
                                         {str("size"), xy(40, 0.6)},
                                         {str("radius"), 0.1 + 0.2}}),
                                   "l3");
        QVERIFY(half);
        QCOMPARE(std::get<RectangleShape>(pathOf(half).live).radius, 0.3);
        // The size may pass the largest sheet; the corner then has to leave room.
        QCOMPARE(code(draw({{str("corner"), xy(0, 0)}, {str("size"), xy(2e6, 3)}})),
                 str("accepted"));
        QCOMPARE(draw({{str("corner"), xy(2e9, 0)}, {str("size"), xy(1, 1)}}).error().argument,
                 str("corner"));
        QCOMPARE(code(draw({{str("corner"), xy(0, 0)}, {str("size"), xy(1.5e9, 1)}})),
                 str("out_of_range"));
        const auto beyond = draw({{str("corner"), xy(9e8, 0)}, {str("size"), xy(2e8, 3)}});
        QCOMPARE(code(beyond), str("out_of_range"));
        QCOMPARE(beyond.error().argument, str("size"));
    }

    void circleAndEllipse() {
        Session session(registry(), sample());
        const Run run{session};
        const Object* c =
            drawn(session,
                  run("draw.circle",
                      {{str("on"), str("l1")}, {str("centre"), xy(10, 20)}, {str("radius"), 5}}),
                  "l1");
        QVERIFY(c);
        QCOMPARE(kinds(contourOf(c)).join(QString()), str("AA"));
        QVERIFY(same(contourOf(c), *geom::ellipseOutline({10, 20}, 5, 5)));
        QCOMPARE(std::get<EllipseShape>(pathOf(c).live), (EllipseShape{10, 20, 5, 5}));

        const Object* e = drawn(
            session,
            run("draw.ellipse",
                {{str("on"), str("l1")}, {str("centre"), xy(-10, 20)}, {str("radii"), xy(50, 20)}}),
            "l1");
        QVERIFY(e);
        QVERIFY(same(contourOf(e), *geom::ellipseOutline({-10, 20}, 50, 20)));
        QCOMPARE(std::get<EllipseShape>(pathOf(e).live), (EllipseShape{-10, 20, 50, 20}));
        QVERIFY(contourOf(e).signedArea() > 0);

        QCOMPARE(
            code(run("draw.circle",
                     {{str("on"), str("l1")}, {str("centre"), xy(10, 20)}, {str("radius"), 0}})),
            str("out_of_range"));
        for (const QJsonArray& centre :
             {xy(1e9 - 1, 0), xy(-1e9 + 1, 0), xy(0, 1e9 - 1), xy(0, -1e9 + 1)}) {
            const auto beyond =
                run("draw.circle",
                    {{str("on"), str("l1")}, {str("centre"), centre}, {str("radius"), 2}});
            QCOMPARE(code(beyond), str("out_of_range"));
            QCOMPARE(beyond.error().argument, str("radius"));
        }
        QCOMPARE(code(run("draw.ellipse", {{str("on"), str("l1")},
                                           {str("centre"), xy(0, 0)},
                                           {str("radii"), xy(1, -1)}})),
                 str("out_of_range"));
        QCOMPARE(code(run("draw.ellipse", {{str("on"), str("l1")},
                                           {str("centre"), xy(0, 0)},
                                           {str("radii"), xy(1e9, 1e8)}})),
                 str("accepted"));
    }

    void arc() {
        Session session(registry(), sample());
        const Run run{session};
        const auto draw = [&](double start, double sweep) {
            return run("draw.arc", {{str("on"), str("l1")},
                                    {str("centre"), xy(0, 0)},
                                    {str("radius"), 10},
                                    {str("start"), start},
                                    {str("sweep"), sweep}});
        };
        const Object* a = drawn(session, draw(90, -270), "l1");
        QVERIFY(a);
        QVERIFY(same(contourOf(a), *geom::arcPath({0, 0}, 10, 90, -270)));
        QVERIFY(std::holds_alternative<std::monostate>(pathOf(a).live));
        QCOMPARE(contourOf(a).start(), (Vec2{0, 10}));
        QCOMPARE(contourOf(a).end(), (Vec2{-10, 0}));
        QCOMPARE(code(run("draw.arc", {{str("on"), str("l1")},
                                       {str("centre"), xy(0, 0)},
                                       {str("radius"), 10},
                                       {str("sweep"), 45}})),
                 str("accepted"));
        for (double sweep : {0.0, 360.0, -360.0, 400.0}) {
            const auto refused = draw(0, sweep);
            QCOMPARE(code(refused), str("out_of_range"));
            QCOMPARE(refused.error().argument, str("sweep"));
        }
        QCOMPARE(code(draw(-361, 10)), str("out_of_range"));
        QCOMPARE(code(draw(0, 359.999)), str("accepted"));
    }

    void polygonAndStar() {
        Session session(registry(), sample());
        const Run run{session};
        const Object* p = drawn(session,
                                run("draw.polygon", {{str("on"), str("l1")},
                                                     {str("centre"), xy(3, 4)},
                                                     {str("radius"), 10},
                                                     {str("vertices"), 6}}),
                                "l1");
        QVERIFY(p);
        QVERIFY(same(contourOf(p), *geom::polygonOutline({3, 4}, 10, 6, 90)));
        QCOMPARE(std::get<PolygonShape>(pathOf(p).live), (PolygonShape{3, 4, 10, 6, 90}));
        QCOMPARE(contourOf(p).start(), (Vec2{3, 14}));

        const Object* s = drawn(session,
                                run("draw.star", {{str("on"), str("l1")},
                                                  {str("centre"), xy(3, 4)},
                                                  {str("outer"), 10},
                                                  {str("inner"), 4},
                                                  {str("angle"), 18}}),
                                "l1");
        QVERIFY(s);
        QVERIFY(same(contourOf(s), *geom::starOutline({3, 4}, 10, 4, 5, 18)));
        QCOMPARE(std::get<StarShape>(pathOf(s).live), (StarShape{3, 4, 10, 4, 5, 18}));

        const auto polygon = [&](int vertices) {
            return code(run("draw.polygon", {{str("on"), str("l1")},
                                             {str("centre"), xy(0, 0)},
                                             {str("radius"), 1},
                                             {str("vertices"), vertices}}));
        };
        QCOMPARE(polygon(2), str("out_of_range"));
        QCOMPARE(polygon(10001), str("out_of_range"));
        QCOMPARE(polygon(10000), str("accepted"));
        const auto star = [&](double inner, int tips) {
            return run("draw.star", {{str("on"), str("l1")},
                                     {str("centre"), xy(0, 0)},
                                     {str("outer"), 5},
                                     {str("inner"), inner},
                                     {str("tips"), tips}});
        };
        QCOMPARE(code(star(5, 5)), str("out_of_range"));
        QCOMPARE(star(6, 5).error().argument, str("inner"));
        QCOMPARE(code(star(0, 5)), str("out_of_range"));
        QCOMPARE(code(star(1, 2)), str("out_of_range"));
        QCOMPARE(code(star(4.999, 3)), str("accepted"));
    }

    void refusalsChangeNothing() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        const std::int64_t revision = session.revision();
        const QJsonObject on{{str("on"), str("l1")}};
        const auto with = [&](QJsonObject args) {
            for (auto it = on.begin(); it != on.end(); ++it)
                args.insert(it.key(), it.value());
            return args;
        };
        const std::vector<std::pair<const char*, QJsonObject>> refused = {
            {"draw.line", {{str("on"), str("l2")}, {str("from"), xy(0, 0)}, {str("to"), xy(1, 0)}}},
            {"draw.line", with({{str("from"), xy(0, 0)}, {str("to"), xy(0, 0)}})},
            {"draw.polyline", with({{str("points"), pointsOf({{0, 0}, {0, 0}})}})},
            {"draw.curve",
             with({{str("points"), pointsOf({{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}})}})},
            {"draw.rectangle",
             with({{str("corner"), xy(0, 0)}, {str("size"), xy(2, 2)}, {str("radius"), 1.5}})},
            {"draw.rectangle", with({{str("corner"), xy(1e9, 0)}, {str("size"), xy(2, 2)}})},
            {"draw.circle", with({{str("centre"), xy(0, 1e9)}, {str("radius"), 1}})},
            {"draw.ellipse",
             {{str("on"), str("s9")}, {str("centre"), xy(0, 0)}, {str("radii"), xy(1, 2)}}},
            {"draw.arc", with({{str("centre"), xy(0, 0)}, {str("radius"), 1}, {str("sweep"), 0}})},
            {"draw.polygon",
             with({{str("centre"), xy(0, 0)}, {str("radius"), 1}, {str("vertices"), 2}})},
            {"draw.star", with({{str("centre"), xy(0, 0)}, {str("outer"), 1}, {str("inner"), 1}})},
            {"project.batch",
             {{str("steps"), QJsonArray{QJsonObject{{str("name"), str("draw.circle")},
                                                    {str("args"), with({{str("centre"), xy(0, 0)},
                                                                        {str("radius"), 1}})}},
                                        QJsonObject{{str("name"), str("draw.star")},
                                                    {str("args"), with({{str("centre"), xy(0, 0)},
                                                                        {str("outer"), 1},
                                                                        {str("inner"), 2}})}}}}}},
        };
        for (const auto& [name, args] : refused) {
            const auto reply = run(name, args);
            QVERIFY2(!reply, name);
            QVERIFY2(sameContent(session.project(), before), name);
            QCOMPARE(session.revision(), revision);
            QVERIFY(!session.lastCommit());
        }
        // A refusal does not use up an id.
        const auto drawnNext =
            run("draw.line", with({{str("from"), xy(0, 0)}, {str("to"), xy(1, 0)}}));
        QCOMPARE(drawnNext.value().value.value(QStringLiteral("id")).toString(), str("v2"));
    }

    // A project past the limits could be saved, but not opened again.
    void nothingGoesPastTheLimits_data() {
        QTest::addColumn<qint64>("objects");
        QTest::addColumn<int>("sides");
        // Room is left for one object, or for four segments.
        QTest::newRow("objects") << qint64(kMostObjects - 1) << 1;
        QTest::newRow("segments") << qint64(kMostSegments / 2000 - 1) << 2000;
    }
    void nothingGoesPastTheLimits() {
        QFETCH(const qint64, objects);
        QFETCH(const int, sides);
        const auto zigzag = [](int lines) {
            geom::ContourBuilder line({0, 0});
            for (int i = 1; i <= lines; ++i)
                line.lineTo({double(i), double(i % 2)});
            Path path;
            path.contours.push_back(*line.open());
            return std::make_shared<const Object>(Object{str("v1"), std::move(path), {}});
        };
        // The same one many times takes little memory, and only its layer is to be left alone.
        std::vector<ObjectPtr> many(std::size_t(objects), zigzag(sides));
        if (sides > 1)
            many.push_back(zigzag(sides - 4));
        Project p = sample();
        p.sheets.push_back(sheet(str("s3"), str("Full"), {layer(str("l4"), str("Full"), many)}));
        p.sheets.erase(p.sheets.begin()); // with v1
        p.next = {4, 5, 2};
        Session session(registry(), std::move(p));
        // Not Run, as problems() finds the same id many times.
        const auto run = [&](const char* name, const QJsonObject& args) {
            return session.run(str(name), args, Author::Mcp);
        };
        const QJsonObject square{
            {str("on"), str("l3")}, {str("corner"), xy(0, 0)}, {str("size"), xy(2, 2)}};
        const QJsonObject line{
            {str("on"), str("l3")}, {str("from"), xy(0, 0)}, {str("to"), xy(1, 0)}};
        QCOMPARE(code(run("draw.rectangle", square)), str("accepted"));

        const ProjectPtr before = session.version();
        QCOMPARE(code(run("draw.line", line)), str("out_of_range"));
        QJsonObject dry = line;
        dry.insert(str("dry_run"), true);
        QCOMPARE(code(run("draw.line", dry)), str("out_of_range"));
        const QJsonArray steps{QJsonObject{{str("name"), str("draw.line")}, {str("args"), line}}};
        QCOMPARE(code(run("project.batch", {{str("steps"), steps}})), str("out_of_range"));
        QCOMPARE(session.version(), before);

        // What adds nothing goes on, and there is room again after it.
        QCOMPARE(code(run("layer.rename", {{str("id"), str("l3")}, {str("name"), str("Room")}})),
                 str("accepted"));
        QCOMPARE(code(run("project.undo", {})), str("accepted"));
        QCOMPARE(code(run("project.undo", {})), str("accepted"));
        QCOMPARE(code(run("draw.line", line)), str("accepted"));
    }

    // Written by somebody else it may be past them, and has to get less somehow.
    void tooLargeCanGetSmaller() {
        Project p = sample();
        const std::vector<ObjectPtr> many(std::size_t(kMostObjects) + 5, square(str("v9"), 0, 0));
        p.sheets.push_back(sheet(str("s3"), str("Full"), {layer(str("l4"), str("Full"), many)}));
        p.next = {4, 5, 10};
        Registry more = registry();
        QVERIFY(addTransformCommands(more) && addArrangeCommands(more));
        Session session(more, std::move(p));
        const auto run = [&](const char* name, const QJsonObject& args) {
            return session.run(str(name), args, Author::Mcp);
        };
        QCOMPARE(
            code(run("draw.line",
                     {{str("on"), str("l3")}, {str("from"), xy(0, 0)}, {str("to"), xy(1, 0)}})),
            str("out_of_range"));
        QCOMPARE(code(run("transform.move", {{str("objects"), str("v1")}, {str("by"), xy(1, 0)}})),
                 str("accepted"));
        QCOMPARE(code(run("arrange.delete", {{str("objects"), str("v1")}})), str("accepted"));
    }

    // From B's review: far from the origin these sizes are positive but smaller than
    // the spacing of numbers there, so the outline collapses when it is computed.
    void roundingCollapse() {
        if (qEnvironmentVariableIntValue("HOBEL_LAST_DIGITS") > 0)
            QSKIP("Holds only with sums rounded to the nearest, as every system does.");
        Session session(registry(), sample());
        const Run run{session};
        const QJsonArray far = xy(0x1p29, 0x1p29);
        const auto with = [&](QJsonObject args) {
            args.insert(str("on"), str("l1"));
            return args;
        };
        const std::vector<std::pair<const char*, QJsonObject>> collapsing = {
            {"draw.circle", with({{str("centre"), far}, {str("radius"), 0x1p-26}})},
            {"draw.rectangle", with({{str("corner"), far}, {str("size"), xy(0x1p-26, 1)}})},
            {"draw.arc", with({{str("centre"), far}, {str("radius"), 1}, {str("sweep"), 0x1p-26}})},
        };
        for (const auto& [name, args] : collapsing) {
            const auto reply = run(name, args);
            QVERIFY2(!reply, name);
            QCOMPARE(reply.error().code, str("degenerate"));
            QCOMPARE(session.revision(), 0);
        }
        // The same sizes near the origin are shapes, and no id was used up.
        const auto near =
            run("draw.circle", with({{str("centre"), xy(0, 0)}, {str("radius"), 0x1p-26}}));
        QVERIFY(near);
        QCOMPARE(near.value().value.value(QStringLiteral("id")).toString(), str("v2"));
    }

    void undoBatchAndDryRun() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        const QJsonObject circle{
            {str("on"), str("s1")}, {str("centre"), xy(0, 0)}, {str("radius"), 3}};
        auto dry = circle;
        dry[str("dry_run")] = true;
        const auto tried = run("draw.circle", dry);
        QVERIFY(tried);
        QVERIFY(sameContent(session.project(), before));

        const auto batch =
            run("project.batch",
                {{str("steps"),
                  QJsonArray{QJsonObject{{str("name"), str("draw.circle")}, {str("args"), circle}},
                             QJsonObject{{str("name"), str("draw.rectangle")},
                                         {str("args"), QJsonObject{{str("on"), str("l3")},
                                                                   {str("corner"), xy(0, 0)},
                                                                   {str("size"), xy(1, 1)}}}}}}});
        QVERIFY(batch);
        const Project after = session.project();
        QCOMPARE(findLayer(after, str("l1"))->layer->objects.size(), std::size_t{2});
        QCOMPARE(findLayer(after, str("l3"))->layer->objects.size(), std::size_t{1});
        QCOMPARE(session.history().versions.size(), std::size_t{2});

        const auto undone = run("project.undo");
        QVERIFY(undone);
        QCOMPARE(undone.value().value.value(QStringLiteral("step")).toString(),
                 str("project.batch"));
        // Ids are never given back.
        Project restored = before;
        restored.next = session.project().next;
        QVERIFY(sameContent(session.project(), restored));
        QVERIFY(run("project.redo"));
        QVERIFY(sameContent(session.project(), after));
    }
};

HOBEL_TEST_MAIN(TestDrawCommands)
#include "tst_draw_commands.moc"
