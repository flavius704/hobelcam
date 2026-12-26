// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_read.h"
#include "support/imported_text.h"
#include "support/test_main.h"

#include <QElapsedTimer>
#include <QTest>

#include <random>

using namespace hobel;
using namespace hobel::io;
using namespace hobel::test;
using namespace Qt::StringLiterals;

namespace {

// Writes files the way programs do, with a table of where the objects are.
class Pdf {
public:
    explicit Pdf(const QByteArray& header = "%PDF-1.7\n") : bytes(header) {}

    void object(int number, const QByteArray& text) {
        places.push_back({number, bytes.size()});
        bytes += QByteArray::number(number) + " 0 obj\n" + text + "\nendobj\n";
    }
    void stream(int number, const QByteArray& packed, const QByteArray& entries = {}) {
        object(number, "<< /Length " + QByteArray::number(packed.size()) + " " + entries +
                           " >>\nstream\n" + packed + "\nendstream");
    }
    QByteArray finish(const QByteArray& trailer = "/Root 1 0 R") {
        const qsizetype at = bytes.size();
        bytes += "xref\n0 1\n0000000000 65535 f \n";
        for (const auto& [number, place] : places)
            bytes += QByteArray::number(number) + " 1\n" +
                     QByteArray::number(place).rightJustified(10, '0') + " 00000 n \n";
        bytes += "trailer\n<< /Size 1000 " + trailer + " >>\nstartxref\n" + QByteArray::number(at) +
                 "\n%%EOF\n";
        return std::exchange(bytes, {});
    }

    QByteArray bytes;
    std::vector<std::pair<int, qsizetype>> places;
};

// So that one unit is 1 mm.
const QByteArray kPageSize = "/MediaBox [0 0 100 100] /UserUnit 2.834645669291339";

struct Parts {
    QByteArray resources = {};
    QByteArray page = kPageSize;
    QByteArray catalog = {};
    std::vector<std::pair<int, QByteArray>> objects = {};              // from 10
    std::vector<std::tuple<int, QByteArray, QByteArray>> streams = {}; // number, entries, bytes
};

// 1 is the catalogue, 2 the list of pages, 3 the page, 4 what is on it.
QByteArray file(const QByteArray& content, const Parts& parts = {}) {
    Pdf pdf;
    pdf.object(1, "<< /Type /Catalog /Pages 2 0 R " + parts.catalog + " >>");
    pdf.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    pdf.object(3, "<< /Type /Page /Parent 2 0 R /Contents 4 0 R " + parts.page + " /Resources << " +
                      parts.resources + " >> >>");
    pdf.stream(4, content);
    for (const auto& [number, text] : parts.objects)
        pdf.object(number, text);
    for (const auto& [number, entries, text] : parts.streams)
        pdf.stream(number, text, entries);
    return pdf.finish();
}

// What is on the page, without the name of the one layer.
QString drawn(const Imported& result) {
    return shapes(result).remove(u"#000000: "_s).remove(u"#000000 filled: "_s);
}

QString drawn(const QByteArray& content, const Parts& parts = {}) {
    return drawn(readPdf(file(content, parts)));
}

QString noted(const QByteArray& content, const Parts& parts = {}) {
    return notes(readPdf(file(content, parts)));
}

// "cut #ff0000 1 hidden locked", with the number of objects.
QString layers(const Imported& result) {
    if (result.error)
        return result.error->code;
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

QString layers(const QByteArray& content, const Parts& parts = {}) {
    return layers(readPdf(file(content, parts)));
}

QByteArray flate(const QByteArray& bytes) {
    return qCompress(bytes).sliced(4); // without the length Qt puts in front
}

QByteArray big(quint32 value, int bytes) {
    QByteArray result;
    for (int i = bytes - 1; i >= 0; --i)
        result += static_cast<char>((value >> (8 * i)) & 0xffU);
    return result;
}

// Only the codes for single bytes, whose width grows all the same.
QByteArray lzw(const QByteArray& bytes, bool early) {
    QString bits = QString::number(256, 2).rightJustified(9, u'0');
    int known = 257;
    for (const char c : bytes) {
        const int width = known + (early ? 1 : 0) >= 512 ? 10 : 9;
        bits += QString::number(static_cast<unsigned char>(c), 2).rightJustified(width, u'0');
        ++known;
    }
    QByteArray packed;
    for (qsizetype i = 0; i < bits.size(); i += 8)
        packed += static_cast<char>(bits.sliced(i, std::min<qsizetype>(8, bits.size() - i))
                                        .leftJustified(8, u'0')
                                        .toInt(nullptr, 2));
    return packed;
}

const QByteArray kLine = "0 0 m 5 0 l S";

} // namespace

class TestPdf : public QObject {
    Q_OBJECT
private slots:
    void illustratorWithoutPdfContent() {
        const QByteArray text = "BT /F1 12 Tf (This is saved without PDF Content.) Tj ET ";
        const QByteArray line = "1 2 m 3 4 l S ";
        const QByteArray pieces = kPageSize + " /PieceInfo << /Illustrator 10 0 R >>";
        const auto read = [&](const QByteArray& content, const QByteArray& page) {
            return readPdf(
                file(content, {.page = page, .objects = {{10, "<< /Private 11 0 R >>"}}}));
        };
        const auto refused = read(text, pieces);
        QVERIFY(refused.error);
        QCOMPARE(refused.error->code, u"no_pdf_content");
        QCOMPARE(refused.pages, 1);
        // The page is often a sheet of paper, which has a note of its own.
        QCOMPARE(shapes(read(text, "/MediaBox [0 0 612 792] /PieceInfo << /Illustrator 10 0 R >>")),
                 u"error no_pdf_content");
        QVERIFY(!read(text + line, pieces).error);
        QVERIFY(!read(line, pieces).error);
        QVERIFY(!read("", pieces).error);
        QVERIFY(!read(text + "/Sh1 sh BI /W 1 /H 1 /BPC 8 /CS /G ID x EI", pieces).error);
        QVERIFY(!read(text, kPageSize).error);
        QVERIFY(!read(text, kPageSize + " /PieceInfo << /Other 10 0 R >>").error);
        QVERIFY(!read(text, kPageSize + " /PieceInfo 12").error);
    }
    void paths_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("notes");
        const auto row = [](const char* name, const char* content, const char* expected,
                            const char* notes = "") {
            QTest::newRow(name) << QByteArray(content) << QString::fromLatin1(expected)
                                << QString::fromLatin1(notes);
        };
        row("nothing", "", "");
        row("line", "1 2 m 3 4 l S", "1,2 L3,4");
        row("lines", "1 2 m 3 4 l 5 4 l S", "1,2 L3,4 L5,4");
        row("closed", "0 0 m 5 0 l 5 5 l h S", "0,0 L5,0 L5,5 L0,0 z");
        row("closed by the painting", "0 0 m 5 0 l 5 5 l s", "0,0 L5,0 L5,5 L0,0 z");
        row("closed and filled", "0 0 m 5 0 l 5 5 l b", "0,0 L5,0 L5,5 L0,0 z");
        row("closed and filled the other way", "0 0 m 5 0 l 5 5 l b*", "0,0 L5,0 L5,5 L0,0 z");
        row("closed where it ends", "0 0 m 5 0 l 5 5 l 0 0 l h S", "0,0 L5,0 L5,5 L0,0 z");
        // The fill closes it only for itself.
        row("filled", "0 0 m 5 0 l 5 5 l f", "0,0 L5,0 L5,5");
        row("filled the old way", "0 0 m 5 0 l 5 5 l F", "0,0 L5,0 L5,5");
        row("filled the other way", "0 0 m 5 0 l 5 5 l f*", "0,0 L5,0 L5,5");
        row("filled and drawn", "0 0 m 5 0 l 5 5 l B", "0,0 L5,0 L5,5");
        row("filled and drawn the other way", "0 0 m 5 0 l 5 5 l B*", "0,0 L5,0 L5,5");
        row("filled, ends meet", "0 0 m 5 0 l 5 5 l 0 0 l f", "0,0 L5,0 L5,5 L0,0", "open_endsx1");
        row("filled, only the first closed", "0 0 m 5 0 l 5 5 l h 6 0 m 9 0 l 9 9 l f",
            "0,0 L5,0 L5,5 L0,0 z; 6,0 L9,0 L9,9");
        row("filled, only the second closed", "0 0 m 5 0 l 5 5 l 6 0 m 9 0 l 9 9 l h f",
            "0,0 L5,0 L5,5; 6,0 L9,0 L9,9 L6,0 z");
        row("the painting closes only the last", "0 0 m 5 0 l 5 5 l 6 0 m 9 0 l 9 9 l b",
            "0,0 L5,0 L5,5; 6,0 L9,0 L9,9 L6,0 z");
        row("filled and clipping", "0 0 m 5 0 l 5 5 l W f", "0,0 L5,0 L5,5");
        row("ends meet", "0 0 m 5 0 l 5 5 l 0 0 l S", "0,0 L5,0 L5,5 L0,0", "open_endsx1");
        row("curve", "0 0 m 1 2 3 4 5 0 c S", "0,0 C(1,2 3,4)5,0");
        row("curve from here", "0 0 m 3 4 5 0 v S", "0,0 C(0,0 3,4)5,0");
        row("curve to the end", "0 0 m 1 2 5 0 y S", "0,0 C(1,2 5,0)5,0");
        row("rectangle", "1 2 30 40 re S", "1,2 L31,2 L31,42 L1,42 L1,2 z");
        row("rectangle backwards", "31 42 -30 -40 re S", "31,42 L1,42 L1,2 L31,2 L31,42 z");
        row("two parts", "0 0 m 5 0 l 0 1 m 5 1 l S", "0,0 L5,0; 0,1 L5,1");
        row("two rectangles", "0 0 1 1 re 2 0 1 1 re f",
            "0,0 L1,0 L1,1 L0,1 L0,0 z; 2,0 L3,0 L3,1 L2,1 L2,0 z");
        // After closing, the next line starts where the part began.
        row("on after closing", "0 0 m 5 0 l 5 5 l h 0 9 l S", "0,0 L5,0 L5,5 L0,0 z; 0,0 L0,9");
        row("on after a rectangle", "1 1 2 2 re 9 9 l S", "1,1 L3,1 L3,3 L1,3 L1,1 z; 1,1 L9,9");
        row("closed twice", "0 0 m 5 0 l 5 5 l h h S", "0,0 L5,0 L5,5 L0,0 z");
        row("moved twice", "7 7 m 0 0 m 5 0 l S", "0,0 L5,0");
        row("moved at the end", "0 0 m 5 0 l 9 9 m S", "0,0 L5,0");
        row("two paths", "0 0 m 5 0 l S 0 1 m 5 1 l S", "0,0 L5,0; 0,1 L5,1");
        row("moved and closed", "0 0 m 5 0 l 9 9 m h S", "0,0 L5,0");
        row("only a point", "0 0 m S", "", "vanished(path)x1");
        row("no length", "3 3 m 3 3 l S", "", "vanished(path)x1");
        row("flat rectangle", "1 1 5 0 re S", "1,1 L6,1 L1,1 z", "tiny_piecesx1");
        row("not painted", "0 0 m 5 0 l n", "", "invisible(path)x1");
        row("only a clip", "0 0 50 50 re W n", "");
        row("never painted", "0 0 m 5 0 l", "");
        row("no start", "5 0 l S", "", "instructionsx1");
        row("nothing to paint", "S f B n", "");
        // Numbers in all the ways that are allowed, and some that occur.
        row("numbers", "+1 .5 m 4. 00.250 l S", "1,0.5 L4,0.25");
        // Other readers take one sign for the other, too.
        row("two signs", "1 2 m 3 --4 l S", "1,2 L3,-4", "clippedx1");
        row("numbers side by side", "[]0 d 1 2 m/x gs 3 4 l S", "1,2 L3,4", "instructionsx1");
        row("comments", "1 2 m % 9 9 l\n3 4 l S%", "1,2 L3,4");
        row("too few numbers", "1 2 m 3 l 4 5 l S", "1,2 L4,5", "instructionsx1");
        row("too many numbers", "9 1 2 m 3 4 l S", "1,2 L3,4");
        row("no numbers", "1 2 m (a) (b) l 4 5 l S", "1,2 L4,5", "instructionsx1");
        row("unknown", "1 2 m 3 4 l 5 hobel S", "1,2 L3,4", "instructionsx1");
        row("rounds", "1 w 0 J 1 j 10 M 0.5 i /Perceptual ri 1 2 m 3 4 l S", "1,2 L3,4");
        row("too far", "0 0 m 1e3 0 l S 0 0 m 99999999999999 0 l S", "", "");
    }
    void paths() {
        QFETCH(QByteArray, content);
        QFETCH(QString, expected);
        QFETCH(QString, notes);
        if (QByteArray(QTest::currentDataTag()) == "too far") {
            // An exponent is no number here.
            const ImportedPdf far = readPdf(file("0 0 m 99999999999999 0 l S 0 0 m 1 0 l S"));
            QCOMPARE(drawn(far), u"0,0 L1,0"_s);
            QCOMPARE(hobel::test::notes(far), u"too_far(path)x1"_s);
            return;
        }
        const ImportedPdf result = readPdf(file(content));
        QCOMPARE(drawn(result), expected);
        QCOMPARE(hobel::test::notes(result), notes);
        QCOMPARE(result.pages, 1);
    }

