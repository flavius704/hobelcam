// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own test of layer.move-objects and arrange.reorder: random calls against a plain
// model of lists, with what is undone, redone and read back from the journal.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QTest>

#include <algorithm>
#include <map>
#include <random>
#include <set>

using namespace hobel;
using namespace hobel::doc;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        if (!addStructureCommands(made) || !addArrangeCommands(made))
            qFatal("The commands do not follow the registry rules");
        return made;
    }();
    return r;
}

struct Place {
    int sheet = 0;
    bool locked = false;
    std::vector<Id> objects;
};
using Model = std::map<Id, Place>;

Model modelOf(const Project& project) {
    Model model;
    int number = 0;
    for (const auto& sheet : project.sheets) {
        ++number;
        for (const auto& layer : sheet->layers) {
            Place place{number, layer->locked, {}};
            for (const auto& object : layer->objects)
                place.objects.push_back(object->id);
            model.emplace(layer->id, std::move(place));
        }
    }
    return model;
}

QString text(const Model& model) {
    QString all;
    for (const auto& [id, place] : model)
        all +=
            id + u':' + QStringList(place.objects.begin(), place.objects.end()).join(u',') + u' ';
    return all;
}

bool has(const Place& place, const Id& id) {
    return std::ranges::count(place.objects, id) > 0;
}

// What the call should do: the ids that move, or nothing if it is to be refused.
std::optional<std::set<Id>> move(Model& model, const std::set<Id>& chosen, const Id& to) {
    Place& target = model.at(to);
    std::set<Id> moved;
    for (const auto& [id, place] : model)
        for (const Id& object : place.objects) {
            if (!chosen.contains(object))
                continue;
            if (place.locked || place.sheet != target.sheet)
                return std::nullopt;
            if (id != to)
                moved.insert(object);
        }
    if (!moved.empty() && target.locked)
        return std::nullopt;
    return moved;
}

} // namespace

