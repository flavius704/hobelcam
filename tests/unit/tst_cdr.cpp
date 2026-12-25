// SPDX-License-Identifier: EUPL-1.2
// CorelDRAW files on the way into project.import, with a program that stands in for cdr2xhtml and
// for Inkscape, and with the real ones where they are installed. Nothing we have can make a CDR
// file, so the real ones only get one that they cannot read.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/cdr.h"
#include "hobel/file_reader.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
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

const QByteArray kStart("RIFF\0\0\0\0CDRC", 12);

// An inch high and two wide, with a line that begins half an inch above its lower left corner.
QByteArray page(const char* look = "stroke='#ff0000'", const char* to = "72") {
    return QByteArray("width='2in' height='1in' viewBox='0 0 144 72'>\n<path d='M0,36 L") + to +
           ",36' style='' fill='none' " + look + "/>\n";
}

} // namespace

class TestCdr : public QObject {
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
    // Only the folder with the stand-ins for these programs counts.
    void have(const QStringList& programs) const {
        const QString path = m_dir.filePath(u"bin-"_s + programs.join(u'-'));
        for (const QString& name : programs) {
#ifdef Q_OS_WIN
            const QString program = path + u'/' + name + u".exe"_s;
#else
            const QString program = path + u'/' + name;
#endif
            if (!QFile::exists(program) &&
                (!QDir().mkpath(path) || !QFile::copy(QStringLiteral(HOBEL_STUB_CDR), program)))
                qFatal("cannot copy the converter");
        }
        qputenv("HOBEL_CONVERTERS", QDir::toNativeSeparators(path).toLocal8Bit());
    }
    Result<Reply> import(const QByteArray& bytes, QJsonObject args = {},
                         RunWatch* watch = nullptr) const {
        Session session(m_registry, hobel::test::emptyProject());
        args.insert(u"sheet"_s, u"s1"_s);
        args.insert(u"file"_s, write(u"a.cdr"_s, bytes));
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
        have({u"cdr2xhtml"_s});
    }
    void cleanupTestCase() { qunsetenv("HOBEL_CONVERTERS"); }

    void isKnownByItsStart() {
        const auto zip = [](const char* type) {
            return "PK\x03\x04" + QByteArray(26, '\0') + "mimetype" + type + QByteArray(80, 'x');
        };
        for (const char* const start : {"CDR9", "CDRA", "CDRC", "cdr8"})
            QVERIFY(host::looksLikeCdr(QByteArray("RIFF\x10\x20\0\0", 8) + start + "vrsn"));
        QVERIFY(host::looksLikeCdr(zip("application/x-vnd.corel.draw.document+zip")));
        QVERIFY(host::looksLikeCdr(zip("application/x-vnd.corel.zcf.draw.document+zip")));
        QVERIFY(!host::looksLikeCdr(zip("application/vnd.oasis.opendocument.graphics")));
        QVERIFY(!host::looksLikeCdr(zip("application/x-vnd.corel.photopaint+zip")));
        QVERIFY(!host::looksLikeCdr(QByteArray("RIFF\0\0\0\0WAVEfmt ", 16)));
        QVERIFY(!host::looksLikeCdr(QByteArray("RIFF\0\0\0\0", 8)));
        QVERIFY(!host::looksLikeCdr(QByteArray("PK\x03\x04", 4)));
        QVERIFY(!host::looksLikeCdr(""));
    }

    void comesInAsSvg() {
        const auto reply = import(kStart + page());
        QCOMPARE(summary(reply), u"0,12.7 25.4,12.7"_s);
        QCOMPARE(notesOf(reply), QStringList());
        QCOMPARE(reply.value().value.value(u"pages"_s).toInteger(), 1);
        QCOMPARE(reply.value().value.value(u"takes_layers_by"_s), QJsonValue(false));
        QCOMPARE(summary(import(kStart + page(), {{u"units"_s, u"mm"_s}})), u"0,36 72,36"_s);
        const auto byColour = import(kStart + page(), {{u"layers_by"_s, u"colour"_s}});
        QCOMPARE(summary(byColour), u"unsupported_option layers_by"_s);
        QVERIFY(byColour.error().message.startsWith(u"CDR"));
    }

