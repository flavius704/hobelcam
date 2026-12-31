// SPDX-License-Identifier: EUPL-1.2
// Real files on the way into project.import. What is in them is tested with the readers.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
#include "support/small_pdf.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QStringEncoder>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace hobel;
using namespace hobel::doc;
using hobel::test::smallPdf;
using namespace Qt::StringLiterals;

namespace {

const char* const kSvg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100mm\" "
                         "height=\"50mm\" viewBox=\"0 0 100 50\"><path d=\"M10 10h20\"/></svg>";

// One line on layer 0 or another. `units` is the number after $INSUNITS.
QByteArray dxf(const char* layerName, int units) {
    return "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n" + QByteArray::number(units) +
           "\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n0\nLINE\n8\n" + layerName +
           "\n10\n1\n20\n2\n11\n4\n21\n6\n0\nENDSEC\n0\nEOF\n";
}

// Of Illustrator up to version 8, which no other program explains.
QByteArray oldAi(const char* beforeTheEnd = "") {
    return QByteArray("%!PS-Adobe-3.0 EPSF-3.0\n%%Creator: Adobe Illustrator(TM) 7.0\n"
                      "%%EndComments\n%%EndProlog\n%%EndSetup\n"
                      "%AI5_BeginLayer\n1 1 1 1 0 0 0 0 0 0 Lb\n(Cut) Ln\n"
                      "1 0 0 XA 0 72 m 144 0 L S\nLB\n%AI5_EndLayer--\n") +
           beforeTheEnd + "%%PageTrailer\n%%Trailer\n%%EOF\n";
}

// A line on a page of 2 by 2 inches, from the middle of its lower edge to that of the right one.
QByteArray smallWmf() {
    return QByteArray::fromHex("D7CDC69A"
                               "0000"
                               "00000000C000C000"
                               "6000"
                               "00000000"
                               "0000"
                               "0100"
                               "0900"
                               "0003"
                               "00000000"
                               "0000"
                               "00000000"
                               "0000"
                               "05000000"
                               "1402"
                               "C000"
                               "6000"
                               "05000000"
                               "1302"
                               "6000"
                               "C000"
                               "03000000"
                               "0000");
}

struct Watch final : RunWatch {
    int stopsAt = 0; // the question that is answered with yes, or never
    mutable int asked = 0;
    bool isCancelled() const override { return ++asked >= stopsAt && stopsAt > 0; }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

} // namespace

class TestFileReader : public QObject {
    Q_OBJECT

    Registry m_registry;
    QTemporaryDir m_dir;

