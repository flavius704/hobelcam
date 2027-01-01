// SPDX-License-Identifier: EUPL-1.2

// Reviewer's checks of what the window tests do to other programs. A test that holds or kills a
// host proves nothing if the host goes on meanwhile.

#include "support/process_control.h"
#include "support/test_main.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <cstdio>
#include <memory>
#include <vector>

#ifdef Q_OS_WIN
#include <sddl.h>
#endif

using hobel::test::letWriteInto;
using hobel::test::Process;

namespace {

constexpr const char* kTicks = "--ticks";
constexpr const char* kThreads = "--threads";
constexpr int kQuiet = 500; // ms, many times what lies between two signs of life

#ifdef Q_OS_WIN
bool setRightsOf(const QString& folder, const wchar_t* rights, SECURITY_INFORMATION also = 0) {
    std::wstring name = QDir::toNativeSeparators(folder).toStdWString();
    PSECURITY_DESCRIPTOR all = nullptr;
    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(rights, SDDL_REVISION_1, &all,
                                                                nullptr))
        return false;
    BOOL isThere = FALSE;
    BOOL isDefault = FALSE;
    PACL entries = nullptr;
    const bool isDone =
        ::GetSecurityDescriptorDacl(all, &isThere, &entries, &isDefault) && isThere &&
        ::SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | also,
                                nullptr, nullptr, entries, nullptr) == ERROR_SUCCESS;
    ::LocalFree(all);
    return isDone;
}
// As a folder has it that is meant for everyone, and hands on to what is made in it.
bool letEveryoneIn(const QString& folder) {
    return setRightsOf(folder, L"D:(A;OICI;FA;;;WD)");
}
QString rightsOf(const QString& path) {
    const std::wstring name = QDir::toNativeSeparators(path).toStdWString();
    PSECURITY_DESCRIPTOR all = nullptr;
    if (::GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                nullptr, nullptr, nullptr, &all) != ERROR_SUCCESS)
        return {};
    wchar_t* text = nullptr;
    QString rights;
    if (::ConvertSecurityDescriptorToStringSecurityDescriptorW(
            all, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr))
        rights = QString::fromWCharArray(text);
    ::LocalFree(text);
    ::LocalFree(all);
    return rights;
}
#else
bool letEveryoneIn(const QString&) {
    return true;
}
QString rightsOf(const QString& path) {
    return QString::number(QFile::permissions(path).toInt(), 16);
}
#endif

// Gives signs of life from two threads until somebody ends it. With `isBusy` a third one starts
// others all the time that end at once.
int tick(bool isBusy) {
    std::unique_ptr<QThread> starting;
    if (isBusy) {
        starting.reset(QThread::create([] {
            for (;;) {
                std::vector<std::unique_ptr<QThread>> some;
                for (int i = 0; i < 8; ++i) {
                    some.emplace_back(QThread::create([] {}));
                    some.back()->start();
                }
                for (const auto& each : some)
                    each->wait();
            }
        }));
        starting->start();
    }
    const auto live = [](char sign) {
        for (;;) {
            std::fputc(sign, stdout);
            std::fflush(stdout);
            QThread::msleep(5);
        }
    };
    const std::unique_ptr<QThread> other(QThread::create(live, 'b'));
    other->start();
    live('a');
    return 0;
}

#ifdef Q_OS_WIN
// Lets nobody open this process or thread any more, whoever asks. False if it does not work.
bool refuse(HANDLE object) {
    ACL none{};
    return object && ::InitializeAcl(&none, sizeof none, ACL_REVISION) &&
           ::SetSecurityInfo(object, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                             &none, nullptr) == ERROR_SUCCESS;
}
std::vector<DWORD> threadsOf(const QProcess& process) {
    std::vector<DWORD> all;
    hobel::test::detail::eachThread(static_cast<DWORD>(process.processId()),
                                    [&](DWORD thread) { all.push_back(thread); });
    return all;
}
#endif

} // namespace

class ProcessControlReview : public QObject {
    Q_OBJECT

