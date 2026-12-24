// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of what reads WMF files, old Illustrator files and splines through
// points (M6-04, M6-05, M2-13).
#include "io/ai_read.h"
#include "io/dxf_read.h"
#include "io/wmf_read.h"
#include "support/imported_text.h"
#include "support/test_main.h"

#include <QElapsedTimer>
#include <QTest>
#include <QtEndian>

#include <algorithm>
#include <cmath>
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
QByteArray wmf(const QByteArray& orders) {
    return placeable(0, 0, 1000, 1000, 254) + header() + window(100, 100) + orders + kEnd;
}

QByteArray pen(int style, int red, int green, int blue) {
    return order(0x02FA, {style, 0, 0, red | green << 8, blue});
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

const QByteArray kStroke = moveTo(0, 100) + lineTo(5, 100);
const QByteArray kNoPen = pen(5, 0, 0, 0);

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

QByteArray spline(const QByteArray& entity) {
    return section("HEADER", "9=$ACADVER 1=AC1027 9=$INSUNITS 70=4") +
           section("ENTITIES", "0=SPLINE 8=0 " + entity) + groups("0=EOF");
}

const QByteArray kAiHead = "%!PS-Adobe-3.0 EPSF-3.0\n%%Creator: Adobe Illustrator(TM) 5.0\n"
                           "%%EndComments\n%%EndProlog\n%%EndSetup\n";
const QByteArray kAiTail = "\n%%PageTrailer\n%%Trailer\n%%EOF\n";

Imported ai(const QByteArray& drawing) {
    AiOptions options;
    options.millimetresPerUnit = 1.0;
    return readOldAi(kAiHead + drawing + kAiTail, options);
}

QString codes(const Imported& result) {
    QStringList all;
    for (const ImportNote& note : result.notes)
        if (note.code != u"other_units")
            all << note.code;
    all.sort();
    return all.join(u' ');
}

// What must hold for every result, whatever the file was.
QString unsound(const Imported& result) {
    if (result.error)
        return result.layers.empty() && !result.error->message.isEmpty() ? QString()
                                                                         : u"half an error"_s;
    for (const ImportedLayer& layer : result.layers)
        for (const ImportedObject& object : layer.objects) {
            if (object.contours.empty())
                return u"object of nothing"_s;
            for (const geom::Contour& contour : object.contours) {
                const geom::Bounds box = contour.bounds();
                for (const double value : {box.min.x, box.min.y, box.max.x, box.max.y})
                    if (!(std::abs(value) <= 1e9))
                        return u"out of reach"_s;
                if (contour.segments().empty())
                    return u"contour of nothing"_s;
                if (contour.closed() &&
                    contour.segments().back().end() != contour.segments().front().start())
                    return u"closed with a gap"_s;
            }
        }
    return {};
}

} // namespace

class ReviewImportReaders : public QObject {
    Q_OBJECT
private slots:
    // An arc is a line, and a line has no filling.
    void arcsAreNeverFilled() {
        const QByteArray noLine = kNoPen + use(0);
        const Imported part = readWmf(wmf(noLine + order(0x0817, {0, 5, 95, 50, 100, 10, 90, 0})));
        QCOMPARE(shapes(part), u"");
        QCOMPARE(codes(part), u"invisible");
        const Imported whole =
            readWmf(wmf(noLine + order(0x0817, {95, 50, 95, 60, 100, 10, 90, 0})));
        QCOMPARE(shapes(whole), u"");
        QCOMPARE(codes(whole), u"invisible");
    }

    // Corners that are much longer than wide, against the equation of the ellipse.
    void cornersOfAnyShape_data() {
        QTest::addColumn<int>("across");
        QTest::addColumn<int>("up");
        for (const auto& [across, up] :
             {std::pair{10, 1000}, {1000, 10}, {2, 1000}, {1000, 2}, {300, 500}, {1000, 999}})
            QTest::addRow("%d by %d", across, up) << across << up;
    }
    void cornersOfAnyShape() {
        QFETCH(const int, across);
        QFETCH(const int, up);
        // 1000 by 1000 mm in a page of the same size.
        const Imported result = readWmf(placeable(0, 0, 1000, 1000, 1) + header() +
                                        order(0x061C, {up, across, 1000, 1000, 0, 0}) + kEnd);
        QCOMPARE(unsound(result), QString());
        const geom::Contour& contour = result.layers.at(0).objects.at(0).contours.at(0);
        const double a = across * 25.4 / 2.0;
        const double b = up * 25.4 / 2.0;
        const double size = 25400.0;
        double worst = 0.0;
        for (const geom::Segment& s : contour.segments()) {
            if (s.kind() == geom::Segment::Kind::Line)
                continue;
            for (int i = 0; i <= 200; ++i) {
                const geom::Vec2 p = s.pointAt(i / 200.0);
                // From the centre of the corner it belongs to.
                const double x = p.x < size / 2 ? a - p.x : p.x - (size - a);
                const double y = p.y < size / 2 ? b - p.y : p.y - (size - b);
                // The distance to the ellipse, to the first order.
                const double value = (x * x) / (a * a) + (y * y) / (b * b) - 1.0;
                const double slope = 2.0 * std::hypot(x / (a * a), y / (b * b));
                worst = std::max(worst, std::abs(value / slope));
            }
        }
        QVERIFY2(worst <= 2e-3, qPrintable(QString::number(worst)));
    }

