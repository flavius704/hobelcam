// SPDX-License-Identifier: EUPL-1.2
#include "doc_samples.h"
#include "geom/shapes.h"
#include "proto/message.h"
#include "proto/view.h"
#include "support/test_main.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

using namespace hobel;
using namespace hobel::proto;
using namespace hobel::test;
using Step = ViewReader::Step;

namespace {

QString str(const char* text) {
    return QString::fromUtf8(text);
}

QJsonObject json(const char* text) {
    return QJsonDocument::fromJson(text).object();
}

ProjectRevision version(std::int64_t number, const doc::Project& project) {
    return {number, std::make_shared<const doc::Project>(project)};
}

// What goes over the wire, with the messages read as a client reads them.
struct Sent {
    QJsonObject begin;
    std::vector<QByteArray> chunks;
    QJsonObject end;
};

QJsonObject paramsOf(const QByteArray& payload, const char* method) {
    const auto read = readFromHost(payload);
    const auto* note = std::get_if<Notification>(&read);
    return note && note->method == str(method) ? note->params : QJsonObject();
}

Sent sentBy(ViewUpdate update) {
    Sent sent{paramsOf(update.begin(), "view.begin"), {}, paramsOf(update.end(), "view.end")};
    while (auto chunk = update.nextChunk())
        sent.chunks.push_back(*std::move(chunk));
    return sent;
}

// The first step that is not Reading.
Step give(ViewReader& reader, const Sent& sent) {
    if (const Step step = reader.begin(sent.begin); step != Step::Reading)
        return step;
    for (const QByteArray& chunk : sent.chunks)
        if (const Step step = reader.chunk(chunk); step != Step::Reading)
            return step;
    return reader.end(sent.end);
}

void collect(const doc::Object& object, std::vector<geom::Contour>& contours) {
    if (const auto* g = std::get_if<doc::Group>(&object.content)) {
        for (const auto& child : g->children)
            collect(*child, contours);
        return;
    }
    const auto& own = std::get<doc::Path>(object.content).contours;
    contours.insert(contours.end(), own.begin(), own.end());
}

// Empty if the view shows this project, or else the first difference.
QString differs(const ViewPtr& view, const doc::Project& project, std::int64_t revision) {
    if (!view)
        return str("no view");
    if (view->revision != revision)
        return str("revision");
    if (view->sheets.size() != project.sheets.size())
        return str("number of sheets");
    for (std::size_t s = 0; s < project.sheets.size(); ++s) {
        const doc::Sheet& sheet = *project.sheets[s];
        const ViewSheet& shown = view->sheets[s];
        if (shown.id != sheet.id || shown.name != sheet.name || shown.size != sheet.size ||
            shown.activeLayer != sheet.activeLayer || shown.layers.size() != sheet.layers.size())
            return str("sheet ") + sheet.id;
        for (std::size_t l = 0; l < sheet.layers.size(); ++l) {
            const doc::Layer& layer = *sheet.layers[l];
            const ViewLayer& on = shown.layers[l];
            if (on.id != layer.id || on.name != layer.name || on.colour != layer.colour ||
                on.visible != layer.visible || on.locked != layer.locked ||
                on.drawables.size() != layer.objects.size())
                return str("layer ") + layer.id;
            for (std::size_t o = 0; o < layer.objects.size(); ++o) {
                std::vector<geom::Contour> contours;
                collect(*layer.objects[o], contours);
                if (on.drawables[o]->id != layer.objects[o]->id ||
                    on.drawables[o]->contours != contours)
                    return str("object ") + layer.objects[o]->id;
            }
        }
    }
    return {};
}

doc::ObjectPtr path(const char* id, std::vector<geom::Contour> contours) {
    doc::Path content;
    content.contours = std::move(contours);
    return std::make_shared<const doc::Object>(doc::Object{str(id), std::move(content), {}});
}

doc::Project withObjects(std::vector<doc::ObjectPtr> objects) {
    doc::Project project = emptyProject();
    project.sheets = {sheet(str("s1"), str("Sign"), {layer(str("l1"), str("Oak"), objects)})};
    project.next.object = 1000000;
    return project;
}

ViewUpdate full(const doc::Project& project, std::int64_t revision = 1,
                const ViewLimits& limits = {}) {
    return *ViewUpdate::between(nullptr, version(revision, project), limits);
}

// Little endian, as the protocol writes numbers.
QByteArray u32(quint32 value) {
    QByteArray bytes;
    for (int shift = 0; shift < 32; shift += 8)
        bytes += char(value >> shift & 0xFF);
    return bytes;
}
QByteArray u64(quint64 value) {
    return u32(quint32(value)) + u32(quint32(value >> 32));
}
const QByteArray kZero = QByteArray::fromHex("0000000000000000");
const QByteArray kOne = QByteArray::fromHex("000000000000f03f");
const QByteArray kTwo = QByteArray::fromHex("0000000000000040");
const QByteArray kMinusHalf = QByteArray::fromHex("000000000000e0bf");

// An open contour of a line, an arc and a cubic.
QByteArray contourBytes() {
    return QByteArray(1, '\0') + kZero + kOne + u32(3) + //
           '\1' + kTwo + kOne +                          //
           '\2' + kMinusHalf + kZero + kZero +           //
           '\3' + kOne + kOne + kTwo + kTwo + kOne + kZero;
}

geom::Contour contourOfBytes() {
    return *geom::ContourBuilder({0, 1})
                .lineTo({2, 1})
                .arcTo({0, 0}, -0.5)
                .cubicTo({1, 1}, {2, 2}, {1, 0})
                .open();
}

QByteArray record(const char* id, const char* layer, quint32 order,
                  const std::vector<QByteArray>& contours) {
    QByteArray bytes = char(qstrlen(id)) + QByteArray(id) + char(qstrlen(layer)) + layer +
                       u32(order) + u32(quint32(contours.size()));
    for (const QByteArray& contour : contours)
        bytes += contour;
    return bytes;
}

Sent sentRecords(const QByteArray& records, int revision = 1, const QJsonValue& base = {},
                 const QJsonArray& remove = {}) {
    Sent sent{json("{\"sheets\":[{\"id\":\"s1\",\"name\":\"Sign\",\"width\":600,\"height\":400,"
                   "\"active\":\"l1\",\"layers\":[{\"id\":\"l1\",\"name\":\"Oak\",\"colour\":"
                   "\"#0000FF\",\"visible\":true,\"locked\":false}]}]}"),
              {},
              {{str("revision"), revision}}};
    sent.begin.insert(str("revision"), revision);
    sent.begin.insert(str("base"), base);
    sent.begin.insert(str("remove"), remove);
    sent.begin.insert(str("chunks"), records.isEmpty() ? 0 : 1);
    if (!records.isEmpty())
        sent.chunks.push_back(u64(quint64(revision)) + u32(0) + records);
    return sent;
}

} // namespace

