// SPDX-License-Identifier: EUPL-1.2
// Real files on the way into project.import. What is in them is tested with the readers.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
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
        Session session(m_registry, hobel::test::emptyProject());
        QJsonObject args{{u"sheet"_s, u"s1"_s}, {u"file"_s, path}};
        if (!units.isEmpty())
            args.insert(u"units"_s, units);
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
        QTest::newRow("empty") << QByteArray() << u"unknown_format file"_s;
        QTest::newRow("spaces") << QByteArray("  \n") << u"unknown_format file"_s;
        QTest::newRow("text") << QByteArray("Dear customer,\n") << u"unknown_format file"_s;
        QTest::newRow("picture") << QByteArray("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)
                                 << u"unknown_format file"_s;
        QTest::newRow("web page") << QByteArray("<html><body/></html>") << u"not_svg file"_s;
        QTest::newRow("dwg") << QByteArray("AC1032\0\0\0\0", 10) << u"not_dxf file"_s;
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
        QCOMPARE(summary(import(m_dir.filePath(u"none.dxf"_s))), u"not_found file");
        const auto folder = import(m_dir.path());
        QCOMPARE(summary(folder), u"not_a_file file");
        QVERIFY(folder.error().message.endsWith(u"is a folder."));
        const QString name = u"\u0160onas \U0001fab5.svg"_s;
        QCOMPARE(summary(import(write(name, kSvg))), u"\u0160onas \U0001fab5 10,40 30,40");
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
