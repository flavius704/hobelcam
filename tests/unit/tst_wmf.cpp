// SPDX-License-Identifier: EUPL-1.2
#include "io/wmf_read.h"
#include "support/imported_text.h"
#include "support/test_main.h"

#include <QTest>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <random>
#include <vector>

using namespace hobel;
using namespace hobel::io;
using namespace hobel::test;
using namespace Qt::StringLiterals;

namespace {

QByteArray words(const std::vector<int>& values) {
    QByteArray result;
    for (const int value : values) {
        char bytes[2];
        qToLittleEndian(static_cast<quint16>(value & 0xFFFF), bytes);
        result.append(bytes, 2);
    }
    return result;
}

QByteArray order(int number, const std::vector<int>& values = {}) {
    const int size = 3 + static_cast<int>(values.size());
    return words({size & 0xFFFF, size >> 16, number}) + words(values);
}

const QByteArray kEnd = order(0x0000);

QByteArray header() {
    return words({1, 9, 0x0300, 0, 0, 8, 0, 0, 0});
}

QByteArray placeable(int left, int top, int right, int bottom, int inch) {
    return QByteArray("\xD7\xCD\xC6\x9A") + words({0, left, top, right, bottom, inch, 0, 0, 0});
}

// y before x, as in the file.
QByteArray window(int width, int height, int x = 0, int y = 0) {
    return order(0x020B, {y, x}) + order(0x020C, {height, width});
}

// One unit is 1 mm, on a page of 100 by 100.
QByteArray drawing(const QByteArray& orders) {
    return placeable(0, 0, 1000, 1000, 254) + header() + window(100, 100) + orders + kEnd;
}

QByteArray pen(int style, int red, int green, int blue) {
    return order(0x02FA, {style, 0, 0, red | green << 8, blue});
}
QByteArray brush(int style, int red, int green, int blue) {
    return order(0x02FC, {style, red | green << 8, blue, 0});
}
QByteArray use(int tool) {
    return order(0x012D, {tool});
}
QByteArray moveTo(int x, int y) {
    return order(0x0214, {y, x});
}
QByteArray lineTo(int x, int y) {
    return order(0x0213, {y, x});
}

const QByteArray kTriangle = order(0x0324, {3, 0, 100, 10, 100, 0, 90});
const QString kTriangleText = u"0,0 L10,0 L0,10 L0,0 z"_s;
const QByteArray kStroke = moveTo(0, 100) + lineTo(5, 100);
const QByteArray kNoPen = pen(5, 0, 0, 0);
const QByteArray kNoBrush = brush(1, 0, 0, 0);

const geom::Contour& only(const Imported& result) {
    return result.layers.front().objects.front().contours.front();
}

} // namespace

class TestWmf : public QObject {
    Q_OBJECT
private slots:
    void orders_data() {
        QTest::addColumn<QByteArray>("orders");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const QByteArray& orders, const QString& expected,
                            const char* report = "") {
            QTest::newRow(name) << orders << expected << QString::fromLatin1(report);
        };
        const QString black = u"#000000: "_s;
        row("polygon", kTriangle, black + kTriangleText);
        row("polygon that repeats its start", order(0x0324, {4, 0, 100, 10, 100, 0, 90, 0, 100}),
            black + kTriangleText);
        row("polygon with a point twice", order(0x0324, {4, 0, 100, 10, 100, 10, 100, 0, 90}),
            black + kTriangleText, "tiny_piecesx1");
        row("polygon of one point", order(0x0324, {1, 0, 100}), {}, "vanished(polygon)x1");
        row("polygon of no points", order(0x0324, {0}), {}, "invalid(polygon)x1");
        row("polygon without a count", order(0x0324), {}, "invalid(polygon)x1");
        row("polygon with too few values", order(0x0324, {3, 0, 100, 10, 100, 0}), {},
            "invalid(polygon)x1");
        row("polyline", order(0x0325, {3, 0, 100, 10, 100, 0, 90}), black + u"0,0 L10,0 L0,10"_s);
        row("polyline that ends where it began", order(0x0325, {3, 0, 100, 10, 100, 0, 100}),
            black + u"0,0 L10,0 L0,0"_s, "open_endsx1");
        row("polyline with too few values", order(0x0325, {2, 0, 100, 10}), {},
            "invalid(polyline)x1");
        row("polygons",
            order(0x0538, {2, 3, 4, 0, 100, 30, 100, 0, 70, 2, 98, 4, 98, 4, 96, 2, 96}),
            black + u"0,0 L30,0 L0,30 L0,0 z; 2,2 L4,2 L4,4 L2,4 L2,2 z"_s);
        row("polygons with too few values", order(0x0538, {2, 3, 3, 0, 0, 1, 1, 2, 2}), {},
            "invalid(polygon)x1");
        row("polygons with one value too few", order(0x0538, {1, 3, 0, 0, 1, 1, 2}), {},
            "invalid(polygon)x1");
        row("polygons without counts", order(0x0538, {200, 3}), {}, "invalid(polygon)x1");
        row("no polygons", order(0x0538, {0}), {}, "invalid(polygon)x1");
        // The high byte is only the number of values, and some programs write another.
        row("polygon by its low byte", order(0x0724, {3, 0, 100, 10, 100, 0, 90}),
            black + kTriangleText);