    // The order says it has more points than there are, or a size that is far too large.
    void countsThatAreTooLarge() {
        for (const int number : {0x0324, 0x0325, 0x0538})
            for (const int count : {0x7FFF, 0x8000, 0xFFFF}) {
                const Imported result = readWmf(wmf(order(number, {count, 1, 2, 3, 4}) + kStroke));
                QCOMPARE(shapes(result), u"#000000: 0,0 L5,0");
                QCOMPARE(codes(result), u"invalid");
            }
        // All counts of the polygons together are more than 16 or 32 bits.
        std::vector<int> many{3000};
        many.insert(many.end(), 3000, 0xFFFF);
        QCOMPARE(codes(readWmf(wmf(order(0x0538, many) + kStroke))), u"invalid");
        for (const int high : {1, 0x7FFF, 0x8000, 0xFFFF}) {
            const Imported cut = readWmf(wmf(kStroke + words({4, high, 0x0325, 1, 1, 1})));
            QCOMPARE(shapes(cut), u"#000000: 0,0 L5,0");
            QCOMPARE(codes(cut), u"cut_short");
        }
    }

    // Counts of 16 bits, and each of them is a tool that is looked for from the start.
    void manyToolsTakeNoTime() {
        const QByteArray one = pen(0, 1, 2, 3);
        const QByteArray file = wmf(one.repeated(60'000) + use(59'999) + kStroke);
        QElapsedTimer clock;
        clock.start();
        QCOMPARE(shapes(readWmf(file)), u"#010203: 0,0 L5,0");
        QVERIFY2(clock.elapsed() < 5000, qPrintable(QString::number(clock.elapsed())));
    }

    void damagedWmf() {
        const QByteArray whole =
            wmf(kStroke + order(0x0817, {0, 5, 95, 50, 100, 10, 90, 0}) +
                order(0x061C, {8, 4, 100, 20, 90, 0}) + order(0x0418, {100, 20, 90, 0}) +
                order(0x0412, {2, 1, 2, 1}) + order(0x020E, {100, 200}) + order(0x020D, {3, 4}) +
                order(0x0103, {8}) + order(0x0830, {0, 5, 95, 50, 100, 10, 90, 0}) + kStroke);
        std::mt19937 random(20261225);
        const auto below = [&](qsizetype most) {
            return std::uniform_int_distribution<qsizetype>(0, most - 1)(random);
        };
        const std::vector<int> odd{0, 1, -1, 0x7FFF, 0x8000, 2, 0x00FF};
        for (int round = 0; round < 10'000; ++round) {
            QByteArray file = whole;
            for (int i = round % 3; i >= 0; --i)
                file.replace(below(file.size() / 2) * 2, 2,
                             words({odd[std::size_t(below(qsizetype(odd.size())))]}));
            if (round % 5 == 0)
                file.truncate(below(file.size()));
            const QString wrong = unsound(readWmf(file));
            QVERIFY2(wrong.isEmpty(), qPrintable(wrong + u' ' + QString::number(round)));
        }
    }

    // What only shows in one of the holes of a mask shows as a whole all the same.
    void masksOfTwoParts() {
        const QByteArray mask = "q *u 0 0 m 10 0 L 10 10 L 0 10 L h W n "
                                "20 0 m 30 0 L 30 10 L 20 10 L h W n *U ";
        const Imported inside = ai(mask + "1 1 m 9 9 L S 21 1 m 29 9 L S Q");
        QCOMPARE(shapes(inside), u"#000000: 1,1 L9,9; 21,1 L29,9");
        QCOMPARE(codes(inside), u"");
        QCOMPARE(codes(ai(mask + "1 1 m 9 19 L S Q")), u"clipped");
    }

