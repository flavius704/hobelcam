// SPDX-License-Identifier: EUPL-1.2
// docs/protocol.md, "Saving" and "Disconnects and durability", with real files and hosts.
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "io/zip.h"
#include "proto/host_finder.h"
#include "support/links.h"
#include "support/peer.h"
#include "support/test_main.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <string>

#ifdef Q_OS_UNIX
#include <signal.h>
#include <sys/stat.h>
#endif

using namespace hobel;
using namespace hobel::proto;
using namespace hobel::test;

namespace {

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;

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

class HostFilesTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }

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
    static std::unique_ptr<Peer> start(const ProjectPath& path, Role role, Mode mode) {
        auto peer = connectTo(path, role, mode, true);
        if (!peer || !peer->hello.isOwner || peer->hello.isReady)
            return nullptr;
        // Every client is told after hello, also when nothing is loaded yet.
        if (peer->next("session.file") != told(path, QJsonValue()))
            return nullptr;
        const QJsonObject loaded =
            peer->command(mode == Mode::New ? "project.new" : "project.open");
        if (doneAt(loaded) != 0 || !codeOf(loaded).isEmpty())
            return nullptr;
        return peer;
    }
    std::unique_ptr<Peer> create(const char* name, Role role = Role::Gui) const {
        return start(ProjectPath::of(file(name), ProjectPath::For::New).value(), role, Mode::New);
    }
    std::unique_ptr<Peer> open(const char* name, Role role = Role::Gui) const {
        return start(existing(name), role, Mode::Open);
    }
    ProjectPath existing(const char* name) const {
        return ProjectPath::of(file(name), ProjectPath::For::Existing).value();
    }
    std::unique_ptr<Peer> join(const ProjectPath& path, Role role = Role::Mcp) const {
        FindTimes times;
        times.total = std::chrono::milliseconds(3000);
        return connectTo(path, role, Mode::Open, false, times);
    }

    static QJsonObject draw(Peer& peer) {
        return peer.command(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{10, 10}}, {"size", QJsonArray{50, 30}}}));
    }
    static QJsonObject save(Peer& peer, QJsonObject args = {}) {
        return peer.command("project.save", args);
    }
    QJsonObject saveAs(Peer& peer, const char* name, bool overwrite = false) const {
        return peer.command("project.save-as",
                            obj({{"path", file(name)}, {"overwrite", overwrite}}));
    }
    static QJsonObject saved(const QString& path, std::int64_t revision) {
        return obj({{"revision", revision},
                    {"created", QJsonArray()},
                    {"changed", QJsonArray()},
                    {"deleted", QJsonArray()},
                    {"value", obj({{"path", path}})}});
    }
    static QJsonObject told(const ProjectPath& path, const QJsonValue& revision) {
        return obj(
            {{"path", path.shared()}, {"shown", path.toPass()}, {"saved_revision", revision}});
    }
    static bool ends(Peer& owner) {
        return QTest::qWaitFor([&] { return owner.process->state() == QProcess::NotRunning; },
                               20000);
    }
    // Asks until somebody is there.
    std::unique_ptr<Peer> joinSoon(const ProjectPath& path) const {
        std::unique_ptr<Peer> peer;
        (void)QTest::qWaitFor([&] { return (peer = join(path)) != nullptr; }, 20000);
        return peer;
    }
    // Nothing of an unfinished save may stay behind.
    QStringList files() const {
        return QDir(m_dir->path()).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    }

    // job.hbl with one object and a page that needs a repair, and with this manifest if it is
    // not empty.
    bool prepare(const QByteArray& manifest) const {
        auto gui = create("job.hbl");
        if (!gui || doneAt(draw(*gui)) != 1 || doneAt(save(*gui)) != 1)
            return false;
        auto entries = io::readZip(bytesOf(file("job.hbl")), io::hblLimits()).entries;
        for (io::ZipEntry& entry : entries) {
            if (entry.name == QLatin1String(io::kManifestEntry) && !manifest.isEmpty())
                entry.bytes = manifest;
            if (entry.name == io::vectorsEntry(str("s1")))
                entry.bytes.replace("stroke-width=\"0.1\"", "stroke-width=\"1\"");
        }
        QFile f(file("job.hbl"));
        return f.open(QIODevice::WriteOnly) && !io::writeZip(f, entries) && f.flush();
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1");
        qputenv("HOBEL_TEST_REGISTRATION", "100");
    }

    // ---- New, save, open

    // Acceptance test 8 without the crashes.
    void firstSave() {
        auto gui = create("job.hbl");
        QVERIFY(gui);
        const ProjectPath path = ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value();
        QCOMPARE(gui->next("session.file"), told(path, QJsonValue()));
        QCOMPARE(files(), QStringList());
        QCOMPARE(gui->command("project.info").value(str("value"))[str("name")], str("job"));

        QCOMPARE(doneAt(draw(*gui)), 1);
        QCOMPARE(save(*gui, obj({{"path", path.shared()}})), saved(file("job.hbl"), 1));
        QCOMPARE(gui->next("session.file"), told(path, 1));
        QCOMPARE(files(), QStringList{str("job.hbl")});
        QCOMPARE(objectsIn(file("job.hbl")), 1);

        // Again, with an edit and without.
        QCOMPARE(doneAt(draw(*gui)), 2);
        QCOMPARE(save(*gui), saved(file("job.hbl"), 2));
        const QByteArray bytes = bytesOf(file("job.hbl"));
        QCOMPARE(save(*gui), saved(file("job.hbl"), 2));
        QCOMPARE(bytesOf(file("job.hbl")), bytes);

        QCOMPARE(gui->command("project.close").value(str("value")), QJsonObject());
        QCOMPARE(gui->next("session.closing"), obj({{"reason", "closed"}}));
        QVERIFY(gui->isClosed() && ends(*gui));
        QCOMPARE(gui->process->exitCode(), 0);

        // The same project in another host, and the same bytes from it.
        gui = open("job.hbl");
        QVERIFY(gui);
        QCOMPARE(gui->next("session.file"), told(path, 0));
        QCOMPARE(doneAt(save(*gui)), 0);
        QCOMPARE(bytesOf(file("job.hbl")), bytes);
        QCOMPARE(doneAt(draw(*gui)), 1);
        QCOMPARE(doneAt(save(*gui)), 1);
        QCOMPARE(objectsIn(file("job.hbl")), 3);
    }

    void firstSaveFindsAFile() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        QVERIFY(gui->next("session.file"));
        write(file("job.hbl"), "somebody was faster");
        QCOMPARE(codeOf(save(*gui)), str("already_exists"));
        QCOMPARE(bytesOf(file("job.hbl")), "somebody was faster");
        QVERIFY(!gui->has("session.file"));
        QCOMPARE(codeOf(gui->command("project.close")), str("unsaved_changes"));
        QCOMPARE(doneAt(save(*gui, obj({{"overwrite", true}}))), 1);
        QCOMPARE(objectsIn(file("job.hbl")), 1);
    }

    void sizeOfTheSheet() {
        auto gui = connectTo(ProjectPath::untitled(), Role::Gui, Mode::New, true);
        QVERIFY(gui);
        QCOMPARE(codeOf(gui->command("project.save")), str("no_project"));
        QCOMPARE(codeOf(gui->command("project.save-as", obj({{"path", file("a.hbl")}}))),
                 str("no_project"));
        QCOMPARE(doneAt(gui->command("project.new", obj({{"size", QJsonArray{600, 400}}}))), 0);
        QCOMPARE(saveAs(*gui, "a.hbl"), saved(file("a.hbl"), 0));
        const io::HblRead read =
            io::readHbl(io::readZip(bytesOf(file("a.hbl")), io::hblLimits()).entries, {});
        QVERIFY(!read.error);
        QCOMPARE(read.project.sheets.size(), std::size_t(1));
        QCOMPARE(read.project.sheets[0]->size.width, 600.0);
        QCOMPARE(read.project.sheets[0]->size.height, 400.0);
        QCOMPARE(read.project.name, str("Untitled"));
    }

    void doesNotOpen_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("code");
        QTest::newRow("empty") << QByteArray() << str("not_hbl");
        QTest::newRow("a picture") << QByteArray("\x89PNG\r\n\x1a\n") << str("not_hbl");
        QTest::newRow("cut") << QByteArray("PK\x03\x04 and then nothing") << str("damaged");
    }
    void doesNotOpen() {
        QFETCH(QByteArray, bytes);
        QFETCH(QString, code);
        write(file("job.hbl"), bytes);
        auto gui = connectTo(existing("job.hbl"), Role::Gui, Mode::Open, true);
        QVERIFY(gui);
        const QJsonObject refused = gui->command("project.open");
        QVERIFY2(codeOf(refused) == code, qPrintable(codeOf(refused)));
        QVERIFY(gui->isClosed() && ends(*gui));
        QCOMPARE(bytesOf(file("job.hbl")), bytes);
    }

    // Repairs are told but are no reason to ask about unsaved changes: the file still has
    // everything.
    void repairedFile() {
        QVERIFY(prepare({}));
        auto gui = connectTo(existing("job.hbl"), Role::Gui, Mode::Open, true);
        QVERIFY(gui);
        QCOMPARE(gui->next("session.file"), told(existing("job.hbl"), QJsonValue()));
        const QJsonObject value = gui->command("project.open").value(str("value")).toObject();
        QVERIFY(!value.contains(str("read_only")));
        const QJsonArray notes = value.value(str("notes")).toArray();
        QCOMPARE(notes.size(), 1);
        QJsonObject note = notes[0].toObject();
        QVERIFY(!note.take(str("message")).toString().isEmpty());
        QCOMPARE(note, obj({{"code", "repaired_page"},
                            {"entry", "sheets/s1/vectors.svg"},
                            {"objects", QJsonArray()},
                            {"total", 0},
                            {"repair", true}}));
        QCOMPARE(gui->next("session.file"), told(existing("job.hbl"), 0));
        const QByteArray before = bytesOf(file("job.hbl"));
        QCOMPARE(objectsIn(file("job.hbl")), -1);
        QCOMPARE(doneAt(save(*gui)), 0);
        QVERIFY(bytesOf(file("job.hbl")) != before);
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        QCOMPARE(codeOf(gui->command("project.close")), QString());
        QVERIFY(gui->isClosed() && ends(*gui));
    }

    // The repair needs a new manifest, and with the longer name of this program that one is
    // over its limit.
    void onlyForReading() {
        const QByteArray start =
            "{\"major\":1,\"minor\":0,\"writer\":\"x\",\"version\":\"1\",\"more\":\"";
        const QByteArray end = "\"}\n";
        const auto filling = (qsizetype(64) << 10) - start.size() - end.size();
        QVERIFY(prepare(start + QByteArray(filling, 'x') + end));
        const QByteArray bytes = bytesOf(file("job.hbl"));
        auto gui = connectTo(existing("job.hbl"), Role::Gui, Mode::Open, true);
        QVERIFY(gui);
        const QJsonObject opened = gui->command("project.open");
        QCOMPARE(doneAt(opened), 0);
        QVERIFY(!opened.value(str("value"))[str("read_only")].toString().isEmpty());
        // It can be looked at, but neither changed nor saved, here or elsewhere.
        QCOMPARE(codeOf(gui->command("project.info")), QString());
        QCOMPARE(codeOf(draw(*gui)), str("limit"));
        QCOMPARE(codeOf(save(*gui, obj({{"overwrite", true}}))), str("limit"));
        QCOMPARE(codeOf(saveAs(*gui, "copy.hbl")), str("limit"));
        QCOMPARE(codeOf(gui->command("project.close", obj({{"save", true}}))), str("limit"));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QCOMPARE(files(), QStringList{str("job.hbl")});
        QCOMPARE(bytesOf(file("job.hbl")), bytes);
        QVERIFY(join(existing("job.hbl")));
        // The host has to notice first that the other one left.
        QVERIFY(QTest::qWaitFor([&] {
            const QString code = codeOf(gui->command("project.close"));
            return code.isEmpty() || code != str("clients_attached");
        }));
        QVERIFY(gui->isClosed() && ends(*gui));
    }

    void vanishesBeforeItOpens() {
        write(file("job.hbl"), "x");
        auto gui = connectTo(existing("job.hbl"), Role::Gui, Mode::Open, true);
        QVERIFY(gui && QFile::remove(file("job.hbl")));
        QCOMPARE(codeOf(gui->command("project.open")), str("cannot_read"));
        QVERIFY(gui->isClosed() && ends(*gui));
    }

    // ---- Files that others change

    // Acceptance test 7 without the crash.
    void changedByOthers_data() {
        QTest::addColumn<QString>("reason");
        for (const char* reason : {"changed", "missing", "unreadable", "replaced by a link"})
            QTest::newRow(reason) << str(reason);
    }
    void changedByOthers() {
        QFETCH(QString, reason);
        if (reason == u"link" && !canMakeLinks())
            QSKIP("This user may not make links.");
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        QVERIFY(gui->next("session.file") && gui->next("session.file"));
        QVERIFY(doneAt(draw(*gui)) == 2);
        const QString path = file("job.hbl");
        const QByteArray before = bytesOf(path);
        if (reason == u"changed") {
            write(path, before + "x");
        } else if (reason == u"missing") {
            QVERIFY(QFile::remove(path));
        } else if (reason == u"unreadable") {
            if (!QFile::setPermissions(path, QFile::Permissions()) || bytesOf(path) == before)
                QSKIP("This account may read everything.");
        } else {
            QVERIFY(QFile::rename(path, file("other.hbl")) && makeLink(file("other.hbl"), path));
            reason = str("changed");
        }
        const QStringList there = files();
        const QByteArray theirs = bytesOf(path);
        const QJsonObject refused = save(*gui);
        QCOMPARE(codeOf(refused), str("file_changed"));
        QCOMPARE(refused.value(str("reason")), reason);
        QCOMPARE(files(), there);
        QCOMPARE(bytesOf(path), theirs);
        QVERIFY(!gui->has("session.file"));
        // Closing with save does not overwrite either, and the project goes on.
        QCOMPARE(codeOf(gui->command("project.close", obj({{"save", true}}))), str("file_changed"));
        QCOMPARE(bytesOf(path), theirs);
        QCOMPARE(gui->call("ping"), obj({{"revision", 2}}));

        if (QFileInfo(path).isSymLink()) {
            QCOMPARE(codeOf(save(*gui, obj({{"overwrite", true}}))), str("not_a_file"));
            QCOMPARE(bytesOf(file("other.hbl")), before);
            QVERIFY(QFile::remove(path));
        }
        if (reason == u"unreadable") {
            // It is protected from writing too, and that is not ours to change.
            QCOMPARE(codeOf(save(*gui, obj({{"overwrite", true}}))), str("write_failed"));
            QVERIFY(QFile::setPermissions(path, kAll));
        }
        QCOMPARE(doneAt(save(*gui, obj({{"overwrite", true}}))), 2);
        QCOMPARE(objectsIn(path), 2);
        // These bytes count from here on.
        QCOMPARE(doneAt(save(*gui)), 2);
    }

    void onlyTouched() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        const QByteArray bytes = bytesOf(file("job.hbl"));
        QVERIFY(QFile::remove(file("job.hbl")));
        write(file("job.hbl"), bytes);
        QFile touched(file("job.hbl"));
        QVERIFY(touched.open(QIODevice::ReadWrite));
        QVERIFY(touched.setFileTime(QDateTime::currentDateTimeUtc().addDays(-3),
                                    QFileDevice::FileModificationTime));
        touched.close();
        QCOMPARE(doneAt(draw(*gui)), 2);
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

    void cannotBeWritten_data() {
        QTest::addColumn<bool>("isGone");
        QTest::newRow("no permission") << false;
        QTest::newRow("no folder") << true;
    }
    void cannotBeWritten() {
        QFETCH(bool, isGone);
        QDir dir(m_dir->path());
        QVERIFY(dir.mkdir(str("jobs")));
        auto gui = create("jobs/job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        QVERIFY(doneAt(draw(*gui)) == 2);
        const QByteArray before = bytesOf(file("jobs/job.hbl"));
        if (isGone) {
            QVERIFY(dir.rename(str("jobs"), str("moved")));
        } else {
            QVERIFY(QFile::setPermissions(file("jobs"), QFile::ReadOwner | QFile::ExeOwner));
            if (QFile(file("jobs/x")).open(QIODevice::WriteOnly))
                QSKIP("This account may write everywhere.");
        }
        for (const bool overwrite : {false, true})
            QCOMPARE(codeOf(save(*gui, obj({{"overwrite", overwrite}}))), str("write_failed"));
        if (isGone)
            QVERIFY(dir.rename(str("moved"), str("jobs")));
        else
            QVERIFY(QFile::setPermissions(file("jobs"), kAll));
        QCOMPARE(bytesOf(file("jobs/job.hbl")), before);
        QCOMPARE(QDir(file("jobs")).entryList(QDir::Files | QDir::Hidden).size(), 1);
        QCOMPARE(doneAt(save(*gui)), 2);
        QCOMPARE(objectsIn(file("jobs/job.hbl")), 2);
    }

    // ---- Save as

    void untitled() {
        const ProjectPath none = ProjectPath::untitled();
        auto gui = start(none, Role::Gui, Mode::New);
        QVERIFY(gui);
        QCOMPARE(gui->next("session.file"), told(none, QJsonValue()));
        auto mcp = join(none);
        QVERIFY(mcp && mcp->next("session.file"));
        QCOMPARE(doneAt(draw(*gui)), 1);
        QCOMPARE(codeOf(save(*gui)), str("no_path"));
        QCOMPARE(codeOf(save(*gui, obj({{"path", none.shared()}}))), str("no_path"));
        QCOMPARE(codeOf(gui->command("project.close",
                                     obj({{"save", true}, {"disconnect", QJsonArray{2}}}))),
                 str("no_path"));

        QCOMPARE(saveAs(*gui, "job.hbl"), saved(file("job.hbl"), 1));
        const ProjectPath path = existing("job.hbl");
        QCOMPARE(gui->next("session.file"), told(path, 1));
        QCOMPARE(mcp->next("session.file"), told(path, 1));
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        // Everybody finds it there now, and nobody under the old name.
        auto cli = join(path, Role::Cli);
        QVERIFY(cli);
        QCOMPARE(cli->hello.revision, 1);
        QCOMPARE(cli->record.instance, gui->record.instance);
        QVERIFY(!Registry::open().value().find(none).value());
        QCOMPARE(doneAt(draw(*cli)), 2);
        QCOMPARE(doneAt(save(*cli, obj({{"path", path.shared()}}))), 2);
    }

    // To its own path it does what project.save does, whatever is there by now.
    void saveAsToOwnPath_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("as it was typed") << str("job.hbl");
        QTest::newRow("through a linked folder") << str("jobs/job.hbl");
#ifdef Q_OS_WIN
        QTest::newRow("through a junction") << str("same/job.hbl");
#endif
    }
    void saveAsToOwnPath() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QFETCH(QString, name);
        const std::string typed = name.toStdString();
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        QVERIFY(makeLink(m_dir->path(), file("jobs")));
#ifdef Q_OS_WIN
        QVERIFY(makeJunction(m_dir->path(), file("same")));