        // Bottom, right, top, left.
        row("rectangle", order(0x041B, {95, 20, 85, 10}),
            black + u"10,5 L20,5 L20,15 L10,15 L10,5 z"_s);
        row("rectangle from the other corner", order(0x041B, {85, 10, 95, 20}),
            black + u"10,5 L20,5 L20,15 L10,15 L10,5 z"_s);
        row("rectangle without a height", order(0x041B, {95, 20, 95, 10}), {},
            "vanished(rectangle)x1");
        row("rectangle with too few values", order(0x041B, {95, 20, 95}), {},
            "invalid(rectangle)x1");
        // Height and width of the corners first.
        row("rounded rectangle", order(0x061C, {4, 4, 100, 20, 90, 0}),
            black + u"2,0 L18,0 A(0.4142)20,2 L20,8 A(0.4142)18,10 L2,10 A(0.4142)0,8 L0,2 "
                    "A(0.4142)2,0 z"_s);
        row("rounded rectangle without rounding", order(0x061C, {0, 4, 100, 20, 90, 0}),
            black + u"0,0 L20,0 L20,10 L0,10 L0,0 z"_s);
        row("rounded rectangle that is a circle", order(0x061C, {50, 50, 100, 10, 90, 0}),
            black + u"5,0 A(0.4142)10,5 A(0.4142)5,10 A(0.4142)0,5 A(0.4142)5,0 z"_s);

        row("circle", order(0x0418, {100, 10, 90, 0}), black + u"10,5 A(1)0,5 A(1)10,5 z"_s);
        row("ellipse without a width", order(0x0418, {100, 10, 90, 10}), {}, "vanished(ellipse)x1");
        // The end, the start and the box. Against the clock from the right to the top.
        row("arc", order(0x0817, {0, 5, 95, 50, 100, 10, 90, 0}), black + u"10,5 A(0.4142)5,10"_s);
        row("arc the other way", order(0x0817, {95, 50, 0, 5, 100, 10, 90, 0}),
            black + u"5,10 A(0.6682)1.4645,1.4645 A(0.6682)10,5"_s);
        row("arc all round", order(0x0817, {95, 50, 95, 60, 100, 10, 90, 0}),
            black + u"10,5 A(1)0,5 A(1)10,5 z"_s);
        row("pie", order(0x081A, {0, 5, 95, 50, 100, 10, 90, 0}),
            black + u"10,5 A(0.4142)5,10 L5,5 L10,5 z"_s);
        row("chord", order(0x0830, {0, 5, 95, 50, 100, 10, 90, 0}),
            black + u"10,5 A(0.4142)5,10 L10,5 z"_s);
        row("pie with too few values", order(0x081A, {0, 5, 95, 50, 100, 10, 90}), {},
            "invalid(pie)x1");

