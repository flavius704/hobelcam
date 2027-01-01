// SPDX-License-Identifier: EUPL-1.2
// Review of M1-38: ways to lose a job file, tried against the real host.
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "io/zip.h"
#include "proto/host_finder.h"
#include "support/links.h"
#include "support/peer.h"
#include "support/test_parts.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace hobel;
using namespace hobel::proto;
using namespace hobel::test;

namespace {

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
constexpr auto kExtension = "of-another-program.bin";

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("cannot be read");
}

void write(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        qFatal("cannot write");
}

// The objects in the file, or -1 if it is not a whole project.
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

class ReviewHostFiles : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const QString& name) const { return m_dir->path() + u'/' + name; }
    QString file(const char* name) const { return file(str(name)); }
    QStringList files(const QString& folder = {}) const {
        return QDir(folder.isEmpty() ? m_dir->path() : folder)
            .entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name);
    }
    ProjectPath existing(const QString& name) const {
        return ProjectPath::of(file(name), ProjectPath::For::Existing).value();
    }
    ProjectPath fresh(const QString& name) const {
        return ProjectPath::of(file(name), ProjectPath::For::New).value();
    }

    static std::unique_ptr<Peer> connectTo(const ProjectPath& path, Role role, Mode mode,
                                           bool mayStart, FindTimes times = test::patientTimes()) {
        HostFinder finder(Registry::open().value(), path, role, mode,
                          mayStart ? str(HOBEL_SLOW_HOST) : QString(), times);
        std::unique_ptr<Peer> peer;
        bool hasFailed = false;
        connect(&finder, &HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        connect(&finder, &HostFinder::failed, &finder, [&] { hasFailed = true; });
        finder.start();
        (void)QTest::qWaitFor([&] { return peer || hasFailed; }, test::kPatience);
        return peer;
    }
    static std::unique_ptr<Peer> start(const ProjectPath& path, Mode mode, Role role = Role::Gui) {
        auto peer = connectTo(path, role, mode, true);
        if (!peer || !peer->hello.isOwner || peer->hello.isReady)
            return nullptr;
        const QJsonObject loaded = peer->command(mode == Mode::New       ? "project.new"
                                                 : mode == Mode::Recover ? "project.recover"
                                                                         : "project.open");
        return codeOf(loaded).isEmpty() ? std::move(peer) : nullptr;
    }
    static std::unique_ptr<Peer> untitled() { return start(ProjectPath::untitled(), Mode::New); }
    static std::unique_ptr<Peer> join(const ProjectPath& path, Role role = Role::Mcp) {
        return connectTo(path, role, Mode::Open, false, {.total = std::chrono::seconds(5)});
    }

    static QJsonObject draw(Peer& peer) {
        return peer.command(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{10, 10}}, {"size", QJsonArray{50, 30}}}));
    }
    static QJsonObject save(Peer& peer, bool overwrite = false) {
        return peer.command("project.save", obj({{"overwrite", overwrite}}));
    }
    QJsonObject saveAsArgs(const QString& name, bool overwrite = false) const {
        return obj({{"path", file(name)}, {"overwrite", overwrite}});
    }
    QJsonObject saveAs(Peer& peer, const QString& name, bool overwrite = false) const {
        return peer.command("project.save-as", saveAsArgs(name, overwrite));
    }
    // job.hbl with one object, open and saved, and one more object that is not.
    std::unique_ptr<Peer> edited() const {
        auto gui = start(fresh(str("job.hbl")), Mode::New);
        if (!gui || doneAt(draw(*gui)) != 1 || doneAt(save(*gui)) != 1 || doneAt(draw(*gui)) != 2)
            return nullptr;
        gui->notifications.clear();
        return gui;
    }
    // The same at revision 1, with an entry that takes some time to write.
    std::unique_ptr<Peer> editedLarge(qsizetype megabytes = 32) const {
        (void)QFile::remove(file("job.hbl"));
        {
            auto gui = start(fresh(str("job.hbl")), Mode::New);
            if (!gui || doneAt(draw(*gui)) != 1 || doneAt(save(*gui)) != 1)
                return nullptr;
        }
        auto entries = io::readZip(bytesOf(file("job.hbl")), io::hblLimits()).entries;
        entries.push_back({str(kExtension), QByteArray(megabytes << 20, 'x')});
        {
            QFile f(file("job.hbl"));
            if (!f.open(QIODevice::WriteOnly) || io::writeZip(f, entries) || !f.flush())
                return nullptr;
        }
        auto gui = start(existing(str("job.hbl")), Mode::Open);
        if (!gui || doneAt(draw(*gui)) != 1)
            return nullptr;
        gui->notifications.clear();
        return gui;
    }
    // Whether the host has a file open in this folder besides its lock and socket. On Linux the
    // file that is being written may have no name until it is whole.
    bool hasOpenFile(const Peer& peer) const {
        const QDir open(str("/proc/%1/fd").arg(peer.process->processId()));
        const QString here = QDir(m_dir->path()).canonicalPath(); // as the system names it
        for (const QString& entry : open.entryList(QDir::Files | QDir::System)) {
            const QString target = QFile::symLinkTarget(open.filePath(entry));
            if (target.startsWith(here) && !target.startsWith(here + str("/run")))
                return true;
        }
        return false;
    }
    // False if it came to its end before that was seen.
    bool isWriting(Peer& peer, std::int64_t id) const {
        while (!peer.replies.contains(id)) {
            if (hasOpenFile(peer))
                return true;
            QTest::qWait(1);
            peer.pump();
        }
        return false;
    }
    static bool ends(QProcess& process) {
        return QTest::qWaitFor([&] { return process.state() == QProcess::NotRunning; }, 20000);
    }
    static QString lockedCode(const ProjectPath& path) {
        const auto lock = PathLock::take(Registry::open().value(), path);
        return lock ? QString() : lock.error().code;
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1");
        // What these tests remove stays away until they end. For the repair see tst_host_files.
        qputenv("HOBEL_TEST_REGISTRATION", "600000");
    }

    // ---- Writes that fail

    // The largest file that the host may write stands in for the end of the disk.
    void diskIsFull_data() {
        QTest::addColumn<int>("most");
        for (const int most : {0, 1, 100, 1000})
            QTest::addRow("%d", most) << most;
    }
    void diskIsFull() {
#ifndef Q_OS_LINUX
        QSKIP("Nobody can limit another process here.");
#else
        QFETCH(int, most);
        // Inherited by the host, which otherwise is killed by it.
        const auto before = std::signal(SIGXFSZ, SIG_IGN);
        auto gui = edited();
        (void)std::signal(SIGXFSZ, before);
        QVERIFY(gui);
        const auto limitTo = [&](rlim_t size) {
            const rlimit limit{size, RLIM_INFINITY};
            return prlimit(pid_t(gui->process->processId()), RLIMIT_FSIZE, &limit, nullptr) == 0;
        };
        write(file("other.hbl"), "of somebody else");
        const QByteArray old = bytesOf(file("job.hbl"));
        const QStringList there = files();
        QVERIFY(limitTo(rlim_t(most)));
        for (const bool overwrite : {false, true}) {
            QCOMPARE(codeOf(save(*gui, overwrite)), str("write_failed"));
            QVERIFY(!codeOf(saveAs(*gui, str("new.hbl"), overwrite)).isEmpty());
            QVERIFY(!codeOf(saveAs(*gui, str("other.hbl"), overwrite)).isEmpty());
        }
        QCOMPARE(codeOf(gui->command("project.close", obj({{"save", true}}))), str("write_failed"));
        QCOMPARE(files(), there);
        QCOMPARE(bytesOf(file("job.hbl")), old);
        QCOMPARE(bytesOf(file("other.hbl")), "of somebody else");
        QVERIFY(!gui->has("session.file") && !gui->has("session.closing"));
        QCOMPARE(codeOf(gui->command("project.close")), str("unsaved_changes"));
        QCOMPARE(lockedCode(fresh(str("new.hbl"))), QString());

        QVERIFY(limitTo(RLIM_INFINITY));
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
        QCOMPARE(doneAt(saveAs(*gui, str("other.hbl"), true)), 2);
        QCOMPARE(objectsIn(file("other.hbl")), 2);
#endif
    }

    // The last step before the replacement of a save-as.
    void pathCannotBeClaimed_data() {
        QTest::addColumn<bool>("exists");
        QTest::newRow("new") << false;
        QTest::newRow("existing") << true;
    }
    void pathCannotBeClaimed() {
        QFETCH(bool, exists);
        auto gui = edited();
        QVERIFY(gui);
        const QByteArray old = bytesOf(file("job.hbl"));
        const ProjectPath to = fresh(str("to.hbl"));
        if (exists)
            write(file("to.hbl"), "of somebody else");
        const QStringList there = files();
#ifdef Q_OS_WIN
        const QString run = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
#else // Qt on macOS does not look at the variable, the program does
        const QString run = qEnvironmentVariable("XDG_RUNTIME_DIR");
#endif
        QVERIFY(Registry::open()); // makes the folder with the rights it needs
        const QString draft = run + str("/hobelcam/") + to.key() + str(".json.new");
        QVERIFY(QDir().mkpath(draft + str("/x")));
        QCOMPARE(codeOf(saveAs(*gui, str("to.hbl"), true)), str("runtime_dir_failed"));
        QCOMPARE(files(), there);
        QCOMPARE(bytesOf(file("job.hbl")), old);
        QCOMPARE(lockedCode(to), QString());
        QVERIFY(!gui->has("session.file"));
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
        QVERIFY(QDir(draft).removeRecursively());
        QCOMPARE(doneAt(saveAs(*gui, str("to.hbl"), true)), 2);
        QCOMPARE(objectsIn(file("to.hbl")), 2);
    }

    // Everything went well until the rename itself: the destination has become a folder.
    void renameFails_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("save") << str("job.hbl");
        QTest::newRow("save as") << str("to.hbl");
    }
    void renameFails() {
        QFETCH(QString, name);
#ifndef Q_OS_LINUX
        QSKIP("Only on Linux can a test see what another process has open.");
#endif
        auto gui = editedLarge();
        QVERIFY(gui);
        const bool isOther = name != u"job.hbl";
        QString code;
        for (int tries = 0; code.isEmpty(); ++tries) {
            QVERIFY(tries < 10);
            if (tries > 0) { // the file was already replaced
                QVERIFY(QDir(file(name)).removeRecursively());
                QVERIFY(QFile::remove(file("moved.hbl")));
                gui.reset();
                gui = editedLarge();
                QVERIFY(gui);
            }
            if (isOther)
                write(file(name), "of somebody else");
            const auto id = gui->sendCommand("project.save-as", saveAsArgs(name, true));
            const bool isSeen = isWriting(*gui, id);
            QVERIFY(QFile::rename(file(name), file("moved.hbl")));
            QVERIFY(QDir().mkpath(file(name) + str("/x")));
            code = codeOf(Peer::content(gui->reply(id)));
            if (!isSeen)
                code.clear();
        }
        QCOMPARE(code, str("write_failed"));
        QCOMPARE(files().size(), isOther ? 2 : 1); // nothing temporary
        QVERIFY(!gui->has("session.file"));
        if (isOther)
            QCOMPARE(lockedCode(existing(str("moved.hbl"))), QString());
        QVERIFY(QDir(file(name)).removeRecursively());
        QCOMPARE(lockedCode(fresh(str("to.hbl"))), QString());
        QVERIFY(QFile::rename(file("moved.hbl"), file(name)));
        if (isOther)
            QVERIFY(join(existing(str("job.hbl"))));
        QCOMPARE(doneAt(save(*gui)), 1);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

    void permissions() {
        auto gui = edited();
        QVERIFY(gui);
#ifndef Q_OS_WIN // which has other rights
        for (const auto mode : {QFile::ReadOwner | QFile::WriteOwner,
                                QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup}) {
            QVERIFY(QFile::setPermissions(file("job.hbl"), mode));
            QCOMPARE(doneAt(save(*gui)), 2);
            const auto now = QFile::permissions(file("job.hbl"));
            QCOMPARE(now & (kAll | QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther), mode);
        }
#endif
        QCOMPARE(doneAt(draw(*gui)), 3);
        QVERIFY(QFile::setPermissions(file("job.hbl"), QFile::ReadOwner));
        if (QFile(file("job.hbl")).open(QIODevice::ReadWrite))
            QSKIP("This account may write everything.");
        const QByteArray old = bytesOf(file("job.hbl"));
        for (const bool overwrite : {false, true}) {
            QCOMPARE(codeOf(save(*gui, overwrite)), str("write_failed"));
            QCOMPARE(codeOf(saveAs(*gui, str("job.hbl"), overwrite)), str("write_failed"));
        }
        QCOMPARE(bytesOf(file("job.hbl")), old);
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    // ---- Others at the same time

    // The look at the old file comes after everything slow.
    void changedWhileWriting_data() {
        QTest::addColumn<bool>("isOther");
        QTest::newRow("save") << false;
        QTest::newRow("save as") << true;
    }
    void changedWhileWriting() {
        QFETCH(bool, isOther);
        auto gui = editedLarge();
        QVERIFY(gui);
        const QString name = str(isOther ? "to.hbl" : "job.hbl");
        const auto id = isOther ? gui->sendCommand("project.save-as", saveAsArgs(name))
                                : gui->sendCommand("project.save");
        if (!isWriting(*gui, id))
            QSKIP("It was too fast.");
        const QString theirs = file("theirs");
        write(theirs, "of somebody else");
        QVERIFY(!isOther || !QFile::exists(file(name)));
        QVERIFY(isOther || QFile::remove(file(name)));
        QVERIFY(QFile::rename(theirs, file(name)));
        QCOMPARE(codeOf(Peer::content(gui->reply(id))),
                 str(isOther ? "already_exists" : "file_changed"));
        QCOMPARE(bytesOf(file(name)), "of somebody else");
        QCOMPARE(files().size(), isOther ? 2 : 1);
    }

    void twoHostsOnePath() {
        auto a = untitled();
        auto b = untitled();
        QVERIFY(a && b);
        QVERIFY(doneAt(draw(*a)) == 1 && doneAt(draw(*b)) == 1 && doneAt(draw(*b)) == 2);
        for (int i = 0; i < 25; ++i) {
            const QString name = str("job%1.hbl").arg(i);
            Peer& first = i % 2 ? *a : *b;
            Peer& second = i % 2 ? *b : *a;
            const auto one = first.sendCommand("project.save-as", saveAsArgs(name, true));
            const auto two = second.sendCommand("project.save-as", saveAsArgs(name, true));
            const QString codeOne = codeOf(Peer::content(first.reply(one)));
            const QString codeTwo = codeOf(Peer::content(second.reply(two)));
            QVERIFY2(codeOne.isEmpty() != codeTwo.isEmpty(), qPrintable(codeOne + u' ' + codeTwo));
            QCOMPARE(codeOne + codeTwo, str("busy"));
            const Peer& winner = codeOne.isEmpty() ? first : second;
            QCOMPARE(objectsIn(file(name)), &winner == a.get() ? 1 : 2);
            QCOMPARE(Registry::open().value().find(existing(name)).value()->instance,
                     winner.record.instance);
        }
        for (const QString& name : files())
            QVERIFY2(name.startsWith(u"job"), qPrintable(name));
    }

    // Whoever looks for the new path while it is taken gets there in the end.
    void lookedForWhileMoving() {
        auto gui = untitled();
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        for (int i = 0; i < 10; ++i) {
            const QString name = str("job%1.hbl").arg(i);
            const ProjectPath to = fresh(name);
            HostFinder finder(Registry::open().value(), to, Role::Mcp, Mode::Open, {}, {});
            std::unique_ptr<Peer> mcp;
            connect(&finder, &HostFinder::found, &finder,
                    [&] { mcp = std::make_unique<Peer>(finder.take()); });
            finder.start();
            QTest::qWait(i * 13);
            QCOMPARE(doneAt(saveAs(*gui, name)), 1);
            QVERIFY(gui->until([&] { return mcp != nullptr; }));
            const auto told = mcp->next("session.file");
            QVERIFY(told);
            QCOMPARE(told->value(str("path")), to.shared());
            QCOMPARE(told->value(str("saved_revision")), 1);
        }
    }

    // ---- Interrupted

    void cancelled_data() {
        QTest::addColumn<QString>("command");
        for (const char* name : {"project.save", "project.save-as", "project.close"})
            QTest::newRow(name) << str(name);
    }
    // Accepted means that nothing has happened, and the other way round.
    void cancelled() {
        QFETCH(QString, command);
        auto gui = editedLarge();
        QVERIFY(gui);
        const QByteArray old = bytesOf(file("job.hbl"));
        int accepted = 0;
        for (int i = 0; i < 6; ++i) {
            const QString to = str("to%1.hbl").arg(i);
            const bool isAs = command == u"project.save-as";
            const bool isClose = command == u"project.close";
            const auto id = gui->sendCommand(qPrintable(command), isAs      ? saveAsArgs(to)
                                                                  : isClose ? obj({{"save", true}})
                                                                            : QJsonObject());
            QTest::qWait(i * 10);
            const bool isAccepted =
                gui->call("cancel", obj({{"id", id}})).value(str("accepted")).toBool();
            const QString code = codeOf(Peer::content(gui->reply(id)));
            QCOMPARE(code, isAccepted ? str("cancelled") : QString());
            if (!isAccepted)
                break;
            ++accepted;
            QCOMPARE(files(), QStringList{str("job.hbl")});
            QVERIFY(bytesOf(file("job.hbl")) == old);
            QCOMPARE(lockedCode(fresh(to)), QString());
            QVERIFY(!gui->has("session.file") && !gui->has("session.closing"));
        }
        QVERIFY(accepted > 0);
        if (gui->isConnected() && command != u"project.close") {
            QCOMPARE(doneAt(save(*gui)), 1);
            QVERIFY(files().contains(str("job.hbl")));
        }
    }

    void ownerLostWhileWriting() {
#ifndef Q_OS_LINUX
        QSKIP("Only on Linux can a test see what another process has open.");
#endif
        auto gui = editedLarge();
        QVERIFY(gui);
        const QByteArray old = bytesOf(file("job.hbl"));
        const auto id = gui->sendCommand("project.save");
        QVERIFY(isWriting(*gui, id));
        const auto process = std::move(gui->process);
        gui.reset();
        QVERIFY(ends(*process));
        QCOMPARE(process->exitCode(), 0);
        QCOMPARE(files(), QStringList{str("job.hbl")});
        QVERIFY(bytesOf(file("job.hbl")) == old || objectsIn(file("job.hbl")) == 2);
    }

    // The old file is whole, and the next host opens it.
    void killedWhileWriting() {
#ifndef Q_OS_LINUX
        QSKIP("Only on Linux can a test see what another process has open.");
#endif
        auto gui = editedLarge();
        QVERIFY(gui);
        const QByteArray old = bytesOf(file("job.hbl"));
        const auto id = gui->sendCommand("project.save");
        QVERIFY(isWriting(*gui, id));
        gui->process->kill();
        QVERIFY(ends(*gui->process));
        QVERIFY(bytesOf(file("job.hbl")) == old || objectsIn(file("job.hbl")) == 2);
        gui = start(existing(str("job.hbl")), Mode::Recover);
        QVERIFY(gui);
        QCOMPARE(doneAt(draw(*gui)), 2);
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 3);
    }

    // ---- What is said about the state

    void savedAndUndone() {
        auto gui = edited();
        auto mcp = join(existing(str("job.hbl")));
        QVERIFY(gui && mcp);
        QCOMPARE(mcp->next("session.file")->value(str("saved_revision")), 1);
        QCOMPARE(doneAt(gui->command("project.undo")), 3);
        // docs/protocol.md goes by the revision alone.
        const QJsonObject refused =
            gui->command("project.close", obj({{"disconnect", QJsonArray{2}}}));
        QCOMPARE(codeOf(refused), str("unsaved_changes"));
        QCOMPARE(doneAt(save(*mcp)), 3);
        for (Peer* peer : {gui.get(), mcp.get()})
            QCOMPARE(peer->next("session.file")->value(str("saved_revision")), 3);
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        // Undone past the save.
        QCOMPARE(doneAt(gui->command("project.undo")), 4);
        QCOMPARE(codeOf(gui->command("project.close", obj({{"disconnect", QJsonArray{2}}}))),
                 str("unsaved_changes"));
        QCOMPARE(doneAt(save(*gui)), 4);
        QCOMPARE(objectsIn(file("job.hbl")), 0);
        QCOMPARE(codeOf(gui->command("project.close", obj({{"disconnect", QJsonArray{2}}}))),
                 QString());
        QVERIFY(mcp->isClosed() && ends(*gui->process));
    }

    // A save waits for what came before it, and what comes after it is not in the file.
    void savedInOrder() {
        auto gui = start(fresh(str("job.hbl")), Mode::New);
        auto mcp = join(fresh(str("job.hbl")));
        QVERIFY(gui && mcp);
        const auto slow = mcp->sendCommand("test.slow", obj({{"ms", 400}}));
        QVERIFY(gui->next("activity.started"));
        const auto saving = gui->sendCommand("project.save");
        QTest::qWait(50);
        QCOMPARE(files(), QStringList());
        QCOMPARE(doneAt(Peer::content(mcp->reply(slow))), 1);
        const auto after = mcp->sendCommand("test.slow", obj({{"ms", 0}}));
        QCOMPARE(doneAt(Peer::content(gui->reply(saving))), 1);
        QCOMPARE(doneAt(Peer::content(mcp->reply(after))), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        QCOMPARE(
            codeOf(gui->command("project.batch",
                                obj({{"steps", QJsonArray{obj({{"name", "project.save"}})}}}))),
            str("not_in_batch"));
    }

    // A close that is refused by its save leaves everybody as they were.
    void refusedCloseGoesOn() {
        auto gui = edited();
        auto mcp = join(existing(str("job.hbl")));
        QVERIFY(gui && mcp);
        write(file("job.hbl"), "of somebody else");
        const QJsonObject args = obj({{"save", true}, {"disconnect", QJsonArray{2}}});
        for (int i = 0; i < 2; ++i)
            QCOMPARE(codeOf(gui->command("project.close", args)), str("file_changed"));
        QCOMPARE(doneAt(draw(*mcp)), 3);
        QVERIFY(!mcp->has("session.closing"));
        QVERIFY(join(existing(str("job.hbl"))));
        QCOMPARE(doneAt(saveAs(*mcp, str("mine.hbl"))), 3);
        QCOMPARE(gui->next("session.file")->value(str("shown")),
                 QFileInfo(file("mine.hbl")).canonicalFilePath());
        QCOMPARE(codeOf(gui->command("project.close", args)), QString());
        QCOMPARE(objectsIn(file("mine.hbl")), 3);
        QCOMPARE(bytesOf(file("job.hbl")), "of somebody else");
    }

    // An edit that can no longer be cancelled when the close comes is not lost without a word.
    void closeRightAfterAnEdit() {
        std::unique_ptr<Peer> gui;
        int objects = 0;
        int cancelled = 0;
        for (int i = 0; i < 60; ++i) {
            if (!gui) {
                gui = QFile::exists(file("job.hbl")) ? start(existing(str("job.hbl")), Mode::Open)
                                                     : start(fresh(str("job.hbl")), Mode::New);
                QVERIFY(gui);
                QCOMPARE(codeOf(save(*gui)), QString());
            }
            const auto edit = gui->sendCommand(
                "draw.rectangle",
                obj({{"on", "l1"}, {"corner", QJsonArray{1, 1}}, {"size", QJsonArray{5, 3}}}));
            QElapsedTimer passed;
            for (passed.start(); passed.nsecsElapsed() < (i % 30) * 100'000;) {
            }
            const auto close = gui->sendCommand("project.close");
            const QString closed = codeOf(Peer::content(gui->reply(close)));
            const QString edited = codeOf(Peer::content(gui->reply(edit)));
            if (closed.isEmpty()) {
                QCOMPARE(edited, str("cancelled"));
                QVERIFY(ends(*gui->process));
                QCOMPARE(objectsIn(file("job.hbl")), objects);
                gui.reset();
                ++cancelled;
            } else {
                QCOMPARE(closed, str("unsaved_changes"));
                QCOMPARE(edited, QString());
                QCOMPARE(codeOf(save(*gui)), QString());
                QCOMPARE(objectsIn(file("job.hbl")), ++objects);
            }
        }
        qInfo("%d of 60 edits were cancelled", cancelled);
    }

    // ---- Paths

    void names_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("Lithuanian") << QString::fromUtf8("Ąžuolinės durys, ėjimas №2.hbl");
        QTest::newRow("decomposed") << QString::fromUtf8("a\u0328z\u030c.hbl");
        QTest::newRow("emoji") << QString::fromUtf8("\U0001FA9A.hbl");
        QTest::newRow("dash") << str("--mode");
        QTest::newRow("placeholder") << str("jobXXXXXX.hbl");
        QTest::newRow("hidden") << str(".hbl");
        QTest::newRow("long") << QString(240, u'x');
        QTest::newRow("longest") << QString(255, u'x');
#ifndef Q_OS_WIN // which has no such names
        QTest::newRow("line break") << str("a\nb\t.hbl");
        QTest::newRow("quotes") << str("\"it's\" $HOME `x` \\ %1 %s.hbl");
        QTest::newRow("spaces") << str(" . ");
        QTest::newRow("untitled") << str("untitled:0123456789abcdef0123456789abcdef");
#endif
    }
    void names() {
        QFETCH(QString, name);
        auto gui = start(fresh(name), Mode::New);
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        const QString code = codeOf(save(*gui));
        QCOMPARE(code, QString());
#ifdef Q_OS_MACOS // where Qt composes every name it reads from a disk
        QCOMPARE(files(), QStringList{name.normalized(QString::NormalizationForm_C)});
#else
        QCOMPARE(files(), QStringList{name});
#endif
        QCOMPARE(doneAt(saveAs(*gui, str("copy.hbl"))), 1);
        gui = start(existing(name), Mode::Open);
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        const QString again = codeOf(save(*gui));
        QVERIFY(objectsIn(file(name)) == (again.isEmpty() ? 2 : 1));
        QCOMPARE(again, QString());
        QCOMPARE(objectsIn(file(name)), 2);
    }

    void links() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("jobs")));
        QVERIFY(makeLink(file("jobs"), file("folder")));
        QCOMPARE(doneAt(saveAs(*gui, str("folder/a.hbl"))), 2);
        QCOMPARE(gui->next("session.file")->value(str("path")),
                 existing(str("jobs/a.hbl")).shared());

        // Leads nowhere, and to a file of somebody else.
        QVERIFY(makeLink(file("nowhere"), file("dangling")));
        QCOMPARE(codeOf(saveAs(*gui, str("dangling"), true)), str("already_exists"));
        write(file("theirs"), "of somebody else");
        QVERIFY(makeLink(file("theirs"), file("link")));
        QCOMPARE(codeOf(saveAs(*gui, str("link"))), str("already_exists"));
        QCOMPARE(bytesOf(file("theirs")), "of somebody else");
        auto other = start(existing(str("job.hbl")), Mode::Open);
        QVERIFY(other && makeLink(file("job.hbl"), file("open")));
        const QByteArray open = bytesOf(file("job.hbl"));
        QCOMPARE(codeOf(saveAs(*gui, str("open"), true)), str("busy"));
        QCOMPARE(bytesOf(file("job.hbl")), open);
        QCOMPARE(doneAt(saveAs(*gui, str("link"), true)), 2);
        QCOMPARE(gui->next("session.file")->value(str("path")), existing(str("theirs")).shared());
        QVERIFY(QFileInfo(file("link")).isSymLink());
        QCOMPARE(objectsIn(file("theirs")), 2);
    }

    // "For the project's own path it does what project.save with the same overwrite does."
    void ownPathWithTwoNames() {
#ifndef Q_OS_LINUX
        QSKIP("Only tried on Linux.");
#else
        auto gui = edited();
        QVERIFY(gui);
        const QByteArray old = bytesOf(file("job.hbl"));
        QCOMPARE(::link(QFile::encodeName(file("job.hbl")).constData(),
                        QFile::encodeName(file("backup.hbl")).constData()),
                 0);
        const QString code = codeOf(saveAs(*gui, str("job.hbl")));
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(bytesOf(file("backup.hbl")), old);
        QCOMPARE(code, QString());
#endif
    }

    // The second name excuses nothing else.
    void ownPathWithTwoNamesIsStillChecked() {
#ifndef Q_OS_LINUX
        QSKIP("Only tried on Linux.");
#else
        auto gui = edited();
        auto stranger = untitled();
        QVERIFY(gui && stranger && doneAt(draw(*stranger)) == 1);
        write(file("job.hbl"), "of somebody else");
        QCOMPARE(::link(QFile::encodeName(file("job.hbl")).constData(),
                        QFile::encodeName(file("backup.hbl")).constData()),
                 0);
        QVERIFY(makeLink(m_dir->path(), file("folder")));
        for (const bool overwrite : {false, true}) {
            QCOMPARE(codeOf(saveAs(*gui, str("backup.hbl"), overwrite)), str("several_names"));
            QCOMPARE(codeOf(saveAs(*stranger, str("job.hbl"), overwrite)), str("several_names"));
        }
        for (const char* own : {"job.hbl", "folder/job.hbl"})
            QCOMPARE(codeOf(saveAs(*gui, str(own))), str("file_changed"));
        QCOMPARE(bytesOf(file("job.hbl")), "of somebody else");
        QCOMPARE(doneAt(saveAs(*gui, str("folder/job.hbl"), true)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
        QCOMPARE(bytesOf(file("backup.hbl")), "of somebody else");
        QCOMPARE(lockedCode(existing(str("job.hbl"))), str("busy"));
#endif
    }

    // Reading something that is no file may take for ever, and nothing can be cancelled then.
    void pathBecomesAPipe() {
#ifndef Q_OS_LINUX
        QSKIP("Only tried on Linux.");
#else
        auto gui = edited();
        QVERIFY(gui && QFile::remove(file("job.hbl")));
        const QByteArray name = QFile::encodeName(file("job.hbl"));
        QCOMPARE(::mkfifo(name.constData(), 0600), 0);
        const auto id = gui->sendCommand("project.save");
        const bool isAnswered = gui->until([&] { return gui->replies.contains(id); }, 3000);
        if (!isAnswered) {
            QFile end(file("job.hbl")); // lets the host go on
            QVERIFY(end.open(QIODevice::ReadWrite | QIODevice::ExistingOnly));
        }
        QCOMPARE(codeOf(Peer::content(gui->reply(id))), str("file_changed"));
        QCOMPARE(doneAt(saveAs(*gui, str("new.hbl"))), 2);
        QVERIFY(isAnswered);
#endif
    }

    void pipeIsOverwritten() {
#ifndef Q_OS_LINUX
        QSKIP("Only tried on Linux.");
#else
        auto gui = edited();
        QVERIFY(gui && QFile::remove(file("job.hbl")));
        QCOMPARE(::mkfifo(QFile::encodeName(file("job.hbl")).constData(), 0600), 0);
        const auto id = gui->sendCommand("project.save", obj({{"overwrite", true}}));
        QVERIFY(gui->until([&] { return gui->replies.contains(id); }, 5000));
        QCOMPARE(doneAt(Peer::content(gui->reply(id))), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
#endif
    }

    // After the host was started, so that only the reading itself can notice.
    void pipeWhileRecovering() {
#ifndef Q_OS_LINUX
        QSKIP("Only tried on Linux.");
#else
        const ProjectPath path = fresh(str("job.hbl"));
        auto gui = edited();
        QVERIFY(gui);
        gui->process->kill();
        QVERIFY(ends(*gui->process));
        gui = connectTo(path, Role::Gui, Mode::Recover, true);
        QVERIFY(gui && QFile::remove(file("job.hbl")));
        QCOMPARE(::mkfifo(QFile::encodeName(file("job.hbl")).constData(), 0600), 0);
        const auto id = gui->sendCommand("project.recover");
        const bool isAnswered = gui->until([&] { return gui->replies.contains(id); }, 5000);
        if (!isAnswered) {
            gui->process->kill();
            QVERIFY(ends(*gui->process));
        }
        QVERIFY(isAnswered);
        QCOMPARE(doneAt(Peer::content(gui->reply(id))), 2);
        QCOMPARE(codeOf(save(*gui)), str("file_changed"));
        QCOMPARE(doneAt(saveAs(*gui, str("new.hbl"))), 2);
        QCOMPARE(objectsIn(file("new.hbl")), 2);
#endif
    }

    // Someone moves the jobs to another disk and leaves a link. The path then belongs to another
    // lock, and a second host may have the file.
    void folderBecomesALink() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QVERIFY(QDir(m_dir->path()).mkdir(str("jobs")));
        auto gui = start(fresh(str("jobs/job.hbl")), Mode::New);
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        QVERIFY(QFile::rename(file("jobs"), file("moved")) &&
                makeLink(file("moved"), file("jobs")));
        auto other = start(existing(str("jobs/job.hbl")), Mode::Open);
        QVERIFY(other && other->record.instance != gui->record.instance);
        // Whoever saves second is told, so nothing gets lost without a question.
        QCOMPARE(doneAt(draw(*other)), 1);
        QCOMPARE(doneAt(save(*other)), 1);
        QCOMPARE(doneAt(draw(*gui)), 2);
        QCOMPARE(codeOf(save(*gui)), str("file_changed"));
        QCOMPARE(objectsIn(file("moved/job.hbl")), 2);
    }

    // The system removes it at the end of a login, or somebody who cleans up /tmp. An untitled
    // project has no other way to a file than save-as.
    void registryFolderIsNew() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        const ProjectPath path = ProjectPath::untitled();
        auto gui = start(path, Mode::New);
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        QVERIFY(QDir(file("run/hobelcam")).removeRecursively());
        QVERIFY(Registry::open());
        QCOMPARE(doneAt(saveAs(*gui, str("job.hbl"))), 1);
        QCOMPARE(files(), QStringList{str("job.hbl")});
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        // Its socket went with the old folder, so nobody can join. But no second host gets the
        // file while this one has it.
        QCOMPARE(lockedCode(existing(str("job.hbl"))), str("busy"));
        QCOMPARE(doneAt(draw(*gui)), 2);
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

    // A refused save leaves nothing behind in the new folder, and it may become new again.
    void refusedInANewFolder() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        auto gui = edited();
        QVERIFY(gui);
        write(file("theirs.hbl"), "of somebody else");
        const ProjectPath theirs = existing(str("theirs.hbl"));
        QVERIFY(QDir(file("run/hobelcam")).removeRecursively());
        QCOMPARE(codeOf(saveAs(*gui, str("theirs.hbl"))), str("already_exists"));
        QCOMPARE(lockedCode(theirs), QString());
        QVERIFY(!Registry::open().value().find(theirs).value());
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(doneAt(saveAs(*gui, str("a.hbl"))), 2);
        QCOMPARE(lockedCode(existing(str("a.hbl"))), str("busy"));
        QCOMPARE(doneAt(saveAs(*gui, str("b.hbl"))), 2);
        QCOMPARE(lockedCode(existing(str("a.hbl"))), QString());
        QVERIFY(!Registry::open().value().find(existing(str("a.hbl"))).value());
        QVERIFY(QDir(file("run/hobelcam")).removeRecursively());
        QCOMPARE(doneAt(saveAs(*gui, str("c.hbl"))), 2);
        QCOMPARE(lockedCode(existing(str("c.hbl"))), str("busy"));
        const auto process = std::move(gui->process);
        gui.reset();
        QVERIFY(ends(*process));
        QCOMPARE(process->exitCode(), 0);
        QCOMPARE(lockedCode(existing(str("c.hbl"))), QString());
        QCOMPARE(bytesOf(file("theirs.hbl")), "of somebody else");
    }

    // At the end of a login all of it goes, and comes back with the next.
    void registryHasNoPlace() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        auto gui = edited();
        QVERIFY(gui && QDir(file("run")).removeRecursively());
        QCOMPARE(codeOf(saveAs(*gui, str("a.hbl"))), str("runtime_dir_failed"));
        QCOMPARE(files(), QStringList{str("job.hbl")});
        QCOMPARE(doneAt(save(*gui)), 2);
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        QCOMPARE(doneAt(saveAs(*gui, str("a.hbl"))), 2);
        QCOMPARE(objectsIn(file("a.hbl")), 2);
    }

    // The other host's lock went with the old folder, so save-as gets one for the same path. What
    // the other one has not saved must not be lost for that.
    void twoHostsOfTheOldFolder_data() {
        QTest::addColumn<bool>("hasEdits");
        QTest::newRow("edited") << true;
        QTest::newRow("only read") << false;
    }
    void twoHostsOfTheOldFolder() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        QFETCH(bool, hasEdits);
        auto other = edited();
        QVERIFY(other);
        if (!hasEdits) {
            QCOMPARE(doneAt(save(*other)), 2);
            QCOMPARE(codeOf(other->command("project.close")), QString());
            QVERIFY(ends(*other->process));
            other = start(existing(str("job.hbl")), Mode::Open);
            QVERIFY(other);
        }
        auto gui = untitled();
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        const QByteArray old = bytesOf(file("job.hbl"));
        QVERIFY(QDir(file("run/hobelcam")).removeRecursively());
        const QString code = codeOf(saveAs(*gui, str("job.hbl"), true));
        if (hasEdits) {
            QCOMPARE(code, str("busy"));
            QCOMPARE(bytesOf(file("job.hbl")), old);
            QCOMPARE(doneAt(save(*other)), 2);
            QCOMPARE(objectsIn(file("job.hbl")), 2);
            return;
        }
        // Overwritten as asked. The other one cannot write over that without a question.
        QCOMPARE(code, QString());
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        QVERIFY(!codeOf(draw(*other)).isEmpty());
        QCOMPARE(codeOf(save(*other)), str("file_changed"));
        QCOMPARE(doneAt(draw(*gui)), 2);
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