    static bool start(QProcess& process, const char* how = kTicks) {
        process.start(QCoreApplication::applicationFilePath(), {QString::fromLatin1(how)});
        return process.waitForStarted() && lives(process);
    }
    // Both of its threads.
    static bool lives(QProcess& process) {
        process.readAllStandardOutput();
        QByteArray all;
        return QTest::qWaitFor(
            [&] {
                all += process.readAllStandardOutput();
                return all.contains('a') && all.contains('b');
            },
            10000);
    }
    static bool isQuiet(QProcess& process) {
        QTest::qWait(kQuiet); // what it had written before
        process.readAllStandardOutput();
        QTest::qWait(kQuiet);
        return process.readAllStandardOutput().isEmpty();
    }

private slots:
    void heldAndGoesOn() {
        QProcess process;
        QVERIFY(start(process));
        const Process other(process.processId());
        for (int i = 0; i < 3; ++i) {
            QVERIFY(other.hold());
            QVERIFY(isQuiet(process));
            QVERIFY(!other.hasEnded());
            QVERIFY(other.goOn());
            QVERIFY(lives(process));
        }
    }
    void heldTwiceIsHeldOnce() {
        QProcess process;
        QVERIFY(start(process));
        QVERIFY(Process(process.processId()).hold());
        QVERIFY(Process(process.processId()).hold());
        QVERIFY(isQuiet(process));
        QVERIFY(Process(process.processId()).goOn());
        QVERIFY(lives(process));
        QVERIFY(Process(process.processId()).goOn()); // nothing holds it
        QVERIFY(lives(process));
    }
    void killed_data() {
        QTest::addColumn<bool>("isHeld");
        QTest::newRow("at work") << false;
        QTest::newRow("held") << true;
    }
    void killed() {
        QFETCH(const bool, isHeld);
        QProcess process;
        QVERIFY(start(process));
        const Process other(process.processId());
        QVERIFY(!other.hasEnded());
        QVERIFY(!isHeld || other.hold());
        QVERIFY(other.kill());
        // QProcess hears of nothing here, so its news is still there afterwards.
        for (int i = 0; i < 2000 && !other.hasEnded(); ++i)
            QThread::msleep(5);
        QVERIFY(other.hasEnded());
        QVERIFY(process.waitForFinished());
        QCOMPARE(process.state(), QProcess::NotRunning);
        QVERIFY(other.hasEnded());
        // Systems differ in whether what has ended can be killed again.
        QVERIFY(!other.hold() && !other.goOn());
    }
    // Whoever has no host has the number 0. For signals that means the test itself.
    void nobody() {
        const Process none(0);
        QVERIFY(!none.hold() && !none.goOn() && !none.kill());
        QVERIFY(none.hasEnded() && Process(-1).hasEnded());
    }
    // Whoever may not touch a program must not take it for ended.
    void refusedProcessStillRuns() {
#ifdef Q_OS_WIN
        using hobel::test::detail::owned;
        QProcess process;
        QVERIFY(start(process));
        const auto pid = static_cast<DWORD>(process.processId());
        const Process before(pid);
        QVERIFY(refuse(owned(::OpenProcess(WRITE_DAC, FALSE, pid)).get()));
        if (owned(::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid))) {
            QVERIFY(before.kill());
            QVERIFY(process.waitForFinished());
            QSKIP("Nothing is refused to this user.");
        }
        const Process refused(pid);
        const bool isEnded = refused.hasEnded();
        const bool isKilled = refused.kill();
        QVERIFY(before.kill());
        QVERIFY(process.waitForFinished());
        QVERIFY(!isEnded && !isKilled);
#else
        // The first program of the system runs as long as the system does. It is only asked for.
        QVERIFY(!Process(1).hasEnded());
#endif
    }
    // One thread that cannot be held is enough: then none is, and the program goes on.
    void allThreadsOrNone() {
#ifdef Q_OS_WIN
        using hobel::test::detail::owned;
        QProcess process;
        QVERIFY(start(process));
        const std::vector<DWORD> threads = threadsOf(process);
        QVERIFY(threads.size() >= 2);
        const DWORD last = threads.back(); // the others are held before it
        QVERIFY(refuse(owned(::OpenThread(WRITE_DAC, FALSE, last)).get()));
        const Process other(process.processId());
        const bool isRefused = !owned(::OpenThread(THREAD_SUSPEND_RESUME, FALSE, last));
        const bool isHeld = other.hold();
        const bool isAlive = lives(process);
        const bool isGoing = other.goOn();
        QVERIFY(other.kill());
        QVERIFY(process.waitForFinished());
        if (!isRefused)
            QSKIP("Nothing is refused to this user.");
        QVERIFY(!isHeld);
        QVERIFY(isAlive);
        QVERIFY(!isGoing);
#else
        QSKIP("A signal holds all threads at once.");
#endif
    }

    // A thread that is just ending can be listed and yet refuse to be held.
    void threadsThatEnd() {
        QProcess process;
        QVERIFY(start(process, kThreads));
        const Process other(process.processId());
        int notHeld = 0;
        int notGoing = 0;
        for (int i = 0; i < 300; ++i) {
            notHeld += other.hold() ? 0 : 1;
            notGoing += other.goOn() ? 0 : 1;
            QThread::msleep(1);
        }
        const bool isHeld = other.hold();
        const bool isStill = isQuiet(process);
        const bool isGoing = other.goOn() && lives(process);
        QVERIFY(other.kill());
        QVERIFY(process.waitForFinished());
        QCOMPARE(notHeld, 0);
        QCOMPARE(notGoing, 0);
        QVERIFY(isHeld && isStill && isGoing);
    }

    // Seldom seen by chance, so it is made here: a thread that is held as often as the system
    // allows refuses to be held again, and then it ends or it does not.
    void threadThatRefuses_data() {
        QTest::addColumn<bool>("isEnding");
        QTest::newRow("and ends") << true;
        QTest::newRow("and stays") << false;
    }
    void threadThatRefuses() {
#ifdef Q_OS_WIN
        using hobel::test::detail::owned;
        QFETCH(const bool, isEnding);
        QProcess process;
        QVERIFY(start(process));
        const std::vector<DWORD> threads = threadsOf(process);
        QVERIFY(threads.size() >= 2);
        const auto last =
            owned(::OpenThread(THREAD_SUSPEND_RESUME | THREAD_TERMINATE, FALSE, threads.back()));
        QVERIFY(last);
        int times = 0;
        while (times < 1000 && ::SuspendThread(last.get()) != static_cast<DWORD>(-1))
            ++times;
        QVERIFY(times < 1000);
        process.readAllStandardOutput();
        const std::unique_ptr<QThread> end(QThread::create([&] {
            QThread::msleep(40);
            if (isEnding)
                ::TerminateThread(last.get(), 0);
        }));
        const Process other(process.processId());
        end->start();
        const bool isHeld = other.hold();
        end->wait();
        const bool isStill = isQuiet(process);
        QVERIFY(other.kill());
        QVERIFY(process.waitForFinished());
        QCOMPARE(isHeld, isEnding);
        QCOMPARE(isStill, isEnding); // else the other threads go on
#else
        QSKIP("A signal holds all threads at once.");
#endif
    }

    // What is held already stays so if it cannot be held once more.
    void secondHoldRefused() {
#ifdef Q_OS_WIN
        using hobel::test::detail::owned;
        QProcess process;
        QVERIFY(start(process));
        const DWORD last = threadsOf(process).back();
        const Process other(process.processId());
        QVERIFY(other.hold());
        QVERIFY(refuse(owned(::OpenThread(WRITE_DAC, FALSE, last)).get()));
        const bool isRefused = !owned(::OpenThread(THREAD_SUSPEND_RESUME, FALSE, last));
        const bool isHeldAgain = other.hold();
        const bool isStill = isQuiet(process);
        QVERIFY(other.kill());
        QVERIFY(process.waitForFinished());
        if (!isRefused)
            QSKIP("Nothing is refused to this user.");
        QVERIFY(!isHeldAgain);
        QVERIFY(isStill);
#else
        QSKIP("A signal holds all threads at once.");
#endif
    }

    // It is tried many times and each time a part of the threads is held. None may stay so, the
    // error told is the one of the refusal, and it ends soon after its time is up.
    void triedManyTimes() {
#ifdef Q_OS_WIN
        using hobel::test::detail::owned;
        QProcess process;
        QVERIFY(start(process));
        const std::vector<DWORD> threads = threadsOf(process);
        QVERIFY(threads.size() >= 2);
        QVERIFY(refuse(owned(::OpenThread(WRITE_DAC, FALSE, threads.back())).get()));
        const Process other(process.processId());
        if (owned(::OpenThread(THREAD_SUSPEND_RESUME, FALSE, threads.back()))) {
            QVERIFY(other.kill());
            QVERIFY(process.waitForFinished());
            QSKIP("Nothing is refused to this user.");
        }
        const QRegularExpression told(
            QStringLiteral("Windows refused, error %1$").arg(ERROR_ACCESS_DENIED));
        QTest::ignoreMessage(QtWarningMsg, told);
        QElapsedTimer time;
        time.start();
        const bool isHeld = other.hold();
        const qint64 held = time.restart();
        int stillHeld = 0;
        for (const DWORD each : threads) {
            const auto thread = owned(::OpenThread(THREAD_SUSPEND_RESUME, FALSE, each));
            if (!thread)
                continue;
            stillHeld += ::SuspendThread(thread.get()) == 0 ? 0 : 1;
            ::ResumeThread(thread.get());
        }
        QTest::ignoreMessage(QtWarningMsg, told);
        time.restart();
        const bool isGoing = other.goOn();
        const qint64 going = time.elapsed();
        QVERIFY(other.kill());
        QVERIFY(process.waitForFinished());
        QVERIFY(!isHeld);
        QVERIFY(!isGoing);
        QCOMPARE(stillHeld, 0);
        // Not given up early, and far from what a test may take.
        QVERIFY2(held >= 1900 && held < 10000, qPrintable(QString::number(held)));
        QVERIFY2(going >= 1900 && going < 10000, qPrintable(QString::number(going)));
#else
        QSKIP("A signal holds all threads at once.");
#endif
    }

    // Whoever may use the folder and the files in it before may do the same afterwards.
    void leavesTheRightsAsTheyWere() {
        if (!hobel::test::canCloseFolders())
            QSKIP("No rights hold this user back.");
        const QTemporaryDir folder;
        QVERIFY(letEveryoneIn(folder.path()));
        QFile inside(folder.filePath(QStringLiteral("old")));
        QVERIFY(inside.open(QIODevice::WriteOnly) && inside.write("1") == 1);
        inside.close();
        const QString before = rightsOf(folder.path());
        const QString beforeInside = rightsOf(inside.fileName());
        QVERIFY(!before.isEmpty() && !beforeInside.isEmpty());
        QVERIFY(letWriteInto(folder.path(), false));
        QVERIFY(letWriteInto(folder.path(), true));
        QCOMPARE(rightsOf(folder.path()), before);
        QCOMPARE(rightsOf(inside.fileName()), beforeInside);
    }

    // A folder that takes no rights from the one above still takes none afterwards.
    void leavesAProtectedFolder() {
#ifdef Q_OS_WIN
        const QTemporaryDir above;
        QVERIFY(letEveryoneIn(above.path()));
        const QString folder = above.filePath(QStringLiteral("own"));
        QVERIFY(QDir().mkdir(folder));
        QVERIFY(setRightsOf(folder, L"D:(A;OICI;FA;;;WD)", PROTECTED_DACL_SECURITY_INFORMATION));
        const QString before = rightsOf(folder);
        if (!before.startsWith(QStringLiteral("D:P")))
            QSKIP("This system does not keep a folder from taking rights (Wine).");
        QVERIFY(letWriteInto(folder, false));
        QVERIFY(rightsOf(folder).startsWith(QStringLiteral("D:P")));
        QVERIFY(letWriteInto(folder, true));
        QCOMPARE(rightsOf(folder), before);
#else
        QSKIP("Rights are not taken from the folder above here.");
#endif
    }

    // An administrator has the right to restore files, and programs that are started here take over
    // what is switched on. So it is off before the first test, and not only once a folder is
    // closed.
    void restoresNothing() {
#ifdef Q_OS_WIN
        HANDLE opened = nullptr;
        QVERIFY(::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &opened));
        const auto token = hobel::test::detail::owned(opened);
        for (const wchar_t* name : {SE_RESTORE_NAME, SE_BACKUP_NAME}) {
            PRIVILEGE_SET asked{};
            asked.PrivilegeCount = 1;
            asked.Control = PRIVILEGE_SET_ALL_NECESSARY;
            QVERIFY(::LookupPrivilegeValueW(nullptr, name, &asked.Privilege[0].Luid));
            BOOL isOn = TRUE;
            QVERIFY(::PrivilegeCheck(token.get(), &asked, &isOn));
            QVERIFY(!isOn);
        }