    // The programs that write such files are not all of Adobe, and this is how PostScript
    // writes numbers too.
    void numbersWithExponents() {
        const Imported result = ai("1e1 2.5E1 m 30 40 L S");
        QVERIFY2(shapes(result) == u"#000000: 10,25 L30,40" || codes(result) == u"invalid",
                 qPrintable(shapes(result)));
    }

    // Everything after it is missing, so there has to be a word about it.
    void textWithoutAnEnd() {
        const Imported result = ai("1 2 m 3 4 L S 0 To (a) Tx 5 6 m 7 8 L S");
        QVERIFY2(shapes(result).contains(u"5,6 L7,8") || codes(result).contains(u"cut_short"),
                 qPrintable(shapes(result) + u" / " + codes(result)));
    }

    // All around is still only a line.
    void arcAllAround() {
        const QByteArray around = order(0x0817, {95, 50, 95, 60, 100, 10, 90, 0});
        const QByteArray blue = order(0x02FC, {0, 0, 255, 0});
        const Imported line = readWmf(wmf(pen(0, 255, 0, 0) + blue + use(0) + use(1) + around));
        QCOMPARE(line.layers.size(), std::size_t(1));
        const ImportedObject& object = line.layers[0].objects.at(0);
        QVERIFY(object.contours.at(0).closed());
        QVERIFY(shapes(line).startsWith(u"#ff0000"));
        QVERIFY2(!shapes(line).contains(u"filled"), qPrintable(shapes(line)));
        // A pie and a chord of the same points have an area.
        for (const int number : {0x081A, 0x0830}) {
            const Imported area = readWmf(wmf(kNoPen + blue + use(0) + use(1) +
                                              order(number, {95, 50, 95, 60, 100, 10, 90, 0})));
            QVERIFY2(shapes(area).contains(u"filled"), qPrintable(shapes(area)));
        }
    }

    // From right to left, x is counted from the other side, so the drawing is a mirror image.
    // Nobody has to read it so, but then there has to be a word about it.
    void wmfFromRightToLeft() {
        const Imported result = readWmf(wmf(order(0x0149, {1, 0}) + kStroke));
        QVERIFY2(shapes(result) != u"#000000: 0,0 L5,0" || !codes(result).isEmpty(),
                 qPrintable(shapes(result)));
        QCOMPARE(shapes(readWmf(wmf(order(0x0149, {0, 0}) + kStroke))), u"#000000: 0,0 L5,0");
    }

    // Only the lowest bit turns the drawing, and there is one note however often it is said.
    void wmfLayouts() {
        const auto notesAfter = [](const QByteArray& orders) {
            const Imported result = readWmf(wmf(orders + kStroke));
            return codes(result) + u' ' + shapes(result);
        };
        const QString drawn = u" #000000: 0,0 L5,0"_s;
        for (const int none : {0, 2, 4, 8, 0x10})
            QCOMPARE(notesAfter(order(0x0149, {none, 0})), drawn);
        QCOMPARE(notesAfter(order(0x0149, {9, 0})), u"right_to_left" + drawn);
        // Some writers give one word only.
        QCOMPARE(notesAfter(order(0x0149, {1})), u"right_to_left" + drawn);
        const Imported twice =
            readWmf(wmf(order(0x0149, {1, 0}) + order(0x0149, {1, 0}) + kStroke));
        QCOMPARE(twice.notes.size(), 1);
        QVERIFY(twice.notes.front().message.startsWith(u"The file is drawn"));
    }

