// SPDX-License-Identifier: EUPL-1.2
#include "doc/command.h"
#include "doc/commands.h"
#include "doc/document.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include "geom/shapes.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QTest>

#include <algorithm>
#include <ctime>
#include <functional>
#include <map>
#include <random>

using namespace hobel;
using namespace hobel::doc;
using namespace hobel::test;

namespace {

QString str(const char* text) {
    return QString::fromUtf8(text);
}

using List = std::vector<ObjectPtr>;

List replacedOneByOne(const List& list, const Replacements& by) {
    List made;
    for (const ObjectPtr& object : list) {
        if (by.contains(object->id)) {
            for (const ObjectPtr& other : by.value(object->id))
                made.push_back(other);
        } else if (const auto* g = std::get_if<Group>(&object->content)) {
            Object copy = *object;
            copy.content = Group{replacedOneByOne(g->children, by)};
            made.push_back(std::make_shared<const Object>(copy));
        } else {
            made.push_back(object);
        }
    }
    return made;
}

// Every item with what it is in and what it is, without looking at what two versions share.
struct Item {
    Id parent;
    SheetPtr sheet;
    LayerPtr layer;
    ObjectPtr object;
};
using Items = std::map<Id, Item>;

Items itemsOf(const Project& project) {
    Items items;
    std::function<void(const List&, const Id&)> walk = [&](const List& list, const Id& parent) {
        for (const ObjectPtr& object : list) {
            items[object->id] = {parent, nullptr, nullptr, object};
            if (const auto* g = std::get_if<Group>(&object->content))
                walk(g->children, object->id);
        }
    };
    for (const SheetPtr& s : project.sheets) {
        items[s->id] = {Id(), s, nullptr, nullptr};
        for (const LayerPtr& l : s->layers) {
            items[l->id] = {s->id, nullptr, l, nullptr};
            walk(l->objects, l->id);
        }
    }
    return items;
}

bool sameItem(const Item& a, const Item& b) {
    if (a.parent != b.parent)
        return false;
    if (a.sheet)
        return sameOwnData(*a.sheet, *b.sheet);
    return a.layer ? sameOwnData(*a.layer, *b.layer) : sameOwnData(*a.object, *b.object);
}

ChangedIds changesOf(const Project& before, const Project& after) {
    const Items old = itemsOf(before);
    const Items now = itemsOf(after);
    ChangedIds ids;
    for (const auto& [id, item] : now) {
        const auto it = old.find(id);
        if (it == old.end())
            ids.created.push_back(id);
        else if (!sameItem(it->second, item))
            ids.changed.push_back(id);
    }
    for (const auto& [id, item] : old)
        if (!now.contains(id))
            ids.deleted.push_back(id);
    for (auto* list : {&ids.created, &ids.changed, &ids.deleted})
        std::ranges::sort(*list);
    return ids;
}

const char* const kPlain = "rectangles";
const char* const kEllipses = "ellipses";
const char* const kRound = "round corners";

ObjectPtr shapeOf(const QString& kind, const Id& id, double x, double y) {
    // Filled where it stays: moving it into place makes one compiler warn about members that a
    // shape does not have.
    const auto object = std::make_shared<Object>(Object{id, Path{}, {}});
    Path& path = std::get<Path>(object->content);
    if (kind == str(kEllipses)) {
        const EllipseShape shape{x, y, 0.4, 0.3};
        path.contours.push_back(*geom::ellipseOutline({x, y}, shape.rx, shape.ry, {}));
        path.live = shape;
    } else {
        const RectangleShape shape{x, y, 0.8, 0.6, kind == str(kRound) ? 0.1 : 0.0};
        path.contours.push_back(
            *geom::rectangleOutline({x, y}, shape.width, shape.height, shape.radius));
        path.live = shape;
    }
    return object;
}

// `count` shapes over a number of layers, and in groups of so many, or on their own for 1.
Project manyShapes(const QString& kind, int count, int layers = 1, int perGroup = 1) {
    Project project = emptyProject();
    std::vector<LayerPtr> made;
    int next = 1;
    const auto id = [&] { return QStringLiteral("v%1").arg(next++); };
    for (int l = 0; l < layers; ++l) {
        List objects;
        for (int i = 0; i < count / layers;) {
            List together;
            for (int g = 0; g < perGroup && i < count / layers; ++g, ++i)
                together.push_back(shapeOf(kind, id(), i % 500, double(i / 500)));
            objects.push_back(perGroup == 1 ? together.front() : group(id(), std::move(together)));
        }
        made.push_back(
            layer(QStringLiteral("l%1").arg(l + 1), QStringLiteral("L"), std::move(objects)));
    }
    project.sheets = {sheet(str("s1"), str("S"), std::move(made))};
    project.next = {2, layers + 1, next};
    return project;
}

Registry registry() {
    Registry all;
    (void)addTransformCommands(all);
    (void)addArrangeCommands(all);
    (void)addStructureCommands(all);
    return all;
}

} // namespace

