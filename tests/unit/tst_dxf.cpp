// SPDX-License-Identifier: EUPL-1.2
#include "geom/number.h"
#include "io/code_pages.h"
#include "io/dxf_read.h"
#include "support/test_main.h"

#include <QStringDecoder>
#include <QTest>

#include <cmath>
#include <random>

using namespace hobel;
using namespace hobel::io;
using namespace Qt::StringLiterals;

namespace {

// Groups written as words such as "0=LINE 8=cut 10=0", each two lines of the file. A ~ is
// a space.
QByteArray groups(const QByteArray& words) {
    QByteArray result;
    for (const QByteArray& word : words.simplified().split(' ')) {
        const qsizetype equals = word.indexOf('=');
        QByteArray value = word.sliced(equals + 1);
        value.replace('~', ' ');
        result += word.first(equals) + "\r\n" + value + "\r\n";
    }
    return result;
}

QByteArray section(const QByteArray& name, const QByteArray& words) {
    return groups("0=SECTION 2=" + name) + (words.isEmpty() ? QByteArray() : groups(words)) +
           groups("0=ENDSEC");
}

const QByteArray kMillimetres = "9=$ACADVER 1=AC1027 9=$INSUNITS 70=4";

QByteArray drawing(const QByteArray& entities, const QByteArray& blocks = {},
                   const QByteArray& layers = {}, const QByteArray& header = kMillimetres) {
    return section("HEADER", header) +
           section("TABLES", "0=TABLE 2=LAYER 70=1 " + layers + " 0=ENDTAB") +
           section("BLOCKS", blocks) + section("ENTITIES", entities) + groups("0=EOF");
}

QString number(double value) {
    const double rounded = std::round(value * 1e4) / 1e4;
    return QString::fromStdString(geom::formatNumber(rounded == 0.0 ? 0.0 : rounded));
}

QString point(geom::Vec2 p) {
    return number(p.x) + u',' + number(p.y);
}

// "0,0 L5,0 A(0.5)5,5 C(1,1 2,2)3,3", with a z at the end if it is closed.
QString outline(const geom::Contour& contour) {
    QString result = point(contour.start());
    for (const geom::Segment& s : contour.segments()) {
        switch (s.kind()) {
        case geom::Segment::Kind::Line:
            result += u" L";
            break;
        case geom::Segment::Kind::Arc:
            result += u" A(" + number(s.bulge()) + u')';
            break;
        case geom::Segment::Kind::Cubic:
            result += u" C(" + point(s.control1()) + u' ' + point(s.control2()) + u')';
            break;
        }
        result += point(s.end());
    }
    return contour.closed() ? result + u" z" : result;
}

// All layers with something on them: "name: outline; outline".
QString shapes(const Imported& result) {
    if (result.error)
        return u"error " + result.error->code;
    QStringList layers;
    for (const ImportedLayer& layer : result.layers) {
        QStringList outlines;
        for (const ImportedObject& object : layer.objects)
            for (const geom::Contour& contour : object.contours)
                outlines << outline(contour);
        if (!outlines.isEmpty())
            layers << layer.name + u": " + outlines.join(u"; ");
    }
    return layers.join(u" | ");
}

QString notes(const Imported& result) {
    QStringList words;
    for (const ImportNote& note : result.notes)
        words << note.code + (note.what.isEmpty() ? QString() : u'(' + note.what + u')') + u'x' +
                     QString::number(note.count);
    words.sort();
    return words.join(u' ');
}

} // namespace

class TestDxf : public QObject {
    Q_OBJECT
private slots:
    void objects_data() {
        QTest::addColumn<QByteArray>("entities");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const QByteArray& entities, const char* expected,
                            const char* report = "") {
            QTest::newRow(name) << entities << QString::fromLatin1(expected)
                                << QString::fromLatin1(report);
        };
        row("line", "0=LINE 8=cut 10=1 20=2 11=3.5 21=-4", "cut: 1,2 L3.5,-4");
        row("numbers", "0=LINE 8=0 10=~~+1.0 20=2.e0 11=.5E+1 21=-4~~", "0: 1,2 L5,-4");
        row("line at a height", "0=LINE 8=0 10=0 20=0 30=5 11=1 21=0 31=5", "0: 0,0 L1,0",
            "heightsx1");
        row("line that rises", "0=LINE 8=0 10=0 20=0 30=0 11=1 21=0 31=5", "0: 0,0 L1,0",
            "tiltedx1");
        row("line straight up", "0=LINE 8=0 10=0 20=0 30=0 11=0 21=0 31=5", "", "vanished(LINE)x1");
        row("line without an end", "0=LINE 8=0 10=0 20=0 11=1", "", "invalid(LINE)x1");
        row("line with a word", "0=LINE 8=0 10=zero 20=0 11=1 21=1", "", "invalid(LINE)x1");
        row("line with a decimal comma", "0=LINE 8=0 10=1,5 20=0 11=1 21=1", "", "invalid(LINE)x1");

        row("circle", "0=CIRCLE 8=0 10=5 20=1 40=2", "0: 7,1 A(1)3,1 A(1)7,1 z");
        row("circle from behind", "0=CIRCLE 8=0 10=5 20=1 40=2 210=0 220=0 230=-1",
            "0: -7,1 A(-1)-3,1 A(-1)-7,1 z");
        row("circle without a radius", "0=CIRCLE 8=0 10=5 20=1 40=0", "", "invalid(CIRCLE)x1");
        row("circle with a negative radius", "0=CIRCLE 8=0 10=5 20=1 40=-2", "",
            "invalid(CIRCLE)x1");
        row("circle on its edge", "0=CIRCLE 8=0 10=5 20=1 40=2 210=1 220=0 230=0", "",
            "edge_on(CIRCLE)x1");
        row("circle facing nowhere", "0=CIRCLE 8=0 10=5 20=1 40=2 210=0 220=0 230=0", "",
            "invalid(CIRCLE)x1");