    // A mask in a mask, one in several parts and one that is painted too.
    void masksInMasks() {
        const auto box = [](int left, int right) {
            return "%1 0 m %2 0 L %2 10 L %1 10 L h "_ba.replace("%1", QByteArray::number(left))
                .replace("%2", QByteArray::number(right));
        };
        const auto line = [](int left, int right) {
            return QByteArray::number(left) + " 1 m " + QByteArray::number(right) + " 9 L S ";
        };
        const QByteArray two = "*u " + box(5, 8) + "W n " + box(20, 30) + "W n *U ";
        const QByteArray in = "q " + box(0, 10) + "W n q " + two;
        QCOMPARE(codes(ai(in + line(6, 9) + "Q Q")), u"");
        QCOMPARE(codes(ai(in + line(6, 12) + "Q Q")), u"clipped");
        // The outer one alone holds again after the inner one, and none after both.
        QCOMPARE(codes(ai(in + "Q " + line(1, 9) + "Q")), u"");
        QCOMPARE(codes(ai(in + "Q " + line(1, 12) + "Q")), u"clipped");
        QCOMPARE(codes(ai(in + "Q Q " + line(1, 90))), u"");
        // The other way round, with a compound path that is none after it.
        const QByteArray other = "q " + two + "q " + box(0, 10) + "W n ";
        QCOMPARE(codes(ai(other + "*u " + line(6, 7) + line(8, 9) + "*U Q Q")), u"");
        QCOMPARE(codes(ai(other + line(6, 12) + "Q Q")), u"clipped");
        // Its own line does not cut a mask.
        const Imported painted = ai("q *u " + box(0, 10) + "W s " + box(20, 30) + "W s *U Q");
        QCOMPARE(codes(painted), u"");
        QCOMPARE(painted.layers.at(0).objects.at(0).contours.size(), std::size_t(2));
        // Compound in compound.
        QCOMPARE(codes(ai("q *u *u " + box(0, 3) + "W n *U " + box(6, 9) + "W n *U " + line(1, 8))),
                 u"");
    }

    void exponentsOfAnyForm() {
        QCOMPARE(shapes(ai("1E+1 -2.5e-1 m .5e1 5.e0 L S")), u"#000000: 10,-0.25 L5,5");
        QCOMPARE(shapes(ai("+1e0 --2e0 m 3 4e00 L S")), u"#000000: 1,-2 L3,4");
        // Those that only begin like one do not become a word that paints or cuts.
        for (const QByteArray odd : {"1e", "1e+", "1ee1", "1e1e1", "e1", "1e5S", "1e99999"})
            QCOMPARE(unsound(ai("1 2 m " + odd + " 4 L S 5 6 m 7 8 L S")), QString());
    }

    // The word that ends the text can come after a part that is not read.
    void textAroundAPart() {
        const Imported result =
            ai("0 To (a) Tx\n%AI5_BeginRaster\nTO 9 9 m\n%AI5_EndRaster\nTO 5 6 m 7 8 L S");
        QCOMPARE(shapes(result), u"#000000: 5,6 L7,8");
        QVERIFY2(!codes(result).contains(u"cut_short"), qPrintable(codes(result)));
    }

    void damagedAi() {
        const QByteArray whole =
            "%AI5_BeginLayer\n1 1 1 1 0 0 0 79 128 255 Lb\n(Cut) Ln\n"
            "u q 0 0 m 9 0 L 9 9 L h W n Bb 1 (Sun) 0 0 0 9 1 0 0 1 0 0 Bg *u 0 0 m 5 0 L 5 5 L f "
            "1 1 m 1 2 3 4 5 6 C 2 2 3 3 v 4 4 5 5 y s *U 2 BB Q U\n"
            "0 To 1 0 0 1 5 5 0 Tp TP (a) Tx TO\n0 1 1 0 (Red) 0.5 x 7 7 m 8 8 L b\n"
            "LB\n%AI5_EndLayer--\n";
        const std::vector<QByteArray> odd{
            "m",        "*u", "*U",    "Q",   "q",  "W", "s",
            "1 BB",     "Bb", "Lb",    "Ln",  "LB", "(", ")",
            "[",        "]",  "<<",    ">>",  "{",  "%", "99999999999999999999999999",
            "-",        ".",  "1e999", "nan", "To", "*", "\n%AI5_BeginRaster\n",
            "\n%%EOF\n"};
        const QList<QByteArray> parts = whole.split(' ');
        std::mt19937 random(20261225);
        const auto below = [&](qsizetype most) {
            return std::uniform_int_distribution<qsizetype>(0, most - 1)(random);
        };
        for (int round = 0; round < 10'000; ++round) {
            QList<QByteArray> changed = parts;
            for (int i = round % 4; i >= 0; --i) {
                const qsizetype at = below(changed.size());
                const QByteArray& other = odd[std::size_t(below(qsizetype(odd.size())))];
                if (round % 2 == 0)
                    changed[at] = other;
                else
                    changed.insert(at, other);
            }
            const QString wrong = unsound(ai(changed.join(' ')));
            QVERIFY2(wrong.isEmpty(), qPrintable(wrong + u' ' + QString::number(round)));
        }
    }

