// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>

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

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        const auto added = addQueryCommands(made);
        if (!added)
            qFatal("The commands do not follow the registry rules: %s",
                   qPrintable(added.error().message));
        return made;
    }();
    return r;
}

geom::Contour polyline(const std::vector<Vec2>& points, bool closed = false) {
    geom::ContourBuilder build(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        build.lineTo(points[i]);
    return closed ? *build.close() : *build.open();
}

ObjectPtr path(const char* id, std::vector<geom::Contour> contours) {
    Path made;
    made.contours = std::move(contours);
    return std::make_shared<const Object>(Object{str(id), std::move(made), {}});
}

// Sheets of 600 x 400.
Project projectOf(std::vector<std::vector<ObjectPtr>> sheets) {
    Project p = hobel::test::emptyProject();
    p.sheets.clear();
    int n = 0;
    for (auto& objects : sheets) {
        ++n;
        p.sheets.push_back(sheet(str("s%1").arg(n), str("Sheet %1").arg(n),
                                 {layer(str("l%1").arg(n), str("Cut"), std::move(objects))}));
    }
    p.next = {n + 1, n + 1, 1000};
    return p;
}

// Runs it, and checks that the result is as declared and that nothing changed.
Result<QJsonObject> run(Session& session, const QJsonObject& args = {}, RunWatch* watch = nullptr) {
    const ProjectPtr before = session.version();
    auto reply = session.run(str("project.check"), args, Author::Mcp, 0, watch);
    QTest::qVerify(session.version() == before && session.history().steps.empty(), "unchanged", "",
                   __FILE__, __LINE__);
    if (!reply)
        return reply.error();
    Command asArguments = *registry().find(str("project.check"));
    asArguments.arguments = asArguments.results;
    const auto checked = checkArguments(asArguments, reply.value().value);
    QTest::qVerify(bool(checked), "result matches declaration",
                   checked ? "" : qPrintable(checked.error().message), __FILE__, __LINE__);
    return reply.value().value;
}

QJsonObject look(const Project& project, const QJsonObject& args = {}) {
    Session session(registry(), project);
    const auto done = run(session, args);
    if (!done)
        return {{str("refused"), done.error().code}, {str("argument"), done.error().argument}};
    return done.value();
}

// "gap v1.0 v2.0 at 10,0 distance=0.005", with the contour behind the point.
QStringList told(const QJsonObject& result) {
    QStringList all;
    for (const QJsonValue& each : result.value(str("findings")).toArray()) {
        QStringList words{each[str("kind")].toString()};
        for (const QJsonValue& id : each[str("objects")].toArray())
            words << id.toString();
        for (const QJsonValue& at : each[str("contours")].toArray())
            words
                << str("(%1.%2)").arg(at[str("object")].toString()).arg(at[str("contour")].toInt());
        const auto rounded = [](const QJsonValue& value) {
            return QString::number(std::round(value.toDouble() * 1e4) / 1e4 + 0.0);
        };
        words << str("at") << rounded(each[str("at")][0]) + u',' + rounded(each[str("at")][1]);
        for (const char* more : {"distance", "length", "count"})
            if (const QJsonValue value = each[str(more)]; !value.isUndefined())
                words << str(more) + u'=' + rounded(value);
        if (each[str("entirely")].toBool())
            words << str("entirely");
        all << words.join(u' ');
    }
    return all;
}

QStringList lines(std::initializer_list<const char*> all) {
    QStringList list;
    for (const char* line : all)
        list << str(line);
    return list;
}

struct Watch : RunWatch {
    bool isCancelled() const override { return asked >= stop; }
    void progress(std::optional<double> fraction, const QString&) override {
        ++asked;
        rises = rises && fraction && *fraction >= last && *fraction <= 1.0;
        last = fraction.value_or(0.0);
    }
    std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
    int stop = 1'000'000;
    int asked = 0;
    double last = 0.0;
    bool rises = true;
};

} // namespace

