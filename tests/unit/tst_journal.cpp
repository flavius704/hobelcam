// SPDX-License-Identifier: EUPL-1.2
// The recovery journal without a host: what is in its file, and what is left of it after a
// crash at any byte. tst_recovery has the hosts.
#include "doc/commands.h"
#include "doc/session.h"
#include "hobel/journal.h"
#include "io/doc_bytes.h"
#include "io/record_file.h"
#include "io/staged_file.h"
#include "support/links.h"
#include "support/test_parts.h"
#include "unit/doc_samples.h"

#include <QCborMap>
#include <QCborValue>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <random>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::canMakeLinks;
using hobel::test::makeLink;
using host::Journal;
using host::JournalFolder;
using host::SavedFile;
using io::FileRecord;
using io::RecordFile;
using proto::ProjectPath;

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

QByteArray body(int i) {
    return QByteArray(i * 7 % 23, char('a' + i));
}

} // namespace

class JournalTest : public QObject {
    Q_OBJECT

    const Registry m_registry = commands();
    std::unique_ptr<QTemporaryDir> m_dir;
    History m_before;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    JournalFolder folder() const { return JournalFolder(file("state/hobelcam/recovery")); }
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
    QString codeOfFind(const char* name) const {
        const auto found = find(name);
        return !found ? found.error().code : found.value() ? str("found") : QString();
    }
    QString codeOfWay(const char* name) const {
        const auto error = Journal::makeWay(folder(), path(name), m_registry);
        return error ? error->code : QString();
    }

    // Three records in a file that is closed again.
    QByteArray threeRecords(const QString& at) const {
        auto made = RecordFile::create(at);
        auto* records = std::get_if<0>(&made);
        if (!records)
            qFatal("no file");
        for (int i = 1; i <= 3; ++i)
            if ((*records)->append(quint32(i), body(i)))
                qFatal("not appended");
        records->reset();
        return bytesOf(at);
    }
    // How many of them can be read, all as they were, and how the reading ended.
    static std::pair<int, RecordFile::Read> readThree(RecordFile& records) {
        FileRecord record;
        for (int i = 1;; ++i) {
            const auto read = records.read(record);
            if (read != RecordFile::Read::Record)
                return {i - 1, read};
            if (record.kind != quint32(i) || record.bytes != body(i))
                return {-1, read};
        }
    }
    static std::unique_ptr<RecordFile> openRecords(const QString& at) {
        auto opened = RecordFile::open(at);
        return opened.index() == 0 ? std::get<0>(std::move(opened)) : nullptr;
    }

private:
    void crashAtEverySecondByte(qsizetype first) {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        std::vector<std::pair<qint64, History>> states;
        for (int i = 0; i < 12; ++i) {
            QCOMPARE(i % 5 == 3 ? open.run("project.undo") : open.random(i), QString());
            states.emplace_back(QFileInfo(journalOf("a.hbl")).size(), open.session->history());
        }
        open.journal.reset();
        const QByteArray whole = bytesOf(journalOf("a.hbl"));
        for (qsizetype size = first; size <= whole.size(); size += 2) {
            write(journalOf("a.hbl"), whole.first(size));
            const auto found = find("a.hbl");
            const auto after = std::ranges::upper_bound(states, qint64(size), {},
                                                        [](const auto& s) { return s.first; });
            if (after == states.begin()) {
                // Before the first commit is whole there may be a history without it, or none.
                QVERIFY(found ? found.value()->session->revision() == 0
                              : found.error().code == u"damaged");
                continue;
            }
            QVERIFY(found && found.value());
            QVERIFY(same(std::prev(after)->second, found.value()->session->history()));
        }
    }