        // The bulge is the tangent of a quarter of the angle.
        row("arc", "0=ARC 8=0 10=0 20=0 40=10 50=0 51=90", "0: 10,0 A(0.4142)0,10");
        row("arc through 0", "0=ARC 8=0 10=0 20=0 40=10 50=270 51=90", "0: 0,-10 A(1)0,10");
        row("arc of 270", "0=ARC 8=0 10=0 20=0 40=10 50=90 51=0",
            "0: 0,10 A(0.6682)-7.0711,-7.0711 A(0.6682)10,0");
        row("arc from behind", "0=ARC 8=0 10=0 20=0 40=10 50=0 51=90 230=-1 210=0 220=0",
            "0: -10,0 A(-0.4142)0,10");
        row("arc all round", "0=ARC 8=0 10=0 20=0 40=10 50=0 51=360",
            "0: 10,0 A(1)-10,0 A(1)10,0 z");
        row("arc nearly all round", "0=ARC 8=0 10=0 20=0 40=10 50=0 51=359.99999",
            "0: 10,0 A(1)-10,0 A(1)10,0 z");

        row("round ellipse", "0=ELLIPSE 8=0 10=1 20=1 11=0 21=3 40=1 41=0 42=6.283185307179586",
            "0: 1,4 A(1)1,-2 A(1)1,4 z");
        row("half of a round ellipse",
            "0=ELLIPSE 8=0 10=0 20=0 11=3 21=0 40=1 41=0"
            " 42=3.141592653589793",
            "0: 3,0 A(1)-3,0");
        row("half of one from behind",
            "0=ELLIPSE 8=0 10=0 20=0 11=3 21=0 40=1 41=0"
            " 42=3.141592653589793 210=0 220=0 230=-1",
            "0: 3,0 A(-1)-3,0");
        row("flat ellipse", "0=ELLIPSE 8=0 10=1 20=1 11=0 21=3 40=0", "", "invalid(ELLIPSE)x1");

        row("light polyline", "0=LWPOLYLINE 8=0 90=3 70=0 10=0 20=0 10=5 20=0 42=1 10=5 20=4",
            "0: 0,0 L5,0 A(1)5,4");
        row("closed", "0=LWPOLYLINE 8=0 90=3 70=1 10=0 20=0 10=5 20=0 10=5 20=4 42=-1",
            "0: 0,0 L5,0 L5,4 A(-1)0,0 z");
        row("closed with its first point again",
            "0=LWPOLYLINE 8=0 90=4 70=1 10=0 20=0 10=5 20=0 10=5 20=4 10=0 20=0",
            "0: 0,0 L5,0 L5,4 L0,0 z");
        row("not closed though it ends where it begins",
            "0=LWPOLYLINE 8=0 90=4 70=0 10=0 20=0 10=5 20=0 10=5 20=4 10=0 20=0",
            "0: 0,0 L5,0 L5,4 L0,0", "open_endsx1");
        row("from behind",
            "0=LWPOLYLINE 8=0 90=2 70=0 38=7 10=0 20=0 42=1 10=5 20=0"
            " 210=0 220=0 230=-1",
            "0: 0,0 A(-1)-5,0", "heightsx1");
        row("width", "0=LWPOLYLINE 8=0 90=2 70=0 43=2 10=0 20=0 10=5 20=0", "0: 0,0 L5,0",
            "widthsx1");
        row("width of one piece", "0=LWPOLYLINE 8=0 90=2 70=0 10=0 20=0 40=0 41=3 10=5 20=0",
            "0: 0,0 L5,0", "widthsx1");
        row("thickness", "0=LWPOLYLINE 8=0 39=18 70=0 10=0 20=0 10=5 20=0", "0: 0,0 L5,0",
            "heightsx1");
        row("x without y", "0=LWPOLYLINE 8=0 70=0 10=0 10=5 20=0", "", "invalid(LWPOLYLINE)x1");
        row("last x without y", "0=LWPOLYLINE 8=0 70=0 10=0 20=0 10=5", "",
            "invalid(LWPOLYLINE)x1");
        // Facing (0.6, 0, 0.8): x runs along y, y along (-0.8, 0, 0.6), and 5 up is 3 across.
        row("tilted and raised",
            "0=LWPOLYLINE 8=0 70=0 38=5 10=0 20=0 10=5 20=0 10=5 20=10 210=3 220=0 230=4",
            "0: 3,0 L3,5 L-5,5", "tiltedx1");
        row("tilted, raised and old",
            "0=POLYLINE 8=0 70=0 10=0 20=0 30=5 0=VERTEX 10=0 20=0 0=VERTEX 10=5 20=0"
            " 0=SEQEND 0=LINE 8=0 10=0 20=0 11=1 21=1",
            "0: 0,0 L5,0; 0,0 L1,1", "heightsx1");
        row("raised across and old",
            "0=POLYLINE 8=0 70=0 10=0 20=0 30=5 210=3 220=0 230=4 0=VERTEX 10=0 20=0"
            " 0=VERTEX 10=5 20=0 0=SEQEND",
            "0: 3,0 L3,5", "heightsx1");
        // Closer to straight up than 1/64 in x and in y the axes are others.
        row("tilted by more than 1/64", "0=LWPOLYLINE 8=0 70=0 10=0 20=0 10=5 20=0 210=0.02 230=1",
            "0: 0,0 L0,5");
        row("tilted by less than 1/64", "0=LWPOLYLINE 8=0 70=0 10=0 20=0 10=5 20=0 210=0.015 230=1",
            "0: 0,0 L4.9994,0", "tiltedx1");
        row("embedded object",
            "0=LWPOLYLINE 8=0 70=0 10=0 20=0 10=5 20=0 101=Embedded~Object 10=9 20=9",
            "0: 0,0 L5,0");
        row("one point", "0=LWPOLYLINE 8=0 70=0 10=0 20=0", "", "vanished(LWPOLYLINE)x1");
        row("no points", "0=LWPOLYLINE 8=0 70=0", "", "invalid(LWPOLYLINE)x1");
        row("tiny pieces",
            "0=LWPOLYLINE 8=0 70=0 10=0 20=0 10=5 20=0 10=5.0000004 20=0 10=5 20=4 10=5 20=4",
            "0: 0,0 L5,0 L5,4", "tiny_piecesx2");
        row("tiny piece at the end of a closed one",
            "0=LWPOLYLINE 8=0 70=1 10=0 20=0 10=5 20=0 10=5 20=4 10=0 20=0.0000004",
            "0: 0,0 L5,0 L5,4 L0,0 z", "tiny_piecesx1");
        // Without the last one, the one before it is shorter than counts.
        row("tiny pieces at the end of a closed one",
            "0=LWPOLYLINE 8=0 70=1 10=0 20=0 10=5 20=0 10=5 20=4 10=0 20=0.0000009"
            " 10=0 20=-0.0000004",
            "0: 0,0 L5,0 L5,4 L0,0 z", "tiny_piecesx2");