#else
        QSKIP("Only Windows has such rights.");
#endif
    }

    // As by a test that closes it itself and calls a helper that does the same.
    void closedTwice() {
        if (!hobel::test::canCloseFolders())
            QSKIP("No rights hold this user back.");
        const QTemporaryDir folder;
        QVERIFY(letEveryoneIn(folder.path()));
        const QString before = rightsOf(folder.path());
        QVERIFY(letWriteInto(folder.path(), false));
        QVERIFY(letWriteInto(folder.path(), false));
        QVERIFY(letWriteInto(folder.path(), true));
        QCOMPARE(rightsOf(folder.path()), before);
        QFile inside(folder.filePath(QStringLiteral("new")));
        QVERIFY(inside.open(QIODevice::WriteOnly));
        // Opening what is open changes nothing.
        QVERIFY(letWriteInto(folder.path(), true));
        QCOMPARE(rightsOf(folder.path()), before);
    }

    // What somebody else has refused, also the same to others, is not taken away.
    void otherRefusalsStay() {
#ifdef Q_OS_WIN
        const QTemporaryDir folder;
        QVERIFY(setRightsOf(folder.path(), L"D:(D;;0x46;;;BG)(D;OICI;FW;;;AN)(A;OICI;FA;;;WD)"));
        const QString before = rightsOf(folder.path());
        QCOMPARE(before.count(QStringLiteral("(D;")), 2);
        QVERIFY(letWriteInto(folder.path(), false));
        QVERIFY(letWriteInto(folder.path(), true));
        QCOMPARE(rightsOf(folder.path()), before);
#else
        QSKIP("Nobody can be refused by name here.");
#endif
    }

    void closedFolder() {
        if (!hobel::test::canCloseFolders())
            QSKIP("No rights hold this user back.");
        const QTemporaryDir folder;
        const auto write = [&](const char* name, const char* bytes) {
            QFile out(folder.filePath(QString::fromLatin1(name)));
            return out.open(QIODevice::WriteOnly) && out.write(bytes) > 0;
        };
        const QDir dir(folder.path());
        QVERIFY(write("old", "1"));
        QVERIFY(letWriteInto(folder.path(), false));
        const bool isNew = write("new", "1");
        const bool isMade = dir.mkdir(QStringLiteral("inner"));
        const bool isRenamed = QFile::rename(folder.filePath(QStringLiteral("old")),
                                             folder.filePath(QStringLiteral("other")));
        const bool isChanged = write("old", "22");
        const bool isOpen = letWriteInto(folder.path(), true);
        const QByteArray done =
            "new file " + QByteArray::number(isNew) + ", new folder " + QByteArray::number(isMade) +
            ", renamed " + QByteArray::number(isRenamed) + ", changed " +
            QByteArray::number(isChanged) + ", open again " + QByteArray::number(isOpen);
        QVERIFY2(!isNew && !isMade && !isRenamed, done);
        QVERIFY2(isChanged && isOpen, done);
        QVERIFY(write("new", "1") && dir.mkdir(QStringLiteral("inner")));
        QVERIFY(QFile::remove(folder.filePath(QStringLiteral("old"))));
    }
};

int main(int argc, char** argv) {
    if (argc > 1 && qstrcmp(argv[1], kTicks) == 0)
        return tick(false);
    if (argc > 1 && qstrcmp(argv[1], kThreads) == 0)
        return tick(true);
    return hobel::test::run<ProcessControlReview>(argc, argv);
}
#include "review_process_control.moc"
