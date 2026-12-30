// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_read.h"
#include "support/peak_memory.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QTest>

#include <functional>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;
using hobel::io::ImportedPdf;
using hobel::io::PdfOptions;
using hobel::io::readPdf;

namespace {

using Objects = std::vector<std::pair<int, QByteArray>>;

constexpr int kStreams = 8'000'000; // the first number of a stream of objects

QByteArray repeated(int count, const std::function<QByteArray(int)>& part) {
    QByteArray all;
    for (int i = 0; i < count; ++i)
        all += part(i);
    return all;
}

QByteArray streamOf(const QByteArray& content, const QByteArray& entries = {}) {
    return "<<" + entries + "/Length " + QByteArray::number(content.size()) + ">>stream\n" +
           content + "\nendstream";
}

QByteArray objectOf(int number, const QByteArray& body) {
    return QByteArray::number(number) + " 0 obj\n" + body + "\nendobj\n";
}

// The objects in one packed stream.
QByteArray packed(const Objects& objects) {
    QByteArray head;
    QByteArray bodies;
    for (const auto& [number, body] : objects) {
        head += QByteArray::number(number) + ' ' + QByteArray::number(bodies.size()) + ' ';
        bodies += body + ' ';
    }
    return streamOf(qCompress(head + bodies, 1).sliced(4),
                    "/Type/ObjStm/N " + QByteArray::number(objects.size()) + "/First " +
                        QByteArray::number(head.size()) + "/Filter/FlateDecode");
}

const QByteArray kDrawing = objectOf(4, streamOf("10 10 m 20 20 l S"));

QString summary(const ImportedPdf& drawing) {
    QString all = drawing.error ? drawing.error->code : u"read"_s;
    all += u" pages %1"_s.arg(drawing.pages);
    for (const auto& layer : drawing.layers)
        for (const auto& object : layer.objects)
            for (const auto& contour : object.contours)
                for (const auto& segment : contour.segments())
                    all += u" %1,%2-%3,%4"_s.arg(segment.start().x)
                               .arg(segment.start().y)
                               .arg(segment.end().x)
                               .arg(segment.end().y);
    for (const auto& note : drawing.notes)
        all += u" %1:%2:%3"_s.arg(note.code, note.what).arg(note.count);
    return all;
}

// Pages of a book as programs write it, with all of it in streams of 200 objects. There is no
// table, so the reader looks at every object once.
QByteArray book(int pages) {
    QByteArray file = "%PDF-1.7\n" + kDrawing;
    const int lists = (pages + 999) / 1000;
    Objects now{{1, "<</Type/Catalog/Pages 2 0 R>>"}, {2, "<</Type/Pages/Kids["}};
    for (int i = 0; i < lists; ++i)
        now.back().second += QByteArray::number(100 + i) + " 0 R ";
    now.back().second += "]>>";
    int streams = 0;
    const auto put = [&](int number, const QByteArray& body) {
        now.emplace_back(number, body);
        if (now.size() >= 200) {
            file += objectOf(kStreams + streams++, packed(now));
            now.clear();
        }
    };
    for (int i = 0; i < lists; ++i)
        put(100 + i, "<</Type/Pages/Kids[" + repeated(std::min(1000, pages - i * 1000), [&](int k) {
                         return QByteArray::number(1000 + i * 1000 + k) + " 0 R ";
                     }) + "]>>");
    for (int i = 0; i < pages; ++i)
        put(1000 + i,
            "<</Type/Page/Parent " + QByteArray::number(100 + i / 1000) +
                " 0 R/MediaBox[0 0 595 842]/Resources<</Font<</F1 6 0 R/F2 7 0 R>>>>/Contents 4 0 "
                "R>>");
    put(3, "null");
    if (!now.empty())
        file += objectOf(kStreams + streams, packed(now));
    return file + "trailer<</Root 1 0 R>>";
}

// Pages that each are a packed object of their own with the same body, and share what draws them.
QByteArray manyPages(int count, const QByteArray& body, const QByteArray& content) {
    QByteArray file =
        "%PDF-1.7\n" + objectOf(1, "<</Type/Catalog/Pages 2 0 R>>") +
        objectOf(2,
                 "<</Kids[" +
                     repeated(count, [](int i) { return QByteArray::number(100 + i) + " 0 R "; }) +
                     "]>>") +
        objectOf(4, streamOf(qCompress(content, 1).sliced(4), "/Filter/FlateDecode"));
    for (int i = 0; i < count; ++i)
        file += objectOf(kStreams + i, packed({{100 + i, body}}));
    return file;
}

} // namespace