class TestView : public QObject {
    Q_OBJECT

private slots:
    // The bytes the protocol describes, put together by hand.
    void bytes() {
        const doc::Project project = withObjects(
            {path("v7", {contourOfBytes(), contourOfBytes()}),
             group(str("v12"), {path("v8", {contourOfBytes()}), group(str("v9"), {})})});
        const Sent sent = sentBy(full(project, 0x0102030405));
        const QByteArray records = record("v7", "l1", 0, {contourBytes(), contourBytes()}) +
                                   record("v12", "l1", 1, {contourBytes()});
        QCOMPARE(sent.begin,
                 json("{\"revision\":4328719365,\"base\":null,\"chunks\":1,\"remove\":[],"
                      "\"sheets\":[{\"id\":\"s1\",\"name\":\"Sign\",\"width\":600,\"height\":400,"
                      "\"active\":\"l1\",\"layers\":[{\"id\":\"l1\",\"name\":\"Oak\","
                      "\"colour\":\"#0000FF\",\"visible\":true,\"locked\":false}]}]}"));
        QCOMPARE(sent.chunks.size(), 1U);
        QCOMPARE(sent.chunks[0], u64(0x0102030405) + u32(0) + records);
        QCOMPARE(sent.end, json("{\"revision\":4328719365}"));

        ViewReader reader;
        QVERIFY(!reader.view());
        QVERIFY(give(reader, sentRecords(records)) == Step::Applied);
        QCOMPARE(differs(reader.view(), project, 1), QString());
    }