class TestDocCheck : public QObject {
    Q_OBJECT

private slots:
    void nothingWrong() {
        const QJsonObject result =
            look(projectOf({{square(str("v1"), 0, 0, 400), square(str("v2"), 10, 10, 20)}}));
        QCOMPARE(result.value(str("total")), QJsonValue(0));
        QCOMPARE(result.value(str("complete")), QJsonValue(true));
        QCOMPARE(result.value(str("findings")), QJsonValue(QJsonArray()));
        QCOMPARE(result.value(str("counts")).toObject(), QJsonObject({{str("open"), 0},
                                                                      {str("gap"), 0},
                                                                      {str("duplicate"), 0},
                                                                      {str("overlap"), 0},
                                                                      {str("self_crossing"), 0},
                                                                      {str("tiny"), 0},
                                                                      {str("outside"), 0}}));
        QCOMPARE(look(projectOf({{}})).value(str("total")), QJsonValue(0));
    }

    void everyKind() {
        const Project project = projectOf(
            {{path("v1", {polyline({{0, 0}, {10, 0}})}),
              path("v2", {polyline({{10.005, 0}, {10, 9}})}), square(str("v3"), 100, 100, 10),
              square(str("v4"), 100, 100, 10), square(str("v5"), 110, 105, 10),
              path("v6", {polyline({{200, 0}, {210, 10}, {210, 0}, {200, 10}}, true)}),
              path("v7", {polyline({{300, 0}, {310, 0}, {310, 0.006}, {300, 10}}, true)}),
              square(str("v8"), 595, 100, 10)}});
        const QJsonObject result = look(project);
        QCOMPARE(told(result), lines({"open v1 (v1.0) at 0,0 distance=10",
                                      "open v2 (v2.0) at 10.005,0 distance=9",
                                      "gap v1 v2 (v1.0) (v2.0) at 10,0 distance=0.005",
                                      "duplicate v3 v4 (v3.0) (v4.0) at 100,100",
                                      "overlap v3 v5 (v3.0) (v5.0) at 110,107.5 length=5",
                                      "self_crossing v6 (v6.0) at 205,5 count=1",
                                      "tiny v7 (v7.0) at 310,0 length=0.006 count=1",
                                      "outside v8 at 605,105 distance=5"}));
        QCOMPARE(result.value(str("total")), QJsonValue(8));
        QCOMPARE(result.value(str("counts"))[str("open")], QJsonValue(2));
        // Only some, in the same order whatever is asked, and once.
        const QJsonObject some =
            look(project, {{str("only"), QJsonArray{str("outside"), str("gap"), str("gap")}}});
        QCOMPARE(told(some), lines({"gap v1 v2 (v1.0) (v2.0) at 10,0 distance=0.005",
                                    "outside v8 at 605,105 distance=5"}));
        QCOMPARE(some.value(str("counts")).toObject(),
                 QJsonObject({{str("gap"), 1}, {str("outside"), 1}}));
        for (const char* kind : {"overlap", "self_crossing", "duplicate", "tiny"})
            QCOMPARE(look(project, {{str("only"), QJsonArray{str(kind)}}}).value(str("total")),
                     QJsonValue(1));
        // Only some objects.
        QCOMPARE(told(look(project, {{str("objects"), str("v1 v4 v8")}})),
                 lines({"open v1 (v1.0) at 0,0 distance=10", "outside v8 at 605,105 distance=5"}));
    }

    void options() {
        const Project project =
            projectOf({{path("v1", {polyline({{0, 0}, {10, 0}})}),
                        path("v2", {polyline({{10.5, 0}, {20, 0}, {20, 0.2}})})}});
        QCOMPARE(told(look(project)).size(), 2);
        QCOMPARE(told(look(project, {{str("gap"), 0.5}, {str("smallest"), 0.3}})).mid(2),
                 lines({"gap v1 v2 (v1.0) (v2.0) at 10,0 distance=0.5",
                        "tiny v2 (v2.0) at 20,0 length=0.2 count=1"}));
        QCOMPARE(told(look(project, {{str("gap"), 0.49}, {str("smallest"), 0.2}})).size(), 2);
        QCOMPARE(told(look(project, {{str("gap"), 0}, {str("smallest"), 0}})).size(), 2);
    }