#endif
        const QString path = file("job.hbl");
        const QByteArray before = bytesOf(path);
        QVERIFY(QFile::rename(path, file("other.hbl")) && makeLink(file("other.hbl"), path));
        QVERIFY(doneAt(draw(*gui)) == 2);

        QCOMPARE(codeOf(save(*gui)), str("file_changed"));
        QCOMPARE(codeOf(saveAs(*gui, typed.c_str())), str("file_changed"));
        QCOMPARE(codeOf(save(*gui, obj({{"overwrite", true}}))), str("not_a_file"));
        QCOMPARE(codeOf(saveAs(*gui, typed.c_str(), true)), str("not_a_file"));
        QCOMPARE(bytesOf(file("other.hbl")), before);
        QVERIFY(QFileInfo(path).isSymLink());

        // Something else that is no file but can be replaced. Windows has no such thing.
        const auto pipe = [&] {
#ifdef Q_OS_UNIX
            return QFile::remove(path) && ::mkfifo(QFile::encodeName(path).constData(), 0600) == 0;
#else
            return QFile::remove(path);
#endif
        };
        QVERIFY(pipe());
        QCOMPARE(codeOf(save(*gui)), str("file_changed"));
        QCOMPARE(codeOf(saveAs(*gui, typed.c_str())), str("file_changed"));
        QCOMPARE(doneAt(save(*gui, obj({{"overwrite", true}}))), 2);
        QVERIFY(pipe());
        QCOMPARE(saveAs(*gui, typed.c_str(), true), saved(path, 2));
        QCOMPARE(objectsIn(path), 2);
        // It is still the same project at the same path.
        QCOMPARE(doneAt(save(*gui, obj({{"path", path}}))), 2);
        QVERIFY(QFile::remove(path));
        QCOMPARE(codeOf(saveAs(*gui, typed.c_str())), str("file_changed"));
        QCOMPARE(saveAs(*gui, typed.c_str(), true), saved(path, 2));
