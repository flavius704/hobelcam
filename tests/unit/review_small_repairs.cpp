// SPDX-License-Identifier: EUPL-1.2
// Review of M1-104, M1-96 and M1-101: what stands where a damaged journal is to go, whom a search
// for a host blames, and paths that a system takes for another file.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc/system_path.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
#include "hobel/file_writer.h"
#include "hobel/journal.h"
#include "hobel/mcp_roots.h"
#include "proto/host_finder.h"
#include "proto/registry.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

using namespace hobel;
using namespace hobel::doc;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;
using host::Journal;
using host::JournalFolder;
using proto::HostFinder;
using proto::PathLock;
using proto::ProjectPath;

namespace {

// Past Qt, which would change a name with a dot at its end on Windows.
bool put(const QString& path, const QByteArray& bytes) {
    std::error_code failed;
    std::filesystem::create_directories(systemPath(path).parent_path(), failed);
    std::FILE* file = nullptr;
#ifdef Q_OS_WIN
    file = ::_wfopen(systemPath(path).c_str(), L"wb");
#else
    file = std::fopen(systemPath(path).c_str(), "wb");
#endif
    if (!file)
        return false;
    const bool isWhole = std::fwrite(bytes.constData(), 1, std::size_t(bytes.size()), file) ==
                         std::size_t(bytes.size());
    return std::fclose(file) == 0 && isWhole;
}

QByteArray content(const QString& path) {
    std::FILE* file = nullptr;
#ifdef Q_OS_WIN
    file = ::_wfopen(systemPath(path).c_str(), L"rb");
#else
    file = std::fopen(systemPath(path).c_str(), "rb");
#endif
    if (!file)
        return "none";
    QByteArray bytes(100000, '\0');
    bytes.resize(qsizetype(std::fread(bytes.data(), 1, std::size_t(bytes.size()), file)));
    std::fclose(file);
    return bytes;
}

// A line as long as the name says, so that the answer tells which file was read.
QByteArray svg(int length) {
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100mm\" height=\"50mm\" "
           "viewBox=\"0 0 100 50\"><path d=\"M10 10h" +
           QByteArray::number(length) + "\"/></svg>";
}

struct Admit : RunWatch {
    bool isCancelled() const override { return false; }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

// A project that is open, as the host has it.
struct Open final : Admit {
    Session session;
    Journal journal;
    Open(const Registry& commands, const JournalFolder& folder, const ProjectPath& path)
        : session(commands, test::emptyProject()), journal(folder, {path, {}, {}}) {}
    std::optional<Error> record(const Commit& commit) override {
        return journal.commit(commit, session.history());
    }
    QString add() {
        const auto reply =
            session.run(u"sheet.add"_s, {{u"name"_s, u"Second"_s}}, Author::Gui, 1, this);
        return reply ? QString() : reply.error().code + u' ' + reply.error().message;
    }
};

} // namespace

class ReviewSmallRepairs : public QObject {
    Q_OBJECT

    std::optional<QTemporaryDir> m_dir;
    Registry m_commands;

    QString path(const QString& name) const { return m_dir->filePath(name); }
    JournalFolder folder() const { return JournalFolder(path(u"state/recovery"_s)); }
    ProjectPath project() const {
        const QString file = path(u"job.hbl"_s);
        return ProjectPath::of(file, QFileInfo::exists(file) ? ProjectPath::For::Existing
                                                             : ProjectPath::For::New)
            .value();
    }
    QString journal() const { return folder().file(project().key()); }

    proto::Registry registry() const {
        return proto::Registry::open(path(u"registry"_s), proto::socketRules()).value();
    }
    // "code message" of the failure, or "found".
    mutable QString m_hint; // of the last refusal
    QString look(const ProjectPath& project, proto::Mode mode,
                 const std::function<void()>& later = {},
                 proto::FindTimes times = {.total = 2000ms}) const {
        HostFinder finder(registry(), project, proto::Role::Cli, mode,
                          QStringLiteral(HOBEL_STUB_HOST), times);
        QString result;
        connect(&finder, &HostFinder::found, &finder, [&] { result = u"found"_s; });
        connect(&finder, &HostFinder::failed, &finder, [&](const Error& error) {
            result = error.code + u' ' + error.message;
            m_hint = error.hint;
        });
        finder.start();
        if (later)
            QTimer::singleShot(700ms, &finder, later);
        [&] { QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 15000); }();
        return result;
    }
    int starts() const {
        QFile log(path(u"starts"_s));
        return log.open(QIODevice::ReadOnly) ? int(log.readAll().count('\n')) : 0;
    }

