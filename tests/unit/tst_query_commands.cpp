// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <functional>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::doc;
using geom::Vec2;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) {
    return QString::fromUtf8(text);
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
            added = addQueryCommands(made);
        if (!added)
            qFatal("The commands do not follow the registry rules: %s",
                   qPrintable(added.error().message));
        return made;
    }();
    return r;
}

ObjectPtr shape(const char* id, Live live, std::optional<geom::Contour> outline) {
    Path path;
    path.contours.push_back(*outline);
    path.live = std::move(live);
    return std::make_shared<const Object>(Object{str(id), std::move(path), {}});
}

ObjectPtr line(const char* id, Vec2 from, Vec2 to) {
    Path path;
    path.contours.push_back(*geom::ContourBuilder(from).lineTo(to).open());
    return std::make_shared<const Object>(Object{str(id), std::move(path), {}});
}

// Two contours: a closed cubic drop and an open line.
ObjectPtr drop(const char* id) {
    Path path;
    path.contours.push_back(*geom::ContourBuilder({0, 0}).cubicTo({4, 0}, {4, 4}, {0, 4}).close());
    path.contours.push_back(*geom::ContourBuilder({10, 0}).lineTo({10, 3}).open());
    return std::make_shared<const Object>(Object{str(id), std::move(path), {}});
}

// s1 "Front": l1 "Cut" (v1 square 1 at 0,0; v2 circle r 3 at 10,10; v3 group of v4
// square 2 at 50,50 and v5 open line), l2 "Engrave" (v6 rectangle 20x5 at 0,30,
// radius 1). s2 "Back": l3 "Cut" (v7 drop: a cubic and a line), l4 "Mark" (v8 star,
// v9 open line).
Project sample() {
    Project p;
    p.name = str("Sample");
    p.defaultSize = {300.0, 200.0};
    p.next = {3, 5, 10};
    p.sheets.push_back(sheet(
        str("s1"), str("Front"),
        {layer(str("l1"), str("Cut"),
               {square(str("v1"), 0, 0),
                shape("v2", EllipseShape{10, 10, 3, 3}, geom::ellipseOutline({10, 10}, 3, 3)),
                group(str("v3"), {square(str("v4"), 50, 50, 2), line("v5", {50, 60}, {58, 60})})}),
         layer(str("l2"), str("Engrave"),
               {shape("v6", RectangleShape{0, 30, 20, 5, 1},
                      geom::rectangleOutline({0, 30}, 20, 5, 1))})}));
    p.sheets.push_back(sheet(
        str("s2"), str("Back"),
        {layer(str("l3"), str("Cut"), {drop("v7")}),
         layer(str("l4"), str("Mark"),
               {shape("v8", StarShape{0, 0, 5, 2, 5, 90}, geom::starOutline({0, 0}, 5, 2, 5, 90)),
                line("v9", {-1, -1}, {1, 1})})}));
    return p;
}

QString resultProblem(const QString& name, const QJsonObject& value) {
    Command asArguments = *registry().find(name);
    asArguments.arguments = asArguments.results;
    const auto checked = checkArguments(asArguments, value);
    return checked ? QString() : name + str(": ") + checked.error().message;
}

// Runs a read and checks that it matches its declaration and changes nothing.
struct Run {
    Session& session;
    Result<QJsonObject> operator()(const char* name, const QJsonObject& args = {}) const {
        const ProjectPtr before = session.version();
        const auto revision = session.revision();
        const auto steps = session.history().steps.size();
        auto reply = session.run(str(name), args, Author::Mcp);
        QTest::qVerify(session.version() == before && session.revision() == revision &&
                           session.history().steps.size() == steps,
                       "unchanged", "a query changed the session", __FILE__, __LINE__);
        if (!reply)
            return reply.error();
        QTest::qVerify(!reply.value().modifies, "read", "", __FILE__, __LINE__);
        const QString problem = resultProblem(str(name), reply.value().value);
        QTest::qVerify(problem.isEmpty(), "result matches declaration", qPrintable(problem),
                       __FILE__, __LINE__);
        return reply.value().value;
    }
};

QJsonObject objects(const char* selector, qint64 offset = -1, qint64 limit = -1) {
    QJsonObject args{{str("objects"), str(selector)}};
    if (offset >= 0)
        args.insert(str("offset"), offset);
    if (limit >= 0)
        args.insert(str("limit"), limit);
    return args;
}

