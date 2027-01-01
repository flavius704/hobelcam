// SPDX-License-Identifier: EUPL-1.2
#include "doc/system_path.h"
#include "proto/host_finder.h"
#include "proto/registry.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <memory>
#include <optional>
#include <thread>

#ifdef Q_OS_WIN
#include <QLocalServer>
#include <QLocalSocket>
#include <QThread>

#include <windows.h>
#endif

using namespace hobel;
using namespace hobel::proto;
using hobel::test::addName;
using hobel::test::canMakeLinks;
using hobel::test::makeLink;
using For = ProjectPath::For;

namespace {

QString u8(const char* text) {
    return QString::fromUtf8(text);
}

const QString kId = QStringLiteral("0123456789abcdef0123456789abcdef");

} // namespace

class RegistryTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const QString& name) const { return m_dir->path() + u'/' + name; }
    QString folder() const { return file(QStringLiteral("registry")); }
    Registry registry() const { return Registry::open(folder(), socketRules()).value(); }

    void write(const QString& path, const QByteArray& bytes = {}) const {
        QFile out(path);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QCOMPARE(out.write(bytes), bytes.size());
        out.close();
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner));
    }
    ProjectPath project(const QString& name) const {
        write(file(name));
        return ProjectPath::of(file(name), For::Existing).value();
    }
    QString recordFile(const ProjectPath& path) const {
        return folder() + u'/' + path.key() + QStringLiteral(".json");
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
    }

    void records() {
        const QString path = QStringLiteral("/work/job.hbl");
        const HostRecord record{path, kId, 2071, 1};
        // The example of the protocol, with its members in any order.
        const QByteArray example =
            "{\"path\":\"/work/job.hbl\",\"socket\":\"hc-0123456789abcdef0123456789abcdef\","
            "\"instance\":\"0123456789abcdef0123456789abcdef\",\"pid\":2071,\"major\":1}";
        QCOMPARE(readRecord(example, path), record);
        QCOMPARE(readRecord(recordBytes(record), path), record);
        const HostRecord other{u8("/darbas/Ąžuolas \"1\"\n.hbl"), kId, 1, 3};
        QCOMPARE(readRecord(recordBytes(other), other.path), other);

        QVERIFY(!readRecord(example, QStringLiteral("/work/Job.hbl")));
        for (const auto& [from, to] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"hc-0", "hc-1"},
                 {"\"hc-", "\"/tmp/hc-"},
                 {"\"instance\":\"0", "\"instance\":\"1"},
                 {"2071", "0"},
                 {"2071", "-5"},
                 {"2071", "2071.5"},
                 {"2071", "\"2071\""},
                 {"\"major\":1", "\"major\":0"},
                 {"\"major\":1", "\"minor\":1"},
                 {"\"major\":1", "\"major\":1,\"major\":1"},
                 {"}", ""},
                 {"}", "}x"}}) {
            QByteArray bad = example;
            bad.replace(from, to);
            QVERIFY(bad != example);
            QVERIFY2(!readRecord(bad, path), bad.constData());
        }
        // Capital digits, in both places alike.
        QVERIFY(!readRecord(QByteArray(example).replace("abcdef", "ABCDEF"), path));
        QVERIFY(!readRecord({}, path));
        QVERIFY(!readRecord("[]", path));
    }

    void randomIds() {
        const QString one = randomId();
        QVERIFY(isRandomId(one));
        QVERIFY(one != randomId());
        QVERIFY(!isRandomId(one.first(31)));
        QVERIFY(!isRandomId(one + u'0'));
        QVERIFY(!isRandomId(one.first(31) + u'g'));
        QVERIFY(!isRandomId(one.first(31) + u'A'));
        const ProjectPath untitled = ProjectPath::untitled();
        QVERIFY(untitled.isUntitled());
        QCOMPARE(ProjectPath::readUntitled(untitled.toPass()), untitled);
        QVERIFY(!ProjectPath::readUntitled(QStringLiteral("untitled:1")));
        QVERIFY(!ProjectPath::readUntitled(QStringLiteral("Untitled:") + kId));
        QVERIFY(!ProjectPath::readUntitled(kId));
    }

    void paths() {
        const ProjectPath path = project(u8("Ąžuolas.hbl"));
        QVERIFY(!path.isUntitled());
        QVERIFY(path.file().endsWith(u8("/Ąžuolas.hbl")));
        QCOMPARE(path.key(),
                 QString::fromLatin1(
                     QCryptographicHash::hash(path.shared().toUtf8(), QCryptographicHash::Sha256)
                         .toHex()));
        const auto code = [&](const QString& text, For use) {
            const auto made = ProjectPath::of(text, use);
            return made ? QString() : made.error().code;
        };
        QCOMPARE(code({}, For::Existing), QStringLiteral("invalid_path"));
        QCOMPARE(code(file(QStringLiteral("a")) + QChar(0), For::New),
                 QStringLiteral("invalid_path"));
        QCOMPARE(code(file(QStringLiteral("a")) + QChar(0xd800), For::New),
                 QStringLiteral("invalid_path"));
        QCOMPARE(code(file(QStringLiteral("no.hbl")), For::Existing), QStringLiteral("not_found"));
        QCOMPARE(code(m_dir->path(), For::Existing), QStringLiteral("not_a_file"));
        QCOMPARE(code(file(QStringLiteral("no/new.hbl")), For::New), QStringLiteral("not_found"));
        QCOMPARE(code(file(u8("Ąžuolas.hbl")), For::New), QStringLiteral("already_exists"));
        QCOMPARE(code(file(QStringLiteral("new.hbl")), For::New), QString());
    }

    // The path does not change when the file is created.
    void newThenExisting() {
        const QString name = file(u8("Nauja lenta.hbl"));
        const ProjectPath before = ProjectPath::of(name, For::New).value();
        write(name);
        QCOMPARE(ProjectPath::of(name, For::Existing).value(), before);
        QCOMPARE(QDir(m_dir->path()).entryList(QDir::Files), QStringList{u8("Nauja lenta.hbl")});
    }

    void locks() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        auto held = std::make_optional(PathLock::take(registry(), path).value());
        const auto second = PathLock::take(registry(), path);
        QVERIFY(!second);
        QCOMPARE(second.error().code, QStringLiteral("busy"));
        QVERIFY(PathLock::take(registry(), project(QStringLiteral("b.hbl"))));
        held.reset();
        QVERIFY(PathLock::take(registry(), path));
        QVERIFY(QFile::exists(folder() + u'/' + path.key() + QStringLiteral(".lock")));
    }

    // One gets the lock, the other hears "busy", also while the file of the lock is being made.
    void locksAtTheSameTime() {
        const Registry both[] = {registry(), registry()};
        std::atomic<int> arrived = 0;
        for (int round = 0; round < 500; ++round) {
            const ProjectPath path = project(QStringLiteral("%1.hbl").arg(round));
            std::optional<doc::Result<PathLock>> taken[2];
            const auto take = [&](int i) {
                ++arrived;
                while (arrived < 2 * round + 2) {
                }
                taken[i].emplace(PathLock::take(both[i], path));
            };
            std::thread other([&] { take(1); });
            take(0);
            other.join();
            QCOMPARE(int(bool(*taken[0])) + int(bool(*taken[1])), 1);
            const auto& refused = *taken[0] ? *taken[1] : *taken[0];
            QCOMPARE(refused.error().code, QStringLiteral("busy"));
        }
    }

    void registration() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        {
            Registration host(PathLock::take(registry(), path).value());
            QVERIFY(!registry().find(path).value());
            QVERIFY(!host.publish());
            QCOMPARE(*registry().find(path).value(), host.record());
            QVERIFY(isRandomId(host.record().instance));
            Registration moved(std::move(host));
            QVERIFY(registry().find(path).value());
        }
        QVERIFY(!registry().find(path).value());
        QVERIFY(PathLock::take(registry(), path));
    }

    void saveAs() {
        const ProjectPath from = project(QStringLiteral("a.hbl"));
        const ProjectPath to = project(QStringLiteral("b.hbl"));
        Registration host(PathLock::take(registry(), from).value());
        QVERIFY(!host.publish());
        const HostRecord before = host.record();
        // While the file is replaced, both paths lead here.
        QVERIFY(!host.startMove(PathLock::take(registry(), to).value()));
        QCOMPARE(host.path(), from);
        QCOMPARE(registry().find(from).value()->instance, before.instance);
        QCOMPARE(registry().find(to).value()->instance, before.instance);
        QCOMPARE(PathLock::take(registry(), from).error().code, QStringLiteral("busy"));
        QCOMPARE(PathLock::take(registry(), to).error().code, QStringLiteral("busy"));
        host.finishMove();
        QCOMPARE(host.path(), to);
        QVERIFY(!registry().find(from).value());
        const HostRecord after = *registry().find(to).value();
        QCOMPARE(after.instance, before.instance);
        QCOMPARE(after.path, to.shared());
        QVERIFY(PathLock::take(registry(), from));
        QCOMPARE(PathLock::take(registry(), to).error().code, QStringLiteral("busy"));
    }

    void saveAsRefused() {
        const ProjectPath from = project(QStringLiteral("a.hbl"));
        const ProjectPath to = project(QStringLiteral("b.hbl"));
        std::optional<Registration> host(std::in_place, PathLock::take(registry(), from).value());
        QVERIFY(!host->publish());
        const HostRecord before = host->record();
        QVERIFY(!host->startMove(PathLock::take(registry(), to).value()));
        host->cancelMove();
        QCOMPARE(host->path(), from);
        QCOMPARE(registry().find(from).value(), std::optional(before));
        QVERIFY(!registry().find(to).value());
        QVERIFY(PathLock::take(registry(), to));
        // Again, and the host ends before the move does.
        QVERIFY(!host->startMove(PathLock::take(registry(), to).value()));
        host.reset();
        for (const ProjectPath& path : {from, to}) {
            QVERIFY(!registry().find(path).value());
            QVERIFY(PathLock::take(registry(), path));
        }
    }

    void removesOnlyWhatIsLeftBehind() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        const HostRecord old{path.shared(), kId, 1, 1};
        registry();
        write(recordFile(path), recordBytes(old));
        // Not a socket, though it has the name of one.
        write(folder() + u'/' + old.socket(), "keep");
        const auto lock = PathLock::take(registry(), path);