    // How wide the drawing is, or the code of the refusal.
    QString import(const QString& file) const {
        Session session(m_commands, test::emptyProject());
        const auto reply = session.run(u"project.import"_s,
                                       {{u"sheet"_s, u"s1"_s}, {u"file"_s, file}}, Author::Mcp);
        if (!reply)
            return reply.error().code;
        const QJsonObject value = reply.value().value;
        return QString::number(value.value(u"max"_s)[0].toDouble() -
                               value.value(u"min"_s)[0].toDouble());
    }
    QString exportTo(const QString& file) const {
        Project p = test::emptyProject();
        p.sheets = {
            test::sheet(u"s1"_s, u"Front"_s,
                        {test::layer(u"l1"_s, u"Cut"_s, {test::square(u"v1"_s, 10, 20, 5)})})};
        p.next = {2, 2, 2};
        Session session(m_commands, p);
        const auto reply = session.run(u"project.export"_s,
                                       {{u"sheet"_s, u"s1"_s},
                                        {u"file"_s, file},
                                        {u"format"_s, u"svg"_s},
                                        {u"overwrite"_s, true}},
                                       Author::Mcp);
        return reply ? u"done"_s : reply.error().code;
    }

private slots:
    void initTestCase() {
        QVERIFY(addStructureCommands(m_commands));
        QVERIFY(addImportCommand(m_commands, host::readDrawing));
        QVERIFY(addExportCommand(m_commands, host::writeDrawing));
    }
    void init() {
        m_dir.emplace();
        QVERIFY(m_dir->isValid());
        qputenv("HOBEL_STUB_REGISTRY", path(u"registry"_s).toUtf8());
        qputenv("HOBEL_STUB_LOG", path(u"starts"_s).toUtf8());
        qunsetenv("HOBEL_STUB_FAULT");
    }
    // Qt cannot remove names with a dot or blank at the end on Windows.
    void cleanup() {
        std::error_code ignored;
        for (const QString& name :
             {u"sub./part.svg"_s, u"sub."_s, u"sub /part.svg"_s, u"sub "_s, u"sub/part.svg."_s,
              u"up./a/part.svg"_s, u"up./a"_s, u"up."_s, u"three.../part.svg"_s, u"three..."_s})
            std::filesystem::remove(systemPath(path(name)), ignored);
    }

    // ---- M1-104

#ifndef Q_OS_WIN
    // All that can have the name, one after the other.
    void anythingInTheWay() {
        QVERIFY(put(journal(), "damaged"));
        const QString at = journal() + u".damaged-"_s;
        QVERIFY(QFile::link(path(u"nowhere"_s), at + u'1'));
        QVERIFY(QFile::link(at + u'2', at + u'2')); // leads to itself
        QVERIFY(put(at + u'3', "older"));
        QVERIFY(QDir().mkdir(at + u'4'));
        QVERIFY(QFile::link(at + u'3', at + u'5'));
        QVERIFY(QFile::link(path(u"no/folder"_s), at + u'6'));
        QCOMPARE(Journal::setAside(folder(), project()), at + u'7');
        QCOMPARE(content(at + u'7'), "damaged");
        QVERIFY(!QFileInfo(at + u'7').isSymLink());
        QCOMPARE(content(at + u'3'), "older");
        for (const int link : {1, 2, 5, 6})
            QVERIFY(QFileInfo(at + QString::number(link)).isSymLink());
        QVERIFY(!QFileInfo::exists(path(u"nowhere"_s)));
        QVERIFY(!QFileInfo::exists(journal()));
    }

    // It has to end, and what is there stays.
    void noNumberIsFree() {
        QVERIFY(put(journal(), "damaged"));
        for (int i = 1; i < 1000; ++i)
            QVERIFY(QFile::link(path(u"nowhere"_s), journal() + u".damaged-%1"_s.arg(i)));
        QVERIFY(!Journal::setAside(folder(), project()));
        QCOMPARE(content(journal()), "damaged");
        QVERIFY(!QFileInfo::exists(path(u"nowhere"_s)));
    }