    void refused() {
        const Project project = projectOf({{square(str("v1"), 0, 0)}});
        const auto code = [&](const QJsonObject& args) {
            return look(project, args).value(str("refused")).toString() + u' ' +
                   look(project, args).value(str("argument")).toString();
        };
        QCOMPARE(code({{str("only"), QJsonArray{str("holes")}}}), str("invalid_choice only"));
        QCOMPARE(code({{str("gap"), -1}}), str("out_of_range gap"));
        QCOMPARE(code({{str("smallest"), -1}}), str("out_of_range smallest"));
        QCOMPARE(code({{str("limit"), 0}}), str("out_of_range limit"));
        QCOMPARE(code({{str("limit"), 1025}}), str("out_of_range limit"));
        QCOMPARE(code({{str("objects"), str("v9")}}), str("not_found objects"));
        QCOMPARE(code({{str("objects"), str("selected")}}), str("no_gui objects"));
    }

    void insideGroups() {
        // The group is what other commands take; the parts say where in it.
        const Project project = projectOf(
            {{square(str("v1"), 50, 50, 10),
              group(str("v2"),
                    {square(str("v3"), 100, 100),
                     group(str("v4"),
                           {path("v5", {polyline({{0, 0}, {5, 0}}),
                                        polyline({{50, 50}, {60, 50}, {60, 60}, {50, 60}}, true),
                                        polyline({{5, 0}, {0, 0}})})})})}});
        QCOMPARE(
            told(look(project)),
            lines({"open v2 (v5.0) at 0,0 distance=5", "open v2 (v5.2) at 5,0 distance=5",
                   "gap v2 (v5.0) (v5.2) at 0,0 distance=0",
                   "gap v2 (v5.0) (v5.2) at 5,0 distance=0",
                   "duplicate v1 v2 (v1.0) (v5.1) at 50,50", "duplicate v2 (v5.0) (v5.2) at 0,0"}));
    }

    void sheetsApart() {
        // The same drawing on two sheets is no duplicate, and each has its own ends.
        const ObjectPtr open = path("v1", {polyline({{0, 0}, {10, 0}})});
        const ObjectPtr same = path("v2", {polyline({{0, 0}, {10, 0}})});
        const ObjectPtr other = path("v3", {polyline({{10, 0}, {20, 0}})});
        QCOMPARE(told(look(projectOf({{open}, {same, other}}))),
                 lines({"open v1 (v1.0) at 0,0 distance=10", "open v2 (v2.0) at 0,0 distance=10",
                        "open v3 (v3.0) at 10,0 distance=10",
                        "gap v2 v3 (v2.0) (v3.0) at 10,0 distance=0"}));
    }

    void outside_data() {
        QTest::addColumn<double>("x");
        QTest::addColumn<double>("y");
        QTest::addColumn<QString>("expected");
        QTest::newRow("in the corner") << 0.0 << 0.0 << QString();
        QTest::newRow("in the other corner") << 590.0 << 390.0 << QString();
        QTest::newRow("within the tolerance") << -0.9e-6 << 390.0 + 0.9e-6 << QString();
        QTest::newRow("left") << -2.0 << 0.0 << str("outside v1 at -2,5 distance=2");
        QTest::newRow("right") << 595.0 << 0.0 << str("outside v1 at 605,5 distance=5");
        QTest::newRow("below") << 0.0 << -0.001 << str("outside v1 at 5,-0.001 distance=0.001");
        QTest::newRow("above") << 0.0 << 391.0 << str("outside v1 at 5,401 distance=1");
        QTest::newRow("two edges") << -2.0 << -3.0 << str("outside v1 at 3,-3 distance=3");
        QTest::newRow("not quite off") << -9.0 << 0.0 << str("outside v1 at -9,5 distance=9");
        QTest::newRow("off to the left")
            << -10.0 << 0.0 << str("outside v1 at -10,5 distance=10 entirely");
        QTest::newRow("off to the right")
            << 600.0 << 0.0 << str("outside v1 at 610,5 distance=10 entirely");
        QTest::newRow("off below")
            << 0.0 << -20.0 << str("outside v1 at 5,-20 distance=20 entirely");
        QTest::newRow("off above")
            << 0.0 << 400.0 << str("outside v1 at 5,410 distance=10 entirely");
    }
    void outside() {
        QFETCH(double, x);
        QFETCH(double, y);
        QFETCH(QString, expected);
        QCOMPARE(told(look(projectOf({{square(str("v1"), x, y, 10)}}))).join(u'\n'), expected);
    }