        row("stroke", moveTo(0, 100) + lineTo(5, 100) + lineTo(5, 95), black + u"0,0 L5,0 L5,5"_s);
        row("stroke from the origin", lineTo(5, 100), black + u"0,100 L5,0"_s);
        // Two orders to go somewhere are two strokes, even if it is the same place.
        row("two strokes", kStroke + moveTo(5, 100) + lineTo(5, 95),
            black + u"0,0 L5,0; 5,0 L5,5"_s);
        row("stroke with something between", kStroke + kTriangle + lineTo(5, 95),
            black + u"0,0 L5,0; "_s + kTriangleText + u"; 5,0 L5,5"_s);
        row("stroke that changes its colour", kStroke + pen(0, 255, 0, 0) + use(0) + lineTo(5, 95),
            black + u"0,0 L5,0 | #ff0000: 5,0 L5,5"_s);
        row("stroke of no length", moveTo(1, 1) + lineTo(1, 1), {}, "vanished(line)x1");
        row("line with too few values", order(0x0213, {1}), {}, "invalid(line)x1");

        row("red line, green filling",
            pen(0, 255, 0, 0) + brush(0, 0, 255, 0) + use(0) + use(1) + kTriangle,
            u"#ff0000: "_s + kTriangleText);
        row("green filling only", kNoPen + brush(0, 0, 255, 0) + use(0) + use(1) + kTriangle,
            u"#00ff00 filled: "_s + kTriangleText);
        row("blue hatching", kNoPen + brush(2, 0, 0, 255) + use(0) + use(1) + kTriangle,
            u"#0000ff filled: "_s + kTriangleText);
        row("filling with a picture", kNoPen + order(0x0142, {5, 0}) + use(0) + use(1) + kTriangle,
            u"#000000 filled: "_s + kTriangleText);
        row("neither", kNoPen + kNoBrush + use(0) + use(1) + kTriangle, {}, "invisible(polygon)x1");
        // An open line is never filled.
        row("polyline without a line", kNoPen + use(0) + order(0x0325, {2, 0, 0, 1, 1}), {},
            "invisible(polyline)x1");
        row("colour out of a palette", order(0x02FA, {0, 0, 0, 7, 0x0100}) + use(0) + kTriangle,
            black + kTriangleText);
        row("drawing that changes nothing", order(0x0104, {11}) + kTriangle, {},
            "invisible(polygon)x1");
        row("dashed", pen(1, 0, 0, 0) + use(0) + kTriangle, black + kTriangleText, "dashedx1");
        row("dashed line around that is not there", pen(5, 0, 0, 0) + use(0) + kTriangle,
            u"#ffffff filled: "_s + kTriangleText);
        row("order without enough values for a pen", order(0x02FA, {0, 0, 0}) + kTriangle,
            u"error damaged"_s);

        // A new tool gets the lowest number that is free.
        row("number of a tool used again",
            pen(0, 1, 0, 0) + pen(0, 2, 0, 0) + pen(0, 3, 0, 0) + order(0x01F0, {1}) +
                order(0x01F0, {0}) + pen(0, 4, 0, 0) + pen(0, 5, 0, 0) + use(0) + kStroke + use(1) +
                kStroke,
            u"#040000: 0,0 L5,0 | #050000: 0,0 L5,0"_s);
        row("fonts and palettes have numbers too",
            order(0x02FB, {0}) + order(0x00F7, {0}) + order(0x06FF, {0}) + pen(0, 9, 0, 0) +
                use(3) + kStroke,
            u"#090000: 0,0 L5,0"_s);
        row("tool that is not there", use(7) + order(0x01F0, {7}) + kStroke, black + u"0,0 L5,0"_s);
        row("tool in use is deleted", pen(0, 9, 0, 0) + use(0) + order(0x01F0, {0}) + kStroke,
            u"#090000: 0,0 L5,0"_s);

