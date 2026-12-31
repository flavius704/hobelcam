// SPDX-License-Identifier: EUPL-1.2
// Checks of the review of M3-03: files that later starts of the program hand to the window.
#include "proto/frame.h"
#include "proto/host_finder.h"
#include "shell/file_inbox.h"
#include "shell/main_window.h"
#include "shell/project_tab.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <future>
#include <memory>
#include <vector>

#ifdef Q_OS_UNIX
#include <csignal>
#endif

using namespace hobel;
using namespace std::chrono_literals;
using shell::FileInbox;

namespace {

// Whether all of it has left. flush() does not wait: on Windows the bytes can still be under way
// then, and it says false.
bool isSent(QLocalSocket& socket, const QByteArray& bytes) {
    if (socket.write(bytes) != bytes.size())
        return false;
    while (socket.bytesToWrite() > 0)
        if (!socket.waitForBytesWritten(5000))
            return false;
    return true;
}

} // namespace

class OpenWindowReview : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::vector<std::unique_ptr<QProcess>> m_programs;

    proto::Registry registry() const {
        return proto::Registry::open(m_dir->path() + QStringLiteral("/hobelcam"),
                                     proto::socketRules())
            .value();
    }
    // Where the program looks. On Linux that is the folder of registry(), by XDG_RUNTIME_DIR. On
    // Windows nothing can move it, and other tests may use it at the same time, so that only the
    // hosts are there.
    static shell::Hosts hosts() {
        return {proto::Registry::open().value(),
                QStringLiteral(HOBEL_PROGRAM),
                {.find = hobel::test::patientTimes()}};
    }
    QString windowAddress() const {
        const auto record = registry().find(proto::ProjectPath::ofTheWindow()).value();
        return record ? registry().address(*record).value() : QString();
    }

    // ---- Real programs

    QProcessEnvironment environment() const {
        QProcessEnvironment result = QProcessEnvironment::systemEnvironment();
        for (const char* name : {"XDG_RUNTIME_DIR", "XDG_CONFIG_HOME", "XDG_STATE_HOME"})
            result.insert(QString::fromLatin1(name), m_dir->path());
        result.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        return result;
    }
    QProcess& start(const QStringList& files, const QString& folder) {
        m_programs.push_back(std::make_unique<QProcess>());
        QProcess& program = *m_programs.back();
        program.setProcessEnvironment(environment());
        program.setWorkingDirectory(folder);
        program.start(QStringLiteral(HOBEL_WINDOW), files);
        return program;
    }
    qsizetype running() const {
        return std::ranges::count_if(m_programs, [](const auto& program) {
            return program->state() != QProcess::NotRunning;
        });
    }
    // In a folder of its own.
    QString makeFile(const QString& folder, const QString& name) const {
        const QString inside = m_dir->path() + u'/' + folder;
        if (!QDir().mkpath(inside))
            return {};
        QProcess program;
        program.setProcessEnvironment(environment());
        program.setWorkingDirectory(inside);
        program.start(
            QStringLiteral(HOBEL_PROGRAM),
            {QStringLiteral("project"), QStringLiteral("new"), QStringLiteral("plain.hbl")});
        if (!program.waitForFinished(30000) || program.exitCode() != 0)
            return {};
        QFile::rename(inside + QStringLiteral("/plain.hbl"), inside + u'/' + name);
        return inside;
    }
    bool isOpen(const QString& file) const {
        const auto path = proto::ProjectPath::of(file, proto::ProjectPath::For::Existing);
        return path && registry().find(path.value()).value().has_value();
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        // Hosts look there.
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(m_dir->path()));
        qunsetenv("XDG_ACTIVATION_TOKEN");
    }
    void cleanup() {
        for (const auto& program : m_programs) {
#ifdef Q_OS_UNIX
            if (program->processId() > 0)
                ::kill(pid_t(program->processId()), SIGCONT);
#endif
            program->kill();
            program->waitForFinished();
        }
        m_programs.clear();
    }

    void manyAtTheSameMoment() {
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        std::vector<std::future<bool>> starts;
        for (int i = 0; i < 60; ++i)
            starts.push_back(std::async(std::launch::async, [registry = registry(), i] {
                // As main() does it.
                for (int again = 0; again < 100; ++again) {
                    if (FileInbox::pass(registry, {QStringLiteral("/a/%1.hbl").arg(i)}, 5s))
                        return true;
                    QThread::msleep(20);
                }
                return false;
            }));
        QTRY_COMPARE_WITH_TIMEOUT(arrived.size(), 60, 20000);
        QTest::qWait(200);
        for (auto& start : starts)
            QVERIFY(start.get());
        QStringList files;
        for (const auto& call : arrived)
            files << call.at(0).toStringList();
        files.removeDuplicates();
        QCOMPARE(files.size(), 60);
    }

    void aLongListAndOddNames() {
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        QStringList files{QStringLiteral("/a/line\nbreak \"q\" \\ %20 #1.hbl"),
                          QString::fromUtf8("/a/\xf0\x9f\xaa\x9a \xe2\x80\xae.hbl"),
                          u'/' + QString(5000, u'x')};
        for (int i = 0; i < 20000; ++i)
            files << QStringLiteral("/a/%1/").arg(i) + QString(100, u'y');
        auto start = std::async(std::launch::async, [registry = registry(), files] {
            return FileInbox::pass(registry, files, 10s);
        });
        QTRY_COMPARE_WITH_TIMEOUT(arrived.size(), 1, 15000);
        QTest::qWait(100);
        QVERIFY(start.get());
        QCOMPARE(arrived.at(0).at(0).toStringList(), files);
    }

    // The window says that it is there and is then busy for longer than the start waits. Either
    // the start opens the files itself, or the window has all of them.
    void allIsSentBeforeTheStartEnds_data() {
        QTest::addColumn<int>("count");
        QTest::newRow("one") << 1;
        QTest::newRow("many") << 5000;
    }
    void allIsSentBeforeTheStartEnds() {
        QFETCH(int, count);
        auto lock = proto::PathLock::take(registry(), proto::ProjectPath::ofTheWindow());
        QVERIFY(lock);
        proto::Registration place(std::move(lock).value());
        QLocalServer server;
        QVERIFY(proto::listenPrivately(server, place.address().value()));
        QVERIFY(!place.publish());
        QStringList files;
        for (int i = 0; i < count; ++i)
            files << QStringLiteral("/a/%1/").arg(i) + QString(200, u'y');
        auto start = std::async(std::launch::async, [registry = registry(), files] {
            return FileInbox::pass(registry, files, 1000ms);
        });
        QVERIFY(server.waitForNewConnection(5000));
        const std::unique_ptr<QLocalSocket> socket(server.nextPendingConnection());
        QVERIFY(isSent(*socket,
                       proto::frameBytes(proto::FrameKind::Message, "{\"ready\":true}").value()));
        const bool isPassed = start.get(); // busy meanwhile
        proto::FrameReader reader(proto::FrameReader::End::Host);
        bool isWhole = false;
        while (!isWhole && (socket->bytesAvailable() > 0 || socket->waitForReadyRead(500))) {
            const QByteArray bytes = socket->readAll();
            QByteArrayView left = bytes;
            while (!left.isEmpty())
                isWhole = reader.read(left).has_value() || isWhole;
        }
        QCOMPARE(isPassed, isWhole);
    }

    // As above, with a window that does read, but slowly.
    void aLongListToASlowWindow_data() {
        QTest::addColumn<int>("pause");
        QTest::newRow("too slow") << 200;
        QTest::newRow("just about") << 55;
        QTest::newRow("in time") << 10;
    }
    void aLongListToASlowWindow() {
        QFETCH(int, pause);
        auto lock = proto::PathLock::take(registry(), proto::ProjectPath::ofTheWindow());
        QVERIFY(lock);
        proto::Registration place(std::move(lock).value());
        QLocalServer server;
        QVERIFY(proto::listenPrivately(server, place.address().value()));
        QVERIFY(!place.publish());
        QStringList files;
        for (int i = 0; i < 5000; ++i)
            files << QStringLiteral("/a/%1/").arg(i) + QString(200, u'y');
        auto start = std::async(std::launch::async, [registry = registry(), files] {
            return FileInbox::pass(registry, files, 1000ms);
        });
        QVERIFY(server.waitForNewConnection(5000));
        const std::unique_ptr<QLocalSocket> socket(server.nextPendingConnection());
        socket->setReadBufferSize(64 * 1024);
        QVERIFY(isSent(*socket,
                       proto::frameBytes(proto::FrameKind::Message, "{\"ready\":true}").value()));
        proto::FrameReader reader(proto::FrameReader::End::Host);
        bool isWhole = false;
        while (!isWhole && (socket->bytesAvailable() > 0 || socket->waitForReadyRead(500))) {
            const QByteArray bytes = socket->readAll();
            QByteArrayView left = bytes;
            while (!left.isEmpty())
                isWhole = reader.read(left).has_value() || isWhole;
            QThread::msleep(static_cast<unsigned long>(pause));
        }
        const bool isPassed = start.get();
        qInfo("passed: %d", isPassed);
        QCOMPARE(isPassed, isWhole);
    }

    void strangeMessages_data() {
        QTest::addColumn<QByteArray>("bytes");
        const auto framed = [](const char* text) {
            return proto::frameBytes(proto::FrameKind::Message, text).value();
        };
        QTest::newRow("no object") << framed("[1,2]");
        QTest::newRow("no json") << framed("{\"open\":[\"/a");
        QTest::newRow("no list") << framed("{\"open\":{\"a\":1}}");
        QTest::newRow("empty list") << framed("{\"open\":[]}");
        QTest::newRow("too long") << QByteArray("\xff\xff\xff\x7f\x01{", 6);
        QTest::newRow("a view") << QByteArray("\x01\x00\x00\x00\x02x", 6);
        QTest::newRow("deep") << proto::frameBytes(proto::FrameKind::Message,
                                                   "{\"open\":" + QByteArray(1000000, '['))
                                     .value();
    }
    void strangeMessages() {
        QFETCH(QByteArray, bytes);
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        QLocalSocket other;
        other.connectToServer(windowAddress());
        QVERIFY(other.waitForConnected(5000));
        other.write(bytes);
        QTRY_COMPARE(other.state(), QLocalSocket::UnconnectedState);
        QCOMPARE(arrived.size(), 0);
    }

    // Many that connect and say nothing, or half of something, do not keep others out.
    void silentOnesAreNotInTheWay() {
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        std::vector<std::unique_ptr<QLocalSocket>> silent;
        for (int i = 0; i < 100; ++i) {
            silent.push_back(std::make_unique<QLocalSocket>());
            silent.back()->connectToServer(windowAddress());
            QVERIFY(silent.back()->waitForConnected(5000));
            silent.back()->write(QByteArray("\x10\x00", 2));
            // Windows has few places for those who wait, and this thread makes the new ones.
            QTRY_VERIFY(silent.back()->bytesAvailable() > 0);
        }
        auto start = std::async(std::launch::async, [registry = registry()] {
            return FileInbox::pass(registry, {QStringLiteral("/a.hbl")}, 5s);
        });
        QTRY_COMPARE_WITH_TIMEOUT(arrived.size(), 1, 6000);
        QTest::qWait(50);
        QVERIFY(start.get());
        inbox.stop();
        for (const auto& socket : silent)
            QTRY_COMPARE(socket->state(), QLocalSocket::UnconnectedState);
    }

    // Without being asked, as the program asks only once.
    void theNextWindowTakesOver() {
        auto first = std::make_unique<FileInbox>(registry());
        const FileInbox second(registry());
        QVERIFY(first->take());
        QTest::qWait(6000);
        const QString old = windowAddress();
        first.reset();
        QVERIFY(windowAddress().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!windowAddress().isEmpty(), 8000);
        QVERIFY(windowAddress() != old);
    }

    void aDamagedRecord() {
        const QString key = proto::ProjectPath::ofTheWindow().key();
        const QString folder = m_dir->path() + QStringLiteral("/hobelcam/");
        (void)registry();
        QFile record(folder + key + QStringLiteral(".json"));
        QVERIFY(record.open(QIODevice::WriteOnly));
        record.write("{\"path\":\"window:\",");
        record.close();
        record.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        QVERIFY(!FileInbox::pass(registry(), {QStringLiteral("/a.hbl")}, 1s));
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
    }

    // The window has said "taken", so the start has ended and nobody else opens the file.
    void theFileWhoseTabIsClosing_data() {
        QTest::addColumn<bool>("isSame");
        QTest::newRow("another file") << false;
        QTest::newRow("the same file") << true;
    }
    void theFileWhoseTabIsClosing() {
        QFETCH(bool, isSame);
        const QString a =
            makeFile(QStringLiteral("a"), QStringLiteral("a.hbl")) + QStringLiteral("/a.hbl");
        const QString b =
            makeFile(QStringLiteral("b"), QStringLiteral("b.hbl")) + QStringLiteral("/b.hbl");
        shell::MainWindow window(hosts());
        window.show();
        window.openProject(a);
        const auto isReady = [&] { return window.project(0)->isReady(); };
        QVERIFY2(QTest::qWaitFor(isReady, 20000),
                 qPrintable(window.project(0)->client().error().message));
        const QPointer<shell::ProjectTab> old = window.project(0);
        QElapsedTimer timer;
        timer.start();
        window.close();
        window.openPassed({isSame ? a : b}, {});
        QTRY_VERIFY_WITH_TIMEOUT(!old, 20000);
        qInfo("the tab was gone after %lld ms", static_cast<long long>(timer.elapsed()));
        QTest::qWait(500);
        QVERIFY(window.isVisible());
        QCOMPARE(window.projectCount(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(window.project(0)->isReady(), 20000);
    }

    // The file whose tab is closing twice, and between them another one of the same name.
    void severalWhileATabIsClosing() {
        const QString name = QStringLiteral("a.hbl");
        const QString a = makeFile(QStringLiteral("a"), name) + u'/' + name;
        const QString other = makeFile(QStringLiteral("b"), name) + u'/' + name;
        shell::MainWindow window(hosts());
        window.show();
        window.openProject(a);
        QVERIFY(QTest::qWaitFor([&] { return window.project(0)->isReady(); }, 20000));
        const QPointer<shell::ProjectTab> old = window.project(0);
        window.close();
        window.openPassed({a}, {});
        window.openPassed({other}, {});
        window.openPassed({a}, {});
        QTRY_VERIFY_WITH_TIMEOUT(!old, 20000);
        QTest::qWait(300);
        QVERIFY(window.isVisible());
        QCOMPARE(window.projectCount(), 2);
        QStringList open;
        for (int i = 0; i < 2; ++i) {
            QVERIFY2(QTest::qWaitFor([&] { return window.project(i)->isReady(); }, 20000),
                     qPrintable(window.project(i)->client().error().message));
            open << window.project(i)->client().path();
        }
        QVERIFY(open.contains(
            proto::ProjectPath::of(a, proto::ProjectPath::For::Existing).value().shared()));
        QVERIFY(open.contains(
            proto::ProjectPath::of(other, proto::ProjectPath::For::Existing).value().shared()));

        // Nothing is left over from that.
        const QPointer<shell::ProjectTab> first = window.project(0);
        first->close();
        QTRY_VERIFY_WITH_TIMEOUT(!first, 20000);
        QTest::qWait(300);
        QCOMPARE(window.projectCount(), 1);
        window.close();
        QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 20000);
        QCOMPARE(window.projectCount(), 0);
    }

    // At any moment of the closing. If the window takes the file it shows it, and otherwise it
    // goes and the start opens the file itself.
    void whileTheWindowCloses() {
        // Qt says that the last window has closed only while the application runs.
        QTimer::singleShot(0, this, [this] {
            closeAndPass();
            QCoreApplication::quit();
        });
        QCoreApplication::exec();
    }

private:
    void closeAndPass() {
        const QString a =
            makeFile(QStringLiteral("a"), QStringLiteral("a.hbl")) + QStringLiteral("/a.hbl");
        QGuiApplication::setQuitOnLastWindowClosed(false);
        int taken = 0;
        const QSignalSpy ended(qGuiApp, &QGuiApplication::lastWindowClosed);
        for (int delay = 0; delay < 120; delay += 3) {
            // As in main().
            FileInbox inbox(registry());
            QVERIFY(inbox.take());
            shell::MainWindow window(hosts());
            window.show();
            connect(&inbox, &FileInbox::arrived, &window, &shell::MainWindow::openPassed);
            connect(qGuiApp, &QGuiApplication::lastWindowClosed, &inbox, &FileInbox::stop);
            window.openProject(a);
            QVERIFY(QTest::qWaitFor([&] { return window.project(0)->isReady(); }, 20000));
            const QPointer<shell::ProjectTab> old = window.project(0);
            window.close();
            auto start = std::async(std::launch::async, [registry = registry(), a, delay] {
                QThread::msleep(static_cast<unsigned long>(delay));
                return FileInbox::pass(registry, {a}, 5s);
            });
            QVERIFY(QTest::qWaitFor([&] { return start.wait_for(0s) == std::future_status::ready; },
                                    20000));
            QTRY_VERIFY_WITH_TIMEOUT(!old, 20000);
            if (start.get()) {
                ++taken;
                QVERIFY2(window.isVisible(), qPrintable(QString::number(delay)));
                QCOMPARE(window.projectCount(), 1);
                QVERIFY2(QTest::qWaitFor([&] { return window.project(0)->isReady(); }, 20000),
                         qPrintable(window.project(0)->client().error().message));
            } else {
                QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 5000);
                QVERIFY(!ended.isEmpty());
            }
        }
        qInfo("%d of 40 were taken", taken);
    }