    void emptyDifference() {
        const doc::Project project = withObjects({square(str("v1"), 0, 0)});
        const auto before = version(1, project);
        const Sent sent = sentBy(*ViewUpdate::between(&before, version(2, project)));
        QCOMPARE(sent.begin.value(u"base").toInt(), 1);
        QCOMPARE(sent.begin.value(u"chunks").toInt(-1), 0);
        QVERIFY(sent.chunks.empty());
        ViewReader reader;
        QVERIFY(give(reader, sentBy(full(project))) == Step::Applied);
        const DrawablePtr shown = reader.view()->sheets[0].layers[0].drawables[0];
        QVERIFY(give(reader, sent) == Step::Applied);
        QCOMPARE(differs(reader.view(), project, 2), QString());
        // What stayed is shared, not copied.
        QCOMPARE(reader.view()->sheets[0].layers[0].drawables[0], shown);
    }

    // Only what changed is sent.
    void sentObjects() {
        std::vector<doc::ObjectPtr> objects;
        for (int i = 1; i <= 100; ++i)
            objects.push_back(square(str("v%1").arg(i), i, 0));
        const doc::Project project = withObjects(objects);
        const auto before = version(1, project);
        const auto ids = [&](const doc::Project& after) {
            const Sent sent = sentBy(*ViewUpdate::between(&before, version(2, after)));
            QStringList found;
            for (const QByteArray& chunk : sent.chunks)
                for (qsizetype at = 12; at < chunk.size();
                     at += 1 + chunk[at] + 3 + 8 + 21 + 4 * 17)
                    found << QString::fromLatin1(chunk.sliced(at + 1, chunk[at]));
            for (const QJsonValue& id : sent.begin.value(u"remove").toArray())
                found << u'-' + id.toString();
            return found.join(u' ');
        };
        doc::Project after = project;
        QVERIFY(doc::replaceObject(after, square(str("v50"), 0, 9)));
        QCOMPARE(ids(after), str("v50"));

        after = project;
        QVERIFY(doc::removeItem(after, str("v98")));
        QCOMPARE(ids(after), str("v99 v100 -v98")); // their order changed

        after = project;
        QVERIFY(doc::removeItem(after, str("v100")));
        QVERIFY(doc::insertObject(after, str("l1"), 99, group(str("v101"), {objects[99]})));
        QCOMPARE(ids(after), str("v101 -v100"));

        after = project;
        auto l = std::make_shared<doc::Layer>(*project.sheets[0]->layers[0]);
        l->visible = false;
        QVERIFY(doc::replaceLayer(after, l));
        QCOMPARE(ids(after), QString());
    }