    void folderThatCannotBeChanged() {
        QVERIFY(put(journal(), "damaged"));
        const QString in = QFileInfo(journal()).path();
        QVERIFY(QFile::link(path(u"nowhere"_s), journal() + u".damaged-1"_s));
        QVERIFY(QFile::setPermissions(in, QFile::ReadOwner | QFile::ExeOwner));
        QFile probe(in + u"/probe"_s);
        const bool isRoot = probe.open(QIODevice::WriteOnly);
        const auto aside = Journal::setAside(folder(), project());
        QVERIFY(QFile::setPermissions(in, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        if (isRoot)
            QSKIP("Everything can be changed here.");
        QVERIFY(!aside);
        QCOMPARE(content(journal()), "damaged");
    }

    // What waits under the name of the new journal goes along or stays. It is never lost.
    void newOneBesideIt() {
        QVERIFY(put(journal(), "damaged"));
        QVERIFY(put(journal() + u".new"_s, "newer"));
        const QString first = journal() + u".damaged-1"_s;
        QVERIFY(QFile::link(path(u"nowhere"_s), first + u".new"_s));
        QCOMPARE(Journal::setAside(folder(), project()), first);
        QCOMPARE(content(first), "damaged");
        QCOMPARE(content(journal() + u".new"_s), "newer");
        QVERIFY(QFileInfo(first + u".new"_s).isSymLink());
    }

    // The same search, for what a crash left under the name of the new journal. If it stays there,
    // no edit is taken any more.
    void editsGoOn() {
        const QString left = journal() + u".new"_s;
        QVERIFY(!folder().make()); // with the rights that it asks for
        QVERIFY(put(left, "no journal, and longer than the head of a record is"));
        QVERIFY(QFile::link(path(u"nowhere"_s), left + u".damaged-1"_s));
        Open open(m_commands, folder(), project());
        QCOMPARE(open.add(), QString());
        QVERIFY(QFileInfo(journal()).size() > 0);
        QVERIFY(content(left + u".damaged-2"_s).startsWith("no journal"));
    }
#endif

    // ---- M1-96

    void slowInEveryMode_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("open") << int(proto::Mode::Open);
        QTest::newRow("new") << int(proto::Mode::New);
        QTest::newRow("recover") << int(proto::Mode::Recover);
    }
    void slowInEveryMode() {
        QFETCH(const int, mode);
        if (mode != int(proto::Mode::New))
            QVERIFY(put(path(u"job.hbl"_s), {}));
        qputenv("HOBEL_STUB_FAULT", "slow");
        QCOMPARE(look(project(), proto::Mode(mode)),
                 u"busy The project takes too long to start."_s);
        QCOMPARE(starts(), 1);
    }

    // The record of a host that was killed is nobody to look for.
    void slowAfterACrash() {
        QVERIFY(put(path(u"job.hbl"_s), {}));
        {
            HostFinder first(registry(), project(), proto::Role::Cli, proto::Mode::Open,
                             QStringLiteral(HOBEL_STUB_HOST));
            bool isFound = false;
            connect(&first, &HostFinder::found, &first, [&] { isFound = true; });
            first.start();
            QTRY_VERIFY_WITH_TIMEOUT(isFound, 15000);
            auto host = first.take();
            QVERIFY(host.process);
            host.process->kill();
            QVERIFY(host.process->waitForFinished(10000));
        }
        QVERIFY(registry().find(project()).value());
        qputenv("HOBEL_STUB_FAULT", "slow");
        QCOMPARE(look(project(), proto::Mode::Open),
                 u"busy The project takes too long to start."_s);
    }

    // Somebody else is met while the own host is still starting, and refuses.
    void otherWhileTheOwnStarts() {
        QVERIFY(put(path(u"job.hbl"_s), {}));
        QVERIFY(put(path(u"other.hbl"_s), {}));
        const auto other =
            ProjectPath::of(path(u"other.hbl"_s), ProjectPath::For::Existing).value();
        HostFinder first(registry(), other, proto::Role::Cli, proto::Mode::Open,
                         QStringLiteral(HOBEL_STUB_HOST));
        bool isFound = false;
        connect(&first, &HostFinder::found, &first, [&] { isFound = true; });
        first.start();
        QTRY_VERIFY_WITH_TIMEOUT(isFound, 15000);
        const auto host = first.take();
        proto::HostRecord lie = host.host;
        lie.path = project().shared();
        qputenv("HOBEL_STUB_FAULT", "slow");
        const QString result = look(project(), proto::Mode::Open, [&] {
            QFile record(path(u"registry/"_s) + project().key() + u".json"_s);
            if (record.open(QIODevice::WriteOnly) &&
                record.setPermissions(QFile::ReadOwner | QFile::WriteOwner))
                record.write(proto::recordBytes(lie));
        });
        QCOMPARE(starts(), 2);
        QCOMPARE(result, u"busy Another program is using the project."_s);
    }

    // One has the lock. The first own host sees that and ends, the next one is too slow to see it.
    void otherBeforeTheOwnStarts() {
        QVERIFY(put(path(u"job.hbl"_s), {}));
        const auto lock = PathLock::take(registry(), project());
        QVERIFY(lock);
        QTimer watch;
        connect(&watch, &QTimer::timeout, &watch, [&] {
            if (starts() > 0)
                qputenv("HOBEL_STUB_FAULT", "slow");
        });
        watch.start(10ms);
        const QString result = look(project(), proto::Mode::Open, {}, {.total = 6000ms});
        QVERIFY(starts() >= 2);
        QCOMPARE(result, u"busy Another program is using the project."_s);
    }

    // The own one has said who it is and says nothing more. Only what is said, not judged.
    void ownIsSilent() {
        QVERIFY(put(path(u"job.hbl"_s), {}));
        qputenv("HOBEL_STUB_FAULT", "silent");
        const QString result = look(project(), proto::Mode::Open);
        QCOMPARE(result, u"host_silent The project was started, but does not answer."_s);
        QCOMPARE(m_hint, u"Try again."_s); // and not to stop a process that is gone
    }

    // The same in the other ways to start, of which none has a process to stop either.
    void ownIsSilentInEveryMode_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("new") << int(proto::Mode::New);
        QTest::newRow("recover") << int(proto::Mode::Recover);
    }
    void ownIsSilentInEveryMode() {
        QFETCH(const int, mode);
        if (mode != int(proto::Mode::New))
            QVERIFY(put(path(u"job.hbl"_s), {}));
        qputenv("HOBEL_STUB_FAULT", "silent");
        QCOMPARE(look(project(), proto::Mode(mode)),
                 u"host_silent The project was started, but does not answer."_s);
        QCOMPARE(m_hint, u"Try again."_s);
    }