private slots:
    // ---- With real programs

    // Relative names from different folders, and strange ones. All of them have to be open at the
    // end, in the one program that is left.
    void allAreOpened() {
#ifndef Q_OS_LINUX
        QSKIP("Only here the program can be given a registry of its own.");
#endif
        const QStringList names{QStringLiteral("a.hbl"),
                                QStringLiteral("a.hbl"),
                                QString::fromUtf8("Ąžuolas %20 #1 \"q\".hbl"),
                                QStringLiteral("line\nbreak.hbl"),
                                QStringLiteral(" .hbl"),
                                QString(240, u'x') + QStringLiteral(".hbl")};
        QStringList folders;
        for (qsizetype i = 0; i < names.size(); ++i) {
            folders << makeFile(QString::number(i), names.at(i));
            QVERIFY(QFile::exists(folders.last() + u'/' + names.at(i)));
        }
        for (qsizetype i = 0; i < names.size(); ++i)
            start({names.at(i)}, folders.at(i));
        QTRY_COMPARE_WITH_TIMEOUT(running(), 1, 60000);
        for (qsizetype i = 0; i < names.size(); ++i)
            QTRY_VERIFY_WITH_TIMEOUT(isOpen(folders.at(i) + u'/' + names.at(i)), 30000);
        // One more, by a way through the folder above.
        const QString late = makeFile(QStringLiteral("late"), QStringLiteral("late.hbl"));
        QProcess& last = start({QStringLiteral("../late/late.hbl")}, folders.at(0));
        QVERIFY(last.waitForFinished(20000));
        QCOMPARE(last.exitCode(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(isOpen(late + QStringLiteral("/late.hbl")), 30000);
        QCOMPARE(running(), 1);
    }

    void afterACrash() {
#ifndef Q_OS_LINUX
        QSKIP("Only here the program can be given a registry of its own.");
#endif
        QProcess& first = start({}, m_dir->path());
        QTRY_VERIFY_WITH_TIMEOUT(!windowAddress().isEmpty(), 20000);
        const QString old = windowAddress();
        first.kill();
        QVERIFY(first.waitForFinished());
        QVERIFY(QFile::exists(old));
        QElapsedTimer timer;
        timer.start();
        start({QStringLiteral("none.hbl")}, m_dir->path());
        QTRY_VERIFY_WITH_TIMEOUT(!windowAddress().isEmpty() && windowAddress() != old, 20000);
        QVERIFY(timer.elapsed() < 4000);
        QVERIFY(!QFile::exists(old));
        QTest::qWait(300);
        QCOMPARE(running(), 1);
    }

    void aStoppedWindow() {
#ifndef Q_OS_LINUX
        QSKIP("Only here the program can be given a registry of its own.");
#else
        const QString folder = makeFile(QStringLiteral("f"), QStringLiteral("a.hbl"));
        QProcess& first = start({}, m_dir->path());
        QTRY_VERIFY_WITH_TIMEOUT(!windowAddress().isEmpty(), 20000);
        QTest::qWait(500);
        QCOMPARE(::kill(pid_t(first.processId()), SIGSTOP), 0);
        QElapsedTimer timer;
        timer.start();
        QProcess& second = start({QStringLiteral("a.hbl")}, folder);
        QTRY_VERIFY_WITH_TIMEOUT(isOpen(folder + QStringLiteral("/a.hbl")), 20000);
        qInfo("opened after %lld ms", static_cast<long long>(timer.elapsed()));
        QCOMPARE(second.state(), QProcess::Running);
        // When it goes on it must not take part in the project as well: with its window gone the
        // project is closed.
        ::kill(pid_t(first.processId()), SIGCONT);
        QTest::qWait(1000);
        second.kill();
        QVERIFY(second.waitForFinished());
        QTRY_VERIFY_WITH_TIMEOUT(!isOpen(folder + QStringLiteral("/a.hbl")), 20000);
        QCOMPARE(first.state(), QProcess::Running);
#endif
    }
};

HOBEL_WIDGET_TEST_MAIN(OpenWindowReview)
#include "review_open_window.moc"