        const QByteArray save = order(0x001E);
        row("restored",
            save + pen(0, 9, 0, 0) + use(0) + window(50, 50) + moveTo(3, 3) + order(0x0127, {-1}) +
                lineTo(0, 100),
            black + u"0,100 L0,0"_s);
        row("restored to the first",
            pen(0, 1, 0, 0) + pen(0, 2, 0, 0) + save + use(0) + save + use(1) + order(0x0127, {1}) +
                kStroke,
            black + u"0,0 L5,0"_s);
        row("restored to the last but one",
            pen(0, 1, 0, 0) + pen(0, 2, 0, 0) + use(0) + save + use(1) + save +
                order(0x0127, {-2}) + kStroke,
            u"#010000: 0,0 L5,0"_s);
        // Those saved after it are gone too.
        row("restored, saved and restored again",
            pen(0, 1, 0, 0) + pen(0, 2, 0, 0) + save + save + order(0x0127, {1}) + use(0) + save +
                use(1) + order(0x0127, {1}) + kStroke,
            u"#010000: 0,0 L5,0"_s);
        row("restored without a saving", order(0x0127, {-1}) + order(0x0127, {5}) + kStroke,
            black + u"0,0 L5,0"_s);

        row("not read",
            order(0x0A32, {0, 0, 0, 0}) + order(0x0521, {0}) + order(0x0F43, {0}) +
                order(0x0940, {0}) + order(0x012B, {0}) + order(0x041F, {0, 0, 0, 0}) +
                order(0x061D, {0, 0, 0, 0, 0, 0}) + kStroke,
            black + u"0,0 L5,0"_s,
            "unsupported(filled area)x1 unsupported(picture)x2 unsupported(pixel)x1 "
            "unsupported(region)x1 unsupported(text)x2");
        row("without a meaning for vectors",
            order(0x0106, {1}) + order(0x0102, {1}) + order(0x0626, {15, 0}) + order(0x0777) +
                kStroke,
            black + u"0,0 L5,0"_s);

