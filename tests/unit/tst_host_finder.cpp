// SPDX-License-Identifier: EUPL-1.2
#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/registry.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QLocalServer>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <vector>

#ifdef Q_OS_UNIX
#include <csignal>
#endif

using namespace hobel;
using namespace hobel::proto;
using hobel::test::canMakeLinks;
using hobel::test::makeLink;
using namespace std::chrono_literals;

namespace {

// One attempt to reach a host, and what became of it.
struct Client {
    std::unique_ptr<HostFinder> finder;
    std::optional<HostConnection> connection;
    std::optional<doc::Error> error;

    bool isDone() const { return connection || error; }
    QString code() const { return error ? error->code : QString(); }
};

} // namespace

class HostFinderTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<QTemporaryDir> m_short;
    SocketRules m_rules;

    QString file(const QString& name) const { return m_dir->path() + u'/' + name; }
    QString registryPath() const { return file(QStringLiteral("registry")); }

    Registry registry() const { return Registry::open(registryPath(), m_rules).value(); }

    ProjectPath project(const QString& name = QStringLiteral("job.hbl")) const {
        QFile made(file(name));
        if (!made.exists() && !made.open(QIODevice::WriteOnly))
            qFatal("cannot create the project");
        return ProjectPath::of(file(name), ProjectPath::For::Existing).value();
    }

    int starts() const {
        QFile log(qEnvironmentVariable("HOBEL_STUB_LOG"));
        return log.open(QIODevice::ReadOnly) ? int(log.readAll().count('\n')) : 0;
    }

    std::unique_ptr<Client> look(const ProjectPath& path, Mode mode = Mode::Open,
                                 FindTimes times = {},
                                 const QString& program = QStringLiteral(HOBEL_STUB_HOST)) const {
        auto client = std::make_unique<Client>();
        client->finder =
            std::make_unique<HostFinder>(registry(), path, Role::Cli, mode, program, times);
        connect(client->finder.get(), &HostFinder::found, client->finder.get(),
                [c = client.get()] { c->connection.emplace(c->finder->take()); });
        connect(client->finder.get(), &HostFinder::failed, client->finder.get(),
                [c = client.get()](const doc::Error& error) { c->error = error; });
        client->finder->start();
        return client;
    }

    // Until all hosts of a test have ended by themselves.
    void leave(Client& client) const {
        if (!client.connection)
            return;
        auto process = std::move(client.connection->process);
        client.connection.reset();
        if (process && process->state() != QProcess::NotRunning)
            QVERIFY(process->waitForFinished(10000));
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        m_short = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid() && m_short->isValid());
        // QTemporaryDir may be a link, and /tmp is one on macOS.
        m_rules = socketRules();
        qputenv("HOBEL_STUB_REGISTRY", registryPath().toUtf8());
        qputenv("HOBEL_STUB_LOG", file(QStringLiteral("starts")).toUtf8());
        qunsetenv("HOBEL_STUB_FAULT");
        qunsetenv("HOBEL_STUB_LONGEST");
        qunsetenv("HOBEL_STUB_SHORT");
    }

    void startsAndFinds() {
        const ProjectPath path = project();
        const auto first = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(first->isDone(), 15000);
        QVERIFY2(first->connection, qPrintable(first->error ? first->error->message : QString()));
        HostConnection& one = *first->connection;
        QCOMPARE(one.hello.isReady, false);
        QCOMPARE(one.hello.isOwner, true);
        QCOMPARE(one.hello.revision, 0);
        QCOMPARE(one.hello.minor, kMinor);
        QCOMPARE(one.host.path, path.shared());
        QVERIFY(one.process);
        QCOMPARE(one.process->processId(), one.host.pid);

        // What came with the reply is not lost.
        QByteArray rest = one.rest;
        QTRY_VERIFY((rest += one.socket->readAll(), rest.size() > 5));
        QByteArrayView left = rest;
        std::optional<Frame> frame;
        while (!frame && !left.isEmpty())
            frame = one.reader.read(left);
        QVERIFY(frame);
        const auto message = readFromHost(frame->payload);
        QVERIFY(std::holds_alternative<Notification>(message));
        QCOMPARE(std::get<Notification>(message).method, QStringLiteral("session.file"));

        const auto second = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(second->isDone(), 15000);
        QVERIFY(second->connection);
        QCOMPARE(second->connection->host, one.host);
        QCOMPARE(second->connection->hello.isReady, true);
        QCOMPARE(second->connection->hello.isOwner, false);
        QVERIFY(!second->connection->process);
        QCOMPARE(starts(), 1);
#ifdef Q_OS_LINUX
        QVERIFY(one.peer);
        QVERIFY(second->connection->peer);
#endif
        second->connection.reset();
        leave(*first);
        QVERIFY(!registry().find(path).value());
    }

    // Many clients look for the same path at the same moment, each with a host of its own to
    // start. All have to end up with the same one.
    void race_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("open") << QStringLiteral("open");
        QTest::newRow("untitled") << QStringLiteral("untitled");
    }
    void race() {
        QFETCH(QString, mode);
        for (int round = 0; round < 4; ++round) {
            const ProjectPath path = mode == u"open"
                                         ? project(QStringLiteral("job%1.hbl").arg(round))
                                         : ProjectPath::untitled();
            std::vector<std::unique_ptr<Client>> clients;
            for (int i = 0; i < 6; ++i)
                clients.push_back(look(path, Mode::Open, {.total = 25s}));
            QSet<QString> instances;
            int fresh = 0;
            int owners = 0;
            for (const auto& client : clients) {
                QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 30000);
                QVERIFY2(client->connection, qPrintable(client->code()));
                instances.insert(client->connection->host.instance);
                fresh += !client->connection->hello.isReady;
                owners += client->connection->hello.isOwner;
            }
            QCOMPARE(instances.size(), 1);
            QCOMPARE(fresh, 1);
            QCOMPARE(owners, 1);
            // Only the client that started the host has a handle.
            int hosts = 0;
            for (const auto& client : clients) {
                const QProcess* process = client->connection->process.get();
                if (!process)
                    continue;
                QCOMPARE(process->processId(), client->connection->host.pid);
                ++hosts;
            }
            QCOMPARE(hosts, 1);
        }
    }

    // Exactly one creates the file. The others hear that it exists.
    void raceForNew() {
        const ProjectPath path =
            ProjectPath::of(file(QStringLiteral("new.hbl")), ProjectPath::For::New).value();
        std::vector<std::unique_ptr<Client>> clients;
        for (int i = 0; i < 5; ++i)
            clients.push_back(look(path, Mode::New, {.total = 25s}));
        int winners = 0;
        for (const auto& client : clients) {
            QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 30000);
            if (client->connection)
                ++winners;
            else
                QCOMPARE(client->code(), QStringLiteral("already_exists"));
        }
        QCOMPARE(winners, 1);
    }

    void newButExists() {
        const ProjectPath path =
            ProjectPath::of(file(QStringLiteral("new.hbl")), ProjectPath::For::New).value();
        project(QStringLiteral("new.hbl"));
        const auto client = look(path, Mode::New);
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QCOMPARE(client->code(), QStringLiteral("already_exists"));
    }

    void withoutProgram() {
        const auto client = look(project(), Mode::Open, {.total = 300ms}, {});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 5000);
        QCOMPARE(client->code(), QStringLiteral("busy"));
        QCOMPARE(starts(), 0);
    }

    void badProgram_data() {
        QTest::addColumn<QString>("program");
        QTest::newRow("missing") << QStringLiteral("/nowhere/hobel");
        QTest::newRow("name only") << QStringLiteral("stub_host");
        QTest::newRow("relative") << QStringLiteral("./stub_host");
    }
    void badProgram() {
        QFETCH(QString, program);
        const auto client = look(project(), Mode::Open, {}, program);
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 5000);
        QCOMPARE(client->code(), QStringLiteral("host_failed"));
    }

    void hostFails() {
        qputenv("HOBEL_STUB_FAULT", "fail");
        const auto client = look(project());
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QCOMPARE(client->code(), QStringLiteral("host_failed"));
        QVERIFY(client->error->message.contains(QString::fromUtf8("on fire – ąžuolas")));
    }

    // Whoever reads "another program" looks for one, so it is only said if there is one.
    void saysWhoIsInTheWay_data() {
        QTest::addColumn<bool>("isLocked");
        QTest::newRow("the host starts slowly") << false;
        QTest::newRow("somebody has the lock") << true;
    }
    void saysWhoIsInTheWay() {
        QFETCH(const bool, isLocked);
        const ProjectPath path = project();
        std::optional<PathLock> lock;
        if (isLocked)
            lock.emplace(PathLock::take(registry(), path).value());
        else
            qputenv("HOBEL_STUB_FAULT", "slow");
        const auto client = look(path, Mode::Open, {.total = 1500ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QCOMPARE(client->code(), QStringLiteral("busy"));
        QCOMPARE(client->error->message.contains(u"Another program"), isLocked);
        QCOMPARE(client->error->message.contains(u"too long to start"), !isLocked);
    }

    void otherVersion_data() {
        QTest::addColumn<QByteArray>("fault");
        QTest::newRow("refused") << QByteArray("version");
        QTest::newRow("in the reply") << QByteArray("major");
    }
    void otherVersion() {
        QFETCH(QByteArray, fault);
        qputenv("HOBEL_STUB_FAULT", fault);
        const auto client = look(project());
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QCOMPARE(client->code(), QStringLiteral("version"));
        QCOMPARE(starts(), 1);
    }

    void impostor() {
        qputenv("HOBEL_STUB_FAULT", "impostor");
        const auto client = look(project(), Mode::Open, {.total = 1500ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QVERIFY(!client->connection);
    }

    // The record leads to a living host of another project.
    void recordOfAnother() {
        const ProjectPath one = project(QStringLiteral("one.hbl"));
        const ProjectPath two = project(QStringLiteral("two.hbl"));
        const auto first = look(one);
        QTRY_VERIFY_WITH_TIMEOUT(first->isDone(), 15000);
        QVERIFY(first->connection);
        HostRecord lie = first->connection->host;
        lie.path = two.shared();
        QFile record(registryPath() + u'/' + two.key() + QStringLiteral(".json"));
        QVERIFY(record.open(QIODevice::WriteOnly));
        QVERIFY(record.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
        record.write(recordBytes(lie));
        record.close();
        const auto second = look(two, Mode::Open, {.total = 1500ms});
        QTRY_VERIFY_WITH_TIMEOUT(second->isDone(), 15000);
        // The wrong host refuses the path. It is alive, so nothing is taken from it.
        QCOMPARE(second->code(), QStringLiteral("busy"));
        const auto again = look(one);
        QTRY_VERIFY_WITH_TIMEOUT(again->isDone(), 15000);
        QVERIFY(again->connection);
        QCOMPARE(again->connection->host, first->connection->host);
    }

    void damagedRecord() {
        const ProjectPath path = project();
        registry();
        QFile record(registryPath() + u'/' + path.key() + QStringLiteral(".json"));
        QVERIFY(record.open(QIODevice::WriteOnly));
        QVERIFY(record.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
        record.write("{\"path\":");
        record.close();
        const auto client = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QVERIFY(client->connection);
    }

    void takesOverAfterKill() {
        const ProjectPath path = project();
        const auto first = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(first->isDone(), 15000);
        QVERIFY(first->connection);
        const HostRecord old = first->connection->host;
        // A pipe on Windows is no file and goes with its process.
        const QString oldSocket = registry().address(old).value();
        QCOMPARE(QFile::exists(oldSocket), m_rules.inFolder);
        first->connection->process->kill();
        QVERIFY(first->connection->process->waitForFinished(10000));
        QCOMPARE(*registry().find(path).value(), old);
        QCOMPARE(QFile::exists(oldSocket), m_rules.inFolder);

        const auto second = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(second->isDone(), 15000);
        QVERIFY2(second->connection, qPrintable(second->code()));
        QVERIFY(second->connection->host.instance != old.instance);
        QVERIFY(!second->connection->hello.isReady);
        QVERIFY(!QFile::exists(oldSocket));
    }

#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
    // What Stop does with a host that another program started and that hangs.
    void stopsForeignHost() {
        const ProjectPath path = project();
        const auto first = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(first->isDone(), 15000);
        QVERIFY(first->connection);
        const auto second = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(second->isDone(), 15000);
        QVERIFY(second->connection);
        const std::unique_ptr<ForeignProcess> peer = std::move(second->connection->peer);
        QVERIFY(peer);
#ifdef Q_OS_LINUX
        QCOMPARE(::kill(pid_t(second->connection->host.pid), SIGSTOP), 0);
#endif
        QVERIFY(peer->kill());
        QProcess& process = *first->connection->process;
        QVERIFY(process.waitForFinished(10000));
#ifdef Q_OS_LINUX
        QCOMPARE(process.exitStatus(), QProcess::CrashExit);
#else
        QCOMPARE(process.exitCode(), 1); // that of a host that was stopped
#endif
        // It has ended, and whoever gets its number is not meant.
        QVERIFY(!peer->kill());
    }

    // The record names another process than the one that answers.
    void peerIsNotTheHost() {
        const ProjectPath path = project();
        const auto first = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(first->isDone(), 15000);
        QVERIFY(first->connection);
        HostRecord lie = first->connection->host;
        lie.pid = 1;
        QFile record(registryPath() + u'/' + path.key() + QStringLiteral(".json"));
        QVERIFY(record.open(QIODevice::WriteOnly));
        record.write(recordBytes(lie));
        record.close();
        const auto second = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(second->isDone(), 15000);
        QVERIFY(second->connection);
        QVERIFY(!second->connection->peer);
    }
#endif

#ifdef Q_OS_UNIX
    // A host that does not answer still has the project.
    void neverEvictsStopped() {
        const ProjectPath path = project();
        const auto first = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(first->isDone(), 15000);
        QVERIFY(first->connection);
        const HostRecord host = first->connection->host;
        QCOMPARE(::kill(pid_t(host.pid), SIGSTOP), 0);
        const auto second = look(path, Mode::Open, {.total = 1500ms, .hello = 400ms});
        QTRY_VERIFY_WITH_TIMEOUT(second->isDone(), 15000);
        const auto left = registry().find(path);
        ::kill(pid_t(host.pid), SIGCONT);
        QCOMPARE(second->code(), QStringLiteral("host_silent"));
        QCOMPARE(*left.value(), host);
        QCOMPARE(starts(), 1);
        const auto third = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(third->isDone(), 15000);
        QVERIFY(third->connection);
        QCOMPARE(third->connection->host, host);
    }

    // The registry's path is too long for a socket, and both sides have to know where to go.
    void longSocketPath() {
        const std::size_t folder = std::size_t(QFile::encodeName(registryPath()).size());
        m_rules.longest = folder + 35; // one byte short of what is needed
        m_rules.shortFolder = (m_short->path() + QStringLiteral("/s")).toStdString();
        if (m_rules.shortFolder.native().size() + 36 > m_rules.longest)
            QSKIP("the temporary folders have paths of other lengths here");
        qputenv("HOBEL_STUB_LONGEST", QByteArray::number(qulonglong(m_rules.longest)));
        qputenv("HOBEL_STUB_SHORT", QByteArray::fromStdString(m_rules.shortFolder.string()));
        const ProjectPath path = project();
        const auto client = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QVERIFY2(client->connection, qPrintable(client->code()));
        const QString name = client->connection->host.socket();
        QVERIFY(QFile::exists(m_short->path() + QStringLiteral("/s/") + name));
        QVERIFY(!QFile::exists(registryPath() + u'/' + name));
        QVERIFY(QFile::exists(registryPath() + u'/' + path.key() + QStringLiteral(".json")));
    }
#endif

    void otherSpellings() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QVERIFY(QDir(m_dir->path()).mkpath(QString::fromUtf8("Ąžuolas/a")));
        const QString name = QString::fromUtf8("Ąžuolas/Lenta – 1.hbl");
        const auto first = look(project(name));
        QTRY_VERIFY_WITH_TIMEOUT(first->isDone(), 15000);
        QVERIFY(first->connection);
        QVERIFY(makeLink(file(name), file(QStringLiteral("link.hbl"))));
        QVERIFY(makeLink(file(QString::fromUtf8("Ąžuolas")), file(QStringLiteral("dir"))));
        for (const QString& other :
             {QStringLiteral("link.hbl"), QString::fromUtf8("dir/Lenta – 1.hbl"),
              QString::fromUtf8("Ąžuolas/a/..//./Lenta – 1.hbl")}) {
            const auto client =
                look(ProjectPath::of(file(other), ProjectPath::For::Existing).value());
            QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
            QVERIFY(client->connection);
            QCOMPARE(client->connection->host, first->connection->host);
        }
        QCOMPARE(starts(), 1);
    }

    // Destroyed at any moment, it takes the host it started with it.
    void givenUp() {
        const ProjectPath path = project();
        for (const int after : {0, 5, 20, 60, 150}) {
            const auto client = look(path);
            QTest::qWait(after);
        }
        const auto last = look(path);
        QTRY_VERIFY_WITH_TIMEOUT(last->isDone(), 15000);
        QVERIFY2(last->connection, qPrintable(last->code()));
    }
};

HOBEL_TEST_MAIN(HostFinderTest)
#include "tst_host_finder.moc"