    void matrices() {
        QCOMPARE(drawn("1 0 0 1 10 20 cm " + kLine), u"10,20 L15,20"_s);
        // The later one comes first for the points.
        QCOMPARE(drawn("2 0 0 2 0 0 cm 1 0 0 1 10 20 cm " + kLine), u"20,40 L30,40"_s);
        QCOMPARE(drawn("0 1 -1 0 50 0 cm " + kLine), u"50,0 L50,5"_s);
        QCOMPARE(drawn("q 2 0 0 2 0 0 cm " + kLine + " Q " + kLine), u"0,0 L10,0; 0,0 L5,0"_s);
        // Points stay where the matrix was when they were given.
        QCOMPARE(drawn("0 0 m 1 0 0 1 10 0 cm 5 0 l S"), u"0,0 L15,0"_s);
        QCOMPARE(noted("Q " + kLine), u"instructionsx1"_s);
        QCOMPARE(noted("1 0 0 cm " + kLine), u"instructionsx1"_s);
        QCOMPARE(noted("0 0 0 0 0 0 cm " + kLine), u"vanished(path)x1"_s);

        // Far more of them than any page needs, which cost no more memory than that.
        const QByteArray deep = QByteArray("q ").repeated(5000) + "2 0 0 2 0 0 cm " +
                                QByteArray("Q ").repeated(5000) + kLine;
        QCOMPARE(noted(deep), QString());
    }

    void clips() {
        const QByteArray inside = "10 10 m 20 20 l S";
        QCOMPARE(noted("0 0 50 50 re W n " + inside), QString());
        QCOMPARE(noted("0 0 50 50 re W* n " + inside), QString());
        QCOMPARE(noted("0 0 15 50 re W n " + inside), u"clippedx1"_s);
        QCOMPARE(drawn("0 0 15 50 re W n " + inside), u"10,10 L20,20"_s);
        // Two that leave a box only together.
        QCOMPARE(noted("0 0 15 50 re W n 12 0 50 50 re W n 13 9 m 14 9 l S"), QString());
        QCOMPARE(noted("0 0 15 50 re W n 12 0 50 50 re W n 11 9 m 14 9 l S"), u"clippedx1"_s);
        QCOMPARE(noted("0 0 15 50 re W n 12 0 50 50 re W n 13 9 m 20 9 l S"), u"clippedx1"_s);
        // Only the path before n is a clip.
        QCOMPARE(noted("0 0 50 50 re W n " + inside + " 30 30 m 40 40 l S"), QString());
        // Whatever is no box may cut off anything.
        QCOMPARE(noted("0 0 m 50 0 l 50 50 l h W n " + inside), u"clippedx1"_s);
        QCOMPARE(noted("0 0 50 50 re 1 1 2 2 re W n " + inside), u"clippedx1"_s);
        QCOMPARE(noted("0 0 m 50 0 l 50 50 l 0 50 l W n " + inside), QString());
        QCOMPARE(noted("0 0 m 50 0 l 50 50 l W n " + inside), u"clippedx1"_s);
        QCOMPARE(noted("0 0 m 50 0 l 50 15 l 15 15 l 15 50 l 0 50 l h W n " + inside),
                 u"clippedx1"_s);
        // The painting comes before the clip, which ends with the state.
        QCOMPARE(noted("0 0 5 5 re 0 0 90 90 re W S"), QString());
        QCOMPARE(noted("q 0 0 5 5 re W n Q " + inside), QString());
        QCOMPARE(noted("q 0 0 5 5 re W n " + inside + " Q " + inside), u"clippedx1"_s);
        // The page is one, too. Programs round, so a little more does not count.
        QCOMPARE(noted("90 90 m 110 90 l S"), u"clippedx1"_s);
        QCOMPARE(noted("90 90 m 100.009 90 l S"), QString());
        QCOMPARE(noted("90 90 m 100.011 90 l S"), u"clippedx1"_s);
        QCOMPARE(noted("0 0 50.009 50 re W n 0 0 50.018 50 re S"), QString());
        // Turned, it is no box along the sheet any more, and turned by a right angle it is.
        QCOMPARE(noted("0.8 0.6 -0.6 0.8 30 0 cm 0 0 50 50 re W n 20 20 m 21 21 l S"),
                 u"clippedx1"_s);
        QCOMPARE(noted("0 1 -1 0 50 0 cm 0 0 50 50 re W n " + inside), QString());
    }

    void dashes() {
        QCOMPARE(noted("[3 2] 0 d " + kLine), u"dashedx1"_s);
        QCOMPARE(noted("[3 2] 0 d [] 0 d " + kLine), QString());
        QCOMPARE(noted("[0 0] 0 d " + kLine), QString());
        QCOMPARE(noted("q [3 2] 0 d Q " + kLine), QString());
        QCOMPARE(noted("[3 2] 0 d 0 0 5 5 re f"), QString());
        QCOMPARE(noted("[3 2] 0 d 0 0 5 5 re B"), u"dashedx1"_s);
        QCOMPARE(noted("3 0 d " + kLine), u"instructionsx1"_s);
        const Parts settings{"/ExtGState << /on << /D [[3 2] 0] >> /off << /D [[] 0] >> "
                             "/else << /LW 3 >> >>"};
        QCOMPARE(noted("/on gs " + kLine, settings), u"dashedx1"_s);
        QCOMPARE(noted("/on gs /off gs " + kLine, settings), QString());
        QCOMPARE(noted("/on gs /else gs " + kLine, settings), u"dashedx1"_s);
        QCOMPARE(noted("/missing gs " + kLine, settings), u"instructionsx1"_s);
    }

