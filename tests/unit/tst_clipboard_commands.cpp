// SPDX-License-Identifier: EUPL-1.2
// svg.copy, svg.cut and svg.paste with the real reader, writer and letters. The window's side is
// in tst_window.cpp.
#include "doc/commands.h"
#include "doc/commands_common.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
#include "hobel/file_writer.h"
#include "support/made_font.h"
#include "support/test_main.h"
#include "text/outline.h"

#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <memory>
#include <variant>

using namespace hobel;
using namespace hobel::doc;
using namespace Qt::StringLiterals;

namespace {

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (auto* add : {addStructureCommands, addArrangeCommands, addTransformCommands,
                          addDrawCommands, addShapeCommands})
            if (!add(made))
                qFatal("The commands do not fit together");
        if (!addTextCommands(made, text::outlineOf) ||
            !addCurveTextCommands(made, text::outlineAlong) ||
            !addClipboardCommands(made, {host::writeClip, host::readClip, host::writeWholeFile,
                                         text::outlineOf, text::outlineAlong}))
            qFatal("The commands do not fit together");
        return made;
    }();
    return r;
}

// Everything about the objects but their ids, which are never used twice. Compared bit for bit.
bool isSameObject(const Object& a, const Object& b) {
    if (a.unknown != b.unknown || a.content.index() != b.content.index())
        return false;
    if (const Path* const path = std::get_if<Path>(&a.content))
        return *path == std::get<Path>(b.content);
    const auto& first = std::get<Group>(a.content).children;
    const auto& second = std::get<Group>(b.content).children;
    return std::ranges::equal(
        first, second, [](const ObjectPtr& x, const ObjectPtr& y) { return isSameObject(*x, *y); });
}

QString differenceOf(const Layer& a, const Layer& b) {
    if (a.name != b.name || a.colour != b.colour || a.visible != b.visible ||
        a.locked != b.locked || a.unknown != b.unknown ||
        a.unknownAttributes != b.unknownAttributes)
        return u"%1 and %2 have other settings"_s.arg(a.name, b.name);
    if (a.objects.size() != b.objects.size())
        return u"%1: %2 objects and %3"_s.arg(a.name).arg(a.objects.size()).arg(b.objects.size());
    for (std::size_t i = 0; i < a.objects.size(); ++i)
        if (!isSameObject(*a.objects[i], *b.objects[i]))
            return u"%1: %2 is not like %3"_s.arg(a.name, a.objects[i]->id, b.objects[i]->id);
    return {};
}

QString differenceOf(const Project& a, const Project& b) {
    if (a.sheets.size() != b.sheets.size())
        return u"other sheets"_s;
    for (std::size_t s = 0; s < a.sheets.size(); ++s) {
        const Sheet& first = *a.sheets[s];
        const Sheet& second = *b.sheets[s];
        if (first.activeLayer != second.activeLayer || first.layers.size() != second.layers.size())
            return u"sheet %1 has other layers"_s.arg(s);
        for (std::size_t l = 0; l < first.layers.size(); ++l)
            if (const QString found = differenceOf(*first.layers[l], *second.layers[l]);
                !found.isEmpty())
                return found;
    }
    return {};
}

} // namespace

class TestClipboardCommands : public QObject {
    Q_OBJECT

    std::unique_ptr<Session> m_session;
    int m_font = -1;

    void addFont() {
        m_font = QFontDatabase::addApplicationFontFromData(
            hobel::test::MadeFont::ofSquares(u"Hobel Squares"_s, 3));
        QVERIFY(m_font >= 0);
    }

    static std::unique_ptr<Session> newSession() {
        return std::make_unique<Session>(registry(), hobel::test::emptyProject());
    }
    // The result, or {"error": code, "message": …}.
    static QJsonObject run(Session& session, const char* name, const QJsonObject& args) {
        const auto reply = session.run(QString::fromLatin1(name), args, Author::Mcp);
        const QString unsound = problems(session.project()).join(u'\n');
        QTest::qVerify(unsound.isEmpty(), "problems() is empty", qPrintable(unsound), __FILE__,
                       __LINE__);
        if (!reply)
            return {{u"error"_s, reply.error().code}, {u"message"_s, reply.error().message}};
        return reply.value().value;
    }
    QJsonObject run(const char* name, const QJsonObject& args) {
        return run(*m_session, name, args);
    }
    QString must(const char* name, const QJsonObject& args) {
        const QJsonObject value = run(name, args);
        if (value.contains(u"error"_s))
            qFatal("%s: %s", name, qPrintable(value[u"message"_s].toString()));
        return value[u"id"_s].toString();
    }
    static QString copied(Session& session, const QString& objects, const char* how = "svg.copy") {
        const QJsonObject value = run(session, how, {{u"objects"_s, objects}});
        if (value.contains(u"error"_s))
            qFatal("%s: %s", how, qPrintable(value[u"message"_s].toString()));
        return value[u"svg"_s].toString();
    }
    QString copied(const QString& objects) { return copied(*m_session, objects); }
    QString cut(const QString& objects) { return copied(*m_session, objects, "svg.cut"); }
    QJsonObject paste(const QString& svg, QJsonObject more = {}) {
        more.insert(u"svg"_s, svg);
        if (!more.contains(u"on"_s))
            more.insert(u"on"_s, u"l1"_s);
        return run("svg.paste", more);
    }
    const Sheet& sheet() const { return *m_session->project().sheets.front(); }
    const Layer& layerNamed(const QString& name) const {
        for (const LayerPtr& layer : sheet().layers)
            if (layer->name == name)
                return *layer;
        qFatal("There is no layer %s", qPrintable(name));
    }
    static const Path& pathOf(const ObjectPtr& object) { return std::get<Path>(object->content); }
    static QStringList codes(const QJsonObject& value) {
        QStringList all;
        for (const QJsonValue& note : value[u"notes"_s].toArray())
            all << note[u"code"_s].toString();
        return all;
    }
    QString names() const {
        QStringList all;
        for (const LayerPtr& layer : sheet().layers)
            all << u"%1:%2"_s.arg(layer->name).arg(layer->objects.size());
        return all.join(u' ');
    }

private slots:
    void initTestCase() { addFont(); }

