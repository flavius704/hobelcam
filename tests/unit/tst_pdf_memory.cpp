// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_read.h"
#include "support/peak_memory.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QTest>

#include <algorithm>
#include <functional>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;
using hobel::io::ImportedPdf;
using hobel::io::PdfOptions;
using hobel::io::readPdf;

namespace {

using Objects = std::vector<std::pair<int, QByteArray>>;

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

// Without a table, so that the reader looks for the objects by itself.
QByteArray pdfOf(const Objects& objects) {
    QByteArray out = "%PDF-1.7\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n";
    for (const auto& [number, body] : objects)
        out += QByteArray::number(number) + " 0 obj\n" + body + "\nendobj\n";
    return out;
}

constexpr int kFirst = 10;

QByteArray kids(int from, int count) {
    return "<</Kids[" +
           repeated(count, [&](int i) { return QByteArray::number(from + i) + " 0 R "; }) + "]>>";
}

// Each is an object of its own in the file, and all are looked at as if they were pages.
QByteArray large(int count, const QByteArray& body) {
    Objects objects{{2, kids(kFirst, count)}};
    for (int i = 0; i < count; ++i)
        objects.emplace_back(kFirst + i, body);
    return pdfOf(objects);
}

// All of them are the same text in one packed stream.
QByteArray small(int count, const QByteArray& body) {
    constexpr int kAtOnce = 1'500'000; // in one list of kids
    constexpr int kStart = 100;
    const QByteArray numbers =
        repeated(count, [](int i) { return QByteArray::number(kStart + i) + " 0 "; });
    const int lists = (count + kAtOnce - 1) / kAtOnce;
    Objects objects{{2, kids(kFirst, lists)},
                    {4, streamOf("10 10 m 20 20 l S")},
                    {5, streamOf(qCompress(numbers + body, 1).sliced(4),
                                 "/Type/ObjStm/N " + QByteArray::number(count) + "/First " +
                                     QByteArray::number(numbers.size()) + "/Filter/FlateDecode")}};
    for (int i = 0; i < lists; ++i)
        objects.emplace_back(kFirst + i,
                             kids(kStart + i * kAtOnce, std::min(kAtOnce, count - i * kAtOnce)));
    return pdfOf(objects);
}

} // namespace

// Files that are small when packed and could take gigabytes while they are read.
class TestPdfMemory : public QObject {
    Q_OBJECT

private slots:
    void largeObjects_data() {
        QTest::addColumn<QByteArray>("file");
        constexpr int kParts = 950'000;
        // Two are more than the sixteenth of the work allows, and reading them all takes minutes.
        const auto count = [](int all) { return hobel::test::kIsSanitized ? 2 : all; };
        const QByteArray keys = repeated(
            300'000, [](int i) { return '/' + QByteArray::number(i + 50'000, 36) + " 1"; });
        QTest::newRow("names") << large(count(17), '[' + QByteArray("/A").repeated(kParts) + ']');
        QTest::newRow("strings") << large(count(12),
                                          '[' + QByteArray("(a)").repeated(kParts) + ']');
        QTest::newRow("numbers") << large(count(17), '[' + QByteArray("1 ").repeated(kParts) + ']');
        QTest::newRow("entries") << large(count(17), "<<" + keys + ">>");
        QTest::newRow("a name and a list")
            << large(count(17), '[' + QByteArray("/A[]").repeated(kParts / 2) + ']');
    }
    void largeObjects() { staysBounded(); }

    void smallObjects_data() {
        QTest::addColumn<QByteArray>("file");
        QTest::newRow("objects of one byte") << small(8'300'000, "1 ");
        QTest::newRow("empty pages") << small(4'000'000, "<<>>");
        QTest::newRow("pages") << small(2'000'000, "<</Contents 4 0 R>>");
    }
    void smallObjects() { staysBounded(); }

    // Large files that are no trick are still read.
    void manyPages() {
        const ImportedPdf drawing =
            readPdf(small(300'000, "<</Type/Page/Contents 4 0 R/MediaBox[0 0 100 100]>>"), {});
        QVERIFY2(!drawing.error, drawing.error ? qPrintable(drawing.error->message) : "");
        QCOMPARE(drawing.layers.size(), 1U);
    }

    // A part is left out, which is said, and the rest of the page is read. What is given back after
    // each instruction does not add up.
    void largeOperand() {
        const auto pageWith = [](const QByteArray& content) {
            return pdfOf({{2, "<</Kids[3 0 R]>>"},
                          {3, "<</Type/Page/Contents 4 0 R/MediaBox[0 0 100 100]>>"},
                          {4, streamOf(content)}});
        };
        const auto saysMistake = [](const ImportedPdf& drawing) {
            return std::ranges::any_of(
                drawing.notes, [](const auto& note) { return note.code == u"instructions"; });
        };
        const QByteArray draw = " 10 10 m 20 20 l S ";
        const QByteArray names = '[' + QByteArray("/A").repeated(500'000) + "]TJ";
        const ImportedPdf several = readPdf(pageWith(names + draw + names + draw), {});
        QVERIFY2(!several.error, several.error ? qPrintable(several.error->message) : "");
        QCOMPARE(several.layers.size(), 1U);
        QCOMPARE(several.layers.front().objects.size(), 2U);
        QVERIFY(!saysMistake(several));
        const ImportedPdf large =
            readPdf(pageWith(draw + '[' + QByteArray("/A").repeated(1'000'000) + "]TJ"), {});
        QVERIFY(!large.error);
        QCOMPARE(large.layers.front().objects.size(), 1U);
        QVERIFY(saysMistake(large));
    }

private:
    static void staysBounded() {
        QFETCH(const QByteArray, file);
        PdfOptions options;
        if (hobel::test::kIsSanitized)
            options.mostWork /= 16; // All of it takes minutes there.
        const qint64 before = hobel::test::peakFromNow();
        const hobel::test::WorkTimer timer;
        const ImportedPdf drawing = readPdf(file, options);
        const qint64 more = hobel::test::peakMemory() - before;
        qInfo("%lld MiB, %lld ms, file %lld KiB, %s", more, qint64(timer.elapsed()),
              qint64(file.size() / 1024), drawing.error ? qPrintable(drawing.error->code) : "read");
        // The sanitizers keep much of what is given back.
        QVERIFY2(hobel::test::kIsSanitized || more < 600, QByteArray::number(more) + " MiB more");
    }
};

HOBEL_PARTS_TEST_MAIN(TestPdfMemory)
#include "tst_pdf_memory.moc"