    void colours_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char* name, const char* content, const char* expected) {
            QTest::newRow(name) << QByteArray(content) << QString::fromLatin1(expected);
        };
        row("black at first", "", "#000000 #000000 1");
        row("rgb", "1 0 0 RG", "#ff0000 #ff0000 1");
        row("not that for filling", "1 0 0 rg", "#000000 #000000 1");
        row("grey", "0.5 G", "#808080 #808080 1");
        row("cmyk", "0 1 1 0 K", "#ff0000 #ff0000 1");
        row("cmyk black", "0 0 0 1 K", "#000000 #000000 1");
        row("named", "/DeviceRGB CS 0 1 0 SC", "#00ff00 #00ff00 1");
        row("named, the newer way", "/DeviceCMYK CS 1 0 0 0 SCN", "#00ffff #00ffff 1");
        row("by the page's name", "/rgb CS 0 0 1 SCN", "#0000ff #0000ff 1");
        row("by a profile", "/icc CS 0 0 1 SCN", "#0000ff #0000ff 1");
        row("too much", "3 -1 0 RG", "#ff0000 #ff0000 1");
        row("ink", "/cut CS 1 SCN", "CutContour #ff00ff 1");
        row("ink at first", "/cut CS", "CutContour #ff00ff 1");
        row("half the ink", "/cut CS 0.5 SCN", "CutContour #ff80ff 1");
        row("ink with a function in pieces", "/crease CS 0.75 SCN", "Crease #800000 1");
        row("ink with a table", "/table CS 1 SCN", "Table #00ff00 1");
        row("ink with a program", "/program CS 1 SCN", "Program #000000 1");
        row("all inks", "/all CS 1 SCN", "#000000 #000000 1");
        row("several inks", "/inks CS 1 1 SCN", "CutContour #ff0000 1");
        row("one of several inks", "/inks CS 0 1 SCN", "#ff0000 #ff0000 1");
        row("from a list", "/list CS 1 SCN", "#00ff00 #00ff00 1");
        row("from a list in a stream", "/list2 CS 2 SCN", "#0000ff #0000ff 1");
        row("lab", "/lab CS 100 0 0 SCN", "#ffffff #ffffff 1");
        row("lab red", "/lab CS 53.24 80.09 67.2 SCN", "#ff0000 #ff0000 1");
        row("unknown, by the number of values", "/what CS 1 0 0 SCN", "#ff0000 #ff0000 1");
        row("restored", "q 1 0 0 RG Q", "#000000 #000000 1");
        row("no ink", "/cut CS 0 SCN", "CutContour #ffffff 1");
        row("half the ink with a table", "/table CS 0.5 SCN", "Table #80ff80 1");
        row("table from behind", "/behind CS 1 SCN", "Behind #ffffff 1");
        row("table of half the range", "/dim CS 0 SCN", "Dim #808080 1");
        row("half the ink of a curve", "/square CS 0.5 SCN", "Square #404040 1");
        row("where two pieces meet", "/crease2 CS 0.5 SCN", "Crease2 #0000ff 1");
        row("piece from behind", "/crease2 CS 0.25 SCN", "Crease2 #400000 1");
        row("function in itself", "/loop CS 1 SCN", "Loop #000000 1");
        row("two inks with names", "/two CS 1 1 SCN", "#ff0000 #ff0000 1");
        row("one of two with names", "/two CS 0 1 SCN", "Crease #ff0000 1");
        row("dark lab", "/lab CS 5 0 0 SCN", "#111111 #111111 1");
        row("grey lab", "/lab CS 50 0 0 SCN", "#777777 #777777 1");
        // Half of 0 to 100 and the middle of -100 to 100.
        row("from a list of lab", "/lablist CS 0 SCN", "#787777 #787777 1");
        row("four by a profile", "/icc4 CS 0 1 1 0 SCN", "#ff0000 #ff0000 1");
        row("black after another", "1 0 0 RG /DeviceGray CS", "#000000 #000000 1");
        row("cmyk at first", "1 0 0 RG /DeviceCMYK CS", "#000000 #000000 1");
        row("unknown, with four values", "/what CS 0 1 1 0 SCN", "#ff0000 #ff0000 1");
        row("named after itself", "/self CS 1 0 0 SCN", "#ff0000 #ff0000 1");
    }
    void colours() {
        QFETCH(QByteArray, content);
        QFETCH(QString, expected);
        const Parts parts{
            "/ColorSpace << /rgb /DeviceRGB /icc [/ICCBased 11 0 R] "
            "/cut [/Separation /CutContour /DeviceCMYK "
            "<< /FunctionType 2 /Domain [0 1] /C0 [0 0 0 0] /C1 [0 1 0 0] /N 1 >>] "
            "/crease [/Separation /Crease /DeviceRGB << /FunctionType 3 /Domain [0 1] "
            "/Bounds [0.5] /Encode [0 1 0 1] /Functions ["
            "<< /FunctionType 2 /Domain [0 1] /C0 [1 1 1] /C1 [1 0 0] /N 1 >> "
            "<< /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 0] /N 1 >>] >>] "
            "/table [/Separation /Table /DeviceRGB 12 0 R] "
            "/program [/Separation /Program /DeviceRGB 13 0 R] "
            "/all [/Separation /All /DeviceGray "
            "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>] "
            "/inks [/DeviceN [/CutContour /Black] /DeviceRGB 14 0 R] "
            "/list [/Indexed /DeviceRGB 2 <ff0000 00ff00 0000ff>] "
            "/list2 [/Indexed /DeviceRGB 2 15 0 R] "
            "/lab [/Lab << /WhitePoint [0.9505 1 1.089] /Range [-128 127 -128 127] >>] "
            "/what [/Hobel] /self /self /icc4 [/ICCBased 16 0 R] "
            "/behind [/Separation /Behind /DeviceRGB 17 0 R] "
            "/dim [/Separation /Dim /DeviceRGB 18 0 R] "
            "/square [/Separation /Square /DeviceGray "
            "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 2 >>] "
            "/crease2 [/Separation /Crease2 /DeviceRGB << /FunctionType 3 /Domain [0 1] "
            "/Bounds [0.5] /Encode [0.5 0 0 1] /Functions ["
            "<< /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 0 0] /N 1 >> "
            "<< /FunctionType 2 /Domain [0 1] /C0 [0 0 1] /C1 [0 0 0] /N 1 >>] >>] "
            "/loop [/Separation /Loop /DeviceRGB 19 0 R] "
            "/two [/DeviceN [/CutContour /Crease] /DeviceRGB 14 0 R] "
            "/lablist [/Indexed [/Lab << /WhitePoint [0.9505 1 1.089] >>] 0 <808080>] >>",
            kPageSize,
            {},
            {{19, "<< /FunctionType 3 /Domain [0 1] /Bounds [] /Encode [0 1] "
                  "/Functions [19 0 R] >>"}},
            {{11, "/N 3", "no profile"},
             {16, "/N 4", "no profile"},
             {17,
              "/FunctionType 0 /Domain [0 1] /Range [0 1 0 1 0 1] /Size [2] /BitsPerSample 8 "
              "/Encode [1 0]",
              QByteArray::fromHex("ffffff00ff00")},
             {18,
              "/FunctionType 0 /Domain [0 1] /Range [0 1 0 1 0 1] /Size [2] /BitsPerSample 8 "
              "/Decode [0 0.5 0 0.5 0 0.5]",
              QByteArray::fromHex("ffffff00ff00")},
             {12, "/FunctionType 0 /Domain [0 1] /Range [0 1 0 1 0 1] /Size [2] /BitsPerSample 8",
              QByteArray::fromHex("ffffff00ff00")},
             {13, "/FunctionType 4 /Domain [0 1] /Range [0 1 0 1 0 1]", "{ dup dup }"},
             {14,
              "/FunctionType 0 /Domain [0 1 0 1] /Range [0 1 0 1 0 1] /Size [2 2] "
              "/BitsPerSample 8",
              QByteArray::fromHex("ffffff ffff00 ff0000 ff0000")},
             {15, "", QByteArray::fromHex("ff000000ff000000ff")}}};
        QCOMPARE(layers(content + " " + kLine, parts), expected);
    }

    void colourLayers() {
        // A layer for each colour, where a line counts before a filling.
        const QByteArray content = "1 0 0 RG 1 0 0 rg 0 0 5 5 re S 0 0 5 5 re f 0 0 5 5 re B "
                                   "0 0 1 RG 0 0 5 5 re B 1 0 0 RG 0 0 5 5 re S";
        QCOMPARE(layers(content),
                 u"#ff0000 #ff0000 3 | #ff0000 filled #ff0000 1 | #0000ff #0000ff 1"_s);
        QCOMPARE(noted(content), QString());

        const Parts parts{"/ColorSpace << /none [/Separation /None /DeviceGray 11 0 R] "
                          "/pattern /Pattern >> /Pattern << /P1 11 0 R >>",
                          kPageSize,
                          {},
                          {},
                          {{11, "/PatternType 1", "0 0 1 1 re f"}}};
        // What leaves no mark is not there.
        QCOMPARE(noted("/none CS 1 SCN " + kLine, parts), u"invisible(path)x1"_s);
        QCOMPARE(layers("/none cs 1 scn 1 0 0 RG 0 0 5 5 re B", parts), u"#ff0000 #ff0000 1"_s);
        const QByteArray pattern = "/Pattern cs /P1 scn 0 0 5 5 re f";
        QCOMPARE(layers(pattern, parts), u"pattern filled #000000 1"_s);
        QCOMPARE(noted(pattern, parts), u"patternsx1"_s);
    }

    void groups() {
        const auto withOrder = [](const QByteArray& settings) {
            return Parts{"/Properties << /cut 10 0 R /draw 11 0 R /empty 12 0 R /both 13 0 R "
                         "/one 14 0 R /not 15 0 R >>",
                         kPageSize,
                         "/OCProperties << /OCGs [10 0 R 11 0 R 12 0 R] /D << " + settings +
                             " >> >>",
                         {{10, "<< /Type /OCG /Name (Cut) >>"},
                          {11, "<< /Type /OCG /Name <feff017e> >>"}, // UTF-16
                          {12, "<< /Type /OCG /Name (Empty) >>"},
                          {13, "<< /Type /OCMD /OCGs [11 0 R 10 0 R] >>"},
                          {14, "<< /Type /OCMD /OCGs 11 0 R >>"},
                          {15, "<< /Type /OCMD /OCGs 11 0 R /P /AllOff >>"}}};
        };
        const Parts plain = withOrder("/Order [10 0 R 11 0 R 12 0 R]");
        const QByteArray content = "1 0 0 RG /OC /cut BDC " + kLine +
                                   " EMC 0 0 1 RG /OC /draw BDC " + kLine + " " + kLine + " EMC";
        // The first in the list is on top.
        QCOMPARE(layers(content, plain), u"Empty #000000 0 | \u017e #0000ff 2 | Cut #ff0000 1"_s);
        QCOMPARE(noted(content, plain), QString());
        // What is on no layer is on one without a name, below.
        QCOMPARE(layers(kLine + " " + content, plain),
                 u" #000000 1 | Empty #000000 0 | \u017e #0000ff 2 | Cut #ff0000 1"_s);
        // A second colour is noted, and by colour each layer is taken apart.
        const QByteArray two =
            "/OC /cut BDC 1 0 0 RG " + kLine + " 0 1 0 RG " + kLine + " EMC " + kLine;
        QCOMPARE(noted(two, plain), u"coloursx1"_s);
        PdfOptions byColour;
        byColour.layersByColour = true;
        QCOMPARE(layers(readPdf(file(two, plain), byColour)),
                 u"Cut #ff0000 #ff0000 1 | Cut #00ff00 #00ff00 1 | #00ff00 #00ff00 1"_s);
        // Nothing on any layer of the file: by colour as well.
        QCOMPARE(layers("1 0 0 RG " + kLine, plain), u"#ff0000 #ff0000 1"_s);

        QCOMPARE(layers(content, withOrder("/OFF [10 0 R] /Locked [11 0 R]")),
                 u"Cut #ff0000 1 hidden | \u017e #0000ff 2 locked | Empty #000000 0"_s);
        QCOMPARE(layers(content, withOrder("/BaseState /OFF /ON [10 0 R]")),
                 u"Cut #ff0000 1 | \u017e #0000ff 2 hidden | Empty #000000 0 hidden"_s);
        // Titles and lists within lists.
        QCOMPARE(layers(content, withOrder("/Order [(All) [12 0 R [(Mine) 10 0 R] 11 0 R]]")),
                 u"\u017e #0000ff 2 | Cut #ff0000 1 | Empty #000000 0"_s);

        // The innermost counts, unless one around it is hidden.
        const QByteArray nested = "/OC /cut BDC /OC /draw BDC " + kLine + " EMC " + kLine + " EMC";
        QCOMPARE(layers(nested, plain), u"Empty #000000 0 | \u017e #000000 1 | Cut #000000 1"_s);
        QCOMPARE(layers(nested, withOrder("/OFF [10 0 R]")),
                 u"Cut #000000 2 hidden | \u017e #000000 0 | Empty #000000 0"_s);
        // Other marks change nothing, but have to be ended as well.
        QCOMPARE(layers("/OC /cut BDC /Span << /Lang (en) >> BDC /P BMC " + kLine + " EMC EMC " +
                            kLine + " EMC " + kLine,
                        plain),
                 u" #000000 1 | Empty #000000 0 | \u017e #000000 0 | Cut #000000 2"_s);
        QCOMPARE(noted("EMC " + kLine, plain), u"instructionsx1"_s);

        // Far more of them than any page needs.
        QCOMPARE(noted("/OC /cut BDC " + QByteArray("/P BMC ").repeated(5000) +
                           QByteArray("EMC ").repeated(5000) + kLine + " EMC " + kLine,
                       plain),
                 QString());
        // A list in itself, twice, so that following it would take forever.
        Parts endless = withOrder("/Order 20 0 R");
        endless.objects.emplace_back(20, "[20 0 R 20 0 R 10 0 R]");
        QCOMPARE(noted(content, endless), QString());
        // The colour of a layer is that of something that is on it.
        QCOMPARE(layers("/OC /cut BDC 1 0 0 RG 0 0 m 99999999999999 0 l S EMC /OC /draw BDC " +
                            kLine + " EMC",
                        plain),
                 u"Empty #000000 0 | \u017e #ff0000 1 | Cut #000000 0"_s);

        const QByteArray both = "/OC /both BDC " + kLine + " EMC";
        QCOMPARE(layers(both, plain), u"Empty #000000 0 | \u017e #000000 1 | Cut #000000 0"_s);
        QCOMPARE(noted(both, plain), u"layer_rulesx1"_s);
        QCOMPARE(noted("/OC /one BDC " + kLine + " EMC", plain), QString());
        QCOMPARE(noted("/OC /not BDC " + kLine + " EMC", plain), u"layer_rulesx1"_s);
    }

    void groupNames() {
        const auto name = [](const QByteArray& text) {
            return layers(kLine, {{},
                                  kPageSize,
                                  "/OCProperties << /OCGs [10 0 R] /D << >> >>",
                                  {{10, "<< /Type /OCG /Name " + text + " >>"}}});
        };
        // Empty layers do not count if nothing is on any.
        QCOMPARE(name("(Cut)"), u"#000000 #000000 1"_s);
        const auto used = [](const QByteArray& text) {
            const QString all = layers("/OC /a BDC " + kLine + " EMC",
                                       {"/Properties << /a 10 0 R >>",
                                        kPageSize,
                                        "/OCProperties << /OCGs [10 0 R] /D << >> >>",
                                        {{10, "<< /Type /OCG /Name " + text + " >>"}}});
            return all.chopped(int(qstrlen(" #000000 1")));
        };
        QCOMPARE(used("(Cut)"), u"Cut"_s);
        QCOMPARE(used("( Cut )"), u"Cut"_s);
        QCOMPARE(used("<fffe7e01>"), u"\u017e"_s);
        QCOMPARE(used("<efbbbfc5be>"), u"\u017e"_s);
        // Those of its own encoding, and one that is as in Latin-1.
        QCOMPARE(used("<809da0e9>"), u"\u2022\u0161\u20ac\u00e9"_s);
        QCOMPARE(used("<181f41>"), u"\u02d8\u02dcA"_s);
        QCOMPARE(used("7"), QString());
    }

    void forms() {
        const Parts parts{"/XObject << /F 10 0 R /in 11 0 R /self 12 0 R /image 13 0 R /ps 14 0 R "
                          "/clip 15 0 R /old 16 0 R /layer 17 0 R /bad 18 0 R /gone 99 0 R >> "
                          "/ColorSpace << /c /DeviceRGB >>",
                          kPageSize,
                          "/OCProperties << /OCGs [20 0 R] /D << >> >>",
                          {{20, "<< /Type /OCG /Name (Cut) >>"}},
                          {{10, "/Subtype /Form /BBox [0 0 99 99]", kLine},
                           {11,
                            "/Subtype /Form /BBox [0 0 99 99] /Matrix [2 0 0 2 0 0] "
                            "/Resources << /XObject << /F 10 0 R >> >>",
                            "1 0 0 1 3 0 cm /F Do"},
                           {12, "/Subtype /Form /BBox [0 0 99 99]", kLine + " /self Do"},
                           {13, "/Subtype /Image /Width 1 /Height 1", "x"},
                           {14, "/Subtype /PS", "x"},
                           {15, "/Subtype /Form /BBox [0 0 3 3]", kLine},
                           {16, "/Subtype /Form /BBox [0 0 99 99]", "/c CS 1 0 0 SCN " + kLine},
                           {17, "/Subtype /Form /BBox [0 0 99 99] /OC 20 0 R", kLine},
                           {18, "/Subtype /Form /BBox [0 0 99 99] /Matrix [1 2]", kLine}}};
        QCOMPARE(drawn("/F Do", parts), u"0,0 L5,0"_s);
        QCOMPARE(noted("/F Do", parts), QString());
        QCOMPARE(drawn("/F Do 1 0 0 1 0 7 cm /F Do", parts), u"0,0 L5,0; 0,7 L5,7"_s);
        QCOMPARE(drawn("1 0 0 1 0 1 cm /in Do", parts), u"6,1 L16,1"_s);
        // Colours go in, but do not come out again. Those it chooses it can take from the page.
        QCOMPARE(layers("1 0 0 RG /F Do", parts), u"#ff0000 #ff0000 1"_s);
        QCOMPARE(layers("/old Do " + kLine, parts), u"#ff0000 #ff0000 1 | #000000 #000000 1"_s);
        // Also a path that was begun outside.
        QCOMPARE(drawn("0 0 m /F Do 9 9 l S", parts), u"0,0 L5,0; 0,0 L9,9"_s);

        QCOMPARE(drawn("/self Do", parts), u"0,0 L5,0"_s);
        QCOMPARE(noted("/self Do", parts), u"recursive_form(self)x1"_s);
        QCOMPARE(noted("/gone Do /gone Do /nothing Do", parts),
                 u"missing_form(gone)x2 missing_form(nothing)x1"_s);
        QCOMPARE(noted("/image Do /ps Do", parts), u"unsupported(PS)x1 unsupported(image)x1"_s);
        QCOMPARE(noted("/clip Do", parts), u"clippedx1"_s);
        QCOMPARE(noted("/bad Do", parts), u"invalid(form)x1"_s);
        QCOMPARE(layers("/layer Do", parts), u"Cut #000000 1"_s);
        QCOMPARE(layers("/layer Do " + kLine, parts), u" #000000 1 | Cut #000000 1"_s);

        // Forms in forms, as deep as anybody could mean it.
        Parts deep{"/XObject << /F 10 0 R >>"};
        for (int i = 10; i < 40; ++i)
            deep.streams.emplace_back(i,
                                      "/Subtype /Form /Resources << /XObject << /F " +
                                          QByteArray::number(i + 1) + " 0 R >> >>",
                                      "/F Do " + kLine);
        QCOMPARE(noted("/F Do", deep), u"recursive_form(F)x1"_s);
    }

    void leftOut() {
        const Parts parts{"/Font << >>",
                          kPageSize + " /Annots [10 0 R 11 0 R 12 0 R 13 0 R]",
                          {},
                          {{10, "<< /Subtype /Stamp /AP << /N 4 0 R >> >>"},
                           {11, "<< /Subtype /Link >>"},
                           {12, "<< /Subtype /Stamp /AP << /N 4 0 R >> /F 2 >>"},
                           {13, "<< /Subtype /Popup /AP << /N 4 0 R >> >>"}}};
        QCOMPARE(noted("BT /F1 12 Tf 1 0 0 1 9 9 Tm (Hello (you) \\) S) Tj "
                       "[(a) -20 (b)] TJ (c) ' 1 2 (d) \" ET /Sh sh " +
                           kLine,
                       parts),
                 u"unsupported(annotation)x1 unsupported(shading)x1 unsupported(text)x4"_s);
        // The bytes of a picture look like the end, and like instructions.
        const QByteArray image =
            QByteArray("BI /W 2 /H 2 /BPC 8 /CS /G ID EI \x01\x02 1 1 m\n") + "xEI y EI " + kLine;
        QCOMPARE(drawn(image), u"0,0 L5,0"_s);
        QCOMPARE(noted(image), u"unsupported(image)x1"_s);
        QCOMPARE(noted("BI /W 2 /H 2 ID abcd"), u"unsupported(image)x1"_s);
        QCOMPARE(drawn("BI /W 1 ID x EI Q"), QString());
    }

    void pageBoxes_data() {
        QTest::addColumn<QByteArray>("page");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("notes");
        const auto row = [](const char* name, const QByteArray& page, const char* expected,
                            const char* notes = "") {
            QTest::newRow(name) << page << QString::fromLatin1(expected)
                                << QString::fromLatin1(notes);
        };
        // A line from 10,20 to 30,25 on a page of 100 by 50.
        const QByteArray unit = " /UserUnit 2.834645669291339 ";
        const QByteArray box = "/MediaBox [0 0 100 50]" + unit;
        row("plain", box, "10,20 L30,25");
        row("not at nought", "/MediaBox [5 7 105 57]" + unit, "5,13 L25,18");
        row("other corners", "/MediaBox [105 7 5 57]" + unit, "5,13 L25,18");
        row("cropped", box + "/CropBox [10 10 50 40]", "0,10 L20,15");
        row("cropped by more than there is", box + "/CropBox [-10 10 500 400]", "10,10 L30,15");
        row("cropped by nothing", box + "/CropBox [10 10 10 10]", "10,20 L30,25");
        row("cropped elsewhere", box + "/CropBox [200 200 300 300]", "10,20 L30,25");
        // Clockwise: what was at the left is at the top.
        row("turned", box + "/Rotate 90", "20,90 L25,70");
        row("turned twice", box + "/Rotate 180", "90,30 L70,25");
        row("turned three times", box + "/Rotate 270", "30,10 L25,30");
        row("turned back", box + "/Rotate -90", "30,10 L25,30");
        row("turned round", box + "/Rotate 360", "10,20 L30,25");
        row("turned and cropped", box + "/CropBox [10 10 50 40] /Rotate 90", "10,40 L15,20");
        row("points", "/MediaBox [0 0 100 50]", "3.5278,7.0556 L10.5833,8.8194");
        row("impossible unit", "/MediaBox [0 0 100 50] /UserUnit -1",
            "3.5278,7.0556 L10.5833,8.8194");
        row("no size", unit, "10,20 L30,25", "no_page_sizex1");
        row("flat", "/MediaBox [0 0 100 0]" + unit, "10,20 L30,25", "no_page_sizex1");
        row("only cropped", "/CropBox [10 10 50 40]" + unit, "0,10 L20,15");
        row("A4", "/MediaBox [0 0 595 842]", "3.5278,7.0556 L10.5833,8.8194", "paper_size(A4)x1");
        row("A3 lying", "/MediaBox [0 0 1190.55 841.89]", "3.5278,7.0556 L10.5833,8.8194",
            "paper_size(A3)x1");
        row("Letter turned", "/MediaBox [0 0 612 792] /Rotate 180",
            "212.3722,272.3444 L205.3167,270.5806", "paper_size(Letter)x1");
        row("nearly A4", "/MediaBox [0 0 600 842]", "3.5278,7.0556 L10.5833,8.8194");
    }
    void pageBoxes() {
        QFETCH(QByteArray, page);
        QFETCH(QString, expected);
        QFETCH(QString, notes);
        const ImportedPdf result = readPdf(file("10 20 m 30 25 l S", {{}, page}));
        QCOMPARE(drawn(result), expected);
        QCOMPARE(hobel::test::notes(result), notes);
    }

    void scale() {
        PdfOptions options;
        options.millimetresPerUnit = 10.0;
        const ImportedPdf result =
            readPdf(file("1 2 m 3 4 l S", {{}, "/MediaBox [0 0 595 842]"}), options);
        QCOMPARE(drawn(result), u"10,20 L30,40"_s);
        QCOMPARE(notes(result), u"other_units(points (1/72 in))x1"_s);
        options.millimetresPerUnit = 25.4 / 72.0;
        QCOMPARE(notes(readPdf(file(kLine, {{}, "/MediaBox [0 0 595 842]"}), options)), QString());
    }

    // The page was made around the drawing, so its size and corner mean nothing.
    void origin() {
        PdfOptions options;
        options.millimetresPerUnit = 10.0;
        options.origin = geom::Vec2{100.0, -7.0};
        QCOMPARE(
            drawn(readPdf(file("101 2 m 103 4 l S", {{}, "/MediaBox [0 0 200 200]"}), options)),
            u"10,90 L30,110"_s);
        options.millimetresPerUnit = {};
        QCOMPARE(notes(readPdf(file(kLine, {{}, "/MediaBox [0 0 595 842]"}), options)), QString());
    }

    // A page made around the drawing is no part of it, even if the file paints it.
    void wholePage() {
        const Parts page{{}, "/MediaBox [0 0 200 100]"};
        const auto read = [&](const QByteArray& content, bool isMadeAround = true) {
            PdfOptions options;
            options.millimetresPerUnit = 10.0;
            if (isMadeAround)
                options.origin = geom::Vec2{100.0, 50.0};
            return readPdf(file(content, page), options);
        };
        const QByteArray line = " 101 52 m 103 54 l S";
        const ImportedPdf painted = read("0 0 200 100 re f" + line);
        QCOMPARE(drawn(painted), u"10,20 L30,40"_s);
        QVERIFY(notes(painted).contains(u"whole_pagex1"));
        // It does not count for the size either.
        QCOMPARE(painted.bounds.width(), 20.0);
        QCOMPARE(notes(read("0.5 0.5 199 99 re S")).count(u"whole_page"), 1);
        // Two units away from the edges, on one side only, round, or with a hole.
        for (const char* const own :
             {"2 2 196 96 re f", "0 0 m 200 100 l S", "0 0 m 200 100 l 200 0 l h f",
              "0 0 200 98 re f", "2 0 198 100 re f",
              "0 50 m 0 100 0 100 100 100 c 200 100 200 100 200 50 c 200 0 200 0 100 0 c "
              "0 0 0 0 0 50 c f",
              "0 0 200 100 re 9 9 9 9 re f*"}) {
            const ImportedPdf kept = read(own);
            QVERIFY2(!notes(kept).contains(u"whole_page") && kept.layers.size() == 1, own);
        }
        // Any other page has its own size.
        QVERIFY(!notes(read("0 0 200 100 re f", false)).contains(u"whole_page"));
    }

    void fromPostScript() {
        const QByteArray open = "1 1 m 5 1 l 5 4 l ";
        const auto shape = [&](const QByteArray& end, bool closes) {
            PdfOptions options;
            options.fromPostScript = closes;
            const ImportedPdf read = readPdf(file(open + end), options);
            if (read.error || read.layers.empty())
                return u"nothing"_s;
            const auto& contours = read.layers.front().objects.front().contours;
            return u"%1 %2"_s.arg(contours.front().segments().size())
                .arg(contours.front().closed() ? u"closed"_s : u"open"_s);
        };
        QCOMPARE(shape("f", false), u"2 open"_s);
        QCOMPARE(shape("f", true), u"3 closed"_s);
        QCOMPARE(shape("f*", true), u"3 closed"_s);
        QCOMPARE(shape("1 1 l f", true), u"3 closed"_s);
        QCOMPARE(shape("h f", true), u"3 closed"_s);
        QCOMPARE(shape("S", true), u"2 open"_s);
        // Without a line more, and exactly there.
        QCOMPARE(shape("1 1 l S", true), u"3 closed"_s);
        QCOMPARE(shape("1 1 l S", false), u"3 open"_s);
        QCOMPARE(shape("1.0001 1 l S", true), u"3 open"_s);
        QCOMPARE(shape("B", true), u"2 open"_s);
    }

    // The path in the PDF then only says that there is something, and in which colour and place.
    void exactPaths() {
        const auto shapes = [](const QByteArray& content, const QByteArray& paths,
                               double within = 100.0, hobel::geom::Vec2 origin = {}) {
            PdfOptions options;
            options.fromPostScript = true;
            options.millimetresPerUnit = 1.0;
            options.origin = origin;
            options.paths = paths;
            options.pathsWithin = within;
            const ImportedPdf read = readPdf(file(content), options);
            QStringList all;
            if (read.error)
                all << read.error->code;
            for (const auto& layer : read.layers)
                for (const auto& object : layer.objects)
                    for (const auto& contour : object.contours)
                        all << u"%1 %2 from %3 %4 to %5 %6"_s.arg(contour.segments().size())
                                   .arg(contour.closed() ? u"closed"_s : u"open"_s)
                                   .arg(contour.start().x)
                                   .arg(contour.start().y)
                                   .arg(contour.segments().front().end().x)
                                   .arg(contour.segments().front().end().y);
            return all.join(u", "_s);
        };
        // 1, 2 and 4 are 8192, 16384 and 32768.
        const QByteArray open = "m 8192 8192 l 16384 8192 l 32768 8192 l 32768 32768 e\n";
        const QByteArray inPdf = "1 1 m 4 1 l 4 4 l ";
        const auto marked = [&](int from, const QByteArray& paints) {
            return "/HobelPath" + QByteArray::number(from) + " BMC " + inPdf + paints + " EMC ";
        };
        const QString kept = u"3 open from 1 1 to 2 1"_s;
        QCOMPARE(shapes(marked(0, "f"), open), kept);
        QCOMPARE(shapes(marked(0, "f*"), open), kept);
        QCOMPARE(shapes(marked(0, "S"), open), kept);
        QCOMPARE(shapes("/HobelPath0 BMC 11 6 m 14 6 l 14 9 l f EMC", open, 0.001, {10, 5}), kept);
        // Only if it is at the same place, as a form is written once and used several times.
        QCOMPARE(shapes(marked(0, "f"), open, 0.001), kept);
        const auto moved = [&](const QByteArray& by) {
            return "/HobelPath0 BMC q 1 0 0 1 " + by + " cm " + inPdf + "S Q EMC ";
        };
        QCOMPARE(shapes(moved("0.0005 0"), open, 0.001), kept);
        for (const char* const by : {"0.002 0", "0 0.002", "-0.002 0", "0 -0.002", "100 0"})
            QVERIFY(shapes(moved(by), open, 0.001).startsWith(u"2 open from "_s));
        QCOMPARE(shapes(moved("0 0") + moved("3 0") + moved("0 0"), open, 0.001),
                 kept + u", 2 open from 4 1 to 7 1, "_s + kept);
        // Closed, or ending where it begins, and several in one.
        QCOMPARE(shapes(marked(0, "f"), "m 0 0 l 8192 0 l 8192 8192 h e\n"),
                 u"3 closed from 0 0 to 1 0"_s);
        QCOMPARE(shapes(marked(0, "S"), "m 0 0 l 8192 0 l 8192 8192 l 0 0 e\n"),
                 u"3 closed from 0 0 to 1 0"_s);
        QCOMPARE(shapes(marked(0, "S"), "m 0 0 l 8192 0 l 8192 8192 l 0 1 e\n"),
                 u"3 open from 0 0 to 1 0"_s);
        QCOMPARE(shapes(marked(0, "f"), "m 0 0 c 8192 0 8192 8192 0 8192 m -8192 0 l 0 0 h e\n"),
                 u"1 open from 0 0 to 0 1, 2 closed from -1 0 to 0 0"_s);
        // Not in a form: it is written once and may be turned about its own middle.
        {
            PdfOptions options;
            options.fromPostScript = true;
            options.millimetresPerUnit = 1.0;
            options.origin = hobel::geom::Vec2{};
            options.paths = open;
            options.pathsWithin = 100.0;
            const Parts parts{"/XObject << /F 10 0 R >>",
                              kPageSize,
                              {},
                              {},
                              {{10, "/Subtype /Form /BBox [0 0 99 99]", marked(0, "S")}}};
            QCOMPARE(::drawn(readPdf(file("/F Do", parts), options)), u"1,1 L4,1 L4,4"_s);
        }
        // Each finds its own, and what has no mark is as it is without.
        QCOMPARE(shapes(marked(int(open.size()), "S") + marked(0, "S") + inPdf + "f",
                        open + "m 0 0 l 8192 0 e\n"),
                 u"1 open from 0 0 to 1 0, 3 open from 1 1 to 2 1, 3 closed from 1 1 to 4 1"_s);
        // Painted in two pieces.
        QCOMPARE(shapes("/HobelPath0 BMC " + inPdf + "S " + inPdf + "S EMC", open), kept);
        QCOMPARE(shapes("/HobelPath0 BMC 1 1 m 4 1 l S 4 1 m 4 4 l S EMC", open, 0.001),
                 u"1 open from 1 1 to 4 1, 1 open from 4 1 to 4 4"_s);
        // Not painted at all.
        QCOMPARE(shapes(marked(0, "n") + inPdf + "S", open), u"2 open from 1 1 to 4 1"_s);
        // Marks and paths that are none.
        const QString own = u"3 closed from 1 1 to 4 1"_s;
        for (const char* const mark : {"HobelPath", "HobelPath-1", "HobelPath9999", "HobelPathx",
                                       "HobelPath99999999999999999999", "Hobel", "HobelPath 0"})
            QCOMPARE(shapes("/" + QByteArray(mark) + " BMC " + inPdf + "f EMC", open), own);
        for (const char* const path :
             {"m", "m ", "m 1", "m 1 ", "m 1 2", "m 1 2 ", "e", "l 1 2 e\n", "m 1 2 l 3 e\n",
              "m 1 2 l 3 x e\n", "m 1 2 c 3 4 5 6 e\n", "m 0 0 l 9 9 z e\n", "m 0 0 l 9 9",
              "m 0 0 l 9 9 ", "h e\n", "m 0 0 l 99999999999999999999 9 e\n"})
            QCOMPARE(shapes(marked(0, "f"), path), own);
        QCOMPARE(shapes(marked(0, "f"), {}), own);
    }

    // The same long path again and again would keep the reader busy for days.
    void exactPathsAreWork() {
        PdfOptions options;
        options.fromPostScript = true;
        QByteArray path = "m 0 0 ";
        for (int i = 0; i < 1000; ++i)
            path += "l 1 1 l 0 0 ";
        path += "e\n";
        options.mostWork = 200'000;
        const QByteArray once = "/HobelPath0 BMC 1 1 m 2 2 l S EMC ";
        // Also one at another place and a damaged one, which are not used.
        for (const double within : {100.0, 0.001})
            for (const QByteArray& paths : {path, path.chopped(2) + "x"}) {
                options.pathsWithin = within;
                options.paths = paths;
                QVERIFY(!readPdf(file(once.repeated(5)), options).error);
                const ImportedPdf read = readPdf(file(once.repeated(100)), options);
                QVERIFY(read.error);
                QCOMPARE(read.error->code, u"limit"_s);
            }
    }

    void severalPages() {
        Pdf pdf;
        pdf.object(1, "<< /Type /Catalog /Pages 2 0 R /OCProperties << /OCGs [20 0 R 21 0 R] "
                      "/D << >> >> >>");
        // What the pages have in common is said once.
        pdf.object(2, "<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 3 /MediaBox [0 0 100 100]"
                      " /Resources << /Properties << /a 20 0 R >> >> /Rotate 90 >>");
        pdf.object(3,
                   "<< /Type /Page /Parent 2 0 R /Contents 4 0 R /UserUnit 2.834645669291339 >>");
        pdf.stream(4, "/OC /a BDC 10 0 m 20 0 l S EMC");
        pdf.object(5, "<< /Type /Pages /Parent 2 0 R /Kids [6 0 R 7 0 R] /Count 2 /Rotate 0 >>");
        pdf.object(
            6, "<< /Type /Page /Parent 5 0 R /Contents [8 0 R 9 0 R] /UserUnit 2.834645669291339 "
               "/Resources << /Properties << /b 21 0 R >> >> >>");
        pdf.object(7, "<< /Type /Page /Parent 5 0 R >>");
        pdf.stream(8, "/OC /b BDC 1 0 m");
        pdf.stream(9, "2 0 l S EMC");
        pdf.object(20, "<< /Type /OCG /Name (A) >>");
        pdf.object(21, "<< /Type /OCG /Name (B) >>");
        const QByteArray bytes = pdf.finish();
        const auto page = [&](qint64 number) {
            PdfOptions options;
            options.page = number;
            return readPdf(bytes, options);
        };
        QCOMPARE(page(1).pages, 3);
        QCOMPARE(shapes(page(1)), u"A: 0,90 L0,80"_s);
        QCOMPARE(layers(page(1)), u"A #000000 1"_s); // B is not on this page
        QCOMPARE(shapes(page(2)), u"B: 1,0 L2,0"_s);
        QCOMPARE(layers(page(3)), QString());
        QCOMPARE(notes(page(3)), QString());
        for (const qint64 number : {-1, 0, 4}) {
            QCOMPARE(shapes(page(number)), u"error no_such_page"_s);
            QCOMPARE(page(number).pages, 3);
        }
    }

    void compressedFiles() {
        // The newer way: objects in a stream, and the table as one, too.
        const QByteArray catalog = "<< /Type /Catalog /Pages 2 0 R >>";
        const QByteArray pages = "<< /Type /Pages /Kids [3 0 R] /Count 1 >>";
        const QByteArray page = "<< /Type /Page /Parent 2 0 R /Contents 4 0 R " + kPageSize + " >>";
        const QByteArray numbers = "1 0 2 " + QByteArray::number(catalog.size() + 1) + " 3 " +
                                   QByteArray::number(catalog.size() + pages.size() + 2) + " ";
        const QByteArray inside = numbers + catalog + "\n" + pages + "\n" + page;
        for (const bool isDamaged : {false, true}) {
            Pdf pdf;
            pdf.stream(4, flate("1 2 m 3 4 l S"), "/Filter /FlateDecode");
            pdf.stream(5, flate(inside),
                       "/Type /ObjStm /N 3 /First " + QByteArray::number(numbers.size()) +
                           " /Filter /FlateDecode");
            const qsizetype at = pdf.bytes.size();
            QByteArray table;
            const auto entry = [&](int kind, qsizetype second, int third) {
                table += big(quint32(kind), 1) + big(quint32(second), 3) + big(quint32(third), 1);
            };
            entry(0, 0, 0);
            entry(2, 5, 0);
            entry(2, 5, 1);
            entry(2, 5, 2);
            entry(1, pdf.places[0].second, 0);
            entry(1, pdf.places[1].second, 0);
            entry(1, at, 0);
            // Each row with the difference to the one above, as programs write it.
            QByteArray packed;
            for (qsizetype row = 0; row < 7; ++row) {
                packed += '\x02';
                for (qsizetype i = 0; i < 5; ++i)
                    packed += static_cast<char>(table[5 * row + i] -
                                                (row > 0 ? table[5 * (row - 1) + i] : 0));
            }
            pdf.stream(6, flate(packed),
                       "/Type /XRef /W [1 3 1] /Size 7 /Root 1 0 R /Filter /FlateDecode "
                       "/DecodeParms << /Predictor 12 /Columns 5 >>");
            pdf.bytes += "startxref\n" + QByteArray::number(isDamaged ? at + 9 : at) + "\n%%EOF";
            const ImportedPdf result = readPdf(pdf.bytes);
            QCOMPARE(drawn(result), u"1,2 L3,4"_s);
            QCOMPARE(notes(result), isDamaged ? u"repairedx1"_s : QString());
            // Without the table nothing says which of them is the catalogue.
            const ImportedPdf cut = readPdf(pdf.bytes.first(at));
            QCOMPARE(drawn(cut), u"1,2 L3,4"_s);
            QCOMPARE(notes(cut), u"repairedx1"_s);
        }
    }

    void changedFiles() {
        // A new version of an object is put at the end, with a table of its own.
        const QByteArray old = file("1 2 m 3 4 l S");
        const qsizetype table = old.lastIndexOf("xref\n0 1");
        const auto changed = [&](const QByteArray& row, const QByteArray& extra = {}) {
            QByteArray bytes = old;
            const qsizetype at = bytes.size();
            bytes += "4 0 obj\n<< /Length 13 >>\nstream\n5 6 m 7 8 l S\nendstream\nendobj\n";
            const qsizetype next = bytes.size();
            bytes += "xref\n4 1\n" +
                     (row.isEmpty() ? QByteArray::number(at).rightJustified(10, '0') + " 00000 n \n"
                                    : row) +
                     "trailer\n<< /Size 9 /Root 1 0 R /Prev " + QByteArray::number(table) + extra +
                     " >>\nstartxref\n" + QByteArray::number(next) + "\n%%EOF\n";
            return bytes;
        };
        QCOMPARE(drawn(readPdf(changed({}))), u"5,6 L7,8"_s);
        QCOMPARE(notes(readPdf(changed({}))), QString());
        // Deleted, so that the old one does not count any more.
        const ImportedPdf deleted = readPdf(changed("0000000000 00001 f \n"));
        QCOMPARE(drawn(deleted), QString());
        QCOMPARE(notes(deleted), u"damaged_partsx1"_s);
    }

    // A page with a table that is a stream.
    static QByteArray withTableStream(const QByteArray& widths, bool hasKinds) {
        Pdf pdf;
        pdf.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        pdf.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        pdf.object(3, "<< /Type /Page /Contents 4 0 R " + kPageSize + " >>");
        pdf.stream(4, "1 2 m 3 4 l S");
        const qsizetype at = pdf.bytes.size();
        QByteArray table;
        for (const auto& [number, place] : pdf.places)
            table += (hasKinds ? big(1, 1) : QByteArray()) + big(quint32(place), 3);
        pdf.stream(5, table, "/Type /XRef /Index [1 4] /Size 5 /Root 1 0 R /W " + widths);
        return pdf.bytes + "startxref\n" + QByteArray::number(at) + "\n%%EOF\n";
    }

    void tableStreams() {
        const QByteArray first = withTableStream("[1 3 0]", true);
        QCOMPARE(drawn(readPdf(first)), u"1,2 L3,4"_s);
        QCOMPARE(notes(readPdf(first)), QString());
        // Without the kind, all are of the usual one.
        const QByteArray plain = withTableStream("[0 3 0]", false);
        QCOMPARE(drawn(readPdf(plain)), u"1,2 L3,4"_s);
        QCOMPARE(notes(readPdf(plain)), QString());

        // Changed: only the new object is in the new table, which counts before the old one.
        const qsizetype table = first.indexOf("5 0 obj");
        Pdf pdf(first);
        pdf.stream(4, "5 6 m 7 8 l S");
        const qsizetype at = pdf.bytes.size();
        pdf.stream(6, big(1, 1) + big(quint32(pdf.places[0].second), 3),
                   "/Type /XRef /Index [4 1] /Size 7 /Root 1 0 R /W [1 3 0] /Prev " +
                       QByteArray::number(table));
        const ImportedPdf changed =
            readPdf(pdf.bytes + "startxref\n" + QByteArray::number(at) + "\n%%EOF\n");
        QCOMPARE(drawn(changed), u"5,6 L7,8"_s);
        QCOMPARE(notes(changed), QString());
    }

    void tablesForOldPrograms() {
        // The table says that 4 is deleted, and the stream beside it where it really is.
        const QByteArray inside = "4 0 << /Length 0 >>";
        Pdf pdf;
        pdf.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        pdf.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        pdf.stream(5, "1 2 m 3 4 l S");
        pdf.stream(6, "3 0 << /Type /Page /Contents 5 0 R " + kPageSize + " >>",
                   "/Type /ObjStm /N 1 /First 4");
        const qsizetype beside = pdf.bytes.size();
        pdf.stream(7, big(2, 1) + big(6, 3) + big(0, 1),
                   "/Type /XRef /Index [3 1] /Size 8 /W [1 3 1]");
        pdf.places.pop_back();
        QByteArray bytes = pdf.finish("/Root 1 0 R /XRefStm " + QByteArray::number(beside));
        bytes.replace("xref\n0 1\n0000000000 65535 f \n",
                      "xref\n0 1\n0000000000 65535 f \n3 1\n0000000000 65535 f \n");
        const ImportedPdf result = readPdf(bytes);
        QCOMPARE(drawn(result), u"1,2 L3,4"_s);
        QCOMPARE(notes(result), QString());
    }

    void circles() {
        // A table before itself.
        QByteArray table = file("1 2 m 3 4 l S");
        const qsizetype at = table.lastIndexOf("xref\n0 1");
        table.replace("/Size 1000", "/Prev " + QByteArray::number(at));
        QCOMPARE(drawn(readPdf(table)), u"1,2 L3,4"_s);
        QCOMPARE(notes(readPdf(table)), QString());

        // Pages that are above themselves.
        Pdf tree;
        tree.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        tree.object(2, "<< /Type /Pages /Kids [2 0 R 3 0 R 2 0 R] /Count 1 >>");
        tree.object(3, "<< /Type /Page /Contents 4 0 R " + kPageSize + " >>");
        tree.stream(4, "1 2 m 3 4 l S");
        const ImportedPdf pages = readPdf(tree.finish());
        QCOMPARE(drawn(pages), u"1,2 L3,4"_s);
        QCOMPARE(pages.pages, 1);

        // A stream whose length is itself, and references to nothing but each other.
        QByteArray length = file("1 2 m 3 4 l S");
        length.replace("/Length 13 ", "/Length 4 0 R");
        QCOMPARE(drawn(readPdf(length)), u"1,2 L3,4"_s);
        QCOMPARE(
            noted(kLine, {{}, kPageSize + " /Rotate 10 0 R", {}, {{10, "11 0 R"}, {11, "10 0 R"}}}),
            QString());
    }

    void damagedFiles() {
        const QByteArray whole = file("1 2 m 3 4 l S");
        const auto check = [](const QByteArray& bytes, const QString& expected = u"1,2 L3,4"_s) {
            const ImportedPdf result = readPdf(bytes);
            QCOMPARE(drawn(result), expected);
            QCOMPARE(notes(result), u"repairedx1"_s);
        };
        check(whole.first(whole.lastIndexOf("xref\n0 1"))); // cut off
        QByteArray moved = whole;
        check(moved.insert(moved.indexOf("2 0 obj"), "% a line that a program put here\n"));
        QByteArray wrong = whole;
        check(wrong.replace("startxref\n", "startxref\n9"));
        QByteArray length = whole;
        length.replace("/Length 13", "/Length 99");
        QCOMPARE(drawn(readPdf(length)), u"1,2 L3,4"_s);
        length.replace("/Length 99", "/Length 3 ");
        QCOMPARE(drawn(readPdf(length)), u"1,2 L3,4"_s);

        // Something in front of the header, from which the places count.
        const ImportedPdf later = readPdf("From: somebody\n\n" + whole);
        QCOMPARE(drawn(later), u"1,2 L3,4"_s);
        QCOMPARE(notes(later), QString());

        // Cut off within the content.
        check(whole.first(whole.indexOf("endstream")));
        // What is written twice counts the last time.
        check(
            whole.first(whole.lastIndexOf("xref\n0 1")).replace("1 2 m 3 4 l S", "5 6 m 7 8 l S") +
            whole.sliced(whole.indexOf("4 0 obj"),
                         whole.lastIndexOf("xref\n0 1") - whole.indexOf("4 0 obj")));
        // A stream can hold text that looks like an object.
        Parts parts;
        parts.streams = {{10, "", "4 0 obj\n<< /Length 13 >>\nstream\n5 6 m 7 8 l S"},
                         {11, "/Length 12 0 R", "4 0 obj\n<< >>\nendobj"}};
        const QByteArray looksLike = file("1 2 m 3 4 l S", parts);
        check(looksLike.first(looksLike.lastIndexOf("xref\n0 1")));

        // Without a table the catalogue has to be found, on which the size of the page hangs.
        Pdf pdf;
        const auto pages = [&](const QByteArray& top) {
            pdf.object(1, "<< /Type /Catalog " + top + " >>");
            pdf.object(2, "<< /Type /Pages /Kids [6 0 R 3 0 R] /Count 2 " + kPageSize + " >>");
            pdf.object(3, "<< /Type /Page /Contents 4 0 R /UserUnit 2.834645669291339 >>");
            pdf.stream(4, "1 2 m 3 4 l S");
            pdf.object(6, "<< /Type /Page /Contents 7 0 R /UserUnit 2.834645669291339 >>");
            pdf.stream(7, "5 6 m 7 8 l S");
            return std::exchange(pdf.bytes, "%PDF-1.7\n");
        };
        check(pages("/Pages 2 0 R"), u"5,6 L7,8"_s);
        // The tree is gone. The pages come in the order of their numbers, without a size.
        const ImportedPdf treeless = readPdf(pages(""));
        QCOMPARE(treeless.pages, 2);
        QCOMPARE(drawn(treeless), u"1,2 L3,4"_s);
        QCOMPARE(notes(treeless), u"no_page_sizex1 repairedx1"_s);

        // Only the second page is not where the table says.
        pdf = Pdf();
        pdf.bytes = pages("/Pages 2 0 R");
        for (auto& [number, place] : pdf.places)
            if (number == 3)
                place += 3;
        const QByteArray misplaced = pdf.finish();
        for (const auto& [page, expected] : {std::pair(1, u"5,6 L7,8"_s), {2, u"1,2 L3,4"_s}}) {
            PdfOptions options;
            options.page = page;
            const ImportedPdf second = readPdf(misplaced, options);
            QCOMPARE(second.pages, 2);
            QCOMPARE(drawn(second), expected);
            QCOMPARE(notes(second), u"repairedx1"_s);
        }
        // And one that has another object where it should be.
        pdf = Pdf();
        Pdf other;
        other.bytes = pages("/Pages 2 0 R");
        other.places = pdf.places;
        for (auto& [number, place] : other.places)
            place = other.bytes.indexOf(QByteArray::number(number == 4 ? 7 : number) + " 0 obj");
        const ImportedPdf wrongOne = readPdf(other.finish(), [] {
            PdfOptions options;
            options.page = 2;
            return options;
        }());
        QCOMPARE(drawn(wrongOne), u"1,2 L3,4"_s);
        QCOMPARE(notes(wrongOne), u"repairedx1"_s);

        // Damaged in the middle of the packed content: what comes before it is there.
        QByteArray content;
        for (int i = 0; i < 2000; ++i)
            content +=
                QByteArray::number(i % 97) + " " + QByteArray::number(i * 7 % 91) + " m 5 5 l S\n";
        const QByteArray packed = flate(content);
        Pdf cut;
        cut.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        cut.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        cut.object(3, "<< /Type /Page /Contents 4 0 R " + kPageSize + " >>");
        cut.stream(4, packed.first(packed.size() / 2), "/Filter /FlateDecode");
        const ImportedPdf half = readPdf(cut.finish());
        QVERIFY(!half.error);
        QVERIFY(half.layers.size() == 1);
        QVERIFY(half.layers[0].objects.size() > 100 && half.layers[0].objects.size() < 1900);
        QVERIFY(notes(half).contains(u"damaged_partsx1"));
    }

    void refused() {
        const auto code = [](const QByteArray& bytes) { return shapes(readPdf(bytes)); };
        QCOMPARE(code(""), u"error not_pdf"_s);
        QCOMPARE(code("<svg/>"), u"error not_pdf"_s);
        QCOMPARE(code("%PDF-1.7\n"), u"error damaged"_s);
        Pdf empty;
        empty.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        empty.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
        QCOMPARE(code(empty.finish()), u"error damaged"_s);
        Pdf secret;
        secret.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        secret.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        secret.object(3, "<< /Type /Page >>");
        secret.object(9, "<< /Filter /Standard /V 1 /R 2 >>");
        QCOMPARE(code(secret.finish("/Root 1 0 R /Encrypt 9 0 R")), u"error encrypted"_s);
    }

    void filters() {
        const QByteArray content = "1 2 m 3 4 l S";
        const auto packed = [](const QByteArray& filter, const QByteArray& bytes) {
            Pdf pdf;
            pdf.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
            pdf.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
            pdf.object(3, "<< /Type /Page /Contents 4 0 R " + kPageSize + " >>");
            pdf.stream(4, bytes, "/Filter " + filter);
            const ImportedPdf result = readPdf(pdf.finish());
            return drawn(result) + u'|' + notes(result);
        };
        const QString good = u"1,2 L3,4|"_s;
        QCOMPARE(packed("/FlateDecode", flate(content)), good);
        QCOMPARE(packed("[/Fl]", flate(content)), good);
        QCOMPARE(packed("/ASCIIHexDecode", content.toHex(' ') + ">"), good);
        QCOMPARE(packed("[/AHx /Fl]", flate(content).toHex() + ">"), good);
        QCOMPARE(packed("/RunLengthDecode", "\x0c" + content + "\x80"), good);
        // From Python's base64 module.
        QCOMPARE(packed("/ASCII85Decode", "0d&4oD'1VW1a$TW;Z~>"), good);
        // Each with what it needs to know, alone or in a list.
        const QByteArray up = "\x02" + content;
        const QByteArray wanted = "<< /Predictor 12 /Columns 13 >>";
        QCOMPARE(packed("/FlateDecode /DecodeParms " + wanted, flate(up)), good);
        QCOMPARE(packed("/FlateDecode /DecodeParms [" + wanted + "]", flate(up)), good);
        QCOMPARE(packed("[/AHx /Fl] /DecodeParms [null " + wanted + "]", flate(up).toHex() + ">"),
                 good);
        const QByteArray longer = content + QByteArray(600, ' ') + "5 6 m 7 8 l S";
        const QString both = u"1,2 L3,4; 5,6 L7,8|"_s;
        QCOMPARE(packed("/LZWDecode", lzw(longer, true)), both);
        QCOMPARE(packed("/LZWDecode /DecodeParms << /EarlyChange 0 >>", lzw(longer, false)), both);
        // The other way to end the line before the bytes.
        QByteArray lines = file(flate(content), {{}, kPageSize});
        lines.replace("stream\nx", "stream\r\nx").replace(" /Resources", "/Resources");
        lines.replace("/Length ", "/Filter /Fl /Length ");
        QCOMPARE(drawn(readPdf(lines)), u"1,2 L3,4"_s);

        QCOMPARE(packed("/Crypt2", content), u"|damaged_partsx1"_s);
        QCOMPARE(packed("/DCTDecode", content), u"|damaged_partsx1"_s);
    }

    void limits() {
        const QByteArray bytes = file("0 0 m 1 0 l 2 0 l S 0 0 m 1 0 l S");
        PdfOptions options;
        options.mostBytes = bytes.size();
        options.mostObjects = 2;
        options.mostSegments = 3;
        QCOMPARE(drawn(readPdf(bytes, options)), u"0,0 L1,0 L2,0; 0,0 L1,0"_s);
        --options.mostBytes;
        ImportedPdf result = readPdf(bytes, options);
        QCOMPARE(shapes(result), u"error limit"_s);
        QCOMPARE(result.error->measured, bytes.size());
        QCOMPARE(result.error->allowed, bytes.size() - 1);
        ++options.mostBytes;
        --options.mostObjects;
        QCOMPARE(shapes(readPdf(bytes, options)), u"error limit"_s);
        ++options.mostObjects;
        --options.mostSegments;
        result = readPdf(bytes, options);
        QCOMPARE(shapes(result), u"error limit"_s);
        // The limit of the drawing, not what the objects before have left of it.
        QCOMPARE(result.error->measured, 3);
        QCOMPARE(result.error->allowed, 2);
        // Before a path is painted, too.
        QCOMPARE(shapes(readPdf(file("0 0 m 1 0 l 2 0 l 3 0 l n"), options)), u"error limit"_s);

        // Ten forms of ten uses each: small files can hold very large drawings.
        Parts parts;
        parts.resources = "/XObject << /F 10 0 R >>";
        for (int i = 0; i < 10; ++i)
            parts.streams.emplace_back(10 + i,
                                       "/Subtype /Form /Resources << /XObject << /F " +
                                           QByteArray::number(11 + i) + " 0 R >> >>",
                                       i == 9 ? kLine : QByteArray("/F Do ").repeated(10));
        QElapsedTimer timer;
        timer.start();
        PdfOptions work;
#ifdef __SANITIZE_ADDRESS__
        work.mostWork /= 16; // All of it takes more than four minutes there.
#endif
        QCOMPARE(shapes(readPdf(file("/F Do", parts), work)), u"error limit"_s);
#ifdef __SANITIZE_ADDRESS__
        constexpr int kMost = 180'000;
#else
        constexpr int kMost = 60'000;
#endif
        QVERIFY2(timer.elapsed() < kMost, qPrintable(QString::number(timer.elapsed())));
        // And packed ones very much text.
        PdfOptions small;
        small.mostWork = 100'000;
        Pdf pdf;
        pdf.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        pdf.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        pdf.object(3, "<< /Type /Page /Contents 4 0 R " + kPageSize + " >>");
        pdf.stream(4, flate(QByteArray(200'000, ' ')), "/Filter /FlateDecode");
        QCOMPARE(shapes(readPdf(pdf.finish(), small)), u"error limit"_s);
        // Many that are small enough one by one.
        Pdf several;
        several.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
        several.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        several.object(3, "<< /Type /Page /Contents [4 0 R 4 0 R 4 0 R] " + kPageSize + " >>");
        several.stream(4, flate(QByteArray(40'000, ' ')), "/Filter /FlateDecode");
        result = readPdf(several.finish(), small);
        QCOMPARE(shapes(result), u"error limit"_s);
        QVERIFY2(result.error->message.contains(u"unpacks"), qPrintable(result.error->message));
        // Empty forms cost something, too.
        const Parts empty{
            "/XObject << /F 10 0 R >>", kPageSize, {}, {}, {{10, "/Subtype /Form", {}}}};
        QCOMPARE(shapes(readPdf(file(QByteArray("/F Do ").repeated(1000), empty), small)),
                 u"error limit"_s);
        // Objects take far more memory than their text.
        const Parts large{{}, kPageSize + " /Annots [" + QByteArray("0 ").repeated(10'000) + "]"};
        QCOMPARE(shapes(readPdf(file(kLine, large), small)), u"error limit"_s);
    }

    void damagedCopies() {
        const Parts parts{"/XObject << /F 10 0 R >> /Properties << /a 11 0 R >> "
                          "/ColorSpace << /c [/Separation /Cut /DeviceRGB "
                          "<< /FunctionType 2 /Domain [0 1] /C0 [1 1 1] /C1 [1 0 0] /N 1 >>] >>",
                          kPageSize,
                          "/OCProperties << /OCGs [11 0 R] /D << /Order [11 0 R] >> >>",
                          {{11, "<< /Type /OCG /Name (A) >>"}},
                          {{10, "/Subtype /Form /BBox [0 0 50 50]", "/c CS 1 SCN " + kLine}}};
        const QByteArray whole = file(
            "/OC /a BDC q 1 0 0 1 9 9 cm /F Do Q EMC 1 1 5 5 re W n [1 2] 0 d " + kLine, parts);
        QVERIFY(!readPdf(whole).error);
        for (qsizetype length = 0; length < whole.size(); ++length)
            readPdf(whole.first(length));
        std::mt19937 random(20261223);
        const auto below = [&](qsizetype limit) {
            return qsizetype(random() % static_cast<unsigned long>(limit));
        };
        PdfOptions options;
        options.mostWork = 4 << 20;
        for (int round = 0; round < 6000; ++round) {
            QByteArray copy = whole;
            for (qsizetype i = below(4); i >= 0; --i) {
                const qsizetype at = below(copy.size());
                switch (below(4)) {
                case 0:
                    copy[at] = static_cast<char>(random() & 0xffU);
                    break;
                case 1: // numbers stay numbers
                    if (copy[at] >= '0' && copy[at] <= '9')
                        copy[at] = static_cast<char>('0' + below(10));
                    break;
                case 2:
                    copy.remove(at, below(30));
                    break;
                default:
                    copy.insert(at, copy.sliced(below(at + 1))
                                        .first(std::min<qsizetype>(30, copy.size() - at)));
                    break;
                }
            }
            const ImportedPdf result = readPdf(copy, options);
            QVERIFY(!result.error || result.layers.empty());
        }
    }
};

HOBEL_TEST_MAIN(TestPdf)
#include "tst_pdf.moc"