#ifdef Q_OS_LINUX
    // ---- Review of M1-53: both commands say and do the same at the project's own path

    void ownPathIsSomethingElse_data() {
        QTest::addColumn<QString>("what");
        QTest::addColumn<QString>("typed");
        for (const char* what : {"nothing", "dangling link", "link", "link to a folder", "folder",
                                 "pipe", "other file", "same file"})
            for (const char* typed : {"job.hbl", "folder/job.hbl", "./job.hbl", "run/../job.hbl",
                                      "/job.hbl", "job.hbl/", "folder/job.hbl//"})
                QTest::addRow("%s as %s", what, typed) << str(what) << str(typed);
    }
    void ownPathIsSomethingElse() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QFETCH(QString, what);
        QFETCH(QString, typed);
        auto gui = edited();
        QVERIFY(gui && makeLink(m_dir->path(), file("folder")));
        QByteArray saved = bytesOf(file("job.hbl"));
        write(file("theirs"), "of somebody else");
        QVERIFY(QDir(m_dir->path()).mkdir(str("jobs")));
        const auto put = [&] {
            (void)QDir(m_dir->path()).rmdir(str("job.hbl"));
            (void)QFile::remove(file("job.hbl"));
            if (what == u"dangling link")
                return makeLink(file("nowhere"), file("job.hbl"));
            if (what == u"link")
                return makeLink(file("theirs"), file("job.hbl"));
            if (what == u"link to a folder")
                return makeLink(file("jobs"), file("job.hbl"));
            if (what == u"folder")
                return QDir(m_dir->path()).mkdir(str("job.hbl"));
            if (what == u"pipe")
                return ::mkfifo(QFile::encodeName(file("job.hbl")).constData(), 0600) == 0;
            if (what != u"nothing")
                write(file("job.hbl"), what == u"same file" ? saved : "of another program");
            return true;
        };
        for (const bool overwrite : {false, true}) {
            QVERIFY(put());
            const QString expected = codeOf(save(*gui, overwrite));
            if (expected.isEmpty())
                saved = bytesOf(file("job.hbl"));
            QVERIFY(put());
            QCOMPARE(codeOf(saveAs(*gui, typed, overwrite)), expected);
            QCOMPARE(bytesOf(file("theirs")), "of somebody else");
            QVERIFY(!QFileInfo::exists(file("nowhere")));
            QVERIFY(QDir(file("jobs")).isEmpty());
            QCOMPARE(
                lockedCode(ProjectPath::of(file("theirs"), ProjectPath::For::Existing).value()),
                QString());
        }
    }

    // A separator at the end is taken off, so this is the own path too.
    void ownPathWithASeparator() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        auto gui = edited();
        QVERIFY(gui);
        write(file("theirs"), "of somebody else");
        QVERIFY(QFile::remove(file("job.hbl")) && makeLink(file("theirs"), file("job.hbl")));
        const QString code = codeOf(saveAs(*gui, str("job.hbl/")));
        QCOMPARE(code, str("file_changed"));
        const QString overwritten = codeOf(saveAs(*gui, str("job.hbl/"), true));
        QCOMPARE(overwritten, str("not_a_file"));
        QCOMPARE(bytesOf(file("theirs")), "of somebody else");
    }

    // The folder of the project was moved, and a link leads to its new place.
    void ownFolderIsALink() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("jobs")));
        QCOMPARE(doneAt(saveAs(*gui, str("jobs/own.hbl"))), 2);
        QVERIFY(QDir(m_dir->path()).rename(str("jobs"), str("moved")) &&
                makeLink(file("moved"), file("jobs")));
        const QString expected = codeOf(save(*gui));
        const QString code = codeOf(saveAs(*gui, str("jobs/own.hbl")));
        QCOMPARE(code, expected);
        QVERIFY(QDir(m_dir->path()).mkpath(str("deep/in")) &&
                QDir(m_dir->path()).mkdir(str("deep/jobs")) &&
                makeLink(file("deep/in"), file("in")));
        write(file("deep/jobs/own.hbl"), "of somebody else");
        for (const char* name : {"jobs//own.hbl", "jobs/./own.hbl", ".//jobs/own.hbl/",
                                 "moved/../jobs/own.hbl", "deep/../moved/.././jobs//own.hbl"}) {
            const QString spelled = codeOf(saveAs(*gui, str(name)));
            QVERIFY2(spelled == expected, qPrintable(str(name) + str(": ") + spelled));
        }
        // By its text this would be the own path, but the link leads elsewhere.
        QCOMPARE(codeOf(saveAs(*gui, str("in/../jobs/own.hbl"))), str("already_exists"));
        QCOMPARE(bytesOf(file("deep/jobs/own.hbl")), "of somebody else");
        // Where the folder is now is another path, and there is a file.
        QCOMPARE(codeOf(saveAs(*gui, str("moved/own.hbl"))), str("already_exists"));
        QCOMPARE(doneAt(saveAs(*gui, str("moved/own.hbl"), true)), 2);
        QCOMPARE(doneAt(saveAs(*gui, str("moved/other.hbl"))), 2);
    }

    // Review of M1-61. Another host may have opened the file under its new path in the meantime:
    // save-as to that path is refused with busy in any case (docs/protocol.md, "Save as").
    void movedFileIsOpenElsewhere_data() {
        QTest::addColumn<bool>("overwrite");
        QTest::newRow("as it is") << false;
        QTest::newRow("overwrite") << true;
    }
    void movedFileIsOpenElsewhere() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QFETCH(bool, overwrite);
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("jobs")));
        QCOMPARE(doneAt(saveAs(*gui, str("jobs/own.hbl"))), 2);
        QCOMPARE(doneAt(draw(*gui)), 3);
        QVERIFY(QDir(m_dir->path()).rename(str("jobs"), str("moved")) &&
                makeLink(file("moved"), file("jobs")));
        auto other = start(existing(str("moved/own.hbl")), Mode::Open);
        QVERIFY(other && other->record.instance != gui->record.instance);
        QCOMPARE(doneAt(draw(*other)), 1);
        const QByteArray old = bytesOf(file("moved/own.hbl"));
        const QString code = codeOf(saveAs(*gui, str("moved/own.hbl"), overwrite));
        const bool isUntouched = bytesOf(file("moved/own.hbl")) == old;
        const QString theirs = codeOf(save(*other));
        qInfo("save-as: \"%s\", untouched: %d, the other host's save: \"%s\"", qPrintable(code),
              int(isUntouched), qPrintable(theirs));
        QCOMPARE(code, str("busy"));
        QVERIFY(isUntouched);
    }

    // Review of M1-63. The same, but the path is the project's own, in some spelling: all of them
    // do what project.save does, and the other host learns of it before it writes over the file.
    void ownPathWhileMovedFileIsOpen_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("overwrite");
        for (const char* name : {"", "jobs/own.hbl", "jobs//own.hbl", "moved/../jobs/./own.hbl"})
            for (const bool overwrite : {false, true})
                QTest::addRow("%s%s", *name ? name : "save", overwrite ? ", overwrite" : "")
                    << str(name) << overwrite;
    }
    void ownPathWhileMovedFileIsOpen() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QFETCH(QString, name);
        QFETCH(bool, overwrite);
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("jobs")));
        QCOMPARE(doneAt(saveAs(*gui, str("jobs/own.hbl"))), 2);
        QCOMPARE(doneAt(draw(*gui)), 3);
        QVERIFY(QDir(m_dir->path()).rename(str("jobs"), str("moved")) &&
                makeLink(file("moved"), file("jobs")));
        auto other = start(existing(str("moved/own.hbl")), Mode::Open);
        QVERIFY(other && other->record.instance != gui->record.instance);
        QCOMPARE(doneAt(draw(*other)), 1);
        const QByteArray old = bytesOf(file("moved/own.hbl"));
        const QString code =
            codeOf(name.isEmpty() ? save(*gui, overwrite) : saveAs(*gui, name, overwrite));
        const bool isUntouched = bytesOf(file("moved/own.hbl")) == old;
        const QString theirs = codeOf(save(*other));
        qInfo("\"%s\", untouched: %d, the other host's save: \"%s\"", qPrintable(code),
              int(isUntouched), qPrintable(theirs));
        QCOMPARE(isUntouched, !code.isEmpty());
        QCOMPARE(theirs, isUntouched ? QString() : str("file_changed"));
        // Neither has lost its own changes.
        QCOMPARE(doneAt(saveAs(*other, str("theirs.hbl"))), 1);
        QCOMPARE(doneAt(saveAs(*gui, str("ours.hbl"))), 3);
        QCOMPARE(objectsIn(file("theirs.hbl")), 3);
        QCOMPARE(objectsIn(file("ours.hbl")), 3);
    }

    // Second review of M1-61. Once that host is gone the project can go to its folder's new path,
    // unless the host left changes there. Its old path is free then.
    void movedProjectFollowsItsFolder_data() {
        QTest::addColumn<bool>("hasCrashed");
        QTest::newRow("the other host has ended") << false;
        QTest::newRow("the other host has crashed") << true;
    }
    void movedProjectFollowsItsFolder() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QFETCH(bool, hasCrashed);
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("jobs")));
        QCOMPARE(doneAt(saveAs(*gui, str("jobs/own.hbl"))), 2);
        QCOMPARE(doneAt(draw(*gui)), 3);
        const ProjectPath before = existing(str("jobs/own.hbl"));
        QVERIFY(QDir(m_dir->path()).rename(str("jobs"), str("moved")) &&
                makeLink(file("moved"), file("jobs")));
        const ProjectPath after = existing(str("moved/own.hbl"));
        auto other = start(after, Mode::Open);
        QVERIFY(other);
        if (hasCrashed) {
            QCOMPARE(doneAt(draw(*other)), 1);
            other->process->kill();
            QVERIFY(ends(*other->process));
        }
        other.reset();
        QTRY_COMPARE_WITH_TIMEOUT(lockedCode(after), QString(), 20000);
        const QByteArray old = bytesOf(file("moved/own.hbl"));
        if (hasCrashed) {
            for (const bool overwrite : {false, true})
                QCOMPARE(codeOf(saveAs(*gui, str("moved/own.hbl"), overwrite)),
                         str("recovery_required"));
            QCOMPARE(bytesOf(file("moved/own.hbl")), old);
            QCOMPARE(lockedCode(before), str("busy"));
            return;
        }
        QCOMPARE(codeOf(saveAs(*gui, str("moved/own.hbl"))), str("already_exists"));
        QCOMPARE(bytesOf(file("moved/own.hbl")), old);
        QCOMPARE(lockedCode(after), QString());
        QCOMPARE(doneAt(saveAs(*gui, str("moved/own.hbl"), true)), 3);
        QVERIFY(bytesOf(file("moved/own.hbl")) != old);
        QCOMPARE(lockedCode(before), QString());
        QCOMPARE(lockedCode(after), str("busy"));
        // Whoever comes by the link finds this host, and save works on.
        auto agent = join(existing(str("jobs/own.hbl")));
        QVERIFY(agent && agent->record.instance == gui->record.instance);
        QCOMPARE(doneAt(draw(*gui)), 4);
        QCOMPARE(codeOf(save(*gui)), QString());
        for (const char* name : {"jobs/own.hbl", "moved/own.hbl", "jobs/../moved//own.hbl"})
            QCOMPARE(codeOf(saveAs(*gui, str(name))), QString());
    }

