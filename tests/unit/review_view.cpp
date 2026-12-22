// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-35. The bytes are put together here from docs/protocol.md,
// "View stream", without the helpers of tst_view.
#include "doc/document.h"
#include "proto/message.h"
#include "proto/view.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <new>
#include <random>
#include <set>

using namespace hobel;
using namespace hobel::proto;
using Step = ViewReader::Step;

// Counts what the program asks for, to see what a small damaged update costs a window.
static std::size_t s_requested = 0;
// Through a pointer, or GCC inlines free() next to new and warns of a mismatch.
static void (*volatile s_free)(void*) = std::free;
void* operator new(std::size_t size) {
    s_requested += size;
    if (void* memory = std::malloc(size ? size : 1))
        return memory;
    throw std::bad_alloc();
}
// Qt uses this one too, and AddressSanitizer wants both halves of a pair from one place.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    s_requested += size;
    return std::malloc(size ? size : 1);
}
void operator delete(void* memory) noexcept {
    s_free(memory);
}
void operator delete(void* memory, std::size_t) noexcept {
    s_free(memory);
}

namespace {

QString id(char letter, int number) {
    return QLatin1Char(letter) + QString::number(number);
}

struct Bytes {
    QByteArray data;
    Bytes& integer(quint64 value, int size) {
        for (int i = 0; i < size; ++i)
            data.append(char(value >> (8 * i) & 0xFF));
        return *this;
    }
    Bytes& name(const QString& text) {
        data.append(char(text.size())).append(text.toLatin1());
        return *this;
    }
    Bytes& hex(const char* digits) {
        data.append(QByteArray::fromHex(digits));
        return *this;
    }
};

// An open line from (x, 0) to (1, -2). x is 0, 1 or 2.
constexpr const char* kReal[] = {"0000000000000000", "000000000000f03f", "0000000000000040"};
void addLine(Bytes& bytes, int x) {
    bytes.hex("00").hex(kReal[x]).hex(kReal[0]).integer(1, 4);
    bytes.hex("01").hex(kReal[1]).hex("00000000000000c0");
}

struct Item {
    int object;
    int layer;
    quint32 order;
};

void addItem(Bytes& bytes, const Item& item, int x) {
    bytes.name(id('v', item.object)).name(id('l', item.layer)).integer(item.order, 4).integer(1, 4);
    addLine(bytes, x);
}

QByteArray chunkOf(quint64 revision, quint32 index, const QByteArray& records) {
    return Bytes().integer(revision, 8).integer(index, 4).data + records;
}

QJsonObject beginOf(int revision, const QJsonValue& base, int chunks,
                    const std::vector<int>& layers, const std::vector<int>& remove = {}) {
    QJsonArray layerList;
    for (const int number : layers)
        layerList.append(QJsonObject{{QStringLiteral("id"), id('l', number)},
                                     {QStringLiteral("name"), QStringLiteral("Oak")},
                                     {QStringLiteral("colour"), QStringLiteral("#704020")},
                                     {QStringLiteral("visible"), true},
                                     {QStringLiteral("locked"), false}});
    QJsonArray gone;
    for (const int number : remove)
        gone.append(id('v', number));
    const QJsonObject sheet{{QStringLiteral("id"), QStringLiteral("s1")},
                            {QStringLiteral("name"), QStringLiteral("Sign")},
                            {QStringLiteral("width"), 300},
                            {QStringLiteral("height"), 200},
                            {QStringLiteral("active"), id('l', layers.front())},
                            {QStringLiteral("layers"), layerList}};
    return {{QStringLiteral("revision"), revision},
            {QStringLiteral("base"), base},
            {QStringLiteral("chunks"), chunks},
            {QStringLiteral("sheets"), QJsonArray{sheet}},
            {QStringLiteral("remove"), gone}};
}

QJsonObject endOf(int revision) {
    return {{QStringLiteral("revision"), revision}};
}

Step give(ViewReader& reader, const QJsonObject& begin, const QByteArray& records) {
    const int revision = begin.value(u"revision").toInt();
    if (const Step step = reader.begin(begin); step != Step::Reading)
        return step;
    if (!records.isEmpty())
        if (const Step step = reader.chunk(chunkOf(quint64(revision), 0, records));
            step != Step::Reading)
            return step;
    return reader.end(endOf(revision));
}

// ---- Projects

doc::ObjectPtr lineObject(int number, int x) {
    doc::Path path;
    path.contours.push_back(*geom::ContourBuilder({double(x), 0}).lineTo({1, -2}).open());
    return std::make_shared<const doc::Object>(doc::Object{id('v', number), std::move(path), {}});
}

doc::ObjectPtr groupObject(int number, std::vector<doc::ObjectPtr> children) {
    return std::make_shared<const doc::Object>(
        doc::Object{id('v', number), doc::Group{std::move(children)}, {}});
}

doc::LayerPtr layerOf(int number, std::vector<doc::ObjectPtr> objects) {
    doc::Layer layer;
    layer.id = id('l', number);
    layer.name = QStringLiteral("Oak");
    layer.colour = {0x0A, 0x40, 0x20};
    layer.objects = std::move(objects);
    return std::make_shared<const doc::Layer>(std::move(layer));
}

doc::SheetPtr sheetOf(int number, std::vector<doc::LayerPtr> layers) {
    doc::Sheet sheet;
    sheet.id = id('s', number);
    sheet.name = QStringLiteral("Sign");
    sheet.size = {300, 200};
    sheet.activeLayer = layers.front()->id;
    sheet.layers = std::move(layers);
    return std::make_shared<const doc::Sheet>(std::move(sheet));
}

ProjectRevision revisionOf(std::int64_t number, std::vector<doc::SheetPtr> sheets) {
    doc::Project project;
    project.name = QStringLiteral("Job");
    project.next = {100, 100, 100};
    project.sheets = std::move(sheets);
    return {number, std::make_shared<const doc::Project>(std::move(project))};
}

QJsonObject paramsOf(const QByteArray& payload) {
    const auto read = readFromHost(payload);
    const auto* note = std::get_if<Notification>(&read);
    return note ? note->params : QJsonObject();
}

QByteArray recordsOf(ViewUpdate& update, quint64 revision) {
    QByteArray records;
    for (quint32 index = 0; auto chunk = update.nextChunk(); ++index) {
        if (chunk->first(12) != chunkOf(revision, index, {}))
            return "wrong head";
        records += chunk->sliced(12);
    }
    return records;
}

// Ids on every layer of the view, with ' for the ones that came with x = 1.
QString shown(const ViewPtr& view) {
    QStringList layers;
    for (const ViewSheet& sheet : view->sheets)
        for (const ViewLayer& layer : sheet.layers) {
            QString text = layer.id + u':';
            for (const DrawablePtr& drawable : layer.drawables)
                text +=
                    u' ' + drawable->id +
                    (drawable->contours.at(0).start().x == 1.0 ? QStringLiteral("'") : QString());
            layers << text;
        }
    return layers.join(u", ");
}

// ---- What the protocol says about the end of an update, step by step

using Layers = std::map<int, std::vector<int>>; // the objects of each layer

std::optional<Layers> expected(const Layers& old, const std::vector<int>& layers,
                               const std::vector<int>& remove, const std::vector<Item>& items) {
    std::set<int> present;
    for (const auto& [layer, objects] : old)
        present.insert(objects.begin(), objects.end());
    std::set<int> left; // removed or sent again
    for (const int object : remove)
        if (!present.contains(object) || !left.insert(object).second)
            return std::nullopt;
    for (const Item& item : items)
        if (!left.insert(item.object).second)
            return std::nullopt;
    std::map<int, std::map<quint32, int>> places;
    for (const int layer : layers) {
        places[layer];
        if (const auto was = old.find(layer); was != old.end())
            for (std::size_t i = 0; i < was->second.size(); ++i)
                if (!left.contains(was->second[i]))
                    places[layer][quint32(i)] = was->second[i];
    }
    for (const Item& item : items)
        if (!places.contains(item.layer) ||
            !places[item.layer].emplace(item.order, item.object).second)
            return std::nullopt;
    Layers result;
    for (const auto& [layer, orders] : places) {
        result[layer];
        for (const auto& [order, object] : orders) {
            if (order != result[layer].size())
                return std::nullopt;
            result[layer].push_back(object);
        }
    }
    return result;
}

} // namespace

