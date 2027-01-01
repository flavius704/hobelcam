// SPDX-License-Identifier: EUPL-1.2
// The reviewer's tests of M1-36.
#include "doc/system_path.h"
#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/registry.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#endif
#ifdef Q_OS_UNIX
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using namespace hobel;
using namespace hobel::proto;
using hobel::test::canMakeLinks;
using hobel::test::makeLink;
using namespace std::chrono_literals;
using For = ProjectPath::For;

namespace {

struct Client {
    std::unique_ptr<HostFinder> finder;
    std::optional<HostConnection> connection;
    std::optional<doc::Error> error;
    qint64 took = 0;

    bool isDone() const { return connection || error; }
    QString code() const {
        return error ? error->code : connection ? QStringLiteral("found") : QString();
    }
};

// A host inside the test, so that it can misbehave at any step. It holds the lock, so hosts
// that a client starts lose.
struct FakeHost {
    std::optional<Registration> registration;
    QLocalServer server;
    int connections = 0;

    FakeHost(const Registry& registry, const ProjectPath& path,
             std::function<void(QLocalSocket&, int)> serve)
        : registration(PathLock::take(registry, path).value()) {
        QObject::connect(&server, &QLocalServer::newConnection, &server, [this, serve] {
            while (QLocalSocket* socket = server.nextPendingConnection())
                serve(*socket, ++connections);
        });
    }
    bool listen() { return listenPrivately(server, registration->address().value()); }
    bool start() { return listen() && !registration->publish(); }

    QByteArray welcome() const {
        const QJsonObject result{{QStringLiteral("major"), kMajor},
                                 {QStringLiteral("minor"), kMinor},
                                 {QStringLiteral("instance"), registration->record().instance},
                                 {QStringLiteral("revision"), 5},
                                 {QStringLiteral("state"), QStringLiteral("ready")},
                                 {QStringLiteral("owner"), false}};
        return *frameBytes(FrameKind::Message, *resultPayload(1, result));
    }
    static QByteArray refusal(const char* code) {
        return *frameBytes(FrameKind::Message,
                           errorPayload(1,
                                        rpcError(QString::fromLatin1(code), QStringLiteral("no")),
                                        std::nullopt));
    }
};

} // namespace

class RegistryReview : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const QString& name) const { return m_dir->path() + u'/' + name; }
    QString folder() const { return file(QStringLiteral("registry")); }
    Registry registry() const { return Registry::open(folder(), socketRules()).value(); }
    QString recordFile(const ProjectPath& path) const {
        return folder() + u'/' + path.key() + QStringLiteral(".json");
    }
    static QString codeOf(const QString& path, For use) {
        const auto made = ProjectPath::of(path, use);
        return made ? QString() : made.error().code;
    }

    void write(const QString& path, const QByteArray& bytes = {}) const {
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size())
            qFatal("cannot write a file of the test");
        out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    }
    ProjectPath project(const QString& name = QStringLiteral("job.hbl")) const {
        write(file(name));
        return ProjectPath::of(file(name), For::Existing).value();
    }

    std::unique_ptr<Client> look(const Registry& registry, const ProjectPath& path,
                                 FindTimes times = {}, Mode mode = Mode::Open,
                                 const QString& program = QStringLiteral(HOBEL_STUB_HOST)) const {
        auto client = std::make_unique<Client>();
        client->finder =
            std::make_unique<HostFinder>(registry, path, Role::Gui, mode, program, times);
        QElapsedTimer clock;
        clock.start();
        connect(client->finder.get(), &HostFinder::found, client->finder.get(),
                [c = client.get(), clock] {
                    c->took = clock.elapsed();
                    c->connection.emplace(c->finder->take());
                });
        connect(client->finder.get(), &HostFinder::failed, client->finder.get(),
                [c = client.get(), clock](const doc::Error& error) {
                    c->took = clock.elapsed();
                    c->error = error;
                });
        client->finder->start();
        return client;
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir().mkdir(file(QStringLiteral("run"))));
        QVERIFY(QFile::setPermissions(file(QStringLiteral("run")),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(file(QStringLiteral("run"))));
        qputenv("HOBEL_STUB_REGISTRY", folder().toUtf8());
        qputenv("HOBEL_STUB_LOG", file(QStringLiteral("starts")).toUtf8());
        qunsetenv("HOBEL_STUB_FAULT");
    }

    void cleanup() {
#ifdef Q_OS_WIN
        // Left to Qt. MinGW's remove_all() never ends if the path of a folder in there has more
        // than 260 characters, not even with the prefix for long paths.
        m_dir->remove();
#else
        // QTemporaryDir does not see names that are no UTF-8 or that Unicode has no character for.
        std::error_code ignored;
        std::filesystem::remove_all(hobel::doc::systemPath(m_dir->path()), ignored);
#endif
    }

    // --- Paths ---------------------------------------------------------------------------

    // Every name a file can have comes through the record unchanged.
    void oddNames_data() {
        QTest::addColumn<QString>("name");
#ifdef Q_OS_WIN
        QTest::newRow("quotes") << QStringLiteral("a'$`%.hbl");
#else
        // Windows has no files of these names, and refuses them (see otherNamesOnWindows).
        QTest::newRow("line break") << QStringLiteral("a\n\r\tb.hbl");
        QTest::newRow("control") << QStringLiteral("a\x01\x1f\x7f.hbl");
        QTest::newRow("quotes") << QStringLiteral("a\"\\'$`%.hbl");
        QTest::newRow("as untitled") << QStringLiteral("untitled:0123456789abcdef0123456789abcdef");
        QTest::newRow("spaces") << QStringLiteral(" a . ");
#endif
        QTest::newRow("byte order mark") << QString(QChar(0xfeff)) + QStringLiteral("a.hbl");
        QTest::newRow("no character") << QString(QChar(0xffff)) + QChar(0xfdd0);
        QTest::newRow("beyond 16 bits") << QString::fromUcs4(U"\U0001F600\U0010FFFF.hbl");
        QTest::newRow("as an option") << QStringLiteral("--mode");
        QTest::newRow("longest") << QString(255, u'x');
    }
    void oddNames() {
        QFETCH(QString, name);
        // Looked at one by one, as a disk can refuse such a name, and to use a result that is not
        // there ends in anything, on Windows perhaps in a test that hangs.
        const auto before = ProjectPath::of(file(name), For::New);
        QVERIFY2(before, before ? "" : qPrintable(before.error().message));
#ifdef Q_OS_MACOS
        if (!QFile(file(name)).open(QIODevice::WriteOnly))
            QSKIP("The disks of macOS do not take every name");
#endif
        write(file(name));
        QVERIFY(QFile::exists(file(name)));
        const auto made = ProjectPath::of(file(name), For::Existing);
        QVERIFY2(made, made ? "" : qPrintable(made.error().message));
        const ProjectPath path = made.value();
        QCOMPARE(path, before.value());
        QVERIFY(!path.isUntitled());
        auto lock = PathLock::take(registry(), path);
        QVERIFY2(lock, lock ? "" : qPrintable(lock.error().message));
        Registration host(std::move(lock).value());
        QVERIFY(!host.publish());
        const auto found = registry().find(path);
        QVERIFY2(found && found.value(), found ? "nothing" : qPrintable(found.error().message));
        QCOMPARE(*found.value(), host.record());
        // What a host derives from its argument.
        QCOMPARE(ProjectPath::of(path.toPass(), For::Existing).value(), path);
    }

    void longPaths() {
        QString deep = m_dir->path();
        const QString part(200, QChar(0x105)); // 400 bytes would be too long for a name
#ifdef Q_OS_MACOS
        // The system takes 1024 bytes in all and 255 in a name, with the letters taken apart,
        // which makes 3 bytes of each of these.
        const int most = 450;
        const int letters = 80;
#else
        const int most = 3000;
        const int letters = 120;
#endif
        while (deep.toUtf8().size() < most) {
            deep += u'/' + part.first(letters);
            QVERIFY(QDir().mkdir(deep));
        }
        const QString name = deep + QStringLiteral("/job.hbl");
        const ProjectPath path = ProjectPath::of(name, For::New).value();
        write(name);
        QCOMPARE(ProjectPath::of(name, For::Existing).value(), path);
        const auto client = look(registry(), path, {.total = 25s});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 30000);
        QCOMPARE(client->code(), QStringLiteral("found"));
        QCOMPARE(codeOf(m_dir->path() + QString(5000, u'/') + u'a', For::Existing),
                 QStringLiteral("not_found"));
        QCOMPARE(codeOf(m_dir->path() + QStringLiteral("/a").repeated(3000), For::New),
                 QStringLiteral("not_found"));
    }

