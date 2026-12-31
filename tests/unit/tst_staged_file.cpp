// SPDX-License-Identifier: EUPL-1.2
#include "doc/system_path.h"
#include "io/disk.h"
#include "io/hbl_format.h"
#include "io/staged_file.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <filesystem>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#include <qt_windows.h>

#include <sddl.h>
#else
#include <csignal>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <sched.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#endif

using namespace hobel::io;
using hobel::test::canMakeLinks;
using hobel::test::makeLink;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("cannot be read");
}

// Does not get smaller by compression.
QByteArray noise(qsizetype size) {
    std::mt19937 random(5);
    QByteArray bytes(size, Qt::Uninitialized);
    for (char& c : bytes)
        c = static_cast<char>(random() & 0xffU);
    return bytes;
}

bool goesOn() {
    return false;
}

#ifdef Q_OS_WIN
// Who may do what with it, in the letters of the system. A "P" in front keeps the rights of the
// folder away, and "ID" stands for one that comes from there.
QString rightsOf(const QString& path) {
    std::vector<DWORD> room(4096);
    DWORD size = 0;
    wchar_t* text = nullptr;
    if (!GetFileSecurityW(hobel::doc::systemPath(path).c_str(), DACL_SECURITY_INFORMATION,
                          room.data(), DWORD(room.size() * sizeof(DWORD)), &size) ||
        !ConvertSecurityDescriptorToStringSecurityDescriptorW(
            room.data(), SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr))
        return {};
    const QString result = QString::fromWCharArray(text);
    LocalFree(text);
    return result;
}

bool setRights(const QString& path, const char* rights) {
    PSECURITY_DESCRIPTOR made = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(rights, SDDL_REVISION_1, &made,
                                                              nullptr))
        return false;
    const bool isSet = SetFileSecurityW(hobel::doc::systemPath(path).c_str(),
                                        DACL_SECURITY_INFORMATION, made) != 0;
    LocalFree(made);
    return isSet;
}
#endif

#ifdef Q_OS_LINUX
constexpr const char* kAccessList = "system.posix_acl_access";

// Of the owner, one more user, the group, the most for these two, and everybody (see acl(5)): two
// bytes for whom, two for what and four for which.
QByteArray listOf(int owner, int user, int group, int most, int others, uid_t who = 1) {
    const auto entry = [](int whom, int may, quint32 which = 0xffffffff) {
        QByteArray bytes(8, '\0');
        bytes[0] = char(whom);
        bytes[2] = char(may);
        for (int i = 0; i < 4; ++i)
            bytes[4 + i] = char((which >> (8 * i)) & 0xffU);
        return bytes;
    };
    return QByteArray("\2\0\0\0", 4) + entry(1, owner) + entry(2, user, who) + entry(4, group) +
           entry(16, most) + entry(32, others);
}

bool setList(const QString& path, const char* which, const QByteArray& list) {
    return ::setxattr(QFile::encodeName(path).constData(), which, list.constData(),
                      std::size_t(list.size()), 0) == 0;
}

QByteArray listOfFile(const QString& path) {
    QByteArray list(4096, '\0');
    const ssize_t size = ::getxattr(QFile::encodeName(path).constData(), kAccessList, list.data(),
                                    std::size_t(list.size()));
    return list.first(std::max<qsizetype>(size, 0));
}

unsigned modeOf(const QString& path) {
    struct stat now{};
    return ::stat(QFile::encodeName(path).constData(), &now) == 0 ? now.st_mode & 07777U : 0U;
}

// That this user may give the file to, and has. In a sandbox not all that are listed will do.
std::optional<gid_t> givenToAnotherGroup(const QByteArray& file) {
    std::vector<gid_t> all(1024);
    all.resize(std::size_t(std::max(::getgroups(int(all.size()), all.data()), 0)));
    const auto found = std::ranges::find_if(all, [&](gid_t id) {
        return id != ::getegid() && ::chown(file.constData(), uid_t(-1), id) == 0;
    });
    return found == all.end() ? std::nullopt : std::optional(*found);
}

bool writeText(const char* path, const QByteArray& text) {
    const int file = ::open(path, O_WRONLY | O_CLOEXEC);
    if (file < 0)
        return false;
    const bool isDone = ::write(file, text.constData(), std::size_t(text.size())) == text.size();
    ::close(file);
    return isDone;
}

// Saves "new" as somebody who knows no group but the first, as in a sandbox, and says whether the
// rights were kept. Nothing if the system does not allow such a one.
std::optional<bool> savesWithoutOtherGroups(const QString& path) {
    const QByteArray user = QByteArray::number(::geteuid());
    const QByteArray group = QByteArray::number(::getegid());
    const pid_t child = ::fork();
    if (child == 0) {
        if (::unshare(CLONE_NEWUSER) != 0 || !writeText("/proc/self/setgroups", "deny") ||
            !writeText("/proc/self/uid_map", user + ' ' + user + " 1") ||
            !writeText("/proc/self/gid_map", group + ' ' + group + " 1"))
            ::_exit(1);
        StagedFile staged(path);
        if (staged.writeBytes("new", goesOn) || staged.replace())
            ::_exit(2);
        ::_exit(staged.areRightsKept() ? 0 : 3);
    }
    int status = 0;
    if (child < 0 || ::waitpid(child, &status, 0) != child)
        return std::nullopt;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 1)
        return std::nullopt;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0; // a failed save shows in the file
}
#endif

} // namespace

class StagedFileTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QString path() const { return m_dir->filePath(str("job.hbl")); }
    QStringList files() const {
        return QDir(m_dir->path()).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QFile old(path());
        QVERIFY(old.open(QIODevice::WriteOnly) && old.write("old") == 3);
    }

    void replaces() {
        const std::vector<ZipEntry> entries{{str("a"), noise(9'000'000)}, {str("b"), "text"}};
        {
            StagedFile staged(path());
            QVERIFY(!staged.write(entries, goesOn));
            QCOMPARE(bytesOf(path()), "old");
            QVERIFY(!staged.replace());
            const QByteArray bytes = bytesOf(path());
            QCOMPARE(staged.hash(), QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
            QCOMPARE(contentHash(bytes), staged.hash());
            QCOMPARE(fileHash(path()), staged.hash());
        }
        const Unzipped read = readZip(bytesOf(path()), hblLimits());
        QVERIFY(!read.error);
        QCOMPARE(read.entries.size(), std::size_t(2));
        QCOMPARE(read.entries[0].bytes, entries[0].bytes);
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    // More than one block, exactly one, and nothing at all.
    void plainBytes() {
        for (const qsizetype size : {qsizetype(9'000'000), qsizetype(4) << 20, qsizetype(0)}) {
            const QByteArray bytes = noise(size);
            StagedFile staged(path());
            QVERIFY(!staged.writeBytes(bytes, goesOn));
            QVERIFY(bytesOf(path()) != bytes);
            QVERIFY(!staged.replace());
            QVERIFY(bytesOf(path()) == bytes);
            QCOMPARE(staged.hash(), contentHash(bytes));
            QCOMPARE(files(), QStringList{str("job.hbl")});
        }
    }

    void plainBytesCancelled() {
        {
            StagedFile staged(path());
            int asked = 0;
            const auto error = staged.writeBytes(noise(20'000'000), [&] { return ++asked > 2; });
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QCOMPARE(asked, 3);
        }
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    void abandoned() {
        {
            StagedFile staged(path());
            QVERIFY(!staged.write({{str("a"), "text"}}, goesOn));
        }
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    void isCancelled() {
        {
            StagedFile staged(path());
            int asked = 0;
            const auto error =
                staged.write({{str("a"), noise(20'000'000)}}, [&] { return ++asked > 2; });
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QCOMPARE(asked, 3);
        }
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    // Windows neither replaces, nor moves, nor deletes what another program has open to read it, as
    // scanners for viruses do for a moment. Elsewhere nobody is in the way.
    void openForAMoment_data() {
        QTest::addColumn<int>("what");
        QTest::newRow("a file replaced") << 0;
        QTest::newRow("a file with a long name replaced") << 1;
        QTest::newRow("moved to a free name") << 2;
        QTest::newRow("deleted") << 3;
    }
    void openForAMoment() {
        QFETCH(const int, what);
        const QString file = what == 1 ? m_dir->filePath(QString(250, u'x')) : path();
        const QString other = m_dir->filePath(str("other"));
        QVERIFY(what != 1 || QFile::rename(path(), file));
        StagedFile staged(file);
        QVERIFY(what > 1 || !staged.writeBytes("new", goesOn));
        QFile reader(file);
        QVERIFY(reader.open(QIODevice::ReadOnly));
        bool isDone = false;
        {
            const std::jthread closing([&reader] {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                reader.close();
            });
            isDone = what < 2    ? !staged.replace()
                     : what == 2 ? moveToFreeName(file, other)
                                 : removeFile(file);
        }
        QVERIFY(isDone);
        if (what < 2)
            QCOMPARE(bytesOf(file), "new");
        if (what == 2)
            QCOMPARE(bytesOf(other), "old");
        const QString left = what == 2 ? str("other") : QFileInfo(file).fileName();
        QCOMPARE(files(), what == 3 ? QStringList() : QStringList{left});
    }

    void openForLong() {
#ifndef Q_OS_WIN
        QSKIP("An open file is not in the way here.");
#else
        const QString other = m_dir->filePath(str("other"));
        {
            QFile reader(path());
            QVERIFY(reader.open(QIODevice::ReadOnly));
            StagedFile staged(path());
            QVERIFY(!staged.writeBytes("new", goesOn));
            QElapsedTimer time;
            time.start();
            const auto error = staged.replace();
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QVERIFY2(time.elapsed() < 20'000, qPrintable(QString::number(time.elapsed())));
            QCOMPARE(files(), QStringList{str("job.hbl")});
            QVERIFY(!moveToFreeName(path(), other));
            QVERIFY(!removeFile(path()));
            QCOMPARE(reader.readAll(), "old");
        }
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(files(), QStringList{str("job.hbl")});
#endif
    }

    void freeNameThatIsNot() {
        const QString other = m_dir->filePath(str("other"));
        QVERIFY(QFile::copy(path(), other));
        QFile changed(other);
        QVERIFY(changed.open(QIODevice::WriteOnly) && changed.write("other") == 5);
        changed.close();
        QElapsedTimer time;
        time.start();
        QVERIFY(!moveToFreeName(path(), other));
        QVERIFY(!moveToFreeName(m_dir->filePath(str("nothing")), m_dir->filePath(str("free"))));
        // Waiting would not help, so it is not done.
        QVERIFY2(time.elapsed() < 1500, qPrintable(QString::number(time.elapsed())));
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(bytesOf(other), "other");
        QVERIFY(removeFile(m_dir->filePath(str("nothing"))));
        QVERIFY(QDir(m_dir->path()).mkdir(str("folder")));
        QVERIFY(!removeFile(m_dir->filePath(str("folder"))));
    }

    // The limit for the size of one file stands in for the end of the disk.
    void diskIsFull() {
#ifdef Q_OS_WIN
        QSKIP("There is no such limit.");
#else
        const auto before = std::signal(SIGXFSZ, SIG_IGN);
        rlimit limit{};
        QCOMPARE(getrlimit(RLIMIT_FSIZE, &limit), 0);
        const rlim_t was = limit.rlim_cur;
        for (const auto& [most, isZip] :
             {std::pair(rlim_t(0), true), std::pair(rlim_t(1'000), true),
              std::pair(rlim_t(6'000'000), true), std::pair(rlim_t(0), false),
              std::pair(rlim_t(1'000), false), std::pair(rlim_t(6'000'000), false)}) {
            limit.rlim_cur = most;
            QCOMPARE(setrlimit(RLIMIT_FSIZE, &limit), 0);
            std::optional<FileError> error;
            {
                StagedFile staged(path());
                if (isZip)
                    error = staged.write({{str("a"), noise(9'000'000)}}, goesOn);
                else
                    error = staged.writeBytes(noise(9'000'000), goesOn);
            }
            limit.rlim_cur = was;
            QCOMPARE(setrlimit(RLIMIT_FSIZE, &limit), 0);
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QCOMPARE(bytesOf(path()), "old");
            QCOMPARE(files(), QStringList{str("job.hbl")});
        }
        (void)std::signal(SIGXFSZ, before);
#endif
    }

    // Most disks take names of up to 255 bytes, and the new file needs one beside the old.
    void longNames_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("248") << QString(248, u'x');
        QTest::newRow("249") << QString(249, u'x');
        QTest::newRow("255") << QString(255, u'x');
        QTest::newRow("254 in two bytes each") << QString(127, QChar(0x17e));
    }

    void longNames() {
        QFETCH(const QString, name);
        QVERIFY(QFile::remove(path()));
        const QString file = m_dir->filePath(name);
        for (const char* text : {"first", "second"}) {
            const QByteArray before = bytesOf(file);
            StagedFile staged(file);
            QVERIFY(!staged.writeBytes(text, goesOn));
            QCOMPARE(bytesOf(file), before);
            QVERIFY(!staged.replace());
            QCOMPARE(bytesOf(file), text);
            QCOMPARE(files(), QStringList{name});
        }
        {
            StagedFile staged(file);
            QVERIFY(!staged.writeBytes("third", goesOn));
        }
        QCOMPARE(bytesOf(file), "second");
        QCOMPARE(files(), QStringList{name});
#ifndef Q_OS_WIN
        const auto kept = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup;
        QVERIFY(QFile::setPermissions(file, kept));
        // A link stays one, and what it leads to is replaced.
        const QString link = m_dir->filePath(str("link"));
        QVERIFY(makeLink(file, link));
        StagedFile staged(link);
        QVERIFY(!staged.writeBytes("fourth", goesOn));
        QVERIFY(!staged.replace());
        QVERIFY(QFileInfo(link).isSymLink());
        QCOMPARE(bytesOf(file), "fourth");
        QCOMPARE(QFile::permissions(file) & ~(QFile::ReadUser | QFile::WriteUser | QFile::ExeUser),
                 kept);
        QCOMPARE(files().size(), 2);

        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner));
        if (QFileInfo(file).isWritable())
            QSKIP("Nothing is write-protected for this user.");
        StagedFile refused(file);
        const auto error = refused.writeBytes("fifth", goesOn);
        QVERIFY(error);
        QCOMPARE(error->code, str("write_failed"));
        QCOMPARE(bytesOf(file), "fourth");
        QCOMPARE(files().size(), 2);
#endif
    }

#ifdef Q_OS_LINUX
    // Qt shows both folders by the same name. What the link leads to cannot be told then.
    void namesThatAreNoText() {
        const std::filesystem::path in(m_dir->path().toStdString());
        const auto wrong = in / "d\377";
        const auto alike = in / "d\357\277\275";
        std::error_code failed;
        for (const auto& folder : {wrong, alike})
            QVERIFY(std::filesystem::create_directory(folder, failed));
        std::filesystem::create_symlink(wrong / "a.svg", in / "link", failed);
        QVERIFY(!failed);
        const QString mine = m_dir->filePath(QString::fromUtf8("d\357\277\275/a.svg"));
        QFile file(mine);
        QVERIFY(file.open(QFile::WriteOnly) && file.write("mine") == 4);
        file.close();
        for (const bool isThere : {false, true}) {
            if (isThere) {
                std::filesystem::copy_file(alike / "a.svg", wrong / "a.svg", failed);
                QVERIFY(!failed);
            }
            StagedFile staged(m_dir->filePath(str("link")));
            const auto error = staged.writeBytes("new", goesOn);
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QCOMPARE(bytesOf(mine), "mine");
            QCOMPARE(std::filesystem::file_size(wrong / "a.svg", failed),
                     isThere ? std::uintmax_t(4) : static_cast<std::uintmax_t>(-1));
        }
    }
#endif

#ifdef Q_OS_LINUX
    // By the reviewer of M1-88: the link leads to another one, and that to such a name, where
    // nothing is yet. The same for a link that is reached through such a folder.
    void linkToALinkThatIsNoText_data() {
        QTest::addColumn<QString>("link");
        QTest::newRow("to a link") << str("first");
        QTest::newRow("in such a folder") << str("folder/below");
    }
    void linkToALinkThatIsNoText() {
        QFETCH(const QString, link);
        const std::filesystem::path in(m_dir->path().toStdString());
        const auto wrong = in / "d\377";
        const auto alike = in / "d\357\277\275";
        std::error_code failed;
        for (const auto& folder : {wrong, alike})
            QVERIFY(std::filesystem::create_directory(folder, failed));
        std::filesystem::create_symlink(wrong / "a.svg", in / "second", failed);
        std::filesystem::create_symlink("second", in / "first", failed);
        std::filesystem::create_directory_symlink(wrong, in / "folder", failed);
        std::filesystem::create_symlink("a.svg", wrong / "below", failed);
        QVERIFY(!failed);
        const QString mine = m_dir->filePath(QString::fromUtf8("d\357\277\275/a.svg"));
        QFile file(mine);
        QVERIFY(file.open(QFile::WriteOnly) && file.write("mine") == 4);
        file.close();
        StagedFile staged(m_dir->filePath(link));
        if (!staged.writeBytes("new", goesOn))
            (void)staged.replace();
        QCOMPARE(bytesOf(mine), "mine");
    }

    // Links are followed to a file that is not there yet, and each of them stays.
    void linksToNothingYet_data() {
        QTest::addColumn<QStringList>("links"); // name, what it says, name, what it says, ...
        QTest::addColumn<QString>("to");
        QTest::newRow("one") << QStringList{str("a"), str("new.svg")} << str("new.svg");
        QTest::newRow("two") << QStringList{str("a"), str("b"), str("b"), str("new.svg")}
                             << str("new.svg");
        QTest::newRow("another folder")
            << QStringList{str("a"), str("deep/b"), str("deep/b"), str("er/new.svg")}
            << str("deep/er/new.svg");
        // "linked" is deep/er, so up from there is deep.
        QTest::newRow("up again") << QStringList{str("a"), str("linked/b"), str("deep/er/b"),
                                                 str("../new.svg")}
                                  << str("deep/new.svg");
    }
    void linksToNothingYet() {
        QFETCH(const QStringList, links);
        QFETCH(const QString, to);
        const std::filesystem::path in(m_dir->path().toStdString());
        std::error_code failed;
        std::filesystem::create_directories(in / "deep/er", failed);
        std::filesystem::create_directory_symlink("deep/er", in / "linked", failed);
        for (qsizetype i = 0; i < links.size(); i += 2) {
            std::filesystem::create_symlink(links[i + 1].toStdString(), in / links[i].toStdString(),
                                            failed);
            QVERIFY(!failed);
        }
        StagedFile staged(m_dir->filePath(links.first()));
        QVERIFY(!staged.writeBytes("new", goesOn));
        QVERIFY(!staged.replace());
        QCOMPARE(bytesOf(m_dir->filePath(to)), "new");
        for (qsizetype i = 0; i < links.size(); i += 2)
            QVERIFY(QFileInfo(m_dir->filePath(links[i])).isSymLink());
    }

#ifdef Q_OS_LINUX
    void namesThatCanBeMistaken() {
        const std::filesystem::path in(m_dir->path().toStdString());
        const QString shown = m_dir->filePath(QString::fromUtf8("d\357\277\275"));
        std::error_code failed;
        // That sign in a name is no fault by itself.
        QVERIFY(std::filesystem::create_directory(hobel::doc::systemPath(shown), failed));
        QVERIFY(!hobel::doc::isMistakable(shown));
        QVERIFY(!hobel::doc::isMistakable(shown + str("/a.svg")));
        QVERIFY(std::filesystem::create_directory(in / "d\377", failed));
        QVERIFY(hobel::doc::isMistakable(shown));
        QVERIFY(hobel::doc::isMistakable(shown + str("/a.svg")));
        QVERIFY(!hobel::doc::isMistakable(m_dir->filePath(str("a.svg"))));
        QVERIFY(!hobel::doc::isMistakable({}));
    }
#endif

    // Links in a circle lead nowhere, and nothing is written.
    void linksInACircle() {
        const std::filesystem::path in(m_dir->path().toStdString());
        std::error_code failed;
        std::filesystem::create_symlink("b", in / "a", failed);
        std::filesystem::create_symlink("a", in / "b", failed);
        QVERIFY(!failed);
        const auto all = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
        const QStringList before = QDir(m_dir->path()).entryList(all, QDir::Name);
        QCOMPARE(before.size(), 3); // and the one that is always there
        StagedFile staged(m_dir->filePath(str("a")));
        const auto error = staged.writeBytes("new", goesOn);
        QVERIFY(error);
        QCOMPARE(error->code, str("write_failed"));
        QVERIFY(QFileInfo(m_dir->filePath(str("a"))).isSymLink());
        QCOMPARE(QDir(m_dir->path()).entryList(all, QDir::Name), before);
    }
#endif

#ifdef Q_OS_WIN
    // What a person closed to others must not be open to them after the next save, nor meanwhile.
    void ownRights_data() {
        QTest::addColumn<QByteArray>("rights");
        QTest::addColumn<bool>("isByLink");
        for (const bool isByLink : {false, true}) {
            const char* const how = isByLink ? "by a link" : "itself";
            QTest::addRow("only the owner, %s", how)
                << QByteArray("D:P(A;;FA;;;OW)(A;;FA;;;BA)") << isByLink;
            QTest::addRow("others may read, %s", how)
                << QByteArray("D:P(A;;FA;;;OW)(A;;FA;;;BA)(A;;FR;;;WD)") << isByLink;
            QTest::addRow("refused to guests, %s", how)
                << QByteArray("D:(D;;FA;;;BG)(A;ID;FA;;;OW)(A;ID;FA;;;BA)") << isByLink;
            // As the system's own window sets them: the others go on following the folder.
            QTest::addRow("refused to guests, others follow, %s", how)
                << QByteArray("D:ARAI(D;;FA;;;BG)(A;ID;FA;;;OW)(A;ID;FA;;;BA)") << isByLink;
        }
    }
    void ownRights() {
        QFETCH(const QByteArray, rights);
        QFETCH(const bool, isByLink);
        if (isByLink && !canMakeLinks())
            QSKIP("This user may not make links.");
        const QString link = m_dir->filePath(str("link"));
        QVERIFY(!isByLink || makeLink(path(), link));
        const QString usual = rightsOf(path());
        QVERIFY(!usual.isEmpty());
        QVERIFY(setRights(path(), rights.constData()));
        const QString own = rightsOf(path());
        if (own == usual)
            QSKIP("This system does not keep these rights.");
        StagedFile staged(isByLink ? link : path());
        QVERIFY(!staged.writeBytes("secret", goesOn));
        const QStringList both = files().filter(str(".hobelcam-"));
        QCOMPARE(both.size(), 1);
        QCOMPARE(rightsOf(m_dir->filePath(both.front())), own);
        QVERIFY(staged.areRightsKept());
        QVERIFY(!staged.replace());
        QCOMPARE(rightsOf(path()), own);
        QCOMPARE(bytesOf(path()), "secret");
    }

    // The new file takes the rights of the old one, also if nobody may delete it then.
    void leavesNothingThatNobodyMayDelete() {
        const auto open = qScopeGuard([&] {
            (void)setRights(m_dir->path(), "D:P(A;OICI;FA;;;WD)");
            (void)setRights(path(), "D:P(A;;FA;;;WD)");
        });
        // The folder has to forbid it too.
        QVERIFY(setRights(m_dir->path(), "D:P(D;;DC;;;WD)(A;OICI;FA;;;WD)"));
        QVERIFY(setRights(path(), "D:P(D;;SD;;;WD)(A;;FA;;;WD)"));
        if (::DeleteFileW(hobel::doc::systemPath(path()).c_str()))
            QSKIP("This system does not keep these rights.");
        const QStringList before = files();
        for (int i = 0; i < 2; ++i) {
            StagedFile staged(path());
            QVERIFY(!staged.writeBytes("new", goesOn));
            QVERIFY(files().size() == before.size() + 1);
            // Refused by the system for the same reason, or because the file has changed.
            (void)staged.replace([] { return false; });
        }
        QCOMPARE(files(), before);
    }

    // A folder, as one on the network, can keep people from changing the rights of what they own.
    void rightsThatNobodyMayChange() {
        QVERIFY(setRights(path(), "D:P(A;;FA;;;WD)"));
        QVERIFY(setRights(m_dir->path(), "D:P(A;;FA;;;WD)(A;OICIIO;0x1301bf;;;OW)"));
        const auto open =
            qScopeGuard([&] { (void)setRights(m_dir->path(), "D:P(A;OICI;FA;;;WD)"); });
        {
            QFile other(m_dir->filePath(str("other")));
            QVERIFY(other.open(QIODevice::WriteOnly));
        }
        if (setRights(m_dir->filePath(str("other")), "D:P(A;;FA;;;WD)"))
            QSKIP("On this system the owner may always change them.");
        StagedFile first(path());
        QVERIFY(!first.writeBytes("new", goesOn));
        QVERIFY(!first.areRightsKept());
        QVERIFY(!first.replace());
        // It is told once, as now there is nothing more to lose.
        StagedFile second(path());
        QVERIFY(!second.writeBytes("newer", goesOn));
        QVERIFY(second.areRightsKept());
    }

    // Those of the folder stay those of the folder, also when they change later.
    void rightsOfTheFolder() {
        const QString usual = rightsOf(path());
        StagedFile staged(path());
        QVERIFY(!staged.writeBytes("new", goesOn));
        QVERIFY(!staged.replace());
        QVERIFY(staged.areRightsKept());
        QCOMPARE(rightsOf(path()), usual);
    }
#endif

#ifdef Q_OS_LINUX
    // Somebody else may write, the group may do nothing.
    void accessList_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("short") << str("job.hbl");
        QTest::newRow("long") << QString(251, u'n') + str(".hbl"); // needs another one meanwhile
    }
    void accessList() {
        QFETCH(const QString, name);
        const QString file = m_dir->filePath(name);
        QVERIFY(file == path() || QFile::copy(path(), file));
        const QByteArray list = listOf(6, 6, 0, 6, 0);
        if (!setList(file, kAccessList, list))
            QSKIP("This disk has no access lists.");
        QCOMPARE(modeOf(file), 0660U);
        const QStringList before = files();
        StagedFile staged(file);
        QVERIFY(!staged.writeBytes("secret", goesOn));
        // Not even meanwhile.
        for (const QString& each : files())
            if (each == name || !before.contains(each))
                QCOMPARE(listOfFile(m_dir->filePath(each)), list);
        QVERIFY(staged.areRightsKept());
        QVERIFY(!staged.replace());
        QCOMPARE(listOfFile(file), list);
        QCOMPARE(modeOf(file), 0660U);
        QCOMPARE(bytesOf(file), "secret");
    }

    // A folder can give a list to every new file. The old one got none, or somebody took it away.
    void listOfTheFolder() {
        QVERIFY(QFile::setPermissions(path(), QFile::ReadOwner | QFile::WriteOwner));
        if (!setList(m_dir->path(), "system.posix_acl_default", listOf(7, 6, 6, 7, 4)))
            QSKIP("This disk has no access lists.");
        StagedFile staged(path());
        QVERIFY(!staged.writeBytes("secret", goesOn));
        for (const QString& each : files())
            QCOMPARE(listOfFile(m_dir->filePath(each)), QByteArray());
        QVERIFY(!staged.replace());
        QCOMPARE(listOfFile(path()), QByteArray());
        QCOMPARE(modeOf(path()), 0600U);
    }

    void group_data() {
        // Who else is on the list: nobody, this user or one whom the sandbox does not know.
        QTest::addColumn<int>("who");
        QTest::addColumn<bool>("isRefused");
        QTest::addColumn<uint>("before");
        QTest::addColumn<uint>("after");
        const int self = int(::geteuid());
        QTest::newRow("given") << -1 << false << 0660U << 0660U;
        QTest::newRow("given, list") << self << false << 0660U << 0660U;
        QTest::newRow("refused") << -1 << true << 0660U << 0600U;
        QTest::newRow("refused, all may read") << -1 << true << 0664U << 0644U;
        QTest::newRow("refused, list") << self << true << 0664U << 0664U;
        QTest::newRow("refused, list too") << self + 1 << true << 0664U << 0644U;
    }
    void group() {
        QFETCH(const int, who);
        QFETCH(const bool, isRefused);
        QFETCH(const uint, before);
        QFETCH(const uint, after);
        const QByteArray name = QFile::encodeName(path());
        const std::optional<gid_t> other = givenToAnotherGroup(name);
        if (!other)
            QSKIP("This user can give files to one group only.");
        QCOMPARE(::chmod(name.constData(), before), 0);
        const int others = int(before & 7U);
        const auto list = [&](int group) { return listOf(6, 6, group, 6, others, uid_t(who)); };
        if (who >= 0 && !setList(path(), kAccessList, list(6)))
            QSKIP("This disk has no access lists.");
        if (!isRefused) {
            StagedFile staged(path());
            QVERIFY(!staged.writeBytes("new", goesOn));
            QVERIFY(!staged.replace());
            QVERIFY(staged.areRightsKept());
        } else {
            const std::optional<bool> isKept = savesWithoutOtherGroups(path());
            if (!isKept)
                QSKIP("This user may not give up its groups.");
            QVERIFY(!*isKept);
        }
        struct stat now{};
        QCOMPARE(::stat(name.constData(), &now), 0);
        QCOMPARE(bytesOf(path()), "new");
        QCOMPARE(now.st_gid, isRefused ? ::getegid() : *other);
        QCOMPARE(modeOf(path()), after);
        // The one on the list keeps the rights, the new group has only those of everybody.
        if (who == int(::geteuid()))
            QCOMPARE(listOfFile(path()), list(isRefused ? others : 6));
        else
            QCOMPARE(listOfFile(path()), QByteArray());
        // It is told once, as now there is nothing more to lose.
        if (isRefused)
            QCOMPARE(savesWithoutOtherGroups(path()), std::optional(true));
    }

    // Another group that could do no more than everybody has lost nothing.
    void groupWithoutRights() {
        const QByteArray name = QFile::encodeName(path());
        if (!givenToAnotherGroup(name))
            QSKIP("This user can give files to one group only.");
        QCOMPARE(::chmod(name.constData(), 0644), 0);
        const std::optional<bool> isKept = savesWithoutOtherGroups(path());
        if (!isKept)
            QSKIP("This user may not give up its groups.");
        QVERIFY(*isKept);
        QCOMPARE(modeOf(path()), 0644U);
    }

    // By the reviewer of M1-120: the list of the file names somebody whom the sandbox does not
    // know, so the system refuses it. The one that the folder gives must not stay in its place.
    void listOfTheFolderWhereItsOwnIsRefused() {
        const uid_t stranger = ::geteuid() + 1;
        const uid_t notOnTheList = ::geteuid() + 2;
        if (!setList(path(), kAccessList, listOf(6, 6, 4, 6, 0, stranger)) ||
            !setList(m_dir->path(), "system.posix_acl_default",
                     listOf(7, 6, 6, 7, 0, notOnTheList)))
            QSKIP("This disk has no access lists.");
        const std::optional<bool> isKept = savesWithoutOtherGroups(path());
        if (!isKept)
            QSKIP("This user may not give up its groups.");
        QVERIFY(!*isKept);
        QCOMPARE(bytesOf(path()), "new");
        QCOMPARE(listOfFile(path()), QByteArray());
        QCOMPARE(modeOf(path()), 0640U);
    }
#endif

    // By the reviewer of M1-51: what must not differ between a short and a long name.
    void anyNameTheSame_data() {
        QTest::addColumn<int>("length");
        for (const int length : {8, 247, 248, 249, 255})
            QTest::addRow("%d", length) << length;
    }
    void anyNameTheSame() {
        QFETCH(const int, length);
        QVERIFY(QFile::remove(path()));
        const QString name(length, u'x');
        const QString file = m_dir->filePath(name);
        const auto save = [](const QString& to, const QByteArray& text) {
            StagedFile staged(to);
            return !staged.writeBytes(text, goesOn) && !staged.replace();
        };

        // A new file may be read by whoever the umask lets read it, as any other.
        QVERIFY(save(file, "new"));
#ifndef Q_OS_WIN // Its files have no such bits: a new one takes its rights from the folder.
        const QString plain = m_dir->filePath(str("plain"));
        QFile other(plain);
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.close();
        QCOMPARE(QFile::permissions(file), QFile::permissions(plain));
        QVERIFY(QFile::remove(plain));

        // One that only its owner may read is not readable by others while it is replaced.
        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));
        {
            StagedFile staged(file);
            QVERIFY(!staged.writeBytes("secret", goesOn));
            for (const QFileInfo& each :
                 QDir(m_dir->path()).entryInfoList(QDir::Files | QDir::Hidden))
                QVERIFY(!(each.permissions() & (QFile::ReadGroup | QFile::ReadOther)));
            QVERIFY(!staged.replace());
        }
        QVERIFY(!(QFile::permissions(file) & (QFile::ReadGroup | QFile::ReadOther)));
#endif

        // Two at once do not disturb each other, and the last one wins.
        {
            StagedFile one(file);
            StagedFile two(file);
            QVERIFY(!one.writeBytes("one", goesOn));
            QVERIFY(!two.writeBytes("two", goesOn));
            QVERIFY(!two.replace());
            QCOMPARE(bytesOf(file), "two");
            QVERIFY(!one.replace());
            QCOMPARE(bytesOf(file), "one");
        }

        // Cancelled halfway.
        {
            StagedFile staged(file);
            int calls = 0;
            QVERIFY(staged.writeBytes(noise(9'000'000), [&] { return ++calls > 2; }));
        }
        QCOMPARE(bytesOf(file), "one");
        QCOMPARE(files(), QStringList{name});

        // A relative name.
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(m_dir->path()));
        const bool isSaved = save(name, "relative");
        QVERIFY(QDir::setCurrent(before));
        QVERIFY(isSaved);
        QCOMPARE(bytesOf(file), "relative");

        // The folder refuses new files.
#ifndef Q_OS_WIN
        const auto all = QFile::permissions(m_dir->path());
        QVERIFY(QFile::setPermissions(m_dir->path(), QFile::ReadOwner | QFile::ExeOwner));
        const bool isRefused = !save(file, "no");
        QVERIFY(QFile::setPermissions(m_dir->path(), all));
        QVERIFY(isRefused);
        QCOMPARE(bytesOf(file), "relative");
#endif

        // A relative link in another folder.
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QVERIFY(QDir(m_dir->path()).mkdir(str("inside")));
        const QString link = m_dir->filePath(str("inside/link"));
        QVERIFY(makeLink(str("../") + name, link));
        QVERIFY(save(link, "by link"));
        QVERIFY(QFileInfo(link).isSymLink());
        QCOMPARE(bytesOf(file), "by link");
        QCOMPARE(files(), QStringList{name});
    }

    // A link to a link to a file that is not there yet.
    void linksToNothing_data() { anyNameTheSame_data(); }
    void linksToNothing() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QFETCH(const int, length);
        const QString file = m_dir->filePath(QString(length, u'x'));
        QVERIFY(makeLink(file, m_dir->filePath(str("second"))));
        QVERIFY(makeLink(m_dir->filePath(str("second")), m_dir->filePath(str("first"))));
        for (const char* text : {"once", "again"}) {
            StagedFile staged(m_dir->filePath(str("first")));
            const auto error = staged.writeBytes(text, goesOn);
            QVERIFY2(!error, error ? qPrintable(error->message) : "");
            QVERIFY(!staged.replace());
            QCOMPARE(bytesOf(file), text);
            QVERIFY(QFileInfo(m_dir->filePath(str("first"))).isSymLink());
            QVERIFY(QFileInfo(m_dir->filePath(str("second"))).isSymLink());
        }
    }

    // The link stays one, and what it leads to is replaced.
    void throughALink_data() {
        QTest::addColumn<QString>("to");
        QTest::addColumn<QString>("at");
        QTest::newRow("beside it") << str("a.hbl") << str("link.hbl");
        QTest::newRow("in another folder") << str("../a.hbl") << str("inside/link.hbl");
        QTest::newRow("through a folder") << str("inside") << str("folder");
    }
    void throughALink() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QFETCH(const QString, to);
        QFETCH(const QString, at);
        const bool isFolder = to == u"inside";
        QVERIFY(QDir(m_dir->path()).mkdir(str("inside")));
        const QString file = m_dir->filePath(isFolder ? str("inside/a.hbl") : str("a.hbl"));
        const QString link = m_dir->filePath(at);
        QVERIFY(makeLink(to, link));
        const QString typed = isFolder ? link + str("/a.hbl") : link;
        for (const char* text : {"once", "again"}) {
            StagedFile staged(typed);
            QVERIFY(!staged.writeBytes(text, goesOn));
            QVERIFY(!staged.replace());
            QVERIFY(QFileInfo(link).isSymLink());
            QCOMPARE(bytesOf(file), text);
            const auto names = [&](const QString& folder) {
                return QDir(m_dir->filePath(folder)).entryList(QDir::Files | QDir::Hidden).size();
            };
            // With the file that every test finds, and the link if it is to a file.
            QCOMPARE(names(str(".")) + names(str("inside")), isFolder ? 2 : 3);
        }
    }

    // Not Unicode. Whether it can be saved is up to the system, but it must not throw.
    void halfACharacter() {
        const QString file = m_dir->filePath(QString(250, u'x') + QChar(0xd800));
        for (int i = 0; i < 2; ++i) {
            bool hasThrown = false;
            try {
                StagedFile staged(file);
                if (!staged.writeBytes("text", goesOn))
                    (void)staged.replace();
            } catch (const std::exception&) {
                hasThrown = true;
            }
            QVERIFY(!hasThrown);
        }
    }

    // A program that ended in the one moment in which the file has a short name.
    void leftOverOfALongName() {
        const QString name(255, u'x');
        const QString file = m_dir->filePath(name);
        const auto leftOver = [&](const QString& of, const char* end) {
            const QByteArray hash = contentHash(of.toUtf8()).toHex().first(16);
            const QString path = str(".hobelcam-" + hash + end);
            QFile there(m_dir->filePath(path));
            // On Windows one that is not old can belong to a save that is going on.
            return there.open(QIODevice::WriteOnly) &&
                           there.setFileTime(QDateTime::currentDateTime().addSecs(-3600),
                                             QFileDevice::FileModificationTime)
                       ? path
                       : QString();
        };
        QVERIFY(!leftOver(name, "0123456789abcdef").isEmpty());
        QVERIFY(!leftOver(name, "00000000ffffffff").isEmpty());
        // None of its own.
        QStringList kept{str("job.hbl"),
                         leftOver(name + u'x', "0123456789abcdef"),
                         leftOver(name, "0123456789abcdef0"),
                         leftOver(name, "0123456789abcde"),
                         leftOver(name, "0123456789abcdeg"),
                         leftOver(name, "")};
        StagedFile staged(file);
        QVERIFY(!staged.writeBytes("text", goesOn));
        QVERIFY(!staged.replace());
        QCOMPARE(bytesOf(file), "text");
        kept << name;
        kept.sort();
        QStringList now = files();
        now.sort();
        QCOMPARE(now, kept);
    }

    // Each takes away what the other has just finished, if it comes in the wrong moment. Then one
    // is refused, but the file is whole all the time and nothing stays.
    void twoSaveOneLongName() {
        const QString file = m_dir->filePath(QString(255, u'x'));
        const std::array texts{QByteArray(70'000, 'a'), QByteArray(50'000, 'b')};
        std::array<int, 2> saved{};
        std::array<int, 2> others{};
        std::vector<std::unique_ptr<QThread>> threads;
        for (std::size_t i = 0; i < texts.size(); ++i)
            threads.emplace_back(QThread::create([&, i] {
                for (int round = 0; round < 60; ++round) {
                    StagedFile staged(file);
                    auto error = staged.writeBytes(texts[i], goesOn);
                    if (!error)
                        error = staged.replace();
                    if (!error)
                        ++saved[i];
                    else if (error->code != u"write_failed")
                        ++others[i];
                }
            }));
        for (const auto& thread : threads)
            thread->start();
        int broken = 0;
        while (std::ranges::any_of(threads, [](const auto& t) { return !t->isFinished(); })) {
            QFile there(file);
            if (!there.open(QIODevice::ReadOnly))
                continue; // not saved yet
            const QByteArray bytes = there.readAll();
            broken += std::ranges::find(texts, bytes) == texts.end();
        }
        for (const auto& thread : threads)
            QVERIFY(thread->wait());
        QCOMPARE(broken, 0);
        QCOMPARE(others, (std::array{0, 0}));
        QVERIFY(saved[0] + saved[1] > 0);
        QCOMPARE(files().size(), 2); // with job.hbl
    }

    // In a folder whose name looks like a pattern, and links are not followed.
    void leftOverInAnOddFolder() {
        const QString folder = m_dir->filePath(str("[ab]"));
        QVERIFY(QDir().mkpath(folder));
        const QString name(255, u'x');
        const QString digits = str(contentHash(name.toUtf8()).toHex().first(16));
        const QString start = str("/.hobelcam-") + digits;
        const auto write = [](const QString& path) {
            QFile out(path);
            // Old, as in leftOverOfALongName().
            return out.open(QIODevice::WriteOnly) && out.write("kept") == 4 && out.flush() &&
                   out.setFileTime(QDateTime::currentDateTime().addSecs(-3600),
                                   QFileDevice::FileModificationTime);
        };
        QVERIFY(write(folder + start + str("0123456789abcdef")));
        QVERIFY(write(m_dir->filePath(str("other"))));
        if (canMakeLinks())
            QVERIFY(makeLink(str("../other"), folder + start + str("ffffffffffffffff")));
        QVERIFY(QDir().mkpath(folder + start + str("aaaaaaaaaaaaaaaa")));
        StagedFile staged(folder + u'/' + name);
        QVERIFY(!staged.writeBytes("text", goesOn));
        QVERIFY(!staged.replace());
        QCOMPARE(bytesOf(m_dir->filePath(str("other"))), "kept");
        const auto all = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
        QStringList left = QDir(folder).entryList(all);
#ifdef Q_OS_WIN
        // Only old ones go, and the system may take the link for as new as it is.
        left.removeAll((start + str("ffffffffffffffff")).sliced(1));
#endif
        QCOMPARE(left.size(), 2); // the file and the folder
    }

    // Windows takes this only if it is asked in its own way.
    void longPath() {
        const QString folder = m_dir->filePath(QString(120, u'a') + u'/' + QString(120, u'b'));
        QVERIFY(QDir().mkpath(folder));
        for (const int length : {8, 248, 249, 255}) {
            const QString file = folder + u'/' + QString(length, u'x');
            for (const char* text : {"first", "second"}) {
                StagedFile staged(file);
                QVERIFY(!staged.writeBytes(text, goesOn));
                QVERIFY(!staged.replace());
                QCOMPARE(bytesOf(file), text);
            }
        }
        QCOMPARE(QDir(folder).entryList(QDir::Files | QDir::Hidden).size(), 4);
    }

    // The last step takes the path in its own way, and has to come to the same file.
    void longNameSpelled() {
        const QString folder = m_dir->path();
        const QString name(255, u'x');
        QVERIFY(QDir(folder).mkpath(str("sub")));
        QStringList spellings{name, str("./") + name, str("sub/../") + name,
                              folder + str("/sub/../") + name, folder + str("//.//") + name};
#ifdef Q_OS_WIN
        const QString native = QDir::toNativeSeparators(folder);
        spellings << native + u'\\' + name << native + str("\\sub/..\\") + name
                  << folder.first(2) + name << folder.sliced(2) + u'/' + name
                  << native.sliced(2) + u'\\' + name
                  << folder.first(1).toLower() + folder.sliced(1) + u'/' + name
                  << str("\\\\?\\") + native + u'\\' + name
                  << folder.first(2) + str("/..") + folder.sliced(2) + u'/' + name;
#endif
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(folder));
        QStringList wrong;
        for (const QString& spelling : spellings) {
            const QByteArray text = spelling.toUtf8();
            StagedFile staged(spelling);
            if (staged.writeBytes(text, goesOn) || staged.replace() ||
                bytesOf(folder + u'/' + name) != text)
                wrong << spelling;
        }
        QVERIFY(QDir::setCurrent(before));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
        QCOMPARE(files().size(), 2); // it and job.hbl
    }

    void longestNames() {
        QCOMPARE(longestName(m_dir->path()), 255);
        QCOMPARE(longestName(m_dir->filePath(str("nowhere"))), 255);
#ifdef Q_OS_MACOS
        const int each = 3; // Qt passes on the letter and the accent, one after the other
#else
        const int each = 2;
#endif
        QCOMPARE(nameLength(QString(10, QChar(0x17e))), 10 * each);
    }

    // Something else has the name by the time of the replacing.
    void longNameOfAFolder() {
        const QString file = m_dir->filePath(QString(255, u'x'));
        StagedFile staged(file);
        QVERIFY(!staged.writeBytes("text", goesOn));
        QVERIFY(QDir().mkdir(file) && QDir().mkdir(file + str("/inside")));
        const auto error = staged.replace();
        QVERIFY(error);
        QCOMPARE(error->code, str("write_failed"));
        QVERIFY(QFileInfo(file + str("/inside")).isDir());
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    void noFolder() {
        StagedFile staged(m_dir->filePath(str("nowhere/job.hbl")));
        const auto error = staged.write({{str("a"), "text"}}, goesOn);
        QVERIFY(error);
        QCOMPARE(error->code, str("write_failed"));
        QVERIFY(!fileHash(m_dir->filePath(str("nowhere/job.hbl"))));
        QVERIFY(!fileHash(m_dir->path()));
#ifndef Q_OS_WIN
        // It would wait until somebody writes into it.
        const QString pipe = m_dir->filePath(str("pipe"));
        QCOMPARE(::mkfifo(QFile::encodeName(pipe).constData(), 0600), 0);
        QVERIFY(!fileHash(pipe));
#endif
    }
};

HOBEL_TEST_MAIN(StagedFileTest)
#include "tst_staged_file.moc"
