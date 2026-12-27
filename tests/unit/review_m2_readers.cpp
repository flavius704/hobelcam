// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of what reads DXF, SVG and PDF files (M2-01, M2-02, M2-10): small files
// that took minutes or never came to an end, and arcs that became whole circles.
#include "io/dxf_read.h"
#include "io/pdf_read.h"
#include "io/svg_read.h"
#include "support/imported_text.h"
#include "support/test_main.h"

#include <QTest>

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
constexpr std::chrono::seconds kPatience{20};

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
        QVERIFY(ends([file] { readPdf(file, {}); }));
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
        QVERIFY(ends([file] { readPdf(file, {}); }));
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
        QVERIFY(ends([file] { readPdf(file, {}); }));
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
        QVERIFY(ends([file] { readSvg(file, {}); }));
    }

    void manyNamespaces() {
        constexpr int kCount = 80'000;
        const QByteArray names =
            repeated(kCount, [](int i) { return " xmlns:p" + QByteArray::number(i) + "=\"u\""; });
        const QByteArray file = svgOf(names, QByteArray("<g/>").repeated(kCount));
        QVERIFY(ends([file] { readSvg(file, {}); }));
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

    void countOfCopies() {
        const QByteArray insert = "0\nINSERT\n2\nQ\n10\n0\n20\n0\n70\n2147483647\n71\n2147483647\n";
        const Imported drawing = dxf(insert.repeated(3));
        QCOMPARE(drawing.notes.size(), 1U);
        QCOMPARE(drawing.notes[0].code, u"missing_block"_s);
        // The sum of all of them does not fit into a number.
        QVERIFY2(drawing.notes[0].count > 0, qPrintable(QString::number(drawing.notes[0].count)));
    }
};

HOBEL_TEST_MAIN(ReviewM2Readers)
#include "review_m2_readers.moc"