    // Any run of edits, with revisions left out, chunks of any size and hidden layers.
    void randomEdits() {
        for (unsigned seed = 0; seed < 60; ++seed) {
            std::mt19937 random(seed);
            ViewLimits limits;
            limits.chunk = 13 + qint64(random() % 300);
            limits.chunks = 1 << 20;
            doc::Project project = emptyProject();
            ViewReader reader(limits);
            QVERIFY(give(reader, sentBy(full(project, 1, limits))) == Step::Applied);
            for (std::int64_t revision = 2; revision < 80; ++revision) {
                const auto before = version(reader.view()->revision, project);
                for (auto count = 1 + random() % 6; count > 0; --count)
                    randomEdit(project, random);
                if (random() % 8 == 0)
                    changeLayers(project, random);
                QCOMPARE(doc::problems(project), QStringList());
                const auto update =
                    ViewUpdate::between(&before, version(revision, project), limits);
                QVERIFY(!update->isFull());
                const Sent sent = sentBy(*update);
                QCOMPARE(qint64(sent.chunks.size()), update->chunks());
                for (std::size_t i = 0; i < sent.chunks.size(); ++i)
                    QVERIFY(i + 1 == sent.chunks.size() ? sent.chunks[i].size() <= limits.chunk
                                                        : sent.chunks[i].size() == limits.chunk);
                const Step step = give(reader, sent);
                QVERIFY2(step == Step::Applied, qPrintable(reader.problem()));
                QCOMPARE(differs(reader.view(), project, revision), QString());
            }
        }
    }

    // An older view stays as it is while a window still draws it.
    void olderViews() {
        doc::Project project = withObjects({square(str("v1"), 0, 0), square(str("v2"), 5, 0)});
        const doc::Project first = project;
        const auto before = version(1, project);
        ViewReader reader;
        QVERIFY(give(reader, sentBy(full(project))) == Step::Applied);
        const ViewPtr old = reader.view();
        QVERIFY(doc::removeItem(project, str("v1")));
        QVERIFY(give(reader, sentBy(*ViewUpdate::between(&before, version(2, project)))) ==
                Step::Applied);
        QCOMPARE(differs(old, first, 1), QString());
    }

    void overLimits() {
        std::vector<doc::ObjectPtr> objects;
        for (int i = 1; i <= 100; ++i)
            objects.push_back(square(str("v%1").arg(i + 100), i, 0));
        doc::Project project = withObjects(objects);
        const qint64 one = 1 + 4 + 1 + 2 + 8 + 21 + 4 * 17;
        ViewLimits exact;
        exact.bytes = 100 * one + 12;
        exact.chunks = 1;
        QVERIFY(ViewUpdate::between(nullptr, version(1, project), exact));
        ViewLimits less = exact;
        --less.bytes;
        QVERIFY(!ViewUpdate::between(nullptr, version(1, project), less));
        less = exact;
        less.chunk = exact.bytes - 1;
        QVERIFY(!ViewUpdate::between(nullptr, version(1, project), less));
        less.chunks = 2;
        less.bytes += 12;
        QCOMPARE(ViewUpdate::between(nullptr, version(1, project), less)->chunks(), 2);

        // Removing them takes many ids, and the project without them none.
        const auto before = version(1, project);
        const doc::Project none = withObjects({});
        ViewLimits small;
        small.begin = 500;
        const auto update = ViewUpdate::between(&before, version(2, none), small);
        QVERIFY(update->isFull());
        const Sent sent = sentBy(*update);
        QVERIFY(sent.begin.value(u"base").isNull());
        QCOMPARE(sent.begin.value(u"remove"), QJsonArray());
        ViewReader reader;
        QVERIFY(give(reader, sentBy(full(project))) == Step::Applied);
        QVERIFY(give(reader, sent) == Step::Applied);
        QCOMPARE(differs(reader.view(), none, 2), QString());
        small.begin = update->begin().size();
        QVERIFY(ViewUpdate::between(&before, version(2, none), small)->isFull());
        --small.begin;
        QVERIFY(!ViewUpdate::between(&before, version(2, none), small));
    }

