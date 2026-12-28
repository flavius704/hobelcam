// SPDX-License-Identifier: EUPL-1.2
#include "doc/document.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QSet>
#include <QTest>

#include <functional>
#include <random>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::emptyProject;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

Id id(const char* text) { return QString::fromLatin1(text); }

// l1 holds v1 and the group v2 = {v3, v4}. A second layer l2 holds v5.
Project sample() {
    Project project = emptyProject();
    project.next = {2, 3, 6};
    project.sheets = {sheet(id("s1"), QStringLiteral("Sheet 1"),
                            {layer(id("l1"), QStringLiteral("Layer 1"),
                                   {square(id("v1"), 0, 0),
                                    group(id("v2"), {square(id("v3"), 5, 5), square(id("v4"), 9, 9)})}),
                             layer(id("l2"), QStringLiteral("Layer 2"), {square(id("v5"), 1, 1)})})};
    return project;
}

QString list(const std::vector<Id>& ids) { return QStringList(ids.begin(), ids.end()).join(u' '); }

} // namespace

class TestDocument : public QObject {
    Q_OBJECT

private slots:
    void ids();
    void idKeys();
    void soundness();
    void finding();
    void editingSharesTheRest();
    void editingRefusesUnknownIds();
    void differenceOfOneChange();
    void differenceOfAMove();
    void childChangeLeavesGroupAlone();
    void sameDataIsNoChange();
    void unknownDataIsData();
    void differenceOrder();
    void applyRefusesWhatDoesNotFit();
    void listsHaveNoRoomToSpare();
    void randomEditsRoundTrip();
};

void TestDocument::ids() {
    for (const char* good : {"s1", "l3", "v128", "v9007199254740991"})
        QVERIFY2(isId(QString::fromLatin1(good)), good);
    for (const char* bad : {"", "v", "v0", "v012", "x1", "V1", "v-1", "v1a", "v 1",
                            "v9007199254740992", "v99999999999999999"})
        QVERIFY2(!isId(QString::fromLatin1(bad)), bad);
    QCOMPARE(kindOf(id("s4")), IdKind::Sheet);
    QCOMPARE(kindOf(id("l4")), IdKind::Layer);
    QCOMPARE(kindOf(id("v4")), IdKind::Object);
}