    void pages() {
        const QByteArray file =
            kStart + page() + "---\n" + page("stroke='#ff0000'", "144") + "---\n" + page();
        const auto first = import(file);
        QCOMPARE(summary(first), u"0,12.7 25.4,12.7"_s);
        QCOMPARE(notesOf(first), QStringList{u"other_pages  2"_s});
        QCOMPARE(first.value().value.value(u"pages"_s).toInteger(), 3);
        const auto second = import(file, {{u"page"_s, 2}});
        QCOMPARE(summary(second), u"0,12.7 50.8,12.7"_s);
        QCOMPARE(notesOf(second), QStringList());
        const auto fourth = import(file, {{u"page"_s, 4}});
        QCOMPARE(summary(fourth), u"no_such_page page"_s);
        QCOMPARE(fourth.error().data.value(u"pages"_s).toInteger(), 3);
    }

    // libcdr loses the filling of many shapes.
    void takesWhatHasNoLook() {
        const auto reply = import(kStart + page(""));
        QCOMPARE(summary(reply), u"0,12.7 25.4,12.7"_s);
        QCOMPARE(notesOf(reply), QStringList{u"unpainted path 1"_s});
    }

    void failures() {
        const auto unknown = import(kStart + "!!\n");
        QCOMPARE(summary(unknown), u"converter_failed file"_s);
        QVERIFY2(unknown.error().message.contains(u"unsupported version"),
                 qPrintable(unknown.error().message));
        const auto empty = import(kStart);
        QCOMPARE(summary(empty), u"converter_failed file"_s);
        QVERIFY(empty.error().message.contains(u"no page"));
    }

    void withInkscape() {
        have({u"inkscape"_s});
        const auto reply = import(kStart + page("") + "---\n" + page());
        QCOMPARE(summary(reply), u"0,12.7 25.4,12.7"_s);
        QCOMPARE(notesOf(reply), (QStringList{u"unpainted path 1"_s, u"first_page_only  1"_s}));
        QVERIFY(!reply.value().value.contains(u"pages"_s)); // it is not known
        QCOMPARE(summary(import(kStart + page(), {{u"page"_s, 1}})), u"0,12.7 25.4,12.7"_s);
        QCOMPARE(summary(import(kStart + page(), {{u"page"_s, 2}})), u"unsupported_option page"_s);
        // It ends as if all were well.
        QCOMPARE(summary(import(kStart + "!!\n")), u"converter_failed file"_s);
        // The other one knows all pages.
        have({u"inkscape"_s, u"cdr2xhtml"_s});
        QCOMPARE(notesOf(import(kStart + page())), QStringList());
    }

    void isMissing() {
        qunsetenv("HOBEL_CONVERTERS");
        qputenv("PATH", m_dir.path().toLocal8Bit());
        const auto reply = import(kStart + page());
        if (reply || reply.error().code != u"missing_converter")
            QSKIP("A converter is installed in one of its usual places");
        QCOMPARE(summary(reply), u"missing_converter file"_s);
        QVERIFY(reply.error().message.contains(u"libcdr"));
        QVERIFY(reply.error().message.contains(u"Inkscape"));
    }

    void isCancelled() {
        Watch counting;
        QVERIFY(import(kStart + page(), {}, &counting));
        QVERIFY(counting.asked > 2);
        for (int i = 1; i <= 2; ++i) {
            Watch watch;
            watch.stopsAt = i;
            QCOMPARE(summary(import(kStart + page(), {}, &watch)), u"cancelled "_s);
        }
    }

    void realOnes_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("libcdr") << u"cdr2xhtml"_s;
        QTest::newRow("Inkscape") << u"inkscape"_s;
    }
    void realOnes() {
        QFETCH(const QString, name);
        const QString program = QStandardPaths::findExecutable(name);
        if (program.isEmpty())
            QSKIP("It is not installed");
#ifdef Q_OS_UNIX
        // Alone in a folder, or the other one could be found first.
        const QString path = m_dir.filePath(u"real-"_s + name);
        QVERIFY(QDir().mkpath(path));
        QVERIFY(QFile::link(program, path + u'/' + name));
        qputenv("HOBEL_CONVERTERS", path.toLocal8Bit());
        const auto reply = import(kStart + QByteArray(200, 'x'));
        QCOMPARE(summary(reply), u"converter_failed file"_s);
        QVERIFY(reply.error().message.startsWith(name == u"inkscape" ? u"Inkscape" : u"libcdr"));
#else
        QSKIP("Links to programs work differently here");
#endif
    }
};

HOBEL_TEST_MAIN(TestCdr)
#include "tst_cdr.moc"
