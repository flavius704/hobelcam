// SPDX-License-Identifier: EUPL-1.2
// view.render: which part of which sheet is drawn, and where the picture goes. The painter only
// notes what it is given; pictures themselves are in tst_picture.cpp.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <optional>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;
using namespace Qt::StringLiterals;

namespace {

struct Fake {
    QByteArray png = "picture";
    std::optional<Error> refusal;     // of the painter
    std::optional<Error> fileRefusal; // of the writer
    int drawn = 0;
    int written = 0;
    QString sheet;
    PictureRequest asked;
    QByteArray bytes;
    FileRequest file;
};

Fake& fake() {
    static Fake f;
    return f;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        const auto painter = [](const CommandContext&, const Sheet& sheet,
                                const PictureRequest& request) -> Result<SheetPicture> {
            ++fake().drawn;
            fake().sheet = sheet.id;
            fake().asked = request;
            if (fake().refusal)
                return *fake().refusal;
            SheetPicture picture{fake().png, 200, 100, {}, 7};
            picture.shown.include(geom::Vec2{-1.5, -2});
            picture.shown.include(geom::Vec2{30, 40.25});
            return picture;
        };
        const auto files = [](const CommandContext&, const QByteArray& bytes,
                              const FileRequest& request) -> Result<bool> {
            ++fake().written;
            fake().bytes = bytes;
            fake().file = request;
            if (fake().fileRefusal)
                return *fake().fileRefusal;
            return true;
        };
        if (!addSelectionCommands(made) || !addViewCommands(made, painter, files))
            qFatal("The commands do not fit together");
        return made;
    }();
    return r;
}

// s1 of 600 x 400 mm: l1 with v1 at 100,100 to 120,120 and the group v2 of v3 at 200,300 to
// 210,310. s2: l2 with v4.
Project sample() {
    Project p = hobel::test::emptyProject();
    p.next = {3, 3, 5};
    p.sheets = {sheet(u"s1"_s, u"Front"_s,
                      {layer(u"l1"_s, u"Cut"_s,
                             {square(u"v1"_s, 100, 100, 20),
                              group(u"v2"_s, {square(u"v3"_s, 200, 300, 10)})})}),
                sheet(u"s2"_s, u"Back"_s, {layer(u"l2"_s, u"Back"_s, {square(u"v4"_s, 0, 0)})})};
    return p;
}

Result<Reply> run(QJsonObject arguments) {
    Session session(registry(), sample());
    if (!arguments.contains(u"sheet"))
        arguments.insert(u"sheet"_s, u"s1"_s);
    return session.run(u"view.render"_s, arguments, Author::Mcp);
}

QString area(const geom::Bounds& bounds) {
    const auto text = [](double value) { return QString::number(value, 'f', 3); };
    return QStringList{text(bounds.min.x), text(bounds.min.y), text(bounds.max.x),
                       text(bounds.max.y)}
        .join(u' ');
}

} // namespace

class TestDocView : public QObject {
    Q_OBJECT

private slots:
    void init() { fake() = {}; }

    void defaults() {
        const auto reply = run({});
        QVERIFY(reply);
        QCOMPARE(fake().sheet, u"s1"_s);
        QCOMPARE(fake().asked.longSide, 1024);
        QVERIFY(!fake().asked.hasLabels && !fake().asked.hasGrid);
        QCOMPARE(area(fake().asked.area), u"-12.000 -12.000 612.000 412.000"_s);
        QCOMPARE(fake().written, 0);
        QVERIFY(!reply.value().modifies);
        const QJsonObject value = reply.value().value;
        QCOMPARE(value, (QJsonObject{{u"image"_s, u"cGljdHVyZQ=="_s},
                                     {u"width"_s, 200},
                                     {u"height"_s, 100},
                                     {u"min"_s, QJsonArray{-1.5, -2}},
                                     {u"max"_s, QJsonArray{30, 40.25}},
                                     {u"labels_left_out"_s, 7}}));
    }

    void whatIsAsked() {
        QVERIFY(run(
            {{u"sheet"_s, u"s2"_s}, {u"pixels"_s, 300}, {u"labels"_s, true}, {u"grid"_s, false}}));
        QCOMPARE(fake().sheet, u"s2"_s);
        QCOMPARE(fake().asked.longSide, 300);
        QVERIFY(fake().asked.hasLabels && !fake().asked.hasGrid);
        QVERIFY(run({{u"grid"_s, true}}));
        QVERIFY(!fake().asked.hasLabels && fake().asked.hasGrid);
    }

