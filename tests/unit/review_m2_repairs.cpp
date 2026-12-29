// SPDX-License-Identifier: EUPL-1.2
// The second look at what reads DXF, SVG and PDF files: long names that are gone through again for
// each copy, and what small files can still make the readers keep.
#include "io/dxf_read.h"
#include "io/pdf_read.h"
#include "io/svg_read.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QFile>
#include <QStringEncoder>
#include <QTest>

#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#ifdef __GLIBC__
#include <malloc.h>
#endif

using namespace hobel;
using namespace hobel::io;
using namespace Qt::StringLiterals;

namespace {

// Far more than any of these files needs, also with a sanitizer on a busy machine.
constexpr std::chrono::seconds kPatience{hobel::test::kIsSanitized ? 120 : 20};
constexpr qint64 kMostMemory = 1000; // MiB

// What the readers take by default. With the sanitizers less work is allowed, as only the time
// depends on it: the limit is met in the same places.
template <typename Options> Options asByDefault() {
    Options options;
    if (hobel::test::kIsSanitized)
        options.mostWork /= 16;
    return options;
}

// Whether the reader comes to an end. One that does not is left behind, as nothing can stop it.
bool ends(const std::function<void()>& read, std::chrono::seconds patience = kPatience) {
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> end = done->get_future();
    std::thread([read, done] {
        read();
        done->set_value();
    }).detach();
    return end.wait_for(patience) == std::future_status::ready;
}

// The most this program has had at once, in MiB. 0 where it is not known.
qint64 peakMemory() {
    QFile status(u"/proc/self/status"_s);
    if (status.open(QIODevice::ReadOnly))
        for (const QByteArray& line : status.readAll().split('\n'))
            if (line.startsWith("VmHWM:"))
                return line.sliced(6).simplified().split(' ').front().toLongLong() / 1024;
    return 0;
}

// Forgets what the tests before this one have taken, and says what is in use now. Otherwise the
// highest of them would hide what comes next, and it would depend on the part which they are.
qint64 peakFromNow() {
#ifdef __GLIBC__
    ::malloc_trim(0); // what is free but kept would hide as much of what comes next
#endif
#ifdef Q_OS_LINUX
    QFile clear(u"/proc/self/clear_refs"_s);
    if (!clear.open(QIODevice::WriteOnly | QIODevice::Unbuffered) || clear.write("5") != 1)
        qWarning("The highest use of memory cannot be reset.");
#endif
    return peakMemory();
}

QByteArray repeated(int count, const std::function<QByteArray(int)>& part) {
    QByteArray all;
    for (int i = 0; i < count; ++i)
        all += part(i);
    return all;
}

QByteArray pdfOf(const std::vector<std::pair<int, QByteArray>>& objects) {
    QByteArray out = "%PDF-1.7\n";
    QByteArray table;
    for (const auto& [number, body] : objects) {
        table += QByteArray::number(number) + " 1\n" +
                 QByteArray::number(out.size()).rightJustified(10, '0') + " 00000 n \n";
        out += QByteArray::number(number) + " 0 obj\n" + body + "\nendobj\n";
    }
    const QByteArray start = QByteArray::number(out.size());
    return out + "xref\n" + table + "trailer\n<</Root 1 0 R>>\nstartxref\n" + start + "\n%%EOF\n";
}

QByteArray streamOf(const QByteArray& content, const QByteArray& entries = {}) {
    return "<<" + entries + "/Length " + QByteArray::number(content.size()) + ">>stream\n" +
           content + "\nendstream";
}

QByteArray svgOf(const QByteArray& content, const QByteArray& declared = {}) {
    return (declared.isEmpty() ? QByteArray() : "<!DOCTYPE svg [" + declared + "]>") +
           "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10mm\" height=\"10mm\" "
           "viewBox=\"0 0 10 10\">" +
           content + "</svg>";
}

QByteArray defaults(int count) {
    return "<!ATTLIST g" +
           repeated(count, [](int i) { return " a" + QByteArray::number(i) + " CDATA \"x\""; }) +
           '>';
}

} // namespace