#endif
#ifndef Q_OS_WIN
    // The folder of the project was removed or renamed.
    void ownFolderIsGone() {
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("jobs")));
        QCOMPARE(doneAt(saveAs(*gui, str("jobs/own.hbl"))), 2);
        QVERIFY(QDir(m_dir->path()).rename(str("jobs"), str("moved")));
        const QString expected = codeOf(save(*gui));
        QVERIFY(!expected.isEmpty());
        QCOMPARE(codeOf(saveAs(*gui, str("jobs/own.hbl"))), expected);
        QCOMPARE(codeOf(saveAs(*gui, str("jobs/other.hbl"))), str("not_found"));
    }

    // The same, but the path that the user gives has a link further up too, as /tmp is on macOS.
    void ownFolderIsBehindALink() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        auto gui = edited();
        QDir dir(m_dir->path());
        QVERIFY(gui && dir.mkpath(str("real/jobs")) && makeLink(file("real"), file("link")));
        QCOMPARE(doneAt(saveAs(*gui, str("link/jobs/own.hbl"))), 2);
        QVERIFY(dir.rename(str("real/jobs"), str("real/moved")));
        const QString gone = codeOf(save(*gui));
        QVERIFY(!gone.isEmpty());
        QCOMPARE(codeOf(saveAs(*gui, str("link/jobs/own.hbl"))), gone);
        QCOMPARE(codeOf(saveAs(*gui, str("link/jobs/other.hbl"))), str("not_found"));
        // Without a folder that is not there, the rest is not the own path.
        QCOMPARE(codeOf(saveAs(*gui, str("none") + file("real/jobs/own.hbl"))), str("not_found"));

        QVERIFY(makeLink(file("real/moved"), file("real/jobs")));
        const QString expected = codeOf(save(*gui));
        for (const char* name : {"link/jobs/own.hbl", "link//jobs/./own.hbl", "real/jobs/own.hbl"})
            QCOMPARE(codeOf(saveAs(*gui, str(name))), expected);
        // Where the folder is now is another path, and there is a file.
        QCOMPARE(codeOf(saveAs(*gui, str("link/moved/own.hbl"))), str("already_exists"));
    }

    // ---- Review of M1-124

    // What somebody else has put at the own place is never replaced without a clear yes, whichever
    // way leads there. And what merely looks like the way is not taken for it.
    void foreignFileBehindALink() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        auto gui = edited();
        QDir dir(m_dir->path());
        QVERIFY(gui && dir.mkpath(str("real/jobs")) && dir.mkpath(str("else/jobs")));
        QVERIFY(makeLink(file("real"), file("link")) && makeLink(file("link"), file("again")));
        QVERIFY(makeLink(file("else"), file("real/side")));
        QCOMPARE(doneAt(saveAs(*gui, str("again/jobs/own.hbl"))), 2);
        QCOMPARE(doneAt(draw(*gui)), 3);

        const QByteArray foreign = "of somebody else";
        write(file("real/jobs/own.hbl"), foreign);
        write(file("else/jobs/own.hbl"), foreign);
        for (const char* name : {"again/jobs/own.hbl", "link/jobs/own.hbl",
                                 "link/jobs/../jobs/own.hbl", "again/side/../real/jobs/own.hbl"}) {
            const QString code = codeOf(saveAs(*gui, str(name)));
            QVERIFY2(code == u"file_changed" || code == u"already_exists", qPrintable(code));
        }
        // Others with the same names further down.
        for (const char* name : {"else/jobs/own.hbl", "link/side/jobs/own.hbl"})
            QCOMPARE(codeOf(saveAs(*gui, str(name))), str("already_exists"));
        QCOMPARE(codeOf(saveAs(*gui, str("none/link/jobs/own.hbl"))), str("not_found"));
        QCOMPARE(codeOf(saveAs(*gui, str("link/jobs/own.hbl/own.hbl"))).isEmpty(), false);

        // The folder is another one now, with a file of somebody else in it.
        QVERIFY(dir.rename(str("real/jobs"), str("real/moved")));
        QVERIFY(makeLink(file("else/jobs"), file("real/jobs")));
        for (const char* name :
             {"again/jobs/own.hbl", "link/jobs/own.hbl", "real/jobs/own.hbl", "else/jobs/own.hbl"})
            QVERIFY2(!codeOf(saveAs(*gui, str(name))).isEmpty(), name);
        QCOMPARE(bytesOf(file("else/jobs/own.hbl")), foreign);
        QCOMPARE(bytesOf(file("real/moved/own.hbl")), foreign);
        QVERIFY(!codeOf(gui->command("project.close")).isEmpty());
    }

