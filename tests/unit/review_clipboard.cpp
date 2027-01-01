// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks of svg.copy, svg.cut and svg.paste: awkward numbers there and back, names that
// are hard to write, and SVG of ours that somebody has changed around the paths.
#include "doc/commands.h"
#include "doc/commands_common.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
#include "hobel/file_writer.h"
#include "io/hbl_write.h"
#include "support/test_main.h"
#include "text/outline.h"

#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <array>
#include <memory>
#include <random>
#include <variant>

using namespace hobel;
using namespace hobel::doc;
using namespace Qt::StringLiterals;

namespace {

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (auto* add : {addStructureCommands, addTransformCommands, addDrawCommands})
            if (!add(made))
                qFatal("The commands do not fit together");
        if (!addClipboardCommands(made, {host::writeClip, host::readClip, host::writeWholeFile,
                                         text::outlineOf, text::outlineAlong}))
            qFatal("The commands do not fit together");
        return made;
    }();
    return r;
}

std::unique_ptr<Session> project() {
    return std::make_unique<Session>(registry(), hobel::test::emptyProject());
}

// The value, or the error's code under "error".
QJsonObject run(Session& session, const char* name, const QJsonObject& args) {
    const auto reply = session.run(QString::fromLatin1(name), args, Author::Mcp);
    return reply ? reply.value().value : QJsonObject{{u"error"_s, reply.error().code}};
}

std::vector<ObjectPtr> objectsOf(const Session& session, std::size_t layer) {
    return session.project().sheets[0]->layers[layer]->objects;
}

const Path& pathOf(const ObjectPtr& object) {
    return std::get<Path>(object->content);
}

bool isLive(const ObjectPtr& object) {
    return !std::holds_alternative<std::monostate>(pathOf(object).live);
}

// Lines, arcs up to nearly half a circle and curves, between 1e-7 and 1e8 mm.
std::vector<geom::Contour> awkwardContours(int count) {
    std::mt19937_64 random(7);
    std::uniform_real_distribution<double> unit(-1, 1);
    const auto number = [&] {
        constexpr std::array kSizes{1e-7, 1e-3, 1.0, 100.0, 1e4, 1e6, 1e8};
        return unit(random) * kSizes[random() % kSizes.size()];
    };
    const auto point = [&] {
        const double x = number();
        return geom::Vec2{x, number()};
    };
    std::vector<geom::Contour> all;
    while (int(all.size()) < count) {
        geom::ContourBuilder builder(point());
        for (auto left = 1 + random() % 6; left > 0; --left) {
            const geom::Vec2 end = point();
            const auto kind = random() % 4;
            if (kind == 0) {
                builder.lineTo(end);
            } else if (kind == 1) {
                builder.arcTo(end, unit(random));
            } else if (kind == 2) {
                const double nearlyHalf = 1 - 1e-15 * double(random() % 200);
                builder.arcTo(end, random() % 2 ? nearlyHalf : -nearlyHalf);
            } else {
                const geom::Vec2 first = point();
                builder.cubicTo(first, point(), end);
            }
        }
        if (auto made = random() % 2 ? builder.close() : builder.open())
            all.push_back(*std::move(made));
    }
    return all;
}

// With these on its only layer.
Project withObjects(std::vector<ObjectPtr> objects) {
    Project made = hobel::test::emptyProject();
    const auto sheet = std::make_shared<Sheet>(*made.sheets[0]);
    const auto layer = std::make_shared<Layer>(*sheet->layers[0]);
    made.next = {2, 2, qint64(objects.size()) + 1};
    layer->objects = std::move(objects);
    sheet->layers[0] = layer;
    made.sheets[0] = sheet;
    return made;
}

// A live rectangle from (10, 10) to (40, 30), as SVG.
QString rectangleSvg() {
    const auto from = project();
    run(*from, "draw.rectangle",
        {{u"on"_s, u"l1"_s},
         {u"corner"_s, QJsonArray{10, 10}},
         {u"size"_s, QJsonArray{30, 20}},
         {u"radius"_s, 4}});
    return run(*from, "svg.copy", {{u"objects"_s, u"all"_s}})[u"svg"_s].toString();
}

} // namespace

