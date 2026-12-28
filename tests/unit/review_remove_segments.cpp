// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of node.remove-segments, and of arrange.copy as the Transform panel
// uses it. What has to be left is worked out here from the description, not from the code.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <random>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Segment;
using geom::Vec2;
using hobel::test::group;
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
                qFatal("The commands do not follow the registry rules");
        return made;
    }();
    return r;
}

ObjectPtr path(const char* id, std::vector<Contour> contours, Live live = {}) {
    return std::make_shared<const Object>(
        Object{str(id), Path{std::move(contours), std::move(live), {}, {}}, {}});
}

Contour square(double x) {
    return *geom::rectangleOutline({x, 0}, 10, 10, 0);
}

Project with(std::vector<LayerPtr> layers, std::int64_t objects) {
    Project p;
    p.name = str("Segments");
    p.defaultSize = {600.0, 400.0};
    p.next = {2, std::int64_t(layers.size()) + 1, objects + 1};
    p.sheets = {sheet(str("s1"), str("Front"), std::move(layers))};
    return p;
}

struct Work {
    Session session;

    explicit Work(Project project) : session(registry(), std::move(project)) {}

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
    QString without(const char* id, const QJsonArray& segments) {
        return run("node.remove-segments", {{str("object"), str(id)}, {str("segments"), segments}});
    }
    QString copy(const char* ids, double x) {
        return run("arrange.copy", {{str("objects"), str(ids)}, {str("by"), QJsonArray{x, 0}}});
    }
    QString undo() { return run("project.undo", {}); }
    const Path& path(const char* id) const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
    bool has(const char* id) const { return findObject(session.project(), str(id)).has_value(); }
    bool isAgain(Project before) const {
        before.next = session.project().next;
        return sameContent(session.project(), before);
    }

    QJsonObject value;
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

// Of lines, arcs and curves, closed or open.
Contour anyContour(std::mt19937& random) {
    const auto upTo = [&](int n) { return std::uniform_int_distribution<int>(0, n)(random); };
    const auto place = [&] {
        return Vec2{std::uniform_real_distribution<double>(0.0, 300.0)(random),
                    std::uniform_real_distribution<double>(0.0, 300.0)(random)};
    };
    geom::ContourBuilder made(place());
    for (int i = 0, n = 1 + upTo(6); i < n; ++i)
        switch (upTo(2)) {
        case 0:
            made.lineTo(place());
            break;
        case 1:
            made.arcTo(place(), upTo(1) ? 0.4 : -1.3);
            break;
        default:
            made.cubicTo(place(), place(), place());
        }
    return *(upTo(1) ? made.close() : made.open());
}

// What the description says of one contour: every run of what stays is an open contour, and one
// that goes over the start of a closed one is not cut there.
std::vector<Contour> left(const Contour& contour, const std::vector<bool>& goes) {
    const auto& all = contour.segments();
    if (std::ranges::none_of(goes, [](bool one) { return one; }))
        return {contour};
    std::vector<std::vector<Segment>> runs;
    bool isNew = true;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (goes[i]) {
            isNew = true;
            continue;
        }
        if (isNew)
            runs.emplace_back();
        isNew = false;
        runs.back().push_back(all[i]);
    }
    if (contour.closed() && runs.size() > 1 && !goes.front() && !goes.back()) {
        runs.back().insert(runs.back().end(), runs.front().begin(), runs.front().end());
        runs.erase(runs.begin());
    }
    std::vector<Contour> made;
    for (auto& run : runs)
        made.push_back(*Contour::fromSegments(std::move(run), false));
    return made;
}

} // namespace

class ReviewRemoveSegments : public QObject {
    Q_OBJECT

private slots:
    void leavesAllOthersAsTheyWere() {
        std::mt19937 random(511);
        for (int round = 0; round < 400; ++round) {
            std::vector<Contour> contours;
            for (int i = 0, n = 1 + round % 3; i < n; ++i)
                contours.push_back(anyContour(random));
            Work work(with({layer(str("l1"), str("Cut"), {path("v1", contours)})}, 1));
            const Project before = work.session.project();

            QJsonArray segments;
            std::vector<Contour> wanted;
            int first = 0;
            for (const Contour& contour : contours) {
                std::vector<bool> goes(contour.segments().size());
                for (std::size_t i = 0; i < goes.size(); ++i) {
                    goes[i] = random() % 3 == 0;
                    if (goes[i])
                        segments.prepend(first + int(i)); // in no special order
                }
                first += int(goes.size());
                for (Contour& piece : left(contour, goes))
                    wanted.push_back(std::move(piece));
            }
            if (segments.isEmpty())
                continue;
            ACCEPTED(work.without("v1", segments));
            QCOMPARE(work.has("v1"), !wanted.empty());
            if (!wanted.empty()) {
                // Bit for bit, but in which order the pieces of one contour come is not said.
                const auto& is = work.path("v1").contours;
                QCOMPARE(is.size(), wanted.size());
                QVERIFY(std::ranges::is_permutation(is, wanted));
                int nodes = 0;
                for (const Contour& one : is)
                    nodes += int(one.segments().size()) + (one.closed() ? 0 : 1);
                QCOMPARE(work.value[str("nodes")].toInt(-1), nodes);
            } else {
                QCOMPARE(work.value[str("nodes")].toInt(-1), 0);
            }
            ACCEPTED(work.undo());
            QVERIFY(work.isAgain(before));
        }
    }