void TestDocument::idKeys() {
    // The keys must sort as the texts do: in ASCII order, "v10" before "v9".
    std::vector<Id> ids;
    for (const char* letter : {"s", "l", "v"}) {
        for (std::int64_t n = 1; n <= 1200; ++n)
            ids.push_back(id(letter) + QString::number(n));
        for (std::int64_t n = 10; n < kLastIdNumber / 10; n *= 10)
            for (const std::int64_t near : {n - 1, n, n + 1, 9 * n})
                ids.push_back(id(letter) + QString::number(near));
        for (const std::int64_t n : {kLastIdNumber - 1, kLastIdNumber})
            ids.push_back(id(letter) + QString::number(n));
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    QVERIFY(idKey(ids.front()) > 0);
    for (std::size_t i = 1; i < ids.size(); ++i)
        QVERIFY2(idKey(ids[i - 1]) < idKey(ids[i]), qPrintable(ids[i - 1] + u' ' + ids[i]));
}

void TestDocument::soundness() {
    QVERIFY2(problems(sample()).isEmpty(), qPrintable(problems(sample()).join(u'\n')));

    const auto broken = [](auto change) {
        Project project = sample();
        change(project);
        return problems(project);
    };
    QVERIFY(!broken([](Project& p) { p.next.object = 5; }).isEmpty()); // v5 is not below
    QVERIFY(!broken([](Project& p) { p.sheets.clear(); }).isEmpty());
    QVERIFY(!broken([](Project& p) {
                replaceObject(p, square(id("v1"), 0, 0));
                insertObject(p, id("l2"), 0, square(id("v1"), 3, 3)); // twice
            }).isEmpty());
    QVERIFY(!broken([](Project& p) {
                auto s = std::make_shared<Sheet>(*p.sheets[0]);
                s->activeLayer = id("l9");
                p.sheets[0] = s;
            }).isEmpty());
    QVERIFY(!broken([](Project& p) { insertObject(p, id("l1"), 0, group(id("v1"), {})); })
                 .isEmpty());
    QVERIFY(!broken([](Project& p) {
                replaceObject(p, std::make_shared<const Object>(Object{id("v1"), Path{}, {}}));
            }).isEmpty());
    QVERIFY(!broken([](Project& p) { insertObject(p, id("l1"), 0, square(id("l7"), 0, 0)); })
                 .isEmpty());
    QVERIFY(!broken([](Project& p) {
                auto s = std::make_shared<Sheet>(*p.sheets[0]);
                s->size.width = 0;
                p.sheets[0] = s;
            }).isEmpty());
    // The largest size and counter still pass, one beyond does not.
    const auto withSize = [](double height) {
        return [height](Project& p) {
            auto s = std::make_shared<Sheet>(*p.sheets[0]);
            s->size.height = height;
            p.sheets[0] = s;
        };
    };
    QVERIFY(broken(withSize(kLargestDimension)).isEmpty());
    QVERIFY(!broken(withSize(std::nextafter(kLargestDimension, 2e6))).isEmpty());
    QVERIFY(!broken([](Project& p) { p.defaultSize.width = 1e7; }).isEmpty());
    QVERIFY(broken([](Project& p) { p.next.layer = kLastIdNumber; }).isEmpty());
    QVERIFY(!broken([](Project& p) { p.next.layer = kLastIdNumber + 1; }).isEmpty());
}

void TestDocument::finding() {
    const Project project = sample();
    QCOMPARE(findSheet(project, id("s1"))->name, QStringLiteral("Sheet 1"));
    QVERIFY(!findSheet(project, id("s2")));
    QCOMPARE(findLayer(project, id("l2"))->layer->name, QStringLiteral("Layer 2"));
    QVERIFY(!findLayer(project, id("v1")));

    const auto v4 = findObject(project, id("v4"));
    QVERIFY(v4);
    QCOMPARE(v4->layer->id, id("l1"));
    QCOMPARE(v4->group->id, id("v2"));
    QCOMPARE(v4->position, std::size_t(1));
    QCOMPARE(v4->object->id, id("v4"));
    const auto v5 = findObject(project, id("v5"));
    QVERIFY(!v5->group);
    QCOMPARE(v5->layer->id, id("l2"));
    QVERIFY(!findObject(project, id("v6")));
}

void TestDocument::editingSharesTheRest() {
    const Project before = sample();
    Project after = before;
    QVERIFY(replaceObject(after, square(id("v3"), 7, 7)));
    // The path down to v3 is new, the rest is shared.
    QVERIFY(after.sheets[0] != before.sheets[0]);
    QVERIFY(after.sheets[0]->layers[0] != before.sheets[0]->layers[0]);
    QCOMPARE(after.sheets[0]->layers[1], before.sheets[0]->layers[1]);
    QCOMPARE(after.sheets[0]->layers[0]->objects[0], before.sheets[0]->layers[0]->objects[0]);
    QCOMPARE(findObject(after, id("v4"))->object, findObject(before, id("v4"))->object);
    // And the first version is as it was.
    QCOMPARE(std::get<Path>(findObject(before, id("v3"))->object->content).contours[0].start(),
             geom::Vec2(5, 5));

    QVERIFY(insertObject(after, id("v2"), 99, square(id("v6"), 0, 0)));
    after.next.object = 7;
    QCOMPARE(findObject(after, id("v6"))->position, std::size_t(2));
    QVERIFY(insertObject(after, id("l2"), 0, square(id("v7"), 0, 0)));
    after.next.object = 8;
    QCOMPARE(findObject(after, id("v7"))->position, std::size_t(0));
    QVERIFY(removeItem(after, id("v2")));
    QVERIFY(!findObject(after, id("v3")));
    QVERIFY(removeItem(after, id("l2")));
    QVERIFY(!findObject(after, id("v7")));
    QVERIFY(removeItem(after, id("s1")));
    QVERIFY(after.sheets.empty());
    QVERIFY(problems(before).isEmpty());
}

void TestDocument::editingRefusesUnknownIds() {
    const Project before = sample();
    Project after = before;
    QVERIFY(!replaceObject(after, square(id("v9"), 0, 0)));
    QVERIFY(!replaceLayer(after, layer(id("l9"), QStringLiteral("x"))));
    QVERIFY(!replaceSheet(after, sheet(id("s9"), QStringLiteral("x"), {layer(id("l1"), {})})));
    QVERIFY(!insertObject(after, id("l9"), 0, square(id("v9"), 0, 0)));
    QVERIFY(!insertObject(after, id("v1"), 0, square(id("v9"), 0, 0))); // not a group
    QVERIFY(!insertObject(after, id("s1"), 0, square(id("v9"), 0, 0)));
    QVERIFY(!insertObject(after, id("nonsense"), 0, square(id("v9"), 0, 0)));
    QVERIFY(!removeItem(after, id("v9")));
    QVERIFY(!removeItem(after, id("")));
    // Nothing was copied on the way.
    QCOMPARE(after.sheets, before.sheets);
}

void TestDocument::differenceOfOneChange() {
    const Project before = sample();
    Project after = before;
    replaceObject(after, square(id("v5"), 3, 3));
    insertObject(after, id("l1"), 0, square(id("v6"), 0, 0));
    removeItem(after, id("v1"));
    after.next.object = 7;

    const Delta delta = difference(before, after);
    QVERIFY(!delta.project);
    QVERIFY(delta.sheets.empty());
    QCOMPARE(delta.layers.size(), std::size_t(1)); // l1: its list of objects changed
    QCOMPARE(delta.layers[0]->id, id("l1"));
    QCOMPARE(delta.objects.size(), std::size_t(2));
    QCOMPARE(delta.next, after.next);
    const ChangedIds ids = changedIds(delta);
    QCOMPARE(list(ids.created), QStringLiteral("v6"));
    QCOMPARE(list(ids.changed), QStringLiteral("l1 v5"));
    QCOMPARE(list(ids.deleted), QStringLiteral("v1"));
    QVERIFY(sameContent(*apply(before, delta), after));
}

void TestDocument::differenceOfAMove() {
    const Project before = sample();
    Project after = before;
    const ObjectPtr v3 = findObject(before, id("v3"))->object;
    removeItem(after, id("v3"));
    insertObject(after, id("l2"), 1, v3);
    const ChangedIds ids = changedIds(difference(before, after));
    // The object itself is the same, but it is somewhere else.
    QCOMPARE(list(ids.changed), QStringLiteral("l2 v2 v3"));
    QVERIFY(ids.created.empty());
    QVERIFY(ids.deleted.empty());
    QVERIFY(sameContent(*apply(before, difference(before, after)), after));
}

void TestDocument::childChangeLeavesGroupAlone() {
    const Project before = sample();
    Project after = before;
    replaceObject(after, square(id("v4"), 1, 2));
    const Delta delta = difference(before, after);
    QCOMPARE(list(changedIds(delta).changed), QStringLiteral("v4"));
    QVERIFY(sameContent(*apply(before, delta), after));
}

void TestDocument::sameDataIsNoChange() {
    const Project before = sample();
    Project after = before;
    // New objects with the same data, and the containers above them copied.
    replaceObject(after, square(id("v3"), 5, 5));
    replaceLayer(after, std::make_shared<Layer>(*findLayer(after, id("l2"))->layer));
    QVERIFY(after.sheets != before.sheets);
    QVERIFY(difference(before, after).empty());
    QVERIFY(sameContent(before, after));
}

void TestDocument::unknownDataIsData() {
    // No command reads these, but a save must write them, so changing them is a change.
    const Project before = sample();
    const Attribute marker{QStringLiteral("urn:x"), QStringLiteral("mark"), QStringLiteral("1")};
    const Members member{{QStringLiteral("future"), "1.0"}};
    const auto changed = [&](const std::function<void(Project&)>& edit) {
        Project after = before;
        edit(after);
        if (sameContent(before, after))
            return QStringLiteral("no change");
        const Delta delta = difference(before, after);
        const auto rebuilt = apply(before, delta);
        if (!rebuilt || !sameContent(*rebuilt, after))
            return QStringLiteral("apply failed");
        return delta.project ? QStringLiteral("project") : list(changedIds(delta).changed);
    };
    const auto editObject = [](Project& p, const std::function<void(Object&)>& edit) {
        Object object = *findObject(p, id("v1"))->object;
        edit(object);
        replaceObject(p, std::make_shared<const Object>(std::move(object)));
    };
    const auto editLayer = [](Project& p, const std::function<void(Layer&)>& edit) {
        Layer layer = *findLayer(p, id("l2"))->layer;
        edit(layer);
        replaceLayer(p, std::make_shared<const Layer>(std::move(layer)));
    };
    QCOMPARE(changed([&](Project& p) {
                 editObject(p, [&](Object& o) { o.unknown.push_back(marker); });
             }),
             QStringLiteral("v1"));
    QCOMPARE(changed([&](Project& p) {
                 editObject(p, [&](Object& o) { std::get<Path>(o.content).unknownParams = member; });
             }),
             QStringLiteral("v1"));
    QCOMPARE(changed([&](Project& p) { editLayer(p, [&](Layer& l) { l.unknown = member; }); }),
             QStringLiteral("l2"));
    QCOMPARE(changed([&](Project& p) {
                 editLayer(p, [&](Layer& l) { l.unknownAttributes.push_back(marker); });
             }),
             QStringLiteral("l2"));
    QCOMPARE(changed([&](Project& p) {
                 Sheet sheet = *p.sheets[0];
                 sheet.unknown = member;
                 replaceSheet(p, std::make_shared<const Sheet>(std::move(sheet)));
             }),
             QStringLiteral("s1"));
    QCOMPARE(changed([&](Project& p) { p.unknown = member; }), QStringLiteral("project"));
    for (Attributes Sheet::* const place : {&Sheet::rootAttributes, &Sheet::wrapperAttributes})
        QCOMPARE(changed([&](Project& p) {
                     Sheet sheet = *p.sheets[0];
                     (sheet.*place).push_back(marker);
                     replaceSheet(p, std::make_shared<const Sheet>(std::move(sheet)));
                 }),
                 QStringLiteral("s1"));
    QCOMPARE(changed([&](Project& p) { p.unknownNext = member; }), QStringLiteral("project"));
    QCOMPARE(changed([&](Project& p) { p.unknownManifest = member; }), QStringLiteral("project"));
    QCOMPARE(changed([&](Project& p) { p.extensions[QStringLiteral("x/y")] = "z"; }),
             QStringLiteral("project"));
}

void TestDocument::differenceOrder() {
    // ASCII order: v10 before v9.
    Project before = emptyProject();
    Project after = before;
    for (int i = 1; i <= 10; ++i)
        insertObject(after, id("l1"), 99, square(QStringLiteral("v%1").arg(i), i, 0));
    after.next.object = 11;
    const ChangedIds ids = changedIds(difference(before, after));
    QCOMPARE(list(ids.created),
             QStringLiteral("v1 v10 v2 v3 v4 v5 v6 v7 v8 v9"));
    QCOMPARE(list(ids.changed), QStringLiteral("l1"));

    // Project data has no id.
    Project renamed = before;
    renamed.name = QStringLiteral("Other");
    const Delta delta = difference(before, renamed);
    QVERIFY(delta.project);
    QVERIFY(!delta.empty());
    const ChangedIds none = changedIds(delta);
    QVERIFY(none.created.empty() && none.changed.empty() && none.deleted.empty());
    QCOMPARE(apply(before, delta)->name, QStringLiteral("Other"));
}

void TestDocument::applyRefusesWhatDoesNotFit() {
    const Project before = sample();
    Project after = before;
    insertObject(after, id("l1"), 0, square(id("v6"), 0, 0));
    after.next.object = 7;
    const Delta good = difference(before, after);
    QVERIFY(apply(before, good));

    Delta noPlace = good; // v6 is created, but no layer lists it
    noPlace.layers.clear();
    QVERIFY(!apply(before, noPlace));

    Delta noRecord = good; // l1 lists v6, but there is no record of it
    noRecord.objects.clear();
    QVERIFY(!apply(before, noRecord));

    Delta deletedButListed = good;
    deletedButListed.deleted.push_back(id("v1"));
    QVERIFY(!apply(before, deletedButListed));

    Delta lost; // v5 is gone from l2 but not deleted
    lost.layers.push_back(layer(id("l2"), QStringLiteral("Layer 2")));
    lost.next = before.next;
    QVERIFY(!apply(before, lost));
    lost.deleted.push_back(id("v5"));
    QVERIFY(apply(before, lost));

    Delta unknownDeleted;
    unknownDeleted.deleted.push_back(id("v77"));
    unknownDeleted.next = before.next;
    QVERIFY(!apply(before, unknownDeleted));

    QVERIFY(!apply(after, good)); // v6 would be there twice
}

void TestDocument::listsHaveNoRoomToSpare() {
    Project project = sample();
    QCOMPARE(test::roomToSpare(project), std::size_t(0));
    for (const char* into : {"l1", "v2"}) {
        const Project before = project;
        for (int i = 0; i < 20; ++i) {
            const QString made = QStringLiteral("v%1").arg(project.next.object++);
            QVERIFY(insertObject(project, id(into), std::size_t(i / 2), square(made, 0, 0)));
            QCOMPARE(test::roomToSpare(project), std::size_t(0));
        }
        const auto applied = apply(before, difference(before, project));
        QVERIFY(applied);
        QVERIFY(sameContent(*applied, project));
        QCOMPARE(test::roomToSpare(*applied), std::size_t(0));
    }
    // One less, and one replaced by several, first and last in its list.
    for (const char* gone : {"v1", "v3", "v5"}) {
        const Id second = QStringLiteral("v%1").arg(project.next.object++);
        const Id third = QStringLiteral("v%1").arg(project.next.object++);
        QVERIFY(replaceObjects(
            project,
            {{id(gone), {square(id(gone), 1, 1), square(second, 2, 2), square(third, 3, 3)}}}));
        QCOMPARE(test::roomToSpare(project), std::size_t(0));
        QVERIFY(removeItem(project, id(gone)));
        QCOMPARE(test::roomToSpare(project), std::size_t(0));
    }
}

void TestDocument::randomEditsRoundTrip() {
    std::mt19937 random(20261222);
    int edits = 0;
    for (int round = 0; round < 300; ++round) {
        Project before = emptyProject();
        // Start from some content, then compare after up to five more edits.
        for (int i = 0; i < 12; ++i)
            test::randomEdit(before, random);
        QVERIFY2(problems(before).isEmpty(), qPrintable(problems(before).join(u'\n')));
        Project after = before;
        const int count = 1 + int(random() % 5);
        for (int i = 0; i < count; ++i)
            edits += test::randomEdit(after, random) ? 1 : 0;
        QVERIFY2(problems(after).isEmpty(), qPrintable(problems(after).join(u'\n')));

        const Delta delta = difference(before, after);
        const auto applied = apply(before, delta);
        QVERIFY(applied);
        QVERIFY(sameContent(*applied, after));
        QCOMPARE(delta.empty(), sameContent(before, after) || [&] {
            Project same = before;
            same.next = after.next;
            return sameContent(same, after);
        }());

        // Each id in one list only, and each list in order.
        const ChangedIds ids = changedIds(delta);
        QSet<Id> all;
        for (const auto* ids_ : {&ids.created, &ids.changed, &ids.deleted}) {
            QVERIFY(std::is_sorted(ids_->begin(), ids_->end()));
            for (const Id& i : *ids_) {
                QVERIFY2(!all.contains(i), qPrintable(i));
                all.insert(i);
            }
        }
        // Created and deleted ids are exactly those that appear and disappear.
        const auto everything = [](const Project& p) {
            QSet<Id> set;
            for (const SheetPtr& s : p.sheets)
                set.insert(s->id);
            for (const Id& i : test::layerIds(p))
                set.insert(i);
            for (const Id& i : test::objectIds(p))
                set.insert(i);
            return set;
        };
        const QSet<Id> was = everything(before), is = everything(after);
        QCOMPARE(QSet<Id>(ids.created.begin(), ids.created.end()), is - was);
        QCOMPARE(QSet<Id>(ids.deleted.begin(), ids.deleted.end()), was - is);
    }
    QVERIFY(edits > 600);
}

HOBEL_TEST_MAIN(TestDocument)
#include "tst_document.moc"