    void damagedAtEverySecondByte(qsizetype first) {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        for (int i = 0; i < 6; ++i)
            QCOMPARE(open.random(i), QString());
        const History history = open.session->history();
        open.journal.reset();
        const QByteArray whole = bytesOf(journalOf("a.hbl"));
        const qsizetype last = whole.lastIndexOf("HBJL");
        for (qsizetype i = first; i < whole.size(); i += 2) {
            QByteArray bytes = whole;
            bytes[i] = char(bytes[i] ^ 1);
            write(journalOf("a.hbl"), bytes);
            const auto found = find("a.hbl");
            // As in damagedAnywhere.
            const qsizetype in = i - last;
            if (in < 0 || in == 4 || (in >= 20 && in < 24)) {
                QVERIFY(!found && found.error().code == u"damaged");
            } else {
                QVERIFY(found);
                QCOMPARE(found.value()->session->revision(), history.revision - 1);
            }
        }
        // Out of the way, but there.
        write(journalOf("a.hbl"), whole.sliced(1));
        QCOMPARE(codeOfWay("a.hbl"), str("recovery_required"));
        const auto aside = Journal::setAside(folder(), path("a.hbl"));
        QVERIFY(aside);
        QCOMPARE(bytesOf(*aside), whole.sliced(1));
        QCOMPARE(codeOfWay("a.hbl"), QString());
        write(journalOf("a.hbl"), "x");
        QVERIFY(Journal::setAside(folder(), path("a.hbl")) != aside);
        QCOMPARE(bytesOf(*aside), whole.sliced(1));
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
    }

    // A window from the desktop and a command from a terminal must look for recovery data in the
    // same folder. Only on Linux both know the variable.
    void folderOfTheUser() {
        const QByteArray before = qgetenv("XDG_STATE_HOME");
        const auto back = qScopeGuard([&] {
            qputenv("XDG_STATE_HOME", before);
            qputenv("HOBEL_TEST_FOLDERS", "1");
        });
        const QString state = m_dir->filePath(str("state"));
        qputenv("XDG_STATE_HOME", QFile::encodeName(state));
        QVERIFY(JournalFolder::ofUser().file(str("a")).startsWith(state + u'/'));
        qunsetenv("HOBEL_TEST_FOLDERS");
#ifdef Q_OS_LINUX
        QVERIFY(JournalFolder::ofUser().file(str("a")).startsWith(state + u'/'));
#else
        QVERIFY(!JournalFolder::ofUser().file(str("a")).startsWith(state));
#endif
    }

    // ---- The file

    void cutAnywhere() {
        const QByteArray whole = threeRecords(file("a"));
        std::vector<qsizetype> ends{0};
        for (int i = 1; i <= 3; ++i)
            ends.push_back(ends.back() + 24 + body(i).size());
        QCOMPARE(whole.size(), ends.back());
        for (qsizetype size = 0; size <= whole.size(); ++size) {
            write(file("a"), whole.first(size));
            const auto records = openRecords(file("a"));
            QVERIFY(records);
            const auto [count, end] = readThree(*records);
            const auto after = std::ranges::upper_bound(ends, size);
            QCOMPARE(count, int(after - ends.begin()) - 1);
            QCOMPARE(end, ends[std::size_t(count)] == size ? RecordFile::Read::End
                                                           : RecordFile::Read::Torn);
            // It goes on where the last whole record ends.
            QVERIFY(records->cut());
            for (int i = count + 1; i <= 3; ++i)
                QVERIFY(!records->append(quint32(i), body(i)));
            QCOMPARE(bytesOf(file("a")), whole);
        }
    }

