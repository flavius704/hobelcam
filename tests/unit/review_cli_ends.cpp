// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of the command line with the real program: names of files that are not
// UTF-8, and output that nobody takes.
#include "support/odd_names.h"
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
        if (!hobel::test::takesAnyBytes(m_dir->path()))
            QSKIP(hobel::test::kOnlyText);
        QCOMPARE(shell("mkdir \"$(printf 'd\\377')\" \"$(printf 'd\\357\\277\\275')\" && "
                       "cd \"$(printf 'd\\357\\277\\275')\" && \"$0\" project new in.hbl && "
                       "cp in.hbl before && cp in.hbl \"$(printf '../d\\377/in.hbl')\""),
                 0);
        const auto isRefused = [&](const QByteArray& script) {
            const int code = shell(script + " --json");
            const auto error = QJsonDocument::fromJson(m_error).object().value(u"error").toObject();
            return code != 0 && error.value(u"code").toString() == u"invalid_path";
        };
        QVERIFY2(isRefused("cd \"$(printf 'd\\377')\" && "
                           "\"$0\" layer add in.hbl --sheet s1 --name Holes"),
                 m_error);
        QCOMPARE(shell("cd \"$(printf 'd\\357\\277\\275')\" && cmp in.hbl before"), 0);

        QCOMPARE(shell("\"$0\" project new \"$(printf 'f\\357\\277\\275.hbl')\" && "
                       "cp f*.hbl before && cp before \"$(printf 'f\\377.hbl')\" && "
                       "ln -s \"$(printf 'f\\377.hbl')\" link.hbl"),
                 0);
        QVERIFY2(isRefused("\"$0\" layer add link.hbl --sheet s1 --name Holes"), m_error);
        QCOMPARE(shell("cmp \"$(printf 'f\\357\\277\\275.hbl')\" before"), 0);
    }

    void bytesThatWereNotTypedOfOtherFiles() {
        if (!hobel::test::takesAnyBytes(m_dir->path()))
            QSKIP(hobel::test::kOnlyText);
        const auto refusedWith = [&](const QByteArray& script) {
            const int code = shell(script + " --json");
            const auto error = QJsonDocument::fromJson(m_error).object().value(u"error").toObject();
            return code == 1 || code == 2 ? error.value(u"code").toString() : QString::number(code);
        };
        const QString kPath = QStringLiteral("invalid_path");
        QCOMPARE(shell("mkdir \"$(printf 'd\\377')\" \"$(printf 'd\\357\\277\\275')\" && "
                       "ln -s \"$(printf 'd\\377')\" folder && \"$0\" project new a.hbl && "
                       "echo mine > \"$(printf 'd\\357\\277\\275/a.svg')\" && "
                       "ln -s \"$(printf 'd\\377/a.svg')\" link.svg"),
                 0);
        const auto isUntouched = [&] {
            return shell("cd \"$(printf 'd\\357\\277\\275')\" && test \"$(ls)\" = a.svg && "
                         "test \"$(cat a.svg)\" = mine") == 0;
        };
        // A new project behind a link, a file from the current folder, and one behind a link that
        // leads nowhere yet and then to a file.
        QCOMPARE(refusedWith("\"$0\" project new folder/b.hbl"), kPath);
        QVERIFY(isUntouched());
        QCOMPARE(refusedWith("p=\"$PWD/a.hbl\" && cd \"$(printf 'd\\377')\" && "
                             "\"$0\" project export \"$p\" --sheet s1 --file a.svg"),
                 kPath);
        QVERIFY(isUntouched());
        const QByteArray over = "\"$0\" project export a.hbl --sheet s1 --file link.svg "
                                "--overwrite true";
        QCOMPARE(refusedWith(over), QStringLiteral("not_a_file"));
        QVERIFY(isUntouched());
        QCOMPARE(shell("echo old > \"$(printf 'd\\377/a.svg')\""), 0);
        QCOMPARE(refusedWith(over), QStringLiteral("not_a_file"));
        QVERIFY(isUntouched());
        QCOMPARE(shell("test \"$(cat \"$(printf 'd\\377/a.svg')\")\" = old"), 0);

        // With the whole path of the file the folder does not matter.
        QCOMPARE(
            shell("p=\"$PWD\" && cd \"$(printf 'd\\377')\" && \"$0\" project export "
                  "\"$p/a.hbl\" --sheet s1 --file \"$p/whole.svg\" && test -s \"$p/whole.svg\""),
            0);
        // Without its folder the system has no name for it.
        QCOMPARE(refusedWith("mkdir gone && cd gone && rmdir ../gone && \"$0\" project new c.hbl"),
                 kPath);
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
        if (QFile::exists(QStringLiteral("/dev/full"))) { // not on macOS
            QCOMPARE(shell("\"$0\" layer add a.hbl --sheet s1 --name More > /dev/full"), 4);
            QVERIFY2(m_error.contains("could not be printed"), m_error);
        }
        QCOMPARE(shell("\"$0\" project info a.hbl | grep -c 'Holes\\|More'"), 0);
    }

    // By the reviewer of M1-88: every other way to such a file. U is the name with the sign for
    // what is no text, and B the one with the bytes.
    void otherWaysToThem() {
        if (!hobel::test::takesAnyBytes(m_dir->path()))
            QSKIP(hobel::test::kOnlyText);
        const QByteArray names = "U=\"$(printf 'f\\357\\277\\275')\" B=\"$(printf 'f\\377')\" && ";
        const auto code = [&](const QByteArray& script) {
            const int exit = shell(names + script + " --json");
            if (exit != 1 && exit != 2)
                return QString::number(exit);
            const QByteArray last = m_error.trimmed().split('\n').last();
            return QJsonDocument::fromJson(last).object()[u"error"][u"code"].toString();
        };
        const QString kPath = QStringLiteral("invalid_path");
        // The sign itself is a name as any other.
        QCOMPARE(shell(names +
                       "mkdir \"$U\" \"$B\" && \"$0\" project new \"$U.hbl\" && "
                       "\"$0\" project new b.hbl && \"$0\" layer add b.hbl --sheet s1 --name Mine "
                       "&& cp b.hbl \"$B.hbl\" && cp \"$U.hbl\" before && "
                       "cp before \"$U/in.hbl\" && cp b.hbl \"$B/in.hbl\" && "
                       "ln -s \"$B.hbl\" one.hbl && ln -s one.hbl two.hbl && "
                       "ln -s \"$B\" folder && mkdir \"$B/below\" && cp b.hbl \"$B/below/in.hbl\""),
                 0);
        const auto isUntouched = [&] {
            return shell(names + "cmp before \"$U.hbl\" && cmp before \"$U/in.hbl\" && "
                                 "cmp b.hbl \"$B.hbl\" && cmp b.hbl \"$B/in.hbl\"") == 0;
        };
        QVERIFY2(isUntouched(), m_error);
        const char* const ways[] = {
            "\"$0\" project info two.hbl",
            "\"$0\" layer add two.hbl --sheet s1 --name Holes",
            "\"$0\" layer add folder/in.hbl --sheet s1 --name Holes",
            "\"$0\" layer add folder/below/in.hbl --sheet s1 --name Holes",
            "\"$0\" layer add folder/below/../in.hbl --sheet s1 --name Holes",
            "cd \"$B/below\" && \"$0\" layer add ../in.hbl --sheet s1 --name Holes",
            "cd \"$B\" && \"$0\" layer add ./in.hbl --sheet s1 --name Holes",
            "cd \"$B\" && \"$0\" project new new.hbl",
            "cd \"$B\" && \"$0\" project recover in.hbl",
            "cd \"$B\" && \"$0\" project close in.hbl --discard",
            "\"$0\" project save-as b.hbl --path two.hbl --overwrite",
            "\"$0\" project save-as b.hbl --path folder/in.hbl --overwrite",
            ("p=\"$PWD\" && cd \"$B\" && \"$0\" project save-as \"$p/b.hbl\" --path in.hbl "
             "--overwrite"),
        };
        for (const char* way : ways) {
            const QString refused = code(way);
            QVERIFY2(refused == kPath, (QByteArray(way) + ": " + m_error).constData());
            QVERIFY2(isUntouched(), way);
        }
        // Whole paths reach what they name from there, and so does the way back up.
        QCOMPARE(code("p=\"$PWD\" && cd \"$B\" && \"$0\" project info \"$p/b.hbl\""),
                 QStringLiteral("0"));
        QCOMPARE(shell(names + "cd \"$B\" && \"$0\" --help > ../help && test -s ../help"), 0);
    }

    // The project is in the file with the sign, and the link leads to the one with the bytes.
    void savedAsThroughALink() {
        if (!hobel::test::takesAnyBytes(m_dir->path()))
            QSKIP(hobel::test::kOnlyText);
        const QByteArray names =
            "U=\"$(printf 'f\\357\\277\\275.hbl')\" B=\"$(printf 'f\\377.hbl')\" && ";
        QCOMPARE(shell(names + "\"$0\" project new \"$U\" && \"$0\" project new b.hbl && "
                               "cp b.hbl \"$B\" && ln -s \"$B\" link.hbl"),
                 0);
        const int code = shell(names + "\"$0\" project save-as \"$U\" --path link.hbl --overwrite");
        QCOMPARE(shell(names + "cmp b.hbl \"$B\""), 0);
        QVERIFY2(code != 0, "said to be saved there, and is not");
    }

    // A file to import is read from where the system finds it. The other one is no drawing.
    void importsTheRightOne() {
        if (!hobel::test::takesAnyBytes(m_dir->path()))
            QSKIP(hobel::test::kOnlyText);
        const QByteArray names =
            "U=\"$(printf 'f\\357\\277\\275.svg')\" B=\"$(printf 'f\\377.svg')\" && ";
        QCOMPARE(shell(names + "\"$0\" project new a.hbl --size 90x90 && echo none > \"$U\" && "
                               "echo '<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"50mm\" "
                               "height=\"50mm\" viewBox=\"0 0 50 50\"><path d=\"M1 1H9V9Z\" "
                               "stroke=\"black\"/></svg>' > \"$B\" && ln -s \"$B\" link.svg"),
                 0);
        QVERIFY(shell(names + "\"$0\" import a.hbl \"$U\" --sheet s1") > 0);
        QCOMPARE(shell("\"$0\" import a.hbl link.svg --sheet s1"), 0);
    }
};

HOBEL_TEST_MAIN(ReviewCliEnds)
#include "review_cli_ends.moc"
