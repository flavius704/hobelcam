// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of what reads DXF, SVG and PDF files (M2-01, M2-02, M2-10): small files
// that took minutes or never came to an end, and arcs that became whole circles.
#include "io/dxf_read.h"
#include "io/pdf_read.h"
#include "io/svg_read.h"
#include "support/imported_text.h"
#include "support/peak_memory.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QStringConverter>
#include <QTest>

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

using namespace hobel;
using namespace hobel::io;
using namespace hobel::test;
using namespace Qt::StringLiterals;

namespace {

// Far more than any of these files needs, also with a sanitizer on a busy machine.
constexpr std::chrono::seconds kPatience{hobel::test::kIsSanitized ? 120 : 20};

// What the readers take by default. With the sanitizers less work is allowed, as only the time
// depends on it: the limit is met in the same places.
template <typename Options> Options asByDefault() {
    Options options;
    if (hobel::test::kIsSanitized)
        options.mostWork /= 16;
    return options;
}

// Whether the reader comes to an end. One that does not is left behind, as nothing can stop it.
bool ends(const std::function<void()>& read) {
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> end = done->get_future();
    std::thread([read, done] {
        read();
        done->set_value();
    }).detach();
    return end.wait_for(kPatience) == std::future_status::ready;
}

using Objects = std::vector<std::pair<int, QByteArray>>;

// With a correct table. An object that ends in "~" lacks its "endobj".
QByteArray pdfOf(const Objects& objects) {
    QByteArray out = "%PDF-1.7\n";
    QByteArray table;
    for (const auto& [number, body] : objects) {
        table += QByteArray::number(number) + " 1\n" +
                 QByteArray::number(out.size()).rightJustified(10, '0') + " 00000 n \n";
        out += QByteArray::number(number) + " 0 obj\n";
        out += body.endsWith('~') ? body.chopped(1) + '\n' : body + "\nendobj\n";
    }
    const QByteArray start = QByteArray::number(out.size());
    return out + "xref\n" + table + "trailer\n<</Root 1 0 R>>\nstartxref\n" + start + "\n%%EOF\n";
}

QByteArray streamOf(const QByteArray& content) {
    return "<</Length " + QByteArray::number(content.size()) + ">>stream\n" + content +
           "\nendstream";
}

QByteArray repeated(int count, const std::function<QByteArray(int)>& part) {
    QByteArray all;
    for (int i = 0; i < count; ++i)
        all += part(i);
    return all;
}

QByteArray svgOf(const QByteArray& attributes, const QByteArray& content) {
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10mm\" height=\"10mm\" "
           "viewBox=\"0 0 10 10\"" +
           attributes + '>' + content + "</svg>";
}

QByteArray dxfOf(const QByteArray& entities) {
    return "0\nSECTION\n2\nENTITIES\n" + entities + "0\nENDSEC\n0\nEOF\n";
}

Imported dxf(const QByteArray& entities) {
    DxfOptions options;
    options.millimetresPerUnit = 1.0;
    return readDxf(dxfOf(entities), options);
}

} // namespace