class ReviewM2Repairs : public QObject {
    Q_OBJECT

private slots:
    // First, as the memory of the others would count too. The operands of each form are kept while
    // it draws the next one.
    void formsThatKeepOperands() {
        constexpr int kForms = 16;
        // With sanitizers the whole takes seven minutes. A third of it says less about the memory
        // there; the run without them asks for all of it.
        const int pieces = hobel::test::kIsSanitized ? 100'000 : 300'000;
        const QByteArray operand = '[' + QByteArray("<</a<<>>>>").repeated(pieces) + ']';
        const auto name = [](int i) { return "/F" + QByteArray::number(i); };
        const QByteArray names = repeated(
            kForms, [&](int i) { return name(i) + ' ' + QByteArray::number(10 + i) + " 0 R"; });
        std::vector<std::pair<int, QByteArray>> objects{
            {1, "<</Type/Catalog/Pages 2 0 R>>"},
            {2, "<</Type/Pages/Kids[3 0 R]>>"},
            {3, "<</Type/Page/Contents 4 0 R/Resources<</XObject<<" + names + ">>>>>>"},
            {4, streamOf(operand + "/F0 Do 10 10 m 20 20 l S")}};
        for (int i = 0; i < kForms; ++i)
            objects.emplace_back(10 + i,
                                 streamOf(operand + (i + 1 < kForms ? name(i + 1) + " Do" : ""),
                                          "/Type/XObject/Subtype/Form/BBox[0 0 99 99]"));
        readPdf(pdfOf(objects), {});
        QVERIFY2(peakMemory() < kMostMemory, qPrintable(QString::number(peakMemory())));
    }