class ReviewView : public QObject {
    Q_OBJECT

private slots:
    // v2 goes to another layer, v5 comes from a sheet that is removed, v6 goes with it, and v7
    // is a new group with a group inside. v1 stays.
    void differenceByHand() {
        const auto v1 = lineObject(1, 0), v2 = lineObject(2, 0), v3 = lineObject(3, 0),
                   v4 = lineObject(4, 0), v5 = lineObject(5, 0), v6 = lineObject(6, 0);
        const auto before = revisionOf(7, {sheetOf(1, {layerOf(1, {v1, v2, v3}), layerOf(2, {v4})}),
                                           sheetOf(2, {layerOf(3, {v5, v6})})});
        const auto v7 = groupObject(
            7, {lineObject(8, 1), groupObject(9, {lineObject(10, 2)}), lineObject(11, 0)});
        const auto after = revisionOf(
            0x1FFFFFFFFFFFFF, {sheetOf(1, {layerOf(2, {v2, v4}), layerOf(1, {v1, v3, v5, v7})})});
        auto update = ViewUpdate::between(&before, after);
        QVERIFY(update && !update->isFull());
        const QJsonObject begin = paramsOf(update->begin());
        QCOMPARE(begin.value(u"base").toInt(), 7);
        QCOMPARE(begin.value(u"revision").toInteger(), 0x1FFFFFFFFFFFFF);
        QCOMPARE(begin.value(u"remove"), QJsonArray{QStringLiteral("v6")});
        QCOMPARE(begin.value(u"sheets").toArray().size(), 1);
        QVERIFY(update->begin().contains("#0A4020"));
        Bytes records;
        addItem(records, {2, 2, 0}, 0);
        addItem(records, {4, 2, 1}, 0);
        addItem(records, {3, 1, 1}, 0);
        addItem(records, {5, 1, 2}, 0);
        records.hex("027637026c31").integer(3, 4).integer(3, 4);
        addLine(records, 1);
        addLine(records, 2);
        addLine(records, 0);
        QCOMPARE(recordsOf(*update, 0x1FFFFFFFFFFFFF).toHex(), records.data.toHex());
    }