    QString write(const QString& name, const QByteArray& bytes) const {
        QFile file(m_dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("Cannot write into the temporary folder");
        return file.fileName();
    }
    Result<Reply> import(const QString& path, const QString& units = {},
                         RunWatch* watch = nullptr) const {
        return importWith(path, units.isEmpty() ? QJsonObject() : QJsonObject{{u"units"_s, units}},
                          watch);
    }
    Result<Reply> importWith(const QString& path, QJsonObject args,
                             RunWatch* watch = nullptr) const {
        Session session(m_registry, hobel::test::emptyProject());
        args.insert(u"sheet"_s, u"s1"_s);
        args.insert(u"file"_s, path);
        return session.run(u"project.import"_s, args, Author::Mcp, 0, watch);
    }
    // "code argument", or the names of the layers and the corners.
    static QString summary(const Result<Reply>& reply) {
        if (!reply)
            return reply.error().code + u' ' + reply.error().argument;
        const QJsonObject value = reply.value().value;
        QStringList names;
        for (const QJsonValue& line : value.value(u"layers"_s).toArray())
            names << line[u"name"_s].toString();
        const auto corner = [&](const char* name) {
            const QJsonValue p = value.value(QLatin1String(name));
            return u"%1,%2"_s.arg(p[0].toDouble()).arg(p[1].toDouble());
        };
        return names.join(u'|') + u' ' + corner("min") + u' ' + corner("max");
    }

    bool takesLayersBy(const QString& path) const {
        const auto reply = import(path);
        return reply && reply.value().value.value(u"takes_layers_by"_s).toBool();
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        QVERIFY(addImportCommand(m_registry, host::readDrawing));
    }

    // By the content, whatever the name is.
    void formats_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("expected");
        const QString svg = u"file 10,40 30,40"_s;
        const QByteArray plain(kSvg);
        const auto encoded = [&](QStringConverter::Encoding encoding, bool mark) {
            QStringEncoder encoder(encoding, mark ? QStringConverter::Flag::WriteBom
                                                  : QStringConverter::Flag::Default);
            const QString declared = u"<?xml version=\"1.0\" encoding=\"UTF-16\"?>"_s;
            return QByteArray(encoder.encode(declared + QString::fromLatin1(plain)));
        };
        QTest::newRow("svg") << plain << svg;
        QTest::newRow("svg after spaces") << " \r\n\t" + plain << svg;
        QTest::newRow("svg with a mark") << "\xef\xbb\xbf" + plain << svg;
        QTest::newRow("svg in utf-16, little end first")
            << encoded(QStringConverter::Utf16LE, true) << svg;
        QTest::newRow("svg in utf-16, big end first")
            << encoded(QStringConverter::Utf16BE, true) << svg;
        QTest::newRow("dxf in mm") << dxf("Cut", 4) << u"Cut 1,2 4,6"_s;
        QTest::newRow("dxf in inches") << dxf("Cut", 1) << u"Cut 25.4,50.8 101.6,152.4"_s;
        QTest::newRow("dxf on layer 0") << dxf("0", 4) << u"0 1,2 4,6"_s;
        QTest::newRow("dxf after spaces") << "  " + dxf("Cut", 4) << u"Cut 1,2 4,6"_s;
        const QByteArray pdf = smallPdf({"1 0 0 RG 1 2 m 4 6 l S"});
        QTest::newRow("pdf") << pdf << u"#ff0000 1,2 4,6"_s;
        QTest::newRow("pdf in a letter") << "Dear customer,\n\n" + pdf << u"#ff0000 1,2 4,6"_s;
        QTest::newRow("pdf without a page") << QByteArray("%PDF-1.7\n") << u"damaged file"_s;
        QTest::newRow("wmf") << smallWmf() << u"#000000 25.4,0 50.8,25.4"_s;
        QTest::newRow("old ai") << oldAi() << u"Cut 0,0 50.8,25.4"_s;
        QTest::newRow("empty") << QByteArray() << u"unknown_format file"_s;
        QTest::newRow("spaces") << QByteArray("  \n") << u"unknown_format file"_s;
        QTest::newRow("text") << QByteArray("Dear customer,\n") << u"unknown_format file"_s;
        QTest::newRow("picture") << QByteArray("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)
                                 << u"unknown_format file"_s;
        QTest::newRow("web page") << QByteArray("<html><body/></html>") << u"not_svg file"_s;
    }
    void formats() {
        QFETCH(const QByteArray, bytes);
        QFETCH(const QString, expected);
        const auto reply = import(write(u"file.txt"_s, bytes));
        QCOMPARE(summary(reply), expected);
        if (!reply)
            QVERIFY(!reply.error().message.isEmpty());
    }

    // Layer 0 is in the table of every file.
    void unusedLayerZero() {
        const auto table = [](const QByteArray& used) {
            const auto layer = [](const QByteArray& name) {
                return "0\nLAYER\n2\n" + name + "\n70\n0\n62\n1\n";
            };
            const QByteArray content = dxf(used.constData(), 4);
            const qsizetype at = content.indexOf("0\nSECTION\n2\nENTITIES");
            return content.first(at) + "0\nSECTION\n2\nTABLES\n0\nTABLE\n2\nLAYER\n" + layer("0") +
                   layer("Unused") + layer("Cut") + "0\nENDTAB\n0\nENDSEC\n" + content.sliced(at);
        };
        QCOMPARE(summary(import(write(u"a.dxf"_s, table("Cut")))), u"Unused|Cut 1,2 4,6");
        QCOMPARE(summary(import(write(u"b.dxf"_s, table("0")))), u"0|Unused|Cut 1,2 4,6");
    }

    // Codes and counts of the notes, and the number of pages.
    static QString about(const Result<Reply>& reply) {
        if (!reply)
            return summary(reply);
        QString text;
        for (const QJsonValue& note : reply.value().value.value(u"notes"_s).toArray())
            text += u"%1 %2; "_s.arg(note[u"code"_s].toString()).arg(note[u"count"_s].toInt());
        return text + QString::number(reply.value().value.value(u"pages"_s).toInt(-1));
    }

    void pages() {
        const QString one = write(u"one.pdf"_s, smallPdf({"1 1 m 2 2 l S"}));
        QCOMPARE(about(import(one)), u"1");
        const QString three = write(
            u"three.pdf"_s, smallPdf({"1 1 m 2 2 l S", "3 3 m 4 4 l S", "BT ET 5 5 m 6 6 l S"}));
        const auto first = import(three);
        QCOMPARE(summary(first), u"#000000 1,1 2,2");
        QCOMPARE(about(first), u"other_pages 2; 3");
        QCOMPARE(first.value().value.value(u"notes"_s)[0][u"message"_s].toString(),
                 u"The file has 3 pages. This is the first. Pass page for another.");
        // Before all others, of which only the first ones are shown.
        const QString text =
            write(u"text.pdf"_s, smallPdf({"BT /F 9 Tf (x) Tj ET 1 1 m 2 2 l S", "3 3 m 4 4 l S"}));
        QCOMPARE(about(import(text)), u"other_pages 1; unsupported 1; 2");
        // Whoever chose one knows.
        QCOMPARE(about(importWith(three, {{u"page"_s, 1}})), u"3");
        QCOMPARE(summary(importWith(three, {{u"page"_s, 2}})), u"#000000 3,3 4,4");
        QCOMPARE(summary(importWith(three, {{u"page"_s, 3}})), u"#000000 5,5 6,6");
        const auto none = importWith(three, {{u"page"_s, 4}});
        QCOMPARE(summary(none), u"no_such_page page");
        QCOMPARE(none.error().data.value(u"pages"_s), QJsonValue(3));
        QCOMPARE(about(import(write(u"a.svg"_s, kSvg))), u"-1");
    }

    // By the file it would be filled up to the missing side. Closing it is left to the user.
    void filledStaysOpen() {
        Session session(m_registry, hobel::test::emptyProject());
        const QString path =
            write(u"filled.pdf"_s, smallPdf({"1 1 m 5 1 l 5 4 l f 1 1 m 5 1 l 5 4 l h f"}));
        QVERIFY(session.run(u"project.import"_s, {{u"sheet"_s, u"s1"_s}, {u"file"_s, path}},
                            Author::Mcp));
        QStringList kinds;
        for (const auto& layer : session.project().sheets.front()->layers)
            for (const auto& object : layer->objects)
                for (const auto& contour : std::get<Path>(object->content).contours)
                    kinds << u"%1 %2"_s.arg(contour.segments().size())
                                 .arg(contour.closed() ? u"closed"_s : u"open"_s);
        QCOMPARE(kinds, QStringList({u"2 open"_s, u"3 closed"_s}));
    }

    void unitsOfPdf() {
        const QString path = write(u"a.pdf"_s, smallPdf({"1 1 m 2 3 l S"}));
        const auto larger = import(path, u"cm"_s);
        QCOMPARE(summary(larger), u"#000000 10,10 20,30");
        QCOMPARE(about(larger), u"other_units 1; 1");
    }

    void layersByColour() {
        // One layer of the file with two colours.
        QByteArray bytes = smallPdf({"/OC /a BDC 1 0 0 RG 1 1 m 2 2 l S 0 1 0 RG 3 3 m 4 4 l S "
                                     "EMC"});
        // Without moving anything, so the table stays right.
        const QByteArray empty = "/Resources << >> >>";
        QCOMPARE(bytes.count(empty), 1);
        bytes.replace(empty, "/Resources 90 0 R >>");
        const qsizetype at = bytes.indexOf("xref");
        bytes.insert(at, "90 0 obj\n<< /Properties << /a 91 0 R >> >>\nendobj\n"
                         "91 0 obj\n<< /Type /OCG /Name (Cut) >>\nendobj\n");
        bytes.replace("/Type /Catalog",
                      "/Type /Catalog /OCProperties << /OCGs [91 0 R] /D << >> >>");
        const QString path = write(u"layers.pdf"_s, bytes);
        QCOMPARE(summary(import(path)), u"Cut 1,1 4,4");
        QCOMPARE(summary(importWith(path, {{u"layers_by"_s, u"file"_s}})), u"Cut 1,1 4,4");
        QCOMPARE(summary(importWith(path, {{u"layers_by"_s, u"colour"_s}})),
                 u"Cut #ff0000|Cut #00ff00 1,1 4,4");
        QVERIFY(takesLayersBy(path));
    }

    void optionsOfOtherFormats() {
        for (const QString& path : {write(u"o.svg"_s, kSvg), write(u"o.dxf"_s, dxf("Cut", 4))}) {
            const auto page = importWith(path, {{u"page"_s, 1}});
            QCOMPARE(summary(page), u"unsupported_option page");
            QVERIFY(page.error().message.startsWith(path.endsWith(u"svg") ? u"SVG"_s : u"DXF"_s));
            QCOMPARE(page.error().hint, u"Leave out page.");
            QCOMPARE(summary(importWith(path, {{u"layers_by"_s, u"colour"_s}})),
                     u"unsupported_option layers_by");
            QVERIFY(importWith(path, {{u"layers_by"_s, u"file"_s}}));
            QVERIFY(!takesLayersBy(path));
        }
        // The layers of these are by colour anyway.
        const QString wmf = write(u"o.wmf"_s, smallWmf());
        const auto page = importWith(wmf, {{u"page"_s, 1}});
        QCOMPARE(summary(page), u"unsupported_option page");
        QCOMPARE(page.error().message, u"WMF files have no pages.");
        for (const QString& by : {u"file"_s, u"colour"_s})
            QCOMPARE(summary(importWith(wmf, {{u"layers_by"_s, by}})), u"#000000 25.4,0 50.8,25.4");
        QVERIFY(!takesLayersBy(wmf));
        const QString ai = write(u"o.ai"_s, oldAi());
        const auto pageOfAi = importWith(ai, {{u"page"_s, 1}});
        QCOMPARE(summary(pageOfAi), u"unsupported_option page");
        QCOMPARE(pageOfAi.error().message, u"Old Illustrator files have no pages.");
        QCOMPARE(summary(importWith(ai, {{u"layers_by"_s, u"file"_s}})), u"Cut 0,0 50.8,25.4");
        QCOMPARE(summary(importWith(ai, {{u"layers_by"_s, u"colour"_s}})),
                 u"Cut #ff0000 0,0 50.8,25.4");
        QVERIFY(takesLayersBy(ai));
        QCOMPARE(summary(importWith(ai, {{u"units"_s, u"mm"_s}})), u"Cut 0,0 144,72");
        // What is wrong with the file comes first.
        const auto other = importWith(write(u"o.txt"_s, "Hello"), {{u"page"_s, 1}});
        QCOMPARE(summary(other), u"unknown_format file");
        QCOMPARE(other.error().message,
                 u"This is not an SVG, DXF, DWG, PDF, AI, EPS, CDR or WMF file.");
    }

    void unknownUnits() {
        const QString path = write(u"plain.dxf"_s, dxf("Cut", 0));
        const auto refused = import(path);
        QCOMPARE(summary(refused), u"unknown_units units");
        QVERIFY(!refused.error().hint.isEmpty());
        // In units of the file, to choose by.
        QCOMPARE(refused.error().data.value(u"min"_s), QJsonValue(QJsonArray{1, 2}));
        QCOMPARE(refused.error().data.value(u"max"_s), QJsonValue(QJsonArray{4, 6}));
        QCOMPARE(summary(import(path, u"cm"_s)), u"Cut 10,20 40,60");
        // They count before those of the file.
        QCOMPARE(summary(import(write(u"inch.dxf"_s, dxf("Cut", 1)), u"mm"_s)), u"Cut 1,2 4,6");
    }

    void paths() {
        QCOMPARE(summary(import(u"sign.dxf"_s)), u"invalid_format file");
#ifdef Q_OS_WIN
        // The drive, or the folder on it, would be the one the host works in.
        for (const QString& file : {u"/sign.dxf"_s, u"\\sign.dxf"_s, u"C:sign.dxf"_s})
            QCOMPARE(summary(import(file)), u"invalid_format file");
#endif
        QCOMPARE(summary(import(m_dir.filePath(u"none.dxf"_s))), u"not_found file");
        const auto folder = import(m_dir.path());
        QCOMPARE(summary(folder), u"not_a_file file");
        QVERIFY(folder.error().message.endsWith(u"is a folder."));
        const QString name = u"\u0160onas \U0001fab5.svg"_s;
        QCOMPARE(summary(import(write(name, kSvg))), u"\u0160onas \U0001fab5 10,40 30,40");
#ifdef Q_OS_WIN
        // Such a folder comes from another system. Qt takes its dot off and reads the file next
        // door.
        QVERIFY(QDir(m_dir.path()).mkdir(u"sub"_s));
        write(u"sub/part.svg"_s, kSvg);
        const QString whole = u"//?/"_s + m_dir.path();
        QCOMPARE(summary(import(whole + u"/sub/part.svg"_s)), u"part 10,40 30,40");
        for (const QString& other :
             {u"/sub./part.svg"_s, u"/sub /part.svg"_s, u"/sub/part.svg."_s, u"/sub/none.svg "_s})
            QCOMPARE(summary(import(whole + other)), u"invalid_path file");
        QCOMPARE(summary(import(whole + u"/sub/../sub/./part.svg"_s)), u"part 10,40 30,40");
#endif
#ifdef Q_OS_UNIX
        // Must not wait for somebody who writes into it.
        const QString pipe = m_dir.filePath(u"pipe"_s);
        QCOMPARE(mkfifo(QFile::encodeName(pipe).constData(), 0600), 0);
        QCOMPARE(summary(import(pipe)), u"not_a_file file");
        QCOMPARE(summary(import(u"/dev/zero"_s)), u"not_a_file file");
        const QString closed = write(u"closed.svg"_s, kSvg);
        QVERIFY(QFile::setPermissions(closed, QFile::Permissions()));
        if (QFile readable(closed); !readable.open(QIODevice::ReadOnly)) // not as root
            QCOMPARE(summary(import(closed)), u"cannot_read file");
#endif
    }

    // Refused by its size, before any of it is in memory.
    void tooLarge() {
        const QString path = write(u"large.dxf"_s, {});
        const qint64 size = qint64(1) << 30; // takes no room on most disks
        QVERIFY(QFile::resize(path, size));
        const auto refused = import(path);
        QCOMPARE(summary(refused), u"limit file");
        QCOMPARE(refused.error().data.value(u"measured"_s).toInteger(), size);
        QCOMPARE(refused.error().data.value(u"allowed"_s).toInteger(), qint64(256) << 20);
    }

    void cancelled() {
        const QString path = write(u"a.svg"_s, kSvg);
        Watch watch;
        QVERIFY(import(path, {}, &watch));
        watch.stopsAt = 1;
        QCOMPARE(summary(import(path, {}, &watch)), CommandContext::cancelled().code + u' ');
        // Between two blocks, so the rest of the file is not read.
        const QString large = write(u"large.svg"_s, QByteArray(qsizetype(20) << 20, ' ') + kSvg);
        watch.stopsAt = watch.asked + 3;
        QCOMPARE(summary(import(large, {}, &watch)), CommandContext::cancelled().code + u' ');
        QCOMPARE(watch.asked, watch.stopsAt);
    }
};

HOBEL_TEST_MAIN(TestFileReader)
#include "tst_file_reader.moc"