    void hiddenAndLocked() {
        Project project = projectOf({{path("v1", {polyline({{0, 0}, {10, 0}})})}});
        Sheet changed = *project.sheets[0];
        Layer closed = *changed.layers[0];
        closed.visible = false;
        closed.locked = true;
        changed.layers[0] = std::make_shared<const Layer>(closed);
        project.sheets[0] = std::make_shared<const Sheet>(changed);
        QCOMPARE(told(look(project)).size(), 1);
    }

    void manyOfOneKind() {
        std::vector<ObjectPtr> all;
        for (int i = 0; i < 150; ++i)
            all.push_back(path(qPrintable(str("v%1").arg(i + 1)),
                               {polyline({{double(i), 0}, {double(i), 10}})}));
        all.push_back(square(str("v900"), -5, 200, 10));
        const Project project = projectOf({all});
        const QJsonObject usual = look(project);
        QCOMPARE(usual.value(str("total")), QJsonValue(151));
        QCOMPARE(told(usual).size(), 101);
        QCOMPARE(told(usual)[99], str("open v100 (v100.0) at 99,0 distance=10"));
        const QJsonObject few = look(project, {{str("limit"), 2}});
        QCOMPARE(told(few),
                 lines({"open v1 (v1.0) at 0,0 distance=10", "open v2 (v2.0) at 1,0 distance=10",
                        "outside v900 at -5,205 distance=5"}));
        QCOMPARE(few.value(str("counts"))[str("open")], QJsonValue(150));
    }

    void tooMuch() {
        // 2400 lines crossing 2400 others are more than five million pairs.
        std::vector<geom::Contour> grid;
        for (int i = 0; i < 2400; ++i) {
            grid.push_back(polyline({{0, i * 0.1}, {300, i * 0.1}}));
            grid.push_back(polyline({{i * 0.1, 0.05}, {i * 0.1, 300}}));
        }
        // The sheet after it is no excuse.
        const QJsonObject result =
            look(projectOf({{path("v1", std::move(grid))}, {square(str("v2"), 0, 0, 10)}}));
        QCOMPARE(result.value(str("complete")), QJsonValue(false));
        QCOMPARE(result.value(str("counts"))[str("open")], QJsonValue(4800));
    }

    void cancelled() {
        std::vector<ObjectPtr> squares;
        for (int i = 0; i < 500; ++i)
            squares.push_back(square(str("v%1").arg(i + 1), 11 * (i % 40), 11 * (i / 40), 10));
        Session session(registry(), projectOf({squares, squares}));
        Watch whole;
        QVERIFY(run(session, {}, &whole));
        QVERIFY(whole.rises);
        QVERIFY(whole.last > 0.9);
        for (int stop = 1; stop <= whole.asked; ++stop) {
            Watch watch;
            watch.stop = stop;
            const auto done = run(session, {}, &watch);
            QVERIFY(!done);
            QCOMPARE(done.error().code, str("cancelled"));
            QCOMPARE(watch.asked, stop);
        }
    }
};

HOBEL_TEST_MAIN(TestDocCheck)
#include "tst_doc_check.moc"
