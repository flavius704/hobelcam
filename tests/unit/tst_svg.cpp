// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_read.h"
#include "support/imported_text.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QStringConverter>
#include <QTest>

#include <array>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::io;
using namespace hobel::test;
using namespace Qt::StringLiterals;

namespace {

const QByteArray kNamespaces = "xmlns='http://www.w3.org/2000/svg'"
                               " xmlns:xlink='http://www.w3.org/1999/xlink'";
const QByteArray kProgram = " xmlns:inkscape='http://www.inkscape.org/namespaces/inkscape'"
                            " xmlns:sodipodi='http://sodipodi.sourceforge.net/DTD/"
                            "sodipodi-0.dtd'";

// A page of 100 mm with a user unit of 1 mm: x, y in the file is x, 100 - y on the sheet.
QByteArray drawing(const QByteArray& content,
                   const QByteArray& page = "width='100mm' height='100mm' viewBox='0 0 100 100'") {
    return "<svg " + kNamespaces + kProgram + " " + page + ">" + content + "</svg>";
}

// "cut #ff0000 hidden locked", each layer with an object or not.
QString layers(const Imported& result) {
    QStringList found;
    for (const ImportedLayer& layer : result.layers) {
        QString one = layer.name + u" #";
        for (const unsigned part : {layer.colour.red, layer.colour.green, layer.colour.blue})
            one += QString::number(part, 16).rightJustified(2, u'0');
        one += u' ' + QString::number(layer.objects.size());
        if (!layer.visible)
            one += u" hidden";
        if (layer.locked)
            one += u" locked";
        found << one;
    }
    return found.join(u" | ");
}

QString messagesOf(const Imported& result) {
    QStringList found;
    for (const ImportNote& note : result.notes)
        found << note.message;
    return found.join(u'\n');
}

} // namespace

class TestSvg : public QObject {
    Q_OBJECT
private slots:
    void paths_data() {
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const QByteArray& data, const char* expected,
                            const char* report = "") {
            QTest::newRow(name) << data << QString::fromLatin1(expected)
                                << QString::fromLatin1(report);
        };
        row("lines", "M 1 2 L 3 4 L 5,6", "1,98 L3,96 L5,94");
        row("relative lines", "m 1 2 l 3 4 l 5,6", "1,98 L4,94 L9,88");
        row("more after a move", "M1 2 3 4 5 6", "1,98 L3,96 L5,94");
        row("more after a relative move", "m1 2 3 4 5 6", "1,98 L4,94 L9,88");
        row("across and up", "M1 2H5V9h-3v-1", "1,98 L5,98 L5,91 L2,91 L2,92");
        row("more across", "M0 0h1 2 3", "0,100 L1,100 L3,100 L6,100");
        // The third number has no partner, so nothing is drawn.
        row("three numbers for a point", "M10-5.5.5l1e1-1E0", "", "path_errors(path)x1");
        row("numbers close together", "M10-5.5L.5.5l1e1-1E0+1.5-.5",
            "10,105.5 L0.5,99.5 L10.5,100.5 L12,101");
        row("points at the end of numbers", "M1. 2.L3. 4.", "1,98 L3,96");
        row("commas and lines", "\n M 1,2\n\tL 3 , 4\r\n", "1,98 L3,96");
        row("closed", "M1 1H5V4Z", "1,99 L5,99 L5,96 L1,99 z");
        row("closed where it began", "M1 1H5V4L1 1z", "1,99 L5,99 L5,96 L1,99 z");
        row("not closed where it began", "M1 1H5V4L1 1", "1,99 L5,99 L5,96 L1,99", "open_endsx1");
        row("after closing", "M1 1H5V4z h-1 v-1", "1,99 L5,99 L5,96 L1,99 z; 1,99 L0,99 L0,100");
        row("relative move after closing", "m1 1h4v3z m10 10h4",
            "1,99 L5,99 L5,96 L1,99 z; 11,89 L15,89");
        row("closed twice", "M1 1H5V4ZZ", "1,99 L5,99 L5,96 L1,99 z");
        // Adding up tenths does not come back to exactly 0.
        row("closed but for rounding", "m0 0l.1 .2 .1 .1 .1 0 0-.1-.3-.2z",
            "0,100 L0.1,99.8 L0.2,99.7 L0.3,99.7 L0.3,99.8 L0,100 z");
        row("two parts", "M0 0H10V10H0ZM2 2V8H8V2Z",
            "0,100 L10,100 L10,90 L0,90 L0,100 z; 2,98 L2,92 L8,92 L8,98 L2,98 z");
        row("a move that draws nothing", "M1 1M2 2H3M4 4", "2,98 L3,98");

        row("cubic", "M0 0C1 2 3 4 5 6", "0,100 C(1,98 3,96)5,94");
        row("relative cubics", "m1 1c1 2 3 4 5 6 1 1 2 2 3 3",
            "1,99 C(2,97 4,95)6,93 C(7,92 8,91)9,90");
        row("smooth", "M0 0C1 2 3 4 5 5S8 8 9 9", "0,100 C(1,98 3,96)5,95 C(7,94 8,92)9,91");
        row("smooth twice", "M0 0s1 1 2 1 1 1 2 1", "0,100 C(0,100 1,99)2,99 C(3,99 3,98)4,98");
        row("smooth after a line", "M0 0H5S8 8 9 9", "0,100 L5,100 C(5,100 8,92)9,91");
        // The handles are two thirds of the way to the one of the quadratic.
        row("quadratic", "M0 0Q3 3 6 0", "0,100 C(2,98 4,98)6,100");
        row("smooth quadratics", "M0 0Q3 3 6 0T12 0t6 0",
            "0,100 C(2,98 4,98)6,100 C(8,102 10,102)12,100 C(14,98 16,98)18,100");
        row("smooth quadratic after a line", "M0 0H3T9 0", "0,100 L3,100 C(3,100 5,100)9,100");
        row("smooth quadratic after a cubic", "M0 0C1 2 2 2 3 0T9 0",
            "0,100 C(1,98 2,98)3,100 C(3,100 5,100)9,100");

        // Quarters of a circle have a bulge of tan(90/4) = 0.4142.
        row("arc", "M10 0A10 10 0 0 1 0 10", "10,100 A(-0.4142)0,90");
        row("arc the other way", "M10 0A10 10 0 0 0 0 10", "10,100 A(0.4142)0,90");
        row("large arc", "M10 0A10 10 0 1 1 0 10",
            "10,100 A(-0.6682)17.0711,82.9289"
            " A(-0.6682)0,90");
        row("half a circle", "M0 0a5 5 0 0 1 10 0", "0,100 A(-1)10,100");
        row("arc with flags close together", "M10 0a10 10 0 01-10 10", "10,100 A(-0.4142)0,90");
        row("more arcs", "M10 0a10 10 0 01-10 10 10 10 0 00 10 10",
            "10,100 A(-0.4142)0,90 A(0.4142)10,80");
        row("arc too small to reach", "M0 0A1 1 0 0 1 10 0", "0,100 A(-1)10,100");
        row("arc with a negative radius", "M10 0A-10-10 0 0 0 0 10", "10,100 A(0.4142)0,90");
        row("arc without a radius", "M0 0A0 5 0 0 1 10 0", "0,100 L10,100");
        row("arc to where it began", "M0 0A5 5 0 0 1 0 0H3", "0,100 L3,100");
        row("almost a full circle", "M10 0a10 10 0 1 1-1e-9 0z", "10,100 A(-1)10,80 A(-1)10,100 z");
        row("turned circle", "M10 0A10 10 33 0 1 0 10", "10,100 A(-0.4142)0,90");