        const QByteArray clip = order(0x0416, {100, 20, 80, 0}); // the lower left 20 by 20
        row("inside the clipping", clip + kStroke, black + u"0,0 L5,0"_s);
        row("outside the clipping", clip + moveTo(0, 0) + lineTo(5, 0), black + u"0,100 L5,100"_s,
            "clippedx1");
        row("clipping of two boxes", clip + order(0x0416, {100, 4, 0, 0}) + kStroke,
            black + u"0,0 L5,0"_s, "clippedx1");
        row("clipping of two boxes, the second further right",
            clip + order(0x0416, {100, 50, 0, 2}) + kStroke, black + u"0,0 L5,0"_s, "clippedx1");
        row("clipping of two boxes, the second further up",
            clip + order(0x0416, {95, 50, 0, 0}) + kStroke, black + u"0,0 L5,0"_s, "clippedx1");
        row("clipping moved to the left", clip + order(0x0220, {0, -18}) + kStroke,
            black + u"0,0 L5,0"_s, "clippedx1");
        row("clipping moved away", clip + order(0x0220, {-50, 0}) + kStroke, black + u"0,0 L5,0"_s,
            "clippedx1");
        row("clipping with a hole", order(0x0415, {1, 1, 0, 0}) + kStroke, black + u"0,0 L5,0"_s,
            "clippedx1");
        row("clipping by a region", order(0x06FF, {0}) + order(0x012C, {0}) + kStroke,
            black + u"0,0 L5,0"_s, "clippedx1");
        row("clipping by a region taken as a tool", order(0x06FF, {0}) + use(0) + kStroke,
            black + u"0,0 L5,0"_s, "clippedx1");
        row("clipping ended", clip + order(0x012C, {0}) + moveTo(0, 0) + lineTo(5, 0),
            black + u"0,100 L5,100"_s);
        row("mirrored as a whole", order(0x0149, {1, 0}) + kStroke, black + u"0,0 L5,0"_s,
            "right_to_leftx1");
        row("mirrored bitmaps only", order(0x0149, {8, 0}) + kStroke, black + u"0,0 L5,0"_s);
        row("clipping restored", save + clip + order(0x0127, {-1}) + moveTo(0, 0) + lineTo(5, 0),
            black + u"0,100 L5,100"_s);
    }
    void orders() {
        QFETCH(const QByteArray, orders);
        QFETCH(const QString, expected);
        QFETCH(const QString, report);
        const Imported result = readWmf(drawing(orders));
        QCOMPARE(shapes(result), expected);
        if (!result.error)
            QCOMPARE(notes(result), report);
        for (const ImportNote& note : result.notes)
            QVERIFY(!note.message.isEmpty() && !note.message.contains(u'%'));
    }

    // Always the same stroke of 1 inch to the right and 1 inch up, from the lower left corner.
    void sizes_data() {
        QTest::addColumn<QByteArray>("file");
        QTest::addColumn<QString>("expected");
        const QString inch = u"#000000: 0,0 L25.4,25.4"_s;
        const auto row = [](const char* name, const QByteArray& file, const QString& expected) {
            QTest::newRow(name) << file + kEnd << expected;
        };
        row("a unit for a unit",
            placeable(0, 0, 192, 96, 96) + header() + window(192, 96) + moveTo(0, 96) +
                lineTo(96, 0),
            inch);
        // The window covers the box, whatever numbers it has.
        row("finer window",
            placeable(0, 0, 192, 96, 96) + header() + window(1920, 960) + moveTo(0, 960) +
                lineTo(960, 0),
            inch);
        row("window with another origin",
            placeable(500, 600, 692, 696, 96) + header() + window(192, 96, -10, 20) +
                moveTo(-10, 116) + lineTo(86, 20),
            inch);
        row("window with y up",
            placeable(0, 0, 192, 96, 96) + header() + window(192, -96, 0, 96) + moveTo(0, 0) +
                lineTo(96, 96),
            inch);
        row("no window",
            placeable(500, 600, 692, 696, 96) + header() + moveTo(500, 696) + lineTo(596, 600),
            inch);
        row("box upside down",
            placeable(0, 96, 192, 0, 96) + header() + moveTo(0, 0) + lineTo(96, 96), inch);
        row("origins moved",
            placeable(0, 0, 192, 96, 96) + header() + window(192, 96) + order(0x020F, {7, 5}) +
                order(0x0211, {8, 1}) + order(0x0211, {1, 2}) + moveTo(2, 94) + lineTo(98, -2),
            inch);
        row("window scaled by a half",
            placeable(0, 0, 192, 96, 96) + header() + window(384, 192) +
                order(0x0410, {2, 1, 2, 1}) + moveTo(0, 96) + lineTo(96, 0),
            inch);
        row("viewport scaled by a half",
            placeable(0, 0, 192, 96, 96) + header() + window(96, 48) + order(0x0412, {2, 1, 2, 1}) +
                moveTo(0, 96) + lineTo(96, 0),
            inch);
        row("scaled by nothing",
            placeable(0, 0, 192, 96, 96) + header() + window(192, 96) +
                order(0x0410, {0, 1, 1, 0}) + order(0x020C, {0, 5}) + moveTo(0, 96) + lineTo(96, 0),
            inch);
        // The window is square, the box is not.
        row("the same scale both ways",
            placeable(0, 0, 192, 96, 96) + header() + order(0x0103, {7}) + window(96, 96) +
                moveTo(0, 96) + lineTo(96, 0),
            inch);
        row("stretched",
            placeable(0, 0, 192, 96, 96) + header() + order(0x0103, {8}) + window(96, 96) +
                moveTo(0, 96) + lineTo(48, 0),
            inch);
        row("sizes without a use",
            placeable(0, 0, 192, 96, 96) + header() + order(0x0103, {1}) + window(5, 7) +
                moveTo(0, 96) + lineTo(96, 0),
            inch);
        row("sizes without a use, and then others count",
            placeable(0, 0, 192, 96, 96) + header() + order(0x0103, {1}) + window(5, 7) +
                order(0x0103, {8}) + moveTo(0, 96) + lineTo(96, 0),
            inch);
        // What the orders say of the page counts more than the header.
        row("viewport of its own",
            placeable(0, 0, 192, 96, 96) + header() + window(192, 96) + order(0x020E, {192, 384}) +
                moveTo(0, 96) + lineTo(48, 48),
            inch);
        // These have a size without a header that says it, and y goes up.
        row("0.1 mm", header() + order(0x0103, {2}) + moveTo(0, 0) + lineTo(254, 254), inch);
        row("0.01 mm", header() + order(0x0103, {3}) + moveTo(0, 0) + lineTo(2540, 2540), inch);
        row("1/100 inch", header() + order(0x0103, {4}) + moveTo(0, 0) + lineTo(100, 100), inch);
        row("1/1000 inch", header() + order(0x0103, {5}) + moveTo(0, 0) + lineTo(1000, 1000), inch);
        row("1/1440 inch", header() + order(0x0103, {6}) + moveTo(0, 0) + lineTo(1440, 1440), inch);
        row("no size", header() + window(192, 96) + moveTo(0, 96) + lineTo(96, 0),
            u"error unknown_units"_s);
        row("header that does not know",
            placeable(0, 0, 192, 96, 0) + header() + moveTo(0, 96) + lineTo(96, 0),
            u"error unknown_units"_s);
        row("nothing drawn", header() + window(192, 96), {});
    }
    void sizes() {
        QFETCH(const QByteArray, file);
        QFETCH(const QString, expected);
        QCOMPARE(shapes(readWmf(file)), expected);
    }

    void unknownSizeTellsTheBox() {
        const Imported result =
            readWmf(header() + window(192, 96, 10, 10) + moveTo(10, 106) + lineTo(60, 86) + kEnd);
        QCOMPARE(result.error->code, u"unknown_units");
        QVERIFY(result.layers.empty());
        QCOMPARE(result.bounds, (geom::Bounds{{0, 0}, {50, 20}}));
        QVERIFY(result.error->message.contains(u"50 by 20"));
    }

    void unitsOfTheOptions() {
        WmfOptions options;
        options.millimetresPerUnit = 2.0;
        const QByteArray orders = window(192, 96) + moveTo(0, 96) + lineTo(5, 86) + kEnd;
        const Imported plain = readWmf(header() + orders, options);
        QCOMPARE(shapes(plain), u"#000000: 0,0 L10,20");
        QCOMPARE(notes(plain), u"");
        const Imported placed = readWmf(placeable(0, 0, 192, 96, 96) + header() + orders, options);
        QCOMPARE(shapes(placed), u"#000000: 0,0 L10,20");
        QCOMPARE(notes(placed), u"other_units(1/96 inch)x1");
        const Imported fixed =
            readWmf(header() + order(0x0103, {3}) + moveTo(0, 0) + lineTo(5, 10) + kEnd, options);
        QCOMPARE(shapes(fixed), u"#000000: 0,0 L10,20");
        QCOMPARE(notes(fixed), u"other_units(0.01 mm)x1");
    }

    // Two points on one line from the centre mean the whole ellipse, however far out each lies.
    void allRoundInEveryDirection() {
        for (int x = -7; x <= 7; ++x) {
            for (int y = -7; y <= 7; ++y) {
                if (x == 0 && y == 0)
                    continue;
                for (int times = 2; times <= 9; ++times) {
                    const std::vector<int> values{
                        50 + times * y, 50 + times * x, 50 + y, 50 + x, 90, 80, 10, 20};
                    const Imported whole = readWmf(drawing(order(0x0817, values)));
                    QVERIFY2(only(whole).closed(), qPrintable(shapes(whole)));
                }
            }
        }
        // The next direction the file can give is an arc.
        const QByteArray next = order(0x0817, {50, 20050, 51, 20050, 90, 80, 10, 20});
        QVERIFY(!only(readWmf(drawing(next))).closed());
    }

    // Against the equation of the ellipse, as the outline is made of curves.
    void ellipses() {
        const auto check = [](const geom::Contour& contour) {
            double worst = 0.0;
            for (const geom::Segment& s : contour.segments())
                for (int i = 0; i <= 50; ++i) {
                    const geom::Vec2 p = s.pointAt(i / 50.0);
                    if (s.kind() != geom::Segment::Kind::Line)
                        worst = std::max(
                            worst, std::abs(std::hypot((p.x - 40) / 40, (p.y - 10) / 10) - 1.0));
                }
            return worst;
        };
        const Imported whole = readWmf(drawing(order(0x0418, {100, 80, 80, 0})));
        QVERIFY(only(whole).closed());
        QVERIFY(check(only(whole)) < 1e-3);
        // From the right to the upper left, where the line to 0,80 of the file crosses it.
        const Imported part = readWmf(drawing(order(0x081A, {80, 0, 90, 200, 100, 80, 80, 0})));
        QVERIFY(check(only(part)) < 1e-3);
        QCOMPARE(point(only(part).start()), u"80,10");
        const double r = 1.0 / std::sqrt(2.0);
        const geom::Vec2 end = only(part).segments().at(only(part).segments().size() - 3).end();
        QCOMPARE(point(end), point({40 - 40 * r, 10 + 10 * r}));
        const Imported corners = readWmf(drawing(order(0x061C, {10, 20, 100, 80, 80, 0})));
        QCOMPARE(number(only(corners).bounds().max.x), u"80");
        QCOMPARE(number(only(corners).bounds().max.y), u"20");
        QCOMPARE(point(only(corners).start()), u"10,0");
    }

    void polygonsAreOneObject() {
        const Imported result =
            readWmf(drawing(order(0x0538, {2, 3, 3, 0, 0, 30, 0, 0, 30, 2, 2, 4, 2, 2, 4})));
        QCOMPARE(result.layers.size(), 1U);
        QCOMPARE(result.layers[0].objects.size(), 1U);
        QCOMPARE(result.layers[0].objects[0].contours.size(), 2U);
        QCOMPARE(result.layers[0].colour, (doc::Colour{0, 0, 0}));
    }

    void whatIsNoWmf_data() {
        QTest::addColumn<QByteArray>("file");
        QTest::addColumn<QString>("code");
        QTest::addColumn<qint64>("offset");
        const auto row = [](const char* name, const QByteArray& file, const char* code,
                            qint64 offset = -1) {
            QTest::newRow(name) << file << QString::fromLatin1(code) << offset;
        };
        row("nothing", {}, "not_wmf");
        row("text", "Dear customer, this is no drawing", "not_wmf");
        row("half a header", header().first(17), "not_wmf");
        row("emf", QByteArray("\x01\0\0\0\x6C\0\0\0", 8) + QByteArray(100, '\0'), "not_wmf");
        row("size without the rest", placeable(0, 0, 1, 1, 96), "damaged", 22);
        row("size without a header", placeable(0, 0, 1, 1, 96) + QByteArray(40, 'x'), "damaged",
            22);
        row("order without a size", header() + words({0, 0, 0x0325}) + kEnd, "damaged", 18);
        row("order smaller than itself", header() + kStroke + words({2, 0, 0x0325}) + kEnd,
            "damaged", 38);
        row("scale without values", header() + order(0x0410, {1, 2, 3}) + kEnd, "damaged", 18);
    }
    void whatIsNoWmf() {
        QFETCH(const QByteArray, file);
        QFETCH(const QString, code);
        QFETCH(const qint64, offset);
        const Imported result = readWmf(file);
        QVERIFY(result.error);
        QCOMPARE(result.error->code, code);
        QCOMPARE(result.error->offset.value_or(-1), offset);
        QCOMPARE(looksLikeWmf(file), code != u"not_wmf");
    }

    // Out of memory or out of a file, of Windows 2 or 3.
    void kindsOfHeaders() {
        const QByteArray orders = order(0x0103, {2}) + moveTo(0, 0) + lineTo(50, 0) + kEnd;
        for (const int kind : {1, 2})
            for (const int version : {0x0100, 0x0300})
                QCOMPARE(shapes(readWmf(words({kind, 9, version, 0, 0, 8, 0, 0, 0}) + orders)),
                         u"#000000: 0,0 L5,0");
        QCOMPARE(shapes(readWmf(words({3, 9, 0x0300, 0, 0, 8, 0, 0, 0}) + orders)),
                 u"error not_wmf");
        QCOMPARE(shapes(readWmf(words({1, 9, 0x0200, 0, 0, 8, 0, 0, 0}) + orders)),
                 u"error not_wmf");
    }

    void cutShort() {
        const QByteArray whole = drawing(kStroke + kTriangle);
        QCOMPARE(notes(readWmf(whole)), u"");
        // What comes after the end does not count.
        QCOMPARE(notes(readWmf(whole + "xyz")), u"");
        for (qsizetype size = placeable(0, 0, 1, 1, 1).size() + header().size();
             size < whole.size(); ++size) {
            const Imported part = readWmf(whole.first(size));
            QVERIFY(!part.error);
            QVERIFY(notes(part).contains(u"cut_shortx1"));
        }
        QCOMPARE(shapes(readWmf(whole.chopped(6))), shapes(readWmf(whole)));
    }

    void limits() {
        WmfOptions options;
        options.mostObjects = 2;
        const QByteArray strokes = kStroke + kStroke + kStroke;
        const Imported objects = readWmf(drawing(strokes), options);
        QCOMPARE(objects.error->code, u"limit");
        QCOMPARE(objects.error->allowed, 2);
        QVERIFY(objects.layers.empty());
        QVERIFY(!readWmf(drawing(kStroke + kStroke), options).error);

        options = {};
        options.mostSegments = 3;
        QVERIFY(!readWmf(drawing(kTriangle), options).error);
        QCOMPARE(readWmf(drawing(kTriangle + kStroke), options).error->code, u"limit");
        const QByteArray one = lineTo(1, 1) + lineTo(2, 1);
        QCOMPARE(readWmf(drawing(one + one), options).error->code, u"limit");

        options = {};
        options.mostBytes = 100;
        const Imported bytes = readWmf(drawing(strokes + strokes), options);
        QCOMPARE(bytes.error->code, u"limit");
        QCOMPARE(bytes.error->allowed, 100);

        QByteArray saves;
        for (int i = 0; i < 10'001; ++i)
            saves += order(0x001E);
        QCOMPARE(readWmf(drawing(saves)).error->code, u"limit");
        QVERIFY(!readWmf(drawing(saves.chopped(6))).error);
    }

    // Scaling again and again must not end in numbers that are none.
    void scaledWithoutEnd() {
        QByteArray larger, smaller;
        for (int i = 0; i < 200; ++i) {
            larger += order(0x0412, {1, 30000, 1, 30000});
            smaller += order(0x0412, {30000, 1, 30000, 1});
        }
        const Imported large = readWmf(drawing(larger + kTriangle + order(0x0418, {9, 9, 0, 0})));
        QVERIFY(!large.error);
        QVERIFY(large.bounds.empty());
        const Imported small = readWmf(drawing(smaller + kTriangle + order(0x0418, {9, 9, 0, 0})));
        QVERIFY(!small.error);
        QCOMPARE(notes(small), u"vanished(ellipse)x1 vanished(polygon)x1");
    }

    // Whatever is in a file, it is read or refused.
    void damagedAnywhere() {
        const QByteArray whole = drawing(
            pen(0, 255, 0, 0) + use(0) + order(0x001E) + kStroke + kTriangle +
            order(0x0538, {2, 3, 3, 0, 0, 30, 0, 0, 30, 2, 2, 4, 2, 2, 4}) +
            order(0x061C, {4, 6, 100, 20, 90, 0}) + order(0x0418, {100, 20, 90, 0}) +
            order(0x081A, {0, 5, 95, 50, 100, 10, 90, 0}) + order(0x0416, {100, 20, 80, 0}) +
            order(0x0410, {2, 1, 2, 1}) + order(0x0103, {7}) + order(0x0127, {-1}) + kStroke);
        std::mt19937 random(20261224);
        std::uniform_int_distribution<int> byte(0, 255);
        for (int round = 0; round < 20'000; ++round) {
            QByteArray file = whole;
            const int changes = 1 + round % 4;
            for (int i = 0; i < changes; ++i)
                file[std::uniform_int_distribution<qsizetype>(0, file.size() - 1)(random)] =
                    static_cast<char>(byte(random));
            const Imported result = readWmf(file);
            if (result.error)
                QVERIFY(result.layers.empty() && !result.error->message.isEmpty());
            else if (!result.bounds.empty())
                QVERIFY(std::isfinite(result.bounds.width()) &&
                        std::isfinite(result.bounds.height()));
        }
    }
};

HOBEL_TEST_MAIN(TestWmf)
#include "tst_wmf.moc"