    // A layer that goes to another sheet as it is needs no records.
    void layerToAnotherSheet() {
        const auto moved = layerOf(2, {lineObject(1, 0), lineObject(2, 0)});
        const auto before =
            revisionOf(1, {sheetOf(1, {layerOf(1, {}), moved}), sheetOf(2, {layerOf(3, {})})});
        const auto after =
            revisionOf(2, {sheetOf(2, {moved, layerOf(3, {})}), sheetOf(1, {layerOf(1, {})})});
        ViewReader reader;
        for (const ProjectRevision* base :
             {static_cast<const ProjectRevision*>(nullptr), &before}) {
            auto update = *ViewUpdate::between(base, base ? after : before);
            QCOMPARE(update.chunks(), base ? 0 : 1);
            QVERIFY(reader.begin(paramsOf(update.begin())) == Step::Reading);
            while (const auto chunk = update.nextChunk())
                QVERIFY(reader.chunk(*chunk) == Step::Reading);
            QVERIFY(reader.end(paramsOf(update.end())) == Step::Applied);
        }
        QCOMPARE(shown(reader.view()), QStringLiteral("l2: v1 v2, l3:, l1:"));
    }

    // Every size of chunks gives the same records and as many chunks as were announced, also
    // after the caller has let go of the project.
    void everyChunkSize() {
        Bytes records;
        addItem(records, {1, 1, 0}, 1);
        addItem(records, {2, 1, 1}, 2);
        for (qint64 size = 13; size < 12 + records.data.size() + 3; ++size) {
            ViewLimits limits;
            limits.chunk = size;
            auto after =
                revisionOf(3, {sheetOf(1, {layerOf(1, {lineObject(1, 1), lineObject(2, 2)})})});
            auto update = *ViewUpdate::between(nullptr, after, limits);
            after.project.reset();
            QCOMPARE(update.chunks(), (records.data.size() + size - 13) / (size - 12));
            QCOMPARE(recordsOf(update, 3), records.data);
            QVERIFY(!update.nextChunk());
        }
    }