// What a reviewer tried with files of very many small things, and with what they have in common
// with others since they take less memory.
class ReviewM2ManySmall : public QObject {
    Q_OBJECT

private slots:
    // All kids of a list share what they take over. None may see what another one says itself.
    void kidsDoNotSeeOneAnother() {
        const QByteArray file =
            "%PDF-1.7\n" + kDrawing + objectOf(1, "<</Type/Catalog/Pages 2 0 R>>") +
            objectOf(2, "<</MediaBox[0 0 100 100]/Kids[10 0 R 11 0 R 12 0 R 13 0 R]>>") +
            objectOf(10, "<</MediaBox[5 5 200 200]/Contents 4 0 R>>") +
            objectOf(11, "<</Contents 4 0 R>>") +
            objectOf(12, "<</Rotate 180/MediaBox[2 0 50 50]/Kids[20 0 R 21 0 R 22 0 R]>>") +
            objectOf(13, "<</Contents 4 0 R>>") + objectOf(20, "<</Rotate 0/Contents 4 0 R>>") +
            objectOf(21, "<</Contents 4 0 R>>") +
            objectOf(22, "<</MediaBox[0 0 60 60]/Contents 4 0 R>>");
        const std::vector<QPointF> starts{{5, 5}, {10, 10}, {8, 10}, {40, 40}, {50, 50}, {10, 10}};
        for (std::size_t i = 0; i < starts.size(); ++i) {
            PdfOptions options;
            options.page = qint64(i) + 1;
            options.millimetresPerUnit = 1.0;
            const ImportedPdf drawing = readPdf(file, options);
            QVERIFY2(!drawing.error, qPrintable(u"page %1"_s.arg(i + 1)));
            QCOMPARE(drawing.pages, 6);
            QCOMPARE(drawing.layers.size(), 1U);
            QCOMPARE(drawing.layers[0].objects.size(), 1U);
            const auto start =
                drawing.layers[0].objects[0].contours.at(0).segments().front().start();
            QVERIFY2(qAbs(start.x - starts[i].x()) < 1e-9 && qAbs(start.y - starts[i].y()) < 1e-9,
                     qPrintable(u"page %1: %2, %3"_s.arg(i + 1).arg(start.x).arg(start.y)));
        }
    }

    // Without a trailer the reader has to choose, and must choose the same one each time.
    void catalogWithTheLowestNumber() {
        const auto page = [](int number, int lines) {
            return objectOf(number,
                            "<</Type/Page/Contents " + QByteArray::number(number + 1) + " 0 R>>") +
                   objectOf(number + 1, streamOf(QByteArray("1 1 m 9 9 l S\n").repeated(lines)));
        };
        const QByteArray all = packed({{900, "<</Type/Catalog/Pages 40 0 R>>"},
                                       {70, "<</Type/Catalog/Pages 30 0 R>>"},
                                       {800, "<</Type/Catalog/Pages 40 0 R>>"}});
        const QByteArray file = "%PDF-1.7\n" + page(30, 3) + page(40, 1) + objectOf(kStreams, all);
        const ImportedPdf drawing = readPdf(file, {});
        QVERIFY(!drawing.error);
        QCOMPARE(drawing.layers.size(), 1U);
        QCOMPARE(drawing.layers[0].objects.size(), 3U);
    }

    // However little may be used, a file is read as it is or refused. Nothing is left out quietly.
    void lessWorkReadsAllOrNothing() {
        const QByteArray sound = book(30);
        const QByteArray direct =
            "%PDF-1.7\n" + kDrawing + objectOf(1, "<</Type/Catalog/Pages 2 0 R>>") +
            objectOf(2, "<</Kids[10 0 R 11 0 R 12 0 R]/MediaBox 5 0 R>>") +
            objectOf(5, "[0 0 6 0 R 100]") + objectOf(6, "200") +
            objectOf(10, "<</Contents[4 0 R 4 0 R]>>") + objectOf(11, "<</Contents 4 0 R>>") +
            objectOf(12, "<</Contents 4 0 R/Rotate 90>>");
        for (const QByteArray& file : {sound, direct}) {
            const QString whole = summary(readPdf(file, {}));
            QVERIFY2(whole.startsWith(u"read pages"), qPrintable(whole));
            int read = 0;
            int refused = 0;
            for (qint64 work = 0; work < 300'000; work += 1 + work / 150) {
                PdfOptions options;
                options.mostWork = work;
                const ImportedPdf drawing = readPdf(file, options);
                if (drawing.error) {
                    QCOMPARE(drawing.error->code, u"limit"_s);
                    ++refused;
                    continue;
                }
                QCOMPARE(summary(drawing), whole);
                ++read;
            }
            QVERIFY(read > 0 && refused > 0);
        }
    }

