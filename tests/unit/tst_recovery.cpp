// SPDX-License-Identifier: EUPL-1.2
// docs/protocol.md, "After a crash", with real hosts that are killed. tst_journal looks at the
// journal itself.
#include "hobel/journal.h"
#include "hobel/unsaved.h"
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "io/staged_file.h"
#include "io/zip.h"
#include "proto/host_finder.h"
#include "support/links.h"
#include "support/peer.h"
#include "support/test_main.h"

#include <QCborMap>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

using namespace hobel;
using namespace hobel::proto;
using namespace hobel::test;
using host::Journal;
using host::JournalFolder;

namespace {

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return "cannot be read";
    return f.readAll();
}

void write(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        qFatal("cannot write");
}

// What another program would find in the file, or -1.
qsizetype objectsIn(const QString& path) {
    const io::Unzipped unzipped = io::readZip(bytesOf(path), io::hblLimits());
    if (unzipped.error)
        return -1;
    const io::HblRead read = io::readHbl(unzipped.entries, {});
    if (read.error || !read.notes.empty())
        return -1;
    qsizetype n = 0;
    for (const auto& sheet : read.project.sheets)
        for (const auto& layer : sheet->layers)
            n += qsizetype(layer->objects.size());
    return n;
}

} // namespace

class RecoveryTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    // Whether it is there or not.
    ProjectPath path(const char* name) const {
        return ProjectPath::of(file(name), QFileInfo::exists(file(name))
                                               ? ProjectPath::For::Existing
                                               : ProjectPath::For::New)
            .value();
    }
    static QString journalOf(const ProjectPath& path) {
        return JournalFolder::ofUser().file(path.key());
    }
    static bool hasJournal(const ProjectPath& path) { return QFileInfo::exists(journalOf(path)); }

    // The client that starts a host, and the reply to the command that fits the mode.
    struct Started {
        std::unique_ptr<Peer> peer;
        QJsonObject loaded;
    };
    static Started
    start(const ProjectPath& path, Mode mode, const std::function<void()>& beforeLoading = [] {}) {
        Started started = connected(path, mode);
        if (started.peer) {
            beforeLoading();
            started.loaded = started.peer->command(mode == Mode::New    ? "project.new"
                                                   : mode == Mode::Open ? "project.open"
                                                                        : "project.recover");
        }
        return started;
    }
    // The same without the command.
    static Started connected(const ProjectPath& path, Mode mode) {
        HostFinder finder(Registry::open().value(), path, Role::Gui, mode, str(HOBEL_SLOW_HOST));
        Started started;
        bool hasFailed = false;
        connect(&finder, &HostFinder::found, &finder,
                [&] { started.peer = std::make_unique<Peer>(finder.take()); });
        connect(&finder, &HostFinder::failed, &finder, [&] { hasFailed = true; });
        finder.start();
        (void)QTest::qWaitFor([&] { return started.peer || hasFailed; }, 20000);
        // Every client is told after hello, also before anything is loaded.
        if (started.peer &&
            started.peer->next("session.file") != obj({{"path", path.shared()},
                                                       {"shown", path.toPass()},
                                                       {"saved_revision", QJsonValue()}}))
            started.peer.reset();
        return started;
    }
    static QString codeOfStart(const ProjectPath& path, Mode mode) {
        const Started started = start(path, mode);
        return started.peer ? codeOf(started.loaded) : str("no host");
    }
    static std::int64_t draw(Peer& peer) {
        return doneAt(peer.command(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{10, 10}}, {"size", QJsonArray{50, 30}}})));
    }
    static QJsonObject save(Peer& peer) { return peer.command("project.save"); }
    static std::int64_t objects(Peer& peer) {
        const QJsonObject all = obj({{"objects", "all"}});
        return peer.command("query.list", all).value(str("value"))[str("total")].toInteger(-1);
    }
    static void kill(Started& started) {
        started.peer->process->kill();
        if (!started.peer->process->waitForFinished(20000))
            qFatal("It cannot be killed.");
        started.peer.reset();
    }
    // Commands before it may have told their progress too, if the machine is busy.
    static bool startSlow(Peer& peer) {
        const qint64 slow = peer.sendCommand("test.slow", obj({{"ms", 60000}}));
        while (const auto progress = peer.next("progress"))
            if (progress->value(str("id")).toInteger() == slow)
                return true;
        return false;
    }
    static QString close(Peer& peer, const QJsonObject& args = {}) {
        const QString code = codeOf(peer.command("project.close", args));
        // waitForFinished() is false for one that has ended already.
        const auto hasEnded = [&] {
            return peer.process->state() == QProcess::NotRunning ||
                   peer.process->waitForFinished(20000);
        };
        return code.isEmpty() && !(peer.isClosed() && hasEnded()) ? str("goes on") : code;
    }

    // What the journal looked like right before a save, made into what a crash leaves
    // between the replacement of the file and its confirmation.
    static void announce(const ProjectPath& from, const QByteArray& before, const ProjectPath& to,
                         std::int64_t revision) {
        write(journalOf(from), before);
        const doc::Registry none;
        auto found = Journal::find(JournalFolder::ofUser(), from, none);
        if (!found || !found.value())
            qFatal("no journal");
        found.value()->journal->saving({to, io::contentHash(bytesOf(to.file())), revision});
    }

    // As somebody else would, while hosts run.
    void removeRegistry() const {
        const QString registry = file("run/hobelcam");
        if (!QFileInfo(registry).isDir() || !QDir(registry).removeRecursively())
            qFatal("no registry");
    }

    // What is offered now, as "state name", the latest first. The others are left out.
    static QStringList offered(bool ofOthers = false) {
        const char* const names[] = {"unsaved",   "damaged",    "other",
                                     "no folder", "other file", "unreadable"};
        QStringList all;
        for (const host::UnsavedProject& each :
             host::unsavedProjects(JournalFolder::ofUser(), Registry::open().value()))
            if (ofOthers == (each.state > host::UnsavedProject::State::OtherVersion))
                all << str(names[std::size_t(each.state)]) + u' ' +
                           (each.isUntitled ? str("untitled") : QFileInfo(each.path).fileName());
        return all;
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1");
        // What these tests remove stays away until they end. For the repair see tst_host_files.
        qputenv("HOBEL_TEST_REGISTRATION", "600000");
        // Not what the tests before have left.
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
    }

    // Acceptance test 8: open, edit, save, edit, crash, recover and save.
    void editsAndHistory() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer);
        QVERIFY(!hasJournal(path("job.hbl")));
        QCOMPARE(draw(*gui.peer), 1);
        QVERIFY(hasJournal(path("job.hbl")));
        QCOMPARE(doneAt(save(*gui.peer)), 1);
        QCOMPARE(draw(*gui.peer), 2);
        QCOMPARE(draw(*gui.peer), 3);
        QCOMPARE(doneAt(gui.peer->command("project.undo")), 4);
        const QJsonObject history = gui.peer->command("project.history");
        kill(gui);

        QCOMPARE(objectsIn(file("job.hbl")), 1);
        for (const Mode mode : {Mode::Open, Mode::Open})
            QCOMPARE(codeOfStart(path("job.hbl"), mode), str("recovery_required"));
        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 4);
        QCOMPARE(gui.loaded.value(str("value")), QJsonObject());
        QCOMPARE(gui.peer->next("session.file"), obj({{"path", path("job.hbl").shared()},
                                                      {"shown", file("job.hbl")},
                                                      {"saved_revision", 1}}));
        QCOMPARE(objects(*gui.peer), 2);
        QCOMPARE(gui.peer->command("project.history"), history);
        QCOMPARE(close(*gui.peer), str("unsaved_changes"));
        QCOMPARE(doneAt(gui.peer->command("project.redo")), 5);
        QCOMPARE(doneAt(save(*gui.peer)), 5);
        QCOMPARE(objectsIn(file("job.hbl")), 3);
        QCOMPARE(close(*gui.peer), QString());
        QVERIFY(!hasJournal(path("job.hbl")));
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Recover), str("not_found"));
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), QString());
    }

    void neverSaved() {
        for (const ProjectPath& where : {path("job.hbl"), ProjectPath::untitled()}) {
            auto gui = start(where, Mode::New);
            QVERIFY(gui.peer && draw(*gui.peer) == 1);
            kill(gui);
            QCOMPARE(codeOfStart(where, Mode::New), str("recovery_required"));
            // More than once.
            for (int i = 2; i <= 4; ++i) {
                gui = start(where, Mode::Recover);
                QVERIFY(gui.peer);
                QCOMPARE(doneAt(gui.loaded), i - 1);
                QCOMPARE(draw(*gui.peer), i);
                kill(gui);
            }
            gui = start(where, Mode::Recover);
            QVERIFY(gui.peer);
            QCOMPARE(objects(*gui.peer), 4);
            if (where.isUntitled()) {
                QCOMPARE(doneAt(gui.peer->command("project.save-as",
                                                  obj({{"path", file("other.hbl")}}))),
                         4);
                QCOMPARE(objectsIn(file("other.hbl")), 4);
            } else {
                QCOMPARE(doneAt(save(*gui.peer)), 4);
                QCOMPARE(objectsIn(file("job.hbl")), 4);
            }
            QCOMPARE(close(*gui.peer), QString());
            QVERIFY(!hasJournal(where) && !hasJournal(path("other.hbl")));
        }
    }

    void givenUp() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        QCOMPARE(doneAt(save(*gui.peer)), 1);
        QCOMPARE(draw(*gui.peer), 2);
        kill(gui);
        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(close(*gui.peer, obj({{"discard", true}})), QString());
        QVERIFY(!hasJournal(path("job.hbl")));
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), QString());
    }

    // The host ends by itself, and still everything is there.
    void ownerIsLost() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        gui.peer.reset();
        QVERIFY(hasJournal(path("job.hbl")));
        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 1);
    }

    // The crash has lost nothing, so nobody is asked.
    void nothingUnsaved() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        kill(gui);
        QVERIFY(hasJournal(path("job.hbl")));
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), QString());
        QVERIFY(!hasJournal(path("job.hbl")));
    }

    void whatWasRunning() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        QVERIFY(startSlow(*gui.peer));
        kill(gui);
        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 1);
        QCOMPARE(gui.loaded.value(str("value")), obj({{"interrupted", "test.slow"}}));
    }

    // A recovery that was cancelled has told nobody what was running, so the next one has to.
    void whatWasRunningAfterCancel() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        // Enough that the recovery is still at it when it is cancelled.
        QCOMPARE(
            doneAt(gui.peer->command("transform.array", obj({{"objects", "all"},
                                                             {"kind", "grid"},
                                                             {"columns", 100},
                                                             {"rows", 100},
                                                             {"spacing", QJsonArray{60, 40}}}))),
            2);
        for (int i = 3; i <= 10; ++i)
            QCOMPARE(doneAt(gui.peer->command("transform.move",
                                              obj({{"objects", "all"}, {"by", QJsonArray{1, 0}}}))),
                     i);
        QVERIFY(startSlow(*gui.peer));
        kill(gui);

        gui = connected(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        const auto recovery = gui.peer->sendCommand("project.recover");
        QTest::qWait(10); // it is reading
        QCOMPARE(gui.peer->call("cancel", obj({{"id", qint64(recovery)}})),
                 obj({{"accepted", true}}));
        QCOMPARE(codeOf(Peer::content(gui.peer->reply(recovery))), str("cancelled"));
        gui.peer.reset();

        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 10);
        QCOMPARE(gui.loaded.value(str("value")), obj({{"interrupted", "test.slow"}}));
    }

    // ---- The registry is removed while a host runs, and the next program makes it anew. Then
    // the lock of the path in there keeps nobody away, and only the journal does.

    void registryGoneAfterAnEdit() {
#ifdef Q_OS_WIN
        QSKIP("The folder of the registry stays there as long as a host is registered.");
#endif
        auto first = start(path("job.hbl"), Mode::New);
        QVERIFY(first.peer && draw(*first.peer) == 1 && doneAt(save(*first.peer)) == 1);
        for (int i = 2; i <= 3; ++i) { // with unsaved changes, and with none
            removeRegistry();
            QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), str("busy"));
            QCOMPARE(codeOfStart(path("job.hbl"), Mode::Recover), str("busy"));
            QCOMPARE(draw(*first.peer), i);
            QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), str("busy"));
            QCOMPARE(doneAt(save(*first.peer)), i);
        }
        QCOMPARE(objectsIn(file("job.hbl")), 3);
        QCOMPARE(close(*first.peer), QString());
        QVERIFY(!hasJournal(path("job.hbl")));
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), QString());
    }

    void registryGoneBeforeAnEdit() {
#ifdef Q_OS_WIN
        QSKIP("The folder of the registry stays there as long as a host is registered.");
#endif
        auto first = start(path("job.hbl"), Mode::New);
        QVERIFY(first.peer && draw(*first.peer) == 1 && doneAt(save(*first.peer)) == 1);
        QCOMPARE(close(*first.peer), QString());
        first = start(path("job.hbl"), Mode::Open);
        QVERIFY(first.peer);
        QCOMPARE(doneAt(first.loaded), 0);
        removeRegistry();

        // Two hosts have it now, but only one can edit.
        auto second = start(path("job.hbl"), Mode::Open);
        QVERIFY(second.peer);
        QCOMPARE(doneAt(second.loaded), 0);
        QVERIFY(second.peer->record.instance != first.peer->record.instance);
        QCOMPARE(draw(*second.peer), 1);
        QCOMPARE(codeOf(first.peer->command("draw.rectangle", obj({{"on", "l1"},
                                                                   {"corner", QJsonArray{10, 10}},
                                                                   {"size", QJsonArray{50, 30}}}))),
                 str("write_failed"));
        QCOMPARE(doneAt(save(*second.peer)), 1);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
        QCOMPARE(codeOf(save(*first.peer)), str("file_changed"));

        // The end of one takes nothing from the other.
        QCOMPARE(draw(*second.peer), 2);
        QCOMPARE(close(*first.peer), QString());
        QVERIFY(hasJournal(path("job.hbl")));
        kill(second);
        second = start(path("job.hbl"), Mode::Recover);
        QVERIFY(second.peer);
        QCOMPARE(doneAt(second.loaded), 2);
        QCOMPARE(doneAt(save(*second.peer)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 3);
    }

    // Such a host can still save under another path, and what it has stays safe.
    void registryGoneAndUntitled() {
#ifdef Q_OS_WIN
        QSKIP("The folder of the registry stays there as long as a host is registered.");
#endif
        const ProjectPath none = ProjectPath::untitled();
        const QJsonObject other = obj({{"path", file("other.hbl")}});
        auto gui = start(none, Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        removeRegistry();
        QCOMPARE(codeOf(gui.peer->command("project.save-as", other)), QString());
        QCOMPARE(objectsIn(file("other.hbl")), 1);
        QCOMPARE(draw(*gui.peer), 2);
        gui.peer.reset();
        gui = start(path("other.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 2);
        QCOMPARE(doneAt(save(*gui.peer)), 2);
        QCOMPARE(objectsIn(file("other.hbl")), 2);
    }

    // Only what is in the folder is removed. The end of the first host must not take the record
    // of the second with it, or no program finds the second one again.
    void registryEmptied() {
#ifdef Q_OS_WIN
        QSKIP("A test cannot have a registry of its own there, and must not empty that of the user.");
#endif
        auto first = start(path("job.hbl"), Mode::New);
        QVERIFY(first.peer && draw(*first.peer) == 1 && doneAt(save(*first.peer)) == 1);
        QCOMPARE(close(*first.peer), QString());
        first = start(path("job.hbl"), Mode::Open);
        QVERIFY(first.peer);
        const QDir registry(file("run/hobelcam"));
        for (const QString& name : registry.entryList(QDir::Files | QDir::System))
            QVERIFY(QFile::remove(registry.filePath(name)));
        auto second = start(path("job.hbl"), Mode::Open);
        QVERIFY(second.peer);
        QCOMPARE(registry.entryList({str("*.json")}, QDir::Files).size(), 1);
        QCOMPARE(close(*first.peer), QString());
        QCOMPARE(registry.entryList({str("*.json")}, QDir::Files).size(), 1);
        QCOMPARE(draw(*second.peer), 1);
    }

    // Acceptance test 8: between replacing the file and confirming it.
    void duringASave_data() {
        QTest::addColumn<bool>("isReplaced");
        QTest::newRow("replaced") << true;
        QTest::newRow("not replaced") << false;
    }
    void duringASave() {
        QFETCH(bool, isReplaced);
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        const QByteArray first = bytesOf(file("job.hbl"));
        QCOMPARE(draw(*gui.peer), 2);
        const QByteArray before = bytesOf(journalOf(path("job.hbl")));
        QCOMPARE(doneAt(save(*gui.peer)), 2);
        kill(gui);
        announce(path("job.hbl"), before, path("job.hbl"), 2);
        if (!isReplaced)
            write(file("job.hbl"), first);

        for (int round = 0; round < 2; ++round) {
            gui = start(path("job.hbl"), Mode::Recover);
            QVERIFY(gui.peer);
            QCOMPARE(doneAt(gui.loaded), 2 + round);
            const auto told = gui.peer->next("session.file");
            QVERIFY(told);
            QCOMPARE(told->value(str("saved_revision")).toInteger(), isReplaced ? 2 : 1);
            QCOMPARE(draw(*gui.peer), 3 + round);
            kill(gui);
        }
        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(save(*gui.peer)), 4);
        QCOMPARE(objectsIn(file("job.hbl")), 4);
    }
    // Then it has nothing that is not in the file.
    void savedAtTheLastMoment() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        const QByteArray before = bytesOf(journalOf(path("job.hbl")));
        QCOMPARE(doneAt(save(*gui.peer)), 1);
        kill(gui);
        announce(path("job.hbl"), before, path("job.hbl"), 1);
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), QString());
        QVERIFY(!hasJournal(path("job.hbl")));
    }

    // Acceptance test 8: the same with an untitled project and save-as.
    void afterSaveAs() {
        const ProjectPath none = ProjectPath::untitled();
        auto gui = start(none, Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        QCOMPARE(doneAt(gui.peer->command("project.save-as", obj({{"path", file("job.hbl")}}))), 1);
        QVERIFY(!hasJournal(none));
        QCOMPARE(draw(*gui.peer), 2);
        kill(gui);
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), str("recovery_required"));
        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(save(*gui.peer)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

    void duringSaveAs_data() {
        QTest::addColumn<QString>("obstacle");
        for (const char* obstacle : {"nothing", "a host", "a journal", "a change"})
            QTest::newRow(obstacle) << str(obstacle);
    }
    void duringSaveAs() {
        QFETCH(QString, obstacle);
        const ProjectPath none = ProjectPath::untitled();
        auto gui = start(none, Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        const QByteArray before = bytesOf(journalOf(none));
        QCOMPARE(doneAt(gui.peer->command("project.save-as", obj({{"path", file("job.hbl")}}))), 1);
        kill(gui);
        const ProjectPath target = path("job.hbl");
        QVERIFY(QFile::remove(journalOf(target)));
        announce(none, before, target, 1);

        // The file is complete, and the old path still offers the project.
        Started other;
        if (obstacle == u"a host" || obstacle == u"a journal") {
            other = start(target, Mode::Open);
            QVERIFY(other.peer);
            QCOMPARE(doneAt(other.loaded), 0);
        }
        if (obstacle == u"a journal") {
            QCOMPARE(draw(*other.peer), 1);
            kill(other);
        }
        if (obstacle == u"a change")
            write(target.file(), "x");
        const QByteArray theirs = bytesOf(target.file());

        const bool moves = obstacle == u"nothing";
        gui = start(none, Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 1);
        QCOMPARE(
            gui.peer->next("session.file"),
            moves
                ? obj({{"path", target.shared()}, {"shown", target.file()}, {"saved_revision", 1}})
                : obj({{"path", none.shared()},
                       {"shown", none.shared()},
                       {"saved_revision", QJsonValue()}}));
        QCOMPARE(hasJournal(none), !moves);
        QCOMPARE(draw(*gui.peer), 2);
        QCOMPARE(codeOf(save(*gui.peer)), moves ? QString() : str("no_path"));
        if (moves) {
            QCOMPARE(objectsIn(target.file()), 2);
        } else {
            // Another crash does not bring it back.
            QCOMPARE(bytesOf(target.file()), theirs);
            kill(gui);
            other.peer.reset();
            gui = start(none, Mode::Recover);
            QVERIFY(gui.peer && doneAt(gui.loaded) == 2);
            QVERIFY(hasJournal(none));
        }
    }

    // The registry's folder is removed after the host was found, before it recovers.
    void duringSaveAsWithoutTheFolder() {
        const ProjectPath none = ProjectPath::untitled();
        auto gui = start(none, Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        const QByteArray before = bytesOf(journalOf(none));
        QCOMPARE(doneAt(gui.peer->command("project.save-as", obj({{"path", file("job.hbl")}}))), 1);
        kill(gui);
        const ProjectPath target = path("job.hbl");
        QVERIFY(QFile::remove(journalOf(target)));
        announce(none, before, target, 1);

        gui = start(none, Mode::Recover, [this] {
            if (!QDir(file("run/hobelcam")).removeRecursively())
                qFatal("The folder stays.");
        });
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 1);
        QCOMPARE(gui.peer->next("session.file")->value(str("path")), target.shared());
        QVERIFY(!hasJournal(none) && hasJournal(target));
        const auto lock = PathLock::take(Registry::open().value(), target);
        QVERIFY(!lock);
        QCOMPARE(lock.error().code, str("busy"));
        QCOMPARE(draw(*gui.peer), 2);
        QCOMPARE(doneAt(save(*gui.peer)), 2);
        QCOMPARE(objectsIn(target.file()), 2);
    }

    // With overwrite, too.
    void saveAsOverAJournal() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        QCOMPARE(draw(*gui.peer), 2);
        kill(gui);
        const QByteArray journal = bytesOf(journalOf(path("job.hbl")));
        const QByteArray bytes = bytesOf(file("job.hbl"));
        gui = start(ProjectPath::untitled(), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        for (const bool overwrite : {false, true})
            QCOMPARE(codeOf(gui.peer->command("project.save-as", obj({{"path", file("job.hbl")},
                                                                      {"overwrite", overwrite}}))),
                     str("recovery_required"));
        // It names the other file, as this project has none.
        const Response refused = gui.peer->reply(
            gui.peer->sendCommand("project.save-as", obj({{"path", file("job.hbl")}})));
        const auto* error = std::get_if<RpcError>(&refused.outcome);
        QVERIFY(error);
        QVERIFY2(error->message.contains(file("job.hbl")), qPrintable(error->message));
        QCOMPARE(bytesOf(file("job.hbl")), bytes);
        QCOMPARE(bytesOf(journalOf(path("job.hbl"))), journal);
        QCOMPARE(doneAt(gui.peer->command("project.save-as", obj({{"path", file("b.hbl")}}))), 1);
    }

    // Acceptance test 7, after a crash.
    void changedByOthers_data() {
        QTest::addColumn<QString>("reason");
        for (const char* reason : {"changed", "missing", ""})
            QTest::addRow("'%s'", reason) << str(reason);
    }
    void changedByOthers() {
        QFETCH(QString, reason);
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        QCOMPARE(draw(*gui.peer), 2);
        kill(gui);
        const QByteArray bytes = bytesOf(file("job.hbl"));
        QVERIFY(QFile::remove(file("job.hbl")));
        if (reason != u"missing")
            write(file("job.hbl"), reason.isEmpty() ? bytes : bytes + "x");
        gui = start(path("job.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(doneAt(gui.loaded), 2);
        if (!reason.isEmpty()) {
            const QJsonObject refused = save(*gui.peer);
            QCOMPARE(codeOf(refused), str("file_changed"));
            QCOMPARE(refused.value(str("reason")), reason);
            QCOMPARE(doneAt(gui.peer->command("project.save", obj({{"overwrite", true}}))), 2);
        }
        QCOMPARE(doneAt(save(*gui.peer)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

    void offeredAfterACrash() {
        QCOMPARE(offered(), QStringList());
        auto first = start(path("a.hbl"), Mode::New);
        QVERIFY(first.peer && draw(*first.peer) == 1);
        // A host has it.
        QCOMPARE(offered(), QStringList());
        QCOMPARE(doneAt(save(*first.peer)), 1);
        QCOMPARE(draw(*first.peer), 2);
        kill(first);
        QCOMPARE(offered(), QStringList(str("unsaved a.hbl")));

        const ProjectPath none = ProjectPath::untitled();
        QTest::qWait(20); // for another time of the file
        auto second = start(none, Mode::New);
        QVERIFY(second.peer && draw(*second.peer) == 1);
        kill(second);
        const QStringList both{str("unsaved untitled"), str("unsaved a.hbl")};
        // Looking changes nothing.
        const QByteArray before = bytesOf(journalOf(none));
        QCOMPARE(offered(), both);
        QCOMPARE(offered(), both);
        QCOMPARE(bytesOf(journalOf(none)), before);
        const auto all = host::unsavedProjects(JournalFolder::ofUser(), Registry::open().value());
        QCOMPARE(all.front().path, none.toPass());
        QVERIFY(std::abs(all.front().changed.secsTo(QDateTime::currentDateTime())) < 60);

        // Recovered and saved, or given up.
        first = start(path("a.hbl"), Mode::Recover);
        QVERIFY(first.peer);
        QCOMPARE(offered(), QStringList(str("unsaved untitled")));
        QCOMPARE(doneAt(save(*first.peer)), 2);
        kill(first);
        QCOMPARE(offered(), QStringList(str("unsaved untitled")));
        second = start(none, Mode::Recover);
        QVERIFY(second.peer);
        QCOMPARE(close(*second.peer, obj({{"discard", true}})), QString());
        QCOMPARE(offered(), QStringList());
    }

    // The file was deleted, or its folder is gone, such as that of a disk that is not in.
    void offeredWithoutAFile() {
        QVERIFY(QDir(m_dir->path()).mkdir(str("stick")));
        for (const char* name : {"a.hbl", "stick/b.hbl"}) {
            auto gui = start(path(name), Mode::New);
            QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
            QCOMPARE(draw(*gui.peer), 2);
            kill(gui);
        }
        QVERIFY(QFile::remove(file("a.hbl")));
        QVERIFY(QDir(m_dir->path()).rename(str("stick"), str("away")));
        QCOMPARE(offered(), QStringList(str("unsaved a.hbl")));
        QCOMPARE(offered(true), QStringList(str("no folder b.hbl")));
        QVERIFY(QDir(m_dir->path()).rename(str("away"), str("stick")));
        QCOMPARE(offered().size(), 2);
    }

    // Something else at the place of a project: a link, or a folder for a user who may not make
    // one.
    static bool anotherAt(const QString& what, const QString& place) {
        return canMakeLinks() ? makeLink(what, place) : QDir().mkdir(place);
    }
    static bool isTakenAway(const QString& place) {
        return QFile::remove(place) || QDir().rmdir(place);
    }

    // What cannot be recovered now is named with the reason, and nothing changes it.
    void leftOut() {
        const auto all = [] {
            return host::unsavedProjects(JournalFolder::ofUser(), Registry::open().value());
        };
        const auto crash = [&](const char* name) {
            auto gui = start(path(name), Mode::New);
            QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
            QCOMPARE(draw(*gui.peer), 2);
            kill(gui);
        };
        const QString at = journalOf(path("job.hbl"));
        crash("job.hbl");
        const QByteArray before = bytesOf(at);
        QCOMPARE(offered(true), QStringList());

        write(file("theirs.hbl"), "of somebody else");
        QVERIFY(QFile::rename(file("job.hbl"), file("mine.hbl")) &&
                anotherAt(file("theirs.hbl"), file("job.hbl")));
        QCOMPARE(offered(), QStringList());
        QCOMPARE(offered(true), QStringList(str("other file job.hbl")));
        QCOMPARE(all().front().path, file("job.hbl"));
        QCOMPARE(all().front().record, at);
        QVERIFY(isTakenAway(file("job.hbl")) && QDir(m_dir->path()).mkdir(str("job.hbl")));
        QCOMPARE(offered(true), QStringList(str("other file job.hbl")));
        QVERIFY(QDir(m_dir->path()).rmdir(str("job.hbl")) &&
                QFile::rename(file("mine.hbl"), file("job.hbl")));
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));

        // What is damaged further on still says whose it is.
        QByteArray wrong = before;
        wrong[wrong.size() / 2] = char(wrong[wrong.size() / 2] ^ 1);
        write(at, wrong);
        QVERIFY(QFile::rename(file("job.hbl"), file("mine.hbl")) &&
                anotherAt(file("theirs.hbl"), file("job.hbl")));
        QCOMPARE(offered(true), QStringList(str("other file job.hbl")));
        QCOMPARE(all().front().path, file("job.hbl"));
        QVERIFY(isTakenAway(file("job.hbl")) && QFile::rename(file("mine.hbl"), file("job.hbl")));

        // The start is damaged, with whole records behind it or without any.
        wrong = before;
        wrong[30] = char(wrong[30] ^ 1);
        for (const QByteArray& bytes : {wrong, QByteArray("x"), QByteArray()}) {
            write(at, bytes);
            QCOMPARE(offered(), QStringList());
            QCOMPARE(offered(true), QStringList(str("unreadable ")));
            QVERIFY(all().front().path.isEmpty());
            QCOMPARE(all().front().record, at);
            QCOMPARE(bytesOf(at), bytes);
        }
        write(at, before);
        QCOMPARE(offered(true), QStringList());
    }

    // A folder that is moved while a host has its project open does not make that a left one.
    void inUseWithoutItsFolder() {
#ifdef Q_OS_WIN
        QSKIP("Only the registration says there who has a record open, and it is under the old "
              "path.");
#endif
        QVERIFY(QDir(m_dir->path()).mkdir(str("stick")));
        auto gui = start(path("stick/job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        QVERIFY(QDir(m_dir->path()).rename(str("stick"), str("away")));
        QCOMPARE(offered(true), QStringList());
        QCOMPARE(draw(*gui.peer), 2);
        kill(gui);
        QCOMPARE(offered(), QStringList());
        QCOMPARE(offered(true), QStringList(str("no folder job.hbl")));
    }

    // Large records are checked without being in the memory as a whole.
    void looksAtLargeRecords() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        kill(gui);
        const QString at = journalOf(path("job.hbl"));
        const qint64 size = qint64(24) << 20;
        {
            auto opened = io::RecordFile::open(at);
            QVERIFY(opened.index() == 0);
            io::RecordFile& journal = *std::get<0>(opened);
            io::FileRecord record;
            while (journal.read(record) == io::RecordFile::Read::Record)
                ;
            QVERIFY(!journal.append(5, QByteArray(size, 'a'))); // as a command that was running
        }
        {
            const auto seen = io::RecordFile::look(at);
            QVERIFY(seen);
            io::FileRecord record;
            qint64 most = 0;
            int whole = 0;
            while (seen->read(record, 1000) == io::RecordFile::Read::Record) {
                most = std::max(most, qint64(record.bytes.size()));
                ++whole;
            }
            QVERIFY(most <= 1000 && whole > 4);
            QCOMPARE(record.kind, 5U);
            QVERIFY(record.bytes.isEmpty());
        }
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
        // A wrong byte in there is seen as before. At the end of the file a crash can do that.
        QByteArray bytes = bytesOf(at);
        write(at, bytes.chopped(1));
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
        bytes[bytes.size() - size / 2] = 'b';
        write(at, bytes);
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
    }

    // As recovery_required, also if it crashed between a save and its confirmation.
    void offeredDuringASave() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        const QByteArray first = bytesOf(file("job.hbl"));
        QCOMPARE(draw(*gui.peer), 2);
        const QByteArray before = bytesOf(journalOf(path("job.hbl")));
        QCOMPARE(doneAt(save(*gui.peer)), 2);
        const QByteArray second = bytesOf(file("job.hbl"));
        kill(gui);
        QCOMPARE(offered(), QStringList());
        announce(path("job.hbl"), before, path("job.hbl"), 2);
        QCOMPARE(offered(), QStringList());
        write(file("job.hbl"), first);
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
        // Undoing is a change too.
        write(file("job.hbl"), second);
        gui = start(path("job.hbl"), Mode::Open);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        QCOMPARE(doneAt(gui.peer->command("project.undo")), 2);
        kill(gui);
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
    }

    // The end is cut off, at every place, or a byte is wrong.
    void offeredWhenDamaged() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && draw(*gui.peer) == 2);
        kill(gui);
        const QString at = journalOf(path("job.hbl"));
        const QByteArray whole = bytesOf(at);
        const doc::Registry none;
        int counts[4] = {};
        for (qsizetype size = 0; size < whole.size(); size += 7) {
            write(at, whole.first(size));
            const QStringList now = offered();
            // The same as what recovering would find, which changes the file.
            const auto found = Journal::find(JournalFolder::ofUser(), path("job.hbl"), none);
            QVERIFY(now.size() <= 1);
            if (now.isEmpty())
                ++counts[0];
            else if (now.front().startsWith(str("damaged")))
                ++counts[1];
            else
                ++counts[2];
            const bool isWhole = found && found.value() && found.value()->hasUnsaved();
            if (isWhole != (now == QStringList(str("unsaved job.hbl"))))
                ++counts[3];
        }
        QVERIFY(counts[0] > 0 && counts[1] + counts[2] > 0);
        QCOMPARE(counts[3], 0);

        QByteArray wrong = whole;
        wrong[wrong.size() / 2] = char(wrong[wrong.size() / 2] ^ 1);
        write(at, wrong);
        QCOMPARE(offered(), QStringList(str("damaged job.hbl")));
        // Nobody can say whose it is.
        write(at, "x");
        QCOMPARE(offered(), QStringList());
        write(at, whole);
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
        // Under another name it would not be found.
        QVERIFY(QFile::copy(at, QFileInfo(at).path() + str("/0123.journal")));
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
    }

    // Written by another version of the program. It is named, and nothing takes it away.
    void offeredOfAnotherVersion() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        kill(gui);
        const ProjectPath project = path("job.hbl");
        const QString at = journalOf(project);
        QVERIFY(QFile::remove(at));
        {
            auto made = io::RecordFile::create(at);
            QVERIFY(made.index() == 0);
            const QCborMap start{{str("format"), 1000},
                                 {str("key"), project.key()},
                                 {str("file"), project.toPass()}};
            // What follows is not for this version to read.
            QVERIFY(!std::get<0>(made)->append(1, start.toCborValue().toCbor()));
            QVERIFY(!std::get<0>(made)->append(200, "something new"));
        }
        const QByteArray before = bytesOf(at);
        QCOMPARE(offered(), QStringList(str("other job.hbl")));
        QCOMPARE(codeOfStart(project, Mode::Recover), str("other_version"));
        QCOMPARE(offered(), QStringList(str("other job.hbl")));
        QCOMPARE(bytesOf(at), before);
    }

    // One that was never saved can be found again only through the list.
    void versionBefore() {
        const ProjectPath none = ProjectPath::untitled();
        auto gui = start(none, Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        kill(gui);
        const QString at = journalOf(none);
        std::vector<io::FileRecord> records;
        {
            auto opened = io::RecordFile::open(at);
            QVERIFY(opened.index() == 0);
            io::FileRecord record;
            while (std::get<0>(opened)->read(record) == io::RecordFile::Read::Record)
                records.push_back(record);
        }
        QVERIFY(records.size() > 1 && QFile::remove(at));
        QCborMap first = QCborValue::fromCbor(records[0].bytes).toMap();
        first[str("format")] = 1;
        records[0].bytes = first.toCborValue().toCbor();
        {
            auto made = io::RecordFile::create(at);
            QVERIFY(made.index() == 0);
            for (const io::FileRecord& record : records)
                QVERIFY(!std::get<0>(made)->append(record.kind, record.bytes));
        }
        QCOMPARE(offered(), QStringList(str("unsaved untitled")));
        gui = start(none, Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(draw(*gui.peer), 2);
    }

    // One that cannot be read, and what is no record at all, do not hide the others.
    void offeredBesideOthers() {
        for (const char* name : {"a.hbl", "b.hbl"}) {
            auto gui = start(path(name), Mode::New);
            QVERIFY(gui.peer && draw(*gui.peer) == 1);
            kill(gui);
        }
        const QString folder = QFileInfo(journalOf(path("a.hbl"))).path();
        write(folder + str("/empty.journal"), {});
        write(folder + str("/foreign.journal"), QByteArray(5000, 'x'));
        write(folder + str("/zeros.journal"), QByteArray(5000, '\0'));
        QVERIFY(QDir(folder).mkdir(str("folder.journal")));
        if (canMakeLinks())
            QVERIFY(makeLink(str("/nowhere"), folder + str("/link.journal")));
        QVERIFY(QFile::copy(journalOf(path("a.hbl")), journalOf(path("a.hbl")) + str(".new")));
        QCOMPARE(offered().size(), 2);
#ifdef Q_OS_UNIX
        QVERIFY(QFile::setPermissions(journalOf(path("a.hbl")), {}));
        if (!QFile(journalOf(path("a.hbl"))).open(QIODevice::ReadOnly)) // not for root
            QCOMPARE(offered(), QStringList(str("unsaved b.hbl")));
#endif
    }

    // Looking again and again gets in nobody's way.
    void lookedAtWhileHostsStart() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        kill(gui);
        std::atomic<bool> isOver = false;
        std::thread other([&] {
            while (!isOver)
                static_cast<void>(offered());
        });
        std::int64_t revision = 1;
        QStringList problems;
        for (int i = 0; i < 8 && problems.isEmpty(); ++i) {
            gui = start(path("job.hbl"), Mode::Recover);
            if (!gui.peer || draw(*gui.peer) != ++revision)
                problems << str("round %1").arg(i);
            else
                kill(gui);
        }
        isOver = true;
        other.join();
        QCOMPARE(problems, QStringList());
        QCOMPARE(offered(), QStringList(str("unsaved job.hbl")));
    }

    // Refused once with the reason. After that the file can be opened.
    void damagedJournal() {
        auto gui = start(path("job.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        QCOMPARE(draw(*gui.peer), 2);
        kill(gui);
        const QString at = journalOf(path("job.hbl"));
        QByteArray bytes = bytesOf(at);
        bytes[bytes.size() / 2] = char(bytes[bytes.size() / 2] ^ 1);
        write(at, bytes);
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), str("recovery_required"));
        const Started refused = start(path("job.hbl"), Mode::Recover);
        QVERIFY(refused.peer);
        QCOMPARE(codeOf(refused.loaded), str("damaged"));
        QCOMPARE(bytesOf(refused.loaded.value(str("kept")).toString()), bytes);
        QVERIFY(refused.loaded.value(str("hint")).toString().contains(str("can be opened")));
        QCOMPARE(codeOfStart(path("job.hbl"), Mode::Open), QString());

        // The same without the file. Then nothing can be opened.
        write(at, bytes);
        const proto::ProjectPath gone = path("job.hbl");
        QVERIFY(QFile::remove(file("job.hbl")));
        const Started without = start(gone, Mode::Recover);
        QVERIFY(without.peer);
        QCOMPARE(codeOf(without.loaded), str("damaged"));
        QVERIFY(!without.loaded.value(str("hint")).toString().contains(str("can be opened")));
        QVERIFY(without.loaded.value(str("hint"))
                    .toString()
                    .contains(without.loaded.value(str("kept")).toString()));
    }

    // Review of M1-67. Wherever a record is damaged that tells of two files, it is listed for the
    // one that it is about now, or for none. In both places something else is in the way.
    void damagedAfterSaveAs_data() {
        QTest::addColumn<bool>("isFolder");
        QTest::newRow("another file") << false;
        QTest::newRow("a folder") << true;
    }
    void damagedAfterSaveAs() {
        QFETCH(const bool, isFolder);
        auto gui = start(path("a.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        QCOMPARE(doneAt(gui.peer->command("project.save-as", obj({{"path", file("b.hbl")}}))), 1);
        QCOMPARE(draw(*gui.peer), 2);
        kill(gui);
        const QString at = journalOf(path("b.hbl"));
        const QByteArray before = bytesOf(at);
        QVERIFY(before.contains("a.hbl") && before.contains("b.hbl"));
        write(file("theirs.hbl"), "of somebody else");
        for (const char* name : {"a.hbl", "b.hbl"})
            QVERIFY(
                QFile::remove(file(name)) &&
                (isFolder ? QDir().mkdir(file(name)) : anotherAt(file("theirs.hbl"), file(name))));
        int named = 0, unnamed = 0;
        for (qsizetype i = 0; i < before.size(); i += 7) {
            QByteArray wrong = before;
            wrong[i] = char(wrong[i] ^ 1);
            write(at, wrong);
            for (const host::UnsavedProject& each :
                 host::unsavedProjects(JournalFolder::ofUser(), Registry::open().value())) {
                QVERIFY2(each.path.isEmpty() || each.path == file("b.hbl"), qPrintable(each.path));
                ++(each.path.isEmpty() ? unnamed : named);
            }
            QCOMPARE(bytesOf(at), wrong);
        }
        QVERIFY(named > 0 && unnamed > 0);
    }

    // Review of M0-08. The same with the folder of both gone, as that of a disk that is not in.
    void damagedAfterSaveAsWithoutItsFolder() {
        QVERIFY(QDir(m_dir->path()).mkdir(str("stick")));
        auto gui = start(path("stick/a.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && doneAt(save(*gui.peer)) == 1);
        const QString now = file("stick/b.hbl");
        QCOMPARE(doneAt(gui.peer->command("project.save-as", obj({{"path", now}}))), 1);
        QCOMPARE(draw(*gui.peer), 2);
        // Damage to the last one looks like an end that a crash has cut off.
        QCOMPARE(draw(*gui.peer), 3);
        kill(gui);
        const QString at = journalOf(path("stick/b.hbl"));
        const QByteArray before = bytesOf(at);
        QVERIFY(QDir(m_dir->path()).rename(str("stick"), str("away")));
        QCOMPARE(offered(true), QStringList(str("no folder b.hbl")));
        int named = 0, unnamed = 0;
        for (qsizetype i = 0; i < before.size(); i += 7) {
            QByteArray wrong = before;
            wrong[i] = char(wrong[i] ^ 1);
            write(at, wrong);
            const auto all =
                host::unsavedProjects(JournalFolder::ofUser(), Registry::open().value());
            QCOMPARE(all.size(), std::size_t(1)); // never left out
            QCOMPARE(all.front().record, at);
            const QString& name = all.front().path;
            QVERIFY2(name.isEmpty() || name == now, qPrintable(name));
            ++(name.isEmpty() ? unnamed : named);
            QCOMPARE(bytesOf(at), wrong);
        }
        QVERIFY(named > 0 && unnamed > 0);
    }

    // Review of M1-67. A project that never had a file has none that could be opened.
    void damagedWithoutAName() {
        const ProjectPath none = ProjectPath::untitled();
        auto gui = start(none, Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && draw(*gui.peer) == 2);
        kill(gui);
        const QString at = journalOf(none);
        QByteArray bytes = bytesOf(at);
        bytes[bytes.size() / 2] = char(bytes[bytes.size() / 2] ^ 1);
        write(at, bytes);
        const Started refused = start(none, Mode::Recover);
        QVERIFY(refused.peer);
        QCOMPARE(codeOf(refused.loaded), str("damaged"));
        const QString hint = refused.loaded.value(str("hint")).toString();
        const QString kept = refused.loaded.value(str("kept")).toString();
        QVERIFY2(!hint.contains(str("can be opened")) && hint.contains(kept), qPrintable(hint));
        QCOMPARE(bytesOf(kept), bytes);
    }
};

HOBEL_TEST_MAIN(RecoveryTest)
#include "tst_recovery.moc"