    // Somebody else's host is silent. It stays, so its number has to be told: with nothing started
    // here, and with an own host that is still starting.
    void otherIsSilent_data() {
        QTest::addColumn<bool>("hasOwn");
        QTest::newRow("alone") << false;
        QTest::newRow("beside an own one") << true;
    }
    void otherIsSilent() {
        QFETCH(const bool, hasOwn);
        QVERIFY(put(path(u"job.hbl"_s), {}));
        const QString name = project().toPass();
        QProcess other;
        const auto startOther = [&] {
            auto surroundings = QProcessEnvironment::systemEnvironment();
            surroundings.insert(u"HOBEL_STUB_FAULT"_s, u"silent"_s);
            other.setProcessEnvironment(surroundings);
            other.start(QStringLiteral(HOBEL_STUB_HOST),
                        {u"host"_s, u"--path"_s, name, u"--mode"_s, u"open"_s, u"--starter"_s,
                         proto::randomId()});
        };
        if (!hasOwn) {
            startOther();
            QTRY_VERIFY_WITH_TIMEOUT(registry().find(project()).value().has_value(), 15000);
        }
        qputenv("HOBEL_STUB_FAULT", "slow");
        QTimer watch; // the other one comes when the own one runs already
        connect(&watch, &QTimer::timeout, &watch, [&] {
            if (starts() == 1 && other.state() == QProcess::NotRunning)
                startOther();
        });
        if (hasOwn)
            watch.start(10ms);
        const QString result = look(project(), proto::Mode::Open, {}, {.total = 6000ms});
        watch.stop();
        const auto number = other.processId();
        const bool isLeft = other.state() == QProcess::Running;
        other.kill();
        QVERIFY(other.waitForFinished(10000));
        QCOMPARE(result, u"host_silent The project is open, but its host does not answer."_s);
        QVERIFY(isLeft);
        QCOMPARE(m_hint, u"Wait, or stop the process \"hobel\" with the number %1."_s.arg(number));
        QCOMPARE(starts(), hasOwn ? 2 : 1);
    }

    // ---- M1-101

