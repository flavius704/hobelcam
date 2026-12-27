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
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>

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
    Result<Reply> import(const QByteArray& bytes, QJsonObject how = {}) const {
        write(u"in"_s, bytes);
        Session session(m_registry, hobel::test::emptyProject());
        how.insert(u"sheet"_s, u"s1"_s);
        how.insert(u"file"_s, path(u"in"_s));
        return session.run(u"project.import"_s, how, Author::Mcp, 0);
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

    static QString noteCodes(const Result<Reply>& reply) {
        QStringList all;
        if (reply)
            for (const QJsonValue& note : reply.value().value.value(u"notes"_s).toArray())
                all << note[u"code"_s].toString();
        all.sort();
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

    // Too much is too much, however quickly it was said.
    void printsTooMuchAtOnce() {
#ifdef Q_OS_UNIX
        const auto result = run("head -c 3000 /dev/zero\n", {.mostPrinted = 1000});
        QCOMPARE(textOf(result), u"Script could not convert the file: it had too much to say."_s);
#else
        QSKIP("Needs a shell");
#endif
    }

    // runConverter() "has ended the program before it returns", and that has to be true for what
    // the program started too. It ends by itself after 6 seconds.
    void whatItStartedEndsToo() {
#ifdef Q_OS_UNIX
        const auto result = run("(i=0; while [ $i -lt 60 ]; do echo $i > alive; sleep 0.1; "
                                "i=$((i+1)); done)\necho end\n",
                                {.milliseconds = 500});
        QVERIFY(!result);
        const auto sign = [&] {
            QFile file(path(u"alive"_s));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QTest::qSleep(200);
        const QByteArray before = sign();
        QVERIFY(!before.isEmpty());
        QTest::qSleep(500);
        QCOMPARE(sign(), before);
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

    // A file can turn its page and move it. Where the drawing is then can be argued about, but
    // not that it is there, in its size and near.
    void turnedAndMovedPages_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::newRow("turned once") << QByteArray("<< /Orientation 1 >> setpagedevice");
        QTest::newRow("upside down") << QByteArray("<< /Orientation 2 >> setpagedevice");
        QTest::newRow("lying") << QByteArray(
            "<< /PageSize [595 842] /Orientation 3 >> setpagedevice");
        QTest::newRow("moved") << QByteArray("<< /PageOffset [20 30] >> setpagedevice");
        QTest::newRow("not moved") << QByteArray("<< /PageOffset [0 0] >> setpagedevice");
    }
    void turnedAndMovedPages() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        const auto reply = import("%!PS-Adobe-3.0\n" + before + kDrawing + "showpage\n");
        if (!reply)
            return; // to refuse it is honest too
        const QString got =
            boxOf(reply) + u' ' +
            QString::fromUtf8(QJsonDocument(reply.value().value).toJson(QJsonDocument::Compact));
        QVERIFY2(reply.value().value.value(u"total"_s).toInt() == 1, qPrintable(got));
        const QJsonValue low = reply.value().value.value(u"min"_s);
        const QJsonValue high = reply.value().value.value(u"max"_s);
        double sides[2];
        for (const int i : {0, 1}) {
            sides[i] = (high[i].toDouble() - low[i].toDouble()) / kPoint;
            QVERIFY2(std::abs(low[i].toDouble()) / kPoint < 2000.0, qPrintable(got));
        }
        QVERIFY2(std::abs(std::min(sides[0], sides[1]) - 50.0) < 0.01 &&
                     std::abs(std::max(sides[0], sides[1]) - 60.0) < 0.01,
                 qPrintable(got));
    }

    // Old programs paint the whole page white first. The drawing must not get coarse by that.
    void paintedPage() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        write(u"in"_s, "%!PS-Adobe-3.0\ngsave clippath 1 setgray fill grestore\n"
                       "10.123 20.456 moveto 60.789 20.456 lineto stroke showpage\n");
        Session session(m_registry, hobel::test::emptyProject());
        const auto reply = session.run(
            u"project.import"_s, {{u"sheet"_s, u"s1"_s}, {u"file"_s, path(u"in"_s)}}, Author::Mcp);
        QVERIFY(reply);
        double nearest = 1e300;
        for (const LayerPtr& layer : session.project().sheets.front()->layers)
            for (const ObjectPtr& object : layer->objects)
                if (const Path* const drawn = std::get_if<Path>(&object->content))
                    for (const geom::Contour& contour : drawn->contours)
                        nearest =
                            std::min(nearest, geom::distance(contour.start(),
                                                             geom::Vec2{10.123, 20.456} * kPoint));
        QVERIFY2(nearest < 0.0025, qPrintable(QString::number(nearest) + u" mm"));
    }

    // The same however it asks, and with what its page does by itself.
    void oddPageSettings_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QString>("box");
        const auto row = [](const char* name, const char* before,
                            const QString& box = u"10 20 60 80"_s) {
            QTest::newRow(name) << QByteArray(before) << box;
        };
        row("page of a typesetter", "statusdict begin 612 792 30 1 setpageparams end");
        row("margin of a typesetter", "statusdict begin 30 setpagemargin end");
        row("margins of a typesetter", "statusdict begin 20 30 setmargins end");
        row("if there is one",
            "/setpagedevice where { pop << /Orientation 1 >> setpagedevice } if");
        row("cannot be changed", "<< /Orientation 3 >> readonly setpagedevice");
        row("as it was", "currentpagedevice setpagedevice");
        row("others stay", "<< /Orientation 1 /Install { 2 2 scale } >> setpagedevice",
            u"20 40 120 160"_s);
        row("turned by itself", "<< /Install { 90 rotate } >> setpagedevice", u"-80 10 -20 60"_s);
        row("for each page", "<< /BeginPage { pop 2 2 scale } >> setpagedevice",
            u"20 40 120 160"_s);
        row("own file dictionary", "<< /Orientation 1 >> dup setpagedevice /Orientation get 1 ne "
                                   "{ 5 5 translate } if");
        row("no dictionary", "{ 5 setpagedevice } stopped { 5 ne { 9 9 translate } if } if");
        row("wrong values", "{ << /PageSize [1 (a)] >> setpagedevice } stopped { type /dicttype ne "
                            "{ 9 9 translate } if } if count 0 ne { 9 9 translate } if");
        row("saved and back", "save << /Orientation 1 >> setpagedevice restore");
    }
    void oddPageSettings() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        QFETCH(const QString, box);
        QCOMPARE(boxOf(import("%!PS-Adobe-3.0\n" + before + kDrawing + "showpage\n")), box);
    }

    // Paint on the whole page is left out with a note, whatever paper was asked for, and does not
    // change where the drawing is.
    void paintedPapers_data() { paperOfPostScript_data(); }
    void paintedPapers() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        const auto reply =
            import("%!PS-Adobe-3.0\n" + before + " gsave clippath 1 setgray fill grestore" +
                   kDrawing + "showpage\n");
        QCOMPARE(boxOf(reply), u"10 20 60 80"_s);
        QCOMPARE(reply.value().value.value(u"total"_s).toInt(), 1);
        QCOMPARE(noteCodes(reply), u"whole_page"_s);
    }
    void onlyPaint() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        const auto reply = import("%!PS-Adobe-3.0\nclippath fill showpage\n");
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"total"_s).toInt(), 0);
        QCOMPARE(noteCodes(reply), u"whole_page"_s);
    }

    // A rectangle around everything, which is a sheet to be cut out, is no page.
    void ownRectangles_data() {
        QTest::addColumn<QByteArray>("rectangle");
        QTest::addColumn<QString>("box");
        const auto row = [](const char* rectangle, const QString& box) {
            QTest::newRow(rectangle) << QByteArray(rectangle) << box;
        };
        row("0 0 595 842", u"0 0 595 842"_s);
        row("0.99 0.01 100.02 50.98", u"0.99 0.01 101.01 50.99"_s);
        row("-0.5 -0.5 1 1", u"-0.5 -0.5 0.5 0.5"_s);
        row("0 0 14400 14400", u"0 0 14400 14400"_s);
        row("-30000 -20000 90000 70000", u"-30000 -20000 60000 50000"_s);
    }
    void ownRectangles() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, rectangle);
        QFETCH(const QString, box);
        for (const char* const paint : {"rectstroke", "rectfill"}) {
            // Alone, and on a page that is painted first and cut to it.
            QCOMPARE(boxOf(import("%!PS-Adobe-3.0\n" + rectangle + ' ' + paint + " showpage\n")),
                     box);
            QCOMPARE(
                boxOf(import("%!PS-Adobe-3.0\ngsave clippath 1 setgray fill grestore " + rectangle +
                             " rectclip " + rectangle + ' ' + paint + " showpage\n")),
                box);
        }
        QCOMPARE(
            boxOf(import("%!PS-Adobe-3.0\n" + rectangle + " rectclip clippath fill showpage\n")),
            box);
    }

    // Ways past the replaced setpagedevice. To refuse them is honest too.
    void pagesPastTheRepair_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::newRow("system dictionary first")
            << QByteArray("systemdict begin << /Orientation 1 >> setpagedevice end");
        QTest::newRow("from the system dictionary")
            << QByteArray("<< /PageOffset [0 0] >> systemdict /setpagedevice get exec");
    }
    void pagesPastTheRepair() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        const auto reply = import("%!PS-Adobe-3.0\n" + before + kDrawing + "showpage\n");
        QVERIFY2(!reply || boxOf(reply) == u"10 20 60 80", qPrintable(boxOf(reply)));
    }

    // A dictionary of local memory can be used while new things go into global memory. Only a copy
    // of it cannot be there. Without the replaced setpagedevice this file is read.
    void localPageInGlobalMemory() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QCOMPARE(boxOf(import("%!PS-Adobe-3.0\n<< /PageSize [595 842] >> true setglobal "
                              "setpagedevice false setglobal" +
                              kDrawing + "showpage\n")),
                 u"10 20 60 80"_s);
    }

    // It asks how large the page is, and paints that. The answer has to be its own size, or
    // somebody has to say that the drawing got coarse.
    void paintedBySize() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        const auto reply = import("%!PS-Adobe-3.0\n<< /PageSize [595 842] >> setpagedevice\n"
                                  "1 setgray 0 0 currentpagedevice /PageSize get aload pop "
                                  "rectfill 0 setgray" +
                                  kDrawing + "showpage\n");
        QVERIFY2(boxOf(reply) == u"0 0 595 842" || !noteCodes(reply).isEmpty(),
                 qPrintable(boxOf(reply)));
    }

    // The page is looked at when it ends. What is sound must not be refused for that, and the kind
    // of memory in use is the business of the file.
    void soundPages_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("after");
        QTest::addColumn<QString>("notes");
        const auto row = [](const char* name, const char* before, const char* after = "showpage",
                            const QString& notes = {}) {
            QTest::newRow(name) << QByteArray(before) << QByteArray(after) << notes;
        };
        row("no end of the page", "", "");
        row("quits", "", "quit");
        row("copies", "/#copies 3 def", "copypage showpage", u"other_pages"_s);
        row("size and back", "save << /PageSize [595 842] >> setpagedevice restore");
        row("narrow page", "<< /PageSize [20 600] >> setpagedevice");
        row("other dots", "<< /HWResolution [300 300] >> setpagedevice");
        row("no turn, past the repair", "<< /Orientation 0 >> systemdict /setpagedevice get exec");
        row("turned in between", "gsave << /Orientation 1 >> setpagedevice grestore");
        row("no device in between", "gsave nulldevice 0 0 moveto 500 5 lineto stroke grestore");
        row("own end of the page", "<< /EndPage { exch pop 2 ne } /Orientation 1 >> setpagedevice");
        row("left in a mess",
            "save 1 2 3 20 { 5 dict begin } repeat /known 1 def /get { pop } def "
            "/currentpagedevice { 5 } def /eq { stop } def",
            "showpage 4 5 mark");
        row("a mess without an end", "gsave 7 dict begin /not { stop } def /and 5 def", "[ 1 2");
        row("ends without a device", "", "showpage nulldevice");
        row("global stays", "true setglobal << /PageSize [595 842] >> setpagedevice "
                            "currentglobal not { 5 5 translate } if false setglobal");
        row("local stays",
            "true setglobal 5 dict dup /PageSize [595 842] put false setglobal setpagedevice "
            "currentglobal { 5 5 translate } if");
        row("after an error", "<< /Install 5 >> { setpagedevice } stopped not { 9 9 translate } "
                              "if count 1 ne { 9 9 translate } if clear currentglobal "
                              "{ 5 5 translate } if");
    }
    void soundPages() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        QFETCH(const QByteArray, after);
        QFETCH(const QString, notes);
        const auto reply = import("%!PS-Adobe-3.0\n" + before + kDrawing + after + '\n');
        QCOMPARE(boxOf(reply), u"10 20 60 80"_s);
        QCOMPARE(noteCodes(reply), notes);
    }

    // What the note says has to be true: nothing is further off, near 0, 0 or far from it, also
    // for lines in scaled and turned coordinates.
    void coarseIsTrue_data() {
        QTest::addColumn<double>("size"); // points
        QTest::addColumn<QByteArray>("units");
        QTest::addColumn<double>("unit"); // mm
        QTest::newRow("200 m") << 566929.0 << QByteArray() << kPoint;
        QTest::newRow("500 m") << 1417323.0 << QByteArray() << kPoint;
        QTest::newRow("1 km") << 2834646.0 << QByteArray() << kPoint;
        QTest::newRow("points as inches") << 28801.0 << QByteArray("inch") << 25.4;
    }
    void coarseIsTrue() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const double, size);
        QFETCH(const QByteArray, units);
        QFETCH(const double, unit);
        QJsonObject how;
        if (!units.isEmpty())
            how.insert(u"units"_s, QString::fromLatin1(units));
        const QByteArray far = QByteArray::number(size, 'f', 1);
        const QByteArray third = QByteArray::number(size / 3.0, 'f', 4);
        for (const QByteArray& drawing :
             {"0.3 0.7 moveto " + far + " 100.2 lineto stroke",
              "3 1 scale 0.1 0.7 moveto " + third + " 100.2 lineto stroke",
              "0.3 0.7 " + far + " 0.3 sub 99.5 rectfill"}) {
            const auto reply = import("%!PS-Adobe-3.0\n" + drawing + " showpage\n", how);
            QVERIFY(reply);
            double told = 0.0;
            for (const QJsonValue& note : reply.value().value.value(u"notes"_s).toArray())
                if (note[u"code"_s].toString() == u"coarse")
                    told = note[u"what"_s].toString().toDouble();
            QVERIFY2(told > 0.01, drawing.constData());
            const QJsonObject& all = reply.value().value;
            const auto isOff = [&](const char* corner, double x, double y) {
                const QJsonValue at = all.value(QLatin1String(corner));
                return std::max(std::abs(at[0].toDouble() - x * unit),
                                std::abs(at[1].toDouble() - y * unit));
            };
            const double off = std::max(isOff("min", 0.3, 0.7), isOff("max", size, 100.2));
            // The note rounds to two digits.
            QVERIFY2(off <= 1.05 * told, qPrintable(u"%1 mm off, told %2"_s.arg(off).arg(told)));
        }
    }

    // Lines that are scaled more in one direction than in the other are written with a matrix of
    // their own. With what it loses, places still have to be as good as is said.
    void turnedAndScaled_data() {
        QTest::addColumn<double>("size"); // points
        for (const double metres : {0.5, 2.0, 5.0, 10.0, 25.0, 50.0, 100.0})
            QTest::addRow("%g m", metres) << metres * 1000.0 / kPoint;
    }
    void turnedAndScaled() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const double, size);
        const double length = std::round(size / 1.7);
        const auto reply =
            import("%!PS-Adobe-3.0\n33 rotate 1.7 1 scale 0 0 moveto " +
                   QByteArray::number(length, 'f', 0) + " 0 lineto stroke showpage\n");
        QVERIFY(reply);
        const QJsonValue max = reply.value().value.value("max"_L1);
        const double angle = 33.0 * std::numbers::pi / 180.0;
        const double along = length * 1.7 * kPoint;
        const double off = std::max(std::abs(max[0].toDouble() - along * std::cos(angle)),
                                    std::abs(max[1].toDouble() - along * std::sin(angle)));
        double told = 0.01; // without a note
        for (const QJsonValue& note : reply.value().value.value(u"notes"_s).toArray())
            if (note[u"code"_s].toString() == u"coarse")
                told = note[u"what"_s].toString().toDouble();
        QVERIFY2(off <= 1.05 * told, qPrintable(u"%1 mm off, told %2"_s.arg(off).arg(told)));
    }

    // Both notes about what Ghostscript gave, for one page of several.
    void poorPages() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        const QByteArray file = "%!PS-Adobe-3.0\n" + kDrawing + "showpage showpage\n" +
                                "0 0 moveto 900000 0 lineto stroke showpage\n";
        QCOMPARE(noteCodes(import(file)), u"other_pages"_s);
        QCOMPARE(noteCodes(import(file, {{u"page"_s, 1}})), u""_s);
        QCOMPARE(noteCodes(import(file, {{u"page"_s, 2}})), u"nothing_drawn"_s);
        QCOMPARE(noteCodes(import(file, {{u"page"_s, 3}})), u"coarse"_s);
    }

    // Only what is on the page that is asked for says how large it is.
    void pageBesideALargeOne_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("after");
        const auto row = [](const char* name, const char* before, const char* after) {
            QTest::newRow(name) << QByteArray(before) << QByteArray(after);
        };
        row("plain", "", " showpage ");
        row("saved", "save ", " showpage restore ");
        row("saved, shown after it", "save ", " restore showpage ");
        row("copies", "/#copies 3 def ", " showpage ");
        row("own end of the page", "<< /EndPage { exch pop 2 ne } >> setpagedevice ", " showpage ");
        row("painted white", "gsave clippath 1 setgray fill grestore ", " showpage ");
    }
    void pageBesideALargeOne() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        QFETCH(const QByteArray, after);
        const QByteArray large = before + "0 0 moveto 900000 0 lineto stroke" + after;
        const QByteArray small = before + kDrawing + after;
        const QByteArray file = "%!PS-Adobe-3.0\n" + large + small + "showpage " + small + large;
        const auto noted = [&](int page) {
            QStringList codes = noteCodes(import(file, {{u"page"_s, page}})).split(u' ');
            codes.removeAll(u"whole_page"_s);
            return codes.join(u' ');
        };
        QCOMPARE(noted(1), u"coarse"_s);
        QCOMPARE(noted(2), u""_s);
        QCOMPARE(noted(3), u"nothing_drawn"_s);
        QCOMPARE(noted(4), u""_s);
        QCOMPARE(noted(5), u"coarse"_s);
        QCOMPARE(boxOf(import(file, {{u"page"_s, 4}})), u"10 20 60 80"_s);
    }

    // The end of the page is not looked at if the file does not say showpage, or catches the error.
    // Many EPS files leave showpage out, and their page comes out all the same.
    void movedPagesWithoutAnEnd_data() {
        QTest::addColumn<QByteArray>("after");
        QTest::newRow("no showpage") << QByteArray();
        QTest::newRow("error caught") << QByteArray("{ showpage } stopped pop");
    }
    void movedPagesWithoutAnEnd() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, after);
        const auto reply =
            import("%!PS-Adobe-3.0\n<< /PageOffset [0 0] >> systemdict /setpagedevice get exec" +
                   kDrawing + after + '\n');
        QVERIFY2(!reply || boxOf(reply) == u"10 20 60 80", qPrintable(boxOf(reply)));
    }

    // A drawing of 2 m, given in inches, is not "so large that places can be up to 0.13 mm off":
    // its places are right to a thousandth.
    void coarseWithoutReason() {
        if (QStandardPaths::findExecutable(u"gs"_s).isEmpty())
            QSKIP("Ghostscript is not installed");
        const auto reply = import("%!PS-Adobe-3.0\n10.123 20.456 moveto 70.789 90.012 lineto "
                                  "stroke showpage\n",
                                  {{u"units"_s, u"inch"_s}});
        QVERIFY2(reply, qPrintable(boxOf(reply)));
        const QJsonObject& all = reply.value().value;
        const QJsonValue min = all.value("min"_L1);
        const QJsonValue max = all.value("max"_L1);
        const double off = std::max({std::abs(min[0].toDouble() - 10.123 * 25.4),
                                     std::abs(min[1].toDouble() - 20.456 * 25.4),
                                     std::abs(max[0].toDouble() - 70.789 * 25.4),
                                     std::abs(max[1].toDouble() - 90.012 * 25.4)});
        QVERIFY2(off < 0.005, qPrintable(u"%1 mm off"_s.arg(off)));
        QVERIFY2(!noteCodes(reply).contains(u"coarse"), qPrintable(noteCodes(reply)));
    }

    // It ends by itself in the very moment that it is stopped, again and again. Whoever gets that
    // wrong ends this program, waits without an end, or gives an error of its own.
    void endsWhenStopped() {
#ifdef Q_OS_UNIX
        QElapsedTimer clock;
        clock.start();
        int stopped = 0;
        for (int i = 0; i < 150; ++i) {
            const auto result = run("echo x\nsleep 0.0" + QByteArray::number(i % 10) + "\n",
                                    {.milliseconds = 30 + i % 40, .mostPrinted = i % 3});
            if (!result) {
                ++stopped;
                QVERIFY2(textOf(result).endsWith(u"it had too much to say."_s) ||
                             textOf(result).contains(u"it took longer than"_s),
                         qPrintable(textOf(result)));
            } else {
                QCOMPARE(result.value(), QByteArray("x\n"));
            }
        }
        QVERIFY(stopped > 0 && stopped < 150);
        QVERIFY2(clock.elapsed() < 60'000, qPrintable(QString::number(clock.elapsed())));
#else
        QSKIP("Needs a shell");
#endif
    }

    // What it leaves behind keeps the output open, which is no reason to wait for that.
    void leavesSomethingBehind() {
#ifdef Q_OS_UNIX
        QElapsedTimer clock;
        clock.start();
        const auto result = run("sleep 5 &\necho x\n", {});
        QCOMPARE(textOf(result), u"printed 2 bytes"_s);
        QVERIFY2(clock.elapsed() < 4000, qPrintable(QString::number(clock.elapsed())));
#else
        QSKIP("Needs a shell");
#endif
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