    // Numbers arrive bit by bit as they were, also split between two chunks at any byte.
    void extremeNumbers() {
        Bytes bytes;
        bytes.name(QStringLiteral("v1")).name(QStringLiteral("l1")).integer(0, 4).integer(1, 4);
        bytes.hex("00").hex("0000000000000080").hex("0100000000000000").integer(2, 4);
        bytes.hex("01").hex("ffffffffffffef7f").hex("ffffffffffffefff");
        bytes.hex("02").hex("000000000000f0bf").hex(kReal[1]).hex(kReal[2]);
        for (qsizetype cut = 1; cut < bytes.data.size(); ++cut) {
            ViewReader reader;
            QVERIFY(reader.begin(beginOf(5, QJsonValue(), 2, {1})) == Step::Reading);
            QVERIFY(reader.chunk(chunkOf(5, 0, bytes.data.first(cut))) == Step::Reading);
            QVERIFY(reader.chunk(chunkOf(5, 1, bytes.data.sliced(cut))) == Step::Reading);
            QVERIFY(reader.end(endOf(5)) == Step::Applied);
            const auto& contour = reader.view()->sheets[0].layers[0].drawables[0]->contours[0];
            QVERIFY(contour.start().x == 0.0 && std::signbit(contour.start().x));
            QCOMPARE(contour.start().y, std::numeric_limits<double>::denorm_min());
            QCOMPARE(contour.segments()[0].end().x, std::numeric_limits<double>::max());
            QCOMPARE(contour.segments()[0].end().y, std::numeric_limits<double>::lowest());
            QCOMPARE(contour.segments()[1].bulge(), -1.0);
        }
    }

    // Updates that are nearly right, against the rules written down in expected().
    void nearlyRight() {
        std::mt19937 random(35);
        const auto below = [&](int count) { return int(random() % unsigned(count)); };
        int applied = 0;
        int refused = 0;
        for (int round = 0; round < 20000; ++round) {
            Layers old;
            std::vector<Item> oldItems;
            for (int layer = 1; layer <= 3; ++layer)
                old[layer];
            for (int object = 1; object <= 6; ++object)
                if (auto& on = old[1 + below(3)]; below(4) > 0) {
                    const int layer = int(std::ranges::find_if(old, [&](const auto& entry) {
                                              return &entry.second == &on;
                                          })->first);
                    oldItems.push_back({object, layer, quint32(on.size())});
                    on.push_back(object);
                }

            // A sound change first.
            std::vector<int> layers;
            for (int layer = 4; layer >= 1; --layer)
                if (below(4) > 0)
                    layers.push_back(layer);
            if (layers.empty())
                layers.push_back(1);
            Layers next;
            std::vector<int> remove;
            for (int object = 1; object <= 8; ++object) {
                const auto was = std::ranges::find(oldItems, object, &Item::object);
                int layer = layers[std::size_t(below(int(layers.size())))];
                if (was != oldItems.end() && below(3) > 0)
                    layer = was->layer;
                const bool present = std::ranges::find(layers, layer) != layers.end();
                if (present && below(5) > 0)
                    next[layer].push_back(object);
                else if (was != oldItems.end() && (present || below(2) > 0))
                    remove.push_back(object);
            }
            std::vector<Item> items;
            for (const auto& [layer, objects] : next)
                for (std::size_t i = 0; i < objects.size(); ++i) {
                    const auto was = std::ranges::find(oldItems, objects[i], &Item::object);
                    if (was == oldItems.end() || was->layer != layer || was->order != i)
                        items.push_back({objects[i], layer, quint32(i)});
                }
            std::ranges::shuffle(items, random);
            // Then up to two faults.
            for (int faults = below(3); faults > 0; --faults) {
                if (items.empty() || below(5) == 0) {
                    remove.push_back(1 + below(8));
                    continue;
                }
                Item& item = items[std::size_t(below(int(items.size())))];
                switch (below(5)) {
                case 0:
                    item.object = 1 + below(8);
                    break;
                case 1:
                    item.layer = 1 + below(4);
                    break;
                case 2:
                    item.order = quint32(below(5));
                    break;
                case 3:
                    std::swap(item, items.back());
                    items.pop_back();
                    break;
                default:
                    if (!remove.empty())
                        remove.pop_back();
                }
            }

            Bytes first;
            for (const Item& item : oldItems)
                addItem(first, item, 0);
            ViewReader reader;
            QVERIFY(give(reader, beginOf(1, QJsonValue(), first.data.isEmpty() ? 0 : 1, {1, 2, 3}),
                         first.data) == Step::Applied);
            const ViewPtr oldView = reader.view();
            const QString oldText = shown(oldView);
            Bytes second;
            for (const Item& item : items)
                addItem(second, item, 1);
            const Step step = give(
                reader, beginOf(2, 1, second.data.isEmpty() ? 0 : 1, layers, remove), second.data);
            const auto right = expected(old, layers, remove, items);
            QCOMPARE(step == Step::Applied, right.has_value());
            QCOMPARE(shown(oldView), oldText);
            if (!right) {
                QVERIFY(step == Step::Malformed);
                QCOMPARE(reader.view(), oldView);
                ++refused;
                continue;
            }
            QStringList texts;
            for (const int layer : layers) {
                QString text = id('l', layer) + u':';
                for (const int object : right->at(layer))
                    text += u' ' + id('v', object) +
                            (std::ranges::find(items, object, &Item::object) != items.end()
                                 ? QStringLiteral("'")
                                 : QString());
                texts << text;
            }
            QCOMPARE(shown(reader.view()), texts.join(u", "));
            ++applied;
        }
        QVERIFY(applied > 3000);
        QVERIFY(refused > 3000);
    }

