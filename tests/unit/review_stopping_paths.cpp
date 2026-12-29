// SPDX-License-Identifier: EUPL-1.2
// Checks that path commands which ask whether to go on make the same as those that do not, and
// that a cancel leaves nothing behind, whenever it comes.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/fit.h"
#include "geom/path.h"
#include "geom/shapes.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <optional>
#include <random>
#include <set>
#include <utility>
#include <vector>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Segment;
using geom::Vec2;
using hobel::test::group;
using hobel::test::kIsSanitized;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addDrawCommands, addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        return made;
    }();
    return r;
}

Contour open(const std::vector<Vec2>& points) {
    std::vector<Segment> lines;
    for (std::size_t i = 1; i < points.size(); ++i)
        lines.push_back(Segment::line(points[i - 1], points[i]));
    return *Contour::fromSegments(std::move(lines), false);
}

Contour hatch(double x, double y, int points) {
    std::vector<Vec2> all;
    for (int i = 0; i < points; ++i)
        all.push_back({x + i * 0.1, y + (i % 2 ? 50.0 : 0.0) + (i % 3) * 0.001});
    return open(all);
}

Contour waves(double x, double y, int count) {
    std::vector<Segment> all;
    for (int i = 0; i < count; ++i) {
        const double at = x + i * 10.0;
        all.push_back(
            Segment::cubic({at, y}, {at + 4.0, y + 9.0}, {at + 6.0, y - 9.0}, {at + 10.0, y}));
    }
    return *Contour::fromSegments(std::move(all), false);
}

std::vector<Contour> shortLines(double x, double y, int count) {
    std::vector<Contour> all;
    for (int i = 0; i < count; ++i)
        all.push_back(open({{x + i, y + i % 2}, {x + i + 1, y + (i + 1) % 2}}));
    return all;
}

ObjectPtr path(const char* id, std::vector<Contour> contours) {
    return std::make_shared<const Object>(
        Object{str(id), Path{std::move(contours), {}, {}, {}}, {}});
}

// Two layers, with groups in groups, open and closed, and a live rectangle. v8 is a hatch with
// v10 across it, and across v6.
Project sample() {
    Project p;
    p.name = str("Stopping");
    p.defaultSize = {600.0, 400.0};
    p.next = {2, 3, 20};
    const Contour square = *geom::ContourBuilder({0, 500})
                                .lineTo({60, 500})
                                .lineTo({60, 560})
                                .lineTo({0, 560})
                                .close();
    p.sheets = {sheet(
        str("s1"), str("Front"),
        {layer(str("l1"), str("Cut"),
               {path("v1", {waves(0, 0, 150), square, waves(0, 30, 150)}),
                group(str("v2"), {path("v3", shortLines(0, 100, 900)),
                                  group(str("v4"), {path("v5", shortLines(0, 120, 900)),
                                                    path("v6", {hatch(0, 200, 9000), square})}),
                                  path("v7", shortLines(900, 100, 700))})}),
         layer(str("l2"), str("Mark"),
               {path("v8", {hatch(0, 300, 9000)}),
                path("v10", {open({{-1, 310}, {901, 311}}), open({{-1, 320}, {901, 321}}),
                             open({{-1, 330}, {901, 331}}), open({{-1, 210}, {901, 211}}),
                             open({{-1, 220}, {901, 221}}), open({{-1, 235}, {901, 236}})}),
                path("v11", shortLines(0, 400, 900))})})};
    return p;
}

struct Watch final : RunWatch {
    bool isCancelled() const override { return asked >= stop; }
    void progress(std::optional<double> fraction, const QString& message) override {
        ++asked;
        if (fraction && !(*fraction >= last && *fraction <= 1.0))
            isSound = false;
        isSound = isSound && !message.isEmpty();
        last = fraction.value_or(last);
    }
    std::optional<Error> admit(const Reply&, const Project*) override {
        wasAdmitted = true;
        return {};
    }
    int stop = 1'000'000'000;
    int asked = 0;
    double last = 0.0;
    bool isSound = true;
    bool wasAdmitted = false;
};