    void gap() {
        const doc::Project project = withObjects({square(str("v1"), 0, 0)});
        const auto second = version(2, project);
        const Sent skipped = sentBy(*ViewUpdate::between(&second, version(3, project)));
        ViewReader reader;
        // Nothing to start from.
        QVERIFY(give(reader, skipped) == Step::Gap);
        reader.restart();
        QVERIFY(give(reader, sentBy(full(project))) == Step::Applied);

        QVERIFY(give(reader, skipped) == Step::Gap);
        // The rest of the old stream does not count, whatever it is.
        QVERIFY(reader.chunk("nonsense") == Step::Gap);
        QVERIFY(give(reader, sentBy(full(project, 4))) == Step::Gap);
        QCOMPARE(differs(reader.view(), project, 1), QString());
        reader.restart();
        QVERIFY(give(reader, sentBy(full(project, 4))) == Step::Applied);
        QCOMPARE(differs(reader.view(), project, 4), QString());

        // Subscribing again in the middle of a view.
        QVERIFY(reader.begin(sentBy(full(project, 5)).begin) == Step::Reading);
        reader.restart();
        QVERIFY(give(reader, sentBy(full(project, 6))) == Step::Applied);
    }

    void fullViewsGoForward() {
        const doc::Project project = withObjects({square(str("v1"), 0, 0)});
        for (const int next : {4, 5, 6}) {
            ViewReader reader;
            QVERIFY(give(reader, sentBy(full(project, 5))) == Step::Applied);
            reader.restart();
            QVERIFY(give(reader, sentBy(full(project, next))) ==
                    (next < 5 ? Step::Malformed : Step::Applied));
        }
    }

    void badBegin_data() {
        QTest::addColumn<QString>("member");
        QTest::addColumn<QJsonValue>("value");
        const auto row = [](const char* name, const char* member, const char* value) {
            QTest::newRow(name) << str(member)
                                << (value ? json(value).value(u"a") : QJsonValue::Undefined);
        };
        row("no revision", "revision", nullptr);
        row("revision a fraction", "revision", "{\"a\":2.5}");
        row("revision below 0", "revision", "{\"a\":-1}");
        row("no base", "base", nullptr);
        row("base a string", "base", "{\"a\":\"1\"}");
        row("base not before", "base", "{\"a\":2}");
        row("no chunks", "chunks", nullptr);
        row("chunks below 0", "chunks", "{\"a\":-1}");
        row("too many chunks", "chunks", "{\"a\":513}");
        row("no sheets", "sheets", nullptr);
        row("empty sheets", "sheets", "{\"a\":[]}");
        row("sheet a number", "sheets", "{\"a\":[1]}");
        row("no remove", "remove", nullptr);
        row("remove a layer", "remove", "{\"a\":[\"l1\"]}");
        row("remove twice", "remove", "{\"a\":[\"v1\",\"v1\"]}");
        row("remove what is not there", "remove", "{\"a\":[\"v2\"]}");
    }
    void badBegin() {
        QFETCH(const QString, member);
        QFETCH(const QJsonValue, value);
        ViewReader reader;
        const doc::Project project = withObjects({square(str("v1"), 0, 0)});
        QVERIFY(give(reader, sentBy(full(project))) == Step::Applied);
        Sent sent = sentRecords({}, 2, 1);
        if (value.isUndefined())
            sent.begin.remove(member);
        else
            sent.begin.insert(member, value);
        QVERIFY(give(reader, sent) == Step::Malformed);
        QVERIFY(!reader.problem().isEmpty());
        QCOMPARE(differs(reader.view(), project, 1), QString());
        QVERIFY(give(reader, sentRecords({}, 2, 1)) == Step::Malformed);
    }

