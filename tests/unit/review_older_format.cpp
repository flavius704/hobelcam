// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-75. A journal of the format before is written anew when the
// first command after a recovery is committed. Here every call that changes a file on the way is
// once the last one before a crash, once half done, and once refused by the system. Neither the
// old journal nor a change that was accepted may be lost. Linux only, as it stands in front of
// functions of the C library.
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

enum class Fault { None, One, AllFrom, HalfThenAll };
using Files = std::map<QString, QByteArray>;

struct Watched {
    std::recursive_mutex mutex; // the journal waits for the disk in another thread
    QString folder;             // nothing is watched while it is empty
    bool isTaking = false;      // the state before each call, and half way through a write
    std::vector<std::pair<QByteArray, Files>> states;
    Fault fault = Fault::None;
    int at = 0;
    int count = 0;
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

enum class Answer { Go, Fail, Half };
Answer ask(const char* call, const QByteArray& path) {
    Watched& w = watched();
    if (w.folder.isEmpty() || !path.startsWith(w.folder.toUtf8()))
        return Answer::Go;
    ++w.count;
    const QByteArray name = QByteArray(call) + ' ' + path.mid(path.lastIndexOf('/') + 1).right(12);
    w.calls.push_back(name);
    if (w.isTaking)
        w.states.emplace_back("before " + name, filesIn(w.folder));
    if (w.fault == Fault::None || w.count < w.at || (w.fault == Fault::One && w.count > w.at))
        return Answer::Go;
    return w.fault == Fault::HalfThenAll && w.count == w.at ? Answer::Half : Answer::Fail;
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
    const auto really = [&](const void* from, size_t n) {
        return syscall(SYS_write, file, from, n);
    };
    if (watched().folder.isEmpty())
        return really(data, size);
    const std::lock_guard guard(watched().mutex);
    const QByteArray path = pathOf(file);
    const Answer answer = ask("write", path);
    if (answer == Answer::Fail)
        return refuse(ENOSPC);
    if (answer == Answer::Half && size > 1)
        return really(data, size / 2);
    if (watched().isTaking && size > 1 && path.startsWith(watched().folder.toUtf8())) {
        if (really(data, size / 2) != ssize_t(size / 2))
            return refuse(EIO);
        watched().states.emplace_back("half write", filesIn(watched().folder));
        const char* rest = static_cast<const char*>(data) + size / 2;
        return really(rest, size - size / 2) < 0 ? -1 : ssize_t(size);
    }
    return really(data, size);
}
int fsync(int file) {
    {
        const std::lock_guard guard(watched().mutex);
        if (ask("fsync", pathOf(file)) == Answer::Fail)
            return refuse(EIO);
    }
    return int(syscall(SYS_fsync, file));
}
int ftruncate64(int file, off64_t size) noexcept {
    const std::lock_guard guard(watched().mutex);
    if (ask("ftruncate", pathOf(file)) == Answer::Fail)
        return refuse(EIO);
    return int(syscall(SYS_ftruncate, file, size));
}
int rename(const char* from, const char* to) noexcept {
    const std::lock_guard guard(watched().mutex);
    if (ask("rename", from) == Answer::Fail)
        return refuse(EACCES);
    return int(syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 0));
}
int unlink(const char* path) noexcept {
    const std::lock_guard guard(watched().mutex);
    if (ask("unlink", path) == Answer::Fail)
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
                        const QChar letter = project.name.startsWith(u'a') ? u'b' : u'a';
                        project.name = QString(a.integer("size"), letter);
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

class OlderFormat : public QObject {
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
    Result<std::optional<Journal::Found>> find(const char* name) const {
        return Journal::find(folder(), path(name), m_registry);
    }

    static qint64 formatOf(const QString& journal) {
        const auto opened = RecordFile::look(journal);
        FileRecord record;
        if (!opened || opened->read(record) != RecordFile::Read::Record)
            return -1;
        return QCborValue::fromCbor(record.bytes).toMap().value(str("format")).toInteger(-1);
    }
    static void makeOlder(const QString& journal) {
        std::vector<FileRecord> all;
        {
            auto opened = RecordFile::open(journal);
            FileRecord record;
            while (std::get<0>(opened)->read(record) == RecordFile::Read::Record)
                all.push_back(record);
        }
        QCborMap start = QCborValue::fromCbor(all.at(0).bytes).toMap();
        start[str("format")] = 1;
        all[0].bytes = start.toCborValue().toCbor();
        QVERIFY(QFile::remove(journal));
        auto made = RecordFile::create(journal);
        for (const FileRecord& record : all)
            QVERIFY(!std::get<0>(made)->append(record.kind, record.bytes));
    }

    struct Case {
        const char* what;
        // Leaves a journal behind, as a crash does.
        std::function<void(OlderFormat&)> prepare;
        std::function<QString(Open&)> command;
        const char* name = "a.hbl"; // of the project after the recovery
    };
    static std::vector<Case> cases() {
        const auto edits = [](OlderFormat& t, int undone = 0) {
            Open open(t.m_registry, t.folder(), {t.path("a.hbl"), {}, {}});
            for (int seed = 1; seed < 5; ++seed)
                QCOMPARE(open.random(seed), QString());
            for (int i = 0; i < undone; ++i)
                QCOMPARE(open.run("project.undo"), QString());
        };
        const auto edit = [](Open& open) { return open.random(77); };
        const auto announced = [](OlderFormat& t, bool hasTakenPlace) {
            write(t.file("a.hbl"), "old");
            Open open(t.m_registry, t.folder(),
                      {t.path("a.hbl"), io::fileHash(t.file("a.hbl")), std::int64_t(0)});
            for (int seed = 1; seed < 4; ++seed)
                QCOMPARE(open.random(seed), QString());
            const ProjectPath target = t.path(hasTakenPlace ? "b.hbl" : "a.hbl");
            open.journal->saving(
                {target, io::contentHash("new"), open.session->history().revision});
            if (hasTakenPlace)
                write(t.file("b.hbl"), "new");
        };
        return {
            {"never saved", [=](OlderFormat& t) { edits(t); }, edit},
            {"edit after undos", [=](OlderFormat& t) { edits(t, 2); }, edit},
            {"redo", [=](OlderFormat& t) { edits(t, 2); },
             [](Open& open) { return open.run("project.redo"); }},
            {"undo", [=](OlderFormat& t) { edits(t); },
             [](Open& open) { return open.run("project.undo"); }},
            {"torn end", [=](OlderFormat& t) { edits(t); }, edit}, // see prepared()
            {"one was running",
             [=](OlderFormat& t) {
                 edits(t);
                 auto opened = RecordFile::open(t.journalOf("a.hbl"));
                 FileRecord record;
                 while (std::get<0>(opened)->read(record) == RecordFile::Read::Record)
                     ;
                 const QCborMap begin{{str("command"), str("layer.rename")},
                                      {str("arguments"), QByteArray("{}")}};
                 QVERIFY(
                     !std::get<0>(opened)->append(t.kindOfBegin(), begin.toCborValue().toCbor()));
             },
             edit},
            {"left by a crash of the same",
             [=](OlderFormat& t) {
                 edits(t);
                 const QByteArray bytes = bytesOf(t.journalOf("a.hbl"));
                 write(t.journalOf("a.hbl") + str(".new"), bytes.first(bytes.size() / 2));
             },
             edit},
            {"save announced", [=](OlderFormat& t) { announced(t, false); }, edit},
            {"saved elsewhere", [=](OlderFormat& t) { announced(t, true); }, edit, "b.hbl"},
        };
    }
    quint32 kindOfBegin() {
        const ProjectPath other = path("kind.hbl");
        {
            Open open(m_registry, folder(), {other, {}, {}});
            if (!open.random(1).isEmpty())
                qFatal("refused");
            open.journal->begin(str("layer.rename"), {});
        }
        quint32 kind = 0;
        {
            auto opened = RecordFile::open(folder().file(other.key()));
            FileRecord record;
            while (std::get<0>(opened)->read(record) == RecordFile::Read::Record)
                kind = record.kind;
        }
        QFile::remove(folder().file(other.key()));
        return kind;
    }

    // As the host recovers it.
    std::unique_ptr<Open> recover() {
        auto found = find("a.hbl");
        if (!found || !found.value())
            return nullptr;
        Journal::Found project = *std::move(found).value();
        if (project.unconfirmed) {
            const auto save = *project.unconfirmed;
            if (!save.hasTakenPlace())
                project.journal->withdraw();
            else if (!project.journal->confirm(path("b.hbl"), save))
                return nullptr;
        }
        return std::make_unique<Open>(std::move(project));
    }
    std::unique_ptr<Open> prepared(const Case& c) {
        // Its folder is made anew, so that each run finds the same.
        m_dir = std::make_unique<QTemporaryDir>();
        c.prepare(*this);
        makeOlder(journalOf("a.hbl"));
        if (qstrcmp(c.what, "torn end") == 0) {
            const QByteArray bytes = bytesOf(journalOf("a.hbl"));
            write(journalOf("a.hbl"), bytes + bytes.last(60).first(30));
        }
        return recover();
    }
    void restore(const Files& files) const {
        QDir(records()).removeRecursively();
        QDir().mkpath(records());
        QFile::setPermissions(records(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        for (const auto& [name, bytes] : files)
            write(records() + u'/' + name, bytes);
    }

    static void watch(const QString& folder, bool isTaking, Fault fault = Fault::None, int at = 0) {
        Watched& w = watched();
        const std::lock_guard guard(w.mutex);
        w.folder = folder;
        w.isTaking = isTaking;
        w.fault = fault;
        w.at = at;
        w.count = 0;
        if (!folder.isEmpty()) {
            w.states.clear();
            w.calls.clear();
        }
    }

    // What a new host finds there, and that it can go on.
    void check(const Case& c, const History& expected, const QByteArray& note) const {
        auto found = find(c.name);
        QVERIFY2(found && found.value(), note + (found ? "" : found.error().code.toUtf8()));
        QVERIFY2(same(expected, found.value()->session->history()), note);
        QVERIFY2(!found.value()->unconfirmed, note);
        const auto glance = Journal::glance(journalOf(c.name));
        QVERIFY2(glance, note);
        const bool isListed = glance->state == Journal::Glance::State::Unsaved;
        const auto saved = found.value()->journal->file().revision;
        QVERIFY2(isListed == (expected.revision > saved.value_or(-1)), note);
        Open again(*std::move(found).value());
        QVERIFY2(again.random(5) == QString(), note);
        const History last = again.session->history();
        again.journal.reset();
        QVERIFY2(formatOf(journalOf(c.name)) == 2, note);
        const auto more = find(c.name);
        QVERIFY2(more && more.value() && same(last, more.value()->session->history()), note);
    }

private slots:
    void cleanup() { watch({}, false); }

    void crashAtAnyCall() {
        for (const Case& c : cases()) {
            auto open = prepared(c);
            QVERIFY2(open, c.what);
            const History before = open->session->history();
            QCOMPARE(formatOf(journalOf(c.name)), 1);
            watch(records(), true);
            const QString refused = c.command(*open);
            const int until = [] {
                const std::lock_guard guard(watched().mutex);
                return int(watched().states.size());
            }();
            watch({}, false);
            QCOMPARE(refused, QString());
            const History after = open->session->history();
            QVERIFY(after.revision > before.revision);
            open->journal.reset();
            const auto states = std::move(watched().states);
            QVERIFY(until > 10);
            const Files last = filesIn(records());

            // On the disk before it takes the place of the old one.
            const auto& calls = watched().calls;
            const auto renamed = std::ranges::find_if(
                calls, [](const QByteArray& call) { return call.startsWith("rename"); });
            QVERIFY(renamed != calls.end());
            const auto lastWrite = std::find_if(
                std::make_reverse_iterator(renamed), calls.rend(), [](const QByteArray& call) {
                    return call.startsWith("write") && call.endsWith("new");
                });
            QVERIFY(lastWrite != calls.rend());
            QVERIFY(std::any_of(lastWrite.base(), renamed, [](const QByteArray& call) {
                return call.startsWith("fsync") && call.endsWith("new");
            }));

            bool isThere = false; // once it is, it stays
            int older = 0;
            for (std::size_t i = 0; i < states.size(); ++i) {
                restore(states[i].second);
                const QByteArray note =
                    QByteArray(c.what) + ", " + QByteArray::number(i) + ' ' + states[i].first + ' ';
                older += formatOf(journalOf(c.name)) == 1;
                bool isAfter = false;
                {
                    const auto found = find(c.name);
                    QVERIFY2(found && found.value(), note);
                    const History now = found.value()->session->history();
                    isAfter = same(after, now);
                    QVERIFY2(isAfter || same(before, now), note);
                }
                QVERIFY2(isAfter || !isThere, note);
                // Nothing of the new one is in a file that says it is an older one.
                QVERIFY2(!isAfter || formatOf(journalOf(c.name)) == 2, note);
                isThere = isAfter;
                check(c, isAfter ? after : before, note);
                if (QTest::currentTestFailed())
                    return;
            }
            QVERIFY(older > 5);
            restore(last);
            check(c, after, c.what);
            if (QTest::currentTestFailed())
                return;
            qInfo("%s: %d states, %d of them with the old journal", c.what, int(states.size()),
                  older);
        }
    }

    void refusedAtAnyCall() {
        int refusals = 0;
        int runs = 0;
        for (const Case& c : cases()) {
            for (const Fault fault : {Fault::One, Fault::AllFrom, Fault::HalfThenAll}) {
                // It takes long, and differs little between the cases.
                if (fault != Fault::One && qstrcmp(c.what, "never saved") != 0 &&
                    qstrcmp(c.what, "saved elsewhere") != 0)
                    continue;
                for (int at = 1;; ++at) {
                    auto open = prepared(c);
                    QVERIFY2(open, c.what);
                    const History before = open->session->history();
                    watch(records(), false, fault, at);
                    const QString code = c.command(*open);
                    const bool isReached = [&] {
                        const std::lock_guard guard(watched().mutex);
                        return watched().count >= at;
                    }();
                    watch({}, false);
                    const QByteArray note = QByteArray(c.what) + ", fault " +
                                            QByteArray::number(int(fault)) + " at " +
                                            QByteArray::number(at) + ' ' + code.toUtf8() + ' ';
                    ++runs;
                    refusals += !code.isEmpty();
                    const History now = open->session->history();
                    // Refused is not done.
                    QVERIFY2(code.isEmpty() || same(before, now), note);
                    // A crash now, on a copy.
                    const Files files = filesIn(records());
                    // The host goes on, and the disk takes everything again.
                    if (!code.isEmpty())
                        QVERIFY2(c.command(*open) == QString(), note);
                    const History last = open->session->history();
                    const bool isSaved = at % 2 == 0;
                    if (isSaved) {
                        // Then nothing old may be offered any more.
                        const auto save =
                            SavedFile{path(c.name), io::contentHash("saved"), last.revision};
                        open->journal->saving(save);
                        write(file(c.name), "saved");
                        open->journal->saved();
                    }
                    open->journal.reset();
                    if (isSaved) {
                        const auto found = find(c.name);
                        QVERIFY2(found && (!found.value() || !found.value()->hasUnsaved()), note);
                    } else {
                        check(c, last, note + "went on ");
                    }
                    if (QTest::currentTestFailed())
                        return;
                    restore(files);
                    if (!code.isEmpty() && fault == Fault::One) {
                        // It was not running any more. What is still named is the one before.
                        const auto found = find(c.name);
                        QVERIFY2(found && found.value(), note);
                        const QString named = found.value()->interrupted;
                        QVERIFY2(named.isEmpty() || named == str("layer.rename"), note);
                    }
                    check(c, now, note + "crashed ");
                    if (QTest::currentTestFailed())
                        return;
                    if (!isReached)
                        break;
                }
            }
        }
        qInfo("%d runs, %d refusals", runs, refusals);
        QVERIFY(refusals > 50);
    }

    // Refused, and then saved or given up without another try.
    void endsAfterARefusal() {
        const std::vector<Case> all = cases();
        for (const Case* c : {&all.front(), &all.back()}) {
            for (const bool isSaved : {true, false}) {
                for (int at = 1;; ++at) {
                    auto open = prepared(*c);
                    watch(records(), false, Fault::One, at);
                    const QString code = c->command(*open);
                    const bool isReached = watched().count >= at;
                    watch({}, false);
                    if (!isReached)
                        break;
                    if (isSaved) {
                        open->journal->saving({path(c->name), io::contentHash("saved"),
                                               open->session->history().revision});
                        write(file(c->name), "saved");
                        open->journal->saved();
                    } else {
                        open->journal->remove();
                    }
                    open->journal.reset();
                    const auto found = find(c->name);
                    QVERIFY2(found && (!found.value() || !found.value()->hasUnsaved()),
                             QByteArray(c->what) + QByteArray::number(at) + ' ' + code.toUtf8());
                }
            }
        }
    }

    // A crash can leave a new journal that is not whole. It goes with the first one that ends.
    void leftOverGoes_data() {
        QTest::addColumn<QString>("target");
        QTest::newRow("discarded") << QString();
        QTest::newRow("saved") << str("a.hbl");
        QTest::newRow("saved elsewhere") << str("b.hbl");
    }
    void leftOverGoes() {
        QFETCH(QString, target);
        const std::vector<Case> all = cases();
        const auto left = std::ranges::find_if(
            all, [](const Case& c) { return qstrcmp(c.what, "left by a crash of the same") == 0; });
        QVERIFY(left != all.end());
        auto open = prepared(*left);
        const QString fresh = journalOf("a.hbl") + str(".new");
        // One that is whole and holds nothing newer went when the project was opened.
        QVERIFY(!QFileInfo::exists(fresh));
        write(fresh, "not whole");
        if (target.isEmpty()) {
            open->journal->remove();
        } else {
            const QByteArray name = target.toLatin1();
            open->journal->saving({path(name.constData()), io::contentHash("saved"),
                                   open->session->history().revision});
            write(file(name.constData()), "saved");
            open->journal->saved();
        }
        QVERIFY(!QFileInfo::exists(fresh));
    }

    // An older program goes on reading it as long as nothing was added.
    void savingKeepsTheOldFormat() {
        const std::vector<Case> all = cases();
        auto open = prepared(all.front());
        const History before = open->session->history();
        open->journal->begin(str("layer.rename"), {});
        open->journal->ended();
        open->journal->saving({path("c.hbl"), io::contentHash("new"), before.revision});
        write(file("c.hbl"), "new");
        open->journal->saved();
        QCOMPARE(formatOf(journalOf("c.hbl")), 1);
        QCOMPARE(open->random(9), QString());
        QCOMPARE(formatOf(journalOf("c.hbl")), 2);
        const History after = open->session->history();
        open->journal.reset();
        QVERIFY(!QFileInfo::exists(journalOf("a.hbl")));
        const auto found = find("c.hbl");
        QVERIFY(found && found.value() && found.value()->hasUnsaved());
        QVERIFY(same(after, found.value()->session->history()));
    }
};

HOBEL_TEST_MAIN(OlderFormat)
#include "review_older_format.moc"