    // An update to an older or a newer view than the one shown is a gap, and nothing of the old
    // stream counts until the reply to the new subscription.
    void otherBase() {
        Bytes one;
        addItem(one, {1, 1, 0}, 0);
        for (const int base : {4, 6}) {
            ViewReader reader;
            QVERIFY(give(reader, beginOf(5, QJsonValue(), 1, {1}), one.data) == Step::Applied);
            QVERIFY(reader.begin(beginOf(7, base, 1, {1}, {1})) == Step::Gap);
            QVERIFY(reader.chunk(chunkOf(7, 0, one.data)) == Step::Gap);
            QVERIFY(reader.end(endOf(7)) == Step::Gap);
            QVERIFY(give(reader, beginOf(8, 5, 0, {1}), {}) == Step::Gap);
            QVERIFY(give(reader, beginOf(9, QJsonValue(), 1, {1}), one.data) == Step::Gap);
            QCOMPARE(reader.view()->revision, 5);
            reader.restart();
            QVERIFY(give(reader, beginOf(9, QJsonValue(), 0, {2}), {}) == Step::Applied);
            QCOMPARE(shown(reader.view()), QStringLiteral("l2:"));
        }
    }

    // The window counts for itself, whatever the host announced, and compares all eight bytes of
    // the revision.
    void readerLimits() {
        Bytes one;
        addItem(one, {1, 1, 0}, 0);
        const auto size = one.data.size();
        const auto refused = [&](qint64 bytes, qint64 chunk, quint64 revision) {
            ViewLimits limits;
            limits.bytes = bytes;
            limits.chunk = chunk;
            ViewReader reader(limits);
            return reader.begin(beginOf(5, QJsonValue(), 1, {1})) != Step::Reading ||
                   reader.chunk(chunkOf(revision, 0, one.data)) != Step::Reading;
        };
        QVERIFY(!refused(size, size + 12, 5));
        QVERIFY(refused(size - 1, size + 12, 5));
        QVERIFY(refused(size, size + 11, 5));
        QVERIFY(refused(size, size + 12, 5 + (quint64(1) << 32)));
        QVERIFY(refused(size, size + 12, 5 + (quint64(1) << 63)));
    }

    // "On malformed data close": nothing of that connection is believed again.
    void malformedStays() {
        ViewReader reader;
        QVERIFY(give(reader, beginOf(5, QJsonValue(), 0, {1}), {}) == Step::Applied);
        QVERIFY(reader.end(endOf(5)) == Step::Malformed);
        reader.restart();
        QVERIFY(give(reader, beginOf(6, QJsonValue(), 0, {2}), {}) == Step::Malformed);
        QCOMPARE(shown(reader.view()), QStringLiteral("l1:"));
    }

    // A few kilobytes must not cost a window hundreds of megabytes, whether they are sound or
    // not. In the second row each layer gets one object with the largest order that is allowed.
    void memory_data() {
        QTest::addColumn<bool>("sound");
        QTest::newRow("one object on each layer") << true;
        QTest::newRow("one object far up on each layer") << false;
    }
    void memory() {
        QFETCH(const bool, sound);
        constexpr int kCount = 3000;
        std::vector<int> layers;
        Bytes records;
        for (int i = 1; i <= kCount; ++i) {
            layers.push_back(i);
            addItem(records, {i, i, sound ? 0U : quint32(kCount - 1)}, 0);
        }
        const QJsonObject begin = beginOf(1, QJsonValue(), 1, layers);
        ViewReader reader;
        QVERIFY(reader.begin(begin) == Step::Reading);
        QVERIFY(reader.chunk(chunkOf(1, 0, records.data)) == Step::Reading);
        s_requested = 0;
        const Step step = reader.end(endOf(1));
        const std::size_t requested = s_requested;
        QVERIFY(step == (sound ? Step::Applied : Step::Malformed));
        qInfo("%lld bytes of records, %zu bytes requested", qint64(records.data.size()), requested);
        QVERIFY(requested < std::size_t(kCount) * 2000);
    }

