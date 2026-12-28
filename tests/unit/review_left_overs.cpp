// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-77. What a crash left of a journal that was being written anew
// goes with the next save or discard, and an old journal goes on if the new one cannot take its
// place. Here nothing that was accepted may be lost by either, whatever call is the last one before
// a crash or is refused, and with another program at the same files. Linux only, as it stands in
// front of functions of the C library.
#include "doc/commands.h"
#include "doc/session.h"
#include "hobel/journal.h"
#include "io/record_file.h"
#include "io/staged_file.h"
#include "support/test_main.h"
#include "unit/doc_samples.h"

#include <QCborMap>
#include <QCborValue>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

using namespace hobel;
using namespace hobel::doc;
using host::Journal;
using host::JournalFolder;
using host::SavedFile;
using io::FileRecord;
using io::RecordFile;
using proto::ProjectPath;

namespace {

// ---- In front of the C library

using Files = std::map<QString, QByteArray>;

struct Watched {
    std::recursive_mutex mutex; // the journal waits for the disk in another thread
    QByteArray folder;          // nothing is watched while it is empty
    std::function<bool(const QByteArray& call, int count)> refuses;
    bool isTaking = false; // the files before each call
    std::vector<std::pair<QByteArray, Files>> states;
    std::vector<QByteArray> calls;
};
Watched& watched() {
    static Watched all;
    return all;
}

Files filesIn(const QString& folder) {
    Files files;
    for (const QString& name : QDir(folder).entryList(QDir::Files | QDir::Hidden)) {
        QFile f(folder + u'/' + name);
        if (f.open(QIODevice::ReadOnly))
            files[name] = f.readAll();
    }
    return files;
}

bool isRefused(const char* call, const QByteArray& path) {
    Watched& w = watched();
    if (w.folder.isEmpty() || !path.startsWith(w.folder))
        return false;
    const QByteArray name = QByteArray(call) + ' ' + path.mid(path.lastIndexOf('/') + 1).right(12);
    w.calls.push_back(name);
    if (w.isTaking)
        w.states.emplace_back(name, filesIn(QString::fromUtf8(w.folder)));
    return w.refuses && w.refuses(name, int(w.calls.size()));
}
QByteArray pathOf(int file) {
    struct stat info{};
    if (fstat(file, &info) != 0 || !(S_ISREG(info.st_mode) || S_ISDIR(info.st_mode)))
        return {};
    char link[64];
    char path[4096];
    (void)std::snprintf(link, sizeof link, "/proc/self/fd/%d", file);
    const ssize_t length = readlink(link, path, sizeof path);
    return {path, length > 0 ? qsizetype(length) : 0};
}
int refuse(int why) {
    errno = why;
    return -1;
}

} // namespace

extern "C" {

ssize_t write(int file, const void* data, size_t size) {
    if (!watched().folder.isEmpty()) {
        const std::lock_guard guard(watched().mutex);
        if (isRefused("write", pathOf(file)))
            return refuse(ENOSPC);
    }
    return syscall(SYS_write, file, data, size);
}
int fsync(int file) {
    {
        const std::lock_guard guard(watched().mutex);
        if (isRefused("fsync", pathOf(file)))
            return refuse(EIO);
    }
    return int(syscall(SYS_fsync, file));
}
int ftruncate64(int file, off64_t size) noexcept {
    const std::lock_guard guard(watched().mutex);
    if (isRefused("ftruncate", pathOf(file)))
        return refuse(EIO);
    return int(syscall(SYS_ftruncate, file, size));
}
int rename(const char* from, const char* to) noexcept {
    const std::lock_guard guard(watched().mutex);
    if (isRefused("rename", from))
        return refuse(EACCES);
    return int(syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 0));
}
int unlink(const char* path) noexcept {
    const std::lock_guard guard(watched().mutex);
    if (isRefused("unlink", path))
        return refuse(EACCES);
    return int(syscall(SYS_unlinkat, AT_FDCWD, path, 0));
}

} // extern "C"

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        qFatal("cannot read");
    return f.readAll();
}

void write(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        qFatal("cannot write");
}

Command edit(const char* name, std::vector<Field> arguments,
             std::function<void(Project&, const Arguments&)> run) {
    Command c;
    c.name = str(name);
    c.summary = str("For the tests.");
    c.effect = Command::Effect::Modifies;
    c.arguments = std::move(arguments);
    c.run = [run = std::move(run)](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
        run(ctx.project(), a);
        return QJsonObject();
    };
    return c;
}

Registry commands() {
    Registry r;
    if (!addStructureCommands(r) ||
        !r.add(edit("test.random", {Field::integer("seed", "Decides all.").from(0).require()},
                    [](Project& project, const Arguments& a) {
                        std::mt19937 random(static_cast<unsigned>(a.integer("seed")));
                        while (!test::randomEdit(project, random)) {
                        }
                    })) ||
        !r.add(edit("test.name", {Field::integer("size", "Letters.").from(0).require()},
                    [](Project& project, const Arguments& a) {
                        // Nothing that could be written in short.
                        std::minstd_rand random(static_cast<unsigned>(project.name.size() + 1));
                        QString name(a.integer("size"), u'a');
                        for (QChar& letter : name)
                            letter = QChar(char16_t(u'0' + random() % 64));
                        project.name = name;
                    })))
        qFatal("no commands");
    return r;
}

// A project that is open, as the host has it.
class Open : public RunWatch {
public:
    Open(const Registry& registry, const JournalFolder& folder, const SavedFile& file)
        : session(std::make_unique<Session>(registry, test::emptyProject())),
          journal(std::make_unique<Journal>(folder, file)) {}
    explicit Open(Journal::Found found)
        : session(std::move(found.session)), journal(std::move(found.journal)) {}

    // The code of the refusal, or nothing.
    QString run(const char* name, const QJsonObject& args = {}) {
        journal->begin(str(name), args);
        const auto reply = session->run(str(name), args, Author::Gui, 1, this);
        journal->ended();
        return reply ? QString() : reply.error().code;
    }
    QString random(int seed) { return run("test.random", {{str("seed"), seed}}); }

    bool isCancelled() const override { return false; }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
    std::optional<Error> record(const Commit& commit) override {
        return journal->commit(commit, session->history());
    }

    std::unique_ptr<Session> session;
    std::unique_ptr<Journal> journal;
};

bool sameApartFromCounters(const Project& a, Project b) {
    b.next = a.next;
    return sameContent(a, b);
}

// Ids that were given out stay given out, so older versions may have newer counters.
bool same(const History& a, const History& b) {
    if (a.steps != b.steps || a.cursor != b.cursor || a.revision != b.revision ||
        a.versions.size() != b.versions.size() ||
        a.versions[a.cursor]->next != b.versions[b.cursor]->next)
        return false;
    for (std::size_t i = 0; i < a.versions.size(); ++i)
        if (!sameApartFromCounters(*a.versions[i], *b.versions[i]))
            return false;
    return historyProblems(b).isEmpty();
}

} // namespace