#endif
#ifdef Q_OS_LINUX
    // The same name in another folder, and a link beside it, are not the own path.
    void nearlyTheOwnPath() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("jobs")));
        write(file("jobs/job.hbl"), "of somebody else");
        write(file("JOB.hbl"), "of somebody else");
        QVERIFY(makeLink(file("jobs/job.hbl"), file("link")));
        for (const char* name : {"jobs/job.hbl", "JOB.hbl", "link"})
            QCOMPARE(codeOf(saveAs(*gui, str(name))), str("already_exists"));
        // Also when the own path leads there.
        QVERIFY(QFile::remove(file("job.hbl")) && makeLink(file("jobs/job.hbl"), file("job.hbl")));
        for (const char* name : {"jobs/job.hbl", "link"})
            QCOMPARE(codeOf(saveAs(*gui, str(name))), str("already_exists"));
        QCOMPARE(bytesOf(file("jobs/job.hbl")), "of somebody else");
    }

    // ---- Review of M1-52

    // Only the lock is gone when the project moves on. Its old path must not lead to it for ever.
    void lockIsRemovedBeforeAMove() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        auto gui = edited();
        QVERIFY(gui);
        const ProjectPath from = existing(str("job.hbl"));
        QVERIFY(QFile::remove(file("run/hobelcam/") + from.key() + str(".lock")));
        QCOMPARE(doneAt(saveAs(*gui, str("new.hbl"))), 2);
        auto next = start(from, Mode::Open);
        QVERIFY(next);
        QCOMPARE(doneAt(draw(*next)), 1);
    }

    // Those who have connected and wait to be let in come through the repair, or find it again.
    void joiningWhileItIsRepaired() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        qputenv("HOBEL_TEST_REGISTRATION", "50");
        auto gui = edited();
        QVERIFY(gui);
        const ProjectPath path = existing(str("job.hbl"));
        const auto number = pid_t(gui->process->processId());
        for (int round = 0; round < 5; ++round) {
            QCOMPARE(::kill(number, SIGSTOP), 0);
            std::vector<std::unique_ptr<HostFinder>> finders;
            QStringList instances;
            for (int i = 0; i < 6; ++i) {
                finders.push_back(std::make_unique<HostFinder>(Registry::open().value(), path,
                                                               Role::Mcp, Mode::Open, QString()));
                HostFinder* const finder = finders.back().get();
                connect(finder, &HostFinder::found, finder, [&instances, finder] {
                    instances.append(Peer(finder->take()).record.instance);
                });
                finder->start();
            }
            QTest::qWait(100); // connected, and nobody answers
            const bool isGone = QDir(file("run/hobelcam")).removeRecursively();
            QCOMPARE(::kill(number, SIGCONT), 0);
            QVERIFY(isGone);
            QTRY_COMPARE_WITH_TIMEOUT(instances.size(), 6, 20000);
            QCOMPARE(instances.count(gui->record.instance), 6);
        }
        QCOMPARE(doneAt(draw(*gui)), 3);
    }

    // Whatever is put there, the host leaves it alone, goes on, and is found once it is gone.
    void somethingElseIsTheRegistry_data() {
        QTest::addColumn<QString>("what");
        for (const char* what : {"nothing above", "link", "file", "open to all", "read only"})
            QTest::newRow(what) << str(what);
    }
    void somethingElseIsTheRegistry() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        QFETCH(QString, what);
        qputenv("HOBEL_TEST_REGISTRATION", "20");
        auto gui = edited();
        QVERIFY(gui && QDir(m_dir->path()).mkdir(str("theirs")));
        const ProjectPath path = existing(str("job.hbl"));
        const HostRecord record = Registry::open().value().find(path).value().value();
        const QString registry = file("run/hobelcam");
        QVERIFY(QFile::setPermissions(file("theirs"), kAll));
        write(file("theirs/") + path.key() + str(".json"), "of somebody else");
        write(file("theirs/") + path.key() + str(".lock"), "of somebody else");
        // Held meanwhile: it looks so often that it would put its own back in between.
        const auto number = pid_t(gui->process->processId());
        QCOMPARE(::kill(number, SIGSTOP), 0);
        // Not with write(): that ends this program if it fails, and the host would stay held.
        const auto putFile = [](const QString& at) {
            QFile there(at);
            const QByteArray text = "of somebody else";
            return there.open(QIODevice::WriteOnly) && there.write(text) == text.size();
        };
        bool isPut = QDir(registry).removeRecursively();
        if (what == u"nothing above")
            isPut = isPut && QDir(m_dir->path()).rmdir(str("run"));
        else if (what == u"link")
            isPut = isPut && makeLink(file("theirs"), registry);
        else if (what == u"file")
            isPut = isPut && putFile(registry);
        else
            isPut = isPut && QDir().mkdir(registry) &&
                    ::chmod(QFile::encodeName(registry).constData(),
                            what == u"read only" ? 0500 : 0777) == 0;
        QCOMPARE(::kill(number, SIGCONT), 0);
        QVERIFY(isPut);
        QTest::qWait(300);
        QCOMPARE(doneAt(draw(*gui)), 3);
        QCOMPARE(doneAt(save(*gui)), 3);
        QCOMPARE(bytesOf(file("theirs/") + path.key() + str(".json")), "of somebody else");
        QCOMPARE(files(file("theirs")).size(), 2);
        // Said once, and not at every look.
        const QString said = QString::fromUtf8(gui->process->readAllStandardError());
        QCOMPARE(said.count(str("cannot find this host")), 1);
        (void)::chmod(QFile::encodeName(registry).constData(), 0700);
        if (what == u"link" || what == u"file")
            QVERIFY(QFile::remove(registry));
        else if (what == u"nothing above")
            QVERIFY(QDir(m_dir->path()).mkdir(str("run")) &&
                    QFile::setPermissions(file("run"), kAll));
        else
            (void)QDir(registry).removeRecursively();
        std::unique_ptr<Peer> late;
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(registry + u'/' + path.key() + str(".json")),
                                 20000);
        QVERIFY((late = join(path)));
        QCOMPARE(late->record, record);
    }

    // The folder goes again and again while commands run and the project moves to and fro.
    void removedAllTheTime() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        qputenv("HOBEL_TEST_REGISTRATION", "1");
        auto gui = edited();
        QVERIFY(gui);
        const QString instance = gui->record.instance;
        std::int64_t revision = 2;
        for (int i = 0; i < 150; ++i) {
            const QDir registry(file("run/hobelcam"));
            if (i % 3 == 0)
                (void)QDir(registry).removeRecursively();
            else if (const QStringList all = registry.entryList(QDir::Files | QDir::System);
                     !all.isEmpty())
                (void)QFile::remove(registry.filePath(all[i % all.size()]));
            const auto id = gui->sendCommand("project.save-as",
                                             saveAsArgs(str(i % 2 ? "job.hbl" : "b.hbl"), true));
            if (i % 5 == 0)
                (void)QDir(registry).removeRecursively();
            const QJsonObject done = Peer::content(gui->reply(id));
            // The folder can be removed between any two steps, and then the save is refused.
            if (!codeOf(done).isEmpty())
                qInfo("%d: %s", i, qPrintable(codeOf(done)));
            QCOMPARE(doneAt(draw(*gui)), ++revision);
        }
        QCOMPARE(doneAt(saveAs(*gui, str("end.hbl"))), revision);
        const ProjectPath end = existing(str("end.hbl"));
        QTRY_COMPARE_WITH_TIMEOUT(files(file("run/hobelcam")).filter(end.key()).size(), 2, 20000);
        auto late = join(end);
        QVERIFY(late);
        QCOMPARE(late->record.instance, instance);
        // The other paths are free.
        for (const char* name : {"job.hbl", "b.hbl"}) {
            QCOMPARE(lockedCode(existing(str(name))), QString());
            QVERIFY(!Registry::open().value().find(existing(str(name))).value());
        }
        late.reset();
        const auto process = std::move(gui->process);
        gui.reset();
        QVERIFY(ends(*process));
        QCOMPARE(process->exitCode(), 0);
        QVERIFY(files(file("run/hobelcam")).filter(str("hc-")).isEmpty());
        QVERIFY(files(file("run/hobelcam")).filter(str(".json")).isEmpty());
    }

    // Two hosts of one path, and whichever ends first leaves the other one as it is.
    void twoHostsAndOneEnds_data() {
        QTest::addColumn<bool>("isFolder");
        QTest::addColumn<bool>("isSecond");
        for (const bool isFolder : {true, false})
            for (const bool isSecond : {true, false})
                QTest::addRow("%s, the %s one ends", isFolder ? "folder" : "lock",
                              isSecond ? "second" : "first")
                    << isFolder << isSecond;
    }
    void twoHostsAndOneEnds() {
#ifdef Q_OS_WIN
        QSKIP(
            "A test cannot have a registry of its own there, and must not touch that of the user.");
#endif
        QFETCH(bool, isFolder);
        QFETCH(bool, isSecond);
        {
            auto gui = edited();
            QVERIFY(gui && doneAt(save(*gui)) == 2);
        }
        const ProjectPath path = existing(str("job.hbl"));
        auto first = start(path, Mode::Open);
        QVERIFY(first);
        qputenv("HOBEL_TEST_REGISTRATION", "20");
        const QString registry = file("run/hobelcam");
        if (isFolder)
            QVERIFY(QDir(registry).removeRecursively());
        else // the record too, or it leads to the first one
            QVERIFY(QFile::remove(registry + u'/' + path.key() + str(".lock")) &&
                    QFile::remove(registry + u'/' + path.key() + str(".json")));
        auto second = start(path, Mode::Open);
        QVERIFY(second && second->record.instance != first->record.instance);
        auto& ending = isSecond ? second : first;
        auto& other = isSecond ? first : second;
        QCOMPARE(codeOf(ending->command("project.close")), QString());
        QVERIFY(ends(*ending->process));
        QCOMPARE(doneAt(draw(*other)), 1);
        QCOMPARE(doneAt(save(*other)), 1);
        if (!isSecond) {
            QCOMPARE(Registry::open().value().find(path).value(), std::optional(other->record));
            auto late = join(path);
            QVERIFY(late);
            QCOMPARE(late->record.instance, other->record.instance);
        }
    }