bool sameIds(const Project& a, const Project& b) {
    return a.next.sheet == b.next.sheet && a.next.layer == b.next.layer &&
           a.next.object == b.next.object;
}

} // namespace

class ReviewStoppingPaths : public QObject {
    Q_OBJECT

private slots:
    void aCancelLeavesNothing_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        const auto row = [](const char* title, const char* name, const QJsonObject& args) {
            QTest::newRow(title) << str(name) << args;
        };
        const auto of = [](const char* objects, QJsonObject args = {}) {
            args[str("objects")] = str(objects);
            return args;
        };
        const char* const all = "v1 v2 v8 v10 v11";
        row("simplify", "path.simplify", of(all, {{str("tolerance"), 0.01}}));
        row("fit arcs", "path.fit-arcs", of(all, {{str("tolerance"), 0.01}}));
        row("join", "path.join", of(all));
        row("join with curves", "path.join", of(all, {{str("with"), str("curve")}}));
        row("join nearest", "path.join", of("v1", {{str("nearest"), true}}));
        row("close", "path.close", of(all));
        row("close with lines", "path.close", of(all, {{str("with"), str("line")}}));
        row("break apart", "path.break-apart", of(all));
        row("break into segments", "path.break-apart", of(all, {{str("into"), str("segments")}}));
        QJsonArray points;
        for (int i = 1; i <= 40; ++i)
            points.append(QJsonArray{i * 10.0, 0.0});
        row("split", "path.split", {{str("object"), str("v1")}, {str("at"), points}});
        row("trim", "path.trim",
            {{str("object"), str("v8")}, {str("at"), QJsonArray{45.05, 325.0}}});
        row("trim in a group", "path.trim",
            {{str("object"), str("v6")},
             {str("at"), QJsonArray{45.05, 225.0}},
             {str("cutters"), str("v1 v8 v10")},
             {str("radius"), 5.0}});
        const auto step = [](const char* name, const QJsonObject& args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        row("batch", "project.batch",
            {{str("steps"),
              QJsonArray{step("path.break-apart", of("v11")), step("path.close", of("v1")),
                         step("path.fit-arcs", of("v1 v8"))}}});
    }
    void aCancelLeavesNothing() {
        QFETCH(QString, name);
        QFETCH(QJsonObject, args);
        const Project drawn = sample();

        Session plain{registry(), drawn};
        const auto unasked = plain.run(name, args, Author::Mcp);
        Watch watch;
        Session asked{registry(), drawn};
        const auto whole = asked.run(name, args, Author::Mcp, 0, &watch);
        QVERIFY(watch.isSound);
        QVERIFY2(unasked, unasked ? "" : qPrintable(unasked.error().message));
        QVERIFY(whole);
        QCOMPARE(whole.value().value, unasked.value().value);
        QCOMPARE(whole.value().revision, unasked.value().revision);
        QVERIFY(sameContent(asked.project(), plain.project()));
        QVERIFY(sameIds(asked.project(), plain.project()));
        QVERIFY(watch.asked > 0);

        // Something to undo and something to redo, both of which have to stay.
        Session session{registry(), drawn};
        for (const char* layer : {"First", "Second"})
            QVERIFY(session.run(str("layer.add"),
                                {{str("sheet"), str("s1")}, {str("name"), str(layer)}},
                                Author::Mcp));
        QVERIFY(session.run(str("project.undo"), {}, Author::Mcp));
        const ProjectPtr version = session.version();
        const auto revision = session.revision();
        const std::size_t versions = session.history().versions.size();
        std::set<int> stops;
        for (int i = 1; i <= std::min(watch.asked, kIsSanitized ? 2 : 8); ++i)
            stops.insert({i, watch.asked + 1 - i});
        const int between = kIsSanitized ? 3 : 12;
        for (int i = 1; i < between; ++i)
            stops.insert(std::max(1, int(qint64(watch.asked) * i / between)));
        for (const int stop : stops) {
            Watch no;
            no.stop = stop;
            const auto reply = session.run(name, args, Author::Mcp, 0, &no);
            QVERIFY2(!reply, QByteArray::number(stop));
            QCOMPARE(reply.error().code, str("cancelled"));
            QCOMPARE(no.asked, stop); // not asked again
            QVERIFY(no.isSound && !no.wasAdmitted);
            QCOMPARE(session.version(), version);
            QCOMPARE(session.revision(), revision);
            QCOMPARE(session.history().versions.size(), versions);
            QVERIFY(session.canUndo() && session.canRedo());
            QVERIFY(!session.lastCommit());
        }
        // What was cancelled does not change what comes after it.
        QVERIFY(session.run(str("project.undo"), {}, Author::Mcp));
        const auto after = session.run(name, args, Author::Mcp);
        QVERIFY(after);
        QCOMPARE(after.value().value, unasked.value().value);
    }

