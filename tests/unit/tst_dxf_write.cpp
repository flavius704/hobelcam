// SPDX-License-Identifier: EUPL-1.2
#include "io/dxf_write.h"

#include "doc_samples.h"
#include "geom/intersect.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "io/dxf_colours.h"
#include "io/dxf_read.h"
#include "support/imported_text.h"
#include "support/test_main.h"

#include <QHash>
#include <QRegularExpression>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::io;
using namespace hobel::test;
using namespace Qt::StringLiterals;
using geom::Contour;
using geom::Segment;
using geom::Vec2;

namespace {

struct Group {
    int code = 0;
    QByteArray value;
};

doc::ObjectPtr object(const doc::Id& id, std::vector<Contour> contours, doc::Live live = {}) {
    doc::Path path;
    path.contours = std::move(contours);
    path.live = std::move(live);
    return std::make_shared<const doc::Object>(doc::Object{id, std::move(path), {}});
}

doc::LayerPtr named(const QString& name, doc::Colour colour = {0, 0, 255},
                    std::vector<doc::ObjectPtr> objects = {}) {
    doc::Layer made = *layer(u"l1"_s, name, std::move(objects));
    made.colour = colour;
    return std::make_shared<const doc::Layer>(made);
}

// The sheet of doc_samples.h is 600 x 400.
Exported written(std::vector<doc::LayerPtr> layers) {
    return writeDxf(*sheet(u"s1"_s, u"Sheet"_s, std::move(layers)));
}

// Empty if the file is not made of pairs of lines.
std::vector<Group> groupsOf(const QByteArray& file) {
    if (!file.endsWith("\r\n") || file.count('\n') != file.count('\r'))
        return {};
    QList<QByteArray> lines = file.split('\n');
    lines.removeLast();
    std::vector<Group> result;
    for (qsizetype i = 0; i + 1 < lines.size(); i += 2) {
        bool ok = false;
        const int code = lines[i].trimmed().toInt(&ok);
        if (!ok || lines.size() % 2 != 0)
            return {};
        lines[i + 1].chop(1);
        result.push_back({code, lines[i + 1]});
    }
    return result;
}

// The groups from the first after "0 SECTION, 2 name" to the ENDSEC.
std::vector<Group> sectionOf(const QByteArray& file, const char* name) {
    std::vector<Group> result;
    bool inside = false;
    const std::vector<Group> all = groupsOf(file);
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (inside && all[i].code == 0 && all[i].value == "ENDSEC")
            return result;
        if (inside)
            result.push_back(all[i]);
        if (i > 0 && all[i - 1].value == "SECTION" && all[i].code == 2 && all[i].value == name)
            inside = true;
    }
    return {};
}

// The shapes: "open 0,0 (0.5)5,5", where the brackets hold the bulge of the arc that starts at
// the point before them, or "circle 1,2 r5".
QByteArray shapesOf(const QByteArray& file) {
    QByteArrayList result;
    for (const Group& group : sectionOf(file, "ENTITIES")) {
        if (group.code == 0)
            result << (group.value == "CIRCLE" ? "circle" : group.value == "LWPOLYLINE" ? "" : "?");
        else if (group.code == 70)
            result.last() += group.value == "1" ? "closed" : "open";
        else if (group.code == 10)
            result.last() += ' ' + group.value;
        else if (group.code == 20)
            result.last() += ',' + group.value;
        else if (group.code == 40)
            result.last() += " r" + group.value;
        else if (group.code == 42)
            result.last() += " (" + group.value + ')';
    }
    return result.join("; ");
}

QByteArray shapeOf(const Contour& contour) {
    return shapesOf(written({layer(u"l1"_s, u"A"_s, {object(u"v1"_s, {contour})})}).bytes);
}

// "name colour flags" of every layer in the file.
QByteArrayList layersOf(const QByteArray& file) {
    QByteArrayList result;
    bool inside = false;
    for (const Group& group : sectionOf(file, "TABLES")) {
        if (group.code == 0) {
            inside = group.value == "LAYER";
            if (inside)
                result << QByteArray();
        } else if (inside && group.code == 2) {
            result.last() = group.value;
        } else if (inside && (group.code == 62 || group.code == 70)) {
            result.last() += ' ' + group.value;
        }
    }
    return result;
}