#endif

    // On Windows the same names behind two separators are a computer and a folder that it shares,
    // and not the project's place on the current drive.
    void sharedFolderIsNotTheDrive() {
#ifndef Q_OS_WIN
        QSKIP("Two separators are one here.");
#endif
        // A host is started in the root of the drive of the system. Here the drive of the project.
        const QString folder = QDir::currentPath();
        QVERIFY(QDir::setCurrent(QDir(m_dir->path()).absolutePath().first(3)));
        auto gui = edited();
        QVERIFY(QDir::setCurrent(folder));
        QVERIFY(gui);
        const QByteArray before = bytesOf(file("job.hbl"));
        const QString own = existing(str("job.hbl")).file();
        QVERIFY(own.sliced(1).startsWith(str(":/")));
        const QString shared = u'/' + own.sliced(2);
        const auto reply = gui->command("project.save-as", obj({{"path", shared}}));
        QVERIFY2(!codeOf(reply).isEmpty(), "saved on the drive and not where it was asked");
        QCOMPARE(bytesOf(file("job.hbl")), before);
    }

    // The other ways to write a root on Windows. %1 is the drive, without a separator.
    void rootsOfWindows_data() {
        QTest::addColumn<QString>("before");
        QTest::addColumn<bool>("isOwn");
        const auto row = [](const char* name, const char* before, bool isOwn) {
            QTest::newRow(name) << str(before) << isOwn;
        };
        row("shared", "//", false);
        row("shared, backslashes", R"(\\)", false);
        row("shared, mixed", R"(\/)", false);
        row("shared, up", "//no/../", false);
        row("shared, not shortened", "//?/UNC/", false);
        row("shared, not shortened, backslashes", R"(\\?\UNC\)", false);
        row("shared, device", "//./UNC/", false);
        row("another drive", "//?/Q:/", false);
        row("drive, not shortened", "//?/%1/", true);
        row("drive, not shortened, backslashes", R"(\\?\%1\)", true);
        row("drive, as it is", "%1/", true);
        // Which drive is current is known only to the host, so this names no place.
        row("current drive", "/", false);
    }
    void rootsOfWindows() {
#ifndef Q_OS_WIN
        QSKIP("There is one root here.");
#endif
        QFETCH(const QString, before);
        QFETCH(const bool, isOwn);
        const QString folder = QDir::currentPath();
        QVERIFY(QDir::setCurrent(QDir(m_dir->path()).absolutePath().first(3)));
        auto gui = edited();
        QVERIFY(QDir::setCurrent(folder));
        QVERIFY(gui);
        const QByteArray old = bytesOf(file("job.hbl"));
        const QString own = existing(str("job.hbl")).file();
        const QString root = before.contains(u'%') ? before.arg(own.first(2)) : before;
        QString path = root + own.sliced(3);
        if (!root.contains(u'/'))
            path.replace(u'/', u'\\');
        const auto reply = gui->command("project.save-as", obj({{"path", path}}));
        // Never a yes for something else, and what is said is true.
        const bool isSaved = codeOf(reply).isEmpty();
        QCOMPARE(bytesOf(file("job.hbl")) != old, isSaved);
        if (!isOwn)
            QVERIFY2(!isSaved, "saved on the drive and not where it was asked");
        else if (!isSaved)
            QCOMPARE(codeOf(reply), str("already_exists"));
        // The work is still there.
        QCOMPARE(codeOf(save(*gui)), QString());
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

    void tooLarge() {
        QFile f(file("job.hbl"));
        QVERIFY(f.open(QIODevice::WriteOnly) && f.resize((qint64(512) << 20) + 1));
        f.close();
        auto gui = connectTo(existing(str("job.hbl")), Role::Gui, Mode::Open, true);
        QVERIFY(gui);
        const QJsonObject refused = gui->command("project.open");
        QCOMPARE(codeOf(refused), str("limit"));
        QCOMPARE(refused.value(str("measured")), (qint64(512) << 20) + 1);
        QVERIFY(gui->isClosed() && ends(*gui->process));
    }

    // Entries of others go along, and the bytes are the same wherever they are written.
    void extensionsSurvive() {
        auto gui = editedLarge(1);
        QVERIFY(gui);
        QCOMPARE(doneAt(saveAs(*gui, str("a.hbl"))), 1);
        QCOMPARE(doneAt(saveAs(*gui, str("b.hbl"))), 1);
        QCOMPARE(bytesOf(file("a.hbl")), bytesOf(file("b.hbl")));
        const auto entries = io::readZip(bytesOf(file("b.hbl")), io::hblLimits()).entries;
        QCOMPARE(entries.back().name, str(kExtension));
        QCOMPARE(entries.back().bytes, QByteArray(1 << 20, 'x'));
        QCOMPARE(objectsIn(file("b.hbl")), 2);
    }
};

HOBEL_PARTS_TEST_MAIN(ReviewHostFiles)
#include "review_host_files.moc"