    // l1 "Layer 1": a rounded rectangle in an odd place, a text, a text on a circle and a group
    // in a group; l2 "Holes", red: a star that was turned and a plain line.
    void init() {
        m_session = newSession();
        must("draw.rectangle", {{u"on"_s, u"l1"_s},
                                {u"corner"_s, QJsonArray{10.1, 20.7}},
                                {u"size"_s, QJsonArray{33.3, 12.9}},
                                {u"radius"_s, 1.7}});
        must("draw.text", {{u"on"_s, u"l1"_s},
                           {u"text"_s, u"A\nAA"_s},
                           {u"family"_s, u"Hobel Squares"_s},
                           {u"em"_s, 7.3},
                           {u"at"_s, QJsonArray{100.1, 50.3}}});
        const QString circle = must(
            "draw.circle",
            {{u"on"_s, u"l1"_s}, {u"centre"_s, QJsonArray{200.3, 100.9}}, {u"radius"_s, 40.1}});
        must("draw.curvetext", {{u"on"_s, u"l1"_s},
                                {u"text"_s, u"AAA"_s},
                                {u"family"_s, u"Hobel Squares"_s},
                                {u"em"_s, 6.1},
                                {u"along"_s, circle}});
        must("arrange.group", {{u"objects"_s, circle + u" v2"_s}});
        must("draw.line", {{u"on"_s, u"l1"_s},
                           {u"from"_s, QJsonArray{0.1, 0.2}},
                           {u"to"_s, QJsonArray{0.3, 0.7}}});
        must("layer.add",
             {{u"sheet"_s, u"s1"_s}, {u"name"_s, u"Holes"_s}, {u"colour"_s, u"#FF0000"_s}});
        must("draw.star", {{u"on"_s, u"l2"_s},
                           {u"centre"_s, QJsonArray{300.1, 200.3}},
                           {u"outer"_s, 30.7},
                           {u"inner"_s, 12.3},
                           {u"tips"_s, 5}});
        must("transform.rotate", {{u"objects"_s, u"v7"_s}, {u"angle"_s, 17.3}});
        must("layer.set-active", {{u"id"_s, u"l1"_s}});
    }

    // Everything of a layer to another one and back: only the ids are others.
    void cutAndPasteToAndFro() {
        const Project before = m_session->project();
        const QString first = cut(u"layer=\"Layer 1\""_s);
        QCOMPARE(names(), u"Layer 1:0 Holes:1"_s);
        const QJsonObject there = paste(first, {{u"on"_s, u"l2"_s}});
        QCOMPARE(there[u"total"_s].toInt(), 4);
        QCOMPARE(codes(there), QStringList());
        QCOMPARE(names(), u"Layer 1:0 Holes:5"_s);
        QCOMPARE(sheet().activeLayer, u"l1"_s);
        QStringList ids;
        for (const QJsonValue& id : there[u"ids"_s].toArray())
            ids << id.toString();
        const QString second = cut(ids.join(u' '));
        QCOMPARE(paste(second)[u"total"_s].toInt(), 4);
        QCOMPARE(differenceOf(before, m_session->project()), QString());
    }

    // What is copied does not depend on how often it was copied before.
    void everyCopyIsTheSame() {
        const auto other = newSession();
        QCOMPARE(run(*other, "svg.paste",
                     {{u"on"_s, u"l1"_s},
                      {u"svg"_s, copied(u"all"_s)},
                      {u"to_its_layers"_s, true}})[u"total"_s]
                     .toInt(),
                 5);
        QCOMPARE(differenceOf(m_session->project(), other->project()), QString());
    }