    void badSheets_data() {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        const auto row = [](const char* from, const char* to) {
            QTest::newRow(qPrintable(str(from) + str(" to ") + str(to))) << str(from) << str(to);
        };
        row("\"id\":\"s1\"", "\"id\":\"l2\"");
        row("\"id\":\"s1\"", "\"id\":\"s01\"");
        row("\"id\":\"l1\"", "\"id\":\"l2\""); // the active one is gone
        row("\"width\":600", "\"width\":0");
        row("\"height\":400", "\"height\":\"400\"");
        row("\"name\":\"Oak\"", "\"name\":1");
        row("\"name\":\"Sign\"", "\"name\":null");
        row("#0000FF", "#0000F");
        row("#0000FF", "#0000FG");
        row("#0000FF", "0000FF0");
        row("#0000FF", "#+000FF");
        row("\"visible\":true", "\"visible\":1");
        row("\"locked\":false", "\"unlocked\":true");
        row("\"layers\":[", "\"layers\":[1,");
        row("\"layers\":[", "\"layers\":[{\"id\":\"l1\",\"name\":\"\",\"colour\":\"#000000\","
                            "\"visible\":true,\"locked\":true},");
    }
    void badSheets() {
        QFETCH(const QString, from);
        QFETCH(const QString, to);
        Sent sent = sentRecords({});
        QString text = QString::fromUtf8(QJsonDocument(sent.begin).toJson(QJsonDocument::Compact));
        QCOMPARE(text.count(from), 1);
        sent.begin = json(text.replace(from, to).toUtf8());
        ViewReader reader;
        QVERIFY(give(reader, sent) == Step::Malformed);
        QVERIFY(!reader.view());
    }

    void badRecords_data() {
        QTest::addColumn<QByteArray>("records");
        const QByteArray nan = QByteArray::fromHex("000000000000f87f");
        const QByteArray infinity = QByteArray::fromHex("000000000000f07f");
        const QByteArray good = contourBytes();
        const QByteArray line = QByteArray(1, '\1') + kOne + kOne;
        const auto contour = [&](char closed, quint32 count, const QByteArray& segments) {
            return QByteArray(1, closed) + kZero + kZero + u32(count) + segments;
        };
        const auto row = [&](const char* name, const QByteArray& records) {
            QTest::newRow(name) << records;
        };
        row("one byte more", record("v2", "l1", 0, {good}) + '\0');
        row("twice", record("v2", "l1", 0, {good}) + record("v2", "l1", 1, {good}));
        row("same place", record("v2", "l1", 0, {good}) + record("v3", "l1", 0, {good}));
        row("hole", record("v2", "l1", 0, {good}) + record("v3", "l1", 2, {good}));
        row("first missing", record("v2", "l1", 1, {good}));
        row("order very large", record("v2", "l1", 0xFFFFFFFF, {good}));
        row("no such layer", record("v2", "l2", 0, {good}));
        row("a layer's id", record("l1", "l1", 0, {good}));
        row("an object's id for the layer", record("v2", "v1", 0, {good}));
        row("no id", record("", "l1", 0, {good}));
        row("id outside ASCII", record("v\xB2", "l1", 0, {good}));
        row("id too long",
            record("v1234567890123456789012345678901234567890123456789012345678901234", "l1", 0,
                   {good}));
        row("too many contours",
            record("v2", "l1", 0, {good}).replace(u32(1) + good, u32(2) + good));
        row("contours without end", record("v2", "l1", 0, {}).chopped(4) + u32(0xFFFFFFFF) + good);
        row("neither open nor closed", record("v2", "l1", 0, {contour(2, 1, line)}));
        row("closed elsewhere", record("v2", "l1", 0, {contour(1, 1, line)}));
        row("no segments", record("v2", "l1", 0, {contour(0, 0, "")}));
        row("segments without end", record("v2", "l1", 0, {contour(0, 0xFFFFFFFF, line)}));
        row("tag 0", record("v2", "l1", 0, {contour(0, 1, QByteArray(1, '\0') + kOne + kOne)}));
        row("tag 4", record("v2", "l1", 0, {contour(0, 1, '\4' + kOne + kOne)}));
        row("not a number", record("v2", "l1", 0, {contour(0, 1, '\1' + kOne + nan)}));
        row("infinite start", record("v2", "l1", 0, {'\0' + infinity + kOne + u32(1) + line}));
        row("infinite bulge",
            record("v2", "l1", 0, {contour(0, 1, '\2' + infinity + kOne + kOne)}));
        row("infinite control point",
            record("v2", "l1", 0,
                   {contour(0, 1, '\3' + kOne + kOne + kOne + infinity + kOne + kOne)}));
        for (qsizetype size = 1; size < record("v2", "l1", 0, {good}).size(); ++size)
            row(qPrintable(QString::number(size)), record("v2", "l1", 0, {good}).first(size));
    }
    void badRecords() {
        QFETCH(const QByteArray, records);
        ViewReader reader;
        QVERIFY(give(reader, sentRecords(records)) == Step::Malformed);
        QVERIFY(!reader.view());
        QVERIFY(!reader.problem().isEmpty());
    }