#ifdef Q_OS_WIN
        // A junction to the folder it is in: nobody should go through it while deleting.
        QVERIFY(QDir(m_dir->path()).rmdir(str("same")));
#endif
    }

    void saveAsElsewhere() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        const QByteArray first = bytesOf(file("job.hbl"));
        QVERIFY(gui->next("session.file") && gui->next("session.file"));
        QVERIFY(doneAt(draw(*gui)) == 2);

        QCOMPARE(codeOf(gui->command("project.save-as", obj({{"path", "copy.hbl"}}))),
                 str("invalid_path"));
#ifdef Q_OS_WIN
        // What these name depends on the drive that the host works on, or on the folder there.
        for (const char* path : {"/copy.hbl", R"(\copy.hbl)", "C:copy.hbl"})
            QCOMPARE(codeOf(gui->command("project.save-as", obj(
                                                                {{ "path",
                                                                   path }}))),
                     str("invalid_path"));
#endif
        QCOMPARE(codeOf(saveAs(*gui, "nowhere/copy.hbl")), str("not_found"));
        QCOMPARE(codeOf(saveAs(*gui, "run")), str("not_a_file"));
        write(file("copy.hbl"), "of somebody else");
        QCOMPARE(codeOf(saveAs(*gui, "copy.hbl")), str("already_exists"));
        QCOMPARE(bytesOf(file("copy.hbl")), "of somebody else");
        QVERIFY(!Registry::open().value().find(existing("copy.hbl")).value());
        QVERIFY(join(existing("job.hbl")));
        QVERIFY(!gui->has("session.file"));

        QCOMPARE(saveAs(*gui, "copy.hbl", true), saved(file("copy.hbl"), 2));
        QCOMPARE(gui->next("session.file"), told(existing("copy.hbl"), 2));
        QCOMPARE(bytesOf(file("job.hbl")), first);
        QCOMPARE(objectsIn(file("copy.hbl")), 2);
        // The old file is free for others, and a change of it does not matter here.
        auto other = open("job.hbl", Role::Mcp);
        QVERIFY(other);
        QVERIFY(other->record.instance != gui->record.instance);
        write(file("job.hbl"), "x");
        QCOMPARE(doneAt(draw(*gui)), 3);
        QCOMPARE(doneAt(save(*gui)), 3);
        // And back is refused while it is open.
        for (const bool overwrite : {false, true})
            QCOMPARE(codeOf(saveAs(*gui, "job.hbl", overwrite)), str("busy"));
        QCOMPARE(bytesOf(file("job.hbl")), "x");
        QVERIFY(join(existing("copy.hbl")));
    }

    // It is project.save then.
    void saveAsItself() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        QCOMPARE(saveAs(*gui, "job.hbl"), saved(file("job.hbl"), 1));
        QCOMPARE(doneAt(draw(*gui)), 2);
        if (canMakeLinks()) {
            QVERIFY(makeLink(file("job.hbl"), file("link.hbl")));
            QCOMPARE(saveAs(*gui, "link.hbl"), saved(file("job.hbl"), 2));
            QVERIFY(QFileInfo(file("link.hbl")).isSymLink());
        }
        write(file("job.hbl"), "x");
        QCOMPARE(codeOf(saveAs(*gui, "job.hbl")), str("file_changed"));
        QCOMPARE(doneAt(saveAs(*gui, "job.hbl", true)), 2);
        QCOMPARE(objectsIn(file("job.hbl")), 2);
    }

    // Acceptance test 9.
    void saveWithAnOldPath() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        const ProjectPath old = existing("job.hbl");
        auto mcp = join(old);
        QVERIFY(mcp);
        mcp->holdsBack = true;
        QCOMPARE(doneAt(saveAs(*gui, "copy.hbl")), 1);
        QCOMPARE(doneAt(draw(*gui)), 2);
        const QByteArray first = bytesOf(file("job.hbl"));
        const QByteArray second = bytesOf(file("copy.hbl"));
        const auto id = mcp->sendCommand("project.save", obj({{"path", old.shared()}}));
        mcp->holdsBack = false;
        const QJsonObject refused = Peer::content(mcp->reply(id));
        QCOMPARE(codeOf(refused), str("path_changed"));
        QCOMPARE(refused.value(str("path")), existing("copy.hbl").shared());
        QCOMPARE(bytesOf(file("job.hbl")), first);
        QCOMPARE(bytesOf(file("copy.hbl")), second);
        QCOMPARE(codeOf(gui->command(
                     "project.close",
                     obj({{"save", true}, {"path", old.shared()}, {"disconnect", QJsonArray{2}}}))),
                 str("path_changed"));
        QCOMPARE(doneAt(save(*mcp, obj({{"path", existing("copy.hbl").shared()}}))), 2);
    }

    void controlsOfASave() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        const auto with = [&](const char* name, const QJsonObject& controls) {
            return codeOf(gui->command(name, {}, controls));
        };
        for (const char* name : {"project.save", "project.close"}) {
            QCOMPARE(with(name, obj({{"dry_run", true}})), str("invalid_params"));
            QCOMPARE(with(name, obj({{"if_revision", 0}})), str("revision_conflict"));
        }
        QCOMPARE(files(), QStringList());
        QCOMPARE(gui->call("ping"), obj({{"revision", 1}}));
    }

    // ---- Closing

    // Acceptance test 10.
    void closeWithGuests() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        auto mcp = join(ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value());
        QVERIFY(mcp);
        QCOMPARE(gui->next("session.clients"), obj({{"clients", QJsonArray()}})); // its own
        const auto clients = gui->next("session.clients");
        QVERIFY(clients);
        const QJsonValue number = clients->value(str("clients"))[0][str("client")];
        const auto refusal = [&](const QJsonValue& command) {
            return obj(
                {{"unsaved", true},
                 {"clients",
                  QJsonArray{obj({{"client", number}, {"role", "mcp"}, {"command", command}})}}});
        };
        const auto close = [&](QJsonObject args) {
            QJsonObject refused = gui->command("project.close", args);
            for (const char* key : {"code", "hint", "revision"})
                refused.remove(str(key));
            return refused;
        };
        QCOMPARE(codeOf(mcp->command("project.close")), str("not_allowed"));
        QCOMPARE(codeOf(gui->command("project.close")), str("clients_attached"));
        QCOMPARE(close({}), refusal(QJsonValue()));

        const auto theirs = mcp->sendCommand("test.slow", obj({{"ms", 60000}}));
        QVERIFY(gui->next("activity.started"));
        QCOMPARE(close(obj({{"discard", true}})), refusal(str("test.slow")));
        // Its own waits behind that.
        const auto own = gui->sendCommand("test.slow", obj({{"ms", 60000}}));
        QCOMPARE(close({}), refusal(str("test.slow")));
        const QJsonArray them{number};
        QCOMPARE(codeOf(gui->command("project.close", obj({{"disconnect", them}}))),
                 str("unsaved_changes"));
        QCOMPARE(
            codeOf(gui->command("project.close",
                                obj({{"disconnect", them}, {"save", true}, {"discard", true}}))),
            str("invalid_params"));
        QVERIFY(!mcp->replies.contains(theirs) && !gui->replies.contains(own));

        const QJsonObject closed = gui->command(
            "project.close", obj({{"disconnect", QJsonArray{number, 77}}, {"discard", true}}));
        QCOMPARE(closed.value(str("value")), QJsonObject());
        QCOMPARE(codeOf(Peer::content(gui->reply(own))), str("cancelled"));
        QCOMPARE(codeOf(Peer::content(mcp->reply(theirs))), str("cancelled"));
        QCOMPARE(mcp->next("session.closing"), obj({{"reason", "closed"}}));
        QVERIFY(mcp->isClosed() && gui->isClosed() && ends(*gui));
        QCOMPARE(files(), QStringList());
    }

    void closeWithSaveWhileOthersEdit() {
        auto gui = create("job.hbl");
        QVERIFY(gui);
        auto mcp = join(ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value());
        QVERIFY(mcp);
        // Without pause: the next one before the reply is looked at.
        qsizetype done = 0;
        QString last;
        const auto edit = [&] {
            const QJsonObject drawn = draw(*mcp);
            last = codeOf(drawn);
            done += last.isEmpty() ? 1 : 0;
            return last.isEmpty();
        };
        for (int i = 0; i < 20; ++i)
            QVERIFY(edit());
        const auto id =
            gui->sendCommand("project.close", obj({{"save", true}, {"disconnect", QJsonArray{2}}}));
        while (edit())
            gui->pump();
        QVERIFY2(last == u"closing" || last == u"cancelled" || last == u"no_reply",
                 qPrintable(last));
        const QJsonObject closed = Peer::content(gui->reply(id));
        QCOMPARE(codeOf(closed), QString());
        QCOMPARE(doneAt(closed), done);
        QVERIFY(ends(*gui));
        QCOMPARE(objectsIn(file("job.hbl")), done);
    }

    // It can no longer be cancelled, so there is something to lose after all.
    void editCommitsDuringClose() {
        auto gui = create("job.hbl");
        QVERIFY(gui);
        const auto own = gui->sendCommand("test.deaf", obj({{"ms", 500}}));
        QTest::qWait(100);
        const auto id = gui->sendCommand("project.close");
        QTest::qWait(50);
        QCOMPARE(codeOf(draw(*gui)), str("closing"));
        const QJsonObject refused = Peer::content(gui->reply(id));
        const QString outcome = codeOf(Peer::content(gui->reply(own)));
        // Commands ask at least once, before they commit.
        if (outcome.isEmpty()) {
            QCOMPARE(codeOf(refused), str("unsaved_changes"));
            QCOMPARE(doneAt(draw(*gui)), 2);
        } else {
            QCOMPARE(outcome, str("cancelled"));
            QCOMPARE(codeOf(refused), QString());
            QVERIFY(ends(*gui));
        }
    }

    void closeBeforeLoading() {
        auto gui = connectTo(ProjectPath::untitled(), Role::Gui, Mode::New, true);
        QVERIFY(gui);
        QCOMPARE(codeOf(gui->command("project.close", obj({{"save", true}}))), QString());
        QVERIFY(gui->isClosed() && ends(*gui));
        QCOMPARE(gui->process->exitCode(), 0);
    }

    // Never saved by itself.
    void ownerIsLost() {
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        QVERIFY(doneAt(draw(*gui)) == 2);
        const auto process = std::move(gui->process);
        gui.reset();
        QVERIFY(QTest::qWaitFor([&] { return process->state() == QProcess::NotRunning; }, 20000));
        QCOMPARE(objectsIn(file("job.hbl")), 1);
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

#ifdef Q_OS_UNIX // On Windows nobody can remove the folder while a host has it open.
    // ---- Somebody cleans up what others find the host by

    void registryIsRemoved_data() {
        QTest::addColumn<QString>("what");
        QTest::newRow("the folder") << QString();
        QTest::newRow("all files") << str("*");
        QTest::newRow("the socket") << str("hc-*");
        QTest::newRow("the record") << str("*.json");
        QTest::newRow("the lock") << str("*.lock");
    }
    void registryIsRemoved() {
        QFETCH(QString, what);
        auto gui = create("job.hbl");
        QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
        const ProjectPath path = existing("job.hbl");
        auto early = join(path);
        QVERIFY(early);
        // Again after the repair, which must leave everything as it was.
        for (int i = 1; i <= 2; ++i) {
            QDir registry(file("run/hobelcam"));
            if (what.isEmpty())
                QVERIFY(registry.removeRecursively());
            for (const QString& name : registry.entryList({what}, QDir::Files | QDir::System))
                QVERIFY(registry.remove(name));
            QVERIFY(QTest::qWaitFor(
                [&] {
                    return registry
                               .entryList({str("*.json"), str("*.lock"), str("hc-*")},
                                          QDir::Files | QDir::System)
                               .size() == 3;
                },
                20000));
            auto late = joinSoon(path);
            QVERIFY(late);
            QCOMPARE(late->record.instance, gui->record.instance);
            const auto lock = PathLock::take(Registry::open().value(), path);
            QVERIFY(!lock);
            QCOMPARE(lock.error().code, str("busy"));
            // Those who were there before have noticed nothing.
            QCOMPARE(doneAt(draw(*late)), 3 * i - 1);
            QCOMPARE(doneAt(draw(*early)), 3 * i);
            QCOMPARE(doneAt(draw(*gui)), 3 * i + 1);
        }
        QCOMPARE(doneAt(save(*gui)), 7);
        QCOMPARE(objectsIn(file("job.hbl")), 7);
        early.reset();
        QVERIFY(QTest::qWaitFor(
            [&] { return codeOf(gui->command("project.close")) != str("clients_attached"); },
            20000));
        QVERIFY(ends(*gui));
        QVERIFY(!Registry::open().value().find(path).value());
        QVERIFY(PathLock::take(Registry::open().value(), path));
    }

    // Save-as registers in the new folder by itself, but the socket went with the old one.
    void joinAfterSaveAsInANewFolder() {
        auto gui = start(ProjectPath::untitled(), Role::Gui, Mode::New);
        QVERIFY(gui && doneAt(draw(*gui)) == 1);
        QVERIFY(QDir(file("run/hobelcam")).removeRecursively());
        QCOMPARE(doneAt(saveAs(*gui, "job.hbl")), 1);
        const auto late = joinSoon(existing("job.hbl"));
        QVERIFY(late);
        QCOMPARE(late->record.instance, gui->record.instance);
        QCOMPARE(doneAt(draw(*late)), 2);
    }

    // While the first host stands still, a second one takes the path. The first leaves it alone,
    // and is found again when the second has ended.
    void anotherHostWasFaster() {
        {
            auto gui = create("job.hbl");
            QVERIFY(gui && doneAt(draw(*gui)) == 1 && doneAt(save(*gui)) == 1);
            QCOMPARE(codeOf(gui->command("project.close")), QString());
            QVERIFY(ends(*gui));
        }
        auto first = open("job.hbl");
        QVERIFY(first);
        const ProjectPath path = existing("job.hbl");
        const auto number = pid_t(first->process->processId());
        QCOMPARE(::kill(number, SIGSTOP), 0);
        const bool isGone = QDir(file("run/hobelcam")).removeRecursively();
        auto second = open("job.hbl");
        QCOMPARE(::kill(number, SIGCONT), 0);
        QVERIFY(isGone && second);
        QVERIFY(second->record.instance != first->record.instance);
        QTest::qWait(1000); // ten looks of both
        QCOMPARE(Registry::open().value().find(path).value(), std::optional(second->record));
        QCOMPARE(doneAt(draw(*second)), 1);
        QCOMPARE(doneAt(save(*second)), 1);
        QCOMPARE(codeOf(second->command("project.close")), QString());
        QVERIFY(ends(*second));
        const auto late = joinSoon(path);
        QVERIFY(late);
        QCOMPARE(late->record.instance, first->record.instance);
        QCOMPARE(codeOf(save(*first)), str("file_changed"));
    }
#endif
};

HOBEL_TEST_MAIN(HostFilesTest)
#include "tst_host_files.moc"