        row("old polyline",
            "0=POLYLINE 8=0 66=1 70=1 10=0 20=0 30=0 0=VERTEX 8=0 10=0 20=0 42=1"
            " 0=VERTEX 8=0 10=5 20=0 0=VERTEX 8=0 10=5 20=4 0=SEQEND 0=LINE 8=0 10=0 20=0 11=1 "
            "21=1",
            "0: 0,0 A(1)5,0 L5,4 L0,0 z; 0,0 L1,1");
        row("frame of a smoothed one",
            "0=POLYLINE 8=0 66=1 70=4 0=VERTEX 8=0 10=0 20=9 70=16 0=VERTEX 8=0 10=0 20=0 70=8"
            " 0=VERTEX 8=0 10=5 20=0 70=8 0=SEQEND",
            "0: 0,0 L5,0");
        row("polyline in space",
            "0=POLYLINE 8=0 66=1 70=9 0=VERTEX 10=0 20=0 30=0 70=32 0=VERTEX 10=5 20=0 30=1 70=32"
            " 0=VERTEX 10=5 20=4 30=2 70=32 0=SEQEND",
            "0: 0,0 L5,0 L5,4 L0,0 z", "tiltedx1");
        row("polyline in space with its first point again",
            "0=POLYLINE 8=0 70=9 0=VERTEX 10=0 20=0 0=VERTEX 10=5 20=0 0=VERTEX 10=5 20=4"
            " 0=VERTEX 10=0 20=0 0=SEQEND",
            "0: 0,0 L5,0 L5,4 L0,0 z");
        row("width of an old one",
            "0=POLYLINE 8=0 70=0 40=2 41=2 0=VERTEX 10=0 20=0"
            " 0=VERTEX 10=5 20=0 0=SEQEND",
            "0: 0,0 L5,0", "widthsx1");
        row("mesh", "0=POLYLINE 8=0 66=1 70=64 0=VERTEX 10=0 20=0 0=VERTEX 10=5 20=0 0=SEQEND", "",
            "unsupported(POLYLINE)x1");
        row("bad vertex", "0=POLYLINE 8=0 70=0 0=VERTEX 10=0 0=VERTEX 10=5 20=0 0=SEQEND", "",
            "invalid(POLYLINE)x1");

        row("spline",
            "0=SPLINE 8=0 70=8 71=3 72=8 73=4 40=0 40=0 40=0 40=0 40=1 40=1 40=1 40=1"
            " 10=0 20=0 30=0 10=1 20=5 30=0 10=7 20=6 30=0 10=9 20=1 30=0",
            "0: 0,0 C(1,5 7,6)9,1");
        row("closed spline",
            "0=SPLINE 8=0 70=9 71=3 40=0 40=0 40=0 40=0 40=1 40=1 40=1 40=1"
            " 10=0 20=0 10=1 20=5 10=7 20=6 10=0 20=0.0001",
            "0: 0,0 C(1,5 7,5.9999)0,0 z");
        row("closed spline with a gap",
            "0=SPLINE 8=0 70=1 71=1 40=0 40=0 40=1 40=2 40=2 10=0 20=0 10=5 20=0 10=0 20=1",
            "0: 0,0 L5,0 L0,1");
        row("open spline that ends where it begins",
            "0=SPLINE 8=0 70=8 71=1 40=0 40=0 40=1 40=2 40=2 10=0 20=0 10=1 20=5 10=0 20=0",
            "0: 0,0 L1,5 L0,0", "open_endsx1");
        row("rational spline",
            "0=SPLINE 8=0 70=12 71=2 40=0 40=0 40=0 40=1 40=1 40=1"
            " 41=1 41=0.7071067811865476 41=1 10=10 20=0 10=10 20=10 10=0 20=10",
            "0: 10,0 A(0.4142)0,10");
        row("spline of points to go through", "0=SPLINE 8=0 70=8 71=3 74=2 11=0 21=0 11=5 21=5", "",
            "invalid(SPLINE)x1");