    // What a newer version wrote comes along.
    void whatNobodyKnows() {
        Project project = m_session->project();
        Sheet sheet = *project.sheets.front();
        Layer layer = *sheet.layers.front();
        Object object = *layer.objects.front();
        object.unknown = {{u"urn:example:tools"_s, u"tool"_s, u"6 \"mm\""_s, u"t"_s}};
        std::get<Path>(object.content).unknownParams = {{u"later"_s, "{\"a\":1.0}"}};
        layer.objects.front() = std::make_shared<const Object>(std::move(object));
        layer.unknown = {{u"speed"_s, "[1.50,\"fast\"]"}};
        layer.unknownAttributes = {{u"urn:example:tools"_s, u"depth"_s, u"3"_s, u"t"_s}};
        sheet.layers.front() = std::make_shared<const Layer>(std::move(layer));
        project.sheets.front() = std::make_shared<const Sheet>(std::move(sheet));
        m_session = std::make_unique<Session>(registry(), project);
        QCOMPARE(problems(project), QStringList());

        const auto other = newSession();
        run(*other, "layer.rename", {{u"id"_s, u"l1"_s}, {u"name"_s, u"Mine"_s}});
        run(*other, "svg.paste",
            {{u"on"_s, u"l1"_s},
             {u"svg"_s, copied(u"layer=\"Layer 1\""_s)},
             {u"to_its_layers"_s, true}});
        const Sheet& there = *other->project().sheets.front();
        QCOMPARE(there.layers.size(), 2U);
        QCOMPARE(differenceOf(*project.sheets.front()->layers.front(), *there.layers[1]),
                 QString());
    }