class TestManyObjects : public QObject {
    Q_OBJECT
private slots:
    void replacements();
    void replacementsRefused();
    void differences();
    void time_data();
    void time();
};

void TestManyObjects::replacements() {
    std::mt19937 random(30);
    int inGroups = 0;
    for (int round = 0; round < 300; ++round) {
        Project before = emptyProject();
        for (int i = 0; i < 40; ++i)
            randomEdit(before, random);
        Replacements by;
        for (const Id& id : objectIds(before)) {
            if (random() % 4 != 0)
                continue;
            // What is in a replaced object is gone, so it cannot be replaced too.
            bool inside = false;
            for (auto place = findObject(before, id); place->group;) {
                inside = inside || by.contains(place->group->id);
                place = findObject(before, place->group->id);
            }
            if (inside)
                continue;
            inGroups += findObject(before, id)->group ? 1 : 0;
            List others;
            for (auto n = int(random() % 4); n > 0; --n)
                others.push_back(square(nextId(before, IdKind::Object), n, n));
            if (random() % 2)
                others.push_back(findObject(before, id)->object);
            by.insert(id, others);
        }
        Project after = before;
        QVERIFY(replaceObjects(after, by));
        QCOMPARE(after.sheets.size(), before.sheets.size());
        for (std::size_t s = 0; s < before.sheets.size(); ++s) {
            const Sheet& was = *before.sheets[s];
            const Sheet& is = *after.sheets[s];
            QCOMPARE(is.layers.size(), was.layers.size());
            bool touched = false;
            for (std::size_t l = 0; l < was.layers.size(); ++l) {
                Layer expected = *was.layers[l];
                expected.objects = replacedOneByOne(expected.objects, by);
                Project a = emptyProject();
                Project b = a;
                a.sheets = {sheet(str("s1"), str("S"), {std::make_shared<const Layer>(expected)})};
                b.sheets = {sheet(str("s1"), str("S"), {is.layers[l]})};
                QVERIFY(sameContent(a, b));
                const auto ids = itemsOf([&] {
                    Project one = emptyProject();
                    one.sheets = {sheet(str("s1"), str("S"), {was.layers[l]})};
                    return one;
                }());
                const bool any = std::ranges::any_of(
                    ids, [&](const auto& item) { return by.contains(item.first); });
                QCOMPARE(is.layers[l] != was.layers[l], any); // what stays is shared
                touched = touched || any;
            }
            QCOMPARE(after.sheets[s] != before.sheets[s], touched);
        }
    }
    QVERIFY(inGroups > 100);
}

void TestManyObjects::replacementsRefused() {
    Project project = emptyProject();
    insertObject(project, str("l1"), 0, square(str("v1"), 0, 0));
    insertObject(project, str("l1"), 1, group(str("v2"), {square(str("v3"), 0, 0)}));
    const Project before = project;
    // One that is not there, and one that goes with the group around it.
    for (const Replacements& by :
         {Replacements{{str("v1"), {}}, {str("v9"), {}}},
          Replacements{{str("v2"), {}}, {str("v3"), {}}}, Replacements{{str("l1"), {}}}}) {
        QVERIFY(!replaceObjects(project, by));
        QVERIFY(project.sheets == before.sheets);
    }
    QVERIFY(replaceObjects(project, {}));
    QVERIFY(project.sheets == before.sheets);
}

