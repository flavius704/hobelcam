// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of the command line with the real program: names of files that are not
// UTF-8, and output that nobody takes.
#include "support/test_main.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

class ReviewCliEnds : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QByteArray m_error;

    // Through a shell, as a QString cannot hold every name of a file. "$0" is the program.
    int shell(const char* line) {
        QProcess program;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char* name : {"XDG_RUNTIME_DIR", "XDG_STATE_HOME"})
            environment.insert(QString::fromLatin1(name), m_dir->path());
        program.setProcessEnvironment(environment);
        const QString work = m_dir->path() + QStringLiteral("/work");
        if (!QDir().mkpath(work))
            return -1;
        program.setWorkingDirectory(work);
        program.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QString::fromLatin1(line),
                                                  QStringLiteral(HOBEL_PROGRAM)});
        if (!program.waitForFinished(60000) || program.exitStatus() != QProcess::NormalExit)
            return -1;
        m_error = program.readAllStandardError();
        return program.exitCode();
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
    }

    // Refused, or that very file. Never one with another name.
    void namesThatAreNotUtf8() {
        const int code = shell("\"$0\" project new \"$(printf 'a\\377.hbl')\"");
        QVERIFY2(code >= 0, m_error);
        // Whether there is one with the bytes, and how many there are at all.
        const bool isExact = shell("test -e \"$(printf 'a\\377.hbl')\"") == 0;
        const bool isAny = shell("test -n \"$(ls)\"") == 0;
        QCOMPARE(isAny, isExact);
        QCOMPARE(code == 0, isExact);
    }

    // docs/command-line.md: with --json every line of stderr is an object.
    void errorsAreJsonWhenNobodyReads() {
        QCOMPARE(shell("\"$0\" project new a.hbl"), 0);
        const int code = shell("\"$0\" layer add a.hbl --sheet s1 --json >&-");
        QCOMPARE(code, 4);
        QVERIFY(!m_error.isEmpty());
        for (const QByteArray& line : m_error.trimmed().split('\n'))
            QVERIFY2(QJsonDocument::fromJson(line).isObject(), line);
    }

    // The bytes can also come from the current folder, or from what a link points to. Nothing of
    // this is typed.
    void bytesThatWereNotTyped() {
        QCOMPARE(shell("mkdir \"$(printf 'd\\377')\" \"$(printf 'd\\357\\277\\275')\" && "
                       "cd \"$(printf 'd\\357\\277\\275')\" && \"$0\" project new in.hbl && "
                       "cp in.hbl before && cp in.hbl \"$(printf '../d\\377/in.hbl')\""),
                 0);
        shell("cd \"$(printf 'd\\377')\" && \"$0\" layer add in.hbl --sheet s1 --name Holes");
        QEXPECT_FAIL("", "Open: the file in the folder with the other name is changed", Continue);
        QCOMPARE(shell("cd \"$(printf 'd\\357\\277\\275')\" && cmp in.hbl before"), 0);

        QCOMPARE(shell("\"$0\" project new \"$(printf 'f\\357\\277\\275.hbl')\" && "
                       "cp f*.hbl before && cp before \"$(printf 'f\\377.hbl')\" && "
                       "ln -s \"$(printf 'f\\377.hbl')\" link.hbl"),
                 0);
        shell("\"$0\" layer add link.hbl --sheet s1 --name Holes");
        QEXPECT_FAIL("", "Open: another file than that of the link is changed", Continue);
        QCOMPARE(shell("cmp \"$(printf 'f\\357\\277\\275.hbl')\" before"), 0);
    }

    void saysWhatIsWrong() {
        QCOMPARE(shell("\"$0\" project info \"$(printf 'a\\377.hbl')\" --json"), 2);
        const auto error = QJsonDocument::fromJson(m_error).object().value(u"error").toObject();
        QCOMPARE(error.value(u"code").toString(), QStringLiteral("bad_text"));

        // Text of other languages is no trouble, also where the locale knows none.
        QCOMPARE(
            shell(
                "LC_ALL=C \"$0\" project new \"$(printf 'b\\304\\205\\360\\237\\230\\200.hbl')\""),
            0);
    }

    // The next thing opened would get the number of a closed stream, and then the result.
    void closedStreams() {
        // Without --json this one says nothing, and then nothing is missing.
        QCOMPARE(shell("\"$0\" project new a.hbl <&- >&- 2>&-"), 0);
        QCOMPARE(shell("\"$0\" project new b.hbl --json <&- >&- 2>&-"), 4);
        QCOMPARE(shell("\"$0\" layer add a.hbl --sheet s1 --name Holes <&- >&- 2>&-"), 4);
        QCOMPARE(shell("\"$0\" layer add a.hbl --sheet s1 --name More > /dev/full"), 4);
        QVERIFY2(m_error.contains("could not be printed"), m_error);
        QCOMPARE(shell("\"$0\" project info a.hbl | grep -c 'Holes\\|More'"), 0);
    }
};

HOBEL_TEST_MAIN(ReviewCliEnds)
#include "review_cli_ends.moc"