class ReviewMoveReorder : public QObject {
    Q_OBJECT

private slots:
    void randomCalls() {
        std::mt19937 random(20261228);
        const auto below = [&](std::size_t n) {
            return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
        };
        int refused = 0, moved = 0, idle = 0;
        for (int round = 0; round < 150; ++round) {
            // Two sheets of three layers, some objects are groups.
            Project project;
            project.name = str("Random");
            project.defaultSize = {600.0, 400.0};
            int objects = 0, layers = 0;
            for (int s = 1; s <= 2; ++s) {
                std::vector<LayerPtr> of;
                for (int l = 0; l < 3; ++l) {
                    std::vector<ObjectPtr> inside;
                    for (std::size_t i = below(5); i > 0; --i) {
                        const Id id = QStringLiteral("v%1").arg(++objects);
                        if (below(4) != 0) {
                            inside.push_back(test::square(id, objects, 0));
                            continue;
                        }
                        inside.push_back(test::group(
                            id, {test::square(QStringLiteral("v%1").arg(objects + 1), 1, 1),
                                 test::square(QStringLiteral("v%1").arg(objects + 2), 3, 1)}));
                        objects += 2;
                    }
                    ++layers;
                    of.push_back(test::layer(QStringLiteral("l%1").arg(layers),
                                             QStringLiteral("Layer %1").arg(layers), inside));
                }
                project.sheets.push_back(test::sheet(QStringLiteral("s%1").arg(s),
                                                     QStringLiteral("Sheet %1").arg(s), of));
            }
            project.next = {3, layers + 1, objects + 1};
            Session session(registry(), project);
            Session journal(registry(), project);
            const auto follow = [&] {
                return !session.lastCommit() || journal.replay(*session.lastCommit());
            };
            for (int step = 0; step < 25; ++step) {
                Model expected = modelOf(session.project());
                const Project before = session.project();
                std::vector<Id> all;
                for (const auto& [id, place] : expected)
                    all.insert(all.end(), place.objects.begin(), place.objects.end());
                const Id layer = QStringLiteral("l%1").arg(1 + below(6));
                if (below(6) == 0) {
                    QVERIFY(session.run(str("layer.lock"),
                                        {{str("id"), layer}, {str("locked"), below(3) == 0}},
                                        Author::Cli));
                    QVERIFY(follow());
                    continue;
                }
                if (all.empty())
                    break;
                // In any order, and some twice. Mostly from one sheet.
                std::set<Id> chosen;
                QStringList named;
                const int sheet = 1 + int(below(2));
                for (std::size_t i = 1 + below(5); i > 0; --i) {
                    const Id& id = all[below(all.size())];
                    const bool isThere = std::ranges::any_of(expected, [&](const auto& one) {
                        return one.second.sheet == sheet && has(one.second, id);
                    });
                    if (!isThere && below(8) != 0)
                        continue;
                    chosen.insert(id);
                    named << id;
                }
                if (named.isEmpty())
                    continue;
                const QString objectsArgument = named.join(u' ');
                std::optional<std::set<Id>> goes;
                Result<Reply> reply = Error{};
                if (below(2) == 0) {
                    goes = move(expected, chosen, layer);
                    if (goes) {
                        // Document order: by sheet, layer and place.
                        std::vector<Id> onTop;
                        for (const auto& [id, place] : Model(expected)) {
                            for (const Id& object : place.objects)
                                if (goes->contains(object))
                                    onTop.push_back(object);
                            std::erase_if(expected.at(id).objects,
                                          [&](const Id& object) { return goes->contains(object); });
                        }
                        auto& target = expected.at(layer).objects;
                        target.insert(target.end(), onTop.begin(), onTop.end());
                    }
                    reply = session.run(str("layer.move-objects"),
                                        {{str("objects"), objectsArgument}, {str("to"), layer}},
                                        Author::Cli);
                } else {
                    goes.emplace();
                    const bool isFront = below(2) == 0;
                    for (auto& [id, place] : expected) {
                        if (std::ranges::none_of(
                                place.objects, [&](const Id& one) { return chosen.contains(one); }))
                            continue;
                        if (place.locked) {
                            goes.reset();
                            break;
                        }
                        const std::vector<Id> old = place.objects;
                        std::ranges::stable_partition(place.objects, [&](const Id& one) {
                            return chosen.contains(one) != isFront;
                        });
                        for (std::size_t i = 0; i < old.size(); ++i)
                            if (chosen.contains(old[i]) &&
                                std::ranges::find(place.objects, old[i]) - place.objects.begin() !=
                                    std::ptrdiff_t(i))
                                goes->insert(old[i]);
                    }
                    reply = session.run(str("arrange.reorder"),
                                        {{str("objects"), objectsArgument},
                                         {str("to"), str(isFront ? "front" : "back")}},
                                        Author::Cli);
                }
                if (!goes) {
                    ++refused;
                    QVERIFY(!reply);
                    QVERIFY(sameContent(session.project(), before));
                    QVERIFY(!session.lastCommit());
                    continue;
                }
                QVERIFY2(reply, qPrintable(objectsArgument));
                QCOMPARE(reply.value().value.value(str("moved")).toInt(), int(goes->size()));
                QCOMPARE(text(modelOf(session.project())), text(expected));
                QCOMPARE(bool(session.lastCommit()), !goes->empty());
                (goes->empty() ? idle : moved)++;
                QVERIFY(follow());
                QVERIFY(sameContent(journal.project(), session.project()));
                if (goes->empty())
                    continue;
                const Project after = session.project();
                QVERIFY(session.run(str("project.undo"), {}, Author::Cli));
                QVERIFY(follow());
                QVERIFY(sameContent(session.project(), before));
                QVERIFY(sameContent(journal.project(), before));
                if (below(2) == 0)
                    continue;
                QVERIFY(session.run(str("project.redo"), {}, Author::Cli));
                QVERIFY(follow());
                QVERIFY(sameContent(session.project(), after));
                QVERIFY(sameContent(journal.project(), after));
            }
        }
        qInfo() << refused << "refused," << moved << "moved," << idle << "idle";
        QVERIFY(refused > 100 && moved > 500 && idle > 50);
    }
};

HOBEL_TEST_MAIN(ReviewMoveReorder)
#include "review_move_reorder.moc"
