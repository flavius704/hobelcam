// SPDX-License-Identifier: EUPL-1.2
// DWG files on the way into project.import, with a program that stands in for LibreDWG, and with
// the real one where it is installed.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/dwg.h"
#include "hobel/file_reader.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace hobel;
using namespace hobel::doc;
using namespace Qt::StringLiterals;

namespace {

struct Watch final : RunWatch {
    int stopsAt = 0; // the question that is answered with yes, or never
    mutable int asked = 0;
    bool isCancelled() const override { return ++asked >= stopsAt && stopsAt > 0; }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

const QByteArray kStart("AC1032\0", 7);

// A line from 1, 2 to 4, 6.
QByteArray dxf(const char* units = "4") {
    return QByteArray("0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n") + units +
           "\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n0\nLINE\n8\nCut\n10\n1\n20\n2\n11\n4\n21\n6\n"
           "0\nENDSEC\n0\nEOF\n";
}

} // namespace

class TestDwg : public QObject {
    Q_OBJECT

    Registry m_registry;
    QTemporaryDir m_dir;
    QByteArray m_path;

    QString write(const QString& name, const QByteArray& bytes) const {
        QFile file(m_dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("Cannot write into the temporary folder");
        return file.fileName();
    }
    // A folder with the stand-in in it.
    QString folder(const QString& name) const {
        const QString path = m_dir.filePath(name);
#ifdef Q_OS_WIN
        const QString program = path + u"/dwg2dxf.exe"_s;
#else
        const QString program = path + u"/dwg2dxf"_s;
#endif
        if (!QFile::exists(program) &&
            (!QDir().mkpath(path) || !QFile::copy(QStringLiteral(HOBEL_STUB_DWG2DXF), program)))
            qFatal("cannot copy the converter");
        return path;
    }
    Result<Reply> import(const QByteArray& bytes, QJsonObject args = {},
                         RunWatch* watch = nullptr) const {
        Session session(m_registry, hobel::test::emptyProject());
        args.insert(u"sheet"_s, u"s1"_s);
        args.insert(u"file"_s, write(u"a.dwg"_s, bytes));
        return session.run(u"project.import"_s, args, Author::Mcp, 0, watch);
    }
    // The code of the error and what it is about, or the corners.
    static QString summary(const Result<Reply>& reply) {
        if (!reply)
            return reply.error().code + u' ' + reply.error().argument;
        const auto corner = [&](const char* name) {
            const QJsonValue p = reply.value().value.value(QLatin1String(name));
            return u"%1,%2"_s.arg(p[0].toDouble()).arg(p[1].toDouble());
        };
        return corner("min") + u' ' + corner("max");
    }
    static QStringList notesOf(const Result<Reply>& reply) {
        QStringList all;
        if (reply)
            for (const QJsonValue& note : reply.value().value.value(u"notes"_s).toArray())
                all << u"%1 %2 %3"_s.arg(note[u"code"_s].toString(), note[u"what"_s].toString())
                           .arg(note[u"count"_s].toInteger());
        return all;
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        QVERIFY(addImportCommand(m_registry, host::readDrawing));
        m_path = qgetenv("PATH");
    }
    void init() {
        qputenv("PATH", m_path);
        qputenv("HOBEL_CONVERTERS", QDir::toNativeSeparators(folder(u"libre"_s)).toLocal8Bit());
    }
    void cleanupTestCase() { qunsetenv("HOBEL_CONVERTERS"); }

    void isKnownByItsStart() {
        for (const char* const version : {"AC1032", "AC1009", "AC2.10", "AC1.50"})
            QVERIFY(host::looksLikeDwg(QByteArray(version) + '\0'));
        QVERIFY(!host::looksLikeDwg("AC1032"));
        QVERIFY(!host::looksLikeDwg("AC1032\n"));
        QVERIFY(!host::looksLikeDwg(QByteArray("ACTION\0", 7)));
        QVERIFY(!host::looksLikeDwg(QByteArray("AB1032\0", 7)));
        QVERIFY(!host::looksLikeDwg(""));
    }

    void comesInAsDxf() {
        const auto reply = import(kStart + dxf());
        QCOMPARE(summary(reply), u"1,2 4,6"_s);
        QCOMPARE(notesOf(reply), QStringList());
        QCOMPARE(summary(import(kStart + dxf("1"))), u"25.4,50.8 101.6,152.4"_s);
        // The units are asked for as with DXF.
        QCOMPARE(summary(import(kStart + dxf("0"))), u"unknown_units units"_s);
        QCOMPARE(summary(import(kStart + dxf("0"), {{u"units"_s, u"cm"_s}})), u"10,20 40,60"_s);
        const auto page = import(kStart + dxf(), {{u"page"_s, 1}});
        QCOMPARE(summary(page), u"unsupported_option page"_s);
        QVERIFY(page.error().message.startsWith(u"DWG"));
    }

    // The lines are as version 0.14 writes them.
    void saysWhatIsMissing() {
        const QByteArray printed =
            "!Warning: Unhandled Class entity 505 ACAD_TABLE (0x481ff) 91/2A4\n"
            "!Warning: Unhandled Class entity 505 ACAD_TABLE (0x481ff) 91/2A4\n"
            "!Warning: Unhandled Class entity 505 ACAD_TABLE (0x481ff) 92/2A5\n"
            "!Warning: Unstable Class entity 503 HELIX (0x9ff) 17/1F\n"
            "!Warning: Unhandled Class object 512 MATERIAL (0x481) 40/33\n"
            "!Warning: checksum: 0x12345678 (calculated) mismatch\n"
            "!ERROR: Invalid num_pages 0, skip\n"
            "!ERROR: Preview overflow 119 + 1 > 0\n";
        const auto reply = import(kStart + printed + dxf());
        QCOMPARE(summary(reply), u"1,2 4,6"_s);
        QCOMPARE(notesOf(reply),
                 (QStringList{u"not_converted ACAD_TABLE 2"_s, u"not_converted HELIX 1"_s}));
        const QJsonArray notes = reply.value().value.value(u"notes"_s).toArray();
        QCOMPARE(notes[0][u"message"_s].toString(),
                 u"2 ACAD_TABLE objects were left out, because LibreDWG does not convert them."_s);
        QCOMPARE(notes[1][u"message"_s].toString(),
                 u"1 HELIX object was left out, because LibreDWG does not convert it."_s);
    }

    void saysThatSomethingWasWrong() {
        const auto reply = import(kStart + "!ERROR: Invalid handle 77\n!ERROR: More\n" + dxf());
        QCOMPARE(summary(reply), u"1,2 4,6"_s);
        QCOMPARE(notesOf(reply), QStringList{u"converter_errors  2"_s});
        QVERIFY(reply.value()
                    .value.value(u"notes"_s)
                    .toArray()[0][u"message"_s]
                    .toString()
                    .endsWith(u"It said first: Invalid handle 77"));
    }

    void failures() {
        const auto broken = import(kStart + "!ERROR: Failed to decode file\n!!\n");
        QCOMPARE(summary(broken), u"converter_failed file"_s);
        QVERIFY2(broken.error().message.contains(u"Failed to decode file"),
                 qPrintable(broken.error().message));
        QCOMPARE(summary(import(kStart)), u"converter_failed file"_s); // it wrote nothing
        QVERIFY(!import(kStart + "This is no DXF file.\n"));
    }

    // libdxfrw has a program of this name too.
    void isAnother() {
        qputenv("HOBEL_CONVERTERS", QDir::toNativeSeparators(folder(u"other"_s)).toLocal8Bit());
        const auto reply = import(kStart + dxf());
        QCOMPARE(summary(reply), u"missing_converter file"_s);
        QVERIFY(reply.error().message.contains(u"is not its dwg2dxf"));
        QVERIFY(reply.error().hint.contains(u"HOBEL_CONVERTERS"));
    }

    void isMissing() {
        qunsetenv("HOBEL_CONVERTERS");
        qputenv("PATH", m_dir.path().toLocal8Bit());
        const auto reply = import(kStart + dxf());
        if (reply || reply.error().code != u"missing_converter")
            QSKIP("LibreDWG is installed in one of its usual places");
        QCOMPARE(summary(reply), u"missing_converter file"_s);
        QVERIFY(reply.error().message.contains(u"LibreDWG"));
    }

    void isCancelled() {
        Watch counting;
        QVERIFY(import(kStart + dxf(), {}, &counting));
        QVERIFY(counting.asked > 3);
        for (int i = 1; i <= 3; ++i) {
            Watch watch;
            watch.stopsAt = i;
            QCOMPARE(summary(import(kStart + dxf(), {}, &watch)), u"cancelled "_s);
        }
    }

    // LibreDWG can make DWG files too, so none has to be kept here.
    void realOne() {
        qunsetenv("HOBEL_CONVERTERS");
        const QString writer = QStandardPaths::findExecutable(u"dwgadd"_s);
        const QString reader = QStandardPaths::findExecutable(u"dwg2dxf"_s);
        if (writer.isEmpty() || reader.isEmpty())
            QSKIP("LibreDWG is not installed");
        const QString to = m_dir.filePath(u"real.dwg"_s);
        QProcess process;
        process.start(writer, {u"-o"_s, to, write(u"real.add"_s, "line (1 2 0) (4 6 0)\n")});
        QVERIFY(process.waitForFinished());
        QFile file(to);
        QVERIFY2(file.open(QIODevice::ReadOnly), process.readAllStandardError().constData());
        QCOMPARE(summary(import(file.readAll(), {{u"units"_s, u"mm"_s}})), u"1,2 4,6"_s);
    }
};

HOBEL_TEST_MAIN(TestDwg)
#include "tst_dwg.moc"