#ifdef Q_OS_UNIX
        QVERIFY(!lock);
        QCOMPARE(lock.error().code, QStringLiteral("unsafe_runtime_dir"));
        QVERIFY(QFile::exists(folder() + u'/' + old.socket()));
#endif
    }

    void recordTooLarge() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        registry();
        write(recordFile(path), QByteArray(64 * 1024 + 1, ' '));
        QVERIFY(!registry().find(path).value());
        QVERIFY(PathLock::take(registry(), path));
    }

    void links() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        QVERIFY(makeLink(file(QStringLiteral("a.hbl")), file(QStringLiteral("l.hbl"))));
        QCOMPARE(ProjectPath::of(file(QStringLiteral("l.hbl")), For::Existing).value(), path);
        // Saving would go to where the link leads.
        QVERIFY(makeLink(file(QStringLiteral("none")), file(QStringLiteral("dangling"))));
        QCOMPARE(ProjectPath::of(file(QStringLiteral("dangling")), For::New).error().code,
                 QStringLiteral("already_exists"));
        QVERIFY(addName(file(QStringLiteral("a.hbl")), file(QStringLiteral("h.hbl"))));
        QCOMPARE(ProjectPath::of(file(QStringLiteral("a.hbl")), For::Existing).error().code,
                 QStringLiteral("several_names"));
    }