        row("other kinds",
            "0=TEXT 8=0 10=0 20=0 1=Hello 0=HATCH 8=0 0=TEXT 8=0 0=POINT 8=0 10=0 20=0", "",
            "unsupported(HATCH)x1 unsupported(POINT)x1 unsupported(TEXT)x2");
        row("hidden", "0=LINE 8=0 60=1 10=0 20=0 11=1 21=1", "", "hidden(LINE)x1");
        row("on paper", "0=LINE 8=0 67=1 10=0 20=0 11=1 21=1 0=VIEWPORT 8=0 67=1", "",
            "paper_space(LINE)x1");
        row("far away", "0=LINE 8=0 10=0 20=0 11=1e10 21=1", "", "too_far(LINE)x1");
        // The curve itself reaches 9e8 mm, which would do.
        row("control points far away",
            "0=SPLINE 8=0 70=0 71=3 40=0 40=0 40=0 40=0 40=1 40=1 40=1 40=1 10=0 20=0"
            " 10=1.2e9 20=0 10=1.2e9 20=0 10=0 20=1",
            "", "too_far(SPLINE)x1");
        row("too large a number", "0=LINE 8=0 10=0 20=0 11=1e999 21=1", "", "invalid(LINE)x1");
        row("attached data",
            "0=LINE 5=A1 102={ACAD_REACTORS 330=1F 10=99 102=} 8=0 10=1 20=2 11=3 21=4"
            " 1001=APP 1010=77 1020=78",
            "0: 1,2 L3,4");
        row("comments", "999=made_by_hand 0=LINE 999=here 8=0 10=1 20=2 999=and_here 11=3 21=4",
            "0: 1,2 L3,4");
        row("without a layer", "0=LINE 10=1 20=2 11=3 21=4", "0: 1,2 L3,4");
    }
    void objects() {
        QFETCH(const QByteArray, entities);
        const Imported result = readDxf(drawing(entities));
        QTEST(shapes(result), "expected");
        QTEST(notes(result), "report");
        for (const ImportNote& note : result.notes) {
            QVERIFY(!note.message.isEmpty());
            QVERIFY2(!note.message.contains(u'%'), qPrintable(note.message));
        }
    }

    void ellipse() {
        // Half axes of 30 along (0.6, 0.8) and 10 across it, a quarter of the way round.
        const Imported whole = readDxf(drawing(
            "0=ELLIPSE 8=0 10=100 20=0 11=18 21=24 40=0.3333333333333333 41=0 42=6.283185307179586"
            " 0=ELLIPSE 8=0 10=100 20=0 11=18 21=24 40=0.3333333333333333 41=0 "
            "42=1.5707963267948966"));
        QVERIFY(!whole.error && whole.layers.size() == 1 && whole.layers[0].objects.size() == 2);
        QCOMPARE(notes(whole), QString());
        for (const ImportedObject& object : whole.layers[0].objects) {
            for (const geom::Segment& s : object.contours[0].segments()) {
                for (int i = 0; i <= 16; ++i) {
                    const geom::Vec2 p = s.pointAt(i / 16.0) - geom::Vec2{100, 0};
                    const double along = p.x * 0.6 + p.y * 0.8, across = p.y * 0.6 - p.x * 0.8;
                    QVERIFY(std::abs(std::hypot(along / 30, across / 10) - 1) * 10 < 1e-3);
                }
            }
        }
        QVERIFY(whole.layers[0].objects[0].contours[0].closed());
        QVERIFY(std::abs(whole.layers[0].objects[0].contours[0].signedArea() - 942.4778) < 0.1);
        const geom::Contour& quarter = whole.layers[0].objects[1].contours[0];
        QCOMPARE(point(quarter.start()), u"118,24");
        QCOMPARE(point(quarter.end()), u"92,6");
    }

    void inserts_data() {
        QTest::addColumn<QByteArray>("entities");
        QTest::addColumn<QByteArray>("blocks");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const QByteArray& entities, const QByteArray& blocks,
                            const char* expected, const char* report = "") {
            QTest::newRow(name) << entities << blocks << QString::fromLatin1(expected)
                                << QString::fromLatin1(report);
        };
        // From (1, 0) to (3, 0) in the block, whose base point is (1, 0).
        const QByteArray bar = "0=BLOCK 8=0 2=Bar 70=0 10=1 20=0 30=0 3=Bar"
                               " 0=LINE 8=0 10=1 20=0 11=3 21=0 0=ENDBLK 8=0 ";
        row("moved", "0=INSERT 8=cut 2=Bar 10=10 20=20", bar, "cut: 10,20 L12,20");
        row("upper and lower case", "0=INSERT 8=cut 2=BAR 10=10 20=20", bar, "cut: 10,20 L12,20");
        row("turned and scaled", "0=INSERT 8=cut 2=Bar 10=10 20=20 41=2 42=5 50=90", bar,
            "cut: 10,20 L10,24");
        row("array", "0=INSERT 8=0 2=Bar 10=0 20=0 41=2 70=2 71=2 44=10 45=7", bar,
            "0: 0,0 L4,0; 10,0 L14,0; 0,7 L4,7; 10,7 L14,7");
        row("turned array", "0=INSERT 8=0 2=Bar 10=0 20=0 50=90 70=2 71=2 44=10 45=7", bar,
            "0: 0,0 L0,2; 0,10 L0,12; -7,0 L-7,2; -7,10 L-7,12");
        row("no columns", "0=INSERT 8=0 2=Bar 10=0 20=0 70=0 71=0", bar, "0: 0,0 L2,0");
        row("from behind", "0=INSERT 8=0 2=Bar 10=10 20=20 210=0 220=0 230=-1", bar,
            "0: -10,20 L-12,20");
        row("own layer", "0=INSERT 8=cut 2=B 10=0 20=0",
            "0=BLOCK 2=B 10=0 20=0 0=LINE 8=engrave 10=0 20=0 11=1 21=0 0=ENDBLK",
            "engrave: 0,0 L1,0");
        row("two of one name", "0=INSERT 8=0 2=Bar 10=0 20=0",
            bar + "0=BLOCK 2=BAR 10=0 20=0 0=LINE 8=0 10=0 20=0 11=9 21=9 0=ENDBLK", "0: 0,0 L2,0");
        row("mirrored circle", "0=INSERT 8=0 2=B 10=10 20=0 41=-2 42=2",
            "0=BLOCK 2=B 10=0 20=0 0=ARC 8=0 10=0 20=0 40=1 50=0 51=90 0=ENDBLK",
            "0: 8,0 A(-0.4142)10,2");
        row("nested", "0=INSERT 8=cut 2=Outer 10=100 20=0",
            bar + "0=BLOCK 2=Outer 10=0 20=0 0=INSERT 8=0 2=Bar 10=5 20=5 50=90 0=ENDBLK",
            "cut: 105,5 L105,7");
        row("nested before it is known", "0=INSERT 8=cut 2=Outer 10=100 20=0",
            "0=BLOCK 2=Outer 10=0 20=0 0=INSERT 8=0 2=Bar 10=5 20=5 0=ENDBLK " + bar,
            "cut: 105,5 L107,5");
        row("in itself", "0=INSERT 8=0 2=Loop 10=0 20=0",
            "0=BLOCK 2=Loop 10=0 20=0 0=INSERT 8=0 2=loop 10=5 20=5 0=LINE 8=0 10=0 20=0 11=1 21=0"
            " 0=ENDBLK",
            "0: 0,0 L1,0", "recursive_block(loop)x1");
        row("missing", "0=INSERT 8=0 2=Nowhere 10=0 20=0 70=3 71=2", bar, "",
            "missing_block(Nowhere)x6");
        row("other drawing", "0=INSERT 8=0 2=Far 10=0 20=0",
            "0=BLOCK 2=Far 70=4 10=0 20=0 0=ENDBLK", "", "external_block(Far)x1");
        row("flat scale", "0=INSERT 8=0 2=B 10=0 20=0 42=0",
            "0=BLOCK 2=B 10=0 20=0 0=CIRCLE 8=0 10=0 20=0 40=1 0=ENDBLK", "", "edge_on(CIRCLE)x1");
        row("empty and many", "0=INSERT 8=0 2=E 10=0 20=0 70=30000 71=30000",
            "0=BLOCK 2=E 10=0 20=0 0=ENDBLK", "");
        row("page", "0=LINE 8=0 10=0 20=0 11=1 21=1",
            "0=BLOCK 2=*Paper_Space0 10=0 20=0 0=LINE 8=0 10=0 20=0 11=1 21=1 0=ENDBLK",
            "0: 0,0 L1,1", "paper_space(LINE)x1");
        row("polyline in a block", "0=INSERT 8=0 2=P 10=1 20=1",
            "0=BLOCK 2=P 10=0 20=0 0=POLYLINE 8=0 70=0 0=VERTEX 10=0 20=0 0=VERTEX 10=2 20=0 "
            "0=SEQEND"
            " 0=LINE 8=0 10=0 20=0 11=1 21=0 0=ENDBLK",
            "0: 1,1 L3,1; 1,1 L2,1");
    }
    void inserts() {
        QFETCH(const QByteArray, entities);
        QFETCH(const QByteArray, blocks);
        const Imported result = readDxf(drawing(entities, blocks));
        QTEST(shapes(result), "expected");
        QTEST(notes(result), "report");
    }

    // A flat arc of a large radius keeps its height: 1000 m, 0.001 radians.
    void flatArc() {
        const Imported result =
            readDxf(drawing("0=ARC 8=0 10=0 20=-1000000 40=1000000 50=89.97135210243974"
                            " 51=90.02864789756026"));
        QVERIFY(!result.error && result.layers.size() == 1);
        const geom::Segment& s = result.layers[0].objects.at(0).contours.at(0).segments().at(0);
        QCOMPARE(s.kind(), geom::Segment::Kind::Arc);
        QVERIFY(std::abs(s.pointAt(0.5).y) < 1e-6);
        QVERIFY(std::abs(s.start().y + 0.125) < 1e-6);
        QVERIFY(std::abs(s.start().x - 500) < 0.001);
    }

    void layers() {
        const Imported result = readDxf(drawing(
            "0=LINE 8=CUT 10=0 20=0 11=1 21=0 0=LINE 8=new 62=1 10=0 20=0 11=1 21=0"
            " 0=LINE 8=cut 62=256 10=0 20=0 11=1 21=0 0=LINE 8=cut 62=30 10=0 20=0 11=1 21=0"
            " 0=LINE 8=cut 62=1 10=0 20=0 11=1 21=0 0=LINE 8=cut 62=0 10=0 20=0 11=1 21=0"
            " 0=LINE 8=cut 62=1 420=-1 10=0 20=0 11=1 21=0",
            {},
            "0=LAYER 2=0 70=0 62=7 0=LAYER 2=Cut 70=0 62=1 0=LAYER 2=Off 70=0 62=-5"
            " 0=LAYER 2=Frozen 70=1 62=3 0=LAYER 2=Locked 70=4 62=8"
            " 0=LAYER 2=True~colour 70=0 62=1 420=1193046"));
        QStringList found;
        for (const ImportedLayer& layer : result.layers)
            found << QStringLiteral("%1 %2,%3,%4 %5%6 %7")
                         .arg(layer.name)
                         .arg(layer.colour.red)
                         .arg(layer.colour.green)
                         .arg(layer.colour.blue)
                         .arg(layer.visible ? u'v' : u'-')
                         .arg(layer.locked ? u'l' : u'-')
                         .arg(layer.objects.size());
        QCOMPARE(found,
                 (QStringList{u"0 0,0,0 v- 0"_s, u"Cut 255,0,0 v- 6"_s, u"Off 0,0,255 -- 0"_s,
                              u"Frozen 0,255,0 -- 0"_s, u"Locked 128,128,128 vl 0"_s,
                              u"True colour 18,52,86 v- 0"_s, u"new 0,0,0 v- 1"_s}));
        QCOMPARE(notes(result), u"coloursx2");
    }

    void colours_data() {
        QTest::addColumn<int>("index");
        QTest::addColumn<int>("rgb");
        // Some of the well-known table.
        const std::pair<int, int> known[] = {
            {10, 0xff0000},  {11, 0xff7f7f},  {12, 0xa50000},  {20, 0xff3f00},
            {30, 0xff7f00},  {40, 0xffbf00},  {50, 0xffff00},  {70, 0x7fff00},
            {90, 0x00ff00},  {130, 0x00ffff}, {140, 0x00bfff}, {170, 0x0000ff},
            {210, 0xff00ff}, {240, 0xff003f}, {250, 0x333333}, {255, 0xffffff}};
        for (const auto& [index, rgb] : known)
            QTest::addRow("%d", index) << index << rgb;
    }
    void colours() {
        QFETCH(const int, index);
        QFETCH(const int, rgb);
        const Imported result =
            readDxf(drawing({"0=LINE 8=a 10=0 20=0 11=1 21=0"}, {},
                            "0=LAYER 2=a 70=0 62=" + QByteArray::number(index)));
        QVERIFY(!result.error && result.layers.size() == 1);
        const doc::Colour c = result.layers[0].colour;
        QCOMPARE((c.red << 16) + (c.green << 8) + c.blue, rgb);
    }

    void units_data() {
        QTest::addColumn<QByteArray>("header");
        QTest::addColumn<double>("given");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const QByteArray& header, double given,
                            const char* expected, const char* report = "") {
            QTest::newRow(name) << header << given << QString::fromLatin1(expected)
                                << QString::fromLatin1(report);
        };
        row("inches", "9=$INSUNITS 70=1", 0, "0: 0,0 L25.4,50.8");
        row("feet", "9=$INSUNITS 70=2", 0, "0: 0,0 L304.8,609.6");
        row("millimetres", "9=$INSUNITS 70=~~~~4", 0, "0: 0,0 L1,2");
        row("centimetres", "9=$INSUNITS 70=5", 0, "0: 0,0 L10,20");
        row("metres", "9=$INSUNITS 70=6", 0, "0: 0,0 L1000,2000");
        row("survey feet", "9=$INSUNITS 70=21", 0, "0: 0,0 L304.8006,609.6012");
        row("none", "9=$INSUNITS 70=0", 0, "error unknown_units");
        row("not said", "9=$ACADVER 1=AC1009", 0, "error unknown_units");
        row("only the system", "9=$MEASUREMENT 70=1", 0, "error unknown_units");
        row("light years", "9=$INSUNITS 70=19", 0, "error unknown_units");
        row("given", "9=$INSUNITS 70=0", 2, "0: 0,0 L2,4");
        row("the same given", "9=$INSUNITS 70=1", 25.4, "0: 0,0 L25.4,50.8");
        row("others given", "9=$INSUNITS 70=1", 1, "0: 0,0 L1,2", "other_units(inches)x1");
    }
    void units() {
        QFETCH(const QByteArray, header);
        QFETCH(const double, given);
        DxfOptions options;
        if (given > 0)
            options.millimetresPerUnit = given;
        const Imported result =
            readDxf(drawing("0=LINE 8=0 10=0 20=0 11=1 21=2", {}, {}, header), options);
        QTEST(shapes(result), "expected");
        QTEST(notes(result), "report");
        if (result.error) {
            QCOMPARE(result.bounds.width(), 1.0);
            QCOMPARE(result.bounds.height(), 2.0);
            QVERIFY(result.error->message.contains(u"1 by 2"));
        }
    }

    void sizesAreForPeople() {
        const Imported result = readDxf(
            drawing("0=LINE 8=0 10=0.1 20=0 11=0.4 21=12345.678901", {}, {}, "9=$INSUNITS 70=0"));
        QVERIFY(result.error);
        QVERIFY2(result.error->message.contains(u"is 0.3 by 12345.7 of"),
                 qPrintable(result.error->message));
    }

    void emptyNeedsNoUnits() {
        const Imported result = readDxf(drawing("0=TEXT 8=0 1=x", {}, {}, "9=$ACADVER 1=AC1009"));
        QVERIFY(!result.error);
        QCOMPARE(notes(result), u"unsupported(TEXT)x1");
    }

    void orderOfSections() {
        const Imported result = readDxf(
            section("ENTITIES", "0=INSERT 8=0 2=B 10=0 20=0") +
            section("BLOCKS", "0=BLOCK 2=B 10=0 20=0 0=LINE 8=0 10=0 20=0 11=1 21=0 0=ENDBLK") +
            section("HEADER", "9=$INSUNITS 70=5") + groups("0=EOF"));
        QCOMPARE(shapes(result), u"0: 0,0 L10,0");
    }

    void lineEnds() {
        QByteArray file = drawing("0=LINE 8=0 10=0 20=0 11=1 21=2");
        const auto with = [&](const char* end) {
            QByteArray other = file;
            other.replace("\r\n", end);
            return shapes(readDxf(other));
        };
        QCOMPARE(with("\r\n"), u"0: 0,0 L1,2");
        QCOMPARE(with("\n"), u"0: 0,0 L1,2");
        QCOMPARE(with("\r"), u"0: 0,0 L1,2");
        QCOMPARE(shapes(readDxf("\xef\xbb\xbf" + file)), u"0: 0,0 L1,2");
        QCOMPARE(shapes(readDxf(file + "\r\n\r\n  \r\n")), u"0: 0,0 L1,2");
    }

    void names_data() {
        QTest::addColumn<QByteArray>("header");
        QTest::addColumn<QByteArray>("raw");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("report");
        const auto row = [](const char* name, const char* header, const char* raw,
                            const char16_t* expected, const char* report = "") {
            QTest::newRow(name) << QByteArray(header) << QByteArray(raw)
                                << QString::fromUtf16(expected) << QString::fromLatin1(report);
        };
        row("Baltic", "9=$ACADVER 1=AC1015 9=$DWGCODEPAGE 3=ANSI_1257", "Gr\xe0\xfeinys",
            u"Gr\u0105\u017einys");
        row("Cyrillic", "9=$ACADVER 1=AC1015 9=$DWGCODEPAGE 3=ANSI_1251", "\xd0\xe5\xe7",
            u"\u0420\u0435\u0437");
        row("DOS", "9=$ACADVER 1=AC1009 9=$DWGCODEPAGE 3=dos850", "\x9b", u"\u00f8");
        row("new", "9=$ACADVER 1=AC1021 9=$DWGCODEPAGE 3=ANSI_1252", "Gr\xc4\x85\xc5\xbeinys",
            u"Gr\u0105\u017einys");
        row("UTF-8 in an old one", "9=$ACADVER 1=AC1015 9=$DWGCODEPAGE 3=ANSI_1252",
            "Gr\xc4\x85\xc5\xbeinys", u"Gr\u0105\u017einys");
        row("escaped", "9=$ACADVER 1=AC1015", "Gr\\U+0105\\U+017Einys", u"Gr\u0105\u017einys");
        row("a caret", "9=$ACADVER 1=AC1015", "a^~b", u"a^b");
        row("control letters", "9=$ACADVER 1=AC1015",
            "a\x01"
            "b\x7f",
            u"a b");
        row("unknown page", "9=$ACADVER 1=AC1015 9=$DWGCODEPAGE 3=ANSI_9999", "\xe0", u"\u00e0",
            "code_page(ansi_9999)x1");
    }
    void names() {
        QFETCH(const QByteArray, header);
        QFETCH(const QByteArray, raw);
        const Imported result = readDxf(drawing("0=LINE 8=" + raw + " 10=0 20=0 11=1 21=0", {}, {},
                                                header + " 9=$INSUNITS 70=4"));
        QVERIFY(!result.error && result.layers.size() == 1);
        QTEST(result.layers[0].name, "expected");
        QTEST(notes(result), "report");
    }

    void widePage() {
        // These two bytes are one letter in UTF-8, but in this page they are two.
        const Imported result =
            readDxf(drawing("0=LINE 8=\xc3\xa9 10=0 20=0 11=1 21=0", {}, {},
                            "9=$ACADVER 1=AC1015 9=$DWGCODEPAGE 3=ANSI_932 9=$INSUNITS 70=4"));
        QVERIFY(!result.error && result.layers.size() == 1);
        // Qt need not know the page.
        const bool known = QStringDecoder("Shift_JIS").isValid();
        QCOMPARE(result.layers[0].name, known ? u"\uff83\uff69"_s : u"\u00c3\u00a9"_s);
        QCOMPARE(notes(result), known ? QString() : u"code_page(ansi_932)x1"_s);
    }

    void blankEnd() {
        const QByteArray whole = drawing("0=LINE 8=0 10=0 20=0 11=1 21=0");
        for (const char* end : {"", "\r\n", "\r\n\r\n", "\r\n\r\n\r\n", " \n \n\n\n\n"}) {
            const Imported result = readDxf(whole + end);
            QVERIFY(!result.error);
            QCOMPARE(notes(result), QString());
            // Without the group that ends the file.
            const Imported cut = readDxf(whole.first(whole.lastIndexOf("0\r\nEOF")) + end);
            QVERIFY(!cut.error);
            QCOMPARE(shapes(cut), u"0: 0,0 L1,0");
            QCOMPARE(notes(cut), u"cut_shortx1");
        }
    }

    void codePages() {
        QCOMPARE(decodedFromPage("a\x80", 1252), QStringLiteral(u"a\u20ac"));
        QCOMPARE(decodedFromPage("\xb9", 1250), QStringLiteral(u"\u0105"));
        QCOMPARE(decodedFromPage("\xe1", 1253), QStringLiteral(u"\u03b1"));
        QCOMPARE(decodedFromPage("\xfe", 1254), QStringLiteral(u"\u015f"));
        QCOMPARE(decodedFromPage("\xe0", 1255), QStringLiteral(u"\u05d0"));
        QCOMPARE(decodedFromPage("\xc7", 1256), QStringLiteral(u"\u0627"));
        QCOMPARE(decodedFromPage("\xf0", 1258), QStringLiteral(u"\u0111"));
        QCOMPARE(decodedFromPage("\xa1", 874), QStringLiteral(u"\u0e01"));
        QCOMPARE(decodedFromPage("\x81", 437), QStringLiteral(u"\u00fc"));
        QCOMPARE(decodedFromPage("\xa5", 852), QStringLiteral(u"\u0105"));
        QCOMPARE(decodedFromPage("\x80", 866), QStringLiteral(u"\u0410"));
        QCOMPARE(decodedFromPage("\x81", 1252), QStringLiteral(u"\ufffd"));
        QVERIFY(!decodedFromPage("a", 1));
    }

    void refused_data() {
        QTest::addColumn<QByteArray>("file");
        QTest::addColumn<QString>("code");
        QTest::addColumn<int>("offset");
        const auto row = [](const char* name, const QByteArray& file, const char* code,
                            int offset = -1) {
            QTest::newRow(name) << file << QString::fromLatin1(code) << offset;
        };
        row("empty", "", "not_dxf");
        row("other text", "%PDF-1.7\nsomething\n", "not_dxf");
        row("numbers", "1\n2\n3\n4\n", "not_dxf");
        row("DWG", QByteArray("AC1027\0\0\0\0", 10), "not_dxf");
        row("binary", QByteArray("AutoCAD Binary DXF\r\n\x1a\0", 22), "unsupported");
        // Seven groups of two lines come first.
        const QByteArray good = groups("0=SECTION 2=ENTITIES 0=LINE 8=0 10=0 20=0 11=1");
        row("no code", good + "twenty-one\r\n1\r\n" + groups("0=ENDSEC 0=EOF"), "damaged",
            static_cast<int>(good.size()));
        row("half a code", good + "21.5\r\n1\r\n" + groups("0=ENDSEC 0=EOF"), "damaged",
            static_cast<int>(good.size()));
    }
    void refused() {
        QFETCH(const QByteArray, file);
        QFETCH(const int, offset);
        const Imported result = readDxf(file);
        QVERIFY(result.error);
        QTEST(result.error->code, "code");
        QCOMPARE(result.error->offset.value_or(-1), offset);
        QVERIFY(!result.error->message.isEmpty());
        QVERIFY(result.layers.empty());
        if (result.error->code == u"damaged")
            QVERIFY2(result.error->message.contains(u"Line 15 "),
                     qPrintable(result.error->message));
    }

    void cutShort() {
        const QByteArray file = drawing("0=LINE 8=0 10=0 20=0 11=1 21=2 0=LINE 8=0 10=5 20=5 11=6");
        const qsizetype end = file.indexOf("ENDSEC", file.indexOf("ENTITIES"));
        const Imported result = readDxf(file.first(end));
        QCOMPARE(shapes(result), u"0: 0,0 L1,2");
        QCOMPARE(notes(result), u"cut_shortx1 invalid(LINE)x1");
    }

    void limits() {
        const QByteArray three = drawing("0=LWPOLYLINE 8=0 70=1 10=0 20=0 10=5 20=0 10=5 20=4"
                                         " 0=LINE 8=0 10=0 20=0 11=1 21=0");
        const auto errorWith = [&](auto&& change) {
            DxfOptions options;
            change(options);
            const Imported result = readDxf(three, options);
            if (result.error && !result.layers.empty())
                return u"layers after an error"_s;
            return result.error ? result.error->code + u' ' +
                                      QString::number(result.error->measured.value_or(-1)) + u'>' +
                                      QString::number(result.error->allowed.value_or(-1))
                                : QString();
        };
        const auto size = three.size();
        QCOMPARE(errorWith([&](DxfOptions& o) { o.mostBytes = size; }), QString());
        QCOMPARE(errorWith([&](DxfOptions& o) { o.mostBytes = size - 1; }),
                 QStringLiteral("limit %1>%2").arg(size).arg(size - 1));
        QCOMPARE(errorWith([](DxfOptions& o) { o.mostObjects = 2; }), QString());
        QCOMPARE(errorWith([](DxfOptions& o) { o.mostObjects = 1; }), u"limit 2>1");
        QCOMPARE(errorWith([](DxfOptions& o) { o.mostSegments = 4; }), QString());
        QCOMPARE(errorWith([](DxfOptions& o) { o.mostSegments = 3; }), u"limit 4>3");
        QCOMPARE(errorWith([](DxfOptions& o) { o.mostWork = 15; }), QString());
        QCOMPARE(errorWith([](DxfOptions& o) { o.mostWork = 14; }), u"limit 15>14");
    }

    // Each block holds ten copies of the one before: 10^20 lines from a small file.
    void blockBomb() {
        QByteArray blocks = "0=BLOCK 2=b0 10=0 20=0 0=TEXT 8=0 0=ENDBLK";
        for (int i = 1; i <= 20; ++i)
            blocks += " 0=BLOCK 2=b" + QByteArray::number(i) + " 10=0 20=0 0=INSERT 8=0 2=b" +
                      QByteArray::number(i - 1) + " 10=0 20=0 70=10 44=1 0=ENDBLK";
        DxfOptions options;
        options.mostWork = 1'000'000;
        const Imported result = readDxf(drawing("0=INSERT 8=0 2=b20 10=0 20=0", blocks), options);
        QVERIFY(result.error);
        QCOMPARE(result.error->code, u"limit");
    }

    void nestedTooDeep() {
        QByteArray blocks = "0=BLOCK 2=b0 10=0 20=0 0=LINE 8=0 10=0 20=0 11=1 21=0 0=ENDBLK";
        for (int i = 1; i <= 40; ++i)
            blocks += " 0=BLOCK 2=b" + QByteArray::number(i) + " 10=0 20=0 0=INSERT 8=0 2=b" +
                      QByteArray::number(i - 1) + " 10=1 20=0 0=ENDBLK";
        const Imported result =
            readDxf(drawing("0=INSERT 8=0 2=b31 10=0 20=0 0=INSERT 8=0 2=b32 10=0 20=0", blocks));
        QCOMPARE(shapes(result), u"0: 31,0 L32,0");
        QCOMPARE(notes(result), u"recursive_block(b0)x1");
    }

    void manyKindsOfNotes() {
        QByteArray entities;
        for (int i = 0; i < 1000; ++i)
            entities += " 0=KIND" + QByteArray::number(i) + " 8=0";
        const Imported result = readDxf(drawing(entities));
        QCOMPARE(result.notes.size(), std::size_t(201));
        qint64 all = 0;
        for (const ImportNote& note : result.notes)
            all += note.count;
        QCOMPARE(all, 1000);
        QCOMPARE(result.notes.back().what, u"other");
    }

    void messages() {
        const Imported result =
            readDxf(drawing("0=INSERT 8=0 2=%1%2 10=0 20=0 0=TEXT 8=0 0=TEXT 8=0 0=HATCH 8=0"));
        QStringList found;
        for (const ImportNote& note : result.notes)
            found << note.message;
        QCOMPARE(
            found,
            (QStringList{u"1 copy of the block \"%1%2\" was left out, because the file lacks it."_s,
                         u"2 TEXT objects were left out, because this kind is not read."_s,
                         u"1 HATCH object was left out, because this kind is not read."_s}));
    }

    // Nothing here may crash, hang or give what a document cannot hold.
    void altered() {
        const QByteArray good = drawing(
            "0=LINE 8=a 10=0 20=0 11=1 21=2 0=ARC 8=b 10=0 20=0 40=10 50=10 51=90"
            " 0=ELLIPSE 8=a 10=1 20=1 11=0 21=3 40=0.5 41=0 42=5"
            " 0=LWPOLYLINE 8=0 70=1 10=0 20=0 42=0.5 10=5 20=0 10=5 20=4"
            " 0=SPLINE 8=0 70=12 71=2 40=0 40=0 40=0 40=1 40=1 40=1 41=1 41=0.7 41=1"
            " 10=10 20=0 10=10 20=10 10=0 20=10 0=INSERT 8=c 2=B 10=1 20=2 41=2 50=30 70=3 44=5"
            " 0=POLYLINE 8=0 70=1 0=VERTEX 10=0 20=0 42=1 0=VERTEX 10=5 20=0 0=SEQEND",
            "0=BLOCK 2=B 10=0 20=0 0=CIRCLE 8=0 10=0 20=0 40=3 210=0.1 220=0 230=1 0=ENDBLK",
            "0=LAYER 2=a 70=0 62=3");
        QVERIFY(!readDxf(good).error);
        std::mt19937 random(20261223);
        const auto below = [&](qsizetype n) {
            return static_cast<qsizetype>(random() % static_cast<std::mt19937::result_type>(n));
        };
        const QByteArray interesting = "0123456789-+.eE\r\n \xff";
        const QList<QByteArray> values{"0",      "-1",         "1e308",       "-1e308",
                                       "1e-320", "2147483647", "-2147483648", "nan",
                                       "inf",    "",           "1",           "7"};
        DxfOptions options;
        options.mostWork = 100'000;
        for (int round = 0; round < 6000; ++round) {
            QByteArray file = good;
            for (qsizetype i = below(4); i >= 0; --i) {
                const qsizetype at = below(file.size());
                switch (below(5)) {
                case 0:
                    file[at] = interesting[below(interesting.size())];
                    break;
                case 1:
                    file.remove(at, below(20));
                    break;
                case 2:
                    file.insert(at, file.mid(below(file.size()), below(60)));
                    break;
                default: {
                    // Another value for a whole line, so that the file still reads.
                    const qsizetype start = file.indexOf('\n', at) + 1;
                    const qsizetype end = file.indexOf('\r', start);
                    if (start > 0 && end > start)
                        file.replace(start, end - start, values[below(values.size())]);
                }
                }
                if (file.isEmpty())
                    file = "0";
            }
            const Imported result = readDxf(file, options);
            if (result.error)
                continue;
            for (const ImportedLayer& layer : result.layers) {
                for (const ImportedObject& object : layer.objects) {
                    for (const geom::Contour& contour : object.contours) {
                        const geom::Bounds box = contour.bounds();
                        QVERIFY(box.min.x >= -doc::kLargestCoordinate);
                        QVERIFY(box.max.y <= doc::kLargestCoordinate);
                        QVERIFY(contour.length() > 0);
                        for (const geom::Segment& s : contour.segments())
                            QVERIFY(s.length() >= 0.99e-6);
                    }
                }
            }
        }
    }
};

HOBEL_TEST_MAIN(TestDxf)
#include "tst_dxf.moc"