    // It does not exist, and still has the name.
    void linkToNothingInTheWay() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        const QString journal = journalOf("a.hbl");
        QVERIFY(QDir().mkpath(QFileInfo(journal).path()));
        write(journal, "no journal");
        QVERIFY(makeLink(file("nowhere"), journal + str(".damaged-1")));
        QCOMPARE(Journal::setAside(folder(), path("a.hbl")), journal + str(".damaged-2"));
        QVERIFY(!QFileInfo::exists(journal));
        QCOMPARE(bytesOf(journal + str(".damaged-2")), QByteArray("no journal"));
        QVERIFY(QFileInfo(journal + str(".damaged-1")).isSymLink());
        QVERIFY(!QFileInfo::exists(file("nowhere")));
    }

    void damagedAnywhere() {
        const QByteArray whole = threeRecords(file("a"));
        const qsizetype last = whole.size() - 24 - body(3).size();
        for (qsizetype i = 0; i < whole.size(); ++i) {
            QByteArray bytes = whole;
            bytes[i] = char(bytes[i] ^ 0x10);
            write(file("a"), bytes);
            const auto records = openRecords(file("a"));
            QVERIFY(records);
            const auto [count, end] = readThree(*records);
            QCOMPARE(count, i < 24 + body(1).size() ? 0 : i < last ? 1 : 2);
            // The last one cannot be told from one that was cut off if its size, the checksum of
            // its bytes or these have changed. If its kind or the header's own checksum has, it
            // is still whole. A kind that is too large is none.
            const qsizetype in = i - last;
            const bool isSeen = in < 0 || in == 4 || (in >= 20 && in < 24);
            QCOMPARE(end, isSeen ? RecordFile::Read::Damaged : RecordFile::Read::Torn);
        }
    }

    // What is behind a gap is not where it was written, but it must be seen all the same.
    void missingOrTwice() {
        const QByteArray whole = threeRecords(file("a"));
        const qsizetype first = 24 + body(1).size();
        const qsizetype second = 24 + body(2).size();
        const auto read = [&](const QByteArray& bytes) {
            write(file("a"), bytes);
            const auto records = openRecords(file("a"));
            return readThree(*records);
        };
        const QByteArray twice = whole.first(first) + whole;
        QCOMPARE(read(twice), std::pair(1, RecordFile::Read::Damaged));
        QCOMPARE(read(whole.sliced(1)), std::pair(0, RecordFile::Read::Damaged));
        for (qsizetype n = 1; n < second; ++n) {
            const QByteArray shorter = whole.first(first) + whole.sliced(first + n);
            QCOMPARE(read(shorter), std::pair(1, RecordFile::Read::Damaged));
        }
        // The last one twice. If it is cut off, it is not a record, nor is what is inside it.
        QCOMPARE(read(whole + whole.sliced(first + second)),
                 std::pair(3, RecordFile::Read::Damaged));
        QCOMPARE(read(whole + whole.sliced(first + second).chopped(1)),
                 std::pair(3, RecordFile::Read::Torn));
    }

    // As above, but the hole is right in front of the last record, which was acknowledged too.
    // One that a crash has cut off is shorter than its header says, and this one is whole.
    void missingBeforeTheLast() {
        const QByteArray whole = threeRecords(file("a"));
        const qsizetype first = 24 + body(1).size();
        write(file("a"), whole.first(first) + whole.sliced(first + 24 + body(2).size()));
        {
            const auto records = openRecords(file("a"));
            const auto found = readThree(*records);
            QCOMPARE(found, std::pair(1, RecordFile::Read::Damaged));
        }

        // The same in a journal: without the start of a command, its commit is not at its place.
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        QCOMPARE(open.random(1), QString());
        const qsizetype from = bytesOf(journalOf("a.hbl")).size();
        open.journal->begin(str("test.random"), {{str("seed"), 2}});
        const qsizetype to = bytesOf(journalOf("a.hbl")).size();
        QVERIFY(open.session->run(str("test.random"), {{str("seed"), 2}}, Author::Gui, 1, &open));
        QCOMPARE(open.session->revision(), 2);
        open.journal.reset();
        QByteArray bytes = bytesOf(journalOf("a.hbl"));
        QVERIFY(to > from && bytes.size() > to);
        write(journalOf("a.hbl"), bytes.remove(from, to - from));
        QCOMPARE(codeOfFind("a.hbl"), str("damaged"));
    }

    // What a crash cut off is no damage, whatever the bytes in it look like. These are the
    // coordinates x = 10.00000057, y = 0 and a radius of 4 of an ordinary circle.
    void likeARecordInside() {
        QByteArray inside(24, '\0');
        qToLittleEndian(quint64(0x402400004c4a4248), inside.data());
        qToLittleEndian(std::bit_cast<quint64>(4.0), inside.data() + 16);
        {
            auto made = RecordFile::create(file("a"));
            QVERIFY(made.index() == 0);
            QVERIFY(!std::get<0>(made)->append(1, body(1)));
            QVERIFY(!std::get<0>(made)->append(2, "before" + inside + "after"));
        }
        write(file("a"), bytesOf(file("a")).chopped(1));
        const auto records = openRecords(file("a"));
        const auto found = readThree(*records);
        QCOMPARE(found, std::pair(1, RecordFile::Read::Torn));
    }

    // A power cut can leave a file that has its size, but reads as zeros from some place on.
    void zerosAtTheEnd() {
        const QByteArray whole = threeRecords(file("a"));
        QList<qsizetype> damaged;
        for (qsizetype cut = 0; cut < whole.size(); ++cut) {
            write(file("a"), whole.first(cut) + QByteArray(whole.size() - cut, '\0'));
            const auto records = openRecords(file("a"));
            if (readThree(*records).second == RecordFile::Read::Damaged)
                damaged.append(cut);
        }
        QCOMPARE(damaged, QList<qsizetype>());
    }
    // In UTF-16 the two letters are the mark of a record, and what follows the name of a black,
    // hidden layer is zeros.
    void layerNamedLikeARecord() {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        QCOMPARE(open.run("layer.add", {{str("sheet"), str("s1")},
                                        {str("name"), QString(QChar(0x4248)) + QChar(0x4c4a)},
                                        {str("colour"), str("#000000")}}),
                 QString());
        QCOMPARE(open.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}),
                 QString());
        open.journal.reset();
        write(journalOf("a.hbl"), bytesOf(journalOf("a.hbl")).chopped(1));
        QCOMPARE(codeOfFind("a.hbl"), str("found"));
    }
    // The bytes behind the gap are more than are read at once.
    void largeBehindAGap() {
        const QByteArray large((qsizetype(9) << 20) + 5, 'x');
        {
            auto made = RecordFile::create(file("a"));
            QVERIFY(made.index() == 0);
            QVERIFY(!std::get<0>(made)->append(1, body(1)));
            QVERIFY(!std::get<0>(made)->append(2, large));
        }
        QByteArray bytes = bytesOf(file("a")).sliced(1);
        for (const bool isWhole : {true, false}) {
            if (!isWhole)
                bytes.back() = 'y';
            write(file("a"), bytes);
            const auto records = openRecords(file("a"));
            FileRecord record;
            QCOMPARE(records->read(record),
                     isWhole ? RecordFile::Read::Damaged : RecordFile::Read::Torn);
        }
    }

    void movesAndGoes() {
        auto made = RecordFile::create(file("a"));
        QVERIFY(made.index() == 0);
        RecordFile& records = *std::get<0>(made);
        QVERIFY(RecordFile::create(file("a")).index() == 1);
        QCOMPARE(std::get<1>(RecordFile::open(file("b"))), RecordFile::Problem::Missing);
#ifndef Q_OS_WIN // where the registration of the host is the lock, and folders have the rights
        QCOMPARE(std::get<1>(RecordFile::open(file("a"))), RecordFile::Problem::Busy);
        QCOMPARE(QFile::permissions(file("a")) & (QFile::ReadGroup | QFile::ReadOther),
                 QFile::Permissions());
#endif
        QVERIFY(!records.append(1, body(1)));
        write(file("b"), "x");
        QVERIFY(!records.moveTo(file("b"), false));
        QVERIFY(QFileInfo::exists(file("a")));
        QVERIFY(records.moveTo(file("b"), true));
        QVERIFY(!QFileInfo::exists(file("a")));
        QVERIFY(!records.append(2, body(2)) && records.sync());
#ifndef Q_OS_WIN
        QCOMPARE(std::get<1>(RecordFile::open(file("b"))), RecordFile::Problem::Busy);
#endif
        QVERIFY(records.remove());
        QVERIFY(!QFileInfo::exists(file("b")));
        QVERIFY(records.append(3, body(3)).has_value());
    }

    // ---- Projects as bytes

    void numbersAndTexts() {
        Project project = test::emptyProject();
        project.name = QString::fromUtf8("Stalčius ✂ 🪚");
        project.name += QChar(0);
        for (const double x : {0.1, -0.0, 1e-308, 1.0 / 3.0, 123456.789012345}) {
            QVERIFY(insertObject(project, str("l1"), 9999,
                                 test::square(test::nextId(project, IdKind::Object), x, 1e-9)));
        }
        const QByteArray bytes = io::projectBytes(project);
        const auto back = io::projectFrom(bytes);
        QVERIFY(back && sameContent(project, *back) && back->next == project.next);
        QCOMPARE(io::projectBytes(*back), bytes);
        // No shorter one is a project, and no longer one.
        for (qsizetype size = 0; size < bytes.size(); ++size)
            QVERIFY(!io::projectFrom(bytes.first(size)));
        QVERIFY(!io::projectFrom(bytes + '\0'));
    }

    // Whatever comes back can be written again, and nothing crashes.
    void anyBytes() {
        std::mt19937 random(7);
        Project project = test::emptyProject();
        for (int i = 0; i < 60; ++i)
            test::randomEdit(project, random);
        const QByteArray bytes = io::projectBytes(project);
        for (int i = 0; i < 20000; ++i) {
            QByteArray other = bytes;
            for (int n = 1 + int(random() % 3); n > 0; --n)
                other[qsizetype(random() % std::size_t(other.size()))] = char(random() % 256);
            if (const auto read = io::projectFrom(other)) {
                static_cast<void>(problems(*read));
                static_cast<void>(io::projectBytes(*read));
            }
            static_cast<void>(io::commitFrom(other));
        }
    }

    // ---- The journal

    void nothingWithoutAnEdit() {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        QCOMPARE(open.run("project.undo"), str("no_history"));
        QVERIFY(!QFileInfo::exists(file("state")));
        QCOMPARE(codeOfWay("a.hbl"), QString());
        QCOMPARE(open.random(1), QString());
        QVERIFY(QFileInfo::exists(journalOf("a.hbl")));
#ifdef Q_OS_WIN // where the registration is the lock, and nobody is registered here
        QCOMPARE(codeOfWay("a.hbl"), str("recovery_required"));
#else
        QCOMPARE(codeOfWay("a.hbl"), str("busy"));
        QCOMPARE(codeOfFind("a.hbl"), str("busy"));
#endif
        open.journal->remove();
        QVERIFY(!QFileInfo::exists(journalOf("a.hbl")));
        // It comes back with the next edit, and with everything before.
        QCOMPARE(open.random(2), QString());
        open.journal.reset();
        const auto found = find("a.hbl");
        QVERIFY(found && found.value());
        QVERIFY(same(open.session->history(), found.value()->session->history()));
    }

    // Edits, undo and redo in any order, with a crash now and then.
    void crashesNowAndThen_data() {
        QTest::addColumn<int>("seed");
        for (int seed = 1; seed <= 8; ++seed)
            QTest::addRow("%d", seed) << seed;
    }
    void crashesNowAndThen() {
        QFETCH(int, seed);
        std::mt19937 random(static_cast<unsigned>(seed));
        auto open = std::make_unique<Open>(m_registry, folder(), SavedFile{path("a.hbl"), {}, {}});
        for (int i = 0; i < 300; ++i) {
            switch (random() % 8) {
            case 0:
            case 1:
                open->run("project.undo");
                break;
            case 2:
                open->run("project.redo");
                break;
            case 3:
                open->run("layer.rename", {{str("id"), str("none")}, {str("name"), str("x")}});
                break;
            default:
                QCOMPARE(open->random(int(random() % 100000)), QString());
            }
            if (open->session->revision() == 0 || random() % 20 != 0)
                continue;
            open->journal.reset();
            auto found = find("a.hbl");
            QVERIFY(found && found.value());
            QVERIFY(same(open->session->history(), found.value()->session->history()));
            QCOMPARE(found.value()->interrupted, QString());
            open = std::make_unique<Open>(*std::move(found).value());
        }
    }

    // What is whole counts. With the last record in pieces, everything before it.
    // In halves, so that they can run at the same time: a disk on which opening a file takes long
    // needs minutes for them.
    void crashAtAnyEvenByte() { crashAtEverySecondByte(0); }
    void crashAtAnyOddByte() { crashAtEverySecondByte(1); }
    void damagedAtAnyEvenByte() { damagedAtEverySecondByte(0); }
    void damagedAtAnyOddByte() { damagedAtEverySecondByte(1); }

    void otherVersion() {
        QVERIFY(!folder().make());
        {
            auto made = RecordFile::create(journalOf("a.hbl"));
            QVERIFY(made.index() == 0);
            const QCborMap start{{str("format"), 1000},
                                 {str("key"), path("a.hbl").key()},
                                 {str("file"), file("a.hbl")}};
            QVERIFY(!std::get<0>(made)->append(1, start.toCborValue().toCbor()));
            QVERIFY(!std::get<0>(made)->append(77, "of the future"));
        }
        const QByteArray bytes = bytesOf(journalOf("a.hbl"));
        QCOMPARE(codeOfFind("a.hbl"), str("other_version"));
        QCOMPARE(codeOfWay("a.hbl"), str("recovery_required"));
        QCOMPARE(bytesOf(journalOf("a.hbl")), bytes);
    }

    // What the version before wrote, which knew no text along a curve and is the same otherwise.
    void versionBefore() {
        const auto written = [&](int format) {
            {
                Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
                for (int seed = 1; seed < 4; ++seed)
                    QCOMPARE(open.random(seed), QString());
                m_before = open.session->history();
            }
            std::vector<FileRecord> records;
            {
                auto opened = RecordFile::open(journalOf("a.hbl"));
                QVERIFY(opened.index() == 0);
                FileRecord record;
                while (std::get<0>(opened)->read(record) == RecordFile::Read::Record)
                    records.push_back(record);
            }
            QVERIFY(records.size() > 3 && QFile::remove(journalOf("a.hbl")));
            QCborMap start = QCborValue::fromCbor(records[0].bytes).toMap();
            QCOMPARE(start[str("format")].toInteger(), 2);
            start[str("format")] = format;
            records[0].bytes = start.toCborValue().toCbor();
            auto made = RecordFile::create(journalOf("a.hbl"));
            QVERIFY(made.index() == 0);
            for (const FileRecord& record : records)
                QVERIFY(!std::get<0>(made)->append(record.kind, record.bytes));
        };
        // The list of what is unsaved must see the same as the one who recovers it.
        const auto stateNow = [this] {
            const auto glance = Journal::glance(journalOf("a.hbl"));
            return glance ? glance->state : Journal::Glance::State::Damaged;
        };
        const auto formatNow = [this]() -> qint64 {
            // Not opened, as the journal that is in use keeps others out.
            const auto file = RecordFile::look(journalOf("a.hbl"));
            FileRecord record;
            if (!file || file->read(record) != RecordFile::Read::Record)
                return -1;
            return QCborValue::fromCbor(record.bytes).toMap().value(str("format")).toInteger();
        };
        written(1);
        if (QTest::currentTestFailed())
            return;
        QCOMPARE(stateNow(), Journal::Glance::State::Unsaved);
        {
            auto found = find("a.hbl");
            QVERIFY(found && found.value());
            QVERIFY(same(m_before, found.value()->session->history()));
            // The next commit can hold what that version does not know, so it must not read it.
            QCOMPARE(formatNow(), 1);
            Open again(*std::move(found).value());
            QCOMPARE(again.random(4), QString());
            m_before = again.session->history();
            again.journal.reset();
            QCOMPARE(formatNow(), 2);
        }
        {
            auto found = find("a.hbl");
            QVERIFY(found && found.value());
            QVERIFY(same(m_before, found.value()->session->history()));
        }
        QVERIFY(QFile::remove(journalOf("a.hbl")));
        for (const int format : {0, 3}) {
            written(format);
            if (QTest::currentTestFailed())
                return;
            QCOMPARE(codeOfFind("a.hbl"), str("other_version"));
            QCOMPARE(stateNow(), Journal::Glance::State::OtherVersion);
            QVERIFY(QFile::remove(journalOf("a.hbl")));
        }
    }

    // The one that was running is told, and has done nothing.
    void interrupted() {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        QCOMPARE(open.random(1), QString());
        open.journal->begin(str("layer.rename"), {{str("id"), str("l1")}});
        open.journal.reset();
        auto found = find("a.hbl");
        QVERIFY(found && found.value());
        QCOMPARE(found.value()->interrupted, str("layer.rename"));
        QCOMPARE(found.value()->session->revision(), 1);
        Open again(*std::move(found).value());
        QCOMPARE(again.random(2), QString());
        again.journal.reset();
        QCOMPARE(find("a.hbl").value()->interrupted, QString());
    }

    // Until it has been told, and not again after that.
    void interruptedOnce() {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        QCOMPARE(open.random(1), QString());
        open.journal->begin(str("layer.rename"), {{str("id"), str("l1")}});
        open.journal.reset();
        QCOMPARE(find("a.hbl").value()->interrupted, str("layer.rename"));
        auto found = find("a.hbl");
        auto told = std::move(found).value();
        QCOMPARE(told->interrupted, str("layer.rename"));
        told->journal->ended();
        told->journal.reset();
        QCOMPARE(find("a.hbl").value()->interrupted, QString());
        QCOMPARE(find("a.hbl").value()->session->revision(), 1);
    }

    // ---- Around a save

    void saves() {
        write(file("a.hbl"), "old");
        const QByteArray old = io::fileHash(file("a.hbl")).value();
        auto open = std::make_unique<Open>(m_registry, folder(),
                                           SavedFile{path("a.hbl"), old, std::int64_t(0)});
        QCOMPARE(open->random(1), QString());
        const QByteArray fresh = io::contentHash("new");
        const auto crash = [&] {
            open->journal.reset();
            auto found = find("a.hbl");
            open = std::make_unique<Open>(*std::move(found).value());
        };
        const auto unconfirmed = [&]() -> std::optional<bool> {
            open->journal.reset();
            auto found = find("a.hbl");
            auto& project = *found.value();
            const std::optional<bool> took =
                project.unconfirmed ? std::optional(project.unconfirmed->hasTakenPlace())
                                    : std::nullopt;
            const bool hasUnsaved = project.hasUnsaved();
            open = std::make_unique<Open>(*std::move(found).value());
            return took && *took == hasUnsaved ? std::nullopt : took;
        };
        // Not replaced.
        open->journal->saving({path("a.hbl"), fresh, 1});
        QCOMPARE(unconfirmed(), std::optional(false));
        open->journal->withdraw();
        QCOMPARE(unconfirmed(), std::nullopt);
        QCOMPARE(open->journal->file().hash, std::optional(old));
        // Refused.
        open->journal->saving({path("a.hbl"), fresh, 1});
        open->journal->notSaved();
        QCOMPARE(unconfirmed(), std::nullopt);
        // Replaced, but not confirmed.
        open->journal->saving({path("a.hbl"), fresh, 1});
        write(file("a.hbl"), "new");
        QCOMPARE(unconfirmed(), std::optional(true));
        QVERIFY(open->journal->confirm(path("a.hbl"), {path("a.hbl").key(), {}, fresh, 1}));
        crash();
        QCOMPARE(open->journal->file().hash, std::optional(fresh));
        QCOMPARE(open->journal->file().revision, std::optional<std::int64_t>(1));
        // Nothing to recover then.
        open->journal.reset();
        QCOMPARE(codeOfWay("a.hbl"), QString());
        QVERIFY(!QFileInfo::exists(journalOf("a.hbl")));
    }

    void savesElsewhere() {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        QCOMPARE(open.random(1), QString());
        const QByteArray hash = io::contentHash("new");
        const ProjectPath target = path("b.hbl");
        open.journal->saving({target, hash, 1});
        write(file("b.hbl"), "new");
        // A crash now: the old path still offers it, and the new one is a file like others.
        const QByteArray between = bytesOf(journalOf("a.hbl"));
        open.journal->saved();
        QVERIFY(!QFileInfo::exists(journalOf("a.hbl")));
        QVERIFY(QFileInfo::exists(journalOf("b.hbl")));
        // Who still knows it by the old path can find it, until it is changed again.
        const auto from = [this](const char* name) {
            return Journal::movedFrom(folder(), path(name));
        };
        QCOMPARE(from("a.hbl"), QStringList{target.toPass()});
        QCOMPARE(from("b.hbl"), QStringList());
        QCOMPARE(open.random(2), QString());
        QCOMPARE(from("a.hbl"), QStringList());
        open.journal.reset();
        {
            const auto found = find("b.hbl");
            QVERIFY(found && found.value() && found.value()->hasUnsaved());
            QVERIFY(!found.value()->unconfirmed);
            QCOMPARE(found.value()->journal->file().hash, std::optional(hash));
            QCOMPARE(found.value()->journal->file().revision, std::optional<std::int64_t>(1));
        }
        // It was renamed, but the last record is missing.
        write(journalOf("b.hbl"), between);
        {
            const auto found = find("b.hbl");
            QVERIFY(found && found.value() && !found.value()->hasUnsaved());
            QCOMPARE(found.value()->journal->file().hash, std::optional(hash));
        }
        QCOMPARE(from("a.hbl"), QStringList{target.toPass()});
        // Not renamed. It cannot go where another one is.
        write(journalOf("a.hbl"), between);
        {
            const auto found = find("a.hbl");
            QVERIFY(found && found.value() && found.value()->hasUnsaved());
            const auto save = found.value()->unconfirmed;
            QVERIFY(save && save->hasTakenPlace());
            QCOMPARE(save->key, target.key());
            QVERIFY(!found.value()->journal->confirm(target, *save));
            QVERIFY(QFile::remove(journalOf("b.hbl")));
            QVERIFY(found.value()->journal->confirm(target, *save));
        }
        QCOMPARE(codeOfFind("a.hbl"), QString());
        QCOMPARE(codeOfFind("b.hbl"), str("found"));
        // Under a name that never was its own it does not count.
        QVERIFY(QFile::copy(journalOf("b.hbl"), journalOf("c.hbl")));
        QCOMPARE(codeOfFind("c.hbl"), str("damaged"));
    }

    // The same project was saved elsewhere twice, and both times the program ended behind it.
    void savesElsewhereTwice() {
        const QByteArray hash = io::contentHash("new");
        for (const char* name : {"b.hbl", "c.hbl"}) {
            Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
            QCOMPARE(open.random(1), QString());
            open.journal->saving({path(name), hash, 1});
            write(file(name), "new");
            open.journal->saved();
        }
        const auto setAge = [this](const char* name, int days) {
            QFile journal(journalOf(name));
            return journal.open(QFile::ReadWrite) &&
                   journal.setFileTime(QDateTime::currentDateTime().addDays(-days),
                                       QFileDevice::FileModificationTime);
        };
        const QString b = path("b.hbl").toPass();
        const QString c = path("c.hbl").toPass();
        QVERIFY(setAge("b.hbl", 2) && setAge("c.hbl", 1));
        QCOMPARE(Journal::movedFrom(folder(), path("a.hbl")), (QStringList{c, b}));
        QVERIFY(setAge("c.hbl", 3));
        QCOMPARE(Journal::movedFrom(folder(), path("a.hbl")), (QStringList{b, c}));
    }

    // ---- When it cannot be written

    void unsafeFolder() {
        QVERIFY(QDir().mkpath(file("state/hobelcam/recovery")));
        QVERIFY(QFile::setPermissions(file("state/hobelcam/recovery"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                                          QFile::ReadOther | QFile::ExeOther));
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        QCOMPARE(open.random(1), str("write_failed"));
        QCOMPARE(open.session->revision(), 0);
        QVERIFY(QDir(file("state/hobelcam/recovery")).isEmpty());
        QVERIFY(QDir().rmdir(file("state/hobelcam/recovery")));
        QCOMPARE(open.random(1), QString());
        open.journal.reset();
        QVERIFY(same(open.session->history(), find("a.hbl").value()->session->history()));
    }

    void noFolder() {
        Open open(m_registry, JournalFolder(QString()), {path("a.hbl"), {}, {}});
        QCOMPARE(open.random(1), str("write_failed"));
        QCOMPARE(open.session->revision(), 0);
    }

    // Steps that nobody can redo any more do not stay for ever.
    void staysSmall() {
        Open open(m_registry, folder(), {path("a.hbl"), {}, {}});
        const QJsonObject megabyte{{str("size"), 500 * 1000}};
        qint64 largest = 0;
        for (int i = 0; i < 100; ++i) {
            QCOMPARE(open.run("test.name", megabyte), QString());
            QCOMPARE(open.run("project.undo"), QString());
            largest = std::max(largest, QFileInfo(journalOf("a.hbl")).size());
        }
        QVERIFY2(largest > qint64(30) << 20 && largest < qint64(40) << 20,
                 qPrintable(QString::number(largest)));
        open.journal.reset();
        QVERIFY(same(open.session->history(), find("a.hbl").value()->session->history()));
        QCOMPARE(QDir(file("state/hobelcam/recovery")).entryList(QDir::Files).size(), 1);
    }
};

HOBEL_PARTS_TEST_MAIN(JournalTest)
#include "tst_journal.moc"