#ifdef Q_OS_UNIX
    // Trying again for the sake of macOS must end, and must not make the folder anew.
    void lockInAFolderThatIsGone() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        const Registry gone = registry();
        QVERIFY(QDir(folder()).removeRecursively());
        QElapsedTimer passed;
        passed.start();
        QCOMPARE(PathLock::take(gone, path).error().code, QStringLiteral("runtime_dir_failed"));
        QVERIFY(passed.elapsed() < 2000);
        QVERIFY(!QFile::exists(folder()));
        QVERIFY(PathLock::take(registry(), path));
    }

    // On a disk that tells them apart, as here, these are two projects.
    void caseMatters() {
        write(file(QStringLiteral("a.hbl")));
        if (QFile::exists(file(QStringLiteral("A.hbl"))))
            QSKIP("this disk ignores case");
        const ProjectPath lower = project(QStringLiteral("a.hbl"));
        const ProjectPath upper = project(QStringLiteral("A.hbl"));
        QVERIFY(lower.key() != upper.key());
        const ProjectPath composed = project(QString(QChar(0xe9)));
        const ProjectPath two = project(QString(u'e') + QChar(0x301));
        QVERIFY(composed.key() != two.key());
    }

    void unsafeFolders_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("private") << 0700;
        QTest::newRow("others may read") << 0744;
        QTest::newRow("the group may enter") << 0710;
        QTest::newRow("all may write") << 0777;
    }
    void unsafeFolders() {
        QFETCH(int, mode);
        QVERIFY(QDir().mkdir(folder()));
        std::filesystem::permissions(folder().toStdString(), std::filesystem::perms(mode));
        const auto opened = Registry::open(folder(), socketRules());
        QCOMPARE(bool(opened), mode == 0700);
        if (!opened)
            QCOMPARE(opened.error().code, QStringLiteral("unsafe_runtime_dir"));
    }

    void linkedFolder() {
        QVERIFY(QDir().mkdir(file(QStringLiteral("real"))));
        std::filesystem::permissions(file(QStringLiteral("real")).toStdString(),
                                     std::filesystem::perms(0700));
        QVERIFY(makeLink(file(QStringLiteral("real")), folder()));
        QCOMPARE(Registry::open(folder(), socketRules()).error().code,
                 QStringLiteral("unsafe_runtime_dir"));
        // Nor the folder of another user.
        QCOMPARE(Registry::open(QStringLiteral("/etc"), socketRules()).error().code,
                 QStringLiteral("unsafe_runtime_dir"));
        QVERIFY(QFile::remove(folder()));
        write(folder());
        QVERIFY(!Registry::open(folder(), socketRules()));
    }

    void unsafeEntries() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        const HostRecord record{path.shared(), kId, 1, 1};
        registry();
        write(file(QStringLiteral("elsewhere")), recordBytes(record));
        QVERIFY(makeLink(file(QStringLiteral("elsewhere")), recordFile(path)));
        QCOMPARE(registry().find(path).error().code, QStringLiteral("unsafe_runtime_dir"));
        QVERIFY(QFile::remove(recordFile(path)));
        write(recordFile(path), recordBytes(record));
        QVERIFY(registry().find(path).value());
        QVERIFY(QFile::setPermissions(recordFile(path),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::WriteOther));
        QCOMPARE(registry().find(path).error().code, QStringLiteral("unsafe_runtime_dir"));

        const QString lock = folder() + u'/' + path.key() + QStringLiteral(".lock");
        QVERIFY(makeLink(file(QStringLiteral("elsewhere")), lock));
        QCOMPARE(PathLock::take(registry(), path).error().code,
                 QStringLiteral("unsafe_runtime_dir"));
    }

    // A folder that takes the place of the checked one is not used.
    void folderReplaced() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        const Registry before = registry();
        QVERIFY(QDir().rename(folder(), file(QStringLiteral("moved"))));
        QVERIFY(QDir().mkdir(folder()));
        Registration host(PathLock::take(before, path).value());
        QVERIFY(!host.publish());
        QVERIFY(QDir(folder()).isEmpty());
    }

    void socketPaths() {
        const HostRecord record{QStringLiteral("/a"), kId, 1, 1};
        registry();
        SocketRules rules = socketRules();
        const std::size_t needed = std::size_t(QFile::encodeName(folder()).size()) + 1 + 35;
        rules.shortFolder = file(QStringLiteral("s")).toStdString();
        rules.longest = needed;
        QCOMPARE(Registry::open(folder(), rules).value().address(record).value(),
                 folder() + u'/' + record.socket());
        QVERIFY(!QFile::exists(file(QStringLiteral("s"))));
        rules.longest = needed - 1;
        QCOMPARE(Registry::open(folder(), rules).value().address(record).value(),
                 file(QStringLiteral("s/")) + record.socket());
        QCOMPARE(QFile::permissions(file(QStringLiteral("s"))) & QFile::Permissions(0x0077), 0);
        rules.longest = 40;
        const auto refused = Registry::open(folder(), rules).value().address(record);
        QCOMPARE(refused.error().code, QStringLiteral("socket_path_too_long"));
        QVERIFY(refused.error().message.contains(QStringLiteral("40")));
        rules.longest = needed - 1;
        std::filesystem::permissions(file(QStringLiteral("s")).toStdString(),
                                     std::filesystem::perms(0755));
        QCOMPARE(Registry::open(folder(), rules).value().address(record).error().code,
                 QStringLiteral("unsafe_runtime_dir"));
    }
