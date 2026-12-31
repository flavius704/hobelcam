// SPDX-License-Identifier: EUPL-1.2
// Finding and running external programs, with one that stands in for a real converter.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/converter.h"
#include "support/test_main.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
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

const host::Converter kStub{u"Stub"_s, {u"hobel-test-converter"_s}, {}, {}, u"Ask somebody."_s};

} // namespace

class TestConverter : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QByteArray m_path;

    // As project.import does it, since only a command has a context.
    Result<QByteArray> run(const QStringList& arguments, const host::ConverterLimits& limits = {},
                           RunWatch* watch = nullptr,
                           const QString& program = QStringLiteral(HOBEL_STUB_CONVERTER)) const {
        Result<QByteArray> result = Error{u"not_run"_s, {}, {}, {}};
        Registry registry;
        const auto read = [&](const CommandContext& context,
                              const ImportRequest&) -> Result<ImportedDrawing> {
            result =
                host::runConverter(context, kStub, {program, arguments, m_dir->path(), limits});
            return ImportedDrawing{};
        };
        if (!addImportCommand(registry, read))
            qFatal("no command");
        Session session(registry, hobel::test::emptyProject());
        (void)session.run(u"project.import"_s, {{u"sheet"_s, u"s1"_s}, {u"file"_s, u"/x"_s}},
                          Author::Mcp, 0, watch);
        return result;
    }
    static QString textOf(const Result<QByteArray>& result) {
        return result ? u"printed "_s + QString::fromUtf8(result.value())
                      : result.error().code + u' ' + result.error().message;
    }
    // Whether it goes on after runConverter() has come back.
    bool isAlive() const {
        const auto sign = [&] {
            QFile file(m_dir->filePath(u"alive"_s));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const QByteArray before = sign();
        QTest::qSleep(200);
        return sign() != before;
    }
    // A folder with the stand-in in it, under this name.
    QString folderWith(const QString& folder, const QString& program) const {
        const QString path = m_dir->filePath(folder);
#ifdef Q_OS_WIN
        const QString name = program + u".exe"_s;
#else
        const QString& name = program;
#endif
        if (!QDir().mkpath(path) ||
            !QFile::copy(QStringLiteral(HOBEL_STUB_CONVERTER), path + u'/' + name))
            qFatal("cannot copy the converter");
        return path;
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        m_path = qgetenv("PATH");
        qunsetenv("HOBEL_CONVERTERS");
    }
    void cleanup() {
        qputenv("PATH", m_path);
        qunsetenv("HOBEL_CONVERTERS");
    }

    // No shell takes them apart.
    void argumentsArriveAsTheyAre() {
        const QStringList odd{
            u"arguments"_s, u"two words"_s, u"\"quoted\""_s, u"$(id) `id` $HOME"_s,
            u"; exit 1"_s,  u"*"_s,         u"ž漢"_s,        u"-x"_s};
        // Qt takes letters with accents apart for macOS, where that is the same name of a file.
        QCOMPARE(textOf(run(odd)).normalized(QString::NormalizationForm_C),
                 u"printed "_s + odd.join(u'\n') + u'\n');
    }

    void worksInItsFolder() {
        qputenv("GS_OPTIONS", "-dNOSAFER");
        qputenv("GS_DEVICE", "x11");
        const auto result = run({u"surroundings"_s});
        qunsetenv("GS_OPTIONS");
        qunsetenv("GS_DEVICE");
        QVERIFY(result);
        const QStringList lines = QString::fromUtf8(result.value()).trimmed().split(u'\n');
        QCOMPARE(lines.size(), 7);
        const QString folder = QDir::toNativeSeparators(m_dir->path());
        QCOMPARE(lines.mid(0, 6),
                 (QStringList{u"TMPDIR="_s + folder, u"TEMP="_s + folder, u"TMP="_s + folder,
                              u"LC_ALL=C"_s, u"GS_OPTIONS=-"_s, u"GS_DEVICE=-"_s}));
        QCOMPARE(QDir(lines[6]).canonicalPath(), QDir(m_dir->path()).canonicalPath());
    }

    void failures_data() {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<QString>("reason");
        const auto fails = [](const char* text) {
            return QStringList{u"fail"_s, QString::fromUtf8(text)};
        };
        QTest::newRow("the line with the error")
            << fails("Hello\r\n\nError: /undefined in  nonsense\nOperand stack:\nerror")
            << u"Error: /undefined in nonsense"_s;
        QTest::newRow("the first line") << fails("\n\n broken file \nmore") << u"broken file"_s;
        QTest::newRow("nothing") << fails("") << u"it gave no reason."_s;
        QTest::newRow("long") << QStringList{u"fail"_s, QString(5000, u'e')} << QString(300, u'e');
#ifdef Q_OS_UNIX
        QTest::newRow("crash") << QStringList{u"crash"_s} << u"it ended too early."_s;
#endif
    }
    void failures() {
        QFETCH(const QStringList, arguments);
        QFETCH(const QString, reason);
        const auto result = run(arguments);
        QCOMPARE(textOf(result), u"converter_failed Stub could not convert the file: "_s + reason);
        QCOMPARE(result.error().argument, u"file"_s);
    }

    void notAProgram() {
        QVERIFY(textOf(run({}, {}, nullptr, m_dir->filePath(u"none"_s)))
                    .startsWith(u"converter_failed Stub could not convert the file: "_s));
    }

    void takesTooLong() {
        QElapsedTimer clock;
        clock.start();
        QCOMPARE(
            textOf(run({u"sleep"_s}, {.milliseconds = 1000})),
            u"converter_failed Stub could not convert the file: it took longer than 1 seconds."_s);
        QVERIFY2(clock.elapsed() < 8000, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(QFile::exists(m_dir->filePath(u"alive"_s)));
        QVERIFY(!isAlive());
    }

    void cancelled() {
        // Before it starts, and while it runs.
        Watch first;
        first.stopsAt = 2; // the session asks once itself
        const auto never = run({u"sleep"_s}, {}, &first);
        Watch later;
        later.stopsAt = 20;
        const auto stopped = run({u"sleep"_s}, {}, &later);
        QVERIFY(!never && !stopped);
        QCOMPARE(never.error().code, u"cancelled"_s);
        QCOMPARE(stopped.error().code, u"cancelled"_s);
        QVERIFY(!isAlive());
    }

    void saysTooMuch() {
        QCOMPARE(textOf(run({u"chatter"_s}, {.mostPrinted = 1 << 20})),
                 u"converter_failed Stub could not convert the file: it had too much to say."_s);
    }

    void writesTooMuch() {
#ifdef Q_OS_UNIX
        QVERIFY(run({u"write"_s}));
        QCOMPARE(QFile(m_dir->filePath(u"big"_s)).size(), 16 << 20);
        QVERIFY(QFile::remove(m_dir->filePath(u"big"_s)));
        const auto result = run({u"write"_s}, {.mostWritten = 1 << 20});
        QVERIFY(!result);
        QCOMPARE(result.error().code, u"converter_failed"_s);
        QCOMPARE(QFile(m_dir->filePath(u"big"_s)).size(), 1 << 20);
#else
        QSKIP("Only Unix has this limit");
#endif
    }

    void takesTooMuchMemory() {
#ifdef Q_OS_LINUX
        const QStringList oneAndAHalf{u"allocate"_s, u"1610612736"_s};
        QVERIFY(run(oneAndAHalf));
        QCOMPARE(textOf(run(oneAndAHalf, {.mostMemory = qint64(1) << 30})),
                 u"converter_failed Stub could not convert the file: Error: no memory"_s);
#else
        QSKIP("Only tried on Linux");
#endif
    }

    // HOBEL_CONVERTERS comes before the PATH, and the best name before the best folder.
    void isFound() {
        host::Converter converter = kStub;
        converter.programs = {u"hobel-test-best"_s, u"hobel-test-second"_s};
        const QString onPath = folderWith(u"path"_s, u"hobel-test-best"_s);
        const QString given = folderWith(u"given"_s, u"hobel-test-second"_s);
        const auto folderOf = [&] {
            const auto found = host::findConverter(converter);
            return found ? QFileInfo(found.value()).path() : found.error().code;
        };
        QCOMPARE(folderOf(), u"missing_converter"_s);
        qputenv("PATH", m_path + QDir::listSeparator().toLatin1() + QFile::encodeName(onPath));
        QCOMPARE(folderOf(), onPath);
        const QByteArray folders =
            "nowhere" + QByteArray(1, QDir::listSeparator().toLatin1()) + QFile::encodeName(given);
        qputenv("HOBEL_CONVERTERS", folders);
        QCOMPARE(folderOf(), given);
        (void)folderWith(u"given"_s, u"hobel-test-best"_s);
        QCOMPARE(QFileInfo(host::findConverter(converter).value()).completeBaseName(),
                 u"hobel-test-best"_s);
    }

    // The host has a directory of its own, which nobody means.
    void relativeFoldersDoNotCount() {
        (void)folderWith(u"near"_s, kStub.programs[0]);
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(m_dir->path()));
        qputenv("HOBEL_CONVERTERS", "near");
        const auto found = host::findConverter(kStub);
        QVERIFY(QDir::setCurrent(before));
        QVERIFY(!found);
    }

    void isMissing() {
        const auto found = host::findConverter(kStub);
        QVERIFY(!found);
        QCOMPARE(found.error().code, u"missing_converter"_s);
        QCOMPARE(found.error().argument, u"file"_s);
        QCOMPARE(found.error().message, u"This kind of file needs Stub, which was not found."_s);
        QCOMPARE(found.error().hint, u"Ask somebody. If it is installed, put its folder into "
                                     "HOBEL_CONVERTERS."_s);
        QCOMPARE(found.error().data.value(u"programs"_s).toArray(),
                 QJsonArray{u"hobel-test-converter"_s});
    }
};

HOBEL_TEST_MAIN(TestConverter)
#include "tst_converter.moc"