    // The same with differences, within every limit of the protocol: 20,000 layers, the first
    // with 20,000 objects, and as many records in chunks of the ordinary size.
    void memoryOfDifferences_data() {
        QTest::addColumn<int>("kind");
        QTest::newRow("all to another layer, backwards") << 0;
        QTest::newRow("one far up on each layer") << 1;
        QTest::newRow("one on each layer, just above its place") << 2;
        QTest::newRow("on the full layer, as far up as it goes") << 3;
    }
    void memoryOfDifferences() {
        QFETCH(const int, kind);
        constexpr int kCount = 20000;
        std::vector<int> layers;
        Bytes first;
        Bytes second;
        for (int i = 1; i <= kCount; ++i) {
            layers.push_back(i);
            addItem(first, {i, 1, quint32(i - 1)}, 0);
            // Layer 1 last, where a drawable is in the way already.
            const int each = i % kCount + 1;
            const Item items[] = {{i, 2, quint32(kCount - i)},
                                  {kCount + i, each, quint32(kCount - 1)},
                                  {kCount + i, each, 1},
                                  {kCount + i, 1, quint32(2 * kCount - i)}};
            addItem(second, items[kind], 1);
        }
        const auto send = [&](ViewReader& reader, int revision, const QJsonValue& base,
                              const QByteArray& records) {
            constexpr qsizetype kRoom = kLargestChunk - 12;
            const int chunks = int((records.size() + kRoom - 1) / kRoom);
            Step step = reader.begin(beginOf(revision, base, chunks, layers));
            for (int i = 0; i < chunks && step == Step::Reading; ++i)
                step = reader.chunk(
                    chunkOf(quint64(revision), quint32(i), records.sliced(i * kRoom).left(kRoom)));
            s_requested = 0;
            return step == Step::Reading ? reader.end(endOf(revision)) : step;
        };
        ViewReader reader;
        QVERIFY(send(reader, 1, QJsonValue(), first.data) == Step::Applied);
        const Step step = send(reader, 2, 1, second.data);
        const std::size_t requested = s_requested;
        const bool sound = kind == 0 || kind == 3;
        qInfo("%lld bytes of records, %zu bytes requested", qint64(second.data.size()), requested);
        QVERIFY(step == (sound ? Step::Applied : Step::Malformed));
        QVERIFY(requested < std::size_t(kCount) * 2000);
        const auto& shownLayers = reader.view()->sheets[0].layers;
        QCOMPARE(shownLayers[0].drawables.size(), std::size_t(kind == 0   ? 0
                                                              : kind == 3 ? 2 * kCount
                                                                          : kCount));
        QCOMPARE(shownLayers[1].drawables.size(), std::size_t(kind == 0 ? kCount : 0));
        if (kind == 0)
            QCOMPARE(shownLayers[1].drawables[0]->id, id('v', kCount));
    }

    // Revisions only grow in a session. The same one can come again with a new subscription.
    void lowerRevision() {
        for (const int next : {0, 4, 5, 6})
            for (const bool gap : {false, true})
                for (const bool restart : {false, true}) {
                    ViewReader reader;
                    QVERIFY(give(reader, beginOf(5, QJsonValue(), 0, {1}), {}) == Step::Applied);
                    if (gap)
                        QVERIFY(give(reader, beginOf(9, 8, 0, {3}), {}) == Step::Gap);
                    if (restart)
                        reader.restart();
                    const Step step = give(reader, beginOf(next, QJsonValue(), 0, {2}), {});
                    const bool ignored = gap && !restart;
                    QVERIFY(step == (ignored    ? Step::Gap
                                     : next < 5 ? Step::Malformed
                                                : Step::Applied));
                    const bool isNew = step == Step::Applied;
                    QCOMPARE(reader.view()->revision, isNew ? next : 5);
                    QCOMPARE(shown(reader.view()),
                             isNew ? QStringLiteral("l2:") : QStringLiteral("l1:"));
                }
        // Before the first view any revision will do.
        ViewReader reader;
        QVERIFY(give(reader, beginOf(0, QJsonValue(), 0, {1}), {}) == Step::Applied);
    }
};

HOBEL_TEST_MAIN(ReviewView)
#include "review_view.moc"