class ReviewClipboard : public QObject {
    Q_OBJECT

private slots:
    void keepsEveryDigit() {
        const std::vector<geom::Contour> contours = awkwardContours(2000);
        Project made = hobel::test::emptyProject();
        const auto sheet = std::make_shared<Sheet>(*made.sheets[0]);
        const auto layer = std::make_shared<Layer>(*sheet->layers[0]);
        for (const geom::Contour& contour : contours) {
            Path path;
            path.contours = {contour};
            layer->objects.push_back(std::make_shared<const Object>(
                Object{u"v%1"_s.arg(layer->objects.size() + 1), std::move(path), {}}));
        }
        sheet->layers[0] = layer;
        made.sheets[0] = sheet;
        made.next = {2, 2, qint64(contours.size()) + 1};
        Session session(registry(), std::move(made));
        const QString other =
            run(session, "layer.add", {{u"sheet"_s, u"s1"_s}, {u"name"_s, u"B"_s}})[u"id"_s]
                .toString();
        const QTemporaryDir dir;
        const auto move = [&](const QString& from, const QString& to) {
            const QString file = dir.filePath(from);
            const auto cut =
                run(session, "svg.cut", {{u"objects"_s, u"layer="_s + from}, {u"file"_s, file}});
            const auto pasted = run(session, "svg.paste", {{u"on"_s, to}, {u"file"_s, file}});
            return !cut.contains(u"error"_s) && !pasted.contains(u"error"_s) &&
                   pasted[u"notes_total"_s].toInt() == 0;
        };
        const auto isAsBefore = [&](std::size_t at) {
            return std::ranges::equal(objectsOf(session, at), contours,
                                      [](const ObjectPtr& object, const geom::Contour& contour) {
                                          return pathOf(object).contours == std::vector{contour};
                                      });
        };
        QVERIFY(move(u"l1"_s, other));
        QVERIFY(objectsOf(session, 0).empty() && isAsBefore(1));
        QVERIFY(move(other, u"l1"_s));
        QVERIFY(objectsOf(session, 1).empty() && isAsBefore(0));
    }

    void findsLayersByTheirExactNames() {
        for (const QString& name :
             {u"Cut"_s, u" Cut"_s, u"cut"_s, u"Cut  2"_s, u"a/b\\c"_s, u"tab\tand\nline"_s,
              u"\u0001\ufffe"_s, u"<&\"'>"_s, u"\U0001F600"_s, QString(100000, u'x')}) {
            const auto from = project();
            run(*from, "layer.rename", {{u"id"_s, u"l1"_s}, {u"name"_s, name}});
            run(*from, "draw.rectangle",
                {{u"on"_s, u"l1"_s},
                 {u"corner"_s, QJsonArray{0, 0}},
                 {u"size"_s, QJsonArray{5, 5}}});
            const QString svg =
                run(*from, "svg.copy", {{u"objects"_s, u"all"_s}})[u"svg"_s].toString();
            const auto to = project();
            run(*to, "layer.rename", {{u"id"_s, u"l1"_s}, {u"name"_s, u"Cut 2"_s}});
            const QJsonObject paste{
                {u"on"_s, u"l1"_s}, {u"svg"_s, svg}, {u"to_its_layers"_s, true}};
            QVERIFY(!run(*to, "svg.paste", paste).contains(u"error"_s));
            // The second time it is there.
            QVERIFY(!run(*to, "svg.paste", paste).contains(u"error"_s));
            const auto& layers = to->project().sheets[0]->layers;
            QCOMPARE(layers.size(), std::size_t(2));
            QCOMPARE(layers[1]->name, name);
            QCOMPARE(layers[1]->objects.size(), std::size_t(2));
        }
    }