    // Each file is the one that is named, or none. `sub.` and its neighbour have different ones.
    void readsWhatIsNamed_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("length"); // of the line in that very file
        QTest::newRow("folder with a dot") << u"sub./part.svg"_s << 11;
        QTest::newRow("folder with a blank") << u"sub /part.svg"_s << 12;
        QTest::newRow("file with a dot") << u"sub/part.svg."_s << 13;
        QTest::newRow("further up") << u"up./a/part.svg"_s << 14;
        QTest::newRow("dots") << u"three.../part.svg"_s << 15;
        QTest::newRow("through it and back") << u"sub./../sub/part.svg"_s << 20;
        QTest::newRow("usual") << u"sub/part.svg"_s << 20;
        QTest::newRow("dot inside") << u"su.b/pa.rt.svg"_s << 16;
        QTest::newRow("dot in front") << u".sub/.part.svg"_s << 17;
        QTest::newRow("detour") << u"sub/./../sub/part.svg"_s << 20;
    }
    void makeAll() const {
        for (const auto& [name, length] :
             std::initializer_list<std::pair<QString, int>>{{u"sub./part.svg"_s, 11},
                                                            {u"sub /part.svg"_s, 12},
                                                            {u"sub/part.svg."_s, 13},
                                                            {u"up./a/part.svg"_s, 14},
                                                            {u"three.../part.svg"_s, 15},
                                                            {u"su.b/pa.rt.svg"_s, 16},
                                                            {u".sub/.part.svg"_s, 17},
                                                            {u"sub/part.svg"_s, 20},
                                                            {u"up/a/part.svg"_s, 21},
                                                            {u"three/part.svg"_s, 22}})
            QVERIFY2(put(path(name), svg(length)), qPrintable(name));
        QCOMPARE(content(path(u"sub./part.svg"_s)), svg(11));
        QCOMPARE(content(path(u"sub/part.svg"_s)), svg(20));
    }
    void isNamedOrRefused(const QString& typed, int length) const {
        const QString got = import(typed);
        qInfo().noquote() << typed.section(u'/', -3) << got;
#ifdef Q_OS_WIN
        QVERIFY2(got == QString::number(length) || got == u"invalid_path", qPrintable(got));
#else
        QCOMPARE(got, QString::number(length));
#endif
    }
    void readsWhatIsNamed() {
        QFETCH(const QString, name);
        QFETCH(const int, length);
        makeAll();
        isNamedOrRefused(path(name), length);
#ifdef Q_OS_WIN
        isNamedOrRefused(u"//?/"_s + path(name), length);
        isNamedOrRefused(QDir::toNativeSeparators(u"//?/"_s + path(name)), length);
#endif
    }
    // An agent's paths are looked at before the host sees them.
    void readsWhatAnAgentNames_data() { readsWhatIsNamed_data(); }
    void readsWhatAnAgentNames() {
        QFETCH(const QString, name);
        QFETCH(const int, length);
#ifdef HOBEL_MCP
        makeAll();
        const auto roots = mcp::Roots::of({m_dir->path()});
        QVERIFY(roots);
        for (const QString& typed : {name, path(name)}) {
            const auto real = roots.value().inside(typed);
            if (real)
                isNamedOrRefused(real.value(), length);
            else
                qInfo().noquote() << typed << real.error().code;
        }
#else
        QSKIP("This build has no agent server.");
#endif
    }

    void writesWhatIsNamed_data() {
        QTest::addColumn<bool>("isAgent");
        QTest::newRow("person") << false;
        QTest::newRow("agent") << true;
    }
    void writesWhatIsNamed() {
        QFETCH(const bool, isAgent);
        makeAll();
#ifdef HOBEL_MCP
        const auto roots = mcp::Roots::of({m_dir->path()});
        QVERIFY(roots);
#endif
        for (const QString& name : {u"sub./part.svg"_s, u"sub /part.svg"_s, u"sub/part.svg."_s,
                                    u"up./a/part.svg"_s, u"three.../part.svg"_s}) {
            QString typed = path(name);
            if (isAgent) {
#ifdef HOBEL_MCP
                const auto real = roots.value().inside(typed);
                if (!real)
                    continue;
                typed = real.value();
#else
                QSKIP("This build has no agent server.");
#endif
            }
            qInfo().noquote() << name << exportTo(typed);
        }
        QCOMPARE(content(path(u"sub/part.svg"_s)), svg(20));
        QCOMPARE(content(path(u"up/a/part.svg"_s)), svg(21));
        QCOMPARE(content(path(u"three/part.svg"_s)), svg(22));
    }
};

HOBEL_TEST_MAIN(ReviewSmallRepairs)
#include "review_small_repairs.moc"
