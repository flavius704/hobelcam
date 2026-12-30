// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of support/peak_memory.h (M2-32): what becomes of a check of the memory
// if the highest use cannot be reset. This program runs itself, as a fault is expected in some.
#include "support/peak_memory.h"
#include "support/test_main.h"

#include <QProcess>
#include <QTest>

#include <memory>
#include <new>

#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

using hobel::test::PeakFromNow;
using hobel::test::peakMemory;

namespace {

constexpr const char* kInner = "inner";

// Asked here and not of what is tested. With /proc read-only nobody can.
bool canReset() {
    QFile clear(QStringLiteral("/proc/self/clear_refs"));
    return clear.open(QIODevice::WriteOnly | QIODevice::Unbuffered);
}

// Has so much for a moment. Not with malloc, as the sanitizers keep what is given back.
void use(std::size_t mebibytes) {
    const std::size_t size = mebibytes << 20U;
    void* const all =
        ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (all == MAP_FAILED)
        qFatal("There is not enough memory.");
    for (std::size_t i = 0; i < size; i += 1024)
        static_cast<volatile char*>(all)[i] = 1;
    ::munmap(all, size);
}

// The files of such a process in /proc belong to root: the peak can be read, but not reset.
class NoReset {
public:
    NoReset() { ::prctl(PR_SET_DUMPABLE, 0); }
    ~NoReset() { ::prctl(PR_SET_DUMPABLE, 1); } // or the search for leaks could not start
    Q_DISABLE_COPY_MOVE(NoReset)
};

} // namespace

// Each uses 200 MiB before the check, and the check allows 50.
class Inner : public QObject {
    Q_OBJECT

private slots:
    void little() { check(10); }
    void tooMuch() { check(100); }
    void littleWithoutReset() {
        const NoReset none;
        check(10);
    }
    void hiddenWithoutReset() {
        const NoReset none;
        check(100);
    }
    void tooMuchWithoutReset() {
        const NoReset none;
        check(400);
    }
    // As a reader does that gets no more memory.
    void throwsWithoutReset() {
        const NoReset none;
        const PeakFromNow before;
        throw std::bad_alloc();
    }
    void rows_data() {
        QTest::addColumn<bool>("canReset");
        QTest::newRow("first") << false;
        QTest::newRow("second") << true;
    }
    void rows() {
        QFETCH(bool, canReset);
        const std::unique_ptr<NoReset> none(canReset ? nullptr : new NoReset);
        check(10);
    }
    void failsThenSkips_data() {
        QTest::addColumn<int>("mebibytes");
        QTest::newRow("first") << 400;
        QTest::newRow("second") << 10;
    }
    void failsThenSkips() {
        QFETCH(int, mebibytes);
        const NoReset none;
        check(std::size_t(mebibytes));
    }

private:
    static void check(std::size_t mebibytes) {
        use(200);
        const PeakFromNow before;
        use(mebibytes);
        QVERIFY(peakMemory() < before + 50);
    }
};

class ReviewPeakMemory : public QObject {
    Q_OBJECT

private slots:
    void outcome_data() {
        QTest::addColumn<bool>("needsReset");
        QTest::addColumn<bool>("needsNoReset");
        QTest::addColumn<int>("faults");
        QTest::addColumn<QByteArray>("line");
        QTest::newRow("little") << true << false << 0 << QByteArray("PASS   : Inner::little()");
        QTest::newRow("tooMuch") << true << false << 1 << QByteArray("FAIL!  : Inner::tooMuch()");
        QTest::newRow("littleWithoutReset")
            << false << true << 0
            << QByteArray("SKIP   : Inner::littleWithoutReset() The highest use");
        // The old mark hides it. It must not count as passed.
        QTest::newRow("hiddenWithoutReset")
            << false << true << 0
            << QByteArray("SKIP   : Inner::hiddenWithoutReset() The highest use");
        QTest::newRow("tooMuchWithoutReset")
            << false << true << 1 << QByteArray("FAIL!  : Inner::tooMuchWithoutReset()");
        // The one that is skipped takes none of the others with it.
        QTest::newRow("rows") << true << true << 0 << QByteArray("PASS   : Inner::rows(second)");
        // A failure counts for its own row only.
        QTest::newRow("failsThenSkips")
            << false << true << 1 << QByteArray("SKIP   : Inner::failsThenSkips(second)");
    }
    void outcome() {
        QFETCH(bool, needsReset);
        QFETCH(bool, needsNoReset);
        QFETCH(int, faults);
        QFETCH(QByteArray, line);
        if (needsReset && !canReset())
            QSKIP("Nobody can reset it here.");
        if (needsNoReset && canReset() && ::geteuid() == 0)
            QSKIP("Root can always reset it.");
        const QByteArray name = QTest::currentDataTag();
        QProcess inner;
        inner.setProcessChannelMode(QProcess::MergedChannels);
        inner.start(QCoreApplication::applicationFilePath(),
                    {QString::fromLatin1(kInner), QString::fromLatin1(name)});
        QVERIFY(inner.waitForFinished());
        const QByteArray all = inner.readAll();
        QCOMPARE(inner.exitStatus(), QProcess::NormalExit);
        QVERIFY2(inner.exitCode() == faults, all.constData());
        QVERIFY2(all.contains(line), all.constData());
        QVERIFY2(faults || !all.contains("FAIL!"), all.constData());
        const bool isPassed = all.contains("PASS   : Inner::" + name + '(');
        QVERIFY2(isPassed == line.startsWith("PASS"), all.constData());
    }
    // The way out through an exception passes the same place, and nothing has failed yet.
    void anExceptionIsNoSkip() {
        if (canReset() && ::geteuid() == 0)
            QSKIP("Root can always reset it.");
        QProcess inner;
        inner.setProcessChannelMode(QProcess::MergedChannels);
        inner.start(QCoreApplication::applicationFilePath(),
                    {QString::fromLatin1(kInner), QStringLiteral("throwsWithoutReset")});
        QVERIFY(inner.waitForFinished());
        const QByteArray all = inner.readAll();
        QVERIFY2(inner.exitStatus() == QProcess::CrashExit || inner.exitCode() != 0,
                 all.constData());
    }
};

int main(int argc, char** argv) {
    if (argc == 3 && qstrcmp(argv[1], kInner) == 0) {
        QCoreApplication app(argc, argv);
        Inner inner;
        return QTest::qExec(&inner, {app.arguments().front(), app.arguments().back()});
    }
    return hobel::test::run<ReviewPeakMemory>(argc, argv);
}
#include "review_peak_memory.moc"