    // So many that also the work before and after the calculation is asked about in pieces: finding
    // ends, sorting, and putting the objects back.
    void aCancelOfManyLeavesNothing_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        QTest::newRow("join") << str("path.join") << QJsonObject{{str("objects"), str("all")}};
        QTest::newRow("break apart")
            << str("path.break-apart")
            << QJsonObject{{str("objects"), str("all")}, {str("into"), str("segments")}};
        QTest::newRow("trim") << str("path.trim")
                              << QJsonObject{{str("object"), str("v2")},
                                             {str("at"), QJsonArray{50.02, 0.0}},
                                             {str("cutters"), str("v1")}};
    }
    void aCancelOfManyLeavesNothing() {
        QFETCH(QString, name);
        QFETCH(QJsonObject, args);
        constexpr int kMany = 45'000;
        // A zigzag of single lines, and a line across all of them.
        std::vector<Contour> lines;
        for (int i = 0; i < kMany; ++i)
            lines.push_back(
                open({{i * 0.1, i % 2 ? 1.0 : -1.0}, {(i + 1) * 0.1, i % 2 ? -1.0 : 1.0}}));
        Project drawn = sample();
        drawn.sheets = {sheet(str("s1"), str("Sheet"),
                              {layer(str("l1"), str("Cut"),
                                     {path("v1", std::move(lines)),
                                      path("v2", {open({{-1, 0}, {kMany * 0.1 + 1.0, 0}})})})})};

        Watch watch;
        Session asked{registry(), drawn};
        const auto whole = asked.run(name, args, Author::Mcp, 0, &watch);
        QVERIFY2(whole, whole ? "" : qPrintable(whole.error().message));
        QVERIFY(watch.isSound);
        Session session{registry(), drawn};
        const ProjectPtr version = session.version();
        for (const int stop : {1, watch.asked / 4, watch.asked / 2, watch.asked * 3 / 4,
                               watch.asked - 2, watch.asked - 1, watch.asked}) {
            Watch no;
            no.stop = std::max(1, stop);
            const auto reply = session.run(name, args, Author::Mcp, 0, &no);
            QVERIFY2(!reply, QByteArray::number(stop));
            QCOMPARE(reply.error().code, str("cancelled"));
            QCOMPARE(no.asked, no.stop); // not asked again
            QCOMPARE(session.version(), version);
        }
        const auto after = session.run(name, args, Author::Mcp);
        QVERIFY(after);
        QCOMPARE(after.value().value, whole.value().value);
        QVERIFY(sameContent(session.project(), asked.project()));
    }

    // More meetings than are sorted at once, and found in no order, as each is noted on both of its
    // lines: a trim takes what lies between the two beside the place, wherever that is.
    void manyMeetingsAreInOrder() {
        // One path, first there and back in rows, then up and down across all of them.
        constexpr int kLines = 300; // 90,000 crossings
        std::vector<Vec2> points;
        for (int row = 0; row < kLines; ++row) {
            points.push_back({row % 2 ? 301.0 : -1.0, double(row)});
            points.push_back({row % 2 ? -1.0 : 301.0, double(row)});
        }
        points.push_back({-1.0, 301.0});
        for (int column = 0; column < kLines; ++column) {
            points.push_back({column + 0.5, column % 2 ? -1.0 : 301.0});
            points.push_back({column + 0.5, column % 2 ? 301.0 : -1.0});
        }
        Project drawn = sample();
        drawn.sheets = {sheet(str("s1"), str("Sheet"),
                              {layer(str("l1"), str("Cut"), {path("v1", {open(points)})})})};
        for (const int row : {0, 1, 57, 120, 166, 167, 233, 298, 299}) {
            const double x = 1.0 + (row * 37) % 298;
            Session session{registry(), drawn};
            const auto reply = session.run(
                str("path.trim"),
                {{str("object"), str("v1")}, {str("at"), QJsonArray{x, double(row)}}}, Author::Mcp);
            QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
            std::vector<Vec2> ends;
            for (const ObjectPtr& object : session.project().sheets[0]->layers[0]->objects)
                for (const Contour& contour : std::get<Path>(object->content).contours) {
                    ends.push_back(contour.segments().front().start());
                    ends.push_back(contour.segments().back().end());
                }
            QCOMPARE(ends.size(), std::size_t(4));
            const auto isAnEnd = [&](Vec2 p) {
                return std::ranges::any_of(ends, [&](Vec2 end) {
                    return std::abs(end.x - p.x) < 1e-6 && std::abs(end.y - p.y) < 1e-6;
                });
            };
            QVERIFY(isAnEnd(points.front()) && isAnEnd(points.back()));
            QVERIFY2(isAnEnd({x - 0.5, double(row)}), QByteArray::number(row));
            QVERIFY2(isAnEnd({x + 0.5, double(row)}), QByteArray::number(row));
        }
    }

    // The steps of a batch report no progress, but each still heeds a cancel, also while it puts
    // its objects back after others have already changed the project.
    void aCancelInsideABatchOfManyLeavesNothing() {
        struct Polled final : RunWatch {
            bool isCancelled() const override { return ++polled >= stop; }
            void progress(std::optional<double>, const QString&) override {}
            std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
            int stop = 1'000'000'000;
            mutable int polled = 0;
        };
        constexpr int kMany = 45'000;
        std::vector<ObjectPtr> lines;
        for (int i = 0; i < kMany; ++i)
            lines.push_back(
                path(qPrintable(QStringLiteral("v%1").arg(i + 1)),
                     {open({{i * 0.1, i % 2 ? 1.0 : -1.0}, {(i + 1) * 0.1, i % 2 ? -1.0 : 1.0}})}));
        Project drawn = sample();
        drawn.next.object = kMany + 1;
        drawn.sheets = {
            sheet(str("s1"), str("Sheet"), {layer(str("l1"), str("Cut"), std::move(lines))})};
        const QJsonObject all{{str("objects"), str("all")}};
        QJsonArray steps;
        for (const char* name : {"node.reverse", "path.join", "node.reverse"})
            steps.append(QJsonObject{{str("name"), str(name)}, {str("args"), all}});
        const QJsonObject args{{str("steps"), steps}};

        Polled watch;
        Session asked{registry(), drawn};
        const auto whole = asked.run(str("project.batch"), args, Author::Mcp, 0, &watch);
        QVERIFY2(whole, whole ? "" : qPrintable(whole.error().message));
        QVERIFY(watch.polled > 20);
        Session session{registry(), drawn};
        const ProjectPtr version = session.version();
        const int stops = kIsSanitized ? 4 : 20;
        for (int i = 0; i <= stops; ++i) {
            Polled no;
            no.stop = 1 + (watch.polled - 1) * i / stops;
            const auto reply = session.run(str("project.batch"), args, Author::Mcp, 0, &no);
            QVERIFY2(!reply, QByteArray::number(no.stop));
            QCOMPARE(reply.error().code, str("cancelled"));
            QCOMPARE(session.version(), version);
        }
        const auto after = session.run(str("project.batch"), args, Author::Mcp);
        QVERIFY(after);
        QCOMPARE(after.value().value, whole.value().value);
        QVERIFY(sameContent(session.project(), asked.project()));
    }

    // The versions of the calculations with a question give what those without it give.
    void theQuestionChangesNothing() {
        std::mt19937 random(48);
        std::uniform_real_distribution<double> within(0.0, 1.0);
        const auto any = [&](double size) {
            return Vec2{size * within(random), size * within(random)};
        };
        const geom::GoesOn yes = [](double) { return true; };
        for (int round = 0; round < (kIsSanitized ? 100 : 600); ++round) {
            const double size = round % 3 == 0 ? 0.5 : 20.0;
            std::vector<Segment> segments;
            Vec2 from = any(size);
            const Vec2 first = from;
            const int count = 1 + int(30 * within(random));
            const bool isClosed = round % 2 == 0 && count > 2;
            for (int i = 0; i < count; ++i) {
                const Vec2 to = isClosed && i + 1 == count ? first : any(size);
                if (within(random) < 0.7)
                    segments.push_back(Segment::line(from, to));
                else
                    segments.push_back(Segment::cubic(from, any(size), any(size), to));
                from = to;
            }
            const auto contour = Contour::fromSegments(std::move(segments), isClosed);
            if (!contour)
                continue;
            const double tolerance = std::pow(10.0, -3.0 + 3.0 * within(random));
            const Contour simple = geom::simplify(*contour, tolerance);
            QVERIFY(geom::simplify(*contour, tolerance, yes) == simple);
            QVERIFY(geom::simplify(*contour, tolerance, {}) == simple);
            const Contour arcs = geom::fitArcs(*contour, tolerance);
            QVERIFY(geom::fitArcs(*contour, tolerance, yes) == arcs);
            QVERIFY(geom::fitArcs(*contour, tolerance, {}) == arcs);
        }
    }

    // Stopped inside one path: nothing comes back, and it does not ask once more.
    void stopsInsideOnePath() {
        const Contour lines = hatch(0, 0, 30000);
        const Contour curves = waves(0, 0, 400);
        const std::vector<Contour> across{open({{-1, 10}, {3001, 11}}), waves(0, 25, 300)};
        const std::vector<Contour> many = shortLines(0, 0, 9000);
        const auto check = [](const auto& work) {
            int asked = 0;
            double last = 0.0;
            bool rises = true;
            const auto question = [&](int stop) {
                asked = 0;
                last = 0.0;
                return geom::GoesOn([&, stop](double part) {
                    ++asked;
                    rises = rises && part >= last && part <= 1.0;
                    last = part;
                    return asked != stop; // a second question would be answered with yes
                });
            };
            if (!work(question(0)) || !rises)
                return -1;
            const int all = asked;
            for (int stop = 1; stop <= all; stop += std::max(1, all / (kIsSanitized ? 3 : 12)))
                if (work(question(stop)) || asked != stop)
                    return -1;
            if (work(question(all)) || asked != all)
                return -1;
            return all;
        };
        QVERIFY(check([&](const geom::GoesOn& goesOn) {
                    return geom::simplify(lines, 0.001, goesOn).has_value();
                }) > 5);
        QVERIFY(check([&](const geom::GoesOn& goesOn) {
                    return geom::fitArcs(lines, 0.001, goesOn).has_value();
                }) > 0);
        QVERIFY(check([&](const geom::GoesOn& goesOn) {
                    return geom::fitArcs(curves, 0.001, goesOn).has_value();
                }) > 5);
        QVERIFY(check([&](const geom::GoesOn& goesOn) {
                    return geom::trim(lines, across, {100.05, 20.0}, goesOn).result !=
                           geom::PathResult::Stopped;
                }) > 5);
        QVERIFY(check([&](const geom::GoesOn& goesOn) {
                    const auto outcome = geom::join(many, 0.01, geom::JoinRule::OnlyPairs,
                                                    geom::Bridge::Move, goesOn);
                    return !outcome.isStopped;
                }) > 5);
    }
};

HOBEL_PARTS_TEST_MAIN(ReviewStoppingPaths)
#include "review_stopping_paths.moc"