#ifdef Q_OS_UNIX
    // On a disk that tells case apart, two names of one file are no sign of the opposite.
    void linkedNeighbours() {
        const QString dir = file(QStringLiteral("linked/"));
        QVERIFY(QDir().mkdir(dir));
        write(dir + QStringLiteral("other.hbl"));
        if (QFile::exists(dir + QStringLiteral("OTHER.HBL")))
            QSKIP("This disk ignores case.");
        std::filesystem::create_hard_link((dir + QStringLiteral("other.hbl")).toStdString(),
                                          (dir + QStringLiteral("OTHER.HBL")).toStdString());
        const auto made = ProjectPath::of(dir + QStringLiteral("Job.hbl"), For::New);
        QVERIFY(made);
        QVERIFY(made.value().shared().endsWith(QStringLiteral("/Job.hbl")));
    }

    // Ways to type a path that are left to the system.
    void typedPaths() {
        QVERIFY(QDir(m_dir->path()).mkpath(QStringLiteral("far/inner")));
        QVERIFY(makeLink(file(QStringLiteral("far/inner")), file(QStringLiteral("link"))));
        const ProjectPath path = project();
        const QString dir = m_dir->path();
        const QStringList same{
            u'/' + dir + QStringLiteral("/job.hbl"),
            QStringLiteral("//") + dir + QStringLiteral("//job.hbl"),
            dir + QStringLiteral("/./far/..//job.hbl"),
            dir + QStringLiteral("/link/../../job.hbl"),
        };
        for (const QString& typed : same) {
            const auto made = ProjectPath::of(typed, For::Existing);
            QVERIFY2(made, qPrintable(typed));
            QCOMPARE(made.value(), path);
            QCOMPARE(made.value().file(), path.file());
        }
        // The new file lies where the system would create it.
        const auto made =
            ProjectPath::of(dir + QStringLiteral("/link/../new.hbl"), For::New).value();
        QCOMPARE(made, ProjectPath::of(dir + QStringLiteral("/far/new.hbl"), For::New).value());
        write(dir + QStringLiteral("/link/../new.hbl"));
        QCOMPARE(ProjectPath::of(made.toPass(), For::Existing).value(), made);
        for (const char* folder : {"/far/.", "/far/..", "/far/", "/link", "/link/.", "/missing/.",
                                   "/missing/..", "/missing/../new.hbl"})
            for (const For use : {For::New, For::Existing})
                QVERIFY2(!ProjectPath::of(dir + QLatin1StringView(folder), use), folder);

        // From the folder at the top, and from one of its own.
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(QStringLiteral("/")));
        const auto fromTop =
            ProjectPath::of(dir.sliced(1) + QStringLiteral("/job.hbl"), For::Existing);
        const auto passwd = ProjectPath::of(QStringLiteral("etc/passwd"), For::Existing);
        const auto passwdToo = ProjectPath::of(QStringLiteral("//etc/passwd"), For::Existing);
        QVERIFY(QDir::setCurrent(dir + QStringLiteral("/link")));
        const auto fromLink = ProjectPath::of(QStringLiteral("../../job.hbl"), For::Existing);
        QVERIFY(QDir::setCurrent(before));
        QCOMPARE(fromTop.value(), path);
        // On macOS /etc is a link.
        const QString real = QFileInfo(QStringLiteral("/etc/passwd")).canonicalFilePath();
        QCOMPARE(passwd.value().file(), real);
        QCOMPARE(passwdToo.value().file(), real);
        QCOMPARE(fromLink.value(), path);
    }

    // "link/.." is the folder above the link's target, for the system and every other program.
    void dotsAfterLink() {
        QVERIFY(QDir(m_dir->path()).mkpath(QStringLiteral("far/inner")));
        QVERIFY(makeLink(file(QStringLiteral("far/inner")), file(QStringLiteral("link"))));
        write(file(QStringLiteral("job.hbl")), "near");
        write(file(QStringLiteral("far/job.hbl")), "far");
        const QString typed = file(QStringLiteral("link/../job.hbl"));
        const std::string real = std::filesystem::canonical(typed.toStdString()).string();
        QCOMPARE(QFileInfo(QString::fromStdString(real)).path(),
                 QFileInfo(file(QStringLiteral("far"))).canonicalFilePath());
        const auto made = ProjectPath::of(typed, For::Existing);
        QVERIFY(made);
        QCOMPARE(made.value().file(), QString::fromStdString(real));
    }

    void namesThatAreNoUtf8() {
        const std::string raw = m_dir->path().toStdString() + "/a\xff.hbl";
        {
            std::ofstream(raw) << "raw";
        }
        if (!std::filesystem::exists(raw))
            QSKIP("This disk takes no such name.");
        // As an argument of a program arrives.
        const QString typed = QString::fromLocal8Bit(raw.c_str());
        QCOMPARE(codeOf(typed, For::Existing), QStringLiteral("not_found"));
        QVERIFY(QDir(m_dir->path()).exists());
        // The links do lead to something. Saying that nothing is there would be wrong.
        std::filesystem::create_symlink(raw, file(QStringLiteral("l.hbl")).toStdString());
        QCOMPARE(codeOf(file(QStringLiteral("l.hbl")), For::Existing),
                 QStringLiteral("invalid_path"));
        const std::string inner = m_dir->path().toStdString() + "/d\xfe";
        std::filesystem::create_directory(inner);
        std::filesystem::create_directory_symlink(inner, file(QStringLiteral("d")).toStdString());
        QCOMPARE(codeOf(file(QStringLiteral("d/new.hbl")), For::New),
                 QStringLiteral("invalid_path"));
    }

    // Whoever saves puts another file in place of the old one. The old one then has no name left,
    // which is not the same as several.
    void replacedAllTheTime() {
        const QString name = file(QStringLiteral("a.hbl"));
        const std::string to = name.toStdString();
        const std::string from = to + ".new";
        std::ofstream(to) << "0";
        std::atomic<bool> isDone = false;
        const std::unique_ptr<QThread> saving(QThread::create([&] {
            while (!isDone) {
                std::ofstream(from) << "1";
                std::rename(from.c_str(), to.c_str());
            }
        }));
        saving->start();
        QStringList codes;
        for (int i = 0; i < 20000; ++i)
            if (const QString code = codeOf(name, For::Existing);
                !code.isEmpty() && !codes.contains(code))
                codes << code;
        isDone = true;
        saving->wait();
        QVERIFY2(codes.isEmpty(), qPrintable(codes.join(u' ')));
    }

    void otherEntries() {
        QCOMPARE(::mkfifo(file(QStringLiteral("pipe")).toUtf8().constData(), 0600), 0);
        QCOMPARE(codeOf(file(QStringLiteral("pipe")), For::Existing), QStringLiteral("not_a_file"));
        QVERIFY(makeLink(file(QStringLiteral("loop")), file(QStringLiteral("loop"))));
        QVERIFY(!codeOf(file(QStringLiteral("loop")), For::Existing).isEmpty());
        QCOMPARE(codeOf(file(QStringLiteral("loop/new")), For::New), QStringLiteral("not_found"));
        QCOMPARE(codeOf(QStringLiteral("/"), For::New), QStringLiteral("not_a_file"));
        QCOMPARE(codeOf(QStringLiteral("."), For::Existing), QStringLiteral("not_a_file"));
        QCOMPARE(codeOf(QStringLiteral(".."), For::New), QStringLiteral("already_exists"));
        QCOMPARE(codeOf(QStringLiteral("/dev/null"), For::Existing), QStringLiteral("not_a_file"));
    }

    // --- Folder, locks and records -------------------------------------------------------

    void sharedFolder() {
        const mode_t before = ::umask(0);
        const auto opened = Registry::open();
        const ProjectPath path = project();
        {
            QVERIFY(opened);
            Registration host(PathLock::take(opened.value(), path).value());
            QVERIFY(!host.publish());
            const QDir made(file(QStringLiteral("run/hobelcam")));
            QCOMPARE(QFile::permissions(made.path()) & QFile::Permissions(0x0077), 0);
            const QFileInfoList all = made.entryInfoList(QDir::Files);
            QCOMPARE(all.size(), 2);
            for (const QFileInfo& one : all)
                QCOMPARE(one.permissions() & QFile::Permissions(0x0177), 0);
        }
        ::umask(before);
    }

    void entriesThatAreNoFiles() {
        const ProjectPath path = project();
        registry();
        const QByteArray lock = (folder() + u'/' + path.key() + QStringLiteral(".lock")).toUtf8();
        QCOMPARE(::mkfifo(lock.constData(), 0600), 0);
        QCOMPARE(PathLock::take(registry(), path).error().code,
                 QStringLiteral("unsafe_runtime_dir"));
        QVERIFY(QFile::remove(QString::fromUtf8(lock)));
        QCOMPARE(::mkfifo(recordFile(path).toUtf8().constData(), 0600), 0);
        QCOMPARE(registry().find(path).error().code, QStringLiteral("unsafe_runtime_dir"));
        QCOMPARE(PathLock::take(registry(), path).error().code,
                 QStringLiteral("unsafe_runtime_dir"));
        QVERIFY(QFile::remove(recordFile(path)));
        // A refusal must not leave the lock held.
        QVERIFY(PathLock::take(registry(), path));
    }

    // A second name could be in a folder that others can enter.
    void secondNames() {
        const ProjectPath path = project();
        Registration host(PathLock::take(registry(), path).value());
        QVERIFY(!host.publish());
        std::filesystem::create_hard_link(recordFile(path).toStdString(),
                                          file(QStringLiteral("second")).toStdString());
        const auto refused = registry().find(path);
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, QStringLiteral("unsafe_runtime_dir"));
        QVERIFY(QFile::remove(file(QStringLiteral("second"))));
        QVERIFY(registry().find(path).value());
    }

    // A program that a host starts outlives it and must not keep the lock.
    void childrenDoNotInherit() {
        const ProjectPath path = project();
        QProcess child;
        {
            const auto lock = PathLock::take(registry(), path);
            QVERIFY(lock);
            child.start(QStringLiteral("/bin/sleep"), {QStringLiteral("60")});
            QVERIFY(child.waitForStarted());
        }
        QVERIFY(PathLock::take(registry(), path));
        const QDir open(QStringLiteral("/proc/%1/fd").arg(child.processId()));
        for (const QFileInfo& one : open.entryInfoList(QDir::Files | QDir::System))
            QVERIFY2(!one.symLinkTarget().startsWith(m_dir->path()),
                     qPrintable(one.symLinkTarget()));
        child.kill();
        child.waitForFinished();
    }

    void saveAsThatFails() {
        const ProjectPath from = project(QStringLiteral("a.hbl"));
        const ProjectPath to = project(QStringLiteral("b.hbl"));
        std::optional<Registration> host(PathLock::take(registry(), from).value());
        QVERIFY(!host->publish());
        const HostRecord before = host->record();
        for (const QString& way : {QStringLiteral(".new"), QString()}) {
            auto lock = PathLock::take(registry(), to);
            QVERIFY(lock);
            // Nothing can be written or renamed onto a folder with something in it.
            QVERIFY(QDir().mkpath(recordFile(to) + way + QStringLiteral("/x")));
            const auto error = host->startMove(std::move(lock).value());
            QVERIFY(error);
            QCOMPARE(error->code, QStringLiteral("runtime_dir_failed"));
            QCOMPARE(host->path(), from);
            QCOMPARE(host->record(), before);
            QCOMPARE(*registry().find(from).value(), before);
            QCOMPARE(PathLock::take(registry(), from).error().code, QStringLiteral("busy"));
            QVERIFY(QDir(recordFile(to) + way).removeRecursively());
            // The lock of the new path is free again.
            QVERIFY(PathLock::take(registry(), to));
        }
        // And it still works after that.
        QVERIFY(!host->startMove(PathLock::take(registry(), to).value()));
        host->finishMove();
        host.reset();
        QVERIFY(!registry().find(to).value());
        QVERIFY(PathLock::take(registry(), to));
        QVERIFY(PathLock::take(registry(), from));
    }

    // Killed between the two steps of a move, both records lead to the dead socket.
    void killedInTheMiddleOfAMove() {
        const ProjectPath from = project(QStringLiteral("a.hbl"));
        const ProjectPath to = project(QStringLiteral("b.hbl"));
        HostRecord dead{from.shared(), randomId(), 1, 1};
        registry();
        write(recordFile(from), recordBytes(dead));
        dead.path = to.shared();
        write(recordFile(to), recordBytes(dead));
        for (const ProjectPath& path : {from, to}) {
            const auto client = look(registry(), path, {.total = 25s});
            QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 30000);
            QCOMPARE(client->code(), QStringLiteral("found"));
        }
    }

    // As above, but the host lives: removing its old record failed, which finishMove() ignores. The
    // next holder of the old path's lock then finds a record that names a living host.
    void livingSocketStays() {
        const ProjectPath from = project(QStringLiteral("a.hbl"));
        const ProjectPath to = project(QStringLiteral("b.hbl"));
        FakeHost host(registry(), from, [&](QLocalSocket&, int){});
        QVERIFY(host.start());
        const QByteArray old = recordBytes(host.registration->record());
        QVERIFY(!host.registration->startMove(PathLock::take(registry(), to).value()));
        host.registration->finishMove();
        write(recordFile(from), old);
        const QString socket = host.registration->address().value();
        QVERIFY(QFile::exists(socket));

        const auto next = PathLock::take(registry(), from);
        QVERIFY(QFile::exists(socket));
    }

    // Review of M1-52. The path of the registry is too long for a socket, which is in /tmp then,
    // and that is what is cleaned up.
    void socketElsewhereIsRemoved() {
        SocketRules rules = socketRules();
        rules.shortFolder = file(QStringLiteral("s")).toStdString();
        rules.longest = std::size_t(QFile::encodeName(folder()).size()) + 35;
        QVERIFY(rules.shortFolder.native().size() + 36 <= rules.longest);
        const ProjectPath path = project();
        std::optional<Registration> host(
            PathLock::take(Registry::open(folder(), rules).value(), path).value());
        QLocalServer server;
        const QString address = host->address().value();
        QVERIFY(address.startsWith(file(QStringLiteral("s/"))));
        QVERIFY(listenPrivately(server, address) && !host->publish());
        QVERIFY(host->isInPlace());
        QVERIFY(QDir(file(QStringLiteral("s"))).removeRecursively());
        QVERIFY(!host->isInPlace());
        QVERIFY(!host->renew());
        QVERIFY(!host->registry().hasSocket(host->record()));
        server.close();
        QVERIFY(listenPrivately(server, host->address().value()));
        QVERIFY(host->isInPlace());
        host.reset();
        QVERIFY(!QFile::exists(address));
    }

    // Only the lock of the old path is gone when a host moves on. It takes its own record along,
    // but not the one of a host that has got the path meanwhile.
    void movedWithoutItsLock_data() {
        QTest::addColumn<bool>("isTaken");
        QTest::newRow("nobody has the path") << false;
        QTest::newRow("another host has the path") << true;
    }
    void movedWithoutItsLock() {
        QFETCH(bool, isTaken);
        const ProjectPath from = project();
        const ProjectPath to = project(QStringLiteral("new.hbl"));
        std::optional<Registration> host(PathLock::take(registry(), from).value());
        QVERIFY(!host->publish());
        QVERIFY(QFile::remove(recordFile(from).chopped(5) + QStringLiteral(".lock")));
        std::optional<Registration> other;
        if (isTaken) {
            other.emplace(PathLock::take(registry(), from).value());
            QVERIFY(!other->publish());
        }
        QVERIFY(!host->startMove(PathLock::take(registry(), to).value()));
        host->finishMove();
        QCOMPARE(registry().find(from).value(),
                 isTaken ? std::optional(other->record()) : std::nullopt);
        QCOMPARE(registry().find(to).value(), std::optional(host->record()));
        QVERIFY(!PathLock::take(registry(), to));
        host.reset();
        QVERIFY(!registry().find(to).value());
        QCOMPARE(registry().find(from).value().has_value(), isTaken);
    }

    // The same with the new path, when the save fails after all.
    void notMovedAndTheLockIsGone() {
        const ProjectPath to = project(QStringLiteral("new.hbl"));
        Registration host(PathLock::take(registry(), project()).value());
        QVERIFY(!host.publish());
        QVERIFY(!host.startMove(PathLock::take(registry(), to).value()));
        QVERIFY(QFile::remove(recordFile(to).chopped(5) + QStringLiteral(".lock")));
        host.cancelMove();
        const auto left = registry().find(to);
        QVERIFY(left);
        QVERIFY(!left.value());
        QCOMPARE(registry().find(project()).value(), std::optional(host.record()));
    }

    // And if another host has taken the new path by then, its record stays.
    void notMovedAndAnotherHasThePath() {
        const ProjectPath to = project(QStringLiteral("new.hbl"));
        Registration host(PathLock::take(registry(), project()).value());
        QVERIFY(!host.publish());
        QVERIFY(!host.startMove(PathLock::take(registry(), to).value()));
        QVERIFY(QFile::remove(recordFile(to).chopped(5) + QStringLiteral(".lock")));
        Registration other(PathLock::take(registry(), to).value());
        QVERIFY(!other.publish());
        host.cancelMove();
        QCOMPARE(registry().find(to).value(), std::optional(other.record()));
        QCOMPARE(registry().find(project()).value(), std::optional(host.record()));
    }

    // Everything is copied to another place and back, so that all names are there again.
    void registryIsRestored() {
        const ProjectPath path = project();
        std::optional<Registration> host(PathLock::take(registry(), path).value());
        QLocalServer server;
        QVERIFY(listenPrivately(server, host->address().value()) && !host->publish());
        QVERIFY(host->isInPlace());
        const QString moved = file(QStringLiteral("moved"));
        QVERIFY(QDir().rename(folder(), moved));
        QVERIFY(!host->isInPlace());
        QVERIFY(QDir().rename(moved, folder()));
        QVERIFY(host->isInPlace()); // the very same
        const QString name = recordFile(path).chopped(5) + QStringLiteral(".lock");
        QVERIFY(QFile::copy(name, name + u'2') && QFile::remove(name) &&
                QFile::rename(name + u'2', name));
        QVERIFY(!host->isInPlace());
        // Somebody else is faster, and nothing of theirs is touched.
        std::optional<Registration> other(PathLock::take(registry(), path).value());
        QVERIFY(!other->publish());
        const auto refused = host->renew();
        QVERIFY(refused);
        QCOMPARE(refused->code, QStringLiteral("busy"));
        QCOMPARE(*registry().find(path).value(), other->record());
        QVERIFY(QFile::exists(host->address().value()));
        other.reset();
        QVERIFY(!host->renew());
        QVERIFY(QFile::exists(host->address().value()));
        QVERIFY(!host->isInPlace() && !host->publish() && host->isInPlace());
        host.reset();
        QVERIFY(!registry().find(path).value());
        QVERIFY(PathLock::take(registry(), path));
    }