double farthest(const Contour& from, const Contour& to) {
    std::vector<geom::Bounds> boxes;
    for (const Segment& segment : to.segments())
        boxes.push_back(segment.bounds());
    double result = 0.0;
    // A large curve becomes hundreds of arcs; some of them tell enough.
    const std::size_t step = 1 + from.segments().size() / 30;
    const int points = from.segments().size() > 10 ? 2 : 8;
    for (std::size_t s = 0; s < from.segments().size(); s += step) {
        for (int i = 0; i < points; ++i) {
            const Vec2 p = from.segments()[s].pointAt((i + 0.5) / points);
            double nearest = std::numeric_limits<double>::infinity();
            for (std::size_t o = 0; o < boxes.size(); ++o) {
                const Vec2 inBox{std::clamp(p.x, boxes[o].min.x, boxes[o].max.x),
                                 std::clamp(p.y, boxes[o].min.y, boxes[o].max.y)};
                if (geom::distance(p, inBox) >= nearest)
                    continue; // only to save time
                const Segment& other = to.segments()[o];
                nearest = std::min(
                    nearest, geom::distance(p, other.pointAt(geom::nearestParameter(other, p))));
            }
            result = std::max(result, nearest);
        }
    }
    return result;
}

QString notes(const Exported& result) {
    Imported same;
    same.notes = result.notes;
    return test::notes(same);
}

} // namespace

class TestDxfWrite : public QObject {
    Q_OBJECT
private slots:
    void entities() {
        const QByteArray file =
            written({named(u"Cut"_s, {255, 0, 0},
                           {square(u"v1"_s, 10, 20),
                            object(u"v2"_s, {*geom::ellipseOutline({50, 60}, 5, 5, {})})})})
                .bytes;
        const qsizetype from = file.indexOf("  2\r\nENTITIES\r\n");
        QVERIFY(from > 0);
        QByteArray text = file.mid(from, file.indexOf("OBJECTS") - from).replace("\r\n", "\n");
        // Handles are tested below.
        const QRegularExpression handle(u"(  5|330)\n[0-9A-F]+\n"_s);
        text = QString::fromLatin1(text).replace(handle, u"\\1\n#\n"_s).toLatin1();
        QCOMPARE(text, QByteArray("  2\nENTITIES\n"
                                  "  0\nLWPOLYLINE\n  5\n#\n330\n#\n100\nAcDbEntity\n  8\nCut\n"
                                  "100\nAcDbPolyline\n 90\n4\n 70\n1\n 43\n0.0\n"
                                  " 10\n10.0\n 20\n20.0\n 10\n11.0\n 20\n20.0\n"
                                  " 10\n11.0\n 20\n21.0\n 10\n10.0\n 20\n21.0\n"
                                  "  0\nCIRCLE\n  5\n#\n330\n#\n100\nAcDbEntity\n  8\nCut\n"
                                  "100\nAcDbCircle\n 10\n50.0\n 20\n60.0\n 30\n0.0\n 40\n5.0\n"
                                  "  0\nENDSEC\n  0\nSECTION\n  2\n"));
    }