    void oneStepEach() {
        const Project before = m_session->project();
        const auto steps = m_session->history().cursor;
        const QString svg = cut(u"all"_s);
        QCOMPARE(m_session->history().cursor, steps + 1);
        const auto other = newSession();
        const Project empty = other->project();
        run(*other, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, svg}, {u"to_its_layers"_s, true}});
        QCOMPARE(other->project().sheets.front()->layers.size(), 2U);
        run(*other, "project.undo", {});
        QCOMPARE(differenceOf(empty, other->project()), QString());
        QVERIFY(!other->canUndo());
        run("project.undo", {});
        QCOMPARE(differenceOf(before, m_session->project()), QString());
    }

    void copyChangesNothing() {
        const auto revision = m_session->revision();
        QVERIFY(!copied(u"all"_s).isEmpty());
        QCOMPARE(m_session->revision(), revision);
        QCOMPARE(run("svg.copy", {{u"objects"_s, u"width>5000"_s}})[u"error"_s].toString(),
                 u"not_found"_s);
    }

    // Our own layers carry their names for Inkscape too, and nothing else is copied.
    void onlyTheLayersOfTheObjects() {
        must("layer.add", {{u"sheet"_s, u"s1"_s}, {u"name"_s, u"Unused"_s}});
        const QString all = copied(u"all"_s);
        QCOMPARE(all.count(u"inkscape:groupmode=\"layer\""_s), 2);
        QVERIFY(all.contains(u"inkscape:label=\"Holes\""_s));
        QVERIFY(!all.contains(u"Unused"_s));
        const QString one = copied(u"v7"_s);
        QCOMPARE(one.count(u"inkscape:groupmode"_s), 1);
        QVERIFY(!one.contains(u"Layer 1"_s));
    }

    // One layer is there, with settings of its own, and one is not.
    void toItsLayers() {
        const QString svg = copied(u"all"_s);
        m_session = newSession();
        must("layer.rename", {{u"id"_s, u"l1"_s}, {u"name"_s, u"Holes"_s}});
        const QJsonObject value = paste(svg, {{u"to_its_layers"_s, true}});
        QCOMPARE(names(), u"Holes:1 Layer 1:4"_s);
        QCOMPARE(layerNamed(u"Holes"_s).colour, (Colour{0, 0, 255}));
        QCOMPARE(sheet().activeLayer, u"l1"_s);
        const QJsonArray layers = value[u"layers"_s].toArray();
        QCOMPARE(layers.size(), 2);
        QCOMPARE(layers[0][u"name"_s].toString(), u"Layer 1"_s);
        QCOMPARE(layers[0][u"new"_s].toBool(), true);
        QCOMPARE(layers[1][u"new"_s].toBool(), false);
        run("project.undo", {});
        QCOMPARE(names(), u"Holes:0"_s);
    }

    // None is there: they come above the others, in their order and with their colours.
    void toNewLayers() {
        const QString svg = copied(u"all"_s);
        m_session = newSession();
        must("layer.rename", {{u"id"_s, u"l1"_s}, {u"name"_s, u"Mine"_s}});
        paste(svg, {{u"to_its_layers"_s, true}});
        QCOMPARE(names(), u"Mine:0 Layer 1:4 Holes:1"_s);
        QCOMPARE(layerNamed(u"Holes"_s).colour, (Colour{255, 0, 0}));
    }

    void lockedLayers() {
        const QString svg = copied(u"all"_s);
        must("layer.lock", {{u"id"_s, u"l2"_s}});
        const auto revision = m_session->revision();
        const QJsonObject refused = paste(svg, {{u"to_its_layers"_s, true}});
        QCOMPARE(refused[u"error"_s].toString(), u"locked"_s);
        QVERIFY(refused[u"message"_s].toString().contains(u"Holes"_s));
        QCOMPARE(paste(svg, {{u"on"_s, u"l2"_s}})[u"error"_s].toString(), u"locked"_s);
        QCOMPARE(run("svg.cut", {{u"objects"_s, u"all"_s}})[u"error"_s].toString(), u"locked"_s);
        QCOMPARE(m_session->revision(), revision);
        QCOMPARE(paste(svg)[u"total"_s].toInt(), 5);
        // The active layer does not matter if nothing goes there.
        const QString cuts = copied(u"v1"_s);
        QCOMPARE(paste(cuts, {{u"on"_s, u"l2"_s}, {u"to_its_layers"_s, true}})[u"total"_s].toInt(),
                 1);
    }

    void hiddenLayer() {
        const QString svg = copied(u"all"_s);
        must("layer.show", {{u"id"_s, u"l2"_s}, {u"visible"_s, false}});
        const QJsonObject value = paste(svg, {{u"to_its_layers"_s, true}});
        const QJsonArray layers = value[u"layers"_s].toArray();
        QCOMPARE(layers[0][u"visible"_s].toBool(), true);
        QCOMPARE(layers[1][u"visible"_s].toBool(), false);
        QCOMPARE(layerNamed(u"Holes"_s).objects.size(), 2U);
    }

    void centred() {
        const QString svg = copied(u"v7"_s);
        paste(svg, {{u"centre"_s, QJsonArray{50, 60}}});
        geom::Bounds box;
        for (const geom::Contour& contour : pathOf(sheet().layers.front()->objects.back()).contours)
            box.include(contour.bounds());
        QVERIFY(geom::distance(0.5 * (box.min + box.max), {50, 60}) < 1e-9);
        QVERIFY(
            std::holds_alternative<StarShape>(pathOf(sheet().layers.front()->objects.back()).live));
    }

    // Through a program that adds blanks around it, or another kind of line ends.
    void blanksAround() {
        const QString svg = copied(u"all"_s);
        for (const QString& text : {u"\n\n  \t"_s + svg + u"\n\n  "_s, QChar(0xFEFF) + svg,
                                    QString(svg).replace(u"\n"_s, u"\r\n"_s), svg.trimmed()}) {
            const QJsonObject value = paste(text);
            QCOMPARE(value[u"error"_s].toString(), QString());
            QCOMPARE(value[u"total"_s].toInt(), 5);
            QCOMPARE(codes(value), QStringList());
        }
    }

    // The text of a file keeps the declaration, though its encoding is no longer true.
    void declaredOtherwise() {
        QString svg = copied(u"v1"_s);
        if (svg.startsWith(u"<?xml"_s))
            svg = svg.sliced(svg.indexOf(u"?>"_s) + 2);
        const QJsonObject value =
            paste(u"<?xml version=\"1.0\" encoding=\"UTF-16\"?>"_s + svg.trimmed());
        QCOMPARE(value[u"error"_s].toString(), QString());
        QCOMPARE(value[u"total"_s].toInt(), 1);
    }

    // Cut off at any place, and nothing or all of it is pasted.
    void cutOff() {
        const QString svg = copied(u"all"_s);
        const auto revision = m_session->revision();
        const qsizetype whole = svg.lastIndexOf(u"</svg>"_s) + 6;
        for (qsizetype length = 0; length < whole; length += 1 + length / 40) {
            const QJsonObject value = paste(svg.first(length));
            const QString code = value[u"error"_s].toString();
            QVERIFY2(code == u"damaged"_s || code == u"not_svg"_s,
                     qPrintable(u"%1 of %2: %3"_s.arg(length).arg(whole).arg(code)));
        }
        QCOMPARE(m_session->revision(), revision);
    }

    void damaged_data() {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::newRow("a tag") << u"</g>"_s << u"</h>"_s;
        QTest::newRow("quotation marks") << u"\""_s << QString(QChar(0x201C));
        QTest::newRow("a path") << u" d=\"M"_s << u" d=\"M 1 2 nonsense M"_s;
    }
    void damaged() {
        QFETCH(QString, from);
        QFETCH(QString, to);
        const auto revision = m_session->revision();
        const QString svg = copied(u"all"_s);
        QVERIFY(svg.contains(from));
        QCOMPARE(paste(QString(svg).replace(from, to))[u"error"_s].toString(), u"damaged"_s);
        QCOMPARE(m_session->revision(), revision);
    }

    // Signs that mean something in XML and JSON.
    void signsInAText() {
        for (const QString& family :
             {u"Noto Sans"_s, u"DejaVu Sans"_s, u"Liberation Sans"_s, u"Arial"_s}) {
            if (!QFontDatabase::families().contains(family))
                continue;
            must("draw.text", {{u"on"_s, u"l1"_s},
                               {u"at"_s, QJsonArray{0, 0}},
                               {u"text"_s, u"a <b> & \"c\" \\ 'd'\n]]> \u017e"_s},
                               {u"family"_s, family},
                               {u"em"_s, 10}});
            const auto other = newSession();
            const QJsonObject value =
                run(*other, "svg.paste",
                    {{u"on"_s, u"l1"_s}, {u"svg"_s, copied(u"all"_s)}, {u"to_its_layers"_s, true}});
            QCOMPARE(codes(value), QStringList());
            QCOMPARE(differenceOf(m_session->project(), other->project()), QString());
            return;
        }
        QSKIP("None of the usual fonts is installed.");
    }

    // It may come from a stranger: whatever it asks for, nothing of it arrives and nothing breaks.
    void beyondTheLimits_data() {
        QTest::addColumn<QString>("inside");
        QTest::newRow("far away") << u"<path d=\"M0 0H1e12V10H0Z\"/>"_s;
        QTest::newRow("not a number") << u"<path d=\"M0 0H1e999V10H0Z\"/>"_s;
        QTest::newRow("deep") << u"<g>"_s.repeated(100'000) + u"<path d=\"M0 0H5\"/>"_s +
                                     u"</g>"_s.repeated(100'000);
    }
    void beyondTheLimits() {
        QFETCH(const QString, inside);
        const auto revision = m_session->revision();
        const QJsonObject value =
            paste(u"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100mm\" height=\"100mm\" "
                  "viewBox=\"0 0 100 100\">"_s +
                  inside + u"</svg>"_s);
        QVERIFY2(!value[u"error"_s].toString().isEmpty(), "It was pasted");
        QCOMPARE(m_session->revision(), revision);
    }

    // The answer names the first 1024. The window reads the others in the document.
    void moreThanAnAnswerNames() {
        QString many = u"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100mm\" "
                       "height=\"100mm\" viewBox=\"0 0 100 100\">"_s;
        for (int i = 0; i < 1500; ++i)
            many += u"<path d=\"M%1 0V5\"/>"_s.arg(i % 100);
        const std::size_t before = sheet().layers.front()->objects.size();
        const QJsonObject value = paste(many + u"</svg>"_s);
        QCOMPARE(value[u"total"_s].toInt(), 1500);
        QCOMPARE(value[u"ids"_s].toArray().size(), 1024);
        QCOMPARE(sheet().layers.front()->objects.size(), before + 1500);
    }

    void notSvg() {
        for (const char* text : {"", "   ", "hello", "<html><body/></html>", "{\"a\":1}"})
            QCOMPARE(paste(QString::fromLatin1(text))[u"error"_s].toString(), u"not_svg"_s);
        QCOMPARE(paste(u"<svg xmlns=\"http://www.w3.org/2000/svg\"/>"_s)[u"error"_s].toString(),
                 u"empty"_s);
    }

    // SVG of any other kind goes through the import, onto the active layer.
    void foreign() {
        const QString svg =
            u"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100mm\" height=\"50mm\" "
            "viewBox=\"0 0 100 50\"><rect x=\"10\" y=\"5\" width=\"20\" height=\"10\"/></svg>"_s;
        for (const bool toLayers : {false, true}) {
            const QJsonObject value = paste(svg, {{u"to_its_layers"_s, toLayers}});
            QCOMPARE(value[u"total"_s].toInt(), 1);
            const Path& path = pathOf(sheet().layers.front()->objects.back());
            QVERIFY(std::holds_alternative<std::monostate>(path.live));
            const geom::Bounds box = path.contours.front().bounds();
            QVERIFY(geom::distance(box.min, {10, 35}) < 1e-9);
            QVERIFY(geom::distance(box.max, {30, 45}) < 1e-9);
        }
        QCOMPARE(names(), u"Layer 1:6 Holes:1"_s);
    }

    // For programs that know nothing of our attributes. Inkscape does not look at a viewBox here.
    void sizeForOthers() {
        const Path before = pathOf(sheet().layers.front()->objects.front());
        QString svg = copied(u"v1"_s);
        QVERIFY(!svg.contains(u"viewBox"_s));
        svg.replace(u"urn:hobelcam:1"_s, u"urn:example"_s);
        QCOMPARE(paste(svg)[u"total"_s].toInt(), 1);
        const Path& path = pathOf(sheet().layers.front()->objects.back());
        QVERIFY(std::holds_alternative<std::monostate>(path.live));
        const geom::Bounds was = before.contours.front().bounds();
        const geom::Bounds box = path.contours.front().bounds();
        QVERIFY(geom::distance(box.min, was.min) < 1e-9);
        QVERIFY(geom::distance(box.max, was.max) < 1e-9);
    }

    // With a viewBox the numbers would mean something else than in our own.
    void anotherScale() {
        const QString svg = copied(u"v1"_s);
        const auto live = [this] {
            const Path& path = pathOf(sheet().layers.front()->objects.back());
            return !std::holds_alternative<std::monostate>(path.live);
        };
        paste(svg);
        QVERIFY(live());
        paste(QString(svg).replace(u"<svg "_s, u"<svg viewBox=\"0 0 100 100\" "_s));
        QVERIFY(!live());
        paste(QString(svg).replace(u"scale(3.7795275590551181)"_s, u"scale(3.78)"_s));
        QVERIFY(!live());
        paste(QString(svg).replace(u"scale(3.7795275590551181) "_s, QString()));
        QVERIFY(!live());
    }

    // Another program stretched the rectangle and left our attributes as they were.
    void changedElsewhere() {
        const QString svg = copied(u"v1"_s);
        static const QRegularExpression places(u" d=\"[^\"]*\""_s);
        const QString stretched =
            QString(svg).replace(places, u" d=\"M 10 10 H 90 V 30 H 10 Z\""_s);
        QVERIFY(stretched != svg);
        const QJsonObject value = paste(stretched);
        QCOMPARE(codes(value), QStringList{u"not_live"_s});
        const Path& path = pathOf(sheet().layers.front()->objects.back());
        QVERIFY(std::holds_alternative<std::monostate>(path.live));
        QVERIFY(geom::distance(path.contours.front().bounds().max, {90, 30}) < 1e-6);
    }

    // What Inkscape 1.4.4 put on the clipboard after a rectangle of 100 x 50 with round corners,
    // the text HI and a group of a rectangle and a circle were changed there. It moves the drawing
    // to the corner of its page.
    void fromInkscape_data() {
        QTest::addColumn<QList<double>>("rectangle");
        QTest::addColumn<QList<double>>("group");
        QTest::newRow("moved") << QList<double>{0, 0, 100, 50} << QList<double>{190, 0, 260, 30};
        QTest::newRow("stretched")
            << QList<double>{0, 0, 200, 50} << QList<double>{380, 0, 520, 30};
        QTest::newRow("rotated") << QList<double>() << QList<double>();
    }
    void fromInkscape() {
        QFETCH(const QList<double>, rectangle);
        QFETCH(const QList<double>, group);
        QFile sample(QStringLiteral(HOBEL_TEST_DATA "/clipboard/") +
                     QString::fromLatin1(QTest::currentDataTag()) + u".svg"_s);
        QVERIFY(sample.open(QIODevice::ReadOnly));
        const auto other = newSession();
        const QJsonObject value =
            run(*other, "svg.paste",
                {{u"on"_s, u"l1"_s}, {u"svg"_s, QString::fromUtf8(sample.readAll())}});
        QCOMPARE(codes(value), (QStringList{u"pixels"_s, u"not_live"_s}));
        const auto& objects = other->project().sheets.front()->layers.front()->objects;
        QCOMPARE(objects.size(), 3U);
        const auto isAt = [](const geom::Bounds& box, const QList<double>& place) {
            return geom::distance(box.min, {place[0], place[1]}) < 1e-4 &&
                   geom::distance(box.max, {place[2], place[3]}) < 1e-4;
        };
        for (const ObjectPtr& object : {objects[0], objects[1]})
            QVERIFY(std::holds_alternative<std::monostate>(pathOf(object).live));
        const Group& held = std::get<Group>(objects[2]->content);
        QCOMPARE(held.children.size(), 2U);
        for (const ObjectPtr& object : held.children)
            QVERIFY(std::holds_alternative<std::monostate>(pathOf(object).live));
        geom::Bounds first;
        for (const auto& contour : pathOf(objects[0]).contours)
            first.include(contour.bounds());
        geom::Bounds third;
        for (const ObjectPtr& object : held.children)
            for (const auto& contour : pathOf(object).contours)
                third.include(contour.bounds());
        if (!rectangle.isEmpty()) {
            QVERIFY(isAt(first, rectangle));
            QVERIFY(isAt(third, group));
            return;
        }
        // Turned by 30 degrees: the straight sides keep their length.
        double longest = 0;
        for (const auto& segment : pathOf(objects[0]).contours.front().segments())
            longest = std::max(longest, geom::distance(segment.start(), segment.end()));
        QVERIFY(std::abs(longest - 90) < 1e-4);
    }

    // Another program kept our attributes and changed what stands around the objects.
    void changedAround_data() {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::addColumn<QString>("code"); // of the note, or of the refusal
        QTest::newRow("page moved") << u"translate(0 "_s << u"translate(5 "_s << u"not_live"_s;
        QTest::newRow("page higher") << u"translate(0 "_s << u"translate(0 1"_s << u"not_live"_s;
        QTest::newRow("path hidden") << u"<path "_s << u"<path display=\"none\" "_s << u"empty"_s;
        QTest::newRow("path hidden by a style")
            << u"<path "_s << u"<path style=\"display:none\" "_s << u"empty"_s;
    }
    void changedAround() {
        QFETCH(const QString, from);
        QFETCH(const QString, to);
        QFETCH(const QString, code);
        QString svg = copied(u"v1"_s);
        const qsizetype at = svg.indexOf(from);
        QVERIFY(at >= 0);
        svg.replace(at, from.size(), to);
        const auto other = newSession();
        const QJsonObject value = run(*other, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, svg}});
        const auto& objects = other->project().sheets.front()->layers.front()->objects;
        if (value.contains(u"error"_s)) {
            QCOMPARE(value[u"error"_s].toString(), code);
            QVERIFY(objects.empty());
            return;
        }
        QVERIFY2(codes(value).contains(code), qPrintable(codes(value).join(u' ')));
        QCOMPARE(objects.size(), 1U);
        QVERIFY(std::holds_alternative<std::monostate>(pathOf(objects.front()).live));
    }

    // The check is no secret. Whoever writes a right one can still not make a shape jump.
    void checkOfAnother() {
        const QString first = copied(u"v1"_s);
        QString svg = first;
        static const QRegularExpression radius(u"&quot;radius&quot;:1.7|\"radius\":1.7"_s);
        QVERIFY(svg.contains(radius));
        svg.replace(u"radius&quot;:1.7"_s, u"radius&quot;:2.7"_s);
        svg.replace(u"radius\":1.7"_s, u"radius\":2.7"_s);
        QVERIFY(svg != first);
        const auto other = newSession();
        const QJsonObject value = run(*other, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, svg}});
        QCOMPARE(codes(value), QStringList{u"not_live"_s});
        const auto& objects = other->project().sheets.front()->layers.front()->objects;
        QCOMPARE(objects.size(), 1U);
        QVERIFY(std::holds_alternative<std::monostate>(pathOf(objects.front()).live));
    }

    // Many layers that all go to one: the time grows with their number, not with its square,
    // and the answer has one row.
    void manyLayersOnOne() {
        const auto svg = [](int layers) {
            QString all = u"<svg xmlns=\"http://www.w3.org/2000/svg\" "
                          "xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\" "
                          "width=\"100mm\" height=\"100mm\" viewBox=\"0 0 100 100\">"_s;
            for (int i = 0; i < layers; ++i)
                all += u"<g inkscape:groupmode=\"layer\" inkscape:label=\"Layer 1\">"
                       "<path d=\"M %1 1 h 1\"/></g>"_s.arg(i % 90);
            return all + u"</svg>"_s;
        };
        const QString before = names();
        const QJsonObject value = paste(svg(20000), {{u"to_its_layers"_s, true}});
        QCOMPARE(value[u"total"_s].toInt(), 20000);
        QCOMPARE(value[u"layers_total"_s].toInt(), 1);
        const QJsonArray rows = value[u"layers"_s].toArray();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows[0][u"objects"_s].toInt(), 20000);
        QCOMPARE(sheet().layers.size(), 2U);
        must("project.undo", {});
        QCOMPARE(names(), before);
    }

    // A project has no room for so many. Not even the layers that are there get something then.
    void moreLayersThanAProjectHas() {
        const QString svg = copied(u"v1"_s);
        const qsizetype from = svg.indexOf(u"<g id=\"l1\""_s);
        const qsizetype to = svg.indexOf(u"</g>"_s, from) + 4;
        QVERIFY(from > 0 && to > from);
        const QString layer = svg.sliced(from, to - from);
        QString all = svg.first(to);
        for (int i = 0; i < 65536; ++i)
            all += QString(layer)
                       .replace(u"l1"_s, u"l%1"_s.arg(i + 10))
                       .replace(u"\"v1\""_s, u"\"v%1\""_s.arg(i + 10));
        all += svg.sliced(to);
        const Project before = m_session->project();
        for (const bool toItsLayers : {true, false}) {
            const QJsonObject value = paste(all, {{u"to_its_layers"_s, toItsLayers}});
            QCOMPARE(value[u"error"_s].toString(), u"limit"_s);
            QCOMPARE(differenceOf(m_session->project(), before), QString());
        }
    }

    void parametersWithoutAKind() {
        QString svg = copied(u"v1"_s);
        static const QRegularExpression kind(u" h:kind=\"[^\"]*\""_s);
        QVERIFY(svg.contains(kind));
        QCOMPARE(codes(paste(svg.remove(kind))), QStringList{u"not_live"_s});
    }

    // Only a file can bring such a name.
    void emptyNameOfALayer() {
        Project given = m_session->project();
        Sheet changed = *given.sheets.front();
        Layer unnamed = *changed.layers[1];
        unnamed.name.clear();
        changed.layers[1] = std::make_shared<const Layer>(std::move(unnamed));
        given.sheets.front() = std::make_shared<const Sheet>(std::move(changed));
        QCOMPARE(problems(given), QStringList());
        Session source(registry(), given);
        QString svg = copied(source, u"all"_s);
        svg.replace(u"translate(0 "_s, u"translate(1 "_s); // through the import
        const auto other = newSession();
        const QJsonObject value = run(
            *other, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, svg}, {u"to_its_layers"_s, true}});
        QVERIFY(!value.contains(u"error"_s));
        QCOMPARE(other->project().sheets.front()->layers.back()->name, QString());
    }

    // What somebody else added to our objects is not kept by an import, and it says so.
    void saysWhatItLeavesOut() {
        QString svg = copied(u"v1"_s);
        svg.replace(u"viewBox"_s, u"data-x"_s);
        const qsizetype root = svg.indexOf(u"<svg "_s);
        const qsizetype path = svg.indexOf(u"<path "_s);
        QVERIFY(root >= 0 && path > root);
        svg.insert(path + 6, u"x:mine=\"1\" style=\"fill:none\" "_s);
        svg.insert(root + 5, u"xmlns:x=\"urn:other\" "_s);
        const QJsonObject value = paste(svg);
        QVERIFY2(codes(value).contains(u"other_attributes"_s),
                 qPrintable(codes(value).join(u' ') + value[u"message"_s].toString()));
    }

    // At every place where a paste asks whether to go on: stopped there, nothing has changed.
    void cancelled() {
        struct Watch final : RunWatch {
            mutable int asked = 0;
            int stop = 0;
            bool isCancelled() const override { return ++asked == stop; }
            void progress(std::optional<double>, const QString&) override {}
            std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
        };
        const QJsonObject args{{u"on"_s, u"l1"_s}, {u"svg"_s, copied(u"all"_s)}};
        const Project before = m_session->project();
        const auto revision = m_session->revision();
        Watch whole;
        {
            const auto other = newSession();
            QVERIFY(other->run(u"svg.paste"_s, args, Author::Mcp, 0, &whole));
        }
        QVERIFY(whole.asked > 0);
        for (int stop = 1; stop <= whole.asked; ++stop) {
            Watch watch;
            watch.stop = stop;
            const auto reply = m_session->run(u"svg.paste"_s, args, Author::Mcp, 0, &watch);
            QVERIFY(!reply);
            QCOMPARE(reply.error().code, u"cancelled"_s);
            QCOMPARE(m_session->revision(), revision);
            QCOMPARE(differenceOf(m_session->project(), before), QString());
        }
    }

    // The parameters say what is drawn, though nothing says that nobody touched it.
    void withoutTheCheck() {
        QString svg = copied(u"all"_s);
        static const QRegularExpression check(u" h:check=\"[^\"]*\""_s);
        QVERIFY(svg.contains(check));
        const auto other = newSession();
        const QJsonObject value =
            run(*other, "svg.paste",
                {{u"on"_s, u"l1"_s}, {u"svg"_s, svg.remove(check)}, {u"to_its_layers"_s, true}});
        QCOMPARE(codes(value), QStringList());
        QCOMPARE(differenceOf(m_session->project(), other->project()), QString());
    }

    void missingFont() {
        const QString svg = copied(u"v4 v5"_s);
        QVERIFY(QFontDatabase::removeApplicationFont(m_font));
        const auto other = newSession();
        const QJsonObject value = run(*other, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, svg}});
        addFont();
        QCOMPARE(codes(value), QStringList());
        int texts = 0, plain = 0, empty = 0;
        const auto& objects = other->project().sheets.front()->layers.front()->objects;
        QCOMPARE(objects.size(), 2U);
        // The text along the circle, and the group of the circle and the other text.
        for (const ObjectPtr& object : objects)
            hobel::doc::detail::eachPath(*object, [&](const Object&, const Path& path) {
                texts += std::holds_alternative<TextShape>(path.live) ? 1 : 0;
                texts += std::holds_alternative<CurveTextShape>(path.live) ? 1 : 0;
                plain += std::holds_alternative<std::monostate>(path.live) ? 1 : 0;
                empty += path.contours.empty() ? 1 : 0;
            });
        QCOMPARE(texts, 2);
        QCOMPARE(plain, 0);
        QCOMPARE(empty, 0);
    }

    void throughAFile() {
        QTemporaryDir folder;
        const QString file = folder.filePath(u"a.svg"_s);
        const QJsonObject value = run("svg.copy", {{u"objects"_s, u"all"_s}, {u"file"_s, file}});
        QCOMPARE(value[u"error"_s].toString(), QString());
        QVERIFY(!value.contains(u"svg"_s));
        const auto other = newSession();
        run(*other, "svg.paste",
            {{u"on"_s, u"l1"_s}, {u"file"_s, file}, {u"to_its_layers"_s, true}});
        QCOMPARE(differenceOf(m_session->project(), other->project()), QString());
        QCOMPARE(run("svg.paste", {{u"on"_s, u"l1"_s}})[u"error"_s].toString(),
                 u"missing_argument"_s);
        QCOMPARE(paste(u"<svg/>"_s, {{u"file"_s, file}})[u"error"_s].toString(),
                 u"conflicting_arguments"_s);
    }

    // The window fills the clipboard from it before it cuts.
    void previewOfACut() {
        QTemporaryDir folder;
        const auto preview = [&](const QString& file) {
            return run("svg.cut",
                       {{u"objects"_s, u"all"_s}, {u"file"_s, file}, {u"dry_run"_s, true}});
        };
        const QString svg = copied(u"all"_s);
        const Project before = m_session->project();
        const QString file = folder.filePath(u"a.svg"_s);
        QCOMPARE(preview(file)[u"error"_s].toString(), QString());
        QCOMPARE(differenceOf(m_session->project(), before), QString());
        QFile written(file);
        QVERIFY(written.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(written.readAll()), svg);

        must("layer.lock", {{u"id"_s, u"l2"_s}});
        const QString refused = folder.filePath(u"b.svg"_s);
        QCOMPARE(preview(refused)[u"error"_s].toString(), u"locked"_s);
        QVERIFY(!QFile::exists(refused));
    }
};

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    if (!hobel::test::applyTestLocale())
        return 1;
    const hobel::test::PrivateState state;
    TestClipboardCommands test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "tst_clipboard_commands.moc"