#endif

#ifdef Q_OS_WIN
    // "C:job.hbl" is job.hbl in the current folder of that disk, and no part of a file "C".
    void currentFolderOfADisk() {
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(m_dir->path()));
        const QString typed = QDir::currentPath().first(2) + QStringLiteral("job.hbl");
        const auto fresh = ProjectPath::of(typed, For::New);
        const auto whole = ProjectPath::of(file(QStringLiteral("job.hbl")), For::New);
        write(file(QStringLiteral("job.hbl")));
        const auto there = ProjectPath::of(typed, For::Existing);
        QVERIFY(QDir::setCurrent(before));
        QVERIFY2(fresh, fresh ? "" : qPrintable(fresh.error().message));
        QCOMPARE(fresh.value(), whole.value());
        QVERIFY2(there, there ? "" : qPrintable(there.error().message));
        QCOMPARE(there.value(), whole.value());
    }

    // Two names of one file would let two hosts open it.
    void otherNamesOfAFolder_data() {
        QTest::addColumn<QString>("typed"); // %1 for the folder, %2 for its short name
        QTest::newRow("short") << QStringLiteral("%2/job.hbl");
        QTest::newRow("dot at the end") << QStringLiteral("%1./job.hbl");
        QTest::newRow("other case") << QStringLiteral("%3/job.hbl");
        QTest::newRow("backslashes") << QStringLiteral("%4\\job.hbl");
        QTest::newRow("device") << QStringLiteral("//./%1/job.hbl");
        QTest::newRow("as it is written") << QStringLiteral("//?/%1/job.hbl");
        QTest::newRow("up and down") << QStringLiteral("%1/a/../job.hbl");
    }
    void otherNamesOfAFolder() {
        QFETCH(QString, typed);
        const QString folder = file(QStringLiteral("a long name for a folder"));
        QVERIFY(QDir().mkdir(folder));
        std::wstring shorter(1000, 0);
        shorter.resize(::GetShortPathNameW(folder.toStdWString().c_str(), shorter.data(), 1000));
        typed.replace(QStringLiteral("%1"), folder)
            .replace(QStringLiteral("%2"), QString::fromStdWString(shorter))
            .replace(QStringLiteral("%3"), folder.toUpper())
            .replace(QStringLiteral("%4"), QDir::toNativeSeparators(folder));
        qInfo() << typed;
        const QString name = folder + QStringLiteral("/job.hbl");
        const auto plain = ProjectPath::of(name, For::New);
        QVERIFY2(plain, plain ? "" : qPrintable(plain.error().message));
        const auto fresh = ProjectPath::of(typed, For::New);
        QVERIFY2(fresh, fresh ? "" : qPrintable(fresh.error().message));
        QCOMPARE(fresh.value(), plain.value());
        QCOMPARE(fresh.value().key(), plain.value().key());
        write(name);
        QCOMPARE(codeOf(typed, For::New), QStringLiteral("already_exists"));
        for (const QString& each : {name, typed}) {
            const auto there = ProjectPath::of(each, For::Existing);
            QVERIFY2(there, there ? "" : qPrintable(there.error().message));
            QCOMPARE(there.value(), plain.value());
        }
    }
    void shortNameOfAFile() {
        const QString name = file(QStringLiteral("a long name for a job.hbl"));
        const auto fresh = ProjectPath::of(name, For::New);
        QVERIFY(fresh);
        write(name);
        std::wstring shorter(1000, 0);
        shorter.resize(::GetShortPathNameW(name.toStdWString().c_str(), shorter.data(), 1000));
        const QString typed = QString::fromStdWString(shorter);
        if (typed.contains(QStringLiteral("a long name for a job")))
            QSKIP("this disk gives no short names");
        const auto there = ProjectPath::of(typed, For::Existing);
        QVERIFY2(there, there ? "" : qPrintable(there.error().message));
        QCOMPARE(there.value(), fresh.value());
    }
    void aboveTheRoot() {
        const QString name = file(QStringLiteral("job.hbl"));
        const auto plain = ProjectPath::of(name, For::New);
        QVERIFY(plain);
        const auto above =
            ProjectPath::of(QString(name).insert(3, QStringLiteral("../../")), For::New);
        QVERIFY2(above, above ? "" : qPrintable(above.error().message));
        QCOMPARE(above.value(), plain.value());
    }

    // Such a folder comes from another system. Qt takes its dot off, also behind "//?/", so the
    // lock would be for its file and the saving would go to the one in the folder without the dot.
    void folderThatEndsWithADot() {
        const QString folder = file(QStringLiteral("sub"));
        QVERIFY(QDir().mkdir(folder));
        const std::wstring dotted =
            L"\\\\?\\" + QDir::toNativeSeparators(folder + u'.').toStdWString();
        QVERIFY(::CreateDirectoryW(dotted.c_str(), nullptr));
        const auto removed = qScopeGuard([&] {
            ::DeleteFileW((dotted + L"\\job.hbl").c_str());
            ::RemoveDirectoryW(dotted.c_str());
        });
        const QString typed = QStringLiteral("//?/") + folder + QStringLiteral("./job.hbl");
        QCOMPARE(codeOf(typed, For::New), QStringLiteral("invalid_path"));
        const HANDLE made = ::CreateFileW((dotted + L"\\job.hbl").c_str(), GENERIC_WRITE, 0,
                                          nullptr, CREATE_NEW, 0, nullptr);
        QVERIFY(made != INVALID_HANDLE_VALUE);
        ::CloseHandle(made);
        QCOMPARE(codeOf(typed, For::Existing), QStringLiteral("invalid_path"));
        // Typed as usual the dot goes at once, and that is the folder without it.
        const auto plain = ProjectPath::of(folder + QStringLiteral("/job.hbl"), For::New);
        const auto usual = ProjectPath::of(folder + QStringLiteral("./job.hbl"), For::New);
        QVERIFY(plain && usual);
        QCOMPARE(usual.value(), plain.value());
        QCOMPARE(codeOf(folder + QStringLiteral("/job.hbl"), For::Existing),
                 QStringLiteral("not_found"));
    }
    // More than 260 characters, and short names on the way.
    void shortNamesOfADeepFolder() {
        QString folder = m_dir->path();
        for (int i = 0; i < 3; ++i)
            folder += u'/' + QString(120, u'd') + QString::number(i);
        QVERIFY(QDir().mkpath(folder));
        const std::wstring whole = L"\\\\?\\" + QDir::toNativeSeparators(folder).toStdWString();
        std::wstring shorter(2000, 0);
        shorter.resize(::GetShortPathNameW(whole.c_str(), shorter.data(), 2000));
        QVERIFY(!shorter.empty());
        const auto plain = ProjectPath::of(folder + QStringLiteral("/job.hbl"), For::New);
        const auto typed = ProjectPath::of(
            QString::fromStdWString(shorter) + QStringLiteral("\\job.hbl"), For::New);
        QVERIFY(plain && typed);
        QCOMPARE(typed.value(), plain.value());
        QCOMPARE(typed.value().file(), plain.value().file());
    }
    // Saving puts another file in its place. Whoever asks meanwhile gets the same path or none.
    void shortNameWhileSaved() {
        const QString name = file(QStringLiteral("a long name for a job.hbl"));
        write(name);
        std::wstring shorter(1000, 0);
        shorter.resize(::GetShortPathNameW(name.toStdWString().c_str(), shorter.data(), 1000));
        const QString typed = QString::fromStdWString(shorter);
        const auto plain = ProjectPath::of(name, For::Existing);
        QVERIFY(plain);
        std::atomic<bool> isDone = false;
        std::unique_ptr<QThread> saving(QThread::create([&] {
            const std::wstring to = name.toStdWString();
            const std::wstring from = to + L"2";
            while (!isDone) {
                std::ofstream(std::filesystem::path(from)) << "new";
                ::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        }));
        saving->start();
        QStringList others;
        int found = 0;
        for (QElapsedTimer time; !time.isValid() || time.elapsed() < 2000;) {
            if (!time.isValid())
                time.start();
            const auto asked = ProjectPath::of(typed, For::Existing);
            if (asked && asked.value() == plain.value())
                ++found;
            else if (asked)
                others << asked.value().file();
        }
        isDone = true;
        QVERIFY(saving->wait(10000));
        QCOMPARE(others, QStringList());
        QVERIFY(found > 0);
    }

    // What is refused for a moment works if it is asked again, and what is refused for good is
    // told soon.
    void refusedForAMoment() {
        const ProjectPath path = project();
        Registration host(PathLock::take(registry(), path).value());
        const QString name = recordFile(path);
        // Nothing write-protected can be replaced there.
        write(name);
        const std::wstring native = QDir::toNativeSeparators(name).toStdWString();
        QVERIFY(::SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_READONLY));
        QElapsedTimer time;
        time.start();
        QVERIFY(host.publish());
        QVERIFY2(time.elapsed() >= 200 && time.elapsed() < 2000,
                 qPrintable(QString::number(time.elapsed())));
        const std::unique_ptr<QThread> later(QThread::create([native] {
            QThread::msleep(60);
            ::SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_NORMAL);
        }));
        later->start();
        const auto error = host.publish();
        QVERIFY(later->wait());
        QVERIFY2(!error, error ? qPrintable(error->message) : "");
        QCOMPARE(*registry().find(path).value(), host.record());
    }

    // Asking does not disturb the one who has it.
    void pipeOfAnother() {
        const QString address = QStringLiteral("hc-") + randomId();
        QLocalServer first;
        QVERIFY(first.listen(address));
        QLocalServer second;
        QVERIFY(!listenPrivately(second, address));
        QVERIFY(!second.isListening());
        QLocalSocket client;
        client.connectToServer(address);
        QVERIFY(client.waitForConnected(5000));
        QVERIFY(first.waitForNewConnection(5000));
    }