QString joined(const QJsonArray& ids) {
    QStringList all;
    for (const QJsonValue& id : ids)
        all << id.toString();
    return all.join(u' ');
}

QJsonArray xy(double x, double y) {
    return {x, y};
}

bool near(double a, double b) {
    return std::abs(a - b) <= 1e-9 * std::max(1.0, std::abs(b));
}

// The edge of a circle is calculated, and its last digit is not the same on every computer.
QJsonObject withWholeBounds(QJsonObject bounds) {
    for (const QString& corner : {str("min"), str("max")}) {
        QJsonArray whole;
        for (const QJsonValue& value : bounds[corner].toArray()) {
            const double nearest = std::round(value.toDouble());
            whole.append(near(value.toDouble(), nearest) ? QJsonValue(nearest) : value);
        }
        bounds[corner] = whole;
    }
    return bounds;
}

} // namespace

class TestQueryCommands : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        QStringList names;
        for (const Command* command : registry().all())
            if (command->name.startsWith(str("query.")))
                names << command->name;
        names.sort();
        QCOMPARE(names.join(u' '), str("query.bounds query.children query.find query.get "
                                       "query.list query.measure query.segments"));
        for (const Command* command : registry().all())
            if (command->name.startsWith(str("query."))) {
                QVERIFY(command->effect == Command::Effect::Reads);
                QVERIFY(canBeStep(*command));
            }
        Registry twice;
        QVERIFY(addQueryCommands(twice));
        QCOMPARE(code(addQueryCommands(twice)), str("bad_declaration"));
    }

    void find() {
        Session session(registry(), sample());
        const Run run{session};
        const auto all = run("query.find", objects("all"));
        QVERIFY(all);
        QCOMPARE(joined(all.value()[str("ids")].toArray()), str("v1 v2 v3 v6 v7 v8 v9"));
        QCOMPARE(all.value()[str("total")].toInteger(), 7);
        QCOMPARE(all.value()[str("offset")].toInteger(), 0);
        QCOMPARE(joined(run("query.find", objects("v9 v1")).value()[str("ids")].toArray()),
                 str("v1 v9"));
        QCOMPARE(joined(run("query.find", objects("layer=Cut open")).value()[str("ids")].toArray()),
                 str("v3 v7"));
        const auto none = run("query.find", objects("kind=text"));
        QCOMPARE(none.value()[str("total")].toInteger(), 0);
        QVERIFY(none.value()[str("ids")].toArray().isEmpty());
    }

    void paging() {
        Session session(registry(), sample());
        const Run run{session};
        const auto page = [&](qint64 offset, qint64 limit) {
            return run("query.find", objects("all", offset, limit));
        };
        QCOMPARE(joined(page(0, 3).value()[str("ids")].toArray()), str("v1 v2 v3"));
        QCOMPARE(joined(page(3, 3).value()[str("ids")].toArray()), str("v6 v7 v8"));
        QCOMPARE(joined(page(6, 3).value()[str("ids")].toArray()), str("v9"));
        QCOMPARE(page(6, 3).value()[str("offset")].toInteger(), 6);
        QCOMPARE(page(6, 3).value()[str("total")].toInteger(), 7);
        QCOMPARE(joined(page(7, 3).value()[str("ids")].toArray()), str(""));
        QCOMPARE(joined(page(2, 1024).value()[str("ids")].toArray()), str("v3 v6 v7 v8 v9"));
        const auto late = page(8, 3);
        QCOMPARE(code(late), str("out_of_range"));
        QCOMPARE(late.error().argument, str("offset"));
        QVERIFY(!late.error().hint.isEmpty());
        QJsonObject negative = objects("all");
        negative.insert(str("offset"), -1);
        QCOMPARE(code(run("query.find", negative)), str("out_of_range"));
        QCOMPARE(code(page(0, 0)), str("out_of_range"));
        QCOMPARE(code(page(0, 1025)), str("out_of_range"));
        // An empty result has one empty page, at offset 0.
        QVERIFY(run("query.find", objects("kind=text", 0, 1)));
        QCOMPARE(code(run("query.find", objects("kind=text", 1, 1))), str("out_of_range"));
    }

    // Without offset and limit a page holds 1024 ids, the protocol's page size.
    void defaultPage() {
        Project p = sample();
        std::vector<ObjectPtr> many;
        for (int i = 0; i < 1500; ++i)
            many.push_back(square(QStringLiteral("v%1").arg(100 + i), i, 0));
        p.sheets.push_back(sheet(str("s3"), str("Many"), {layer(str("l9"), str("All"), many)}));
        p.next = {4, 10, 1600};
        Session session(registry(), p);
        const Run run{session};
        const auto first = run("query.find", objects("sheet=s3"));
        QCOMPARE(first.value()[str("total")].toInteger(), 1500);
        const QJsonArray ids = first.value()[str("ids")].toArray();
        QCOMPARE(ids.size(), 1024);
        QCOMPARE(ids.last().toString(), str("v1123"));
        QCOMPARE(run("query.list", objects("sheet=s3")).value()[str("objects")].toArray().size(),
                 1024);
        const auto rest = run("query.find", objects("sheet=s3", 1024));
        QCOMPARE(rest.value()[str("ids")].toArray().size(), 476);
    }

    // The parameters of a newer version are shown as they are, but for the matrix, which
    // follows the object.
    void unknownKind() {
        Project p = sample();
        Path path;
        path.contours.push_back(*geom::rectangleOutline({0, 0}, 4, 2, 0));
        path.live = UnknownShape{str("spiral"),
                                 {{str("turns"), "3.0"},
                                  {str("matrix"), "[1,0,0,1,0,0]"},
                                  {str("ends"), "[\"a\",null]"}},
                                 true};
        path.matrix = {1, 0, 0, 1, 5, 6};
        Path without = path;
        without.live = UnknownShape{str("text"), {{str("matrix"), "7"}}, false};
        auto l = std::make_shared<Layer>(*p.sheets[1]->layers[1]);
        // Known but for one number.
        Path round = path;
        round.live = EllipseShape{2, 1, 2, 2};
        round.unknownParams = {{str("bulge"), "1"}};
        l->objects.push_back(std::make_shared<const Object>(Object{str("v12"), round, {}}));
        l->objects.push_back(std::make_shared<const Object>(Object{str("v10"), path, {}}));
        l->objects.push_back(std::make_shared<const Object>(Object{str("v11"), without, {}}));
        auto s = std::make_shared<Sheet>(*p.sheets[1]);
        s->layers[1] = l;
        p.sheets[1] = s;
        p.next.object = 13;
        Session session(registry(), p);
        const Run run{session};
        const auto get = [&](const char* id) {
            return run("query.get", {{str("object"), str(id)}}).value()[str("object")].toObject();
        };
        const QJsonObject spiral = get("v10");
        QCOMPARE(spiral[str("kind")].toString(), str("unknown"));
        QCOMPARE(spiral[str("stored_kind")].toString(), str("spiral"));
        QCOMPARE(spiral[str("segments")].toInt(), 4);
        QCOMPARE(spiral[str("shape")].toObject(),
                 (QJsonObject{{str("turns"), 3},
                              {str("matrix"), QJsonArray{1, 0, 0, 1, 5, 6}},
                              {str("ends"), QJsonArray{str("a"), QJsonValue::Null}}}));
        const QJsonObject text = get("v11");
        QCOMPARE(text[str("kind")].toString(), str("text"));
        QCOMPARE(text[str("stored_kind")].toString(), str("text"));
        QCOMPARE(text[str("shape")].toObject(), (QJsonObject{{str("matrix"), 7}}));
        QCOMPARE(get("v12")[str("kind")].toString(), str("circle"));
        QCOMPARE(get("v12")[str("stored_kind")].toString(), str("ellipse"));
        QVERIFY(!get("v6").contains(str("stored_kind")));
        QCOMPARE(run("query.find", objects("kind=unknown")).value()[str("ids")].toArray(),
                 QJsonArray{str("v10")});
    }

    // The matrix is reported as [a,b,c,d,e,f]. A query does not check that the
    // contours agree with the parameters, so the outline here stays unturned.
    void matrix() {
        Project p = sample();
        Path path;
        path.contours.push_back(*geom::rectangleOutline({0, 0}, 4, 2, 0));
        path.live = RectangleShape{0, 0, 4, 2, 0};
        path.matrix = {0, 1, -1, 0, 5, 6};
        auto l = std::make_shared<Layer>(*p.sheets[1]->layers[1]);
        l->objects.push_back(std::make_shared<const Object>(Object{str("v10"), path, {}}));
        auto s = std::make_shared<Sheet>(*p.sheets[1]);
        s->layers[1] = l;
        p.sheets[1] = s;
        p.next.object = 11;
        Session session(registry(), p);
        const Run run{session};
        const QJsonObject shape = run("query.get", {{str("object"), str("v10")}})
                                      .value()[str("object")]
                                      .toObject()[str("shape")]
                                      .toObject();
        QCOMPARE(shape[str("matrix")].toArray(), (QJsonArray{0, 1, -1, 0, 5, 6}));
    }

    void selectorRefusals() {
        Session session(registry(), sample());
        const Run run{session};
        for (const auto& [selector, expected] :
             {std::pair{"", "invalid_format"}, std::pair{"kind=square", "invalid_format"},
              std::pair{"v99", "not_found"}, std::pair{"layer=Nope", "not_found"},
              std::pair{"v4", "not_top_level"}, std::pair{"selected", "no_gui"}})
            for (const char* name : {"query.find", "query.list", "query.measure", "query.bounds"}) {
                const auto refused = run(name, objects(selector));
                QCOMPARE(code(refused), str(expected));
                QCOMPARE(refused.error().argument, str("objects"));
            }
        QCOMPARE(code(run("query.find", {})), str("missing_argument"));
    }

    void selection() {
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(!session.selection());
        session.setSelection(std::vector<Id>{str("v9"), str("v2")});
        QCOMPARE(joined(run("query.find", objects("selected")).value()[str("ids")].toArray()),
                 str("v2 v9"));
        QCOMPARE(
            joined(run("query.find", objects("selected v1 open")).value()[str("ids")].toArray()),
            str("v9"));
        // Objects gone from the snapshot, or now inside a group, are left out. An id
        // written in the selector is still refused.
        session.setSelection(std::vector<Id>{str("v99"), str("v1"), str("v4")});
        QCOMPARE(joined(run("query.find", objects("selected")).value()[str("ids")].toArray()),
                 str("v1"));
        QCOMPARE(code(run("query.find", objects("selected v99"))), str("not_found"));
        session.setSelection(std::vector<Id>{str("v99")});
        QCOMPARE(joined(run("query.find", objects("selected")).value()[str("ids")].toArray()),
                 str(""));
        session.setSelection(std::vector<Id>{});
        QCOMPARE(joined(run("query.find", objects("selected")).value()[str("ids")].toArray()),
                 str(""));
        session.setSelection(std::nullopt);
        QCOMPARE(code(run("query.find", objects("selected"))), str("no_gui"));
        // The selection is not part of the document.
        QCOMPARE(session.revision(), 0);
        QVERIFY(!session.canUndo());
    }

    void list() {
        Session session(registry(), sample());
        const Run run{session};
        const auto listed = run("query.list", objects("all", 1, 3));
        QVERIFY(listed);
        const QJsonArray all = listed.value()[str("objects")].toArray();
        QCOMPARE(all.size(), 3);
        QCOMPARE(listed.value()[str("total")].toInteger(), 7);

        const QJsonObject circle = all[0].toObject();
        QCOMPARE(circle[str("id")].toString(), str("v2"));
        QCOMPARE(circle[str("sheet")].toString(), str("s1"));
        QCOMPARE(circle[str("layer")].toString(), str("l1"));
        QCOMPARE(circle[str("kind")].toString(), str("circle"));
        QCOMPARE(circle[str("closed")].toBool(), true);
        QCOMPARE(circle[str("contours")].toInteger(), 1);
        QCOMPARE(circle[str("segments")].toInteger(), 2);
        QCOMPARE(withWholeBounds(circle[str("bounds")].toObject()),
                 (QJsonObject{{str("min"), xy(7, 7)}, {str("max"), xy(13, 13)}}));
        QCOMPARE(circle[str("shape")].toObject(),
                 (QJsonObject{{str("cx"), 10},
                              {str("cy"), 10},
                              {str("rx"), 3},
                              {str("ry"), 3},
                              {str("matrix"), QJsonArray{1, 0, 0, 1, 0, 0}}}));
        QVERIFY(!circle.contains(str("group")));
        QVERIFY(!circle.contains(str("children")));

        const QJsonObject group = all[1].toObject();
        QCOMPARE(group[str("kind")].toString(), str("group"));
        QCOMPARE(group[str("closed")].toBool(), false);
        QCOMPARE(group[str("contours")].toInteger(), 2);
        QCOMPARE(group[str("segments")].toInteger(), 5);
        QCOMPARE(group[str("children")].toInteger(), 2);
        QCOMPARE(group[str("bounds")].toObject(),
                 (QJsonObject{{str("min"), xy(50, 50)}, {str("max"), xy(58, 60)}}));
        QVERIFY(!group.contains(str("shape")));

        const QJsonObject rectangle = all[2].toObject();
        QCOMPARE(rectangle[str("layer")].toString(), str("l2"));
        QCOMPARE(rectangle[str("kind")].toString(), str("rectangle"));
        QCOMPARE(rectangle[str("shape")].toObject(),
                 (QJsonObject{{str("x"), 0},
                              {str("y"), 30},
                              {str("width"), 20},
                              {str("height"), 5},
                              {str("radius"), 1},
                              {str("matrix"), QJsonArray{1, 0, 0, 1, 0, 0}}}));

        const QJsonObject star =
            run("query.list", objects("v8")).value()[str("objects")].toArray()[0].toObject();
        QCOMPARE(star[str("sheet")].toString(), str("s2"));
        QCOMPARE(star[str("kind")].toString(), str("star"));
        QCOMPARE(star[str("shape")].toObject()[str("tips")].toInteger(), 5);
        QCOMPARE(star[str("shape")].toObject()[str("inner")].toDouble(), 2.0);
        QCOMPARE(star[str("segments")].toInteger(), 10);
    }

    void get() {
        Session session(registry(), sample());
        const Run run{session};
        const auto object = [&](const char* id) {
            return run("query.get", {{str("object"), str(id)}});
        };
        const QJsonObject square = object("v1").value()[str("object")].toObject();
        QCOMPARE(square, (QJsonObject{{str("id"), str("v1")},
                                      {str("sheet"), str("s1")},
                                      {str("layer"), str("l1")},
                                      {str("kind"), str("path")},
                                      {str("closed"), true},
                                      {str("contours"), 1},
                                      {str("segments"), 4},
                                      {str("bounds"), QJsonObject{{str("min"), xy(0, 0)},
                                                                  {str("max"), xy(1, 1)}}}}));
        // The list and get describe an object the same way.
        QCOMPARE(run("query.list", objects("v1")).value()[str("objects")].toArray()[0].toObject(),
                 square);

        const QJsonObject nested = object("v5").value()[str("object")].toObject();
        QCOMPARE(nested[str("group")].toString(), str("v3"));
        QCOMPARE(nested[str("layer")].toString(), str("l1"));
        QCOMPARE(nested[str("closed")].toBool(), false);

        const QJsonObject mixed = object("v7").value()[str("object")].toObject();
        QCOMPARE(mixed[str("closed")].toBool(), false);
        QCOMPARE(mixed[str("contours")].toInteger(), 2);

        for (const char* missing : {"v99", "s1", "l1"}) {
            const auto refused = object(missing);
            QCOMPARE(code(refused), str("not_found"));
            QCOMPARE(refused.error().argument, str("object"));
        }
        QCOMPARE(code(object("v-1")), str("invalid_format"));
    }

    void segments() {
        Session session(registry(), sample());
        const Run run{session};
        const auto of = [&](const char* id, qint64 offset = 0, qint64 limit = 1024) {
            return run("query.segments",
                       {{str("object"), str(id)}, {str("offset"), offset}, {str("limit"), limit}});
        };
        const QJsonArray square = of("v1").value()[str("segments")].toArray();
        QCOMPARE(square.size(), 4);
        QCOMPARE(square[1].toObject(), (QJsonObject{{str("object"), str("v1")},
                                                    {str("contour"), 0},
                                                    {str("closed"), true},
                                                    {str("kind"), str("line")},
                                                    {str("from"), xy(1, 0)},
                                                    {str("to"), xy(1, 1)}}));

        const QJsonArray circle = of("v2").value()[str("segments")].toArray();
        QCOMPARE(circle.size(), 2);
        QCOMPARE(circle[0].toObject()[str("kind")].toString(), str("arc"));
        QCOMPARE(circle[0].toObject()[str("bulge")].toDouble(), 1.0);
        QCOMPARE(circle[0].toObject()[str("from")].toArray(), xy(13, 10));
        QCOMPARE(circle[0].toObject()[str("to")].toArray(), xy(7, 10));

        const auto drop = of("v7");
        QCOMPARE(drop.value()[str("total")].toInteger(), 3);
        const QJsonArray parts = drop.value()[str("segments")].toArray();
        QCOMPARE(parts[0].toObject(),
                 (QJsonObject{{str("object"), str("v7")},
                              {str("contour"), 0},
                              {str("closed"), true},
                              {str("kind"), str("cubic")},
                              {str("from"), xy(0, 0)},
                              {str("to"), xy(0, 4)},
                              {str("controls"), QJsonArray{xy(4, 0), xy(4, 4)}}}));
        QCOMPARE(parts[1].toObject()[str("kind")].toString(), str("line"));
        QCOMPARE(parts[1].toObject()[str("contour")].toInteger(), 0);
        QCOMPARE(parts[2].toObject()[str("contour")].toInteger(), 1);
        QCOMPARE(parts[2].toObject()[str("closed")].toBool(), false);
        QCOMPARE(parts[2].toObject()[str("from")].toArray(), xy(10, 0));

        // A group gives the segments of its paths, each naming its own.
        const auto grouped = of("v3");
        QCOMPARE(grouped.value()[str("total")].toInteger(), 5);
        QStringList owners;
        for (const QJsonValue& s : grouped.value()[str("segments")].toArray())
            owners << s.toObject()[str("object")].toString();
        QCOMPARE(owners.join(u' '), str("v4 v4 v4 v4 v5"));

        // Pages joined give the whole list, in every size.
        for (qint64 limit = 1; limit <= 6; ++limit) {
            QJsonArray joinedPages;
            for (qint64 offset = 0; offset < 5; offset += limit)
                for (const QJsonValue& s :
                     of("v3", offset, limit).value()[str("segments")].toArray())
                    joinedPages.append(s);
            QCOMPARE(joinedPages, grouped.value()[str("segments")].toArray());
        }
        QCOMPARE(of("v3", 1, 2).value()[str("total")].toInteger(), 5);
        QVERIFY(of("v3", 5, 1).value()[str("segments")].toArray().isEmpty());
        QCOMPARE(code(of("v3", 6, 1)), str("out_of_range"));
        QCOMPARE(code(of("v99")), str("not_found"));
        QCOMPARE(of("v5").value()[str("total")].toInteger(), 1);
    }

    void measure() {
        Session session(registry(), sample());
        const Run run{session};
        const auto measured = run("query.measure", objects("v1 v9 v2"));
        QVERIFY(measured);
        const QJsonObject m = measured.value();
        QCOMPARE(m[str("count")].toInteger(), 3);
        QCOMPARE(m[str("contours")].toInteger(), 3);
        QCOMPARE(m[str("open")].toInteger(), 1);
        QCOMPARE(m[str("closed")].toInteger(), 2);
        QCOMPARE(m[str("segments")].toInteger(), 7);
        QVERIFY2(near(m[str("length")].toDouble(), 4 + 2 * std::sqrt(2.0) + 6 * std::numbers::pi),
                 qPrintable(QString::number(m[str("length")].toDouble(), 'g', 17)));

        const QJsonObject group = run("query.measure", objects("v3")).value();
        QCOMPARE(group[str("count")].toInteger(), 1);
        QCOMPARE(group[str("contours")].toInteger(), 2);
        QCOMPARE(group[str("open")].toInteger(), 1);
        QVERIFY(near(group[str("length")].toDouble(), 8 + 8));

        const QJsonObject none = run("query.measure", objects("kind=text")).value();
        QCOMPARE(none, (QJsonObject{{str("count"), 0},
                                    {str("contours"), 0},
                                    {str("open"), 0},
                                    {str("closed"), 0},
                                    {str("segments"), 0},
                                    {str("length"), 0}}));
        const QJsonObject all = run("query.measure", objects("all")).value();
        QCOMPARE(all[str("count")].toInteger(), 7);
        QCOMPARE(all[str("contours")].toInteger(), 9);
    }

    void bounds() {
        Session session(registry(), sample());
        const Run run{session};
        QCOMPARE(
            withWholeBounds(run("query.bounds", objects("v1 v2")).value()),
            (QJsonObject{{str("count"), 2}, {str("min"), xy(0, 0)}, {str("max"), xy(13, 13)}}));
        QCOMPARE(
            run("query.bounds", objects("v3")).value(),
            (QJsonObject{{str("count"), 1}, {str("min"), xy(50, 50)}, {str("max"), xy(58, 60)}}));
        QCOMPARE(
            run("query.bounds", objects("sheet=Back kind=path")).value(),
            (QJsonObject{{str("count"), 2}, {str("min"), xy(-1, -1)}, {str("max"), xy(10, 4)}}));
        QCOMPARE(run("query.bounds", objects("kind=text")).value(),
                 (QJsonObject{{str("count"), 0}}));
    }

    // A query in a batch sees the steps before it.
    void inBatch() {
        Session session(registry(), sample());
        const auto call = [](const char* name, QJsonObject args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        const auto reply =
            session.run(str("project.batch"),
                        {{str("steps"), QJsonArray{call("draw.line", {{str("on"), str("l4")},
                                                                      {str("from"), xy(0, 0)},
                                                                      {str("to"), xy(1, 0)}}),
                                                   call("query.find", objects("layer=Mark"))}}},
                        Author::Mcp);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        const QJsonArray results = reply.value().value[str("results")].toArray();
        QCOMPARE(joined(results[1].toObject()[str("ids")].toArray()), str("v8 v9 v10"));
        QCOMPARE(session.revision(), 1);
    }

    // A batch keeps one selection: an object drawn in it is not selected, and the
    // filters see the drawing as the steps leave it.
    void selectionInBatch() {
        Session session(registry(), sample());
        session.setSelection(std::vector<Id>{str("v8"), str("v1")});
        const auto call = [](const char* name, QJsonObject args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        const auto reply = session.run(
            str("project.batch"),
            {{str("steps"), QJsonArray{call("query.find", objects("selected")),
                                       call("draw.line", {{str("on"), str("l4")},
                                                          {str("from"), xy(0, 0)},
                                                          {str("to"), xy(1, 0)}}),
                                       call("query.find", objects("selected")),
                                       call("query.find", objects("layer=Mark")),
                                       call("query.measure", objects("selected layer=Mark"))}}},
            Author::Mcp);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        const QJsonArray results = reply.value().value[str("results")].toArray();
        QCOMPARE(joined(results[0].toObject()[str("ids")].toArray()), str("v1 v8"));
        QCOMPARE(joined(results[2].toObject()[str("ids")].toArray()), str("v1 v8"));
        QCOMPARE(joined(results[3].toObject()[str("ids")].toArray()), str("v8 v9 v10"));
        QCOMPARE(results[4].toObject()[str("count")].toInteger(), 1);
        QCOMPARE(session.selection(), (std::optional<std::vector<Id>>{{str("v8"), str("v1")}}));

        session.setSelection(std::nullopt);
        const auto detached = session.run(
            str("project.batch"),
            {{str("steps"), QJsonArray{call("query.find", objects("selected"))}}}, Author::Mcp);
        QCOMPARE(code(detached), str("no_gui"));
    }

    // The host owns the selection and may set it from a callback while a step runs,
    // on the same thread. The batch still sees the selection it started with.
    void selectionChangedDuringBatch() {
        Registry r;
        auto added = addStructureCommands(r);
        if (added)
            added = addQueryCommands(r);
        QVERIFY(added);
        std::function<void()> callHost;
        Command notify;
        notify.name = str("test.notify");
        notify.summary = str("Call the test host.");
        notify.run = [&](CommandContext&, const Arguments&) -> Result<QJsonObject> {
            callHost();
            return QJsonObject{};
        };
        QVERIFY(r.add(std::move(notify)));
        Session session(r, sample());
        session.setSelection(std::vector<Id>{str("v1")});
        callHost = [&] { session.setSelection(std::vector<Id>{str("v2")}); };
        const auto call = [](const char* name, QJsonObject args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        const auto reply =
            session.run(str("project.batch"),
                        {{str("steps"), QJsonArray{call("query.find", objects("selected")),
                                                   call("test.notify", {}),
                                                   call("query.find", objects("selected"))}}},
                        Author::Mcp);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        const QJsonArray results = reply.value().value[str("results")].toArray();
        QCOMPARE(joined(results[0].toObject()[str("ids")].toArray()), str("v1"));
        QCOMPARE(joined(results[2].toObject()[str("ids")].toArray()), str("v1"));

        const auto next = session.run(str("query.find"), objects("selected"), Author::Mcp);
        QVERIFY(next);
        QCOMPARE(joined(next.value().value[str("ids")].toArray()), str("v2"));
    }

    void children() {
        Project p = sample();
        // A group inside a group, to show that only direct children are listed.
        auto l = std::make_shared<Layer>(*p.sheets[1]->layers[1]);
        l->objects.push_back(
            group(str("v10"), {square(str("v11"), 0, 0), line("v12", {0, 0}, {1, 0}),
                               group(str("v13"), {square(str("v14"), 5, 5)})}));
        auto sh = std::make_shared<Sheet>(*p.sheets[1]);
        sh->layers[1] = l;
        p.sheets[1] = sh;
        p.next.object = 15;
        Session session(registry(), p);
        const Run run{session};
        const auto of = [&](const char* id, qint64 offset = 0, qint64 limit = 1024) {
            return run("query.children",
                       {{str("object"), str(id)}, {str("offset"), offset}, {str("limit"), limit}});
        };
        QCOMPARE(joined(of("v3").value()[str("ids")].toArray()), str("v4 v5"));
        const auto outer = of("v10");
        QCOMPARE(joined(outer.value()[str("ids")].toArray()), str("v11 v12 v13"));
        QCOMPARE(outer.value()[str("total")].toInteger(), 3);
        QCOMPARE(joined(of("v13").value()[str("ids")].toArray()), str("v14"));
        QCOMPARE(joined(of("v10", 1, 1).value()[str("ids")].toArray()), str("v12"));
        QCOMPARE(of("v10", 1, 1).value()[str("total")].toInteger(), 3);
        QCOMPARE(joined(of("v10", 3, 1).value()[str("ids")].toArray()), str(""));
        QCOMPARE(code(of("v10", 4, 1)), str("out_of_range"));
        for (const char* notGroup : {"v1", "v14", "v99", "l1"}) {
            const auto refused = of(notGroup);
            QCOMPARE(code(refused), str("not_found"));
            QCOMPARE(refused.error().argument, str("object"));
        }
        QCOMPARE(run("query.get", {{str("object"), str("v10")}})
                     .value()[str("object")]
                     .toObject()[str("children")]
                     .toInteger(),
                 3);
    }

    // Random projects: the pages of query.find and query.list, joined, are the whole
    // list, and each summary agrees with query.get.
    void randomPages() {
        std::mt19937 random(1222);
        for (int round = 0; round < 60; ++round) {
            Project p = test::emptyProject();
            for (int edits = 0; edits < 40; ++edits)
                test::randomEdit(p, random);
            Session session(registry(), p);
            const Run run{session};
            const auto whole = run("query.find", objects("all"));
            QVERIFY(whole);
            const QJsonArray ids = whole.value()[str("ids")].toArray();
            QCOMPARE(qsizetype(whole.value()[str("total")].toInteger()), ids.size());
            QStringList expected;
            for (const SheetPtr& s : p.sheets)
                for (const LayerPtr& l : s->layers)
                    for (const ObjectPtr& o : l->objects)
                        expected << o->id;
            QCOMPARE(joined(ids), expected.join(u' '));
            const qint64 limit = 1 + qint64(random() % 5u);
            QJsonArray found, listed;
            for (qint64 offset = 0; offset < ids.size(); offset += limit) {
                const auto page = run("query.find", objects("all", offset, limit));
                for (const QJsonValue& id : page.value()[str("ids")].toArray())
                    found.append(id);
                const auto described = run("query.list", objects("all", offset, limit));
                for (const QJsonValue& o : described.value()[str("objects")].toArray())
                    listed.append(o);
            }
            QCOMPARE(found, ids);
            QCOMPARE(listed.size(), ids.size());
            for (qsizetype i = 0; i < ids.size(); ++i) {
                const QJsonObject summary = listed[i].toObject();
                QCOMPARE(summary[str("id")], ids[i]);
                QCOMPARE(
                    run("query.get", {{str("object"), ids[i]}}).value()[str("object")].toObject(),
                    summary);
                const auto segments =
                    run("query.segments", {{str("object"), ids[i]}, {str("limit"), 1024}});
                QCOMPARE(segments.value()[str("total")], summary[str("segments")]);
            }
        }
    }
};

HOBEL_TEST_MAIN(TestQueryCommands)
#include "tst_query_commands.moc"
