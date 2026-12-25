// SPDX-License-Identifier: EUPL-1.2
// Drawings of Illustrator up to version 8. No real file is at hand, so these are written after
// what is generally known of the format.
#include "io/ai_read.h"
#include "support/imported_text.h"
#include "support/test_main.h"

#include <QTest>

using namespace hobel;
using namespace hobel::io;
using hobel::test::notes;
using hobel::test::shapes;
using namespace Qt::StringLiterals;

namespace {

const QByteArray kHead = "%!PS-Adobe-3.0 EPSF-3.0\n"
                         "%%Creator: Adobe Illustrator(TM) 5.0\n"
                         "%%BoundingBox: 0 0 100 100\n"
                         "%AI5_FileFormat 1.2\n"
                         "%%EndComments\n"
                         "%%BeginProlog\n"
                         "%%IncludeResource: procset Adobe_level2_AI5 1.0 0\n"
                         "%%EndProlog\n"
                         "%%BeginSetup\n"
                         "Adobe_level2_AI5 /initialize get exec\n"
                         "%AI3_BeginPattern: (Dots)\n"
                         "(Dots) 0 0 10 10 [\n"
                         "0 0 m 10 10 L S\n"
                         "] E\n"
                         "%AI3_EndPattern\n"
                         "%%EndSetup\n";
const QByteArray kTail = "%%PageTrailer\ngsave annotatepage grestore showpage\n%%Trailer\n"
                         "0 0 m 9 9 L S\n%%EOF\n";

QByteArray file(const QByteArray& drawing) {
    return kHead + drawing + "\n" + kTail;
}

// In points, so that the numbers are those of the file.
Imported inPoints(const QByteArray& bytes, bool byColour = false) {
    AiOptions options;
    options.millimetresPerUnit = 1.0;
    options.layersByColour = byColour;
    return readOldAi(bytes, options);
}

QString otherNotes(const Imported& result) {
    QStringList all = notes(result).split(u' ');
    all.removeAll(u"other_units(points"_s);
    all.removeAll(u"(1/72"_s);
    all.removeAll(u"in))x1"_s);
    return all.join(u' ');
}

QString colourName(const doc::Colour& c) {
    return u"#%1%2%3"_s.arg(c.red, 2, 16, QChar(u'0'))
        .arg(c.green, 2, 16, QChar(u'0'))
        .arg(c.blue, 2, 16, QChar(u'0'));
}

QByteArray layer(const QByteArray& flags, const QByteArray& name, const QByteArray& content) {
    return "%AI5_BeginLayer\n" + flags + " 0 0 0 79 128 255 Lb\n(" + name + ") Ln\n" + content +
           "\nLB\n%AI5_EndLayer--\n";
}

} // namespace

class TestAi : public QObject {
    Q_OBJECT

private slots:
    void paths_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("noted");
        const auto row = [](const char* name, const QByteArray& drawing, const QString& expected,
                            const QString& noted = {}) {
            QTest::newRow(name) << drawing << expected << noted;
        };
        const QString black = u"#000000: "_s;
        const QString filled = u"#000000 filled: "_s;

        row("line", "1 2 m 3 4 L S", black + u"1,2 L3,4"_s);
        row("smooth corner", "1 2 m 3 4 l 5 4 L S", black + u"1,2 L3,4 L5,4"_s);
        row("curve", "0 0 m 1 1 2 1 3 0 C S", black + u"0,0 C(1,1 2,1)3,0"_s);
        row("smooth curve", "0 0 m 1 1 2 1 3 0 c S", black + u"0,0 C(1,1 2,1)3,0"_s);
        row("curve without a handle at its start", "0 0 m 2 1 3 0 V S",
            black + u"0,0 C(0,0 2,1)3,0"_s);
        row("the same, smooth", "0 0 m 2 1 3 0 v S", black + u"0,0 C(0,0 2,1)3,0"_s);
        row("curve without a handle at its end", "0 0 m 1 1 3 0 Y S",
            black + u"0,0 C(1,1 3,0)3,0"_s);
        row("the same end, smooth", "0 0 m 1 1 3 0 y S", black + u"0,0 C(1,1 3,0)3,0"_s);

