// SPDX-License-Identifier: EUPL-1.2

// Reviewer's checks of what the window tests do to other programs. A test that holds or kills a
// host proves nothing if the host goes on meanwhile.

#include "support/process_control.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <cstdio>
#include <memory>

using hobel::test::letWriteInto;
using hobel::test::Process;

namespace {

constexpr const char* kTicks = "--ticks";
constexpr int kQuiet = 500; // ms, many times what lies between two signs of life

// Gives signs of life from two threads until somebody ends it.
int tick() {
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

} // namespace

class ProcessControlReview : public QObject {
    Q_OBJECT

    static bool start(QProcess& process) {
        process.start(QCoreApplication::applicationFilePath(), {QString::fromLatin1(kTicks)});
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
        QVERIFY(!isNew && !isMade && !isRenamed);
        QVERIFY(isChanged && isOpen);
        QVERIFY(write("new", "1") && dir.mkdir(QStringLiteral("inner")));
        QVERIFY(QFile::remove(folder.filePath(QStringLiteral("old"))));
    }
};

int main(int argc, char** argv) {
    if (argc > 1 && qstrcmp(argv[1], kTicks) == 0)
        return tick();
    return hobel::test::run<ProcessControlReview>(argc, argv);
}
#include "review_process_control.moc"