    // Brackets in each other, a word that does not end and a string that does not end.
    void deepAi() {
        for (const QByteArray& each :
             {QByteArray("[").repeated(200'000), QByteArray("<<").repeated(200'000),
              QByteArray("(").repeated(200'000), QByteArray("x").repeated(200'000),
              QByteArray("[ << ").repeated(100'000),
              QByteArray("\n%AI5_BeginRaster").repeated(9)}) {
            const Imported result = ai("1 2 m 3 4 L S " + each);
            QCOMPARE(unsound(result), QString());
            QVERIFY(shapes(result).startsWith(u"#000000: 1,2 L3,4"));
        }
    }

    // The curve goes through all of them, and through nothing far away.
    void splinesGoThroughTheirPoints_data() {
        QTest::addColumn<QByteArray>("points");
        QTest::addColumn<bool>("isClosed");
        const auto row = [](const char* name, const char* points) {
            QTest::addRow("%s", name) << QByteArray(points) << false;
            QTest::addRow("%s, closed", name) << QByteArray(points) << true;
        };
        row("two", "0,0 5,5");
        row("a square", "0,0 10,0 10,10 0,10");
        row("very unequal steps", "0,0 0.001,0 1000,0 1000,0.001");
        row("nearly the same twice", "0,0 5,5 5,5.000000001 10,0");
        row("there and back", "0,0 10,0 0,0.5 10,1 0,1.5");
        row("far away", "900000000,0 900000010,0 900000010,10");
    }
    void splinesGoThroughTheirPoints() {
        QFETCH(const QByteArray, points);
        QFETCH(const bool, isClosed);
        QByteArray entity = isClosed ? "70=9" : "70=8";
        std::vector<geom::Vec2> wanted;
        for (const QByteArray& each : points.split(' ')) {
            const QList<QByteArray> xy = each.split(',');
            entity += " 11=" + xy[0] + " 21=" + xy[1];
            wanted.push_back({xy[0].toDouble(), xy[1].toDouble()});
        }
        const Imported result = readDxf(spline(entity));
        QCOMPARE(unsound(result), QString());
        QVERIFY2(!result.layers.empty() && !result.layers[0].objects.empty(),
                 qPrintable(notes(result)));
        const geom::Contour& contour = result.layers[0].objects.at(0).contours.at(0);
        QCOMPARE(contour.closed(), isClosed);
        for (const geom::Vec2 p : wanted) {
            double nearest = 1e300;
            for (const geom::Segment& s : contour.segments())
                nearest =
                    std::min({nearest, geom::distance(s.start(), p), geom::distance(s.end(), p)});
            QVERIFY2(nearest < 1e-5, qPrintable(QString::number(nearest)));
        }
        // It turns the same way before and after each point.
        for (std::size_t i = 1; i < contour.segments().size(); ++i) {
            const geom::Segment& before = contour.segments()[i - 1];
            const geom::Segment& after = contour.segments()[i];
            if (before.kind() != geom::Segment::Kind::Cubic ||
                after.kind() != geom::Segment::Kind::Cubic)
                continue;
            const geom::Vec2 in = before.end() - before.control2();
            const geom::Vec2 out = after.control1() - after.start();
            const double sizes = std::hypot(in.x, in.y) * std::hypot(out.x, out.y);
            if (sizes > 1e-6)
                QVERIFY2((in.x * out.x + in.y * out.y) / sizes > 0.999,
                         qPrintable(QString::number((in.x * out.x + in.y * out.y) / sizes)));
        }
    }

    // None of these may be said to be too far away, or come in somewhere else.
    void oddSplines() {
        const Imported tiny = readDxf(spline("70=8 11=0 21=0 11=1e-170 21=0 11=5 21=5 11=9 21=0"));
        QVERIFY2(!codes(tiny).contains(u"too_far"), qPrintable(notes(tiny)));
        const Imported huge = readDxf(spline("70=8 11=0 21=0 11=1e200 21=0 11=5 21=5"));
        QCOMPARE(shapes(huge), u"");
        QCOMPARE(codes(huge), u"too_far");
        QByteArray many = "70=8";
        for (int i = 0; i < 20'000; ++i)
            many += " 11=" + QByteArray::number(i) + " 21=" + QByteArray::number(i % 7);
        QElapsedTimer clock;
        clock.start();
        const Imported result = readDxf(spline(many));
        QVERIFY2(clock.elapsed() < 10'000, qPrintable(QString::number(clock.elapsed())));
        QCOMPARE(result.layers.at(0).objects.at(0).contours.at(0).segments().size(),
                 std::size_t(19'999));
    }
};

HOBEL_TEST_MAIN(ReviewImportReaders)
#include "review_import_readers.moc"