        const QByteArray corner = "0 0 m 5 0 L 5 5 L ";
        row("line, open", corner + "S", black + u"0,0 L5,0 L5,5"_s);
        row("line, closed", corner + "s", black + u"0,0 L5,0 L5,5 L0,0 z"_s);
        row("filled, open", corner + "F", filled + u"0,0 L5,0 L5,5"_s);
        row("filled, closed", corner + "f", filled + u"0,0 L5,0 L5,5 L0,0 z"_s);
        row("both, open", corner + "B", black + u"0,0 L5,0 L5,5"_s);
        row("both, closed", corner + "b", black + u"0,0 L5,0 L5,5 L0,0 z"_s);
        row("neither, open", corner + "N", {}, u"invisiblex1"_s);
        row("neither, closed", corner + "n", {}, u"invisiblex1"_s);
        row("closed and back at its start", corner + "0 0 L s", black + u"0,0 L5,0 L5,5 L0,0 z"_s);
        row("open and back at its start", corner + "0 0 L S", black + u"0,0 L5,0 L5,5 L0,0"_s,
            u"open_endsx1"_s);
        row("only a point", "1 1 m s", {}, u"vanished(path)x1"_s);
        row("painted without a path", "S f 1 2 m 3 4 L S", black + u"1,2 L3,4"_s);

        row("groups", "u u 0 0 m 5 0 L S U 0 1 m 5 1 L S U", black + u"0,0 L5,0; 0,1 L5,1"_s);
        row("guide", corner + "(N) * 1 2 m 3 4 L S", black + u"1,2 L3,4"_s, u"guidesx1"_s);
        row("guide without a path", "(N) * 1 2 m 3 4 L S", black + u"1,2 L3,4"_s);
        row("damaged guide", "5 5 L (N) * 1 2 m 3 4 L S", black + u"1,2 L3,4"_s);
        row("words nobody knows", "0 A 0 R 0 J 1 w 10 M 0 i /a (b) 7 zz 1 2 m 0 Ap 3 4 L S",
            black + u"1,2 L3,4"_s);
        row("dashed", "[3 2] 0 d 1 2 m 3 4 L S", black + u"1,2 L3,4"_s, u"dashedx1"_s);
        row("dashed in one step", "[3] 0 d 1 2 m 3 4 L S", black + u"1,2 L3,4"_s, u"dashedx1"_s);
        row("not dashed any more", "[3 2] 0 d [] 0 d 1 2 m 3 4 L S", black + u"1,2 L3,4"_s);
        row("dashed line of a filled path", "[3 2] 0 d " + corner + "f",
            filled + u"0,0 L5,0 L5,5 L0,0 z"_s);