        row("empty", "", "");
        row("only a move", "M1 1", "");
        row("no move", "L1 1", "", "path_errors(path)x1");
        row("a number first", "1 1", "", "path_errors(path)x1");
        row("unknown command", "M1 1H5X9H8", "1,99 L5,99", "path_errors(path)x1");
        row("half a point", "M1 1L5 5 6", "1,99 L5,95", "path_errors(path)x1");
        row("a number after closing", "M1 1H5V4z 3 3", "1,99 L5,99 L5,96 L1,99 z",
            "path_errors(path)x1");
        row("flag of 2", "M0 0H1A5 5 0 2 0 9 9", "0,100 L1,100", "path_errors(path)x1");
        row("a number too large", "M0 0H1H1e999", "0,100 L1,100", "path_errors(path)x1");
        // The e belongs to no number, so the number before it counts.
        row("a letter after a number", "M0 0H5e", "0,100 L5,100", "path_errors(path)x1");
        row("a tiny last piece", "M0 0H10V10L0 9e-7L0 -9e-7z", "0,100 L10,100 L10,90 L0,100 z",
            "tiny_piecesx1");
        row("a loop left open", "M1 1C9 1 1 9 1 1", "1,99 C(9,99 1,91)1,99", "open_endsx1");
        row("nothing but a point", "M1 1z", "", "vanished(path)x1");
        row("a piece without length", "M0 0H5h0V5", "0,100 L5,100 L5,95", "tiny_piecesx1");
        row("too far", "M0 0H1e10", "", "too_far(path)x1");
        row("too far to count", "M0 0H1e308", "", "too_far(path)x1");
        // The curve itself reaches 9e8 mm, which would do.
        row("control points too far", "M0 0C1.2e9 0 1.2e9 0 0 1", "", "too_far(path)x1");
        row("control points beyond reckoning", "M0 0C1e200 0 0 1e200 1 1", "", "too_far(path)x1");
    }
    void paths() {
        QFETCH(const QByteArray, data);
        QFETCH(const QString, expected);
        QFETCH(const QString, report);
        const Imported result = readSvg(drawing("<path stroke='red' d='" + data + "'/>"));
        QCOMPARE(shapes(result), expected.isEmpty() ? QString() : u": " + expected);
        QCOMPARE(notes(result), report);
    }

    void elements_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const QByteArray& content, const char* expected,
                            const char* report = "") {
            QTest::newRow(name) << content << QString::fromLatin1(expected)
                                << QString::fromLatin1(report);
        };
        row("line", "<line x1='1' y1='2' x2='3' stroke='red'/>", ": 1,98 L3,100");
        row("line without a stroke", "<line x2='3'/>", "", "invisible(line)x1");
        row("line with a word", "<line x1='one' x2='3' stroke='red'/>", "", "invalid(line)x1");
        row("rectangle", "<rect x='1' y='2' width='10' height='5'/>",
            ": 1,98 L11,98 L11,93 L1,93 L1,98 z");
        row("a length with more behind it", "<rect width='10 5' height='5'/>", "",
            "invalid(rect)x1");
        row("rectangle in percent", "<rect x='10%' y='20%' width='50%' height='5'/>",
            ": 10,80 L60,80 L60,75 L10,75 L10,80 z");
        // A millimetre is 96 / 25.4 user units, whatever these measure.
        row("rectangle in millimetres", "<rect width='25.4mm' height='0.5in'/>",
            ": 0,100 L96,100 L96,52 L0,52 L0,100 z");
        row("round corners", "<rect width='10' height='6' rx='2'/>",
            ": 2,100 L8,100 A(-0.4142)10,98 L10,96 A(-0.4142)8,94 L2,94 A(-0.4142)0,96 L0,98"
            " A(-0.4142)2,100 z");
        row("corners sharp in one direction", "<rect width='10' height='6' rx='2' ry='0'/>",
            ": 0,100 L10,100 L10,94 L0,94 L0,100 z");
        row("flat rectangle", "<rect width='10' height='0'/>", "");
        row("rectangle without a size", "<rect x='5'/>", "");
        row("negative rectangle", "<rect width='-10' height='5'/>", "", "invalid(rect)x1");
        row("circle", "<circle cx='5' cy='5' r='2'/>", ": 7,95 A(-1)3,95 A(-1)7,95 z");
        row("circle without a radius", "<circle cx='5' cy='5'/>", "");
        row("negative circle", "<circle r='-1'/>", "", "invalid(circle)x1");
        row("round ellipse", "<ellipse cx='5' cy='5' rx='2' ry='2'/>",
            ": 7,95 A(-1)3,95 A(-1)7,95 z");
        row("ellipse with one radius", "<ellipse rx='2' ry='auto'/>",
            ": 2,100 A(-1)-2,100 A(-1)2,100 z");
        row("polyline", "<polyline points='0,0 5,0 5-3,1e1.5'/>", ": 0,100 L5,100 L5,103 L10,99.5");
        row("polygon", "<polygon points='0,0 5,0 5,5'/>", ": 0,100 L5,100 L5,95 L0,100 z");
        row("polygon that says where it began", "<polygon points='0,0 5,0 5,5 0,0'/>",
            ": 0,100 L5,100 L5,95 L0,100 z");
        row("odd points", "<polygon points='0,0 5,0 5,5 9'/>", ": 0,100 L5,100 L5,95 L0,100 z",
            "path_errors(polygon)x1");
        row("no points", "<polyline/>", "");

        row("what is not read", "<text>Hello <tspan>you</tspan></text><image/><foreignObject/>", "",
            "unsupported(foreignObject)x1 unsupported(image)x1 unsupported(text)x1");
        row("what draws nothing",
            "<title>a</title><desc>b</desc><metadata/><defs><rect width='5' height='5'/></defs>"
            "<symbol><rect width='5' height='5'/></symbol><linearGradient/><marker><path "
            "d='M0 0H5'/></marker><clipPath><circle r='2'/></clipPath><sodipodi:namedview/>"
            "<script/>",
            "");
        row("groups and links", "<g><a><g><line x2='1' stroke='red'/></g></a></g>",
            ": 0,100 L1,100");
        row("switch",
            "<switch><foreignObject requiredExtensions='x'/><g systemLanguage='de'><rect/></g>"
            "<line x2='1' stroke='red'/><line x2='2' stroke='red'/></switch>",
            ": 0,100 L1,100");
        row("switch with only a language",
            "<switch><line systemLanguage='de' x2='1' stroke='red'/></switch>", ": 0,100 L1,100");

        row("move", "<line x2='1' stroke='red' transform='translate(3,4)'/>", ": 3,96 L4,96");
        row("move across", "<line x2='1' stroke='red' transform='translate(3)'/>",
            ": 3,100 L4,100");
        row("turn", "<line x2='1' stroke='red' transform='rotate(90)'/>", ": 0,100 L0,99");
        row("turn about a point", "<line x2='1' stroke='red' transform='rotate(90 1 0)'/>",
            ": 1,101 L1,100");
        row("scale", "<line x1='1' y1='1' x2='2' y2='1' stroke='red' transform='scale(2 3)'/>",
            ": 2,97 L4,97");
        row("scale both", "<line x1='1' y1='1' x2='2' y2='1' stroke='red' transform='scale(2)'/>",
            ": 2,98 L4,98");
        row("skew", "<line y2='1' stroke='red' transform='skewX(45)'/>", ": 0,100 L1,99");
        row("skew up", "<line x2='1' stroke='red' transform='skewY(45)'/>", ": 0,100 L1,99");
        row("matrix",
            "<line x1='1' y1='1' x2='2' y2='1' stroke='red'"
            " transform='matrix(1 2 3 4 5 6)'/>",
            ": 9,88 L10,86");
        row("one after the other",
            "<g transform='translate(10,0)'><line x2='1' stroke='red'"
            " transform='scale(2),translate(1 1)'/></g>",
            ": 12,98 L14,98");
        row("in a style", "<line x2='1' stroke='red' style='transform:rotate(0.25turn)'/>",
            ": 0,100 L0,99");
        row("about an origin",
            "<line x2='1' stroke='red' transform='rotate(90)' transform-origin='1 0'/>",
            ": 1,101 L1,100");
        row("about the middle",
            "<line x2='1' stroke='red' transform='rotate(90)' transform-origin='center'/>",
            ": 0,100 L1,100", "transforms(line)x1");
        row("unknown transform", "<line x2='1' stroke='red' transform='turn(90)'/>",
            ": 0,100 L1,100", "transforms(line)x1");
        row("circle in percent",
            "<svg width='30' height='40'><circle cx='10' cy='10' r='20%'/></svg>",
            ": 17.0711,90 A(-1)2.9289,90 A(-1)17.0711,90 z");
        row("turned about a point in percent",
            "<line x2='1' stroke='red' transform='rotate(90)' transform-origin='50% 0'/>",
            ": 0,100 L1,100", "transforms(line)x1");
        // Its own box has the corner at 1,0 and not at 0,0.
        for (const char* box : {"fill-box", "stroke-box", "content-box"})
            row(box,
                QByteArray("<line x1='1' x2='2' stroke='red' transform='rotate(90)' "
                           "style='transform-box:") +
                    box + "'/>",
                ": 1,100 L2,100", "transforms(line)x1");
        row("view-box",
            "<line x1='1' x2='2' stroke='red' transform='rotate(90)' transform-box='view-box'/>",
            ": 0,99 L0,98");
        row("moved in its own box",
            "<line x2='1' stroke='red' transform='translate(1 0)' transform-box='fill-box'/>",
            ": 1,100 L2,100");
        row("circle turned and scaled", "<circle r='1' transform='rotate(90) scale(3)'/>",
            ": 0,97 A(-1)0,103 A(-1)0,97 z");
        row("mirrored arc",
            "<path stroke='red' transform='scale(-1 1)' d='M10 0A10 10 0 0 1 0 10'/>",
            ": -10,100 A(0.4142)0,90");
        row("ellipse made round", "<ellipse rx='2' ry='1' transform='scale(1 2)'/>",
            ": 2,100 A(-1)-2,100 A(-1)2,100 z");
        row("scaled to nothing", "<rect width='5' height='5' transform='scale(0)'/>", "",
            "flattened(rect)x1");
        row("scaled to a line",
            "<g transform='scale(1 0)'><rect width='5' height='5'/><circle r='1'/></g>", "",
            "flattened(circle)x1 flattened(rect)x1");
        row("scaled thin", "<line x2='5' y2='5' stroke='red' transform='scale(1 .0001)'/>",
            ": 0,100 L5,99.9995");
        row("view without a size",
            "<svg width='0' height='5' viewBox='0 0 1 1'><line x2='1' stroke='red'/></svg>", "",
            "hidden(svg)x1");

        row("copy", "<defs><line id='a' x2='1' stroke='red'/></defs><use xlink:href='#a' x='5'/>",
            ": 5,100 L6,100");
        row("copy the new way", "<line id='a' x2='1' stroke='red'/><use href='#a' y='5'/>",
            ": 0,100 L1,100; 0,95 L1,95");
        row("copy of a group with transforms",
            "<defs><g id='a' transform='scale(2)'><line x2='1' stroke='red'/></g></defs>"
            "<use xlink:href='#a' x='5' transform='translate(0 10)'/>",
            ": 5,90 L7,90");
        row("copy of a copy",
            "<defs><line id='a' x2='1' stroke='red'/><use id='b' xlink:href='#a' x='1'/></defs>"
            "<use xlink:href='#b' x='5'/>",
            ": 6,100 L7,100");
        row("symbol", "<symbol id='a'><line x2='1' stroke='red'/></symbol><use href='#a' x='5'/>",
            ": 5,100 L6,100");
        // 10 by 10 into 40 by 20: twice as large, in the middle.
        row("symbol with a view",
            "<symbol id='a' viewBox='0 0 10 10'><line x2='10' stroke='red'/></symbol>"
            "<use href='#a' x='5' width='40' height='20'/>",
            ": 15,100 L35,100");
        // As Inkscape does it.
        row("copy of a nested drawing",
            "<svg id='a' x='10' y='20' width='10' height='10' viewBox='0 0 10 10'>"
            "<line x2='5' stroke='red'/></svg><use href='#a' x='30' width='20' height='20'/>",
            ": 10,80 L15,80; 40,80 L50,80");
        row("copy of nothing", "<use href='#a'/><use/>", "", "invalid(use)x1 missing_link(a)x1");
        row("copy from elsewhere", "<use href='other.svg#a'/>", "", "external_link(other.svg#a)x1");
        row("copy of what is around it", "<g id='a'><use href='#a'/></g>", "",
            "recursive_link(a)x1");
        row("copies in a circle",
            "<defs><g id='a'><use href='#b'/></g><g id='b'><use href='#a'/>"
            "<line x2='1' stroke='red'/></g></defs><use href='#a'/>",
            ": 0,100 L1,100", "recursive_link(a)x1");
        row("nested drawing",
            "<svg x='10' y='20' width='20' height='20' viewBox='0 0 10 10'>"
            "<line x2='100%' stroke='red'/></svg>",
            ": 10,80 L30,80");
        row("nested drawing stretched",
            "<svg width='20' height='30' viewBox='1 1 10 10' preserveAspectRatio='none'>"
            "<line x1='1' y1='2' x2='11' y2='2' stroke='red'/></svg>",
            ": 0,97 L20,97");
        row("copy of what is around it and more",
            "<g id='a'><line x2='1' stroke='red'/><use href='#a' x='5'/></g>", ": 0,100 L1,100",
            "recursive_link(a)x1");
        row("ids given twice",
            "<defs><rect id='a' width='1' height='2'/><rect id='a' width='3' height='4'/></defs>"
            "<use href='#a'/>",
            ": 0,100 L1,100 L1,98 L0,98 L0,100 z");
        row("another language inside",
            "<g xmlns='urn:x'><rect width='9' height='9'/></g><rect width='1' height='2'/>",
            ": 0,100 L1,100 L1,98 L0,98 L0,100 z");
        row("attributes in another language",
            "<s:rect xmlns='urn:x' xmlns:s='http://www.w3.org/2000/svg' width='1' height='2'/>",
            ": 0,100 L1,100 L1,98 L0,98 L0,100 z");
        const auto turned = [](const QByteArray& how) {
            return "<rect width='1' height='2' style='transform:" + how + "'/>";
        };
        row("turned in radians", turned("rotate(1.5707963267948966rad)"),
            ": 0,100 L0,99 L-2,99 L-2,100 L0,100 z");
        row("turned in gradians", turned("rotate(100grad)"),
            ": 0,100 L0,99 L-2,99 L-2,100 L0,100 z");
        row("wider", turned("scaleX(3)"), ": 0,100 L3,100 L3,98 L0,98 L0,100 z");
        row("nested drawing cut",
            "<svg width='20' height='30' viewBox='0 0 10 10' preserveAspectRatio='xMinYMax slice'>"
            "<line x2='10' stroke='red'/></svg>",
            ": 0,100 L30,100", "clipped(svg)x1");
        row("nested drawing at the bottom",
            "<svg width='20' height='30' viewBox='0 0 10 10' preserveAspectRatio='xMidYMax meet'>"
            "<line x2='10' stroke='red'/></svg>",
            ": 0,90 L20,90");
    }
    void elements() {
        QFETCH(const QByteArray, content);
        QFETCH(const QString, expected);
        QFETCH(const QString, report);
        const Imported result = readSvg(drawing(content));
        QCOMPARE(shapes(result), expected);
        QCOMPARE(notes(result), report);
    }

    // A drawing in tiny units, 10 by 10.09 mm on the sheet.
    void ellipseInTinyUnits() {
        const Imported result =
            readSvg(drawing("<ellipse cx='0.0005' cy='0.0005' rx='0.00005' ry='0.00005045'/>",
                            "width='100mm' height='100mm' viewBox='0 0 0.001 0.001'"));
        QCOMPARE(result.layers.size(), std::size_t(1));
        const geom::Bounds box = result.layers.front().objects.at(0).contours.at(0).bounds();
        QVERIFY2(std::abs(box.width() - 10.0) < 0.002, QByteArray::number(box.width()));
        QVERIFY2(std::abs(box.height() - 10.09) < 0.002, QByteArray::number(box.height()));
    }

    // Half a circle is one arc wherever it lies. One more node would be right too, but nobody
    // drew it.
    void halfCirclesAreOneArc() {
        const Imported one =
            readSvg(drawing("<path d='M0 0A39.05124837953327 39.05124837953327 0 0 0 -60 -50'/>"));
        QCOMPARE(one.layers.at(0).objects.at(0).contours.at(0).segments().size(), std::size_t(1));
        QByteArray all;
        for (int x = 1; x <= 40; ++x) {
            for (int y = 0; y < 25; ++y) {
                const QByteArray to = QByteArray::number(x) + ' ' + QByteArray::number(y);
                const QByteArray r = QByteArray::number(0.5 * std::hypot(x, y), 'g', 17);
                all += "<path d='M0 0A" + r + ' ' + r + " 0 0 1 " + to + "'/>";
            }
        }
        const Imported many = readSvg(drawing(all));
        QCOMPARE(many.layers.at(0).objects.size(), std::size_t(1000));
        for (const auto& object : many.layers.at(0).objects)
            QCOMPARE(object.contours.at(0).segments().size(), std::size_t(1));
    }

    // Against the formulas, for ellipses that are no circles on the sheet.
    // The ends are so close that rounding decides whether they are the same angle.
    void arcsBetweenAlmostTheSamePoints() {
        std::mt19937 random(7);
        for (std::size_t i = 0; i < 2000; ++i) {
            const double x = 20 + static_cast<double>(random() % 1000) / 17;
            const double y = 20 + static_cast<double>(random() % 1000) / 19;
            const double nextX = random() % 2 ? std::nextafter(x, random() % 2 ? 0 : 100) : x;
            const double nextY = std::nextafter(y, random() % 2 ? 0 : 100);
            const auto number = [](double v) { return QByteArray::number(v, 'g', 17); };
            // Next to the largest radius the gap is lost in rounding.
            const QByteArray radii = std::array{"9 9", "9 5", "700 700"}[i % 3];
            const double around = std::array{56.5487, 44.8, 4398.23}[i % 3];
            const QByteArray sense = random() % 2 ? "1 " : "0 ";
            const auto path = [&](const QByteArray& large) {
                return readSvg(drawing("<path d='M" + number(x) + " " + number(y) + "A" + radii +
                                       " 0 " + large + " " + sense + number(nextX) + " " +
                                       number(nextY) + "'/>"));
            };
            // The short way is no longer than the gap.
            const Imported none = path("0");
            QVERIFY(!none.error);
            QCOMPARE(none.layers.size(), std::size_t(0));
            // The long way is all of the ellipse, and ends exactly where the file says.
            const Imported all = path("1");
            QVERIFY(!all.error);
            QCOMPARE(all.layers.size(), std::size_t(1));
            const geom::Contour& contour = all.layers.front().objects.at(0).contours.at(0);
            QVERIFY(std::abs(contour.length() - around) < 0.005 * around);
            QVERIFY(contour.end() == (geom::Vec2{nextX, 100 - nextY}));
            QVERIFY(contour.start() == (geom::Vec2{x, 100 - y}));
        }
    }
    void ellipses_data() {
        QTest::addColumn<QByteArray>("element");
        QTest::addColumn<double>("start");
        QTest::addColumn<double>("sweep"); // degrees
        // x = 30 + 20 cos t, y = 40 + 10 sin t, turned by 30 degrees about 30, 40.
        const auto at = [](double t) {
            const double a = t * std::numbers::pi / 180;
            const double turn = std::numbers::pi / 6;
            const double x = 20 * std::cos(a);
            const double y = 10 * std::sin(a);
            return QByteArray::number(30 + x * std::cos(turn) - y * std::sin(turn), 'g', 17) + " " +
                   QByteArray::number(40 + x * std::sin(turn) + y * std::cos(turn), 'g', 17);
        };
        QTest::newRow("element")
            << QByteArray("<ellipse cx='30' cy='40' rx='20' ry='10' transform='rotate(30 30 40)'/>")
            << 0.0 << 360.0;
        // The radii are cut to half the sides, and nothing is left of those.
        QTest::newRow("corners rounder than fits")
            << QByteArray("<rect x='10' y='30' width='40' height='20' ry='50' "
                          "transform='rotate(30 30 40)'/>")
            << -90.0 << 360.0;
        const auto arc = [&](const char* name, double from, double sweep) {
            QTest::newRow(name) << "<path d='M" + at(from) + "A20 10 30 " +
                                       (std::abs(sweep) > 180 ? "1 " : "0 ") +
                                       (sweep > 0 ? "1 " : "0 ") + at(from + sweep) + "'/>"
                                << from << sweep;
        };
        // Radii too small to reach grow until they do.
        QTest::newRow("too small to reach")
            << "<path d='M" + at(20) + "A2 1 30 0 1 " + at(200) + "'/>" << 20.0 << 180.0;
        arc("small", 10, 100);
        arc("small backwards", 10, -100);
        arc("large", 10, 300);
        arc("large backwards", 200, -200);
        arc("very small", 80, 0.1);
        arc("almost all", 0, 359.9);
    }
    void ellipses() {
        QFETCH(const QByteArray, element);
        QFETCH(const double, start);
        QFETCH(const double, sweep);
        const Imported result = readSvg(drawing(element));
        QVERIFY(!result.error);
        QCOMPARE(notes(result), u"");
        const geom::Contour& contour = result.layers.at(0).objects.at(0).contours.at(0);
        double length = 0;
        double farthest = 0;
        for (const geom::Segment& s : contour.segments()) {
            for (int i = 0; i <= 200; ++i) {
                const geom::Vec2 p = s.pointAt(i / 200.0);
                const double turn = std::numbers::pi / 6;
                const double x = p.x - 30;
                const double y = 100 - p.y - 40;
                const double u = (x * std::cos(turn) + y * std::sin(turn)) / 20;
                const double v = (-x * std::sin(turn) + y * std::cos(turn)) / 10;
                // At most this far from the ellipse, as its smaller radius is 10.
                farthest = std::max(farthest, std::abs(std::hypot(u, v) - 1) * 20);
                double t = std::atan2(v, u) * 180 / std::numbers::pi - start;
                t = sweep > 0 ? t - 360 * std::floor((t + 0.01) / 360)
                              : t - 360 * std::ceil((t - 0.01) / 360);
                QVERIFY2(std::abs(t) <= std::abs(sweep) + 0.01, qPrintable(QString::number(t)));
            }
            length += s.length();
        }
        QVERIFY2(farthest <= 2e-3, qPrintable(QString::number(farthest)));
        double expected = 0;
        constexpr int kSteps = 20000;
        for (int i = 0; i < kSteps; ++i) {
            const double t = (start + sweep * (i + 0.5) / kSteps) * std::numbers::pi / 180;
            expected += std::hypot(20 * std::sin(t), 10 * std::cos(t)) * std::abs(sweep) *
                        std::numbers::pi / 180 / kSteps;
        }
        QVERIFY2(std::abs(length - expected) < 2e-3,
                 qPrintable(QString::number(length - expected)));
    }

    void looks_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("expected"); // the layer without a name, or nothing
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const QByteArray& content, const char* expected,
                            const char* report = "") {
            QTest::newRow(name) << content << QString::fromLatin1(expected)
                                << QString::fromLatin1(report);
        };
        const QByteArray line = " d='M0 0H5'/>";
        const auto styled = [](const QByteArray& sheet, const QByteArray& content) {
            return "<style>" + sheet + "</style>" + content;
        };
        row("nothing said", "<path" + line, " #000000 1");
        row("filled", "<path fill='#123456'" + line, " #123456 1");
        row("a line", "<path stroke='#abc'" + line, " #aabbcc 1");
        row("a line and filled", "<path fill='red' stroke='lime'" + line, " #00ff00 1");
        row("neither", "<path fill='none'" + line, "", "invisible(path)x1");
        row("a line of no width", "<path fill='none' stroke='red' stroke-width='0'" + line, "",
            "invisible(path)x1");
        row("filled and a line of no width", "<path stroke='red' stroke-width='0'" + line,
            " #000000 1");
        row("collapsed", "<path visibility='collapse'" + line, "", "hidden(path)x1");
        row("inherited from the invisible",
            "<g visibility='hidden'><path visibility='inherit'" + line + "</g>", "",
            "hidden(path)x1");
        row("opaque in a see-through group", "<g opacity='0'><path opacity='1'" + line + "</g>", "",
            "invisible(path)x1");
        row("see-through line", "<path fill='none' stroke='red' stroke-opacity='0'" + line, "",
            "invisible(path)x1");
        row("see-through filling", "<path fill-opacity='0%'" + line, "", "invisible(path)x1");
        row("see-through group", "<g opacity='0'><path" + line + "</g>", "", "invisible(path)x1");
        row("rgb", "<path fill='rgb(255, 0,128)'" + line, " #ff0080 1");
        row("rgb in percent", "<path fill='rgb(100% 0% 50% / 0.5)'" + line, " #ff0080 1");
        row("clear rgba", "<path fill='rgba(1,2,3,0)'" + line, "", "invisible(path)x1");
        row("rgb out of range", "<path fill='rgb(300,-5,0)'" + line, " #ff0000 1");
        row("four digits", "<path fill='#1238'" + line, " #112233 1");
        row("clear four digits", "<path fill='#1230'" + line, "", "invisible(path)x1");
        row("digits with a sign", "<path fill='#+12'" + line, " #000000 1");
        row("eight digits", "<path fill='#11223344'" + line, " #112233 1");
        row("clear eight digits", "<path fill='#11223300'" + line, "", "invisible(path)x1");
        row("colour for printers", "<path fill='#CD853F icc-color(x, 1)'" + line, " #cd853f 1");
        row("gradient", "<path fill='url(#a)'" + line, " #000000 1");
        row("last name", "<path fill='YellowGreen'" + line, " #9acd32 1");
        row("first name", "<path fill='aliceblue'" + line, " #f0f8ff 1");
        row("no such name", "<path fill='bluish'" + line, " #000000 1");
        row("current colour", "<g color='red'><path fill='currentColor'" + line + "</g>",
            " #ff0000 1");
        row("current colour from around",
            "<g color='red' fill='currentColor'><path color='blue'" + line + "</g>", " #0000ff 1");
        row("from around", "<g fill='red'><g><path" + line + "</g></g>", " #ff0000 1");
        row("inherit", "<g fill='red'><path fill='inherit'" + line + "</g>", " #ff0000 1");
        row("colours",
            "<path stroke='red'" + line + "<path stroke='red'" + line + "<path stroke='blue'" +
                line + "<path fill='url(#a)'" + line,
            " #ff0000 4", "coloursx1");

        row("hidden", "<path display='none'" + line, "", "hidden(path)x1");
        row("hidden and clipped", "<path display='none' clip-path='url(#a)'" + line, "",
            "hidden(path)x1");
        row("hidden group", "<g display='none'><path display='inline'" + line + "<text/></g>", "",
            "hidden(path)x1 hidden(text)x1");
        row("invisible group",
            "<g visibility='hidden'><path" + line + "<path visibility='visible'" + line + "</g>",
            " #000000 1", "hidden(path)x1");
        row("hidden copy", "<path id='a' display='none'" + line + "<use href='#a'/>", "",
            "hidden(path)x2");

        row("clipped", "<g clip-path='url(#a)'><path" + line + "</g>", " #000000 1",
            "clipped(g)x1");
        row("masked", "<path mask='url(#a)'" + line, " #000000 1", "clipped(path)x1");
        row("not clipped", "<path clip-path='none'" + line, " #000000 1");
        row("dashed", "<path stroke='red' stroke-dasharray='3 1'" + line, " #ff0000 1", "dashedx1");
        row("not dashed", "<path stroke='red' stroke-dasharray='0,0'" + line, " #ff0000 1");
        row("filled and said to be dashed", "<path stroke-dasharray='3 1'" + line, " #000000 1");
        row("arrow", "<path stroke='red' style='marker-end:url(#a)'" + line, " #ff0000 1",
            "markersx1");
        row("arrow by an attribute that is none", "<path stroke='red' marker='url(#a)'" + line,
            " #ff0000 1");
        row("no arrow", "<path stroke='red' style='marker-end:none'" + line, " #ff0000 1");
        row("arrow on a circle", "<g style='marker:url(#a)'><circle r='1'/></g>", " #000000 1");

        row("style before attribute", "<path style='fill:red' fill='blue'" + line, " #ff0000 1");
        row("style with more", "<path style=' FILL : red ; -x-y:url(a;b); stroke:none'" + line,
            " #ff0000 1");
        row("sheet before attribute", styled("path{fill:red}", "<path fill='blue'" + line),
            " #ff0000 1");
        row("style before sheet", styled("path{fill:red}", "<path style='fill:blue'" + line),
            " #0000ff 1");
        row("important sheet", styled("path{fill:red!important}", "<path style='fill:blue'" + line),
            " #ff0000 1");
        row("important style",
            styled("path{fill:red!important}", "<path style='fill:blue ! important'" + line),
            " #0000ff 1");
        row("class",
            styled(".st0{fill:#FF0000;}\n.st1{fill:#00FF00;}", "<path class='st1 other'" + line),
            " #00ff00 1");
        row("last one of two classes",
            styled(".a{fill:red}.b{fill:blue}", "<path class='b a'" + line), " #0000ff 1");
        row("class before type", styled(".a{fill:red}path{fill:blue}", "<path class='a'" + line),
            " #ff0000 1");
        row("id before class",
            styled("#p{fill:red}.a.b{fill:blue}", "<path id='p' class='a b'" + line), " #ff0000 1");
        row("group and type before type",
            styled("g path{fill:red}path{fill:blue}", "<g><path" + line + "</g>"), " #ff0000 1");
        row("two ids", styled("#a#p{fill:red}", "<path id='p'" + line), " #000000 1",
            "styles(#a#p)x1");
        row("brackets in quotes", styled("@import 'a{b.css';path{fill:red}", "<path" + line),
            " #ff0000 1", "styles(@import 'a{b.css')x1");
        row("both classes", styled(".a.b{fill:red}.a{fill:blue}", "<path class='a'" + line),
            " #0000ff 1");
        row("any", styled("*{fill:red}", "<path" + line), " #ff0000 1");
        row("several", styled("rect, .x ,path{fill:red}", "<path" + line), " #ff0000 1");
        row("in a group", styled("g .a{fill:red}", "<g><a><path class='a'" + line + "</a></g>"),
            " #ff0000 1");
        row("not right in a group",
            styled("g > .a{fill:red}", "<g><a><path class='a'" + line + "</a></g>"), " #000000 1");
        row("right in a group", styled("g>.a{fill:red}", "<g><path class='a'" + line + "</g>"),
            " #ff0000 1");
        // The nearest group is no child of an "a", but the one around it is.
        row("another way up",
            styled("a > g path{fill:red}", "<a><g><g><path" + line + "</g></g></a>"), " #ff0000 1");
        row("comments", styled("/* path{fill:blue} */path{/*;*/fill:red}", "<path" + line),
            " #ff0000 1");
        row("cdata",
            "<style type='text/css'><![CDATA[ <!-- path > x, path{fill:red} --> ]]>"
            "</style><path" +
                line,
            " #ff0000 1");
        row("escapes", styled(".\\31 a{fill:red}", "<path class='1a'" + line), " #ff0000 1");
        row("sheet of another kind", "<style type='text/x'>path{fill:red}</style><path" + line,
            " #000000 1");
        row("sheet after it", "<path" + line + "<style>path{fill:red}</style>", " #ff0000 1");
        row("not understood",
            styled("@import url(a.css);@font-face{x:y}@media print{path{display:none}}"
                   "path[d]{fill:red} path:hover{fill:lime} path{fill:blue}",
                   "<path" + line),
            " #0000ff 1", "styles(@import url(a.css))x1 styles(@media print)x1 styles(path[d])x1");
        row("in a copy",
            styled("g path{fill:red}.u path{fill:blue}",
                   "<defs><g><path id='a'" + line + "</g></defs><use class='u' href='#a'/>"),
            " #ff0000 1");
        row("a copy passes its colour on",
            "<defs><path id='a'" + line + "</defs><use fill='red' href='#a'/>", " #ff0000 1");
    }
    void looks() {
        QFETCH(const QByteArray, content);
        QFETCH(const QString, expected);
        QFETCH(const QString, report);
        const Imported result = readSvg(drawing(content));
        QVERIFY2(!result.error, result.error ? qPrintable(result.error->message) : "");
        QCOMPARE(layers(result), expected);
        QCOMPARE(notes(result), report);
    }

    void sizes_data() {
        QTest::addColumn<QByteArray>("page");
        QTest::addColumn<QString>("expected"); // of a line from 0,0 to 10,0
        QTest::addColumn<double>("given");
        const auto row = [](const char* name, const QByteArray& page, const char* expected,
                            double given = 0) {
            QTest::newRow(name) << page << QString::fromLatin1(expected) << given;
        };
        row("a unit is a millimetre", "width='50mm' height='30mm' viewBox='0 0 50 30'",
            ": 0,30 L10,30");
        row("centimetres", "width='5cm' height='3cm' viewBox='0 0 50 30'", ": 0,30 L10,30");
        row("inches", "width='1in' height='1in' viewBox='0 0 100 100'", ": 0,25.4 L2.54,25.4");
        row("points", "width='72pt' height='72pt' viewBox='0 0 72 72'", ": 0,25.4 L3.5278,25.4");
        row("picas", "width='6pc' height='6pc' viewBox='0 0 72 72'", ": 0,25.4 L3.5278,25.4");
        row("quarters of a millimetre", "width='4Q' height='4Q' viewBox='0 0 10 10'", ": 0,1 L1,1");
        row("a view that starts elsewhere", "width='50mm' height='30mm' viewBox='-10 5 50 30'",
            ": 10,35 L20,35");
        row("only a width", "width='50mm' viewBox='0 0 25 20'", ": 0,40 L20,40");
        row("only a height", "width='100%' height='40mm' viewBox='0 0 25 20'", ": 0,40 L20,40");
        row("a page of another shape", "width='50mm' height='50mm' viewBox='0 0 50 30'",
            ": 0,40 L10,40");
        row("a high page, drawn at its top",
            "width='50mm' height='50mm' viewBox='0 0 50 30' preserveAspectRatio='xMidYMin'",
            ": 0,50 L10,50");
        row("a wide page, drawn at its right",
            "width='80mm' height='30mm' viewBox='0 0 50 30' preserveAspectRatio='xMaxYMid'",
            ": 30,30 L40,30");
        row("a view without a width", "width='50mm' height='30mm' viewBox='0 0 0 30'",
            ": 0,30 L2.6458,30");
        row("stretched",
            "width='50mm' height='60mm' viewBox='0 0 50 30' preserveAspectRatio='none'",
            ": 0,60 L10,60");
        row("without a view", "width='50mm' height='30mm'", ": 0,30 L2.6458,30");
        row("without a view from an old Inkscape",
            "width='50mm' height='30mm' inkscape:version='0.48.4 r9939'", ": 0,30 L2.8222,30");
        row("without a view from a new Inkscape",
            "width='50mm' height='30mm' inkscape:version='0.92.1 r'", ": 0,30 L2.6458,30");
        row("pixels", "width='50px' height='30px' viewBox='0 0 50 30'", "error unknown_units");
        row("no unit", "width='50' height='30' viewBox='0 0 50 30'", "error unknown_units");
        row("only a view", "viewBox='0 0 50 30'", "error unknown_units");
        row("nothing", "", "error unknown_units");
        row("no width", "width='0mm' height='0mm' viewBox='0 0 50 30'", "error unknown_units");
        row("given", "viewBox='0 0 50 30'", ": 0,60 L20,60", 2);
        row("given for a view that starts elsewhere", "viewBox='5 5 50 30'", ": -10,70 L10,70", 2);
        row("given without a view", "width='50' height='30px'", ": 0,60 L20,60", 2);
        row("given without anything", "", ": 0,0 L20,0", 2);
        row("given and in percent", "width='100%' height='100%'", ": 0,0 L20,0", 2);
        row("without a view, one in pixels", "width='50mm' height='96px'", ": 0,25.4 L2.6458,25.4");
        row("moved", "width='50mm' height='30mm' viewBox='0 0 50 30' transform='translate(5 1)'",
            ": 5,29 L15,29");
        row("given and said", "width='50mm' height='30mm' viewBox='0 0 50 30'", ": 0,60 L20,60", 2);
    }
    void sizes() {
        QFETCH(const QByteArray, page);
        QFETCH(const QString, expected);
        QFETCH(const double, given);
        SvgOptions options;
        if (given > 0)
            options.millimetresPerUnit = given;
        QCOMPARE(shapes(readSvg(drawing("<line x2='10' stroke='red'/>", page), options)), expected);
    }

    void unknownSize() {
        const Imported result =
            readSvg(drawing("<rect width='20.1' height='10'/><text/>", "width='100' height='100'"));
        QVERIFY(result.error);
        // Read as its neighbour, 20.1 has more digits.
        if (hobel::test::roundsToNearest())
            QCOMPARE(result.error->message, u"The file does not say how large it is. The drawing "
                                            "is 20.1 by 10 of its units large.");
        QCOMPARE(number(result.bounds.width()), u"20.1");
        QCOMPARE(notes(result), u"unsupported(text)x1");
        QVERIFY(result.layers.empty());
        // Without anything drawn there is nothing to ask.
        QVERIFY(!readSvg(drawing("", "")).error);
    }

    void hiddenPage() {
        const Imported result =
            readSvg(drawing("<line x2='10' stroke='red'/>",
                            "width='50mm' height='30mm' viewBox='0 0 50 30' display='none'"));
        QCOMPARE(shapes(result), u"");
        QCOMPARE(notes(result), u"hidden(line)x1");
    }

    void otherSize() {
        SvgOptions options;
        const QByteArray file = drawing("", "width='72pt' height='72pt' viewBox='0 0 72 72'");
        options.millimetresPerUnit = 1;
        if (hobel::test::roundsToNearest())
            QCOMPARE(messagesOf(readSvg(file, options)),
                     u"The file says its units are 0.352778 mm. Those you gave were used.");
        options.millimetresPerUnit = 25.4 / 72;
        QCOMPARE(notes(readSvg(file, options)), u"");
    }

    void unpaintedOnes() {
        const QByteArray file = drawing("<path fill='none' d='M0 100H5'/><path fill='none' d='M0 90"
                                        "H5'/><path stroke='red' d='M0 80H5'/>"
                                        "<path opacity='0' d='M0 70H5'/>"
                                        "<path display='none' d='M0 60H5'/>");
        QCOMPARE(readSvg(file).layers.at(0).objects.size(), std::size_t(1));
        QCOMPARE(notes(readSvg(file)), u"hidden(path)x1 invisible(path)x3");
        SvgOptions options;
        options.takesUnpainted = true;
        const Imported all = readSvg(file, options);
        std::size_t objects = 0;
        for (const ImportedLayer& layer : all.layers)
            objects += layer.objects.size();
        QCOMPARE(objects, std::size_t(3));
        // What is hidden or see-through on purpose stays out.
        QCOMPARE(notes(all), u"hidden(path)x1 invisible(path)x1 unpainted(path)x2");
    }

    void layersOf_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char* name, const QByteArray& content, const char* expected) {
            QTest::newRow(name) << content << QString::fromUtf8(expected);
        };
        const QByteArray red = "<path stroke='red' d='M0 0H5'/>";
        const QByteArray blue = "<path stroke='blue' d='M0 0H5'/>";
        const auto layer = [](const QByteArray& name, const QByteArray& content,
                              const QByteArray& more = {}) {
            return "<g inkscape:groupmode='layer' inkscape:label='" + name + "' " + more + ">" +
                   content + "</g>";
        };
        row("no layers", "<g id='a'>" + red + "</g>", " #ff0000 1");
        row("two", layer("Cut", red) + layer("Drill", blue + "<g>" + blue + "</g>"),
            "Cut #ff0000 1 | Drill #0000ff 2");
        row("empty", layer("Cut", ""), "Cut #000000 0");
        row("hidden", layer("Cut", red, "style='display:none'"), "Cut #ff0000 1 hidden");
        row("shown by its style", layer("Cut", red, "style='display:inline'"), "Cut #ff0000 1");
        row("locked", layer("Cut", red, "sodipodi:insensitive='true'"), "Cut #ff0000 1 locked");
        row("beside a layer", blue + layer("Cut", red) + blue, " #0000ff 2 | Cut #ff0000 1");
        row("in another", layer("Cut", red + layer("In", blue) + red),
            "Cut #ff0000 2 | In #0000ff 1");
        row("in a hidden and locked one",
            layer("Cut", layer("In", blue), "display='none' sodipodi:insensitive='true'"),
            "Cut #000000 0 hidden locked | In #0000ff 1 hidden locked");
        row("same names", layer("Cut", red) + layer("Cut", blue) + layer("Cut", blue),
            "Cut #ff0000 1 | Cut 2 #0000ff 1 | Cut 3 #0000ff 1");
        row("same names in others", layer("A", layer("Cut", red)) + layer("B", layer("Cut", blue)),
            "A #000000 0 | Cut #ff0000 1 | B #000000 0 | B/Cut #0000ff 1");
        row("a name that was made", layer("Cut 2", "") + layer("Cut", "") + layer("Cut", ""),
            "Cut 2 #000000 0 | Cut #000000 0 | Cut 3 #000000 0");
        row("no label", "<g inkscape:groupmode='layer' id='layer7'/>", "layer7 #000000 0");
        row("no name", "<g inkscape:groupmode='layer'/>", "Layer #000000 0");
        row("letters", layer("Fr\xc3\xa4sen &amp; &#x17e;", ""), "Fräsen & ž #000000 0");
        row("in a copy", "<defs>" + layer("Cut", red, "id='a'") + "</defs><use href='#a'/>",
            " #ff0000 1");
        row("in a hidden group", "<g display='none'>" + layer("Cut", red) + "</g>", "");

        row("CorelDRAW",
            "<g id='Layer_x0020_1'><metadata id='CorelCorpID_0Corel-Layer'/>" + red + "</g>",
            "Layer 1 #ff0000 1");
        row("Illustrator with its own data",
            "<g xmlns:i='http://ns.adobe.com/AdobeIllustrator/10.0/' i:layer='yes' "
            "id='Cut_x5F_1'>" +
                red + "</g>",
            "Cut_1 #ff0000 1");
        row("Illustrator, one with another name",
            "<g id='Cut'>" + red + "<g id='x'>" + red + "</g></g>" +
                "<g id='Layer_2' data-name='Layer 2'>" + blue + "</g><g>" + red + "</g>",
            "Cut #ff0000 2 | Layer 2 #0000ff 1 |  #ff0000 1");
    }
    void layersOf() {
        QFETCH(const QByteArray, content);
        QFETCH(const QString, expected);
        QCOMPARE(layers(readSvg(drawing(content))), expected);
    }

    void groupsAsLayers() {
        const QByteArray groups = " viewBox='0 0 9 9' width='9mm' height='9mm'>"
                                  "<g id='Cut'/><g id='Drill_x0020_5'/></svg>";
        const QByteArray plain = "xmlns='http://www.w3.org/2000/svg'";
        QCOMPARE(layers(readSvg("<svg " + plain + groups)), u"");
        QCOMPARE(layers(readSvg("<!-- Generator: Adobe Illustrator 28.0.0, SVG Export Plug-In  -->"
                                "<svg " +
                                plain + groups)),
                 u"Cut #000000 0 | Drill 5 #000000 0");
        QCOMPARE(layers(readSvg("<svg " + plain +
                                " viewBox='0 0 9 9' width='9mm' height='9mm'"
                                " xmlns:serif='http://www.serif.com/'>"
                                "<g id='Cut'/><g id='Drill-5' serif:id='Drill 5'/></svg>")),
                 u"Cut #000000 0 | Drill 5 #000000 0");
    }

    void files_data() {
        QTest::addColumn<QByteArray>("file");
        QTest::addColumn<QString>("expected");
        const QByteArray body = " width='9mm' height='9mm' viewBox='0 0 9 9'>"
                                "<line x2='5' stroke='red'/></svg>";
        const QByteArray plain = "xmlns='http://www.w3.org/2000/svg'";
        const auto row = [](const char* name, const QByteArray& file, const char* expected) {
            QTest::newRow(name) << file << QString::fromLatin1(expected);
        };
        const char* line = ": 0,9 L5,9";
        row("a document type",
            "<?xml version='1.0' encoding='iso-8859-1'?><!DOCTYPE svg PUBLIC '-//W3C//DTD SVG "
            "1.1//EN' 'http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd' [<!ENTITY ns "
            "'http://www.w3.org/2000/svg'>]><svg xmlns='&ns;'" +
                body,
            line);
        row("a prefix",
            "<s:svg xmlns:s='http://www.w3.org/2000/svg' width='9mm' height='9mm' "
            "viewBox='0 0 9 9'><s:line x2='5' stroke='red'/><line x2='7' stroke='red'"
            " xmlns='urn:x'/></s:svg>",
            line);
        row("no namespace", "<svg" + body, line);
        row("a prefix nobody declared",
            "<svg " + plain +
                " width='9mm' height='9mm' viewBox='0 0 9 9'>"
                "<defs><line id='a' x2='5' stroke='red'/></defs>"
                "<use xlink:href='#a'/><x:line x2='1'/></svg>",
            line);
        row("a byte mark", "\xef\xbb\xbf<svg " + plain + body, line);
        const QString wide = u"\ufeff" + QString::fromLatin1("<svg" + body);
        row("16 bits", QByteArray(reinterpret_cast<const char*>(wide.utf16()), 2 * wide.size()),
            line);
        row("another XML file", "<html><svg/></html>", "error not_svg");
        row("text", "Hello", "error not_svg");
        row("nothing", "", "error not_svg");
        row("compressed", "\x1f\x8b\x08", "error unsupported");
        row("wrong nesting", "<svg " + plain + "><g></svg></g>", "error damaged");
    }
    void files() {
        QFETCH(const QByteArray, file);
        QFETCH(const QString, expected);
        QCOMPARE(shapes(readSvg(file)), expected);
    }

    void encodings_data() {
        QTest::addColumn<QByteArray>("encoding");
        QTest::addColumn<QString>("name");
        QTest::newRow("Latin-1") << QByteArray("ISO-8859-1") << u"caf\u00e9"_s;
        QTest::newRow("as in old Windows") << QByteArray("windows-1250") << u"\u0142\u20ac"_s;
        // The second byte of the first is a "\\", of the second a "]".
        QTest::newRow("two bytes") << QByteArray("Shift_JIS") << u"\u30bd\u30be"_s;
        QTest::newRow("no ASCII") << QByteArray("IBM037") << u"caf\u00e9"_s;
        QTest::newRow("letters in ASCII") << QByteArray("UTF-7") << u"\u0142 <"_s;
    }
    // The first line of the file is in ASCII, as nobody could read it otherwise.
    void encodings() {
        QFETCH(const QByteArray, encoding);
        QFETCH(const QString, name);
        QStringEncoder encoder(encoding);
        if (!encoder.isValid())
            QSKIP("This Qt does not know the encoding.");
        const QString body = QString::fromLatin1(drawing("<g inkscape:groupmode='layer' "
                                                         "inkscape:label='%1'>"
                                                         "<line x2='5' stroke='red'/></g>"))
                                 .arg(name.toHtmlEscaped());
        const Imported result = readSvg("<?xml version='1.0' encoding='" + encoding + "'?>" +
                                        QByteArray(encoder(body)));
        QVERIFY2(!result.error, qPrintable(result.error ? result.error->message : QString()));
        QCOMPARE(result.layers.size(), std::size_t(1));
        QCOMPARE(result.layers.front().name, name);
        QCOMPARE(result.layers.front().objects.size(), std::size_t(1));
    }

    void damagedLine() {
        const Imported result = readSvg("<svg>\n<g>\n<rect x=5/></g></svg>");
        QVERIFY(result.error);
        QVERIFY2(result.error->message.startsWith(u"Line 3 "), qPrintable(result.error->message));
        QVERIFY(result.error->offset);
    }

    void cutShort() {
        const QByteArray file = drawing("<line x2='5' stroke='red'/><line x2='7' stroke='red'/>");
        const Imported result = readSvg(file.first(file.lastIndexOf("<line") + 9));
        QCOMPARE(shapes(result), u": 0,100 L5,100");
        QCOMPARE(notes(result), u"cut_shortx1");
    }

    void limits() {
        const QByteArray three = drawing("<path d='M0 0H1V1z M5 5h1'/><line x2='1' stroke='red'/>");
        const auto errorWith = [&](auto&& change) {
            SvgOptions options;
            change(options);
            const Imported result = readSvg(three, options);
            return result.error ? result.error->code + u' ' +
                                      QString::number(result.error->measured.value_or(-1)) + u'>' +
                                      QString::number(result.error->allowed.value_or(-1))
                                : QString();
        };
        const auto size = three.size();
        QCOMPARE(errorWith([&](SvgOptions& o) { o.mostBytes = size; }), QString());
        QCOMPARE(errorWith([&](SvgOptions& o) { o.mostBytes = size - 1; }),
                 QStringLiteral("limit %1>%2").arg(size).arg(size - 1));
        QCOMPARE(errorWith([](SvgOptions& o) { o.mostNodes = 3; }), QString());
        QCOMPARE(errorWith([](SvgOptions& o) { o.mostNodes = 2; }), u"limit 3>2");
        QCOMPARE(errorWith([](SvgOptions& o) { o.mostObjects = 2; }), QString());
        QCOMPARE(errorWith([](SvgOptions& o) { o.mostObjects = 1; }), u"limit 2>1");
        QCOMPARE(errorWith([](SvgOptions& o) { o.mostSegments = 5; }), QString());
        QCOMPARE(errorWith([](SvgOptions& o) { o.mostSegments = 4; }), u"limit 5>4");
        QCOMPARE(errorWith([](SvgOptions& o) { o.mostWork = 100; }), QString());
        QVERIFY(errorWith([](SvgOptions& o) { o.mostWork = 2; }).startsWith(u"limit "));
    }

    // Each group holds ten copies of the one before: 10^20 texts from a small file.
    void copyBomb() {
        QByteArray groups = "<text id='g0'/>";
        for (int i = 1; i <= 20; ++i) {
            groups += "<g id='g" + QByteArray::number(i) + "'>";
            for (int j = 0; j < 10; ++j)
                groups += "<use href='#g" + QByteArray::number(i - 1) + "'/>";
            groups += "</g>";
        }
        SvgOptions options;
        options.mostWork = 300'000;
        const Imported result =
            readSvg(drawing("<defs>" + groups + "</defs><use href='#g20'/>"), options);
        QVERIFY(result.error);
        QCOMPARE(result.error->code, u"limit");
    }

    // Many rules for each of many elements, and selectors made to try many ways.
    void styleBombs() {
        SvgOptions options;
        options.mostWork = 300'000;
        QByteArray rules;
        for (int i = 0; i < 2000; ++i)
            rules += "path.a" + QByteArray::number(i) + ",x path{fill:red}";
        Imported result = readSvg(drawing("<style>" + rules + "</style>" +
                                          QByteArray("<path d='M0 0H1'/>").repeated(2000)),
                                  options);
        QVERIFY(result.error);
        QCOMPARE(result.error->code, u"limit");

        const QByteArray groups = QByteArray("<g>").repeated(200) + "<path d='M0 0H1'/>" +
                                  QByteArray("</g>").repeated(200);
        result = readSvg(drawing("<style>rect " + QByteArray("g ").repeated(20) +
                                 "path{fill:red}</style>" + groups),
                         options);
        QVERIFY(!result.error);
        QCOMPARE(layers(result), u" #000000 1");
    }

    // What is looked at in vain counts as well.
    void workInVain() {
        SvgOptions options;
        options.mostWork = 300'000;
        const QByteArray sheet =
            "<style>" + QByteArray("rect#p{fill:red}").repeated(1000) + "</style>";
        const auto errorOf = [&](const QByteArray& content) {
            const Imported result = readSvg(drawing(content), options);
            return result.error ? result.error->code : QString();
        };
        const auto paths = [](int count) {
            return QByteArray("<path id='p' d='M0 0H1'/>").repeated(count);
        };
        QCOMPARE(errorOf(sheet + paths(100)), QString());
        QCOMPARE(errorOf(sheet + paths(1000)), u"limit");

        const QByteArray large =
            "<path id='a' display='none' d='M0 0" + QByteArray("H1 H2 ").repeated(50'000) + "'/>";
        const auto copies = [](int count) {
            return QByteArray("<use href='#a'/>").repeated(count);
        };
        QCOMPARE(errorOf(large + copies(10)), QString());
        QCOMPARE(errorOf(large + copies(100)), u"limit");
    }

    void nestedTooDeep() {
        const auto nested = [](int depth) {
            return drawing(QByteArray("<g>").repeated(depth) + "<line x2='1' stroke='red'/>" +
                           QByteArray("</g>").repeated(depth));
        };
        QCOMPARE(shapes(readSvg(nested(254))), u": 0,100 L1,100");
        QCOMPARE(shapes(readSvg(nested(255))), u"error limit");
        // A long row of copies of copies, each in groups of its own.
        QByteArray chain = "<g id='c0'><line x2='1' stroke='red'/></g>";
        for (int i = 1; i <= 1000; ++i)
            chain += "<g id='c" + QByteArray::number(i) + "'><use href='#c" +
                     QByteArray::number(i - 1) + "'/></g>";
        QCOMPARE(shapes(readSvg(drawing("<defs>" + chain + "</defs><use href='#c150'/>"))),
                 u": 0,100 L1,100");
        const Imported result = readSvg(drawing("<defs>" + chain + "</defs><use href='#c1000'/>"));
        QCOMPARE(shapes(result), u"");
        QCOMPARE(result.notes.size(), std::size_t(1));
        QCOMPARE(result.notes.front().code, u"recursive_link");
    }

    // A thousand layers of one name.
    void manyLayers() {
        const Imported result = readSvg(drawing(
            QByteArray("<g inkscape:groupmode='layer' inkscape:label='a'/>").repeated(3000)));
        QCOMPARE(result.layers.size(), std::size_t(3000));
        QCOMPARE(result.layers.back().name, u"a 3000");
    }

    void messages() {
        const Imported result = readSvg(drawing(
            "<use href='#%1%2'/><text/><text/><path display='none'/><path stroke='red'"
            " stroke-dasharray='1' style='marker:url(#a)' clip-path='url(#a)' d='M0 0H5 5 x'/>"));
        QCOMPARE(messagesOf(result),
                 u"1 copy of the element \"%1%2\" was left out, because the file lacks it.\n"
                 "2 \"text\" elements were left out, because this kind is not read.\n"
                 "1 \"path\" element was left out, because it is hidden in the file.\n"
                 "1 \"path\" element is clipped in the file. All of it was read.\n"
                 "1 \"path\" element has a mistake and was read up to there.\n"
                 "1 piece without a length was left out of an object.\n"
                 "1 dashed line was read as a whole one.\n"
                 "1 line has arrow heads or the like, which were left out.");
    }

    // Nothing here may crash, hang or give what a document cannot hold.
    // A damaged file gives no endless report.
    void manyKinds() {
        QByteArray content;
        for (int i = 0; i < 300; ++i)
            content += "<kind" + QByteArray::number(i) + QByteArray(200, 'x') + "/>";
        const Imported result = readSvg(drawing(content));
        QVERIFY(!result.error);
        QCOMPARE(result.notes.size(), std::size_t(201));
        QCOMPARE(result.notes.front().what.size(), 100);
        QCOMPARE(result.notes.back().what, u"other");
        QCOMPARE(result.notes.back().count, 100);
    }

    void altered() {
        const QByteArray good = drawing(
            "<style>.a{fill:red;stroke:rgb(1,2,3)} g>path,#b .c{display:inline}</style>"
            "<defs><g id='g1'><circle cx='5' cy='5' r='3'/><rect id='r' x='1' y='2' width='9' "
            "height='8' rx='2' ry='1' class='a c'/></g><symbol id='s' viewBox='0 0 5 5'>"
            "<ellipse rx='3' ry='2'/></symbol></defs>"
            "<g inkscape:groupmode='layer' inkscape:label='L' transform='rotate(30 1 2) "
            "scale(2 1) skewX(5)'><path style='fill:none;stroke:#123' d='M1 1 L5 5 h3 v2 "
            "c1 2 3 4 5 6 s1 1 2 2 q1 1 2 0 t3 3 a5 3 20 1 0 4 4 A2 2 0 0 1 9 9 z m1 1 l2 2'/>"
            "<use xlink:href='#g1' x='5' y='6' transform='matrix(1 0 .5 1 2 3)'/></g>"
            "<use href='#s' width='20' height='30'/><polygon points='1,2 3,4 5,1'/>"
            "<svg x='1' y='1' width='50%' height='50%' viewBox='0 0 7 9'><polyline "
            "points='1 2 3 4 5 6'/></svg>");
        QVERIFY(!readSvg(good).error);
        // Three quarters of the ellipse in the symbol are outside its view.
        QCOMPARE(notes(readSvg(good)), u"clipped(symbol)x1 coloursx2");
        std::mt19937 random(20261223);
        const auto below = [&](qsizetype n) {
            return static_cast<qsizetype>(random() % static_cast<std::mt19937::result_type>(n));
        };
        const QByteArray interesting = "0123456789-+.eE <>'/#%(){};:,\n\xff";
        const QList<QByteArray> values{"0",      "-1",    "1e308", "-1e308", "1e-320", "1e-7",
                                       "2e9",    "1e155", "nan",   "",       "1",      "7",
                                       "1e-160", "100%",  "#g1",   "#s",     "none"};
        SvgOptions options;
        options.mostWork = 100'000;
        int read = 0;
        for (int round = 0; round < 8000; ++round) {
            QByteArray file = good;
            for (qsizetype i = below(4); i >= 0; --i) {
                const qsizetype at = below(file.size());
                switch (below(9)) {
                case 0:
                    file[at] = interesting[below(interesting.size())];
                    break;
                case 1:
                    file.remove(at, below(20));
                    break;
                case 2: {
                    const QByteArray some = file.mid(below(file.size()), below(60));
                    file.insert(at, some);
                    break;
                }
                default: {
                    // Another value for a number or word, so that the file still reads.
                    qsizetype start = at;
                    while (start < file.size() && !QByteArray("' (,").contains(file[start]))
                        ++start;
                    qsizetype end = ++start;
                    while (end < file.size() && !QByteArray("' ),<>").contains(file[end]))
                        ++end;
                    // Between quotes, or the names of attributes would go.
                    if (end < file.size() && file.first(start).count('\'') % 2 == 1)
                        file.replace(start, end - start, values[below(values.size())]);
                }
                }
                if (file.isEmpty())
                    file = "0";
            }
            const Imported result = readSvg(file, options);
            if (result.error)
                continue;
            ++read;
            for (const ImportedLayer& layer : result.layers) {
                for (const ImportedObject& object : layer.objects) {
                    QVERIFY(!object.contours.empty());
                    for (const geom::Contour& contour : object.contours) {
                        const geom::Bounds box = contour.bounds();
                        QVERIFY(box.min.x >= -doc::kLargestCoordinate);
                        QVERIFY(box.max.y <= doc::kLargestCoordinate);
                        for (const geom::Segment& s : contour.segments()) {
                            const bool curve = s.kind() == geom::Segment::Kind::Cubic;
                            const geom::Vec2 one = curve ? s.control1() : s.start();
                            const geom::Vec2 two = curve ? s.control2() : s.end();
                            for (const geom::Vec2 p : {one, two}) {
                                QVERIFY(std::abs(p.x) <= doc::kLargestCoordinate);
                                QVERIFY(std::abs(p.y) <= doc::kLargestCoordinate);
                            }
                            QVERIFY(geom::distance(s.start(), one) + geom::distance(one, two) +
                                        geom::distance(two, s.end()) >=
                                    0.99e-6);
                        }
                    }
                }
            }
        }
        // Most files are to get past the reader of XML.
        QVERIFY2(read > 3000, qPrintable(QString::number(read)));
    }
};

HOBEL_TEST_MAIN(TestSvg)
#include "tst_svg.moc"