    // What the reference asks of every file, and programs that check it look at.
    void structure() {
        const QByteArray file =
            written({layer(u"l1"_s, u"A"_s, {square(u"v1"_s, 10, 20), square(u"v2"_s, 30, 20)}),
                     layer(u"l2"_s, u"B"_s, {square(u"v3"_s, 50, -5)})})
                .bytes;
        const std::vector<Group> groups = groupsOf(file);
        QVERIFY(!groups.empty());
        QCOMPARE(groups.back().code, 0);
        QCOMPARE(groups.back().value, "EOF");

        QByteArrayList sections;
        QByteArrayList tables;
        QHash<QByteArray, QByteArray> kinds; // of the objects, by handle
        QHash<QByteArray, QByteArray> tableNames;
        QByteArray kind;
        QByteArray table;
        qint64 said = 0;
        qint64 entries = 0;
        for (std::size_t i = 0; i < groups.size(); ++i) {
            const auto& [code, value] = groups[i];
            if (code == 0) {
                kind = value;
                if (kind == "SECTION")
                    sections << groups.at(i + 1).value;
                if (kind == "TABLE") {
                    table = groups.at(i + 1).value;
                    tables << table;
                    said = -1;
                    entries = 0;
                } else if (kind == "ENDTAB") {
                    QCOMPARE(entries, said);
                    table.clear();
                } else if (!table.isEmpty()) {
                    QCOMPARE(kind, table);
                    ++entries;
                }
            } else if (code == 70 && kind == "TABLE") {
                said = value.toLongLong();
            } else if ((code == 5 && kind != "SECTION") || code == 105) {
                QCOMPARE(code == 105, kind == "DIMSTYLE");
                QVERIFY2(!kinds.contains(value) && value != "0", value);
                kinds.insert(value, kind);
                if (kind == "TABLE")
                    tableNames.insert(value, table);
            }
        }
        QCOMPARE(sections.join(' '), "HEADER CLASSES TABLES BLOCKS ENTITIES OBJECTS");
        QCOMPARE(tables.join(' '), "VPORT LTYPE LAYER STYLE VIEW UCS APPID DIMSTYLE BLOCK_RECORD");

        // All references lead to an object of the right kind.
        int entities = 0;
        int references = 0;
        for (const Group& group : groups) {
            if (group.code == 0)
                kind = group.value;
            if (group.code == 330) {
                ++references;
                if (kind == "TABLE")
                    QCOMPARE(group.value, "0");
                else if (tables.contains(kind))
                    QCOMPARE(tableNames.value(group.value), kind);
                else if (kind == "DICTIONARY")
                    QVERIFY(group.value == "0" || kinds.value(group.value) == "DICTIONARY");
                else
                    QCOMPARE(kinds.value(group.value), "BLOCK_RECORD");
                entities += kind == "LWPOLYLINE";
            } else if (group.code == 350) {
                QCOMPARE(kinds.value(group.value), "DICTIONARY");
            } else if (group.code == 340 && kind == "DIMSTYLE") {
                QCOMPARE(kinds.value(group.value), "STYLE");
            }
        }
        QCOMPARE(entities, 3);
        QCOMPARE(references, kinds.size());

        // The header.
        QByteArray header;
        for (const Group& group : sectionOf(file, "HEADER"))
            header += (group.code == 9 ? "; " : " ") + group.value;
        const qsizetype seedAt = header.indexOf("$HANDSEED ") + 10;
        const QByteArray seed = header.mid(seedAt, header.indexOf(';', seedAt) - seedAt);
        for (auto it = kinds.cbegin(); it != kinds.cend(); ++it)
            QVERIFY(it.key().toULongLong(nullptr, 16) < seed.toULongLong(nullptr, 16));
        header.replace(seedAt, seed.size(), "#");
        QCOMPARE(header, "; $ACADVER AC1015; $DWGCODEPAGE ANSI_1252"
                         "; $EXTMIN 10.0 -5.0 0.0; $EXTMAX 51.0 21.0 0.0"
                         "; $LIMMIN 0.0 0.0; $LIMMAX 600.0 400.0; $HANDSEED #"
                         "; $INSUNITS 4; $MEASUREMENT 1; $EXTNAMES 1");
        // Without an object, the sheet is as large as the drawing.
        QVERIFY(written({layer(u"l1"_s, u"A"_s)})
                    .bytes.contains("$EXTMIN\r\n 10\r\n0.0\r\n 20\r\n0.0\r\n 30\r\n0.0\r\n"
                                    "  9\r\n$EXTMAX\r\n 10\r\n600.0\r\n 20\r\n400.0\r\n"));
    }