    // A full circle has few segments, and a contour may be a single one that ends where it starts.
    void removesFromContoursOfFewSegments() {
        const Contour loop =
            *geom::ContourBuilder({0, 0}).cubicTo({30, 0}, {0, 30}, {0, 0}).close();
        const Contour lens =
            *geom::ContourBuilder({50, 0}).arcTo({60, 0}, 1.0).arcTo({50, 0}, 1.0).close();
        Work work(with({layer(str("l1"), str("Cut"), {path("v1", {loop, lens})})}, 1));
        ACCEPTED(work.without("v1", {1}));
        QCOMPARE(work.path("v1").contours.size(), std::size_t(2));
        QVERIFY(work.path("v1").contours[0].closed());
        QVERIFY(!work.path("v1").contours[1].closed());
        QCOMPARE(work.path("v1").contours[1].segments().size(), std::size_t(1));
        ACCEPTED(work.without("v1", {0}));
        QCOMPARE(work.path("v1").contours.size(), std::size_t(1));
        ACCEPTED(work.without("v1", {0}));
        QVERIFY(!work.has("v1"));
        for (int i = 0; i < 3; ++i)
            ACCEPTED(work.undo());
        QCOMPARE(work.path("v1").contours, (std::vector<Contour>{loop, lens}));
    }

    void refusesWhatIsNoSegment_data() {
        QTest::addColumn<QJsonArray>("segments");
        QTest::newRow("below 0") << QJsonArray{-1};
        QTest::newRow("one past the last") << QJsonArray{0, 4};
        QTest::newRow("far too large") << QJsonArray{1e18};
        QTest::newRow("a fraction") << QJsonArray{0.5};
        QTest::newRow("a word") << QJsonArray{str("0")};
        QTest::newRow("nothing") << QJsonArray{QJsonValue::Null};
        QTest::newRow("none") << QJsonArray{};
    }
    void refusesWhatIsNoSegment() {
        QFETCH(const QJsonArray, segments);
        Work work(with({layer(str("l1"), str("Cut"), {path("v1", {square(0)})})}, 1));
        const Project before = work.session.project();
        QVERIFY(work.without("v1", segments) != str("accepted"));
        QVERIFY(sameContent(work.session.project(), before));
        QVERIFY(work.undo() != str("accepted")); // no step was made
    }

    void leavesLockedLayersAlone() {
        Layer locked =
            *layer(str("l1"), str("Cut"),
                   {path("v1", {square(0)}), group(str("v2"), {path("v3", {square(20)})})});
        locked.locked = true;
        Work work(with({std::make_shared<const Layer>(locked),
                        layer(str("l2"), str("Mark"), {path("v4", {square(40)})})},
                       4));
        const Project before = work.session.project();
        QCOMPARE(work.without("v1", {0}).section(u'@', 0, 0), str("locked"));
        QCOMPARE(work.without("v3", {0, 1, 2, 3}).section(u'@', 0, 0), str("locked"));
        // All or none.
        QCOMPARE(work.copy("v4 v1", 100).section(u'@', 0, 0), str("locked"));
        QVERIFY(work.isAgain(before));
        QVERIFY(work.undo() != str("accepted"));
    }

    void isOneStepInABatch() {
        Work work(with({layer(str("l1"), str("Cut"), {path("v1", {square(0)})})}, 1));
        const Project before = work.session.project();
        const auto step = [](const char* name, const QJsonObject& args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        const QJsonObject one{{str("object"), str("v1")}, {str("segments"), QJsonArray{0}}};
        ACCEPTED(work.run("project.batch",
                          {{str("steps"), QJsonArray{step("node.remove-segments", one),
                                                     step("node.remove-segments", one)}}}));
        QCOMPARE(work.path("v1").contours[0].segments().size(), std::size_t(2));
        ACCEPTED(work.undo());
        QVERIFY(work.isAgain(before));
        // The second finds no object any more, so the first is not done either.
        const QJsonObject all{{str("object"), str("v1")},
                              {str("segments"), QJsonArray{0, 1, 2, 3}}};
        QVERIFY(work.run("project.batch",
                         {{str("steps"), QJsonArray{step("node.remove-segments", all),
                                                    step("node.remove-segments", one)}}}) !=
                str("accepted"));
        QVERIFY(work.isAgain(before));
    }

    void copiesGroupsAndLiveShapes() {
        const Contour live = *geom::rectangleOutline({20, 0}, 10, 10, 0);
        Work work(
            with({layer(str("l1"), str("Cut"),
                        {group(str("v1"), {path("v2", {square(0)}),
                                           path("v3", {live}, RectangleShape{20, 0, 10, 10, 0})}),
                         path("v4", {square(40)})})},
                 4));
        const Project before = work.session.project();
        ACCEPTED(work.copy("v4 v1", 100));
        const QJsonArray ids = work.value[str("ids")].toArray();
        QCOMPARE(ids.size(), 2);
        auto all = hobel::test::objectIds(work.session.project());
        QCOMPARE(all.size(), std::size_t(8));
        std::ranges::sort(all);
        QVERIFY(std::ranges::adjacent_find(all) == all.end());
        // The copied rectangle is still one, and its corner has gone along.
        int rectangles = 0;
        for (const Id& id : all)
            if (const auto* one =
                    std::get_if<Path>(&findObject(work.session.project(), id)->object->content))
                rectangles += std::holds_alternative<RectangleShape>(one->live) ? 1 : 0;
        QCOMPARE(rectangles, 2);
        ACCEPTED(work.undo());
        QVERIFY(work.isAgain(before));
    }
};

HOBEL_TEST_MAIN(ReviewRemoveSegments)
#include "review_remove_segments.moc"