void TestManyObjects::differences() {
    std::mt19937 random(31);
    for (int round = 0; round < 1500; ++round) {
        Project before = emptyProject();
        for (int i = 0; i < 30; ++i)
            randomEdit(before, random);
        Project after = before;
        for (auto i = int(random() % 12); i > 0; --i)
            randomEdit(after, random);
        // Reordered objects, and a layer on another sheet, which randomEdit() does not make.
        if (random() % 2) {
            const auto ids = layerIds(after);
            Layer changed = *findLayer(after, ids[random() % ids.size()])->layer;
            std::ranges::shuffle(changed.objects, random);
            replaceLayer(after, std::make_shared<const Layer>(std::move(changed)));
        }
        if (random() % 2 && after.sheets.size() > 1 && after.sheets[0]->layers.size() > 1) {
            Sheet from = *after.sheets[0];
            Sheet to = *after.sheets[1];
            to.layers.push_back(from.layers.back());
            from.layers.pop_back();
            from.activeLayer = from.layers.front()->id;
            replaceSheet(after, std::make_shared<const Sheet>(std::move(from)));
            replaceSheet(after, std::make_shared<const Sheet>(std::move(to)));
        }
        QCOMPARE(problems(after), QStringList());
        for (const auto& [a, b] : {std::pair(&before, &after), std::pair(&after, &before)}) {
            const Delta delta = difference(*a, *b);
            const ChangedIds ids = changedIds(delta);
            const ChangedIds expected = changesOf(*a, *b);
            QCOMPARE(ids.created, expected.created);
            QCOMPARE(ids.changed, expected.changed);
            QCOMPARE(ids.deleted, expected.deleted);
            const auto made = apply(*a, delta);
            QVERIFY(made && sameContent(*made, *b));
        }
    }
}

void TestManyObjects::time_data() {
    QTest::addColumn<QString>("kind");
    QTest::addColumn<int>("count");
    QTest::addColumn<int>("layers");
    QTest::addColumn<int>("perGroup");
#if defined(__SANITIZE_ADDRESS__)
    constexpr int kCount = 1500; // 20 times as slow, and there for the memory, not the time
#else
    constexpr int kCount = 12500;
#endif
    QTest::newRow("rectangles") << str(kPlain) << kCount << 1 << 1;
    QTest::newRow("ellipses") << str(kEllipses) << kCount << 1 << 1;
    QTest::newRow("round corners") << str(kRound) << kCount << 1 << 1;
    QTest::newRow("in groups") << str(kPlain) << kCount << 1 << 10;
    QTest::newRow("on 100 layers") << str(kPlain) << kCount << 100 << 1;
    QTest::newRow("four times as many") << str(kPlain) << 4 * kCount << 1 << 1;
}

// The aim is 50 ms each (HANDOFF section 7) in a release build. What is checked is only that
// the time does not grow with the square: with it, the largest would take minutes.
void TestManyObjects::time() {
    QFETCH(QString, kind);
    QFETCH(int, count);
    QFETCH(int, layers);
    QFETCH(int, perGroup);
    const Registry commands = registry();
    Session session(commands, manyShapes(kind, count, layers, perGroup));
    QStringList times;
    qint64 longest = 0;
    const auto run = [&](const char* name, QJsonObject arguments, const char* label) {
        arguments.insert(str("objects"), arguments.value(str("objects")).toString(str("all")));
        QElapsedTimer timer;
        timer.start();
        const std::clock_t before = std::clock();
        const auto reply = session.run(str(name), arguments, Author::Cli);
        const auto busy = qint64(std::clock() - before) * 1000 / CLOCKS_PER_SEC;
        const qint64 taken = timer.elapsed();
        if (!reply) {
            QTest::qFail(qPrintable(reply.error().message), __FILE__, __LINE__);
            return;
        }
        longest = std::max(longest, taken);
        times << QStringLiteral("%1 %2 (%3)").arg(str(label)).arg(taken).arg(busy);
    };
    // So that each command gets as many objects as the first.
    const auto undo = [&] { QVERIFY(session.run(str("project.undo"), {}, Author::Cli)); };
    const QJsonArray by{1.0, 2.0};
    const Id first = session.project().sheets[0]->layers[0]->objects[0]->id;
    run("transform.move", {{str("by"), by}}, "move");
    run("transform.move", {{str("by"), by}, {str("objects"), first}}, "move one");
    run("transform.rotate", {{str("angle"), 30.0}}, "turn");
    run("arrange.copy", {{str("by"), by}}, "copy");
    undo();
    run("arrange.copy", {{str("by"), by}, {str("to"), str("l1")}}, "copy to a layer");
    undo();
    if (layers == 1) {
        run("arrange.group", {}, "group");
        run("transform.move", {{str("by"), by}}, "move group");
        run("arrange.ungroup", {}, "ungroup");
    }
    run("arrange.convert-to-path", {}, "convert");
    run("arrange.delete", {}, "delete");
    qInfo("%d: ms (of processor time) for %s", count, qPrintable(times.join(str(", "))));
    QVERIFY2(longest < 30000, "took too long");
}

HOBEL_TEST_MAIN(TestManyObjects)
#include "tst_many_objects.moc"