#endif

    // --- Clients -------------------------------------------------------------------------

    void badHosts_data() {
        QTest::addColumn<QByteArray>("says");
        QTest::addColumn<bool>("closes");
        QTest::addColumn<QString>("code");
        QTest::addColumn<int>("atMost"); // ms
        const auto message = [](const QByteArray& json) {
            return *frameBytes(FrameKind::Message, json);
        };
        const QString failed = QStringLiteral("host_failed");
        const QString silent = QStringLiteral("host_silent");
        const QString busy = QStringLiteral("busy");
        QTest::newRow("silent") << QByteArray() << false << silent << 6000;
        QTest::newRow("closes") << QByteArray() << true << busy << 6000;
        QTest::newRow("half a frame")
            << QByteArray("\x05\0\0\0\x01{", 6) << false << silent << 6000;
        QTest::newRow("half, closes") << QByteArray("\x05\0\0\0\x01{", 6) << true << busy << 6000;
        QTest::newRow("garbage") << QByteArray(64, '\xff') << false << failed << 1500;
        QTest::newRow("http") << QByteArray("HTTP/1.1 400 Bad\r\n\r\n") << true << failed << 1500;
        QTest::newRow("no json") << message("nonsense") << false << failed << 1500;
        QTest::newRow("other id") << message(*resultPayload(2, QJsonObject())) << false << failed
                                  << 1500;
        QTest::newRow("empty result")
            << message(*resultPayload(1, QJsonObject())) << false << failed << 1500;
        QTest::newRow("notification first")
            << message(*notificationPayload(QStringLiteral("session.file"), {})) << false << failed
            << 1500;
        QTest::newRow("closing") << FakeHost::refusal("closing") << true << busy << 6000;
        QTest::newRow("stale") << FakeHost::refusal("stale_instance") << true << busy << 6000;
        QTest::newRow("version") << FakeHost::refusal("version") << true
                                 << QStringLiteral("version") << 1500;
    }
    // Each is told apart, in the time that was allowed, and none is evicted.
    void badHosts() {
        QFETCH(QByteArray, says);
        QFETCH(bool, closes);
        QFETCH(QString, code);
        QFETCH(int, atMost);
        const ProjectPath path = project();
        FakeHost host(registry(), path, [&](QLocalSocket& socket, int) {
            socket.write(says);
            if (closes)
                socket.disconnectFromServer();
        });
        QVERIFY(host.start());
        const HostRecord record = host.registration->record();
        const auto client = look(registry(), path, {.total = 1200ms, .hello = 400ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QCOMPARE(client->code(), code);
        QVERIFY2(client->took < atMost, qPrintable(QString::number(client->took)));
        QCOMPARE(*registry().find(path).value(), record);
        // A pipe on Windows is no file.
        QCOMPARE(QFile::exists(host.registration->address().value()), socketRules().inFolder);
    }

#ifdef Q_OS_UNIX
    // So many wait already that the system lets nobody else connect. After the time for one
    // connection a host of its own is tried, which loses.
    void nobodyAccepts() {
        const ProjectPath path = project();
        Registration host(PathLock::take(registry(), path).value());
        const QByteArray address = QFile::encodeName(host.address().value());
        sockaddr_un name{};
        name.sun_family = AF_UNIX;
        QVERIFY(std::size_t(address.size()) < sizeof name.sun_path);
        std::ranges::copy(address, name.sun_path);
        const auto* where = static_cast<const sockaddr*>(static_cast<const void*>(&name));
        const int server = ::socket(AF_UNIX, SOCK_STREAM, 0);
        const int waiting = ::socket(AF_UNIX, SOCK_STREAM, 0);
        // Not for the host that is started below. macOS has no SOCK_CLOEXEC.
        for (const int each : {server, waiting})
            QCOMPARE(::fcntl(each, F_SETFD, FD_CLOEXEC), 0);
        QCOMPARE(::bind(server, where, sizeof name), 0);
#ifdef Q_OS_MACOS
        constexpr int kOnlyOne = 1; // 0 means as many as the system allows there
#else
        constexpr int kOnlyOne = 0; // one more than asked for may wait
#endif
        QCOMPARE(::listen(server, kOnlyOne), 0);
        QCOMPARE(::connect(waiting, where, sizeof name), 0);
        QVERIFY(!host.publish());
        const auto client = look(registry(), path, {.total = 3s, .connect = 300ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        ::close(waiting);
        ::close(server);
        QCOMPARE(client->code(), QStringLiteral("busy"));
        QVERIFY(QFile::exists(file(QStringLiteral("starts"))));
        QCOMPARE(*registry().find(path).value(), host.record());
    }
#endif

    void replyByteByByte() {
        const ProjectPath path = project();
        std::optional<FakeHost> host;
        host.emplace(registry(), path, [&](QLocalSocket& socket, int) {
            // One timer for all of them: many would not go off in their order on Windows.
            auto* timer = new QTimer(&socket);
            QObject::connect(
                timer, &QTimer::timeout, &socket,
                [&socket, timer, all = host->welcome(), sent = qsizetype(0)]() mutable {
                    socket.write(all.sliced(sent, 1));
                    socket.flush();
                    if (++sent == all.size())
                        timer->stop();
                });
            timer->start(1);
        });
        QVERIFY(host->start());
        // A busy computer takes much longer than a millisecond for each byte.
        const auto client = look(registry(), path, {.total = 60s, .hello = 50s});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 70000);
        QCOMPARE(client->code(), QStringLiteral("found"));
        QVERIFY(client->connection->rest.isEmpty());
        QVERIFY(!client->connection->process);
    }

    // A host that was silent once and then answers is not one the user should stop.
    void silentOnlyOnce() {
        const ProjectPath path = project();
        FakeHost host(registry(), path, [&](QLocalSocket& socket, int count) {
            if (count > 1) {
                socket.write(FakeHost::refusal("busy"));
                socket.disconnectFromServer();
            }
        });
        QVERIFY(host.start());
        const auto client = look(registry(), path, {.total = 2500ms, .hello = 300ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QVERIFY(host.connections > 2);
        QCOMPARE(client->code(), QStringLiteral("busy"));
    }

    // The first host is silent and ends. What comes after it is not blamed on it.
    void silentThenGone_data() {
        QTest::addColumn<bool>("hasNext");
        QTest::newRow("no record") << false;
        QTest::newRow("a record without a host") << true;
    }
    void silentThenGone() {
        QFETCH(bool, hasNext);
        const ProjectPath path = project();
        std::optional<FakeHost> host;
        host.emplace(registry(), path, [](QLocalSocket&, int) {});
        QVERIFY(host->start());
        const auto client =
            look(registry(), path, {.total = 1500ms, .hello = 200ms}, Mode::Open, QString());
        QTRY_VERIFY_WITH_TIMEOUT(host->connections == 2, 10000);
        host.reset();
        std::optional<Registration> next;
        if (hasNext) {
            next.emplace(PathLock::take(registry(), path).value());
            QVERIFY(!next->publish());
        }
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QCOMPARE(client->code(), QStringLiteral("busy"));
    }

    // Also if there was no time for a whole hello.
    void silentAllTheTime() {
        const ProjectPath path = project();
        FakeHost host(registry(), path, [](QLocalSocket&, int) {});
        QVERIFY(host.start());
        const auto client = look(registry(), path, {.total = 600ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QCOMPARE(client->code(), QStringLiteral("host_silent"));
    }

    // It answers each time after a while. The time of the last hello is cut short by the end of
    // all of it, which does not make the host silent.
    void slowButNotSilent() {
        const ProjectPath path = project();
        FakeHost host(registry(), path, [&](QLocalSocket& socket, int) {
            QTimer::singleShot(400, &socket, [&socket] {
                socket.write(FakeHost::refusal("busy"));
                socket.disconnectFromServer();
            });
        });
        QVERIFY(host.start());
        // Attempts begin at about 0, 500 and 1000 ms, and 5 s are allowed for each hello.
        const auto client = look(registry(), path, {.total = 1200ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QVERIFY(host.connections > 1);
        QCOMPARE(client->code(), QStringLiteral("busy"));
    }

    // The same with one that hangs up each time without a word.
    void hangsUpAfterAWhile() {
        const ProjectPath path = project();
        FakeHost host(registry(), path, [](QLocalSocket& socket, int) {
            QTimer::singleShot(400, &socket, [&socket] { socket.disconnectFromServer(); });
        });
        QVERIFY(host.start());
        const auto client = look(registry(), path, {.total = 1200ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QVERIFY(host.connections > 1);
        QCOMPARE(client->code(), QStringLiteral("busy"));
    }

    // One that hangs up is told by two signals on some systems. The second must neither end the
    // next attempt, which may begin at once, nor count as another one.
    void hangsUpOnce_data() {
        QTest::addColumn<int>("times");
        QTest::addColumn<int>("retry"); // ms
        QTest::newRow("at once") << 1 << 0;
        QTest::newRow("many, at once") << 30 << 0;
        QTest::newRow("later") << 3 << 60;
    }
    void hangsUpOnce() {
        QFETCH(int, times);
        QFETCH(int, retry);
        const ProjectPath path = project();
        std::optional<FakeHost> host;
        host.emplace(registry(), path, [&](QLocalSocket& socket, int count) {
            if (count <= times)
                socket.disconnectFromServer();
            else
                QTimer::singleShot(150, &socket, [&] { socket.write(host->welcome()); });
        });
        QVERIFY(host->start());
        const auto client =
            look(registry(), path, {.retry = std::chrono::milliseconds(retry)}, Mode::Open, {});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QCOMPARE(client->code(), QStringLiteral("found"));
        QCOMPARE(host->connections, times + 1);
        QVERIFY2(client->took >= times * retry + 100, qPrintable(QString::number(client->took)));
    }

    // It is found once, and who takes over the socket is told of its end.
    void answersAndHangsUp() {
        const ProjectPath path = project();
        std::optional<FakeHost> host;
        host.emplace(registry(), path, [&](QLocalSocket& socket, int) {
            socket.write(host->welcome());
            socket.disconnectFromServer();
        });
        QVERIFY(host->start());
        for (int i = 0; i < 20; ++i) {
            HostFinder finder(registry(), path, Role::Gui, Mode::Open, {}, {});
            std::optional<HostConnection> taken;
            int ends = 0;
            connect(&finder, &HostFinder::found, &finder, [&] {
                taken.emplace(finder.take());
                connect(taken->socket.get(), &QLocalSocket::disconnected, &finder, [&] { ++ends; });
            });
            const QSignalSpy found(&finder, &HostFinder::found);
            const QSignalSpy failed(&finder, &HostFinder::failed);
            finder.start();
            QTRY_VERIFY_WITH_TIMEOUT(ends == 1 || !failed.isEmpty(), 10000);
            QTest::qWait(5);
            QCOMPARE(found.size(), 1);
            QCOMPARE(failed.size(), 0);
            QCOMPARE(ends, 1);
        }
    }

    // It hung up once and hangs since then, for longer than a hello may take.
    void silentAfterHangingUp() {
        const ProjectPath path = project();
        FakeHost host(registry(), path, [](QLocalSocket& socket, int count) {
            if (count == 1)
                socket.disconnectFromServer();
        });
        QVERIFY(host.start());
        const auto client = look(registry(), path, {.total = 1500ms, .hello = 300ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QCOMPARE(client->code(), QStringLiteral("host_silent"));
    }

    // It answered once and hangs since then, for longer than a hello may take.
    void silentAfterAnAnswer() {
        const ProjectPath path = project();
        FakeHost host(registry(), path, [](QLocalSocket& socket, int count) {
            if (count == 1) {
                socket.write(FakeHost::refusal("busy"));
                socket.disconnectFromServer();
            }
        });
        QVERIFY(host.start());
        const auto client = look(registry(), path, {.total = 1500ms, .hello = 300ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
        QCOMPARE(client->code(), QStringLiteral("host_silent"));
    }

#ifdef Q_OS_UNIX
    void unwantedProcess_data() {
        QTest::addColumn<QByteArray>("script");
        QTest::addColumn<QString>("how");
        const QByteArray itself = "trap '' TERM HUP INT\nexec /bin/sleep 30\n";
        // What it started keeps the error output open, and is not killed with it.
        const QByteArray child = "/bin/sleep 4\nexit 3\n";
        const QByteArray stopped = "kill -STOP $$\n";
        const QByteArray talks = "while :; do echo talk >&2; done\n";
        for (const char* how : {"found", "failed", "deleted"}) {
            const QString end = QString::fromLatin1(how);
            QTest::addRow("%s, ignores signals", how) << itself << end;
            QTest::addRow("%s, has a child", how) << child << end;
            QTest::addRow("%s, is stopped", how) << stopped << end;
            QTest::addRow("%s, talks", how) << talks << end;
        }
    }
    // A process that is not wanted any more is gone at once, without a complaint, and the
    // program does not stand still for it.
    void unwantedProcess() {
        QFETCH(QByteArray, script);
        QFETCH(QString, how);
        QTest::failOnWarning();
        const ProjectPath path = project();
        std::optional<FakeHost> host;
        host.emplace(registry(), path,
                     [&](QLocalSocket& socket, int) { socket.write(host->welcome()); });
        QVERIFY(host->listen());
        const QString program = file(QStringLiteral("program"));
        const QString number = file(QStringLiteral("number"));
        write(program, "#!/bin/sh\necho $$ > '" + QFile::encodeName(number) + "'\n" + script);
        QVERIFY(
            QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const auto client = look(registry(), path, {.total = 1500ms}, Mode::Open, program);
        const auto readNumber = [&] {
            QFile in(number);
            return in.open(QIODevice::ReadOnly) ? in.readAll().trimmed().toInt() : 0;
        };
        QTRY_VERIFY_WITH_TIMEOUT(readNumber() > 0, 10000);
        QTest::qWait(100);

        // The longest time without a turn of the event loop.
        QElapsedTimer clock;
        clock.start();
        qint64 longest = 0;
        QTimer turns;
        connect(&turns, &QTimer::timeout, &turns,
                [&] { longest = std::max(longest, clock.restart()); });
        turns.start(1);
        if (how == u"deleted") {
            clock.restart();
            client->finder.reset();
            longest = clock.elapsed();
        } else {
            if (how == u"found")
                QVERIFY(!host->registration->publish());
            QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 20000);
            QCOMPARE(client->code(), how == u"found" ? how : QStringLiteral("busy"));
            QTest::qWait(20);
            QVERIFY(!client->connection || !client->connection->process);
        }
        // Ended, and nothing of it is left in the table of processes.
        QCOMPARE(::kill(pid_t(readNumber()), 0), -1);
        QVERIFY2(longest < 700, qPrintable(QString::number(longest)));
    }
#endif

#ifdef Q_OS_UNIX
    // docs/protocol.md: "The GUI keeps its own launched child handle only when that child won
    // the lock and completed the starter handshake."
    void processOfALoser() {
        const ProjectPath path = project();
        std::optional<FakeHost> host;
        host.emplace(registry(), path,
                     [&](QLocalSocket& socket, int) { socket.write(host->welcome()); });
        QVERIFY(host->listen());
        // A host that is slow to notice that it has lost.
        const QString slow = file(QStringLiteral("slow"));
        write(slow, "#!/bin/sh\nexec /bin/sleep 20\n");
        QVERIFY(
            QFile::setPermissions(slow, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const auto client = look(registry(), path, {}, Mode::Open, slow);
        QTest::qWait(300);
        QVERIFY(!client->isDone());
        QVERIFY(!host->registration->publish());
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QCOMPARE(client->code(), QStringLiteral("found"));
        const auto& process = client->connection->process;
        QCOMPARE(client->connection->host.pid, QCoreApplication::applicationPid());
        QVERIFY(!process || process->processId() == client->connection->host.pid);
    }

    // "Reject symlinks in the registry."
    void linkInPlaceOfTheSocket() {
        const ProjectPath path = project();
        std::optional<FakeHost> host;
        host.emplace(registry(), path,
                     [&](QLocalSocket& socket, int) { socket.write(host->welcome()); });
        QVERIFY(listenPrivately(host->server, file(QStringLiteral("elsewhere"))));
        QVERIFY(makeLink(file(QStringLiteral("elsewhere")), host->registration->address().value()));
        QVERIFY(!host->registration->publish());
        const auto client = look(registry(), path, {.total = 1200ms});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QVERIFY(!client->connection);
    }

    // What the hint of `unsafe_runtime_dir` tells the user to do, while a window without
    // projects is open and keeps its Registry.
    void folderRemovedMeanwhile() {
        const ProjectPath path = project();
        const Registry kept = registry();
        QVERIFY(QDir(folder()).removeRecursively());
        const auto client = look(kept, path, {.total = 3s});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 15000);
        QCOMPARE(client->code(), QStringLiteral("found"));
        const auto again = look(registry(), path, {.total = 25s});
        QTRY_VERIFY_WITH_TIMEOUT(again->isDone(), 30000);
        QCOMPARE(again->code(), QStringLiteral("found"));
    }

    // Hosts without clients, all at once: the lock alone decides.
    void hostsRace() {
        for (int round = 0; round < 5; ++round) {
            const ProjectPath path = project(QStringLiteral("r%1.hbl").arg(round));
            std::vector<std::unique_ptr<QProcess>> hosts;
            for (int i = 0; i < 8; ++i) {
                hosts.push_back(std::make_unique<QProcess>());
                hosts.back()->start(QStringLiteral(HOBEL_STUB_HOST),
                                    {QStringLiteral("host"), QStringLiteral("--path"),
                                     path.toPass(), QStringLiteral("--mode"),
                                     QStringLiteral("open"), QStringLiteral("--starter"),
                                     randomId()});
            }
            const auto running = [&] {
                return std::ranges::count_if(
                    hosts, [](const auto& h) { return h->state() != QProcess::NotRunning; });
            };
            QTRY_COMPARE_WITH_TIMEOUT(running(), 1, 30000);
            QTRY_VERIFY_WITH_TIMEOUT(registry().find(path).value(), 15000);
            const HostRecord winner = *registry().find(path).value();
            for (const auto& host : hosts) {
                if (host->state() == QProcess::NotRunning)
                    QCOMPARE(host->exitCode(), 2);
                else
                    QCOMPARE(host->processId(), winner.pid);
            }
            for (const auto& host : hosts) {
                host->kill();
                host->waitForFinished();
            }
        }
    }

    // Killed at any moment, from before the lock to after the record. The next one takes over.
    void killedAtAnyMoment() {
        const ProjectPath path = project();
        const Registry shared = registry();
        for (int round = 0; round < 40; ++round) {
            QProcess host;
            host.start(QStringLiteral(HOBEL_STUB_HOST),
                       {QStringLiteral("host"), QStringLiteral("--path"), path.toPass(),
                        QStringLiteral("--mode"), QStringLiteral("open"),
                        QStringLiteral("--starter"), randomId()});
            QVERIFY(host.waitForStarted());
            QTest::qSleep(QRandomGenerator::global()->bounded(60));
            host.kill();
            QVERIFY(host.waitForFinished());
            const auto lock = PathLock::take(shared, path);
            QVERIFY2(lock, qPrintable(lock ? QString() : lock.error().message));
            QVERIFY(!shared.find(path).value());
        }
        const auto client = look(shared, path, {.total = 25s});
        QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 30000);
        QCOMPARE(client->code(), QStringLiteral("found"));
        // One lock, one record, one socket. More is what killed hosts left for good.
        qInfo() << "entries left:"
                << QDir(folder()).entryList(QDir::AllEntries | QDir::System | QDir::Hidden |
                                            QDir::NoDotAndDotDot);
    }
#endif

    // Clients that spell the path in different ways race for a host.
    void spellingsRace() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QVERIFY(QDir(m_dir->path()).mkpath(QString::fromUtf8("Ąžuolas/x")));
        const QString name = QString::fromUtf8("Ąžuolas/Lenta.hbl");
        project(name);
        QVERIFY(makeLink(file(name), file(QStringLiteral("l.hbl"))));
        QVERIFY(makeLink(file(QString::fromUtf8("Ąžuolas")), file(QStringLiteral("d"))));
        QVERIFY(makeLink(file(QStringLiteral("l.hbl")), file(QStringLiteral("ll.hbl"))));
        std::vector<std::unique_ptr<Client>> clients;
        for (const QString& other :
             {name, QStringLiteral("l.hbl"), QStringLiteral("ll.hbl"),
              QStringLiteral("d/Lenta.hbl"), QStringLiteral("d//./x/../Lenta.hbl"),
              QStringLiteral("d/Lenta.hbl/")})
            clients.push_back(look(registry(), ProjectPath::of(file(other), For::Existing).value(),
                                   {.total = 25s}));
        for (const auto& client : clients) {
            QTRY_VERIFY_WITH_TIMEOUT(client->isDone(), 30000);
            QCOMPARE(client->code(), QStringLiteral("found"));
            QCOMPARE(client->connection->host, clients.front()->connection->host);
        }
    }

    // Nobody can say which file that is.
    void linkInACircle() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QVERIFY(makeLink(file(QStringLiteral("loop")), file(QStringLiteral("loop"))));
        QVERIFY(!codeOf(file(QStringLiteral("loop")), For::Existing).isEmpty());
        QVERIFY(!codeOf(file(QStringLiteral("loop")), For::New).isEmpty());
        QCOMPARE(codeOf(file(QStringLiteral("loop/new")), For::New), QStringLiteral("not_found"));
    }
};

HOBEL_TEST_MAIN(RegistryReview)
#include "review_registry.moc"