    void staysBounded_data() {
        QTest::addColumn<QByteArray>("file");
        // A vector takes up to twice what is in it, and each empty string the least there is.
        const auto arraysOf = [](int items) {
            const QByteArray one = '[' + QByteArray("()").repeated(items) + ']';
            return "<</Contents 4 0 R/X[" + one.repeated(1'900'000 / (items + 1)) + "]>>";
        };
        // More than two hundred bytes for each five in the file, up to two million times.
        const QByteArray deep =
            "<</Contents 4 0 R/X[" +
            (QByteArray("<</A").repeated(60) + "()" + QByteArray(">>").repeated(60))
                .repeated(32'000) +
            "]>>";
        const QByteArray draw = "10 10 m 20 20 l S";
        QTest::newRow("arrays of 9") << manyPages(20, arraysOf(9), draw);
        QTest::newRow("arrays of 65") << manyPages(20, arraysOf(65), draw);
        QTest::newRow("small dictionaries") << manyPages(
            20, "<</Contents 4 0 R/X[" + QByteArray("<</A()>>").repeated(900'000) + "]>>", draw);
        // What is kept is below the limit before the last one is read, but not with it.
        QTest::newRow("deep dictionaries") << manyPages(2, deep, draw);
        // The page is drawn while all of its file is still there.
        QTest::newRow("a deep operand") << manyPages(1, deep, deep + ' ' + draw);
        QTest::newRow("many deep operands")
            << manyPages(1, deep, (deep + " x ").repeated(4) + draw);
        // The list goes on far behind what is kept of it.
        QTest::newRow("a long operand")
            << manyPages(1, deep, '[' + QByteArray("/A").repeated(9'000'000) + "]TJ " + draw);
    }
    // Each file has a few hundred kilobytes at most.
    void staysBounded() {
        QFETCH(const QByteArray, file);
        const qint64 before = hobel::test::peakFromNow();
        PdfOptions options;
        if (hobel::test::kIsSanitized)
            options.mostWork /= 16; // All of it takes minutes there.
        const hobel::test::WorkTimer timer;
        const ImportedPdf drawing = readPdf(file, options);
        const qint64 more = hobel::test::peakMemory() - before;
        qInfo("%lld MiB, %lld ms, file %lld KiB, %s", more, qint64(timer.elapsed()),
              qint64(file.size() / 1024), drawing.error ? qPrintable(drawing.error->code) : "read");
        // The sanitizers keep much of what is given back.
        QVERIFY2(hobel::test::kIsSanitized || more < 650, QByteArray::number(more) + " MiB more");
    }

    // What is behind the most that is kept of a list is still in the list, and what follows the
    // list keeps its meaning: colours, places and the numbers beside it.
    void largeListHidesNothing() {
        const QByteArray names = QByteArray("/A").repeated(1'000'000);
        const QByteArray inside = " 7 7 m 8 8 l S Q ";
        const QByteArray content = "q 2 0 0 2 0 0 cm [" + names + inside + "[" + inside + "<</B" +
                                   inside + ">>] 9] TJ 1 1 m 2 2 l S /Span <</X [" + names +
                                   inside + "]>> BDC [" + names +
                                   "] 0 d 3 3 m 4 4 l S EMC Q 5 5 m 6 6 l S";
        const ImportedPdf drawing =
            readPdf(manyPages(1, "<</Contents 4 0 R/MediaBox[0 0 100 100]>>", content), {});
        const ImportedPdf small = readPdf(
            manyPages(1, "<</Contents 4 0 R/MediaBox[0 0 100 100]>>",
                      "q 2 0 0 2 0 0 cm [] TJ 1 1 m 2 2 l S 3 3 m 4 4 l S Q 5 5 m 6 6 l S x x x"),
            {});
        QCOMPARE(summary(drawing), summary(small)); // three were cut, three are unknown
    }

    // Far more than any program writes into one instruction, and all of it is kept.
    void largeInstructionsAreNoMistake() {
        const QByteArray text = '[' + QByteArray("(ab)-12.5").repeated(300'000) + "]TJ ";
        const QByteArray marks = "/Span<</ActualText(" + QByteArray(20'000'000, 'a') + ")/K[" +
                                 QByteArray("1 ").repeated(500'000) + "]>>BDC EMC ";
        const QByteArray image =
            "BI/W 6000/H 6000/BPC 8/CS/G ID " + QByteArray(36'000'000, 'x') + "\nEI ";
        const ImportedPdf drawing =
            readPdf(manyPages(1, "<</Contents 4 0 R/MediaBox[0 0 100 100]>>",
                              text.repeated(3) + marks.repeated(3) + image + "1 1 m 2 2 l S"),
                    {});
        QVERIFY2(!drawing.error, drawing.error ? qPrintable(drawing.error->message) : "");
        QCOMPARE(drawing.layers.size(), 1U);
        for (const auto& note : drawing.notes)
            QVERIFY(note.code != u"instructions");
    }

    // The reader had to stop before it knew all pages, so it cannot say that one is not there.
    void pageBehindTheLimit() {
        PdfOptions options;
        options.page = 250;
        QCOMPARE(readPdf(book(300), options).pages, 300);
        options.mostWork = 200'000;
        const ImportedPdf drawing = readPdf(book(300), options);
        QVERIFY(drawing.error);
        QCOMPARE(drawing.error->code, u"limit"_s);
    }

    // Two hundred thousand pages with a box and fonts of their own are a large book, but a book.
    void bookWithoutTable() {
        const ImportedPdf drawing = readPdf(book(200'000), {});
        QVERIFY2(!drawing.error, drawing.error ? qPrintable(drawing.error->message) : "");
        QCOMPARE(drawing.pages, 200'000);
    }
};

HOBEL_PARTS_TEST_MAIN(ReviewM2ManySmall)
#include "review_m2_many_small.moc"