    void areas_data() {
        QTest::addColumn<QJsonObject>("arguments");
        QTest::addColumn<QString>("expected");
        const auto points = [](double a, double b, double c, double d) {
            return QJsonObject{{u"min"_s, QJsonArray{a, b}}, {u"max"_s, QJsonArray{c, d}}};
        };
        QTest::newRow("part") << points(10, 20, 30, 50) << u"10.000 20.000 30.000 50.000"_s;
        QTest::newRow("beside the sheet")
            << points(-500, -20, -300, -10) << u"-500.000 -20.000 -300.000 -10.000"_s;
        QTest::newRow("smallest") << points(10, 20, 10.01, 20.01)
                                  << u"10.000 20.000 10.010 20.010"_s;
        // A tenth of the longer side around them.
        QTest::newRow("around one")
            << QJsonObject{{u"around"_s, u"v1"_s}} << u"98.000 98.000 122.000 122.000"_s;
        QTest::newRow("around a group")
            << QJsonObject{{u"around"_s, u"v2"_s}} << u"199.000 299.000 211.000 311.000"_s;
        QTest::newRow("around both")
            << QJsonObject{{u"around"_s, u"sheet=s1"_s}} << u"79.000 79.000 231.000 331.000"_s;
    }
    void areas() {
        QFETCH(const QJsonObject, arguments);
        QFETCH(const QString, expected);
        const auto reply = run(arguments);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        QCOMPARE(area(fake().asked.area), expected);
    }

    void refusals_data() {
        QTest::addColumn<QJsonObject>("arguments");
        QTest::addColumn<QString>("expected");
        const QJsonArray a{10, 20};
        const QJsonArray b{30, 50};
        const auto row = [](const char* name, const QJsonObject& arguments, const char* expected) {
            QTest::newRow(name) << arguments << QString::fromLatin1(expected);
        };
        row("no such sheet", {{u"sheet"_s, u"s9"_s}}, "not_found sheet");
        row("min alone", {{u"min"_s, a}}, "missing_argument max");
        row("max alone", {{u"max"_s, a}}, "missing_argument min");
        row("wrong way round", {{u"min"_s, b}, {u"max"_s, a}}, "out_of_range max");
        row("no height", {{u"min"_s, a}, {u"max"_s, QJsonArray{30, 20}}}, "out_of_range max");
        row("no width", {{u"min"_s, a}, {u"max"_s, QJsonArray{10, 50}}}, "out_of_range max");
        row("too far", {{u"min"_s, a}, {u"max"_s, QJsonArray{2e9, 50}}}, "out_of_range max");
        row("too far down", {{u"min"_s, QJsonArray{0, -2e9}}, {u"max"_s, b}}, "out_of_range min");
        row("both ways", {{u"min"_s, a}, {u"max"_s, b}, {u"around"_s, u"v1"_s}},
            "invalid_format around");
        row("other sheet", {{u"around"_s, u"v4"_s}}, "wrong_sheet around");
        row("no such object", {{u"around"_s, u"v99"_s}}, "not_found around");
        row("nothing there", {{u"around"_s, u"sheet=s1 kind=text"_s}}, "not_found around");
        row("not a selector", {{u"around"_s, u"width="_s}}, "invalid_format around");
        row("nothing is selected without a window", {{u"around"_s, u"selected"_s}},
            "no_gui around");
        row("too few pixels", {{u"pixels"_s, 63}}, "out_of_range pixels");
        row("too many pixels", {{u"pixels"_s, 4097}}, "out_of_range pixels");
        row("other format", {{u"file"_s, u"/tmp/picture.jpg"_s}}, "unknown_format file");
    }
    void refusals() {
        QFETCH(const QJsonObject, arguments);
        QFETCH(const QString, expected);
        const auto reply = run(arguments);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code + u' ' + reply.error().argument, expected);
        QCOMPARE(fake().drawn, 0);
        QCOMPARE(fake().written, 0);
    }

    void file() {
        const auto reply = run({{u"file"_s, u"/tmp/a.PNG"_s}, {u"overwrite"_s, true}});
        QVERIFY(reply);
        QCOMPARE(fake().bytes, fake().png);
        QCOMPARE(fake().file.file, u"/tmp/a.PNG"_s);
        QVERIFY(fake().file.mayOverwrite);
        QCOMPARE(reply.value().value.value(u"file").toString(), u"/tmp/a.PNG"_s);
        QVERIFY(!reply.value().value.contains(u"image"));
        QVERIFY(run({{u"file"_s, u"/tmp/a.png"_s}}));
        QVERIFY(!fake().file.mayOverwrite);
    }

    void failures() {
        fake().fileRefusal = Error{u"already_exists"_s, u"There is one."_s, {}, u"file"_s};
        auto reply = run({{u"file"_s, u"/tmp/a.png"_s}});
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"already_exists"_s);
        fake() = {};
        fake().refusal = CommandContext::cancelled();
        reply = run({{u"file"_s, u"/tmp/a.png"_s}});
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, CommandContext::cancelled().code);
        QCOMPARE(fake().written, 0);
    }

    // The host cannot send results of more than 7 MiB.
    void size() {
        fake().png = QByteArray(5 << 20, 'x');
        const auto fits = run({});
        QVERIFY(fits);
        QVERIFY(fits.value().value.value(u"image").toString().size() < (7 << 20) - 1000);
        fake().png += 'x';
        const auto reply = run({});
        QVERIFY(!reply);
        QCOMPARE(reply.error().code + u' ' + reply.error().argument, u"limit pixels"_s);
        QVERIFY(run({{u"file"_s, u"/tmp/a.png"_s}}));
    }
};

HOBEL_TEST_MAIN(TestDocView)
#include "tst_doc_view.moc"