    void replacedAndRemoved() {
        const QByteArray v1 = record("v1", "l1", 0, {contourBytes()});
        ViewReader reader;
        QVERIFY(give(reader, sentRecords(v1)) == Step::Applied);
        QVERIFY(give(reader, sentRecords(v1, 2, 1, {str("v1")})) == Step::Malformed);
        QCOMPARE(reader.view()->revision, 1);
        ViewReader other;
        QVERIFY(give(other, sentRecords(v1)) == Step::Applied);
        QVERIFY(give(other, sentRecords(record("v2", "l1", 0, {contourBytes()}), 2, 1)) ==
                Step::Malformed);
    }

    void badChunks() {
        const doc::Project project =
            withObjects({square(str("v1"), 0, 0), square(str("v2"), 5, 0)});
        ViewLimits limits;
        limits.chunk = 100;
        const Sent good = sentBy(full(project, 1, limits));
        QCOMPARE(good.chunks.size(), 3U);
        const auto refused = [&](const auto& change) {
            Sent sent = good;
            change(sent);
            ViewReader reader(limits);
            return give(reader, sent) == Step::Malformed && !reader.view();
        };
        QVERIFY(!refused([](Sent&) {}));
        QVERIFY(refused([](Sent& sent) { sent.chunks.pop_back(); }));
        QVERIFY(refused([](Sent& sent) { sent.chunks.push_back(sent.chunks.back()); }));
        QVERIFY(refused([](Sent& sent) { std::swap(sent.chunks[0], sent.chunks[1]); }));
        QVERIFY(refused([](Sent& sent) { sent.chunks[1][0] = 2; }));
        QVERIFY(refused([](Sent& sent) { sent.chunks[1].truncate(12); }));
        QVERIFY(refused([](Sent& sent) { sent.chunks[1].truncate(5); }));
        QVERIFY(refused([](Sent& sent) { sent.chunks[0] += sent.chunks[1].sliced(12); }));
        QVERIFY(refused([](Sent& sent) { sent.end.insert(str("revision"), 2); }));
        QVERIFY(refused([](Sent& sent) { sent.end = {}; }));

        ViewReader reader(limits);
        QVERIFY(reader.chunk(good.chunks[0]) == Step::Malformed);
        ViewReader second(limits);
        QVERIFY(second.end(good.end) == Step::Malformed);
        ViewReader third(limits);
        QVERIFY(third.begin(good.begin) == Step::Reading);
        QVERIFY(third.begin(good.begin) == Step::Malformed);
    }