        row("value missing", "0 0 m 5 L S 1 2 m 3 4 L S", black + u"1,2 L3,4"_s,
            u"invalid(path)x1"_s);
        row("value is none", "0 0 m (a) 5 L S 1 2 m 3 4 L S", black + u"1,2 L3,4"_s,
            u"invalid(path)x1"_s);
        row("no start", "5 5 L 6 6 L S 1 2 m 3 4 L S", black + u"1,2 L3,4"_s, u"invalid(path)x1"_s);
        row("too far away", "0 0 m 2000000000 0 L S", {}, u"too_far(path)x1"_s);
        row("more values than needed", "9 9 9 1 2 m 8 8 8 3 4 L S", black + u"1,2 L3,4"_s);
        row("very many values", QByteArray("9 ").repeated(100) + "1 2 m 3 4 L S",
            black + u"1,2 L3,4"_s);
    }
    void paths() {
        QFETCH(const QByteArray, drawing);
        const Imported result = inPoints(file(drawing));
        QTEST(shapes(result), "expected");
        QTEST(otherNotes(result), "noted");
    }

    void compoundPaths() {
        const QByteArray outer = "0 0 m 9 0 L 9 9 L ";
        const QByteArray inner = "4 1 m 8 1 L 8 5 L ";
        const auto objects = [](const Imported& result) {
            QStringList all;
            for (const ImportedLayer& layer : result.layers)
                for (const ImportedObject& object : layer.objects)
                    all << layer.name + u' ' + QString::number(object.contours.size());
            return all.join(u", ");
        };
        const auto apart = inPoints(file(outer + "f " + inner + "f"));
        QCOMPARE(objects(apart), u"#000000 filled 1, #000000 filled 1");
        const auto result = inPoints(file("*u " + outer + "f " + inner + "f *U " + outer + "s"));
        QCOMPARE(objects(result), u"#000000 filled 2, #000000 1");
        QCOMPARE(shapes(result), u"#000000 filled: 0,0 L9,0 L9,9 L0,0 z; 4,1 L8,1 L8,5 L4,1 z | "
                                 "#000000: 0,0 L9,0 L9,9 L0,0 z");
        // One in the other, and groups in them.
        QCOMPARE(
            objects(inPoints(file("*u u " + outer + "f U *u " + inner + "f *U " + inner + "f *U"))),
            u"#000000 filled 3");
        // Only one of them says how it is painted.
        QCOMPARE(objects(inPoints(file("*u " + outer + "n " + inner + "s *U"))), u"#000000 2");
        const auto unpainted = inPoints(file("*u " + outer + "n " + inner + "n *U"));
        QCOMPARE(objects(unpainted), u"");
        QCOMPARE(otherNotes(unpainted), u"invisiblex1");
        // Damage in one part counts for all, and not for the next.
        const auto damaged =
            inPoints(file("*u 1 m " + outer + "s " + inner + "s *U " + outer + "s"));
        QCOMPARE(objects(damaged), u"#000000 1");
        QCOMPARE(otherNotes(damaged), u"invalid(path)x1");
        // One that does not end, and an end without a beginning.
        QCOMPARE(objects(inPoints(file("*U *u " + outer + "f " + inner + "f"))),
                 u"#000000 filled 2");
        QCOMPARE(objects(inPoints(file("*u *U " + outer + "f " + inner + "f"))),
                 u"#000000 filled 1, #000000 filled 1");
    }

    void colours_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("paint");
        QTest::addColumn<QString>("name");
        const auto row = [](const char* name, const char* before, const char* paint,
                            const QString& expected) {
            QTest::newRow(name) << QByteArray(before) << QByteArray(paint) << expected;
        };
        row("grey line", "0.2 G 1 g", "S", u"#333333"_s);
        row("grey filling", "0.2 g 1 G", "F", u"#333333 filled"_s);
        row("ink line", "0 1 1 0 K 0 g", "S", u"#ff0000"_s);
        row("ink filling", "1 0 1 0 k 0 G", "F", u"#00ff00 filled"_s);
        row("light line", "0 0 1 XA", "S", u"#0000ff"_s);
        row("light filling", "0 0 1 Xa", "F", u"#0000ff filled"_s);
        row("inks and light", "0 1 1 0 0 0 1 XA", "S", u"#0000ff"_s);
        row("inks in the word for light", "0 1 1 0 XA", "S", u"#ff0000"_s);
        row("line and filling", "1 0 0 XA 0 0 1 Xa", "B", u"#ff0000"_s);
        row("own ink, line", "0 1 1 0 (CutContour) 0 X", "S", u"CutContour"_s);
        row("own ink, filling", "0 1 1 0 (CutContour) 0 x", "F", u"CutContour filled"_s);
        row("own ink of light, line", "1 0 0 (Cut) 0 1 XX", "S", u"Cut"_s);
        row("own ink of light, filling", "1 0 0 (Cut) 0 1 Xx", "F", u"Cut filled"_s);
        row("own ink with a letter", "0 1 1 0 (Fr\xe5sen) 0 X", "S", u"Fr\u00e5sen"_s);
        row("own ink, then another", "0 1 1 0 (Cut) 0 X 0 G", "S", u"#000000"_s);
        row("pattern line", "(Dots) 0 0 1 1 0 0 0 0 0 [1 0 0 1 0 0] P", "S", u"pattern"_s);
        row("pattern filling", "(Dots) 0 0 1 1 0 0 0 0 0 [1 0 0 1 0 0] p", "F",
            u"pattern filled"_s);
        row("no values", "G", "S", u"#000000"_s);
    }
    void colours() {
        QFETCH(const QByteArray, before);
        QFETCH(const QByteArray, paint);
        const auto result = inPoints(file(before + " 0 0 m 5 0 L 5 5 L " + paint));
        QTEST(shapes(result).section(u':', 0, 0), "name");
        QCOMPARE(otherNotes(result), before.contains("Dots") ? u"patternsx1"_s : QString());
    }

    void paleInks() {
        const auto colourOf = [](const QByteArray& before) {
            const auto result = inPoints(file(before + " 0 0 m 5 0 L S"));
            const doc::Colour c = result.layers.at(0).colour;
            return u"%1 %2 %3"_s.arg(c.red).arg(c.green).arg(c.blue);
        };
        QCOMPARE(colourOf("0 1 1 0 (Cut) 0 X"), u"255 0 0");
        QCOMPARE(colourOf("0 1 1 0 (Cut) 0.2 X"), u"255 51 51");
        QCOMPARE(colourOf("0 1 1 0 (Cut) 1 X"), u"255 255 255");
        QCOMPARE(colourOf("0 1 1 0 (Cut) 7 X"), u"255 255 255");
        QCOMPARE(colourOf("0 1 1 0 (Cut) X"), u"255 0 0");
        QCOMPARE(colourOf("1 0 0 (Cut) 0.2 1 XX"), u"255 51 51");
    }

    // The words between "Bb" and "BB" fill the path, and its line comes with the last.
    void gradients() {
        const QByteArray fill = "Bb 1 (Sun) 0 0 0 9 1 0 0 1 0 0 Bg 0 0 m 5 0 L 5 5 L f ";
        const auto one = inPoints(file("1 0 0 XA " + fill + "0 BB 0 0 m 1 0 L 1 1 L f"));
        QCOMPARE(shapes(one),
                 u"pattern filled: 0,0 L5,0 L5,5 L0,0 z | #000000 filled: 0,0 L1,0 L1,1 L0,0 z");
        QCOMPARE(otherNotes(one), u"patternsx1");
        for (const char* const end : {"1 BB", "2 BB"}) {
            const auto both = inPoints(file("1 0 0 XA [3] 0 d " + fill + end));
            QCOMPARE(shapes(both), u"#ff0000: 0,0 L5,0 L5,5 L0,0 z");
            QCOMPARE(otherNotes(both), u"dashedx1 patternsx1");
        }
        const auto compound = inPoints(file("*u " + fill + "0 BB 1 1 m 2 1 L 2 2 L f *U"));
        QCOMPARE(compound.layers.size(), std::size_t(1));
        QCOMPARE(compound.layers[0].objects.at(0).contours.size(), std::size_t(2));
        const QByteArray open = "Bb 0 0 m 5 0 L 5 5 L F ";
        QCOMPARE(shapes(inPoints(file(open + "1 BB"))), u"#000000: 0,0 L5,0 L5,5");
        QCOMPARE(shapes(inPoints(file(open + "2 BB"))), u"#000000: 0,0 L5,0 L5,5 L0,0 z");
        // Without its end.
        QCOMPARE(shapes(inPoints(file(fill))), u"pattern filled: 0,0 L5,0 L5,5 L0,0 z");
        QCOMPARE(shapes(inPoints(file("1 BB 0 0 m 5 0 L S"))), u"#000000: 0,0 L5,0");
    }

    void layers() {
        const QByteArray line = "0 0 m 5 0 L S ";
        const QByteArray bytes =
            file(layer("1 1 1 1", "Cut", "1 0 0 XA " + line) + layer("0 1 1 1", "Hidden", line) +
                 layer("1 1 0 1", "Locked", "0 0 1 XA 1 1 m 2 2 L S " + line) +
                 layer("1 1 1 1", "Empty", ""));
        const auto summary = [](const Imported& result) {
            QStringList all;
            for (const ImportedLayer& each : result.layers)
                all << each.name + (each.visible ? u""_s : u" hidden"_s) +
                           (each.locked ? u" locked"_s : u""_s) + u' ' + colourName(each.colour) +
                           u' ' + QString::number(each.objects.size());
            return all.join(u", ");
        };
        const auto result = inPoints(bytes);
        QCOMPARE(summary(result), u"Cut #ff0000 1, Hidden hidden #ff0000 1, "
                                  "Locked locked #0000ff 2, Empty #000000 0");
        QCOMPARE(otherNotes(result), u"");
        QCOMPARE(summary(inPoints(bytes, true)),
                 u"Cut #ff0000 #ff0000 1, Hidden #ff0000 hidden #ff0000 1, "
                 "Locked #0000ff locked #0000ff 2");
        // One in the other, and ends without a beginning.
        QCOMPARE(summary(inPoints(file(
                     "LB " + layer("1 1 1 1", "Out", line + layer("1 1 1 1", "In", line) + line)))),
                 u"Out #000000 2, In #000000 1");
        // Something beside the layers lies at the bottom.
        QCOMPARE(summary(inPoints(file(layer("1 1 1 1", "Cut", line) + line))),
                 u" #000000 1, Cut #000000 1");
        QCOMPARE(summary(inPoints(file(layer("1 1 1 1", "Cut", "") + "1 0 0 XA " + line))),
                 u"#ff0000 #ff0000 1");
        QCOMPARE(summary(inPoints(file("(Loose) Ln " + line))), u"#000000 #000000 1");
        QCOMPARE(summary(inPoints(file("Lb (a \\(b\\)\\344) Ln " + line))),
                 u"a (b)\u00e4 #000000 1");
    }

    void leftOut_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<QString>("noted");
        QTest::newRow("text") << QByteArray("0 To 1 0 0 1 5 5 0 Tp 0 0 m 9 9 L N TP 0 Tr /F 12 Tf "
                                            "(S 0 0 m 5 5 L S) Tx TO")
                              << u"unsupported(text)x1"_s;
        QTest::newRow("picture") << QByteArray("%AI5_BeginRaster\n[1 0 0 1 0 0] 0 0 2 2 XI\n"
                                               "%FF00FF\n0 0 m 5 5 L S\n%AI5_EndRaster\nN")
                                 << u"unsupported(image)x1"_s;
        QTest::newRow("mesh") << QByteArray("%AI8_BeginMesh\n0 0 m 5 5 L S\n%AI8_EndMesh")
                              << u"unsupported(mesh)x1"_s;
        QTest::newRow("placed file")
            << QByteArray("%%BeginDocument: a.eps\n0 0 m 5 5 L S\n%%BeginDocument: b.eps\n"
                          "%%EndDocument\n0 0 m 5 5 L S\n%%Trailer\n%%EOF\n%%EndDocument")
            << u"unsupported(placed file)x1"_s;
        QTest::newRow("gradient") << QByteArray("%AI5_BeginGradient: (Sun)\n0 0 m 5 5 L S\n"
                                                "%AI5_BeginPalette\n%AI5_EndPalette\n"
                                                "0 0 m 5 5 L S\n%AI5_EndGradient")
                                  << QString();
        QTest::newRow("not printed") << QByteArray("%AI5_Begin_NonPrinting\n0 0 m 5 5 L S\n"
                                                   "%AI5_End_NonPrinting--")
                                     << QString();
        QTest::newRow("comment") << QByteArray("% 0 0 m 5 5 L S\n%_0 0 m 5 5 L S\n%AI6_x\n%AI7_")
                                 << QString();
    }
    void leftOut() {
        QFETCH(const QByteArray, drawing);
        const auto result = inPoints(file("1 2 m 3 4 L S\n" + drawing + "\n5 6 m 7 8 L S"));
        QCOMPARE(shapes(result), u"#000000: 1,2 L3,4; 5,6 L7,8");
        QTEST(otherNotes(result), "noted");
    }

    void clipping() {
        const QByteArray mask = "q 0 0 m 10 0 L 10 10 L 0 10 L h W n ";
        const auto noted = [](const QByteArray& drawing) {
            const auto result = inPoints(file(drawing));
            return shapes(result).section(u": "_s, 1) + u" / " + otherNotes(result);
        };
        QCOMPARE(noted(mask + "1 1 m 9 9 L S Q"), u"1,1 L9,9 / ");
        for (const char* const line :
             {"1 1 m 11 9 L S", "1 1 m 9 11 L S", "-1 1 m 9 9 L S", "1 -1 m 9 9 L S"})
            QVERIFY2(noted(mask + line + " Q").endsWith(u" / clippedx1"), line);
        QCOMPARE(noted(mask + "Q 1 1 m 11 9 L S"), u"1,1 L11,9 / ");
        // The smaller part of both, until the inner one ends.
        const QByteArray inner = "q 5 5 m 20 5 L 20 20 L 5 20 L W n ";
        QCOMPARE(noted(mask + inner + "6 6 m 9 9 L S Q Q"), u"6,6 L9,9 / ");
        QCOMPARE(noted(mask + inner + "6 6 m 11 9 L S Q Q"), u"6,6 L11,9 / clippedx1");
        QCOMPARE(noted(mask + inner + "4 6 m 9 9 L S Q Q"), u"4,6 L9,9 / clippedx1");
        QCOMPARE(noted(mask + inner + "Q 4 6 m 9 9 L S Q"), u"4,6 L9,9 / ");
        // A mask can be painted too, and is not cut off by itself.
        QCOMPARE(noted("q 0 0 m 5 0 L 5 5 L W s 1 1 m 9 1 L S Q"),
                 u"0,0 L5,0 L5,5 L0,0 z; 1,1 L9,1 / clippedx1");
        QCOMPARE(noted("q 0 0 m 5 0 L 5 5 L W s 1 1 m 2 1 L S 3 1 m 4 1 L S Q"),
                 u"0,0 L5,0 L5,5 L0,0 z; 1,1 L2,1; 3,1 L4,1 / ");
        QCOMPARE(noted("Q Q W n 0 0 m 5 0 L S"), u"0,0 L5,0 / ");
    }

    void endsOfLines() {
        const QByteArray drawing =
            "%AI5_BeginRaster\n0 0 m 5 5 L S\n%AI5_EndRaster\n1 2 m\n3 4 L\nS";
        for (const char* const end : {"\r", "\r\n", "\n"})
            QCOMPARE(shapes(inPoints(file(drawing).replace("\n", end))), u"#000000: 1,2 L3,4");
    }

    void beginnings_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<bool>("isOld");
        const QByteArray drawing = "1 2 m 3 4 L S\n" + kTail;
        const QByteArray creator = "%%Creator: Adobe Illustrator 88(TM) 1.9.3\n";
        const auto row = [&](const char* name, const QByteArray& head, bool isOld) {
            QTest::newRow(name) << head + drawing << isOld;
        };
        row("usual", kHead, true);
        row("first version", "%!PS-Adobe-2.0 EPSF-1.2\n" + creator + "%%EndComments\n%%EndProlog\n",
            true);
        row("hardly a head", "%!\n" + creator, true);
        row("after the end of a job", "\x04" + kHead, true);
        row("another program", "%!PS-Adobe-3.0\n%%Creator: Freehand\n%%EndComments\n", false);
        row("another program with its name later",
            "%!PS-Adobe-3.0\n%%Creator: Freehand\n%%EndComments\n" + creator, false);
        row("no PostScript", creator, false);
        const QByteArray own = "%!PS-Adobe-3.0\n" + creator + "%%EndComments\n";
        row("with its programs", own + "%%BeginProcSet: Adobe_x\n%%EndProcSet\n%%EndProlog\n",
            false);
        row("with its programs as resources",
            own + "%%BeginResource: procset Adobe_x\n%%EndResource\n%%EndProlog\n", false);
        row("with some of its programs",
            own + "%%BeginProcSet: Adobe_x\n%%EndProcSet\n%%IncludeProcSet: Adobe_y\n%%EndProlog\n",
            true);
        row("with some of its programs as resources",
            own + "%%BeginProcSet: Adobe_x\n%%EndProcSet\n%%IncludeResource: procset Adobe_y\n"
                  "%%EndProlog\n",
            true);
        row("with programs only in a file in it",
            own + "%%EndProlog\n%%BeginDocument: a\n%%BeginProcSet: b\n%%EndProcSet\n%%EndSetup\n"
                  "%%EndDocument\n",
            true);
    }
    void beginnings() {
        QFETCH(const QByteArray, bytes);
        QFETCH(const bool, isOld);
        QCOMPARE(looksLikeOldAi(bytes), isOld);
        QCOMPARE(shapes(inPoints(bytes)), isOld ? u"#000000: 1,2 L3,4"_s : u"error not_ai"_s);
        // In front of a picture for the screen.
        QByteArray wrapped = QByteArray::fromHex("c5d0d3c6") + QByteArray(26, '\0') + bytes + "II*";
        wrapped[4] = 30;
        for (int i = 0; i < 4; ++i)
            wrapped[8 + i] = static_cast<char>((bytes.size() >> (8 * i)) & 0xff);
        QCOMPARE(looksLikeOldAi(wrapped), isOld);
        if (isOld)
            QCOMPARE(shapes(inPoints(wrapped)), u"#000000: 1,2 L3,4");
        // Nothing of the picture counts as drawing, not even if the file ends too early.
        const QByteArray cut = kHead + "1 2 m 3 4 L S\n";
        QByteArray behind = wrapped.first(30) + cut + "7 7 m 8 8 L S\n";
        for (int i = 0; i < 4; ++i)
            behind[8 + i] = static_cast<char>((cut.size() >> (8 * i)) & 0xff);
        QCOMPARE(shapes(inPoints(behind)), u"#000000: 1,2 L3,4");
        wrapped[7] = '\x7f'; // far behind the end
        QVERIFY(!looksLikeOldAi(wrapped));
    }

    void whereItBegins() {
        const QByteArray head = "%!PS-Adobe-2.0 EPSF-1.2\n%%Creator: Adobe Illustrator 88(TM)\n"
                                "%%EndComments\n";
        const QByteArray line = "1 2 m 3 4 L S\n";
        const QByteArray other = "0 0 m 9 9 L S\n";
        const QString expected = u"#000000: 1,2 L3,4"_s;
        QCOMPARE(shapes(inPoints(head + line + kTail)), expected);
        QCOMPARE(shapes(inPoints(head + other + "%%EndProlog\n" + line + kTail)), expected);
        QCOMPARE(shapes(inPoints(head + other + "%%EndProlog\n" + other + "%%EndSetup\n" + line +
                                 kTail)),
                 expected);
        // The end of a prolog in a file that was placed in this one.
        QCOMPARE(shapes(inPoints(head + "%%EndProlog\n" + line +
                                 "%%BeginDocument: a\n%%EndProlog\n%%EndSetup\n" + other +
                                 "%%EndDocument\n" + kTail)),
                 expected);
    }

    void size() {
        const QByteArray inch = file("0 72 m 144 0 L S");
        const auto plain = readOldAi(inch);
        QCOMPARE(shapes(plain), u"#000000: 0,25.4 L50.8,0");
        QCOMPARE(notes(plain), u"");
        QCOMPARE(shapes(readOldAi(file("0 72 m 72 144 216 144 144 0 C S"))),
                 u"#000000: 0,25.4 C(25.4,50.8 76.2,50.8)50.8,0");
        AiOptions options;
        options.millimetresPerUnit = 0.5;
        const auto other = readOldAi(inch, options);
        QCOMPARE(shapes(other), u"#000000: 0,36 L72,0");
        QCOMPARE(notes(other), u"other_units(points (1/72 in))x1");
    }

    // Whatever is missing, what is there before comes in, and never something else.
    void cutShort() {
        const QByteArray drawing = "1 2 m 3 4 L S\n5 6 m 7 8 L S\n";
        const QByteArray whole = file(drawing + "*u 0 0 m 1 0 L 1 1 L f *U");
        const auto cut = inPoints(kHead + drawing);
        QCOMPARE(shapes(cut), u"#000000: 1,2 L3,4; 5,6 L7,8");
        QCOMPARE(otherNotes(cut), u"cut_shortx1");
        const auto inPicture = inPoints(kHead + drawing + "%AI5_BeginRaster\n1 2 m 3 4 L S\n");
        QCOMPARE(shapes(inPicture), u"#000000: 1,2 L3,4; 5,6 L7,8");
        QCOMPARE(otherNotes(inPicture), u"cut_shortx1 unsupported(image)x1");
        for (qsizetype i = 0; i < whole.size(); ++i) {
            const auto result = inPoints(whole.first(i));
            if (i >= kHead.size() + drawing.size())
                QVERIFY(shapes(result).startsWith(u"#000000: 1,2 L3,4; 5,6 L7,8"));
        }
    }

    void damagedBytes() {
        const QByteArray whole = file(layer("1 1 1 1", "Cut",
                                            "[3 2] 0 d 0 1 1 0 (Red) 0 X q 0 0 m 9 0 L 9 9 L W n "
                                            "*u 0 0 m 1 1 2 1 3 0 C s 1 1 m 2 1 L 2 2 L s *U Q") +
                                      "0 To (a) Tx TO");
        for (qsizetype i = kHead.size(); i < whole.size(); ++i)
            for (const char byte : {'\0', '(', ')', '[', '<', '%', '9', 'Q', '\xff'}) {
                QByteArray bytes = whole;
                bytes[i] = byte;
                QVERIFY(!inPoints(bytes).error);
            }
    }

    void limits() {
        const auto read = [](const QByteArray& drawing, auto change) {
            AiOptions options;
            options.millimetresPerUnit = 1.0;
            change(options);
            const auto result = readOldAi(file(drawing), options);
            return !result.error ? u"fine"_s
                                 : result.error->code + u' ' +
                                       QString::number(result.error->measured.value_or(-1)) + u'>' +
                                       QString::number(result.error->allowed.value_or(-1));
        };
        const QByteArray two = "0 0 m 1 0 L S 0 0 m 1 1 L S";
        const auto objects = [](qint64 most) {
            return [most](AiOptions& options) { options.mostObjects = most; };
        };
        const auto segments = [](qint64 most) {
            return [most](AiOptions& options) { options.mostSegments = most; };
        };
        QCOMPARE(read(two, objects(2)), u"fine");
        QCOMPARE(read(two, objects(1)), u"limit 2>1");
        QCOMPARE(read(two, segments(2)), u"fine");
        QVERIFY(read(two, segments(1)).startsWith(u"limit "));
        // Also what is still waiting for its end.
        QVERIFY(read("*u 0 0 m 1 0 L S 0 0 m 1 1 L S *U", segments(1)).startsWith(u"limit "));
        QCOMPARE(read("*u 0 0 m 1 0 L S 0 0 m 1 1 L S *U", segments(2)), u"fine");
        // What was left out does not count.
        QCOMPARE(read("0 0 m 1 0 L 2 0 L (N) * " + two, segments(2)), u"fine");
        const qint64 size = file(two).size();
        QCOMPARE(read(two, [&](AiOptions& o) { o.mostBytes = size; }), u"fine");
        QCOMPARE(read(two, [&](AiOptions& o) { o.mostBytes = size - 1; }),
                 u"limit %1>%2"_s.arg(size).arg(size - 1));
        QCOMPARE(read(QByteArray("q ").repeated(10'000), objects(1)), u"fine");
        QCOMPARE(read(QByteArray("q ").repeated(10'001), objects(1)), u"limit 10001>10000");
        QCOMPARE(read(QByteArray("Lb()Ln ").repeated(65'536), objects(1)), u"fine");
        QCOMPARE(read(QByteArray("Lb()Ln ").repeated(65'537), objects(1)), u"limit 65537>65536");
    }
};

HOBEL_TEST_MAIN(TestAi)
#include "tst_ai.moc"