    void contours_data() {
        QTest::addColumn<Contour>("contour");
        QTest::addColumn<QByteArray>("expected");
        const auto row = [](const char* name, const Contour& contour, const char* expected) {
            QTest::newRow(name) << contour << QByteArray(expected);
        };
        const auto one = [](const Segment& s) { return *Contour::fromSegments({s}, false); };
        row("open", *geom::ContourBuilder({0, 0}).lineTo({5, 0}).lineTo({5, 5}).open(),
            "open 0.0,0.0 5.0,0.0 5.0,5.0");
        row("ends that meet stay open",
            *geom::ContourBuilder({0, 0}).lineTo({5, 0}).lineTo({5, 5}).lineTo({0, 0}).open(),
            "open 0.0,0.0 5.0,0.0 5.0,5.0 0.0,0.0");
        row("closed", *geom::ContourBuilder({0, 0}).lineTo({5, 0}).lineTo({5, 5}).close(),
            "closed 0.0,0.0 5.0,0.0 5.0,5.0");
        row("numbers",
            *geom::ContourBuilder({-0.1, 1e-7})
                 .lineTo({1e9, -1e-12})
                 .lineTo({0.1234567891, 3})
                 .open(),
            "open -0.1,0.0000001 1000000000.0,0.0 0.123456789,3.0");
        row("points that become one",
            *geom::ContourBuilder({0, 0})
                 .lineTo({1e-10, 0})
                 .lineTo({5, 0})
                 .lineTo({5, 1e-10})
                 .open(),
            "open 0.0,0.0 5.0,0.0");
        row("closed by almost nothing",
            *geom::ContourBuilder({0, 0}).lineTo({5, 0}).lineTo({5, 5}).lineTo({0, 1e-10}).close(),
            "closed 0.0,0.0 5.0,0.0 5.0,5.0");
        row("smaller than any digit", *geom::ContourBuilder({3, 4}).lineTo({3 + 1e-10, 4}).open(),
            "open 3.0,4.0 3.0,4.0");
        // Quarter turns: tan 22.5 degrees.
        const double quarter = std::tan(std::numbers::pi / 8);
        row("quarter", one(Segment::arc({10, 0}, {0, 10}, quarter)),
            "open 10.0,0.0 (0.414213562373095) 0.0,10.0");
        row("quarter clockwise", one(Segment::arc({0, 10}, {10, 0}, -quarter)),
            "open 0.0,10.0 (-0.414213562373095) 10.0,0.0");
        row("arc that closes",
            *geom::ContourBuilder({0, 0}).lineTo({5, 0}).lineTo({5, 5}).arcTo({0, 0}, 0.5).close(),
            "closed 0.0,0.0 5.0,0.0 5.0,5.0 (0.5)");
        row("half", one(Segment::arc({0, 0}, {2, 0}, 1)), "open 0.0,0.0 (1.0) 2.0,0.0");
        // Three quarters are two times 67.5 degrees to each side: tan 33.75 degrees.
        row("three quarters", one(Segment::arc({10, 0}, {0, -10}, 1 / quarter)),
            "open 10.0,0.0 (0.668178637919299) -7.071067812,7.071067812 (0.668178637919299)"
            " 0.0,-10.0");
        // 1e-7 mm from a line.
        row("flat", one(Segment::arc({0, 0}, {20, 0}, 1e-8)), "open 0.0,0.0 20.0,0.0");
        row("nearly flat", one(Segment::arc({0, 0}, {20, 0}, 1e-6)),
            "open 0.0,0.0 (0.000001) 20.0,0.0");
        row("straight curve", one(Segment::cubic({0, 0}, {1, 0}, {2, 0}, {3, 0})),
            "open 0.0,0.0 3.0,0.0");
        row("straight curve that turns back", one(Segment::cubic({0, 0}, {0, 2}, {0, 1}, {0, 3})),
            "open 0.0,0.0 0.0,3.0");
        row("circle", *geom::ellipseOutline({-1.5, 60}, 0.25, 0.25, {}), "circle -1.5,60.0 r0.25");
        row("too small for a circle",
            *geom::ContourBuilder({1, 1}).arcTo({1 + 4e-10, 1}, 1).arcTo({1, 1}, 1).close(),
            "closed 1.0,1.0 1.0,1.0");
    }
    void contours() {
        QFETCH(const Contour, contour);
        QFETCH(const QByteArray, expected);
        QCOMPARE(shapeOf(contour), expected);
    }

    // A curve becomes arcs, the lines beside it stay as they are, even where an arc would
    // cover them.
    void curves() {
        geom::ContourBuilder builder({100, 0});
        for (int i = 1; i <= 20; ++i)
            builder.lineTo({100 * std::cos(i * 0.001), 100 * std::sin(i * 0.001)});
        const Vec2 from{100 * std::cos(0.02), 100 * std::sin(0.02)};
        builder.cubicTo({90, 40}, {40, 90}, {0, 100});
        const Contour contour = *builder.open();
        const Exported result = written({layer(u"l1"_s, u"A"_s, {object(u"v1"_s, {contour})})});
        QCOMPARE(notes(result), u"curvesx1");
        const Imported back = readDxf(result.bytes);
        QVERIFY(!back.error);
        const Contour& after = back.layers.at(1).objects.at(0).contours.at(0);
        for (std::size_t i = 0; i < 20; ++i) {
            QCOMPARE(after.segments().at(i).kind(), Segment::Kind::Line);
            QVERIFY(geom::distance(after.segments()[i].end(), contour.segments()[i].end()) < 1e-9);
        }
        QVERIFY(geom::distance(after.segments()[20].start(), from) < 1e-9);
        QVERIFY(after.segments().size() > 21);
        for (std::size_t i = 20; i < after.segments().size(); ++i)
            QCOMPARE(after.segments()[i].kind(), Segment::Kind::Arc);
        QVERIFY(std::max(farthest(contour, after), farthest(after, contour)) <
                geom::tol::kCurve + geom::tol::kSamePoint);
    }