    // Changed bytes give a view or a refusal, never half of an update.
    void randomDamage() {
        std::mt19937 random(5);
        doc::Project project = withObjects({square(str("v1"), 0, 0), square(str("v2"), 5, 0),
                                            path("v3", {contourOfBytes(), contourOfBytes()})});
        const Sent first = sentBy(full(project));
        const auto before = version(1, project);
        doc::Project after = project;
        QVERIFY(doc::removeItem(after, str("v1")));
        const Sent second = sentBy(*ViewUpdate::between(&before, version(2, after)));
        int applied = 0;
        for (int round = 0; round < 40000; ++round) {
            ViewReader reader;
            QVERIFY(give(reader, first) == Step::Applied);
            Sent sent = second;
            QByteArray& chunk = sent.chunks[0];
            for (auto i = 1 + random() % 3; i > 0; --i)
                chunk[12 + qsizetype(random() % std::size_t(chunk.size() - 12))] = char(random());
            if (random() % 4 == 0)
                chunk.truncate(13 + qsizetype(random() % std::size_t(chunk.size() - 12)));
            const Step step = give(reader, sent);
            if (step == Step::Applied) {
                ++applied;
                for (const DrawablePtr& drawable : reader.view()->sheets[0].layers[0].drawables)
                    QVERIFY(drawable);
            } else {
                QVERIFY(step == Step::Malformed);
                QCOMPARE(differs(reader.view(), project, 1), QString());
            }
        }
        QVERIFY(applied > 0);
    }

    void speed_data() {
        QTest::addColumn<int>("objects");
        QTest::newRow("1 object") << 1;
        QTest::newRow("5,000 objects") << 5000;
        QTest::newRow("50,000 objects") << 50000;
    }
    // All objects moved, 50,000 segments.
    void speed() {
        QFETCH(const int, objects);
        const int each = 50000 / objects;
        const auto made = [&](double x) {
            std::vector<doc::ObjectPtr> list;
            for (int i = 0; i < objects; ++i) {
                geom::ContourBuilder builder({x, double(i)});
                for (int s = 1; s <= each; ++s)
                    builder.lineTo({x + s, double(i + s % 2)});
                list.push_back(path(qPrintable(str("v%1").arg(i + 1)), {*builder.open()}));
            }
            return withObjects(std::move(list));
        };
        const auto before = version(1, made(0));
        const auto after = version(2, made(1));
        ViewReader reader;
        QVERIFY(give(reader, sentBy(*ViewUpdate::between(nullptr, before))) == Step::Applied);
        QElapsedTimer timer;
        timer.start();
        const auto update = ViewUpdate::between(&before, after);
        const auto compared = timer.nsecsElapsed();
        const Sent sent = sentBy(*update);
        const auto written = timer.nsecsElapsed();
        QVERIFY(give(reader, sent) == Step::Applied);
        const auto read = timer.nsecsElapsed();
        qInfo("compared in %.1f ms, written in %.1f ms, read in %.1f ms", double(compared) / 1e6,
              double(written - compared) / 1e6, double(read - written) / 1e6);
        QCOMPARE(differs(reader.view(), *after.project, 2), QString());
    }

private:
    // What randomEdit() leaves out: a layer removed, moved to another place or sheet, hidden.
    static void changeLayers(doc::Project& project, std::mt19937& random) {
        const doc::SheetPtr from = project.sheets[random() % project.sheets.size()];
        if (from->layers.size() < 2)
            return;
        auto less = std::make_shared<doc::Sheet>(*from);
        const auto at = std::ptrdiff_t(random() % less->layers.size());
        doc::LayerPtr moved = less->layers[std::size_t(at)];
        less->layers.erase(less->layers.begin() + at);
        less->activeLayer = less->layers.front()->id;
        QVERIFY(doc::replaceSheet(project, less));
        if (random() % 3 == 0)
            return;
        if (random() % 2 == 0) {
            auto hidden = std::make_shared<doc::Layer>(*moved);
            hidden->visible = !hidden->visible;
            hidden->locked = random() % 2 == 0;
            hidden->colour = {std::uint8_t(random()), 9, std::uint8_t(random())};
            moved = hidden;
        }
        auto more = std::make_shared<doc::Sheet>(*project.sheets[random() % project.sheets.size()]);
        more->layers.insert(more->layers.begin(), moved);
        QVERIFY(doc::replaceSheet(project, more));
    }
};

HOBEL_TEST_MAIN(TestView)
#include "tst_view.moc"