    // Each attribute takes a hundred bytes, however short its value is.
    void defaultsForManyElements() {
        readSvg(svgOf(QByteArray("<g/>").repeated(20'000), defaults(1000)), {});
        QVERIFY2(peakMemory() < kMostMemory, qPrintable(QString::number(peakMemory())));
    }

    // Qt compares each default attribute with all others.
    void manyDefaults() {
        const QByteArray file = svgOf("<g/>", defaults(80'000));
        QVERIFY(ends([file] { readSvg(file, asByDefault<SvgOptions>()); }));
    }

    // Every line is gone through for each of the views around it.
    void viewsInViews() {
        constexpr int kDeep = 200;
        const QByteArray file =
            svgOf(QByteArray("<svg width=\"9\" height=\"9\">").repeated(kDeep) + "<path d=\"M1 1" +
                  QByteArray("h1v1h-1v-1").repeated(700'000) + "\"/>" +
                  QByteArray("</svg>").repeated(kDeep));
        QVERIFY(ends([file] { readSvg(file, asByDefault<SvgOptions>()); }));
    }

    void copiesInSvg_data() {
        QTest::addColumn<QByteArray>("copied");
        QTest::addColumn<int>("copies");
        QTest::newRow("elements that draw nothing")
            << QByteArray("<defs/>").repeated(100'000) << 10'000;
        QTest::newRow("long style")
            << "<path d=\"M1 1h1\" style=\"" + QByteArray(";").repeated(1'000'000) + "\"/>"
            << 20'000;
    }
    // What is copied is gone through again for each copy.
    void copiesInSvg() {
        QFETCH(QByteArray, copied);
        QFETCH(int, copies);
        const QByteArray file = svgOf("<g id=\"a\">" + copied + "</g>" +
                                      QByteArray("<use href=\"#a\"/>").repeated(copies));
        QVERIFY(ends([file] { readSvg(file, asByDefault<SvgOptions>()); }));
    }

    // The name of a layer of the file is put before each of its colours.
    void coloursInALongName() {
        const QByteArray content =
            "/OC/G BDC " +
            repeated(200,
                     [](int i) {
                         return "0." + QByteArray::number(1000 + 4 * i) + " 0 0 RG 1 1 m 9 9 l S\n";
                     }) +
            "EMC";
        const QByteArray file =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R/OCProperties<</OCGs[8 0 R]>>>>"},
                   {2, "<</Type/Pages/Kids[3 0 R]>>"},
                   {3, "<</Type/Page/Contents 4 0 R/Resources<</Properties<</G 8 0 R>>>>>>"},
                   {4, streamOf(content)},
                   {8, "<</Type/OCG/Name(" + QByteArray("n").repeated(1'000'000) + ")>>"}});
        PdfOptions options;
        options.layersByColour = true;
        const Imported drawing = readPdf(file, options);
        qsizetype letters = 0;
        for (const ImportedLayer& layer : drawing.layers)
            letters += layer.name.size();
        QVERIFY2(letters < 10'000'000, qPrintable(QString::number(letters)));
    }

    void longNamesInCopies_data() {
        QTest::addColumn<QByteArray>("blocks");
        QTest::addColumn<int>("copies");
        const QByteArray name = QByteArray("n").repeated(1'000'000) + '\n';
        const auto block = [](const QByteArray& called, const QByteArray& content) {
            return "0\nBLOCK\n2\n" + called + content + "0\nENDBLK\n";
        };
        const auto insert = [](const QByteArray& called) {
            return "0\nINSERT\n2\n" + called + "10\n0\n20\n0\n";
        };
        const QByteArray line = "10\n0\n20\n0\n11\n5\n21\n0\n";
        QTest::newRow("block") << block(name, "0\nLINE\n" + line) + block("A\n", insert(name))
                               << 5000;
        QTest::newRow("missing block") << block("A\n", insert(name)) << 5000;
        QTest::newRow("layer") << block("A\n", "0\nLINE\n8\n" + name + line) << 500'000;
        QTest::newRow("kind") << block("B\n", "0\n" + name) + block("A\n", insert("B\n"))
                              << 1'000'000;
    }
    // One long name in a block with many copies, which cost the file nothing.
    void longNamesInCopies() {
        QFETCH(QByteArray, blocks);
        QFETCH(int, copies);
        DxfOptions options;
        options.millimetresPerUnit = 1.0;
        const QByteArray file =
            "0\nSECTION\n2\nBLOCKS\n" + blocks +
            "0\nENDSEC\n0\nSECTION\n2\nENTITIES\n0\nINSERT\n2\nA\n10\n0\n20\n0\n"
            "70\n" +
            QByteArray::number(copies) + "\n0\nENDSEC\n0\nEOF\n";
        QVERIFY(ends([file, options] { readDxf(file, options); }));
    }

    // A parameter entity declares its attributes again each time it is used, for three letters.
    void attributesInAnEntity() {
        const QByteArray list =
            "<!ENTITY % x \"<!ATTLIST g" +
            repeated(300, [](int i) { return " a" + QByteArray::number(i) + " ID ''"; }) + ">\">";
        const auto codeFor = [&](int uses) {
            const QByteArray declared = list + QByteArray("%x;").repeated(uses);
            const Imported drawing =
                readSvg(svgOf("<path stroke=\"red\" d=\"M1 1h1\"/>", declared), {});
            return drawing.error ? drawing.error->code : QString();
        };
        QCOMPARE(codeFor(1), QString());
        QCOMPARE(codeFor(40), u"limit"_s); // 12,000
    }
    // A "%" written as a character is one all the same once the entity is used.
    void attributesInAWrittenEntity_data() {
        QTest::addColumn<QByteArray>("declared");
        const QByteArray list =
            "<!ATTLIST g" +
            repeated(300, [](int i) { return " a" + QByteArray::number(i) + " ID ''"; }) + '>';
        QTest::newRow("used by another entity") << "<!ENTITY % x \"" + list +
                                                       "\"><!ENTITY % a '&#37;x;'>" +
                                                       QByteArray("%a;").repeated(1000);
        QTest::newRow("declared by another entity")
            << "<!ENTITY % w \"&#60;!ENTITY &#37; x '" +
                   QByteArray(list).replace("<", "&#60;").replace("'", "&#34;") + "'>\">%w;" +
                   QByteArray("%x;").repeated(1000);
    }
    void attributesInAWrittenEntity() {
        QFETCH(QByteArray, declared);
        const Imported drawing = readSvg(svgOf("<g/>", declared), {});
        QVERIFY(drawing.error);
        QCOMPARE(drawing.error->code, "limit"_L1);
    }
    // Qt can read encodings in which "%" and "<" are other bytes than in ASCII. What the file names
    // counts from behind the declaration that names it.
    void attributesInAnotherEncoding() {
        QStringEncoder toOther("IBM037");
        if (!toOther.isValid())
            QSKIP("This Qt does not know the encoding.");
        const QByteArray list =
            "<!ENTITY % x \"<!ATTLIST g" +
            repeated(300, [](int i) { return " a" + QByteArray::number(i) + " ID ''"; }) + ">\">";
        const QByteArray plain = svgOf("<g/>", list + QByteArray("%x;").repeated(1000));
        const QByteArray other = toOther(QString::fromLatin1(plain));
        const Imported drawing = readSvg("<?xml version='1.0' encoding='IBM037'?>" + other, {});
        QVERIFY(drawing.error);
    }

    // Only the first line counts. A second one must not make Qt read the rest in another way than
    // it was counted.
    void encodingNamedTwice_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::newRow("no name") << QByteArray("<?xml version='1.0'?>");
        QTest::newRow("UTF-8") << QByteArray("<?xml version='1.0' encoding='UTF-8'?>");
        QTest::newRow("a line") << QByteArray("\n");
        QTest::newRow("another instruction") << QByteArray("<?xml-stylesheet a='?>'?>");
        QTest::newRow("a mark") << QByteArray("\xef\xbb\xbf");
        QTest::newRow("two marks") << QByteArray("\xef\xbb\xbf\xef\xbb\xbf");
    }
    void encodingNamedTwice() {
        QFETCH(const QByteArray, before);
        QStringEncoder toOther("IBM037");
        if (!toOther.isValid())
            QSKIP("This Qt does not know the encoding.");
        const QByteArray plain = svgOf(
            "<g" + repeated(3000, [](int i) { return " a" + QByteArray::number(i) + "=''"; }) +
            "/>");
        const QByteArray other = toOther(QString::fromLatin1(plain));
        const Imported drawing =
            readSvg(before + "<?xml version='1.0' encoding='IBM037'?>" + other, {});
        QVERIFY(drawing.error);
    }

    // The first line is taken off such a file, but its lines still count.
    void lineOfAFaultInAnotherEncoding() {
        QStringEncoder toOther("windows-1252");
        if (!toOther.isValid())
            QSKIP("This Qt does not know the encoding.");
        const Imported drawing = readSvg("<?xml\n version='1.0'\n encoding='windows-1252'\n?>\n"
                                         "<svg>\n<g>\n<rect x=5/></g></svg>",
                                         {});
        QVERIFY(drawing.error);
        QVERIFY2(drawing.error->message.startsWith("Line 7 "_L1),
                 qPrintable(drawing.error->message));
    }

    // A million objects are allowed, and so are 50 million steps. A drawing program that writes
    // out the whole style of each path has to get along with that.
    void ordinaryStyles() {
        constexpr int kPaths = 1000;
        SvgOptions options;
        options.mostWork = options.mostWork / options.mostObjects * kPaths;
        const QByteArray file = svgOf(repeated(kPaths, [](int i) {
            return "<path id=\"path" + QByteArray::number(i) +
                   "\" d=\"M 1,1 l 1,1 h 2\" style=\"fill:none;stroke:#000000;"
                   "stroke-width:0.26458332px;stroke-linecap:butt;stroke-linejoin:miter;"
                   "stroke-miterlimit:4;stroke-dasharray:none;stroke-dashoffset:0;"
                   "stroke-opacity:1;fill-opacity:1;fill-rule:evenodd;display:inline;opacity:1;"
                   "vector-effect:none;marker:none\"/>";
        }));
        const Imported drawing = readSvg(file, options);
        QCOMPARE(drawing.error ? drawing.error->code : QString(), QString());
    }

    // Each one was cut out of the name by itself, with all that follows moved up.
    void escapesInALongName() {
        const QByteArray file = "0\nSECTION\n2\nENTITIES\n0\nLINE\n8\n" +
                                QByteArray("\\U+00e9").repeated(140'000) +
                                "\n10\n0\n20\n0\n11\n5\n21\n0\n0\nENDSEC\n0\nEOF\n";
        QVERIFY(ends([file] { readDxf(file, asByDefault<DxfOptions>()); }));
    }

    // Packed, this is a file of 4 kB. The numbers belong to no instruction, and the form is drawn
    // again until the limit stops it.
    // One function each, or together they would take longer than a test may.
    void numbersInAFormDrawnAgain() { drawnAgain(QByteArray("1 ").repeated(1'900'000)); }
    void dictionariesInAFormDrawnAgain() {
        drawnAgain('[' + QByteArray("<</a<<>>>>").repeated(660'000) + ']');
    }
    void arraysInAFormDrawnAgain() {
        drawnAgain((QByteArray(15, '[') + QByteArray(15, ']')).repeated(126'000));
    }
    void arraysInPlaceOfNamesDrawnAgain() {
        drawnAgain("<<" + QByteArray("[]").repeated(1'900'000) + ">>");
    }
    void arraysInAnInlineImageDrawnAgain() {
        drawnAgain("BI /a [" + QByteArray("[[]]").repeated(900'000) + "] ID EI ");
    }
    // They draw nothing and stay just below the limit. The page is then read a second time, with
    // layers by colour, and the limit starts anew.
    void instructionsInAFormDrawnAgain() { drawnAgain(QByteArray("Do ").repeated(1'200'000), 73); }
    // Each instruction is short, but what it names is not.
    void longNamesUsedByEachInstruction_data() {
        QTest::addColumn<QByteArray>("resources");
        QTest::addColumn<QByteArray>("named");
        QTest::addColumn<QByteArray>("content");
        const QByteArray name = '/' + QByteArray(1'000'000, 'x');
        QTest::newRow("ink") << QByteArray("/ColorSpace<</C[/Separation 5 0 R/DeviceGray null]>>")
                             << name << "/C cs " + QByteArray("1 scn ").repeated(400'000);
        QTest::newRow("kind of object")
            << QByteArray("/XObject<</I 5 0 R>>") << streamOf("x", "/Subtype" + name)
            << QByteArray("/I Do ").repeated(600'000);
    }
    void longNamesUsedByEachInstruction() {
        QFETCH(QByteArray, resources);
        QFETCH(QByteArray, named);
        QFETCH(QByteArray, content);
        const QByteArray file =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                   {2, "<</Type/Pages/Kids[3 0 R]>>"},
                   {3, "<</Type/Page/Contents 4 0 R/Resources<<" + resources + ">>>>"},
                   {4, streamOf(qCompress(content, 9).sliced(4), "/Filter/FlateDecode")},
                   {5, named}});
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }, 2 * kPatience));
    }
    // Eight spaces of 32 inks, each a mixture of the next, with 32 numbers of 32 bits to look up.
    void coloursMixedOfMixedInks() {
        const auto space = [](int i) { return QByteArray::number(10 + i); };
        const QByteArray inks =
            '[' + repeated(32, [](int i) { return "/i" + QByteArray::number(i); }) + ']';
        std::vector<std::pair<int, QByteArray>> objects{
            {1, "<</Type/Catalog/Pages 2 0 R>>"},
            {2, "<</Type/Pages/Kids[3 0 R]>>"},
            {3, "<</Type/Page/Contents 4 0 R/Resources<</ColorSpace<</C 10 0 R>>>>>>"},
            {4,
             streamOf(qCompress("/C cs " + QByteArray("1 scn ").repeated(1'000'000), 9).sliced(4),
                      "/Filter/FlateDecode")},
            {5, streamOf(QByteArray(128, '\x7f'), "/FunctionType 0/BitsPerSample 32/Domain[" +
                                                      QByteArray("0 1 ").repeated(32) + "]/Range[" +
                                                      QByteArray("0 1 ").repeated(32) + "]/Size[" +
                                                      QByteArray("1 ").repeated(32) + ']')}};
        for (int i = 0; i < 8; ++i)
            objects.push_back({10 + i, "[/DeviceN " + inks + ' ' +
                                           (i < 7 ? space(i + 1) + " 0 R" : "/DeviceCMYK") +
                                           " 5 0 R]"});
        const QByteArray file = pdfOf(objects);
        QVERIFY(file.size() < 20'000);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }, 2 * kPatience));
    }
    // Each space keeps the names of its inks. Here they all are one name, in a file of 14 kB when
    // packed. 10000 spaces would take more than 4 GB.
    void spacesThatShareOneLongInkName() {
        constexpr int kSpaces = 3000;
        const auto name = [](int i) { return "/C" + QByteArray::number(i); };
        std::vector<std::pair<int, QByteArray>> objects{
            {1, "<</Type/Catalog/Pages 2 0 R>>"},
            {2, "<</Type/Pages/Kids[3 0 R]>>"},
            {3, "<</Type/Page/Contents 4 0 R/Resources<</ColorSpace 5 0 R>>>>"},
            {4, streamOf(repeated(kSpaces, [&](int i) { return name(i) + " cs "; }))},
            {5, "<<" + repeated(kSpaces, [&](int i) { return name(i) + " 10 0 R"; }) + ">>"},
            {6, '/' + QByteArray(1000, 'x')},
            {7, '[' + QByteArray("6 0 R ").repeated(32) + ']'}};
        for (int i = 0; i < 8; ++i)
            objects.push_back(
                {10 + i, "[/DeviceN 7 0 R" +
                             (i < 7 ? ' ' + QByteArray::number(11 + i) + " 0 R" : "/DeviceCMYK") +
                             ']'});
        const qint64 before = peakFromNow();
        readPdf(pdfOf(objects), {});
        QVERIFY2(peakMemory() < before + 400, qPrintable(QString::number(peakMemory())));
    }
    // What is in a list of kids waits until the kids before it are done, and here the first one is
    // the next list each time. Packed, this is a file of 8 kB. Eight lists would take more than 4
    // GB.
    void kidsThatWait() {
        constexpr int kLists = 4;
        std::vector<std::pair<int, QByteArray>> objects{{1, "<</Type/Catalog/Pages 2 0 R>>"},
                                                        {2, "<</Type/Pages/Kids[10 0 R]>>"},
                                                        {3, "<</Type/Page/Contents 4 0 R>>"},
                                                        {4, streamOf("10 10 m 20 20 l S")}};
        for (int i = 0; i < kLists; ++i)
            objects.push_back({10 + i, "<</Kids[" +
                                           QByteArray::number(i + 1 < kLists ? 11 + i : 3) +
                                           " 0 R" + QByteArray(1'900'000, '/') + "]>>"});
        const QByteArray file = pdfOf(objects);
        const qint64 before = peakFromNow();
        readPdf(file, {});
        QVERIFY2(peakMemory() < before + 800, qPrintable(QString::number(peakMemory())));
    }
    // Each name of a colour space is kept with what it stands for, also if that is nothing.
    void manyNamesOfMissingSpaces() {
        const QByteArray file =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                   {2, "<</Type/Pages/Kids[3 0 R]>>"},
                   {3, "<</Type/Page/Contents 4 0 R/Resources<</ColorSpace<<>>>>>>"},
                   {4, streamOf(repeated(8'000'000, [](int i) {
                        return '/' + QByteArray::number(i, 36) + " cs ";
                    }))}});
        const qint64 before = peakFromNow();
        readPdf(file, {});
        QVERIFY2(peakMemory() < before + 800, qPrintable(QString::number(peakMemory())));
    }
    // The path of each form waits while the next one is drawn. Only the innermost was counted, so
    // 16 of them took more than 4 GB, in a file of 340 kB when packed.
    void pathsThatWaitForForms() {
        constexpr int kForms = 4;
        const QByteArray path = QByteArray("0 0 9 9 re ").repeated(990'000);
        const auto name = [](int i) { return "/F" + QByteArray::number(i); };
        const QByteArray names = repeated(
            kForms, [&](int i) { return name(i) + ' ' + QByteArray::number(10 + i) + " 0 R"; });
        std::vector<std::pair<int, QByteArray>> objects{
            {1, "<</Type/Catalog/Pages 2 0 R>>"},
            {2, "<</Type/Pages/Kids[3 0 R]>>"},
            {3, "<</Type/Page/Contents 4 0 R/Resources<</XObject<<" + names + ">>>>>>"},
            {4, streamOf("/F0 Do")}};
        for (int i = 0; i < kForms; ++i)
            objects.emplace_back(10 + i,
                                 streamOf("n " + path + (i + 1 < kForms ? name(i + 1) + " Do" : ""),
                                          "/Type/XObject/Subtype/Form/BBox[0 0 99 99]"));
        const QByteArray file = pdfOf(objects);
        const qint64 before = peakFromNow();
        readPdf(file, {});
        QVERIFY2(peakMemory() < before + 800, qPrintable(QString::number(peakMemory())));
    }
    // A form can end without painting its path, which then no longer counts.
    void pathsThatFormsLeaveBehind() {
        constexpr int kTimes = 8;
        const QByteArray path = QByteArray("0 0 9 9 re ").repeated(200'000);
        const ImportedPdf result =
            readPdf(pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                           {2, "<</Type/Pages/Kids[3 0 R]>>"},
                           {3, "<</Type/Page/Contents 4 0 R/Resources<</XObject<</F 5 0 R>>>>>>"},
                           {4, streamOf(QByteArray("/F Do 10 10 m 20 20 l S ").repeated(kTimes))},
                           {5, streamOf(path, "/Type/XObject/Subtype/Form/BBox[0 0 99 99]")}}),
                    {});
        QVERIFY2(!result.error, result.error ? qPrintable(result.error->message) : "");
        qsizetype objects = 0;
        for (const ImportedLayer& layer : result.layers)
            objects += std::ssize(layer.objects);
        QCOMPARE(objects, kTimes);
    }
    // Below the deepest level each bracket is an empty array of its own, and takes some seventy
    // bytes. This took 2.5 GB, in a file of 32 kB when packed.
    void bracketsBelowTheDeepestLevel() {
        constexpr int kObjects = 17;
        const QByteArray brackets = "<</X" + QByteArray(1'900'000, '[') + "endobj";
        std::vector<std::pair<int, QByteArray>> objects{
            {1, "<</Type/Catalog/Pages 2 0 R>>"},
            {2, "<</Type/Pages/Kids[" + repeated(kObjects, [](int i) {
                    return QByteArray::number(10 + i) + " 0 R ";
                }) + "]>>"}};
        for (int i = 0; i < kObjects; ++i)
            objects.emplace_back(10 + i, brackets);
        const QByteArray file = pdfOf(objects);
        const qint64 before = peakFromNow();
        readPdf(file, {});
        QVERIFY2(peakMemory() < before + 1000, qPrintable(QString::number(peakMemory())));
    }
    // Each layer keeps its own copy. 3000 of them would take more than 4 GB, in a file of 30 kB
    // when packed.
    void layersThatShareOneLongName() {
        constexpr int kLayers = 100;
        const auto number = [](int i) { return QByteArray::number(10 + i); };
        std::vector<std::pair<int, QByteArray>> objects{
            {1, "<</Type/Catalog/Pages 2 0 R/OCProperties<</OCGs[" +
                    repeated(kLayers, [&](int i) { return number(i) + " 0 R "; }) + "]>>>>"},
            {2, "<</Type/Pages/Kids[3 0 R]>>"},
            {3, "<</Type/Page/Contents 4 0 R/Resources<</Properties<</L 10 0 R>>>>>>"},
            {4, streamOf("/OC /L BDC 10 10 m 20 20 l S EMC")},
            {5, '(' + QByteArray(1'000'000, 'x') + ')'}};
        for (int i = 0; i < kLayers; ++i)
            objects.push_back({10 + i, "<</Type/OCG/Name 5 0 R>>"});
        const ImportedPdf result = readPdf(pdfOf(objects), {});
        qsizetype letters = 0;
        for (const ImportedLayer& layer : result.layers)
            letters += layer.name.size();
        QVERIFY2(result.error || letters < 40'000'000, qPrintable(QString::number(letters)));
    }
    // The word at the end closes all of them, and each one looks for it from the last bracket.
    void gapInManyArraysDrawnAgain() {
        drawnAgain((QByteArray(64, '[') + QByteArray(400'000, ' ') + "endobj ").repeated(9));
    }

    void objectsWithAGap_data() {
        QTest::addColumn<QByteArray>("object");
        QTest::addColumn<int>("objects");
        const QByteArray arrays(62, '[');
        QTest::newRow("spaces") << arrays + QByteArray(4'000'000, ' ') + "endobj" << 200;
        // They close nothing and are passed over like a gap.
        QTest::newRow("brackets") << arrays + QByteArray(4'000'000, ')') + "endobj" << 200;
        QTest::newRow("angle brackets")
            << arrays + QByteArray("> ").repeated(2'000'000) + "endobj" << 200;
        // It could have been a reference, so the reader looks behind the gap and goes back.
        QTest::newRow("two numbers") << "1 1" + QByteArray(20'000'000, ' ') + 'x' << 5000;
    }
    // All objects are at the same place in a stream of objects, which is small when packed. The
    // reader goes back to before the gap, so the gap must be paid for in another way.
    void objectsWithAGap() {
        QFETCH(QByteArray, object);
        QFETCH(int, objects);
        const auto number = [](int i) { return QByteArray::number(10 + i); };
        const QByteArray places = repeated(objects, [&](int i) { return number(i) + " 0 "; });
        const QByteArray kids = repeated(objects, [&](int i) { return ' ' + number(i) + " 0 R"; });
        const QByteArray all =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                   {2, "<</Type/Pages/Kids[3 0 R" + kids + "]>>"},
                   {3, "<</Type/Page/Contents 4 0 R>>"},
                   {4, streamOf("10 10 m 20 20 l S")},
                   {5, streamOf(qCompress(places + object, 9).sliced(4),
                                "/Type/ObjStm/N " + QByteArray::number(objects) + "/First " +
                                    QByteArray::number(places.size()) + "/Filter/FlateDecode")}});
        // Without its table, so that the reader looks for the objects by itself.
        const QByteArray file = all.first(all.lastIndexOf("xref\n1 1\n"));
        QVERIFY(file.size() < 200'000);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // The two numbers behind each dictionary could be a reference, and the comment behind them goes
    // on to the end of the file.
    void gapsBehindDictionaries() {
        const QByteArray file = "%PDF-1.7\n1 0 obj<</Type/Catalog/Pages 2 0 R>>\nendobj\n2 0 "
                                "obj<</Type/Pages/Kids[]>>\n"
                                "endobj\n" +
                                QByteArray("9 0 obj<<>>1 1 %").repeated(100'000);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // Behind the last object. Whether there is one more must not be looked up again for each word.
    void trailersWithoutObjects() {
        const QByteArray file = "%PDF-1.7\n1 0 obj<</Type/Catalog/Pages 2 0 R>>\nendobj\n2 0 "
                                "obj<</Type/Pages/Kids[]>>\n"
                                "endobj\n" +
                                QByteArray("trailer ").repeated(200'000);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // Each table names the next one, and has a text without an end, so it goes on to the end of
    // the file.
    void tablesToTheEndOfTheFile() {
        const QByteArray head = "%PDF-1.7\n";
        const auto table = [](qsizetype next) {
            return "xref trailer<</Prev " + QByteArray::number(next).rightJustified(7, '0') +
                   "/A( ";
        };
        const qsizetype size = table(0).size();
        const QByteArray file =
            head + repeated(30'000, [&](int i) { return table(head.size() + size * (i + 1)); }) +
            "\nstartxref " + QByteArray::number(head.size());
        QVERIFY(file.size() < 1'000'000);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // The length of each stream is said to be in the next one, which has to be read for it.
    void lengthsInALongChain() {
        std::vector<std::pair<int, QByteArray>> objects{{1, "<</Type/Catalog/Pages 2 0 R>>"},
                                                        {2, "<</Type/Pages/Kids[3 0 R]>>"},
                                                        {3, "<</Type/Page/Contents 4 0 R>>"}};
        for (int i = 4; i < 20'000; ++i)
            objects.emplace_back(i, "<</Length " + QByteArray::number(i + 1) +
                                        " 0 R>>stream\n0 0 m 9 9 l S\nendstream");
        const QByteArray file = pdfOf(objects);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

    // 60 kB when packed. Nine tables use the same stream, and it has a row for each byte.
    void rowsOfATableUsedAgain() {
        const QByteArray stream = "7 0 obj" +
                                  streamOf(qCompress(QByteArray(60'000'000, '\0'), 9).sliced(4),
                                           "/Type/XRef/W[1 0 0]/Size 3/Filter/FlateDecode") +
                                  "\nendobj\n";
        const QByteArray head = "%PDF-1.7\n";
        const auto table = [&](qsizetype next) {
            return "xref trailer<</Prev " + QByteArray::number(next).rightJustified(7, '0') +
                   "/XRefStm " + QByteArray::number(head.size()) + ">>\n";
        };
        const qsizetype first = head.size() + stream.size();
        const qsizetype size = table(0).size();
        const QByteArray file = head + stream +
                                repeated(9, [&](int i) { return table(first + size * (i + 1)); }) +
                                "\nstartxref " + QByteArray::number(first);
        QVERIFY(file.size() < 100'000);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }));
    }

private:
    static void drawnAgain(const QByteArray& content, int times = 400) {
        const auto packed = [](const QByteArray& bytes, const QByteArray& entries) {
            return streamOf(qCompress(bytes, 9).sliced(4), entries + "/Filter/FlateDecode");
        };
        const QByteArray file =
            pdfOf({{1, "<</Type/Catalog/Pages 2 0 R>>"},
                   {2, "<</Type/Pages/Kids[3 0 R]>>"},
                   {3, "<</Type/Page/Contents 4 0 R/Resources<</XObject<</F 5 0 R>>>>>>"},
                   {4, packed(QByteArray("/F Do ").repeated(times), {})},
                   {5, packed(content, "/Type/XObject/Subtype/Form/BBox[0 0 99 99]")}});
        QVERIFY(file.size() < 20'000);
        QVERIFY(ends([file] { readPdf(file, asByDefault<PdfOptions>()); }, 3 * kPatience));
    }
};

HOBEL_PARTS_TEST_MAIN(ReviewM2Repairs)
#include "review_m2_repairs.moc"