    // Straight, but not only the line between their ends, so more than that has to be written.
    void curvesBeyondTheirEnds_data() {
        QTest::addColumn<Vec2>("control1");
        QTest::addColumn<Vec2>("control2");
        QTest::addColumn<Vec2>("end");
        QTest::newRow("both") << Vec2{-3, 0} << Vec2{6, 0} << Vec2{3, 0};
        QTest::newRow("before the start") << Vec2{-3, 0} << Vec2{2, 0} << Vec2{3, 0};
        QTest::newRow("after the end") << Vec2{1, 0} << Vec2{5, 0} << Vec2{3, 0};
        QTest::newRow("a loop") << Vec2{4, 4} << Vec2{-4, 4} << Vec2{0, 0};
    }
    void curvesBeyondTheirEnds() {
        QFETCH(const Vec2, control1);
        QFETCH(const Vec2, control2);
        QFETCH(const Vec2, end);
        const Contour contour =
            *geom::ContourBuilder({0, 0}).cubicTo(control1, control2, end).open();
        const Exported result = written({layer(u"l1"_s, u"A"_s, {object(u"v1"_s, {contour})})});
        const Imported back = readDxf(result.bytes);
        const geom::Bounds box = back.layers.at(1).objects.at(0).contours.at(0).bounds();
        QVERIFY(geom::distance(box.min, contour.bounds().min) < geom::tol::kCurve);
        QVERIFY(geom::distance(box.max, contour.bounds().max) < geom::tol::kCurve);
    }

    void layers() {
        doc::Layer hidden = *named(u"Holes"_s, {255, 0, 0});
        hidden.visible = false;
        doc::Layer locked = *named(u"Pocket"_s, {0, 255, 0});
        locked.locked = true;
        const Exported result = written({std::make_shared<const doc::Layer>(hidden),
                                         std::make_shared<const doc::Layer>(locked)});
        // Layer 0 is in every file.
        QCOMPARE(layersOf(result.bytes).join("; "), "0 0 7; Holes 0 -1; Pocket 4 3");
        QCOMPARE(notes(result), u"");
        QCOMPARE(layersOf(written({named(u"0"_s)}).bytes).join("; "), "0 0 5");
    }

