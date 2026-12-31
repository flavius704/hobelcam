// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of the command line after a recovery which finds that the project was
// saved under another name just before the crash: job.hbl is now other.hbl.
#include "doc/commands.h"
#include "hobel/journal.h"
#include "io/staged_file.h"
#include "support/peer.h"
#include "support/process_control.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

using namespace hobel;
using namespace hobel::test;

namespace {

constexpr int kLong = 60000;

struct Ran {
    int exit = -1;
    QByteArray out;
    QByteArray err;
};

QByteArray bytesOf(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class ReviewMovedRecovery : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QByteArray m_job, m_other; // the files after the crash

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }

    Ran hobel(const char* typed) const {
        QProcess process;
        process.setWorkingDirectory(m_dir->path());
        process.start(str(HOBEL_PROGRAM), str(typed).split(u' '));
        process.closeWriteChannel();
        if (!process.waitForFinished(kLong) || process.exitStatus() != QProcess::NormalExit)
            return {};
        return {process.exitCode(), process.readAllStandardOutput(),
                process.readAllStandardError()};
    }

    ProjectPath pathOf(const char* name) const {
        return ProjectPath::of(file(name), ProjectPath::For::Existing).value();
    }

    std::unique_ptr<Peer> opened(const char* name) const {
        HostFinder finder(Registry::open().value(), pathOf(name), Role::Gui, Mode::Open,
                          str(HOBEL_PROGRAM), test::patientTimes());
        std::unique_ptr<Peer> peer;
        connect(&finder, &HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        finder.start();
        if (!QTest::qWaitFor([&] { return peer != nullptr; }, kLong) ||
            doneAt(peer->command("project.open")) != 0)
            return nullptr;
        return peer;
    }

    // In job.hbl layer l1 becomes "Oak" and then "Ash". Before the first of them nothing is
    // unsaved.
    void renames(Peer& gui, bool twice) {
        const auto rename = [&](const char* to) {
            return doneAt(gui.command("layer.rename", obj({{"id", "l1"}, {"name", to}})));
        };
        QCOMPARE(rename("Oak"), 1);
        if (twice)
            QCOMPARE(rename("Ash"), 2);
    }
    static void kill(Peer& gui) {
        gui.process->kill();
        QVERIFY(gui.process->waitForFinished(kLong));
    }

    // The host dies before it notes that everything, or all but "Ash", is in other.hbl.
    void crash(bool isSaved) {
        QCOMPARE(hobel("project new job.hbl --size 200x100").exit, 0);
        m_job = bytesOf(file("job.hbl"));
        {
            const auto gui = opened("job.hbl");
            QVERIFY(gui);
            renames(*gui, isSaved);
            QVERIFY(gui->command("project.save-as", obj({{"path", file("other.hbl")}}))
                        .contains(str("value")));
            kill(*gui);
        }
        m_other = bytesOf(file("other.hbl"));
        QVERIFY(QDir(file("state")).removeRecursively());
        {
            const auto gui = opened("job.hbl");
            QVERIFY(gui);
            renames(*gui, true);
            kill(*gui);
        }
        const doc::Registry none;
        const auto found =
            host::Journal::find(host::JournalFolder::ofUser(), pathOf("job.hbl"), none);
        QVERIFY(found && found.value());
        found.value()->journal->saving(
            {pathOf("other.hbl"), io::contentHash(m_other), isSaved ? 2 : 1});
    }

    bool isIn(const char* name, const char* what) const {
        return hobel((QByteArray("project info ") + name).constData()).out.contains(what);
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
    }

    // Who gives up what is unsaved in job.hbl has not said that of other.hbl.
    void discardIsNotForAnotherFile() {
        crash(false);
        if (QTest::currentTestFailed())
            return;
        const Ran ran = hobel("project close job.hbl --discard");
        QVERIFY(ran.err.contains("other.hbl"));
        QCOMPARE(bytesOf(file("job.hbl")), m_job);
        QCOMPARE(bytesOf(file("other.hbl")), m_other);
        QCOMPARE(ran.exit, 1);
        QVERIFY(!ran.err.contains("given up"));
        QVERIFY(hobel("unsaved").out.contains("other.hbl"));
        // Now it is clear.
        QCOMPARE(hobel("project close other.hbl --discard").exit, 0);
        QVERIFY(hobel("unsaved").out.contains("none"));
        QCOMPARE(bytesOf(file("other.hbl")), m_other);
    }

    void nothingToDiscard() {
        crash(true);
        if (QTest::currentTestFailed())
            return;
        const Ran ran = hobel("project close job.hbl --discard");
        QCOMPARE(ran.exit, 0);
        QVERIFY(ran.err.contains("other.hbl"));
        QVERIFY(!ran.err.contains("given up"));
        QCOMPARE(bytesOf(file("job.hbl")), m_job);
        QCOMPARE(bytesOf(file("other.hbl")), m_other);
        QVERIFY(hobel("unsaved").out.contains("none"));
    }

    void saves_data() {
        QTest::addColumn<QByteArray>("typed");
        QTest::addColumn<bool>("isSaved");
        QTest::addColumn<QByteArray>("holdsAll");
        QTest::addColumn<QByteArray>("asBefore"); // these stay as they were
        for (const bool isSaved : {true, false}) {
            const auto row = [&](const char* typed, const char* holdsAll, const char* asBefore) {
                QTest::addRow("%s%s", typed, isSaved ? "" : ", more unsaved")
                    << QByteArray(typed) << isSaved << QByteArray(holdsAll) << QByteArray(asBefore);
            };
            row("project recover job.hbl", "other.hbl", "job.hbl");
            row("project recover job.hbl --json", "other.hbl", "job.hbl");
            row("project save job.hbl --overwrite", "other.hbl", "job.hbl");
            row("project save-as job.hbl --path third.hbl", "third.hbl", "job.hbl other.hbl");
            row("project save-as job.hbl --path other.hbl", "other.hbl", "job.hbl");
            row("project save-as job.hbl --path job.hbl --overwrite", "job.hbl", "other.hbl");
        }
    }
    void saves() {
        QFETCH(const QByteArray, typed);
        QFETCH(const bool, isSaved);
        QFETCH(const QByteArray, holdsAll);
        QFETCH(const QByteArray, asBefore);
        crash(isSaved);
        if (QTest::currentTestFailed())
            return;
        const Ran ran = hobel(typed.constData());
        QCOMPARE(ran.exit, 0);
        QVERIFY(ran.err.contains("other.hbl"));
        if (typed.endsWith("--json"))
            for (const QByteArray& line : ran.err.trimmed().split('\n'))
                QVERIFY2(QJsonDocument::fromJson(line).isObject(), line);
        if (asBefore.contains("job.hbl"))
            QCOMPARE(bytesOf(file("job.hbl")), m_job);
        if (asBefore.contains("other.hbl"))
            QCOMPARE(bytesOf(file("other.hbl")), m_other);
        QVERIFY(isIn(holdsAll.constData(), "Ash"));
        QVERIFY(hobel("unsaved").out.contains("none"));
    }

    // What cannot be saved stays, and is named where it belongs.
    void cannotBeSaved() {
        crash(false);
        if (QTest::currentTestFailed())
            return;
        if (!hobel::test::canCloseFolders())
            QSKIP("No rights hold this user back.");
        // Every attempt to write needs a new file beside it.
        QVERIFY(hobel::test::letWriteInto(m_dir->path(), false));
        const Ran ran = hobel("project recover job.hbl");
        const Ran list = hobel("unsaved");
        QVERIFY(hobel::test::letWriteInto(m_dir->path(), true));
        QCOMPARE(ran.exit, 1);
        QVERIFY(ran.err.contains("other.hbl"));
        QVERIFY(!ran.err.contains("job.hbl"));
        QVERIFY(list.out.contains("other.hbl"));
        // What the test may do itself, to tell the program's fault from one of the rights.
        const bool canMake = QFile::copy(file("other.hbl"), file("mine"));
        const bool canRemove = QFile::remove(file("mine"));
        const bool canChange = QFile(file("other.hbl")).open(QIODevice::ReadWrite);
        const Ran later = hobel("project recover other.hbl");
        QVERIFY2(later.exit == 0, "make " + QByteArray::number(canMake) + ", remove " +
                                      QByteArray::number(canRemove) + ", change " +
                                      QByteArray::number(canChange) + ": " + later.err + later.out);
        QVERIFY(isIn("other.hbl", "Ash"));
        QCOMPARE(bytesOf(file("job.hbl")), m_job);
    }

    // Nobody loses anything if the other file is in use, or has been changed since.
    void otherIsInUse() {
        crash(false);
        if (QTest::currentTestFailed())
            return;
        const auto window = opened("other.hbl");
        QVERIFY(window);
        hobel("project recover job.hbl");
        QVERIFY(hobel("unsaved").out.contains("job.hbl") || isIn("job.hbl", "Ash"));
        QCOMPARE(bytesOf(file("other.hbl")), m_other);
    }

    // other.hbl is as it was saved, so the changes are known to belong to it. That a window has it
    // open, or that it has unsaved changes of its own, makes nothing clearer.
    void discardWhileOtherIsTaken_data() {
        QTest::addColumn<bool>("isOpen");
        QTest::newRow("open in a window") << true;
        QTest::newRow("with unsaved changes of its own") << false;
    }
    void discardWhileOtherIsTaken() {
        QFETCH(const bool, isOpen);
        crash(false);
        if (QTest::currentTestFailed())
            return;
        const auto window = opened("other.hbl");
        QVERIFY(window);
        if (!isOpen) {
            QCOMPARE(doneAt(window->command("layer.rename", obj({{"id", "l1"}, {"name", "Elm"}}))),
                     1);
            kill(*window);
        }
        const Ran ran = hobel("project close job.hbl --discard");
        QCOMPARE(bytesOf(file("job.hbl")), m_job);
        QCOMPARE(bytesOf(file("other.hbl")), m_other);
        QVERIFY2(ran.err.contains("was saved as") && ran.err.contains("other.hbl"),
                 ran.err.constData());
    }

    void refusalAsJson() {
        crash(false);
        if (QTest::currentTestFailed())
            return;
        const Ran ran = hobel("project close job.hbl --discard --json");
        QCOMPARE(ran.exit, 1);
        QVERIFY(ran.out.isEmpty());
        const auto lines = ran.err.trimmed().split('\n');
        for (const QByteArray& line : lines)
            QVERIFY2(QJsonDocument::fromJson(line).isObject(), line);
        const auto error =
            QJsonDocument::fromJson(lines.last()).object().value(str("error")).toObject();
        QCOMPARE(error.value(str("code")).toString(), str("saved_elsewhere"));
        // Nothing is under the old name any more. Said again it gives up nothing either.
        QCOMPARE(hobel("project close job.hbl --discard").exit, 0);
        QVERIFY(hobel("unsaved").out.contains("other.hbl"));
        QCOMPARE(hobel("project save other.hbl --overwrite").exit, 0);
        QVERIFY(isIn("other.hbl", "Ash"));
        QCOMPARE(bytesOf(file("job.hbl")), m_job);
    }

    // The path that is given with it is where the project is believed to be.
    void believedPath() {
        crash(false);
        if (QTest::currentTestFailed())
            return;
        const Ran ran = hobel("project save job.hbl --path job.hbl --overwrite");
        QCOMPARE(ran.exit, 1);
        QVERIFY(ran.err.contains("other.hbl"));
        QCOMPARE(bytesOf(file("job.hbl")), m_job);
        QCOMPARE(bytesOf(file("other.hbl")), m_other);
        QVERIFY(hobel("unsaved").out.contains("other.hbl"));
    }

    // Then nothing shows any more that the project was saved there. The changes are those of the
    // file that is named, also in the list, and what is said of it holds.
    void otherWasChanged_data() {
        QTest::addColumn<QByteArray>("typed");
        QTest::addColumn<bool>("isKept");
        QTest::newRow("recover") << QByteArray("project recover job.hbl") << true;
        QTest::newRow("save") << QByteArray("project save job.hbl --overwrite") << true;
        QTest::newRow("discard") << QByteArray("project close job.hbl --discard") << false;
    }
    void otherWasChanged() {
        QFETCH(const QByteArray, typed);
        QFETCH(const bool, isKept);
        crash(false);
        if (QTest::currentTestFailed())
            return;
        QCOMPARE(hobel("layer add other.hbl --sheet s1 --name Elm").exit, 0);
        const QByteArray now = bytesOf(file("other.hbl"));
        const QByteArray list = hobel("unsaved").out;
        QVERIFY2(list.contains("job.hbl") && !list.contains("other.hbl"), list.constData());
        const Ran ran = hobel(typed.constData());
        QCOMPARE(ran.exit, 0);
        // Only that it is not known. `recover` has it in its result, as all that it found.
        const QByteArray said = ran.out + ran.err;
        QVERIFY2(said.contains("Nothing shows that this was finished"), said.constData());
        QCOMPARE(said.count("other.hbl"), typed.contains("recover") ? 2 : 1);
        QCOMPARE(bytesOf(file("job.hbl")) != m_job, isKept);
        QCOMPARE(isIn("job.hbl", "Ash"), isKept);
        QCOMPARE(bytesOf(file("other.hbl")), now);
        const QByteArray left = hobel("unsaved").out;
        QVERIFY2(!left.contains("job.hbl") && !left.contains("other.hbl"), left.constData());
    }
    // What `recover` finds out about the other file is told only once, so also if the changes then
    // cannot be saved. Otherwise the next step is to give them up, without a word of that file.
    void notedAlsoIfNotSaved_data() {
        QTest::addColumn<QByteArray>("typed");
        QTest::addColumn<bool>("isTaken");
        for (const char* typed : {"project recover job.hbl", "project recover job.hbl --json",
                                  "project save job.hbl"}) {
            QTest::addRow("%s, open in a window", typed) << QByteArray(typed) << true;
            QTest::addRow("%s, changed since", typed) << QByteArray(typed) << false;
        }
    }
    void notedAlsoIfNotSaved() {
        QFETCH(const QByteArray, typed);
        QFETCH(const bool, isTaken);
        crash(false);
        if (QTest::currentTestFailed())
            return;
        std::unique_ptr<Peer> window;
        if (isTaken) {
            window = opened("other.hbl");
            QVERIFY(window);
        } else {
            QCOMPARE(hobel("layer add other.hbl --sheet s1 --name Elm").exit, 0);
        }
        // Somebody has replaced the file, so nothing is written over it.
        QVERIFY(QFile::remove(file("job.hbl")));
        QCOMPARE(hobel("project new job.hbl --size 300x100").exit, 1); // has recovery data
        QCOMPARE(hobel("project new third.hbl --size 300x100").exit, 0);
        QVERIFY(QFile::rename(file("third.hbl"), file("job.hbl")));
        const QByteArray replaced = bytesOf(file("job.hbl"));

        const Ran ran = hobel(typed.constData());
        QCOMPARE(ran.exit, 1);
        QCOMPARE(bytesOf(file("job.hbl")), replaced);
        QVERIFY(hobel("unsaved").out.contains("job.hbl"));
        QVERIFY2(ran.err.contains("save_unconfirmed") || !typed.endsWith("--json"),
                 ran.err.constData());
        QVERIFY2(ran.err.contains("other.hbl"), ran.err.constData());
        if (typed.endsWith("--json"))
            for (const QByteArray& line : ran.err.trimmed().split('\n'))
                QVERIFY2(QJsonDocument::fromJson(line).isObject(), line);
    }

    // A file that is gone shows nothing either.
    void otherIsGone() {
        crash(true);
        if (QTest::currentTestFailed())
            return;
        QVERIFY(QFile::remove(file("other.hbl")));
        const Ran ran = hobel("project save job.hbl --overwrite --json");
        QCOMPARE(ran.exit, 0);
        int notes = 0;
        for (const QByteArray& line : ran.err.trimmed().split('\n')) {
            const QJsonObject said = QJsonDocument::fromJson(line).object();
            QVERIFY2(!said.isEmpty(), line);
            if (!line.contains("save_unconfirmed"))
                continue;
            ++notes;
            QVERIFY2(line.contains("other.hbl"), line);
        }
        QCOMPARE(notes, 1);
        QVERIFY(!QFile::exists(file("other.hbl")));
        QVERIFY(isIn("job.hbl", "Ash"));
        QVERIFY(hobel("unsaved").out.contains("none"));
    }
    // An agent is told the same, once.
    void agentIsTold() {
#ifndef HOBEL_MCP
        QSKIP("Built without the MCP server");
#else
        crash(false);
        if (QTest::currentTestFailed())
            return;
        const auto window = opened("other.hbl");
        QVERIFY(window);
        QProcess agent;
        agent.setWorkingDirectory(m_dir->path());
        agent.start(str(HOBEL_PROGRAM), {str("mcp"), str("--root"), m_dir->path()});
        QVERIFY(agent.waitForStarted(kLong));
        const auto ask = [&](int id, const char* method, const QJsonObject& params) {
            agent.write(
                QJsonDocument(
                    obj({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}))
                    .toJson(QJsonDocument::Compact) +
                '\n');
            QByteArray answer;
            while (!answer.contains("\"id\":" + QByteArray::number(id))) {
                if (!agent.canReadLine() && !agent.waitForReadyRead(kLong))
                    return QByteArray();
                answer = agent.readLine();
            }
            return answer;
        };
        QVERIFY(!ask(1, "initialize",
                     obj({{"protocolVersion", "2025-11-25"},
                          {"capabilities", QJsonObject()},
                          {"clientInfo", obj({{"name", "test"}, {"version", "1"}})}}))
                     .isEmpty());
        agent.write("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n");
        const QByteArray told = ask(
            2, "tools/call",
            obj({{"name", "run_command"},
                 {"arguments", obj({{"command", "project.recover"}, {"path", file("job.hbl")}})}}));
        const QJsonArray notes =
            QJsonDocument::fromJson(told)
                .object()[str("result")][str("structuredContent")][str("notes")]
                .toArray();
        QVERIFY2(notes.size() == 1, told);
        QCOMPARE(notes[0][str("code")].toString(), str("save_unconfirmed"));
        QCOMPARE(notes[0][str("path")].toString(), pathOf("other.hbl").file());
        agent.closeWriteChannel();
        QVERIFY(agent.waitForFinished(kLong));
        // Without a save the changes are still there.
        QVERIFY(hobel("unsaved").out.contains("job.hbl"));
        QCOMPARE(bytesOf(file("job.hbl")), m_job);
        QCOMPARE(bytesOf(file("other.hbl")), m_other);
#endif
    }
};

HOBEL_TEST_MAIN(ReviewMovedRecovery)
#include "review_moved_recovery.moc"
