// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of how other programs are run for an import (M6-01 to M6-03).
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/converter.h"
#include "hobel/file_reader.h"
#include "support/test_main.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <memory>

using namespace hobel;
using namespace hobel::doc;
using namespace Qt::StringLiterals;

namespace {

constexpr double kPoint = 25.4 / 72.0;
const host::Converter kScript{u"Script"_s, {u"hobel-test-script"_s}, {}, {}, u"Ask somebody."_s};
const QByteArray kDrawing = "\n10 20 moveto 60 20 lineto 60 80 lineto stroke\n";

} // namespace

class ReviewImportPrograms : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    Registry m_registry;

    QString path(const QString& name) const { return m_dir->filePath(name); }
    void write(const QString& name, const QByteArray& bytes, bool isProgram = false) const {
        QFile file(path(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("Cannot write into the temporary folder");
        if (isProgram)
            file.setPermissions(file.permissions() | QFileDevice::ExeOwner);
    }
    // A converter that is a script of the shell, as wrappers of programs often are.
    Result<QByteArray> run(const QByteArray& script, const host::ConverterLimits& limits) const {
        write(u"script"_s, "#!/bin/sh\n" + script, true);
        Result<QByteArray> result = Error{u"not_run"_s, {}, {}, {}};
        Registry registry;
        const auto read = [&](const CommandContext& context,
                              const ImportRequest&) -> Result<ImportedDrawing> {
            result = host::runConverter(context, kScript,
                                        {path(u"script"_s), {}, m_dir->path(), limits});
            return ImportedDrawing{};
        };
        if (!addImportCommand(registry, read))
            qFatal("no command");
        Session session(registry, hobel::test::emptyProject());
        (void)session.run(u"project.import"_s, {{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/x"_s}},
                          Author::Mcp, 0);
        return result;
    }
    static QString textOf(const Result<QByteArray>& result) {
        return result ? u"printed %1 bytes"_s.arg(result.value().size()) : result.error().message;
    }
    Result<Reply> import(const QByteArray& bytes) const {
        write(u"in"_s, bytes);
        Session session(m_registry, hobel::test::emptyProject());
        return session.run(u"project.import"_s, {{u"sheet"_s, u"s1"_s}, {u"file"_s, path(u"in"_s)}},
                           Author::Mcp, 0);
    }
    // The box around it in points.
    static QString boxOf(const Result<Reply>& reply) {
        if (!reply)
            return reply.error().code + u' ' + reply.error().message;
        QStringList all;
        for (const char* name : {"min", "max"})
            for (const int i : {0, 1})
                all << QString::number(
                    std::round(reply.value().value.value(QLatin1String(name))[i].toDouble() /
                               kPoint * 100.0) /
                    100.0);
        return all.join(u' ');
    }

private slots:
    void initTestCase() { QVERIFY(addImportCommand(m_registry, host::readDrawing)); }
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
    }

    // As fast as it can, so that there is always more to read. Ends by itself after 200 MB.
    void printsWithoutAnEnd() {
#ifdef Q_OS_UNIX
        const auto result =
            run("head -c 200000000 /dev/zero\necho > finished\n", {.mostPrinted = 1 << 20});
        QCOMPARE(textOf(result), u"Script could not convert the file: it had too much to say."_s);
        QVERIFY2(!QFile::exists(path(u"finished"_s)), "nobody stopped it");
#else
        QSKIP("Needs a shell");
#endif
    }

    // The same for the time that it may take.
    void printsForTooLong() {
#ifdef Q_OS_UNIX
        QElapsedTimer clock;
        clock.start();
        const auto result = run("head -c 200000000 /dev/zero\nsleep 1\necho > finished\n",
                                {.milliseconds = 20, .mostPrinted = qint64(1) << 30});
        QVERIFY(!result);
        QVERIFY(!QFile::exists(path(u"finished"_s)));
#else
        QSKIP("Needs a shell");
#endif
    }

    // Whatever paper a file asks for, its drawing is where it says.
    void paperOfPostScript_data() {
        QTest::addColumn<QByteArray>("before");
        const auto row = [](const char* name, const char* before) {
            QTest::newRow(name) << QByteArray(before);
        };
        row("none", "");
        row("upright", "<< /PageSize [595 842] >> setpagedevice");
        row("lying", "<< /PageSize [842 595] >> setpagedevice");
        row("not turned", "<< /Orientation 0 >> setpagedevice");
        row("very large", "<< /PageSize [5000 9000] >> setpagedevice");
        row("fitting is asked for",
            "<< /Policies << /PageSize 3 >> /PageSize [842 595] >> setpagedevice");
        row("a picture on it", "<< /PageSize [842 595] /ImagingBBox null >> setpagedevice");
        row("by its name", "a4");
        row("old way", "statusdict /a4tray known { statusdict begin a4tray end } if");
        row("coarse dots", "<< /HWResolution [72 72] >> setpagedevice");
        row("back to the start", "50 50 translate 3 3 scale initmatrix");
        row("copies", "<< /NumCopies 3 >> setpagedevice /#copies 3 def");
        row("both sides", "<< /Duplex true /Tumble true >> setpagedevice");
    }
    void paperOfPostScript() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        for (const char* const end : {"showpage\n", ""})
            QCOMPARE(boxOf(import("%!PS-Adobe-3.0\n" + before + kDrawing + end)), u"10 20 60 80"_s);
    }

    // A file may end itself. What was drawn before is there, or somebody says that it is not.
    void postScriptThatQuits() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QCOMPARE(boxOf(import("%!PS-Adobe-3.0\n" + kDrawing + "showpage quit\n")),
                 u"10 20 60 80"_s);
        const auto early = import("%!PS-Adobe-3.0\n" + kDrawing + "quit\n");
        QVERIFY2(!early || boxOf(early) == u"10 20 60 80"_s, qPrintable(boxOf(early)));
    }

    // The name of a PDF file in a comment does not make it one.
    void postScriptThatNamesPdf() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QCOMPARE(boxOf(import("%!PS-Adobe-3.0\n%%Title: %PDF-1.4 as PostScript\n" + kDrawing +
                              "showpage\n")),
                 u"10 20 60 80"_s);
    }

    // A PostScript program that writes without an end into the page or the output.
    void postScriptThatTalks() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        // 20 MB, where 8 are allowed.
        const auto reply = import("%!PS-Adobe-3.0\n/s 1000 string def 20000 { s print } repeat" +
                                  kDrawing + "showpage\n");
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"converter_failed"_s);
    }
};

HOBEL_TEST_MAIN(ReviewImportPrograms)
#include "review_import_programs.moc"