    // Written in another way, but the same drawing in the same place.
    void staysLiveInOtherWords() {
        const QString svg = rectangleSvg();
        QVERIFY(svg.contains(u"</svg>"_s));
        const qsizetype start = svg.indexOf(u'>', svg.indexOf(u"<svg"_s)) + 1;
        for (const QString& each :
             {svg, QString(svg).insert(start, u"<title>x</title>"_s), QString(svg).remove(u'\n'),
              QString(svg).replace(u"</svg>"_s, u"</g></svg>"_s).insert(start, u"<g>"_s)}) {
            const auto to = project();
            const auto pasted = run(*to, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, each}});
            QCOMPARE(pasted[u"notes_total"_s].toInt(-1), 0);
            QVERIFY(isLive(objectsOf(*to, 0).at(0)));
        }
    }

    // Changed around the paths, whose own numbers and checksums are as before.
    void seesWhatChangedAround_data() {
        QTest::addColumn<QString>("before");
        QTest::addColumn<QString>("after");
        QTest::newRow("right") << u"translate(0 400)"_s << u"translate(5 400)"_s;
        QTest::newRow("down") << u"translate(0 400)"_s << u"translate(0 300)"_s;
    }
    void seesWhatChangedAround() {
        QFETCH(const QString, before);
        QFETCH(const QString, after);
        QString svg = rectangleSvg();
        QCOMPARE(svg.count(before), 1);
        svg.replace(before, after);
        const auto to = project();
        const auto pasted = run(*to, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, svg}});
        QCOMPARE(pasted[u"total"_s].toInt(), 1);
        QVERIFY(!isLive(objectsOf(*to, 0).at(0)));
    }

    void hiddenElsewhereIsHiddenHere() {
        QString svg = rectangleSvg();
        const qsizetype layer = svg.indexOf(u"<g id=\"l1\""_s);
        QVERIFY(layer > 0);
        svg.insert(layer + 2, u" style=\"display:none\""_s);
        const auto to = project();
        run(*to, "layer.rename", {{u"id"_s, u"l1"_s}, {u"name"_s, u"Other"_s}});
        QVERIFY(!run(*to, "svg.paste",
                     {{u"on"_s, u"l1"_s}, {u"svg"_s, svg}, {u"to_its_layers"_s, true}})
                     .contains(u"error"_s));
        QCOMPARE(to->project().sheets[0]->layers.size(), std::size_t(2));
        QVERIFY(!to->project().sheets[0]->layers[1]->visible);
    }

    // A project keeps such attributes of other programs, and shows the object all the same. Once it
    // is cut, the clipboard is the only place where it still is.
    void pastesWhatItCut_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("value");
        QTest::newRow("nothing") << u"class"_s << u"x"_s;
        QTest::newRow("style") << u"style"_s << u"display:none"_s;
        QTest::newRow("display") << u"display"_s << u"none"_s;
        QTest::newRow("visibility") << u"visibility"_s << u"hidden"_s;
    }
    void pastesWhatItCut() {
        QFETCH(const QString, name);
        QFETCH(const QString, value);
        const auto from = project();
        for (int i = 0; i < 2; ++i)
            run(*from, "draw.rectangle",
                {{u"on"_s, u"l1"_s},
                 {u"corner"_s, QJsonArray{0, 0}},
                 {u"size"_s, QJsonArray{5, 5}}});
        std::vector<ObjectPtr> objects = objectsOf(*from, 0);
        QCOMPARE(objects.size(), std::size_t(2));
        objects[0] = std::make_shared<const Object>(
            Object{objects[0]->id, objects[0]->content, {{QString(), name, value}}});
        Session session(registry(), withObjects(std::move(objects)));
        const auto cut = run(session, "svg.cut", {{u"objects"_s, u"all"_s}});
        QCOMPARE(cut[u"total"_s].toInt(), 2);
        const auto pasted =
            run(session, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, cut[u"svg"_s]}});
        QCOMPARE(pasted[u"total"_s].toInt(), 2);
    }

    // The same on everything around the object.
    void pastesWhatIsInsideOfSuch() {
        const auto from = project();
        run(*from, "draw.rectangle",
            {{u"on"_s, u"l1"_s}, {u"corner"_s, QJsonArray{0, 0}}, {u"size"_s, QJsonArray{5, 5}}});
        const ObjectPtr drawn = objectsOf(*from, 0).front();
        const hobel::doc::Attributes looks = {{QString(), u"style"_s, u"display:none"_s},
                                              {QString(), u"visibility"_s, u"hidden"_s}};
        Project made = withObjects(
            {std::make_shared<const Object>(Object{u"v2"_s, hobel::doc::Group{{drawn}}, looks})});
        const auto sheet = std::make_shared<Sheet>(*made.sheets[0]);
        const auto layer = std::make_shared<Layer>(*sheet->layers[0]);
        made.next = {2, 2, 3};
        layer->unknownAttributes = looks;
        sheet->layers[0] = layer;
        sheet->rootAttributes = looks;
        sheet->wrapperAttributes = looks;
        made.sheets[0] = sheet;
        Session session(registry(), made);
        const auto cut = run(session, "svg.cut", {{u"objects"_s, u"all"_s}});
        QCOMPARE(cut[u"error"_s].toString(), QString());
        const auto pasted =
            run(session, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, cut[u"svg"_s]}});
        QCOMPARE(pasted[u"total"_s].toInt(), 1);
        QCOMPARE(pasted[u"notes_total"_s].toInt(), 0);
        const ObjectPtr again = objectsOf(session, 0).front();
        const auto* group = std::get_if<hobel::doc::Group>(&again->content);
        QVERIFY(group);
        QCOMPARE(group->children.size(), std::size_t(1));
        const auto* path = std::get_if<Path>(&group->children[0]->content);
        QVERIFY(path && !std::holds_alternative<std::monostate>(path->live)); // still a rectangle
    }

    // Left out of the clipboard only, and only these: not what merely has such a name.
    void keepsTheLooksElsewhere() {
        const QString tools = u"urn:example:tools"_s;
        const hobel::doc::Attributes all = {
            {QString(), u"style"_s, u"display:none"_s}, {QString(), u"display"_s, u"none"_s},
            {QString(), u"visibility"_s, u"hidden"_s},  {tools, u"style"_s, u"rough"_s, u"t"_s},
            {QString(), u"Display"_s, u"wide"_s},       {QString(), u"styles"_s, u"two"_s}};
        const auto from = project();
        run(*from, "draw.rectangle",
            {{u"on"_s, u"l1"_s}, {u"corner"_s, QJsonArray{0, 0}}, {u"size"_s, QJsonArray{5, 5}}});
        Object object = *objectsOf(*from, 0).front();
        object.unknown = all;
        Session session(registry(), withObjects({std::make_shared<const Object>(object)}));
        const auto copied = run(session, "svg.copy", {{u"objects"_s, u"all"_s}});
        QCOMPARE(copied[u"error"_s].toString(), QString());
        QCOMPARE(objectsOf(session, 0).front()->unknown, all);

        const io::HblEntries written = io::hblEntries(session.project(), {u"Test"_s, u"1"_s});
        QVERIFY(!written.error);
        QByteArray file;
        for (const io::ZipEntry& each : written.entries)
            file += each.bytes;
        for (const char* one : {" style=\"display:none\"", " display=\"none\"",
                                " visibility=\"hidden\"", " t:style=\"rough\""})
            QVERIFY2(file.contains(one), one);

        run(session, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, copied[u"svg"_s]}});
        QCOMPARE(objectsOf(session, 0).size(), std::size_t(2));
        QVERIFY(isLive(objectsOf(session, 0).back()));
        // Sorted, as always when they are written.
        const hobel::doc::Attributes& left = objectsOf(session, 0).back()->unknown;
        QCOMPARE(left.size(), std::size_t(3));
        QVERIFY(std::is_permutation(left.begin(), left.end(), all.begin() + 3));
    }

    // The preview's file is still there if the window could not remove it.
    void doesNotCutIntoAFileThatIsThere() {
        Session session(registry(), hobel::test::emptyProject());
        run(session, "draw.rectangle",
            {{u"on"_s, u"l1"_s}, {u"corner"_s, QJsonArray{0, 0}}, {u"size"_s, QJsonArray{5, 5}}});
        const QTemporaryDir dir;
        QJsonObject args{{u"objects"_s, u"all"_s}, {u"file"_s, dir.filePath(u"drawing.svg"_s)}};
        args[u"dry_run"_s] = true;
        QVERIFY(!run(session, "svg.cut", args).contains(u"error"_s));
        args.remove(u"dry_run"_s);
        QCOMPARE(run(session, "svg.cut", args)[u"error"_s].toString(), u"already_exists"_s);
        QCOMPARE(objectsOf(session, 0).size(), std::size_t(1));
        QVERIFY(QFile::remove(args[u"file"_s].toString()));
        QVERIFY(!run(session, "svg.cut", args).contains(u"error"_s));
        QCOMPARE(objectsOf(session, 0).size(), std::size_t(0));
    }

    // More than 256 MiB from few objects, as their parameters are so long. They share their memory.
    void doesNotCutWhatIsTooLargeToPaste() {
        geom::ContourBuilder line({0, 0});
        line.lineTo({1, 1});
        Path path;
        path.contours = {*line.open()};
        path.live =
            UnknownShape{u"later"_s, {{u"data"_s, '"' + QByteArray(1'000'000, 'x') + '"'}}, false};
        std::vector<ObjectPtr> objects;
        while (objects.size() < 270)
            objects.push_back(
                std::make_shared<const Object>(Object{u"v%1"_s.arg(objects.size() + 1), path, {}}));
        Session session(registry(), withObjects(std::move(objects)));
        const QTemporaryDir dir;
        const QString file = dir.filePath(u"drawing.svg"_s);
        const auto cut = run(session, "svg.cut", {{u"objects"_s, u"all"_s}, {u"file"_s, file}});
        QCOMPARE(cut[u"error"_s].toString(), u"limit"_s);
        QCOMPARE(objectsOf(session, 0).size(), std::size_t(270));
        QVERIFY(!QFileInfo::exists(file));
    }

    void changesNothingWhenRefused() {
        const QString svg = rectangleSvg();
        const auto to = project();
        run(*to, "layer.add", {{u"sheet"_s, u"s1"_s}, {u"name"_s, u"Two"_s}});
        const auto revision = to->revision();
        for (qsizetype end = 0; end < svg.trimmed().size(); end += 7)
            QVERIFY(
                run(*to, "svg.paste",
                    {{u"on"_s, u"l1"_s}, {u"svg"_s, svg.first(end)}, {u"to_its_layers"_s, true}})
                    .contains(u"error"_s));
        for (const QString& each : {svg + u"and more"_s, svg + svg, u"See: "_s + svg})
            QVERIFY(
                run(*to, "svg.paste", {{u"on"_s, u"l1"_s}, {u"svg"_s, each}}).contains(u"error"_s));
        QCOMPARE(to->revision(), revision);
        QCOMPARE(to->project().sheets[0]->layers.size(), std::size_t(2));
    }
};

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    if (!hobel::test::applyTestLocale())
        return 1;
    const hobel::test::PrivateState state;
    ReviewClipboard test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "review_clipboard.moc"