class LeftOvers : public QObject {
    Q_OBJECT

    const Registry m_registry = commands();
    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    QString records() const { return file("state/hobelcam/recovery"); }
    JournalFolder folder() const { return JournalFolder(records()); }
    ProjectPath path(const char* name) const {
        return ProjectPath::of(file(name), QFileInfo::exists(file(name))
                                               ? ProjectPath::For::Existing
                                               : ProjectPath::For::New)
            .value();
    }
    QString journalOf(const char* name) const { return folder().file(path(name).key()); }
    QString freshOf(const char* name) const { return journalOf(name) + str(".new"); }
    Result<std::optional<Journal::Found>> find(const char* name) const {
        return Journal::find(folder(), path(name), m_registry);
    }
    // Nothing if it cannot be recovered.
    std::optional<History> historyIn(const char* name) const {
        const auto found = find(name);
        return found && found.value() ? std::optional(found.value()->session->history())
                                      : std::nullopt;
    }

    void restore(const Files& files) const {
        QDir(records()).removeRecursively();
        QDir().mkpath(records());
        QFile::setPermissions(records(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        for (const auto& [name, bytes] : files)
            write(records() + u'/' + name, bytes);
    }
    void watch(std::function<bool(const QByteArray&, int)> refuses, bool isTaking = false) const {
        const std::lock_guard guard(watched().mutex);
        watched().refuses = std::move(refuses);
        watched().isTaking = isTaking;
        watched().states.clear();
        watched().calls.clear();
        watched().folder = records().toUtf8();
    }
    // The number of calls since watch().
    static int rest() {
        const std::lock_guard guard(watched().mutex);
        watched().folder.clear();
        return int(watched().calls.size());
    }

    std::unique_ptr<Open> edited() {
        m_dir = std::make_unique<QTemporaryDir>();
        write(file("a.hbl"), "old");
        auto open = std::make_unique<Open>(
            m_registry, folder(),
            SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
        for (int seed = 1; seed < 5; ++seed)
            if (!open->random(seed).isEmpty())
                qFatal("refused");
        return open;
    }
    // Its journal is not trusted any more, so that the next command writes it anew.
    std::unique_ptr<Open> withDiskError() {
        auto open = edited();
        watch([](const QByteArray& call, int) { return call.startsWith("fsync"); });
        open->journal->saving({path("a.hbl"), io::contentHash("new"), std::int64_t(4)});
        rest();
        open->journal->notSaved();
        return open;
    }
    // The next command writes the journal anew, only because most of it is of no use.
    std::unique_ptr<Open> wasteful() {
        auto open = edited();
        for (int i = 0; i < 33; ++i) // each takes a bit more than 1 MiB, and 32 are allowed
            if ((i > 0 && !open->run("project.undo").isEmpty()) ||
                !open->run("test.name", {{str("size"), 1 << 20}}).isEmpty())
                qFatal("refused");
        return open;
    }
    // What is on the disk when a journal has been written anew and not taken its place yet. The
    // edit that asked for it goes through.
    Files justBeforeTheExchange(Open& open) const {
        watch({}, true);
        if (!open.random(50).isEmpty())
            qFatal("refused");
        rest();
        const auto states = std::move(watched().states);
        const auto last = std::ranges::find_if(
            states, [](const auto& state) { return state.first.startsWith("rename"); });
        return last != states.end() ? last->second : Files{};
    }
    void checkIsKept(const QString& fresh, const QByteArray& before, bool expected) const {
        QVERIFY(!QFileInfo::exists(fresh));
        bool isKept = false;
        for (const QFileInfo& each : QDir(records()).entryInfoList(QDir::Files)) {
            QFile::setPermissions(each.filePath(), QFile::ReadOwner | QFile::WriteOwner);
            isKept = isKept || bytesOf(each.filePath()) == before;
        }
        QCOMPARE(isKept, expected);
    }
    // The same records up to the mark that says that it is whole, or up to that mark with damage in
    // it, or all of them in a format that no version knows yet.
    static void copyWithFault(const QString& name, const QString& fault) {
        const bool isCutOff = fault == u"cut off";
        const bool isHeaderDamaged = fault == u"damaged header";
        const bool isMarkDamaged = fault == u"damaged mark" || isHeaderDamaged;
        constexpr quint32 start = 1;
        constexpr quint32 ready = 4;
        std::vector<io::FileRecord> records;
        {
            auto from = io::RecordFile::open(name);
            io::FileRecord record;
            while (std::get<0>(from)->read(record) == io::RecordFile::Read::Record)
                records.push_back(record);
        }
        QFile::remove(name);
        auto to = io::RecordFile::create(name);
        qsizetype last = 0;
        for (io::FileRecord& record : records) {
            if (isCutOff && record.kind == ready)
                break;
            if (fault == u"other version" && record.kind == start) {
                QCborMap map = QCborValue::fromCbor(record.bytes).toMap();
                map[str("format")] = 99;
                record.bytes = map.toCborValue().toCbor();
            }
            if (std::get<0>(to)->append(record.kind, record.bytes))
                qFatal("cannot be written");
            last = record.bytes.size();
            if (isMarkDamaged && record.kind == ready)
                break;
        }
        std::get<0>(to).reset();
        if (isMarkDamaged) {
            QByteArray bytes = bytesOf(name);
            const qsizetype at = bytes.size() - (isHeaderDamaged ? 24 + last : 8);
            write(name, bytes.replace(at, 8, QByteArray(8, '\0')));
        }
    }
    static bool isAnew(const std::vector<QByteArray>& calls) {
        return std::ranges::any_of(calls,
                                   [](const QByteArray& call) { return call.endsWith(".new"); });
    }

private slots:
    void cleanup() { rest(); }

    // Whatever is deleted later: as long as the old journal can be read, there is nothing in the
    // new one that is not in it, and without an old one there is nothing unsaved in the new one.
    void nothingMoreInTheNewOne() {
        const auto look = [&](Open& open, const char* what) {
            watch({}, true);
            QCOMPARE(open.random(50), QString());
            rest();
            const auto states = std::move(watched().states);
            int whole = 0;
            for (std::size_t i = 0; i < states.size(); ++i) {
                restore(states[i].second);
                const QByteArray note = what + QByteArray::number(i) + ' ' + states[i].first;
                const auto old = historyIn("a.hbl");
                QVERIFY2(!QFileInfo::exists(journalOf("a.hbl") + str(".damaged-1")), note);
                restore(states[i].second); // finding the old one may clear the new one away
                if (!QFileInfo::exists(freshOf("a.hbl")))
                    continue;
                QFile::remove(journalOf("a.hbl"));
                QVERIFY(QFile::rename(freshOf("a.hbl"), journalOf("a.hbl")));
                const auto fresh = find("a.hbl");
                if (!fresh || !fresh.value())
                    continue;
                ++whole;
                QVERIFY2(old ? same(*old, fresh.value()->session->history())
                             : !fresh.value()->hasUnsaved(),
                         note);
            }
            QVERIFY2(whole > 0, what);
        };
        auto open = withDiskError();
        look(*open, "after a disk error ");
        if (QTest::currentTestFailed())
            return;
        m_dir = std::make_unique<QTemporaryDir>();
        write(file("a.hbl"), "old");
        open = std::make_unique<Open>(
            m_registry, folder(),
            SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
        look(*open, "first ");
        if (QTest::currentTestFailed())
            return;
        // Saved, and the journal could not be removed.
        open = edited();
        watch([](const QByteArray& call, int) {
            return call.startsWith("unlink") || call.startsWith("write");
        });
        open->journal->saving({path("a.hbl"), io::contentHash("new"), std::int64_t(4)});
        write(file("a.hbl"), "new");
        open->journal->saved();
        rest();
        QVERIFY(QFileInfo::exists(journalOf("a.hbl")));
        look(*open, "saved with the old one there ");
    }

    // The disk has reported an error for the old journal, and the program ends just before the
    // new one takes its place. Whatever the disk has made of the old one, the new one has
    // everything, and that is what comes back.
    void onlyTheNewOneIsWhole_data() {
        QTest::addColumn<bool>("isCut");
        QTest::addColumn<bool>("isNewWhole");
        QTest::newRow("damaged") << false << true;
        QTest::newRow("cut off") << true << true;
        QTest::newRow("both damaged") << false << false;
    }
    void onlyTheNewOneIsWhole() {
        QFETCH(const bool, isCut);
        QFETCH(const bool, isNewWhole);
        const auto open = withDiskError();
        const History before = open->session->history();
        const Files files = justBeforeTheExchange(*open);
        const QString old = QFileInfo(journalOf("a.hbl")).fileName();
        const QString fresh = old + str(".new");
        QVERIFY(files.contains(fresh));
        const qsizetype size = files.at(old).size();
        const auto isKept = [&](const QByteArray& bytes) {
            return std::ranges::any_of(filesIn(records()),
                                       [&](const auto& kept) { return kept.second == bytes; });
        };
        int isShorter = 0;
        for (qsizetype at = size / 30; at < size; at += size / 30 + 1) {
            const QByteArray note = QByteArray::number(at);
            Files now = files;
            if (isCut)
                now[old].truncate(at);
            else
                now[old].replace(at, 40, QByteArray(40, '\0'));
            if (!isNewWhole)
                now[fresh].replace(now[fresh].size() / 2, 40, QByteArray(40, '\0'));
            const Files both = now;
            now.erase(fresh);
            restore(now);
            const auto alone = historyIn("a.hbl");
            restore(both);
            if (!isNewWhole) {
                if (alone)
                    continue; // the damage is after the last whole record
                // As the host does it.
                const auto found = find("a.hbl");
                QVERIFY2(!found && found.error().code == str("damaged"), note);
                QVERIFY2(Journal::setAside(folder(), path("a.hbl")), note);
                QVERIFY2(!Journal::makeWay(folder(), path("a.hbl"), m_registry), note);
                Journal closed(folder(),
                               {path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
                closed.remove();
                QVERIFY2(isKept(both.at(old)) && isKept(both.at(fresh)), note);
                ++isShorter;
                continue;
            }
            const auto glance = Journal::glance(journalOf("a.hbl"));
            QVERIFY2(glance && glance->state == Journal::Glance::State::Unsaved, note);
            const auto refused = Journal::makeWay(folder(), path("a.hbl"), m_registry);
            QVERIFY2(refused && refused->code == str("recovery_required"), note);
            const auto back = historyIn("a.hbl");
            QVERIFY2(back && same(before, *back), note);
            if (alone && alone->revision == before.revision)
                continue;
            ++isShorter;
            QVERIFY2(!QFileInfo::exists(freshOf("a.hbl")), note);
            QVERIFY2(isKept(both.at(old)) || alone, note); // it may have been cut to whole records
            QVERIFY2(QFileInfo::exists(journalOf("a.hbl") + str(".damaged-1")), note);
        }
        QVERIFY(isShorter > 5);
    }

    // It is stopped between the two renames, too.
    void theOldOneIsGone() {
        const auto open = withDiskError();
        const History before = open->session->history();
        Files files = justBeforeTheExchange(*open);
        files.erase(QFileInfo(journalOf("a.hbl")).fileName());
        restore(files);
        QCOMPARE(folder().files(), QStringList{journalOf("a.hbl")}); // it is offered
        const auto glance = Journal::glance(journalOf("a.hbl"));
        QVERIFY(glance && glance->state == Journal::Glance::State::Unsaved);
        QCOMPARE(glance->file, freshOf("a.hbl"));
        const auto refused = Journal::makeWay(folder(), path("a.hbl"), m_registry);
        QVERIFY(refused && refused->code == str("recovery_required"));
        const auto back = historyIn("a.hbl");
        QVERIFY(back && same(before, *back));
        QVERIFY(QFileInfo::exists(journalOf("a.hbl")));
    }

    // An older program left a new one there, and went on in the old one.
    void theOldOneWentOn() {
        const auto open = withDiskError();
        const QByteArray fresh =
            justBeforeTheExchange(*open).at(QFileInfo(freshOf("a.hbl")).fileName());
        for (int seed = 60; seed < 64; ++seed)
            QCOMPARE(open->random(seed), QString());
        const History last = open->session->history();
        open->journal.reset();
        write(freshOf("a.hbl"), fresh);
        const auto back = historyIn("a.hbl");
        QVERIFY(back && same(last, *back));
    }

    // One call is refused while a journal that is good is written anew. The command is accepted
    // all the same, and is in whatever file is there.
    void goesOnInTheOldOne() {
        int inTheOld = 0;
        for (int at = 1;; ++at) {
            auto open = wasteful();
            // Only the flusher's calls are at another place each time.
            watch([at, n = 0](const QByteArray& call, int) mutable {
                return !call.startsWith("fsync") && ++n == at;
            });
            const QString code = open->random(60);
            rest();
            const auto calls = watched().calls;
            QVERIFY(isAnew(calls));
            const auto counted = std::ranges::count_if(
                calls, [](const QByteArray& call) { return !call.startsWith("fsync"); });
            const QByteArray note = QByteArray::number(at) + ' ' + code.toUtf8();
            inTheOld += QFileInfo(journalOf("a.hbl")).size() > 32 << 20;
            const History now = open->session->history();
            const Files files = filesIn(records());
            QVERIFY2(open->random(61) == QString(), note);
            QVERIFY2(open->run("project.undo") == QString(), note);
            const History last = open->session->history();
            open->journal.reset();
            auto there = historyIn("a.hbl");
            QVERIFY2(there && same(last, *there), note);
            restore(files);
            there = historyIn("a.hbl");
            QVERIFY2(there && same(now, *there), note);
            if (counted < at)
                break;
        }
        qInfo("%d runs went on in the old one", inTheOld);
        QVERIFY(inTheOld > 3);
    }

    // The same, and nothing works from that call on. That is a crash there too.
    void crashWhileGoodOne() {
        for (int at = 1;; ++at) {
            auto open = wasteful();
            const History before = open->session->history();
            watch([at, n = 0](const QByteArray& call, int) mutable {
                n += !call.startsWith("fsync");
                return n >= at;
            });
            const QString code = open->random(60);
            const bool isReached = rest() >= at;
            const auto there = [&] {
                open->journal.reset();
                return historyIn("a.hbl");
            }();
            const QByteArray note = QByteArray::number(at) + ' ' + code.toUtf8();
            QVERIFY2(there && same(code.isEmpty() ? open->session->history() : before, *there),
                     note);
            if (code.isEmpty() || !isReached)
                break;
        }
    }

    // The old journal goes on after a refusal. But the disk has reported an error for it when it
    // was closed, so what is in it may not be on the disk, and it is to be written anew.
    void errorWhileClosing() {
        std::unique_ptr<Open> open;
        bool isTold = false;
        // It is not told if all was on the disk before it was closed.
        for (int i = 0; i < 10 && !isTold; ++i) {
            open = wasteful();
            isTold = false;
            watch([&isTold, isWritten = false](const QByteArray& call, int) mutable {
                isWritten = isWritten || call == "fsync .journal.new";
                const bool isOld = call.startsWith("fsync") && call.endsWith(".journal");
                isTold = isTold || (isWritten && isOld);
                return call.startsWith("rename") || (isWritten && isOld);
            });
            static_cast<void>(open->random(60));
            rest();
            QVERIFY(isAnew(watched().calls));
        }
        QVERIFY(isTold);
        watch({});
        QCOMPARE(open->random(61), QString());
        rest();
        QVERIFY2(isAnew(watched().calls), "goes on in a file that the disk reported an error for");
    }

    // Another program has the new one. It is left alone, and the own journal goes all the same.
    void anotherProgramWritesIt() {
        for (const bool isSaved : {true, false}) {
            auto open = edited();
            auto other = RecordFile::create(freshOf("a.hbl"));
            QVERIFY(!std::get<0>(other)->append(1, "theirs"));
            const QByteArray theirs = bytesOf(freshOf("a.hbl"));
            if (isSaved) {
                open->journal->saving({path("a.hbl"), io::contentHash("new"), std::int64_t(4)});
                write(file("a.hbl"), "new");
                open->journal->saved();
                const auto found = find("a.hbl");
                QVERIFY(!found); // it is held by the program itself
            } else {
                open->journal->remove();
                QVERIFY(!QFileInfo::exists(journalOf("a.hbl")));
            }
            QCOMPARE(bytesOf(freshOf("a.hbl")), theirs);
            open->journal.reset();
            const auto found = find("a.hbl");
            QVERIFY(found && (!found.value() || !found.value()->hasUnsaved()));
        }
    }

    // Saved, or saved elsewhere, with a left one there: a crash before any call, and any call
    // refused. All that was accepted is in the file or in a journal that says so.
    void endsAtAnyCall() {
        for (const char* target : {"a.hbl", "b.hbl"}) {
            for (int at = 0;; ++at) {
                auto open = edited();
                write(freshOf("a.hbl"), bytesOf(journalOf("a.hbl")));
                const History all = open->session->history();
                const SavedFile next{path(target), io::contentHash("new"), all.revision};
                open->journal->saving(next);
                write(file(target), "new");
                watch([at](const QByteArray&, int count) { return count == at; }, at == 0);
                open->journal->saved();
                const int count = rest();
                const auto states = std::move(watched().states);
                const QByteArray note = QByteArray(target) + ' ' + QByteArray::number(at);
                // It goes on.
                QVERIFY2(open->random(70) == QString(), note);
                const History last = open->session->history();
                open->journal.reset();
                const auto there = historyIn(target);
                QVERIFY2(there && same(last, *there), note);
                for (const auto& [call, files] : states) {
                    restore(files);
                    const bool isMoved = QFileInfo::exists(journalOf(target));
                    const auto found = find(isMoved ? target : "a.hbl");
                    QVERIFY2(found && found.value(), note + call);
                    QVERIFY2(same(all, found.value()->session->history()), note + call);
                    QVERIFY2(found.value()->unconfirmed || isMoved, note + call);
                }
                if (count < at)
                    break;
            }
        }
    }

    // Given up: nothing of it is offered. A crash on the way offers all of it, or nothing. A whole
    // new one is put aside, as only find() can tell what is in it.
    void discardedAtAnyCall() {
        auto open = edited();
        write(freshOf("a.hbl"), bytesOf(journalOf("a.hbl")));
        const History all = open->session->history();
        watch({}, true);
        open->journal->remove();
        rest();
        const auto states = std::move(watched().states);
        const Files left = filesIn(records());
        QVERIFY(std::ranges::all_of(
            left, [](const auto& each) { return each.first.contains(str(".new.damaged-")); }));
        QVERIFY(left.size() <= 1);
        const auto offered = find("a.hbl");
        QVERIFY(offered && !offered.value());
        QVERIFY(states.size() >= 2);
        for (const auto& [call, files] : states) {
            restore(files);
            const auto found = find("a.hbl");
            QVERIFY2(found, call);
            QVERIFY2(!found.value() || same(all, found.value()->session->history()), call);
        }
    }

    // ---- Written by the reviewer of M1-85

    // The new one is there, the old one has as much, and is recovered and goes on. If it is
    // damaged later, the new one is behind. That it comes back instead has to be said, or it must
    // not come back.
    void theNewOneIsLeftBehind() {
        const auto open = withDiskError();
        const Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        restore(files);
        auto found = find("a.hbl");
        QVERIFY(found && found.value());
        Open next(*std::move(found).value());
        const auto first = next.session->history().revision;
        for (int seed = 80; seed < 90; ++seed)
            QCOMPARE(next.random(seed), QString());
        const auto last = next.session->history().revision;
        QVERIFY(last > first);
        next.journal.reset();
        QByteArray bytes = bytesOf(journalOf("a.hbl"));
        bytes.replace(bytes.size() / 2, 40, QByteArray(40, '\0'));
        write(journalOf("a.hbl"), bytes);
        const auto back = find("a.hbl");
        const QByteArray note =
            "revision " +
            QByteArray::number(
                qint64(back && back.value() ? back.value()->session->revision() : -1)) +
            " of " + QByteArray::number(qint64(last)) + " comes back";
        QVERIFY2(!back && back.error().code == str("damaged"), note);
    }

    // The same with a new one that has nothing unsaved. Opening the project is no choice to give
    // the damaged one up.
    void damagedBesideNothingUnsaved() {
        auto open = edited();
        Files files{{QFileInfo(journalOf("a.hbl")).fileName(), bytesOf(journalOf("a.hbl"))}};
        QByteArray& old = files.begin()->second;
        old.replace(old.size() / 2, 40, QByteArray(40, '\0'));
        const QString fresh = files.begin()->first + str(".new");
        open->journal.reset();
        restore({});
        // Its first journal, before anything is in it.
        Open begun(m_registry, folder(),
                   SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
        files[fresh] = justBeforeTheExchange(begun).at(fresh);
        begun.journal.reset();
        restore(files);
        const auto glance = Journal::glance(journalOf("a.hbl"));
        QVERIFY(glance && glance->state == Journal::Glance::State::Damaged);
        const auto refused = Journal::makeWay(folder(), path("a.hbl"), m_registry);
        QVERIFY2(refused && refused->code == str("recovery_required"),
                 "the list says damaged, and the project opens without a word");
    }

    // Any old one beside any new one: what the list says is what recovering does, and what is
    // not recovered is still there, but for a record that was cut off.
    void listAndRecoveryAgree() {
        auto open = withDiskError();
        const Files files = justBeforeTheExchange(*open);
        const QByteArray whole = files.at(QFileInfo(journalOf("a.hbl")).fileName());
        const QByteArray ahead = files.at(QFileInfo(freshOf("a.hbl")).fileName());
        open->journal.reset();
        restore({});
        Open begun(m_registry, folder(),
                   SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
        const QByteArray nothing =
            justBeforeTheExchange(begun).at(QFileInfo(freshOf("a.hbl")).fileName());
        begun.journal.reset();
        const auto broken = [](QByteArray bytes) {
            return bytes.replace(bytes.size() / 2, 40, QByteArray(40, '\0'));
        };
        std::vector<std::pair<QByteArray, std::optional<QByteArray>>> all{
            {"none", std::nullopt},
            {"empty", QByteArray()},
            {"whole", whole},
            {"ahead", ahead},
            {"nothing", nothing},
            {"broken", broken(whole)},
            {"broken ahead", broken(ahead)},
            {"no journal", QByteArray(300, 'x')}};
        for (int part = 1; part < 12; ++part)
            all.emplace_back("cut " + QByteArray::number(part),
                             whole.left(whole.size() * part / 12));
        QByteArrayList wrong;
        for (const auto& [oldName, old] : all)
            for (const auto& [newName, fresh] : all) {
                Files now;
                if (old)
                    now[QFileInfo(journalOf("a.hbl")).fileName()] = *old;
                if (fresh)
                    now[QFileInfo(freshOf("a.hbl")).fileName()] = *fresh;
                std::int64_t inTheNewOne = -1;
                bool isSaved = false;
                if (fresh) {
                    restore({{QFileInfo(journalOf("a.hbl")).fileName(), *fresh}});
                    if (const auto alone = find("a.hbl"); alone && alone.value()) {
                        inTheNewOne = alone.value()->session->revision();
                        isSaved = !alone.value()->hasUnsaved();
                    }
                }
                std::optional<History> inTheOldOne;
                if (old) {
                    restore({{QFileInfo(journalOf("a.hbl")).fileName(), *old}});
                    inTheOldOne = historyIn("a.hbl");
                }
                restore(now);
                const auto glance = Journal::glance(journalOf("a.hbl"));
                const auto found = find("a.hbl");
                using State = Journal::Glance::State;
                const QByteArray listed = !glance ? QByteArray("unreadable")
                                          : glance->state == State::Unsaved        ? "unsaved"
                                          : glance->state == State::NothingUnsaved ? "nothing"
                                                                                   : "damaged";
                const QByteArray done = !found                        ? found.error().code.toUtf8()
                                        : !found.value()              ? QByteArray("none")
                                        : found.value()->hasUnsaved() ? QByteArray("unsaved")
                                                                      : QByteArray("nothing");
                // One that cannot be told to be a journal is listed as unreadable.
                const bool agrees = listed == done ||
                                    (listed == "unreadable" && done == "damaged") ||
                                    (!old && done == "none");
                if (!agrees)
                    wrong << "old " + oldName + ", new " + newName + ": listed " + listed +
                                 ", recovering " + done;
                const auto left = filesIn(records());
                const auto isThere = [&](const QByteArray& bytes) {
                    return std::ranges::any_of(left, [&](const auto& each) {
                        return bytes.startsWith(each.second) &&
                               each.second.isEmpty() == bytes.isEmpty();
                    });
                };
                const QByteArray note = "old " + oldName + ", new " + newName;
                // A new one with the same in it may take its place.
                QVERIFY2(!old || isThere(*old) ||
                             (found && found.value() && inTheOldOne &&
                              same(*inTheOldOne, found.value()->session->history())),
                         note);
                // A new one with nothing more in it may go, and also one that says that the file
                // has all of it if there is no other that could be damaged.
                QVERIFY2(!fresh || isThere(*fresh) || (!old && isSaved) ||
                             (found && found.value() && inTheNewOne >= 0 &&
                              inTheNewOne <= found.value()->session->revision()),
                         note);
            }
        QVERIFY2(wrong.isEmpty(), wrong.join("; "));
    }

    // Recovering stops at any call, or any call is refused. The next time all comes back.
    void recoveringStopsAnywhere() {
        const auto open = withDiskError();
        const History all = open->session->history();
        const QString name = QFileInfo(journalOf("a.hbl")).fileName();
        Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        files[name].replace(files[name].size() / 2, 40, QByteArray(40, '\0'));
        for (const bool isCrash : {false, true})
            for (int at = 1;; ++at) {
                restore(files);
                watch([=](const QByteArray&, int count) {
                    return isCrash ? count >= at : count == at;
                });
                const auto first = historyIn("a.hbl");
                const int count = rest();
                const QByteArray note = QByteArray::number(at) + (isCrash ? " and all after" : "");
                QVERIFY2(!first || same(all, *first), note);
                const auto glance = Journal::glance(journalOf("a.hbl"));
                QVERIFY2(glance && glance->state == Journal::Glance::State::Unsaved, note);
                QCOMPARE(folder().files(), QStringList{journalOf("a.hbl")});
                const auto refused = Journal::makeWay(folder(), path("a.hbl"), m_registry);
                QVERIFY2(refused && refused->code == str("recovery_required"), note);
                const auto back = historyIn("a.hbl");
                QVERIFY2(back && same(all, *back), note);
                QVERIFY2(std::ranges::any_of(
                             filesIn(records()),
                             [&](const auto& each) { return each.second == files.at(name); }),
                         note);
                if (count < at)
                    break;
            }
    }

    // The new one is on the disk. The old one is written anew because the disk reported an error
    // for it, so it can be whole as long as the computer runs and damaged after a power cut. The
    // copy that is on the disk must not go for the other one.
    void theOneOnTheDiskStays_data() {
        QTest::addColumn<bool>("isRecovered");
        QTest::newRow("recovered, and goes on") << true;
        QTest::newRow("only tried to open") << false;
    }
    void theOneOnTheDiskStays() {
        QFETCH(const bool, isRecovered);
        const auto open = withDiskError();
        const History before = open->session->history();
        const Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        restore(files);
        History last = before;
        if (isRecovered) {
            auto found = find("a.hbl");
            QVERIFY(found && found.value());
            Open next(*std::move(found).value());
            for (int seed = 80; seed < 85; ++seed)
                QCOMPARE(next.random(seed), QString());
            last = next.session->history();
        } else {
            const auto refused = Journal::makeWay(folder(), path("a.hbl"), m_registry);
            QVERIFY(refused && refused->code == str("recovery_required"));
        }
        // The power cut: what the disk had not taken is gone.
        const QByteArray& old = files.at(QFileInfo(journalOf("a.hbl")).fileName());
        QByteArray now = bytesOf(journalOf("a.hbl"));
        if (now.startsWith(old))
            now.replace(old.size() / 2, 40, QByteArray(40, '\0'));
        write(journalOf("a.hbl"), now);
        const auto back = historyIn("a.hbl");
        QVERIFY2(back, "nothing comes back, and there was a whole copy on the disk");
        QVERIFY2(same(last, *back), "not all comes back");
    }

    // Both have as much, and finding stops at any call, or any is refused.
    void bothAreWholeAndItStopsAnywhere() {
        const auto open = withDiskError();
        const History all = open->session->history();
        const Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        for (const bool isCrash : {false, true})
            for (int at = 1;; ++at) {
                restore(files);
                watch([=](const QByteArray&, int count) {
                    return isCrash ? count >= at : count == at;
                });
                const auto first = historyIn("a.hbl");
                const int count = rest();
                const QByteArray note = QByteArray::number(at) + (isCrash ? " and all after" : "");
                QVERIFY2(!first || same(all, *first), note);
                const auto glance = Journal::glance(journalOf("a.hbl"));
                QVERIFY2(glance && glance->state == Journal::Glance::State::Unsaved, note);
                const auto back = historyIn("a.hbl");
                QVERIFY2(back && same(all, *back), note);
                if (count < at)
                    break;
            }
    }

    // The new one cannot be cleared away at that moment. Then it is left behind all the same.
    void clearingAwayIsRefused() {
        const auto open = withDiskError();
        const Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        restore(files);
        watch([](const QByteArray& call, int) {
            return call.endsWith(".new") &&
                   (call.startsWith("unlink") || call.startsWith("rename"));
        });
        auto found = find("a.hbl");
        rest();
        if (!found)
            return; // it is told, and nothing goes on in the old one
        Open next(*std::move(found).value());
        for (int seed = 80; seed < 90; ++seed)
            QCOMPARE(next.random(seed), QString());
        next.journal.reset();
        QByteArray bytes = bytesOf(journalOf("a.hbl"));
        bytes.replace(bytes.size() / 2, 40, QByteArray(40, '\0'));
        write(journalOf("a.hbl"), bytes);
        const auto back = find("a.hbl");
        QVERIFY2(!back && back.error().code == str("damaged"), "an older one comes back unsaid");
    }

    // The old one has lost its end, and the new one could not be read just then. So the old one
    // went on in another way. What was lost is in the new one alone, whatever its revision.
    void anotherWayOn_data() {
        QTest::addColumn<int>("more");
        QTest::newRow("as far") << 0;
        QTest::newRow("farther") << 3;
    }
    void anotherWayOn() {
        QFETCH(const int, more);
        const auto open = withDiskError();
        const auto revision = open->session->history().revision;
        Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        const QByteArray fresh = files.at(QFileInfo(freshOf("a.hbl")).fileName());
        QByteArray& old = files.at(QFileInfo(journalOf("a.hbl")).fileName());
        std::optional<History> shorter;
        for (const QByteArray whole = old; !shorter || shorter->revision >= revision;) {
            QVERIFY(old.size() > whole.size() / 4);
            old.chop(16);
            restore({{QFileInfo(journalOf("a.hbl")).fileName(), old}});
            shorter = historyIn("a.hbl");
        }
        restore(files);
        QFile::setPermissions(freshOf("a.hbl"), {});
        auto found = find("a.hbl");
        QVERIFY(found && found.value());
        QVERIFY(found.value()->session->revision() < revision);
        Open next(*std::move(found).value());
        for (int seed = 90; next.session->history().revision < revision + more; ++seed)
            QCOMPARE(next.random(seed), QString());
        const History last = next.session->history();
        next.journal.reset();
        QFile::setPermissions(freshOf("a.hbl"), QFile::ReadOwner | QFile::WriteOwner);
        const auto back = historyIn("a.hbl");
        QVERIFY(back && same(last, *back));
        QVERIFY2(std::ranges::any_of(filesIn(records()),
                                     [&](const auto& kept) { return kept.second == fresh; }),
                 "the only copy of the lost changes is gone, and nobody was asked");
    }

    // The program ended while the new one was still on its way to the disk. The old one may be good
    // and on the disk, so the new one has to be there too before it takes its place.
    void onTheDiskBeforeTheExchange() {
        const auto open = withDiskError();
        const Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        restore(files);
        watch({});
        const auto back = historyIn("a.hbl");
        rest();
        QVERIFY(back);
        const auto& calls = watched().calls;
        const auto exchange = std::ranges::find(calls, QByteArray("rename .journal.new"));
        QVERIFY(exchange != calls.end());
        QVERIFY2(std::find(calls.begin(), exchange, QByteArray("fsync .journal.new")) != exchange,
                 "the old one is replaced by one that need not be on the disk");
    }

    // Any two files, in every way that they can differ. Then the project is opened, or recovered
    // and saved. Changes that could have come back do so, or they are still in a file.
    void nothingGoesUnasked() {
        m_dir = std::make_unique<QTemporaryDir>();
        write(file("a.hbl"), "old");
        const QString name = QFileInfo(journalOf("a.hbl")).fileName();
        const QString fresh = name + str(".new");
        struct Kind {
            QByteArray name, bytes;
            std::optional<History> history;
            bool hasUnsaved = false;
        };
        std::vector<Kind> kinds;
        const auto add = [&](const QByteArray& what, const QByteArray& bytes) {
            restore({{name, bytes}});
            Kind kind{what, bytes, std::nullopt, false};
            if (const auto found = find("a.hbl"); found && found.value()) {
                kind.history = found.value()->session->history();
                kind.hasUnsaved = found.value()->hasUnsaved();
            }
            kinds.push_back(std::move(kind));
        };
        // Edits, a save after so many of them, and one that was announced at the end.
        const auto make = [&](const char* way, int first, int edits, int saved, int announced) {
            restore({});
            Open open(m_registry, folder(),
                      SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
            const auto save = [&](const char* content) {
                open.journal->saving(
                    {path("a.hbl"), io::contentHash(content), open.session->history().revision});
            };
            for (int i = 1; i <= edits; ++i) {
                if (!open.random(i <= 2 ? i : first + i).isEmpty())
                    qFatal("refused");
                if (i == saved) {
                    save("old");
                    open.journal->saved();
                }
            }
            if (announced)
                save(announced == 1 ? "old" : "never there");
            open.journal.reset();
            const QByteArray bytes = bytesOf(journalOf("a.hbl"));
            const QByteArray what = way + QByteArray::number(edits) + " saved " +
                                    QByteArray::number(saved) +
                                    (announced == 1   ? " and at the end"
                                     : announced == 2 ? " and tried"
                                                      : "");
            add(what, bytes);
        };
        for (const auto& [way, first] : {std::pair("one ", 10), std::pair("other ", 40)})
            for (const int edits : {3, 5})
                for (const int saved : {0, 3, 5})
                    for (const int announced : {0, 1, 2})
                        if (saved <= edits && (first == 10 || announced == 0))
                            make(way, first, edits, saved, announced);
        add("cut", kinds.front().bytes.chopped(5));
        const auto broken = [](QByteArray bytes) {
            return bytes.replace(bytes.size() / 2, 40, QByteArray(40, '\0'));
        };
        add("broken", broken(kinds.back().bytes));
        add("not ready", kinds.front().bytes.left(400));
        QVERIFY(!kinds.back().history);

        QByteArrayList lost;
        int pairs = 0;
        const auto look = [&](const std::optional<Kind>& old, const std::optional<Kind>& anew,
                              bool isOpened) {
            Files now;
            if (old)
                now[name] = old->bytes;
            if (anew)
                now[fresh] = anew->bytes;
            restore(now);
            ++pairs;
            std::optional<History> back;
            if (isOpened) {
                const auto refused = Journal::makeWay(folder(), path("a.hbl"), m_registry);
                if (refused)
                    return; // it is told, and is looked at when it is recovered
            } else {
                auto found = find("a.hbl");
                if (!found && found.error().code == str("damaged"))
                    static_cast<void>(Journal::setAside(folder(), path("a.hbl")));
                if (found && found.value()) {
                    back = found.value()->session->history();
                    Open next(*std::move(found).value());
                    next.journal->saving({path("a.hbl"), io::contentHash("old"), back->revision});
                    next.journal->saved();
                    next.journal->remove();
                }
            }
            const Files left = filesIn(records());
            for (const auto* each : {&old, &anew}) {
                if (!*each || !(*each)->history || !(*each)->hasUnsaved)
                    continue;
                const History& had = *(*each)->history;
                const bool isKept = std::ranges::any_of(left, [&](const auto& kept) {
                    // It may have been cut to whole records.
                    return kept.second.size() > 400 && (*each)->bytes.startsWith(kept.second);
                });
                const bool isBack =
                    back && std::ranges::any_of(back->versions, [&](const ProjectPtr& version) {
                        return sameApartFromCounters(*had.versions[had.cursor], *version);
                    });
                // Or the other one says that all of it was saved.
                const auto& other = each == &old ? anew : old;
                const bool isSaved =
                    other && other->history && !other->hasUnsaved &&
                    sameApartFromCounters(*had.versions[had.cursor],
                                          *other->history->versions[other->history->cursor]);
                if (!isKept && !isBack && !isSaved)
                    lost << (isOpened ? "opened" : "recovered") + QByteArray(": old ") +
                                (old ? old->name : "none") + ", new " +
                                (anew ? anew->name : "none") + ": the " +
                                (each == &old ? "old" : "new") + " one is gone";
            }
        };
        for (const bool isOpened : {true, false})
            for (const Kind& one : kinds) {
                look(one, std::nullopt, isOpened);
                look(std::nullopt, one, isOpened);
                for (const Kind& two : kinds)
                    look(one, two, isOpened);
            }
        qInfo("%d pairs, %lld lose something", pairs, static_cast<long long>(lost.size()));
        QVERIFY2(lost.isEmpty(), lost.mid(0, 6).join("; "));
    }

    // A new one that nobody could read when the project was opened. It may have the changes that
    // the old one has lost, so nothing that is done in the old one deletes it.
    void whatCannotBeReadIsKept_data() {
        QTest::addColumn<QString>("fault");
        QTest::addColumn<QString>("next");
        for (const char* fault : {"damaged", "damaged mark", "damaged header", "no permission",
                                  "other version", "cut off"})
            for (const char* next :
                 {"save", "save elsewhere", "discard", "write anew", "old one gone"})
                QTest::addRow("%s, %s", fault, next) << str(fault) << str(next);
    }
    void whatCannotBeReadIsKept() {
        QFETCH(QString, fault);
        QFETCH(QString, next);
        const auto open = withDiskError();
        restore(justBeforeTheExchange(*open));
        open->journal.reset();
        const QString fresh = freshOf("a.hbl");
        if (fault == u"damaged") {
            QByteArray bytes = bytesOf(fresh);
            bytes.replace(bytes.size() / 2, 20, QByteArray(20, '\0'));
            write(fresh, bytes);
        } else if (fault != u"no permission") {
            copyWithFault(fresh, fault);
        }
        const QByteArray before = bytesOf(fresh);
        QVERIFY(!before.isEmpty());
        if (fault == u"no permission")
            QVERIFY(QFile::setPermissions(fresh, {}));

        const bool isGone = next == u"old one gone";
        if (isGone)
            QVERIFY(QFile::remove(journalOf("a.hbl")));
        auto found = find("a.hbl");
        QVERIFY(found);
        QCOMPARE(found.value().has_value(), !isGone);
        if (isGone) { // the project is opened, and its first change begins a journal
            Open anew(m_registry, folder(),
                      SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
            QCOMPARE(anew.random(1), QString());
            checkIsKept(fresh, before, fault != u"cut off");
            return;
        }
        Open old(*std::move(found).value());
        const auto save = [&](const char* name) {
            old.journal->saving(
                {path(name), io::contentHash("saved"), old.session->history().revision});
            write(file(name), "saved");
            old.journal->saved();
        };
        if (next == u"save") {
            save("a.hbl");
        } else if (next == u"save elsewhere") {
            save("c.hbl");
        } else if (next == u"discard") {
            old.journal->remove();
        } else {
            watch([](const QByteArray& call, int) { return call.startsWith("fsync"); });
            old.journal->saving({path("a.hbl"), io::contentHash("new"), std::int64_t(4)});
            rest();
            old.journal->notSaved();
            QCOMPARE(old.random(90), QString());
        }
        checkIsKept(fresh, before, fault != u"cut off");
    }

    // ---- The fourth look

    // A later version may count its records otherwise. That none of them is the mark known here
    // does not say that a crash cut it off.
    void otherVersionWithOtherRecords() {
        const auto open = withDiskError();
        restore(justBeforeTheExchange(*open));
        open->journal.reset();
        const QString fresh = freshOf("a.hbl");
        QCborMap start;
        {
            auto from = RecordFile::open(fresh);
            FileRecord record;
            QVERIFY(std::get<0>(from)->read(record) == RecordFile::Read::Record);
            start = QCborValue::fromCbor(record.bytes).toMap();
        }
        start[str("format")] = 99;
        QVERIFY(QFile::remove(fresh));
        {
            auto to = RecordFile::create(fresh);
            QVERIFY(!std::get<0>(to)->append(1, start.toCborValue().toCbor()));
            for (quint32 kind = 101; kind < 105; ++kind)
                QVERIFY(!std::get<0>(to)->append(kind, "all the work"));
        }
        const QByteArray before = bytesOf(fresh);
        auto found = find("a.hbl");
        QVERIFY(found && found.value());
        Open old(*std::move(found).value());
        old.journal->remove();
        checkIsKept(fresh, before, true);
    }

    // Whatever a crash cut off before the mark is not worth keeping, wherever it was cut.
    void cutOffAnywhere() {
        const auto open = withDiskError();
        const Files files = justBeforeTheExchange(*open);
        open->journal.reset();
        const QString name = QFileInfo(journalOf("a.hbl")).fileName();
        const QByteArray whole = files.at(name + str(".new"));
        restore(files);
        qint64 marked = 0; // the end of the mark
        {
            auto from = RecordFile::open(freshOf("a.hbl"));
            FileRecord record;
            while (record.kind != 4) {
                QVERIFY(std::get<0>(from)->read(record) == RecordFile::Read::Record);
                marked += 24 + record.bytes.size();
            }
        }
        QVERIFY(marked > 400 && marked <= whole.size());
        QByteArrayList stays;
        for (qint64 size = 0; size < marked; ++size) {
            restore({{name, files.at(name)}, {name + str(".new"), whole.left(size)}});
            auto found = find("a.hbl");
            QVERIFY2(found && found.value(), QByteArray::number(size));
            found.value()->journal->remove();
            if (!filesIn(records()).empty())
                stays << QByteArray::number(size);
        }
        qInfo("%lld lengths", marked);
        QVERIFY2(stays.isEmpty(), stays.mid(0, 10).join(' '));
    }

    // A crash at any moment while a journal is written, then the project is opened again as the
    // host does it, worked on and given up. Nobody would ever remove what stays now.
    void aCrashLeavesNothingForGood_data() {
        QTest::addColumn<QString>("why");
        for (const char* why : {"the first", "disk error", "waste"})
            QTest::newRow(why) << str(why);
    }
    void aCrashLeavesNothingForGood() {
        QFETCH(QString, why);
        std::unique_ptr<Open> open;
        if (why == u"the first") {
            m_dir = std::make_unique<QTemporaryDir>();
            write(file("a.hbl"), "old");
            open = std::make_unique<Open>(
                m_registry, folder(),
                SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
        } else {
            open = why == u"waste" ? wasteful() : withDiskError();
        }
        watch({}, true);
        QCOMPARE(open->random(50), QString());
        rest();
        const auto states = std::move(watched().states);
        open->journal.reset();
        QVERIFY(states.size() > 3);
        QByteArrayList stays;
        for (const auto& [call, files] : states) {
            restore(files);
            auto found = find("a.hbl");
            QVERIFY2(found, call);
            auto next =
                found.value()
                    ? std::make_unique<Open>(*std::move(found).value())
                    : std::make_unique<Open>(
                          m_registry, folder(),
                          SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
            QVERIFY2(next->random(60).isEmpty(), call);
            next->journal->remove();
            if (const Files left = filesIn(records()); !left.empty())
                stays << "before " + call + ": " + left.begin()->first.right(24).toUtf8();
        }
        QVERIFY2(stays.isEmpty(), stays.join("; "));
    }

    // Somebody was killed when the first journal of b.hbl was whole and did not have its name yet.
    // Later a.hbl is saved as b.hbl and goes on there. After the next crash the unsaved changes
    // come back, or it is said that they do not, and the list says the same.
    void leftWhereSomethingElseIsSavedTo() {
        m_dir = std::make_unique<QTemporaryDir>();
        write(file("a.hbl"), "old");
        write(file("b.hbl"), "other");
        Files left;
        {
            Open other(m_registry, folder(),
                       SavedFile{path("b.hbl"), io::fileHash(file("b.hbl")), std::int64_t(0)});
            for (int seed = 1; seed < 10; ++seed)
                QCOMPARE(other.random(seed), QString());
            // Saved, but the disk did not take the announcement, so that its journal goes.
            watch([](const QByteArray& call, int) { return call.startsWith("fsync"); });
            other.journal->saving(
                {path("b.hbl"), io::contentHash("other"), other.session->history().revision});
            rest();
            other.journal->saved();
            QVERIFY(filesIn(records()).empty());
            left = justBeforeTheExchange(other);
        }
        restore(left);
        QVERIFY(QFileInfo::exists(freshOf("b.hbl")) && !QFileInfo::exists(journalOf("b.hbl")));

        Open open(m_registry, folder(),
                  SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
        QCOMPARE(open.random(21), QString());
        QVERIFY(!Journal::makeWay(folder(), path("b.hbl"), m_registry));
        open.journal->saving({path("b.hbl"), io::contentHash("mine"), std::int64_t(1)});
        write(file("b.hbl"), "mine");
        open.journal->saved();
        QCOMPARE(open.random(22), QString());
        const History all = open.session->history();
        open.journal.reset(); // a crash

        const auto glance = Journal::glance(journalOf("b.hbl"));
        QVERIFY(glance && glance->state == Journal::Glance::State::Unsaved);
        QVERIFY2(Journal::makeWay(folder(), path("b.hbl"), m_registry),
                 "opened without a word, though there are unsaved changes");
        const auto back = historyIn("b.hbl");
        QVERIFY(back && same(all, *back));
    }

    // The new one has more changes, but the old one knows of a later save. So the old one goes on,
    // as the list says, and the new one is kept out of the way.
    void aheadButSavedEarlier() {
        const auto make = [&](int first, int edits, bool isSaved) {
            restore({});
            Open open(m_registry, folder(),
                      SavedFile{path("a.hbl"), io::fileHash(file("a.hbl")), std::int64_t(0)});
            for (int i = 0; i < edits; ++i)
                if (!open.random(first + i).isEmpty())
                    qFatal("refused");
            if (isSaved) {
                open.journal->saving(
                    {path("a.hbl"), io::contentHash("old"), open.session->history().revision});
                open.journal->saved();
            }
            open.journal.reset();
            // An edit can come to nothing, so there may be fewer than were asked for.
            return std::pair(bytesOf(journalOf("a.hbl")), open.session->history().revision);
        };
        m_dir = std::make_unique<QTemporaryDir>();
        write(file("a.hbl"), "old");
        const auto [old, saved] = make(1, 3, true);
        const auto [anew, ahead] = make(40, 9, false);
        QVERIFY(saved > 0 && ahead > saved);
        const QString name = QFileInfo(journalOf("a.hbl")).fileName();
        restore({{name, old}, {name + str(".new"), anew}});
        const auto glance = Journal::glance(journalOf("a.hbl"));
        QVERIFY(glance && glance->state == Journal::Glance::State::NothingUnsaved);
        {
            const auto found = find("a.hbl");
            QVERIFY(found && found.value());
            QCOMPARE(found.value()->session->revision(), saved);
        }
        checkIsKept(freshOf("a.hbl"), anew, true);
    }
};

HOBEL_TEST_MAIN(LeftOvers)
#include "review_left_overs.moc"