#endif

#ifdef Q_OS_WIN
    // Without a prefix the system takes no path of more than 260 characters.
    void longPathsOnWindows() {
        QString deep = m_dir->path();
        for (int i = 0; i < 6; ++i)
            deep += u'/' + QString(60, QChar(ushort('a' + i)));
        QVERIFY(QDir().mkpath(deep));
        const QString name = deep + QStringLiteral("/long.hbl");
        const auto before = ProjectPath::of(name, For::New);
        QVERIFY2(before, before ? "" : qPrintable(before.error().message));
        QFile out(name);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.close();
        QCOMPARE(ProjectPath::of(name, For::Existing).value(), before.value());

        const auto opened = Registry::open(deep + QStringLiteral("/registry"), socketRules());
        QVERIFY2(opened, opened ? "" : qPrintable(opened.error().message));
        Registration host(PathLock::take(opened.value(), before.value()).value());
        QVERIFY(!host.publish());
        QCOMPARE(*opened.value().find(before.value()).value(), host.record());
        QVERIFY(QFile::remove(name));
        QVERIFY(!ProjectPath::of(name, For::Existing));
    }

    // The system gets complete paths only, as it interprets nothing in long ones.
    void incompletePaths() {
        QVERIFY(QDir(m_dir->path()).mkpath(QStringLiteral("sub")));
        const QString whole = file(QStringLiteral("sub"));
        const auto expected = fileFacts(doc::systemPath(whole));
        QVERIFY(expected);
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(m_dir->path()));
        const QString disk = QDir::currentPath().first(2);
        QStringList wrong;
        for (const QString& other :
             {QStringLiteral("sub"), QStringLiteral("./x/../sub"), disk + QStringLiteral("sub"),
              QDir::currentPath().sliced(2) + QStringLiteral("/sub"),
              QDir::currentPath() + QStringLiteral("/x/..//sub/"),
              QDir::toNativeSeparators(QDir::currentPath()) + QStringLiteral("\\sub")}) {
            const auto facts = fileFacts(doc::systemPath(other));
            if (!facts || !facts->isSame(*expected))
                wrong << other;
        }
        QVERIFY(QDir::setCurrent(before));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u' ')));
        QVERIFY(doc::systemPath({}).empty());
        QCOMPARE(doc::systemPath(QStringLiteral("//server/share/a")).wstring(),
                 std::wstring(L"\\\\?\\UNC\\server\\share\\a"));
    }

    // The system stores "job.hbl." and "job.hbl " as job.hbl, and "job.hbl:x" is a part of it.
    void otherNamesOnWindows_data() {
        QTest::addColumn<QString>("added");
        for (const char* added : {".", " ", ". .", ":x", "::$DATA"})
            QTest::newRow(added) << QString::fromLatin1(added);
    }
    void otherNamesOnWindows() {
        QFETCH(QString, added);
        const QString name = file(QStringLiteral("job.hbl"));
        const auto fresh = ProjectPath::of(name, For::New);
        const auto other = ProjectPath::of(name + added, For::New);
        if (other)
            QCOMPARE(other.value(), fresh.value());
        else
            QCOMPARE(other.error().code, QStringLiteral("invalid_path"));
        write(name);
        QVERIFY(!ProjectPath::of(name + added, For::New));
        if (const auto existing = ProjectPath::of(name + added, For::Existing))
            QCOMPARE(existing.value(), fresh.value());
    }
    void namesOfDevices() {
        for (const char* name : {"nul", "CON", "com1.hbl", "a|b.hbl", "a?.hbl", "a\tb.hbl"})
            QVERIFY2(!ProjectPath::of(file(QString::fromLatin1(name)), For::New), name);
        for (const char* name : {"null.hbl", "com.hbl", "com10.hbl", "a.nul"})
            QVERIFY2(ProjectPath::of(file(QString::fromLatin1(name)), For::New), name);
    }

    // Some disks refuse access to a file that was removed while somebody still reads it.
    void removedWhileRead() {
        const ProjectPath path = project(QStringLiteral("a.hbl"));
        Registration host(PathLock::take(registry(), path).value());
        QVERIFY(!host.publish());
        const HANDLE reader = ::CreateFileW(recordFile(path).toStdWString().c_str(), GENERIC_READ,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                            nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(reader != INVALID_HANDLE_VALUE);
        const std::unique_ptr<QThread> closer(QThread::create([reader] {
            QThread::msleep(50);
            ::CloseHandle(reader);
        }));
        closer->start();
        QVERIFY(QFile::remove(recordFile(path)));
        const auto found = registry().find(path);
        QVERIFY(closer->wait());
        QVERIFY2(found, found ? "" : qPrintable(found.error().code));
    }

    void pipeInUse() {
        const QString address = QStringLiteral("hobelcam-test-") + randomId();
        QLocalServer first;
        QVERIFY(listenPrivately(first, address));
        QLocalServer second;
        QVERIFY(!listenPrivately(second, address));
        QLocalSocket client;
        client.connectToServer(address);
        QVERIFY(client.waitForConnected(5000));
        QVERIFY(isPeerThisUser(client.socketDescriptor()));
        QCOMPARE(peerNumber(client.socketDescriptor()).value_or(0),
                 qint64(QCoreApplication::applicationPid()));
        first.close();
        client.abort();
        QVERIFY(listenPrivately(second, address));
    }
#endif
};

HOBEL_TEST_MAIN(RegistryTest)
#include "tst_registry.moc"