    void names_data() {
        QTest::addColumn<QStringList>("names");
        QTest::addColumn<QByteArrayList>("expected");
        QTest::addColumn<int>("changed");
        const QString longName(300, u'n');
        QTest::newRow("allowed") << QStringList{u"Cut 6 mm (outside) + #1 $ & % ' . - _ ~ !"_s}
                                 << QByteArrayList{"Cut 6 mm (outside) + #1 $ & % ' . - _ ~ !"}
                                 << 0;
        QTest::newRow("forbidden") << QStringList{u"a<b>c/d\\e\"f:g;h?i*j|k,l=m`n\to\x7f"_s}
                                   << QByteArrayList{"a_b_c_d_e_f_g_h_i_j_k_l_m_n_o_"} << 1;
        QTest::newRow("other alphabets")
            << QStringList{u"Pjūvis"_s, u"\u00e9\u00ff"_s}
            << QByteArrayList{"Pj\\U+016Bvis", "\\U+00E9\\U+00FF"} << 0;
        // Other programs cannot read what the format has for it.
        QTest::newRow("emoji") << QStringList{u"a\U0001F600b"_s} << QByteArrayList{"a_b"} << 1;
        QTest::newRow("half a character")
            << QStringList{u"a"_s + QChar(0xd83d) + u"b"_s + QChar(0xde00)}
            << QByteArrayList{"a_b_"} << 1;
        QTest::newRow("caret") << QStringList{u"a^b"_s, u"^"_s} << QByteArrayList{"a^ b", "^ "}
                               << 0;
        QTest::newRow("spaces") << QStringList{u" a b "_s, u"  "_s, u""_s}
                                << QByteArrayList{"a b", "_", "__2"} << 3;
        QTest::newRow("the same") << QStringList{u"Cut"_s, u"cut"_s, u"CUT"_s, u"Cut_2"_s}
                                  << QByteArrayList{"Cut", "cut_2", "CUT_3", "Cut_2_2"} << 3;
        QTest::newRow("the same afterwards")
            << QStringList{u"a?"_s, u"a*"_s, u"a_"_s} << QByteArrayList{"a_", "a__2", "a__3"} << 3;
        QTest::newRow("too long") << QStringList{longName, longName.first(255),
                                                 longName.first(255) + u"!"_s}
                                  << QByteArrayList{QByteArray(255, 'n'),
                                                    QByteArray(253, 'n') + "_2",
                                                    QByteArray(253, 'n') + "_3"}
                                  << 3;
        QTest::newRow("too long with a space at the cut")
            << QStringList{longName.first(254) + u" end"_s} << QByteArrayList{QByteArray(254, 'n')}
            << 1;
        // 36 characters take 252.
        QTest::newRow("too long in another alphabet")
            << QStringList{QString(40, u'ж')} << QByteArrayList{QByteArray("\\U+0436").repeated(36)}
            << 1;
    }
    void names() {
        QFETCH(const QStringList, names);
        QFETCH(const QByteArrayList, expected);
        QFETCH(const int, changed);
        std::vector<doc::LayerPtr> layers;
        for (const QString& name : names)
            layers.push_back(named(name, {0, 0, 255}, {square(u"v1"_s, 0, 0)}));
        const Exported result = written(layers);
        QByteArrayList got;
        for (const Group& group : sectionOf(result.bytes, "ENTITIES"))
            if (group.code == 8)
                got << group.value;
        QCOMPARE(got, expected);
        QCOMPARE(notes(result), changed ? u"namesx%1"_s.arg(changed) : QString());
        QByteArrayList inTable;
        for (const QByteArray& line : layersOf(result.bytes))
            inTable << line.chopped(4); // " 0 5"
        QCOMPARE(inTable, QByteArrayList{"0"} + expected);
        if (changed == 0) {
            const Imported back = readDxf(result.bytes);
            for (qsizetype i = 0; i < names.size(); ++i)
                QCOMPARE(back.layers.at(static_cast<std::size_t>(i) + 1).name, names[i]);
        }
    }

    void manyNames() {
        // Neither may take time by the square of the number.
        std::vector<doc::LayerPtr> layers(20000, named(u"Cut"_s));
        layers.push_back(named(QString(5000000, u'n')));
        const QByteArrayList names = layersOf(written(layers).bytes);
        QCOMPARE(names.size(), 20002);
        QCOMPARE(names.at(20000), "Cut_20000 0 5");
        QCOMPARE(names.last(), QByteArray(255, 'n') + " 0 5");
    }

    void colours() {
        for (int index = 1; index <= kDxfColours; ++index) {
            const int found = nearestDxfColour(dxfIndexedColour(index));
            QVERIFY(found <= index && dxfIndexedColour(found) == dxfIndexedColour(index));
        }
        // Black is 7, which programs show in white on a dark screen.
        QCOMPARE(nearestDxfColour({0, 0, 0}), 7);
        QCOMPARE(nearestDxfColour({255, 255, 255}), 255);
        QCOMPARE(nearestDxfColour({250, 4, 3}), 1);
        QCOMPARE(nearestDxfColour({130, 127, 129}), 8);
        QCOMPARE(nearestDxfColour({255, 128, 0}), 30); // 255, 127, 0
        const Exported result = written(
            {named(u"a"_s, {250, 4, 3}), named(u"b"_s, {255, 0, 0}), named(u"c"_s, {255, 128, 0})});
        QCOMPARE(notes(result), u"coloursx2");
        QCOMPARE(layersOf(result.bytes).join("; "), "0 0 7; a 0 1; b 0 1; c 0 30");
    }