class ReviewM2Readers : public QObject {
    Q_OBJECT

private slots:
    // The kids of a page tree can be written in place, so they have no number to know them by.
    void treeInItself() {
        const QByteArray file = pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                                       {2, "<</Type/Pages/Kids 3 0 R>>"},
                                       {3, "[<</Kids 3 0 R>>]"}});
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // Each object reaches to the end of the file, and what it costs is counted only afterwards.
    void objectsWithoutEnd() {
        constexpr int kCount = 12000;
        const QByteArray kids =
            repeated(kCount, [](int i) { return QByteArray::number(i + 10) + " 0 R "; });
        Objects objects{{1, "<</Type/Catalog/Pages 2 0 R>>"},
                        {2, "<</Type/Pages/Kids[" + kids + "]>>"}};
        for (int i = 0; i < kCount; ++i)
            objects.emplace_back(i + 10, "[~");
        const QByteArray file = pdfOf(objects);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // One long list, gone through again for every name it has.
    void layerRuleWithManyNames() {
        constexpr int kCount = 1500;
        const auto name = [](int i) { return "/P" + QByteArray::number(i); };
        const QByteArray names = repeated(kCount, [&](int i) { return name(i) + " 6 0 R"; });
        const QByteArray content =
            repeated(kCount, [&](int i) { return "/OC" + name(i) + " BDC EMC\n"; });
        const QByteArray file =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R/OCProperties<</OCGs[8 0 R]>>>>"},
                   {2, "<</Type/Pages/Kids[3 0 R]>>"},
                   {3, "<</Type/Page/Contents 4 0 R/Resources<</Properties<<" + names + ">>>>>>"},
                   {4, streamOf(content)},
                   {6, "<</Type/OCMD/OCGs 7 0 R>>"},
                   {7, '[' + QByteArray("0 ").repeated(1'000'000) + ']'},
                   {8, "<</Type/OCG/Name(a)>>"}});
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // Each name of a colour space reads its function again, and keeps what it has read. This is
    // read to its end, so a lower limit would test something else.
    void coloursWithLongLists() {
        const auto name = [](int i) { return "/C" + QByteArray::number(i); };
        const QByteArray names = repeated(600, [&](int i) { return name(i) + " 5 0 R"; });
        const QByteArray content = repeated(600, [&](int i) { return name(i) + " cs\n"; });
        const QByteArray file =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                   {2, "<</Type/Pages/Kids[3 0 R]>>"},
                   {3, "<</Type/Page/Contents 4 0 R/Resources<</ColorSpace<<" + names + ">>>>>>"},
                   {4, streamOf(content)},
                   {5, "[/Separation/Red/DeviceGray 6 0 R]"},
                   {6, "<</FunctionType 2/Domain[0 1]/N 1/C1[" +
                           QByteArray("1 ").repeated(1'000'000) + "]>>"}});
        QVERIFY(ends([file] { readPdf(file, {}); }));
    }

    void functionsOfPieces() {
        const auto name = [](int i) { return "/C" + QByteArray::number(i); };
        const QByteArray names = repeated(600, [&](int i) { return name(i) + " 5 0 R"; });
        const QByteArray content = repeated(600, [&](int i) { return name(i) + " cs\n"; });
        const auto pieces = [](const QByteArray& piece) {
            return "<</FunctionType 3/Domain[0 1]/Bounds[" + QByteArray("1 ").repeated(255) +
                   "]/Encode[" + QByteArray("0 1 ").repeated(256) + "]/Functions[" +
                   piece.repeated(256) + "]>>";
        };
        const QByteArray file =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                   {2, "<</Type/Pages/Kids[3 0 R]>>"},
                   {3, "<</Type/Page/Contents 4 0 R/Resources<</ColorSpace<<" + names + ">>>>>>"},
                   {4, streamOf(content)},
                   {5, "[/Separation/Red/DeviceGray 6 0 R]"},
                   {6, pieces("7 0 R ")},
                   {7, pieces("8 0 R ")},
                   {8, "<</FunctionType 2/Domain[0 1]/N 1>>"}});
        const Imported drawing = readPdf(file, {});
        QVERIFY(drawing.error);
        QCOMPARE(drawing.error->code, u"limit"_s);
    }

    // The parts of all operands before one operator are counted together. It would take 6 GB.
    void manyLongOperands() {
        // With the sanitizers the whole takes 26 minutes, and a tenth reads by the same ways.
        const int lists = hobel::test::kIsSanitized ? 6 : 63;
        const QByteArray content =
            ('[' + QByteArray("[]").repeated(1'000'000) + ']').repeated(lists) +
            " x 10 10 m 20 20 l S\n";
        const QByteArray file = pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                                       {2, "<</Type/Pages/Kids[3 0 R]>>"},
                                       {3, "<</Type/Page/Contents 4 0 R>>"},
                                       {4, streamOf(content)}});
        const qint64 before = peakFromNow();
        const Imported drawing = readPdf(file, {});
        QVERIFY(!drawing.error);
        QCOMPARE(drawing.layers.size(), 1U);
        // Counted for each operand alone it is 5 GB more, together 340 MB. The sanitizers keep so
        // much of what is given back that the tenth says little there.
        const qint64 more = peakMemory() - before;
        QVERIFY2(hobel::test::kIsSanitized || more < 600, QByteArray::number(more) + " MiB more");
    }

    // PDF has no exponents. What is read as 0 must not go unsaid.
    void numbersThatAreNone() {
        const QByteArray file = pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                                       {2, "<</Type/Pages/Kids[3 0 R]>>"},
                                       {3, "<</Type/Page/Contents 4 0 R>>"},
                                       {4, streamOf("10 10 m 1e3 20 l S\n")}});
        const Imported drawing = readPdf(file, {});
        QVERIFY(!drawing.error);
        QCOMPARE(std::ranges::count(drawing.notes, u"instructions"_s, &ImportNote::code), 1);
    }

    void selectorWithManyClasses() {
        constexpr int kCount = 100'000;
        const QByteArray selector =
            repeated(kCount, [](int i) { return ".a" + QByteArray::number(i); });
        const QByteArray classes =
            repeated(kCount, [](int i) { return 'a' + QByteArray::number(i) + ' '; });
        const QByteArray file =
            svgOf({}, "<style>" + selector + "{fill:red}</style><rect class=\"" + classes +
                          "\" width=\"5\" height=\"5\"/>");
        QVERIFY(ends([file] { readSvg(file, asByDefault<SvgOptions>()); }));
    }

    void manyNamespaces() {
        constexpr int kCount = 80'000;
        const QByteArray names =
            repeated(kCount, [](int i) { return " xmlns:p" + QByteArray::number(i) + "=\"u\""; });
        const QByteArray file = svgOf(names, QByteArray("<g/>").repeated(kCount));
        QVERIFY(ends([file] { readSvg(file, asByDefault<SvgOptions>()); }));
    }

    // As above, but no element has too many of its own.
    void namespacesAllTheWayIn() {
        QByteArray content;
        for (int deep = 0; deep < 200; ++deep)
            content +=
                "<g" +
                repeated(900,
                         [&](int i) {
                             return " xmlns:p" + QByteArray::number(1000 * deep + i) + "=\"u\"";
                         }) +
                '>';
        content += QByteArray("<g/>").repeated(80'000) + QByteArray("</g>").repeated(200);
        const auto drawing = std::make_shared<Imported>(); // outlives a test that failed
        QVERIFY(ends([file = svgOf({}, content), drawing] { *drawing = readSvg(file, {}); }));
        QVERIFY(!drawing->error);
    }

    // What a prefix means ends with the element that says so.
    void prefixesInside() {
        const QByteArray svg = "\"http://www.w3.org/2000/svg\"";
        const QByteArray line = ":path d=\"M1 1H2\"/>";
        const Imported drawing =
            readSvg(svgOf({}, "<g xmlns:a=" + svg + "><a" + line + "<g xmlns:a=\"other\"><a" +
                                  line + "</g><a" + line + "</g><a" + line),
                    {});
        QVERIFY(!drawing.error);
        QCOMPARE(drawing.layers.size(), 1U);
        QCOMPARE(drawing.layers[0].objects.size(), 2U);
    }

    void manyAttributes_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<int>("count");
        QTest::addColumn<int>("encoding"); // -1 for none in the file
        QTest::addColumn<bool>("isRead");
        const int utf16 = QStringConverter::Utf16;
        const int utf16be = QStringConverter::Utf16BE;
        const int utf32 = QStringConverter::Utf32;
        QTest::newRow("many") << QByteArray() << 200'000 << -1 << false;
        QTest::newRow("UTF-16") << QByteArray() << 200'000 << utf16 << false;
        QTest::newRow("UTF-16, high end first") << QByteArray() << 200'000 << utf16be << false;
        QTest::newRow("UTF-32") << QByteArray() << 200'000 << utf32 << false;
        QTest::newRow("quote in a comment")
            << QByteArray("<!-- <a ' -->") << 200'000 << -1 << false;
        QTest::newRow("quote in other text")
            << QByteArray("<desc><![CDATA[<a ']]></desc><?a <a '?>") << 200'000 << -1 << false;
        QTest::newRow("quote in quotes") << QByteArray("<g id=\"'\"/>") << 200'000 << -1 << false;
        QTest::newRow("allowed") << QByteArray() << 998 << -1 << true;
        QTest::newRow("a few too many") << QByteArray() << 1001 << -1 << false;
        QTest::newRow("equals signs elsewhere")
            << "<!--" + QByteArray("=").repeated(5000) + "--><desc id=\"" +
                   QByteArray("=>").repeated(5000) + "\">" + QByteArray("=").repeated(5000) +
                   "</desc>"
            << 10 << -1 << true;
    }
    void manyAttributes() {
        QFETCH(QByteArray, before);
        QFETCH(int, count);
        QFETCH(int, encoding);
        QFETCH(bool, isRead);
        QByteArray file = svgOf({}, before + "<path d=\"M1 1H2\"" + repeated(count, [](int i) {
                                        return " a" + QByteArray::number(i) + "=\"\"";
                                    }) + "/>");
        if (encoding >= 0) {
            QStringEncoder encoder(static_cast<QStringConverter::Encoding>(encoding),
                                   QStringConverter::Flag::WriteBom);
            file = encoder(QString::fromLatin1(file));
        }
        const auto drawing = std::make_shared<Imported>();
        QVERIFY(ends([file, drawing] { *drawing = readSvg(file, {}); }));
        QCOMPARE(!drawing->error, isRead);
        if (isRead)
            QCOMPARE(drawing->layers[0].objects.size(), 1U);
        else
            QCOMPARE(drawing->error->code, u"limit"_s);
    }

    // A few letters that stand for thousands, many times: without a limit these files of 7 and
    // 2 MB take 8 GB.
    void entitiesManyTimes_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<bool>("isRead");
        const auto used = [](const QByteArray& one, int count) {
            return one.repeated(count) + "<path d=\"M1 1H2\"/>";
        };
        QTest::newRow("attributes") << used("<g id=\"&a;\"/>", 500'000) << false;
        QTest::newRow("style") << "<style>" + QByteArray("&a;").repeated(700'000) + "</style>"
                               << false;
        QTest::newRow("some") << used("<g id=\"&a;\"/>", 1000) << true;
        QTest::newRow("by itself") << used("<g/>", 500'000) << false;
    }
    void entitiesManyTimes() {
        QFETCH(QByteArray, content);
        QFETCH(bool, isRead);
        const QByteArray file = "<!DOCTYPE svg [<!ENTITY a \"" + QByteArray(4000, 'n') +
                                "\"><!ATTLIST g class CDATA \"" + QByteArray(100, 'c') + "\">]>" +
                                svgOf({}, content);
        const auto drawing = std::make_shared<Imported>();
        QVERIFY(ends([file, drawing] { *drawing = readSvg(file, {}); }));
        QCOMPARE(!drawing->error, isRead);
        if (isRead)
            QCOMPARE(drawing->layers[0].objects.size(), 1U);
        else
            QCOMPARE(drawing->error->code, u"limit"_s);
    }

    // The name of the outer layer is put before one that is taken, but not a very long one.
    void layersInALongName() {
        const auto layer = [](const QByteArray& name) {
            return "<g inkscape:groupmode=\"layer\" inkscape:label=\"" + name + "\">";
        };
        const QByteArray one = layer("a") + "<path d=\"M1 1H2\"/></g>";
        const Imported drawing = readSvg(
            svgOf(" xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\"",
                  one + layer("b") + one + "</g>" + layer(QByteArray("n").repeated(20'000)) +
                      one.repeated(2000) + "</g>"),
            {});
        QVERIFY(!drawing.error);
        qsizetype letters = 0;
        QStringList names;
        for (const ImportedLayer& each : drawing.layers) {
            letters += each.name.size();
            names << each.name;
        }
        QVERIFY(names.contains(u"b/a"_s));
        QCOMPARE(names.removeDuplicates(), 0);
        QVERIFY(letters < 100'000);
    }

    // A selector with 40000 times the same id weighs more than one class, and not less than none.
    void heavySelector() {
        const Imported drawing =
            readSvg(svgOf({}, "<style>#a" + QByteArray("#a").repeated(40'000) +
                                  "{fill:#ff0000}.b{fill:#0000ff}</style>"
                                  "<rect id=\"a\" class=\"b\" width=\"5\" height=\"5\"/>"),
                    {});
        QVERIFY(!drawing.error);
        QCOMPARE(drawing.layers.size(), 1U);
        QCOMPARE(drawing.layers[0].colour, (doc::Colour{255, 0, 0}));
    }

    void viewsThatHide_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<qint64>("clipped");
        const QByteArray view = "<svg x=\"1\" y=\"1\" width=\"4\" height=\"4\"";
        const QByteArray in = "<rect width=\"4\" height=\"4\"/>";
        const QByteArray out = "<rect width=\"4\" height=\"4.1\"/>";
        const auto row = [](const char* name, const QByteArray& content, qint64 clipped) {
            QTest::newRow(name) << content << clipped;
        };
        row("fits", view + '>' + in + "</svg>", 0);
        row("reaches out", view + '>' + out + out + "</svg>", 1);
        row("may reach out", view + " overflow=\"visible\">" + out + "</svg>", 0);
        row("may by its style", view + " style=\"overflow:visible\">" + out + "</svg>", 0);
        row("is not passed on", "<g overflow=\"visible\">" + view + '>' + out + "</svg></g>", 1);
        row("in the outer one", view + ">" + view + " overflow=\"visible\">" + in + "</svg></svg>",
            1);
        row("turned", "<g transform=\"rotate(30)\">" + view + '>' + in + "</svg></g>", 0);
        row("turned, reaches out", "<g transform=\"rotate(30)\">" + view + '>' + out + "</svg></g>",
            1);
        row("symbol",
            "<symbol id=\"s\" viewBox=\"0 0 4 4\">" + out +
                "</symbol><use href=\"#s\" width=\"2\" height=\"2\"/>"
                "<use href=\"#s\" width=\"3\" height=\"3\"/>",
            2);
        row("symbol that fits",
            "<symbol id=\"s\" viewBox=\"0 0 4 4\">" + in +
                "</symbol><use href=\"#s\" width=\"2\" height=\"2\"/>",
            0);
        row("hidden", view + "><g display=\"none\">" + out + "</g>" + in + "</svg>", 0);
    }
    // What a view of its own hides is read all the same, so that has to be said.
    void viewsThatHide() {
        QFETCH(QByteArray, content);
        QFETCH(qint64, clipped);
        const Imported drawing = readSvg(svgOf({}, content), {});
        QVERIFY(!drawing.error);
        qint64 count = 0;
        for (const ImportNote& note : drawing.notes)
            if (note.code == u"clipped")
                count += note.count;
        QCOMPARE(count, clipped);
    }

    void shortArcs_data() {
        QTest::addColumn<QByteArray>("angles");
        QTest::addColumn<bool>("isWhole");
        // 7 mm of a circle of 2 km.
        QTest::newRow("short") << QByteArray("50\n0\n51\n0.0004\n") << false;
        QTest::newRow("less short") << QByteArray("50\n0\n51\n0.004\n") << false;
        QTest::newRow("short, over 0") << QByteArray("50\n359.9998\n51\n0.0002\n") << false;
        QTest::newRow("0 to 360") << QByteArray("50\n0\n51\n360\n") << true;
        QTest::newRow("nearly 360") << QByteArray("50\n0\n51\n359.9999999999\n") << true;
        QTest::newRow("rounded") << QByteArray("50\n30\n51\n390.0000000001\n") << true;
        QTest::newRow("nothing") << QByteArray("50\n30\n51\n30\n") << true;
    }
    // A short arc of a great circle is nearly a line, and not the whole circle.
    void shortArcs() {
        QFETCH(QByteArray, angles);
        QFETCH(bool, isWhole);
        const Imported drawing = dxf("0\nARC\n10\n0\n20\n0\n40\n1000000\n" + angles);
        QVERIFY(!drawing.error);
        QCOMPARE(drawing.layers.size(), 1U);
        QCOMPARE(drawing.layers[0].objects.size(), 1U);
        const geom::Contour& arc = drawing.layers[0].objects[0].contours[0];
        QCOMPARE(arc.closed(), isWhole);
        QCOMPARE(drawing.bounds.width() > 1.0, isWhole);
    }

    // The gap counts in millimetres and not only as an angle, and the unit of the file with it.
    void gapsInGreatCircles_data() {
        QTest::addColumn<QByteArray>("radius");
        QTest::addColumn<double>("unit");
        QTest::addColumn<QByteArray>("end");
        QTest::addColumn<bool>("isWhole");
        QTest::newRow("9 mm") << QByteArray("1000000") << 1.0 << QByteArray("359.9995") << false;
        QTest::newRow("9 mm in m")
            << QByteArray("1000") << 1000.0 << QByteArray("359.9995") << false;
        QTest::newRow("0.009 mm") << QByteArray("1000") << 1.0 << QByteArray("359.9995") << true;
        QTest::newRow("a little over")
            << QByteArray("1000000") << 1.0 << QByteArray("360.0003") << true;
    }
    void gapsInGreatCircles() {
        QFETCH(QByteArray, radius);
        QFETCH(double, unit);
        QFETCH(QByteArray, end);
        QFETCH(bool, isWhole);
        DxfOptions options;
        options.millimetresPerUnit = unit;
        const Imported drawing =
            readDxf("0\nSECTION\n2\nENTITIES\n0\nARC\n10\n0\n20\n0\n40\n" + radius +
                        "\n50\n0\n51\n" + end + "\n0\nENDSEC\n0\nEOF\n",
                    options);
        QVERIFY(!drawing.error);
        QCOMPARE(drawing.layers.size(), 1U);
        QCOMPARE(drawing.layers[0].objects[0].contours[0].closed(), isWhole);
    }

    // What is kept while a file is read has limits of its own, before the memory is used up.
    void keptThings_data() {
        QTest::addColumn<QByteArray>("section");
        QTest::addColumn<QByteArray>("content");
        QTest::newRow("objects in a block")
            << QByteArray("BLOCKS") << "0\nBLOCK\n2\nA\n" + QByteArray("0\nX\n").repeated(50);
        QTest::newRow("blocks") << QByteArray("BLOCKS")
                                << QByteArray("0\nBLOCK\n0\nENDBLK\n").repeated(50);
        QTest::newRow("layers") << QByteArray("TABLES")
                                << QByteArray("0\nLAYER\n2\nA\n").repeated(50);
        QTest::newRow("one object")
            << QByteArray("ENTITIES")
            << "0\nLWPOLYLINE\n" + QByteArray("10\n1\n20\n1\n").repeated(50);
        QTest::newRow("vertices") << QByteArray("ENTITIES")
                                  << "0\nPOLYLINE\n" + QByteArray("0\nVERTEX\n").repeated(50);
        QTest::newRow("one object in a block")
            << QByteArray("BLOCKS") << "0\nBLOCK\n2\nA\n0\nX\n" + QByteArray("1\nx\n").repeated(50);
    }
    void keptThings() {
        QFETCH(QByteArray, section);
        QFETCH(QByteArray, content);
        const QByteArray file =
            "0\nSECTION\n2\n" + section + "\n" + content + "0\nENDSEC\n0\nEOF\n";
        DxfOptions options;
        options.millimetresPerUnit = 1.0;
        QVERIFY(!readDxf(file, options).error);
        options.mostGroups = 40;
        options.mostKept = 40;
        const Imported drawing = readDxf(file, options);
        QVERIFY(drawing.error && drawing.layers.empty());
        QCOMPARE(drawing.error->code, u"limit"_s);
        QCOMPARE(drawing.error->measured, std::optional<qint64>(41));
    }

    // Copies of what is not read are counted and not gone through.
    void copiesOfUnreadThings() {
        DxfOptions options;
        options.millimetresPerUnit = 1.0;
        options.mostWork = 1000;
        const Imported drawing =
            readDxf("0\nSECTION\n2\nBLOCKS\n0\nBLOCK\n2\nA\n" + QByteArray("0\nX\n").repeated(100) +
                        "0\nLINE\n10\n0\n20\n0\n11\n5\n21\n0\n0\nENDBLK\n0\nENDSEC\n0\nSECTION\n2\n"
                        "ENTITIES\n"
                        "0\nINSERT\n2\nA\n10\n0\n20\n0\n70\n5\n71\n4\n0\nENDSEC\n0\nEOF\n",
                    options);
        QVERIFY(!drawing.error);
        QCOMPARE(drawing.layers[0].objects.size(), 20U);
        QCOMPARE(drawing.notes.size(), 1U);
        QCOMPARE(drawing.notes[0].code, u"unsupported"_s);
        QCOMPARE(drawing.notes[0].count, qint64(2000));
    }

    void countOfCopies() {
        const QByteArray insert = "0\nINSERT\n2\nQ\n10\n0\n20\n0\n70\n2147483647\n71\n2147483647\n";
        const Imported drawing = dxf(insert.repeated(3));
        QCOMPARE(drawing.notes.size(), 1U);
        QCOMPARE(drawing.notes[0].code, u"missing_block"_s);
        // The sum of all of them does not fit into a number.
        QVERIFY2(drawing.notes[0].count > 0, qPrintable(QString::number(drawing.notes[0].count)));
    }
};

HOBEL_PARTS_TEST_MAIN(ReviewM2Readers)
#include "review_m2_readers.moc"