    void reported() {
        doc::TextShape text;
        text.text = u"abc"_s;
        doc::UnknownShape gear;
        gear.kind = u"gear"_s;
        const Contour outline =
            std::get<doc::Path>(square(u"v9"_s, 0, 0, 5)->content).contours.at(0);
        const Contour wave = *geom::ContourBuilder({0, 0}).cubicTo({3, 9}, {6, -9}, {9, 0}).open();
        const Exported result = written(
            {layer(u"l1"_s, u"A"_s,
                   {object(u"v1"_s, {outline, outline}, text), object(u"v2"_s, {outline}, gear),
                    group(u"v3"_s, {object(u"v4"_s, {outline}, text),
                                    group(u"v5"_s, {object(u"v6"_s, {outline, outline})})}),
                    object(u"v7"_s, {outline}, doc::RectangleShape{0, 0, 5, 5, 0}),
                    object(u"v8"_s, {wave, wave, outline}), object(u"v9"_s, {wave}),
                    object(u"v10"_s, {outline}, doc::CurveTextShape{wave})})});
        QCOMPARE(notes(result), u"curvesx2 groupsx2 outlines(curvetext)x1 outlines(gear)x1 "
                                "outlines(text)x2 partsx2");
        QCOMPARE(sectionOf(result.bytes, "ENTITIES").size() > 0, true);
        QCOMPARE(shapesOf(result.bytes).count(';'), 11);
    }

    void readAgain() {
        std::mt19937_64 random(20261223);
        const auto between = [&](double low, double high) {
            return low + (high - low) * double(random() >> 11) * 0x1p-53;
        };
        for (int round = 0; round < 200; ++round) {
            const double size = std::pow(10.0, between(-1, 5));
            const auto point = [&] { return Vec2{between(-size, size), between(-size, size)}; };
            const auto bulge = [&] {
                const double kinds[] = {
                    between(-1, 1),      between(-8, 8), 1.0, -1.0, 1.0 + between(-1e-5, 1e-5),
                    between(-1e-6, 1e-6)};
                return kinds[random() % std::size(kinds)];
            };
            const bool withCurves = random() % 2;
            std::vector<doc::LayerPtr> layers;
            std::vector<Contour> contours;
            for (int l = 0; l < 3; ++l) {
                std::vector<doc::ObjectPtr> objects;
                for (int o = 0; o < 4; ++o) {
                    geom::ContourBuilder builder(point());
                    const int count = 2 + int(random() % 5);
                    for (int i = 0; i < count; ++i) {
                        const Vec2 end = point();
                        switch (random() % (withCurves ? 3 : 2)) {
                        case 0:
                            builder.lineTo(end);
                            break;
                        case 1:
                            builder.arcTo(end, bulge());
                            break;
                        default:
                            builder.cubicTo(point(), point(), end);
                        }
                    }
                    std::optional<Contour> contour =
                        random() % 2 ? builder.close() : builder.open();
                    QVERIFY(contour);
                    contours.push_back(*contour);
                    objects.push_back(object(u"v%1"_s.arg(contours.size()), {*contour}));
                }
                doc::Layer made = *layer(u"l%1"_s.arg(l + 1), u"Layer %1"_s.arg(l), objects);
                made.colour = dxfIndexedColour(1 + int(random() % 255));
                made.visible = random() % 2;
                made.locked = random() % 2;
                layers.push_back(std::make_shared<const doc::Layer>(made));
            }
            const Imported back = readDxf(written(layers).bytes);
            QVERIFY(!back.error);
            QVERIFY2(back.notes.empty(), qPrintable(test::notes(back)));
            QCOMPARE(back.layers.size(), layers.size() + 1);
            std::size_t next = 0;
            for (std::size_t l = 0; l < layers.size(); ++l) {
                const ImportedLayer& got = back.layers[l + 1];
                QCOMPARE(got.name, layers[l]->name);
                QVERIFY(got.colour == layers[l]->colour);
                QCOMPARE(got.visible, layers[l]->visible);
                QCOMPARE(got.locked, layers[l]->locked);
                QCOMPARE(got.objects.size(), layers[l]->objects.size());
                for (const ImportedObject& one : got.objects) {
                    const Contour& before = contours[next++];
                    QCOMPARE(one.contours.size(), std::size_t(1));
                    const Contour& after = one.contours.front();
                    QCOMPARE(after.closed(), before.closed());
                    const double far = std::max(farthest(before, after), farthest(after, before));
                    const double most =
                        2 * geom::tol::kSamePoint + (withCurves ? geom::tol::kCurve : 0);
                    QVERIFY2(far < most,
                             qPrintable(u"%1 of %2: "_s.arg(far).arg(size) + outline(before)));
                }
            }
        }
    }
};

HOBEL_TEST_MAIN(TestDxfWrite)
#include "tst_dxf_write.moc"
