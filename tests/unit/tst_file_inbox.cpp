// SPDX-License-Identifier: EUPL-1.2
#include "shell/file_inbox.h"
#include "support/odd_names.h"
#include "support/widget_test_main.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileOpenEvent>
#include <QLocalSocket>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <array>
#include <filesystem>
#include <future>
#include <memory>

using namespace hobel;
using namespace std::chrono_literals;
using shell::FileInbox;

class FileInboxTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    const QStringList m_files{QStringLiteral("/darbai/a b.hbl"),
                              QString::fromUtf8("/darbai/Ąžuolas.hbl")};

    QString folder() const { return m_dir->path() + QStringLiteral("/registry"); }
    proto::Registry registry() const {
        return proto::Registry::open(folder(), proto::socketRules()).value();
    }
    // From another thread, as the other program would while this one goes on.
    std::future<bool> passing(std::chrono::milliseconds time = 10s) const {
        return std::async(std::launch::async, [registry = registry(), files = m_files, time] {
            return FileInbox::pass(registry, files, time);
        });
    }
    static bool isDone(const std::future<bool>& result) {
        return QTest::qWaitFor([&] { return result.wait_for(0s) == std::future_status::ready; },
                               20000);
    }

private slots:
#ifdef Q_OS_UNIX
    void filesFromTheStart() {
        const std::array<const char*, 4> typed{"a.hbl", "/x/f\377.hbl", "/x/\xc4\x85.hbl", nullptr};
        const QStringList shown{QString::fromUtf8(typed[0]), QString::fromUtf8(typed[1]),
                                QString::fromUtf8(typed[2])};
        const shell::StartFiles start = shell::startFiles(shown, typed.data());
        QCOMPARE(start.files, (QStringList{QDir::current().absoluteFilePath(shown[0]), shown[2]}));
        QCOMPARE(start.refused, QStringList{shown[1]});

        // From a folder with such a name only whole paths can be passed on.
        if (!hobel::test::takesAnyBytes(m_dir->path()))
            QSKIP(hobel::test::kOnlyText);
        const QString before = QDir::currentPath();
        const std::filesystem::path odd =
            std::filesystem::path(m_dir->path().toStdString()) / "d\377";
        std::filesystem::create_directory(odd);
        std::filesystem::current_path(odd);
        const shell::StartFiles there = shell::startFiles(shown, typed.data());
        std::filesystem::current_path(before.toStdString());
        std::filesystem::remove(odd);
        QCOMPARE(there.files, QStringList{shown[2]});
        QCOMPARE(there.refused, shown.first(2));
    }
#endif

    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        qunsetenv("XDG_ACTIVATION_TOKEN");
    }

    void nobodyIsThere() { QVERIFY(!FileInbox::pass(registry(), m_files, 1s)); }

    void givesTheFiles() {
        qputenv("XDG_ACTIVATION_TOKEN", "front-7");
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QVERIFY(inbox.take()); // still
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        for (int i = 1; i <= 2; ++i) {
            auto passed = passing();
            QVERIFY(isDone(passed));
            QVERIFY(passed.get());
            QCOMPARE(arrived.size(), i);
            QCOMPARE(arrived.last().at(0).toStringList(), m_files);
            QCOMPARE(arrived.last().at(1).toString(), QStringLiteral("front-7"));
        }
    }

    void onlyOneWindowGetsThem() {
        auto first = std::make_unique<FileInbox>(registry());
        FileInbox second(registry());
        QVERIFY(first->take());
        QVERIFY(!second.take());
        QSignalSpy arrived(&second, &FileInbox::arrived);
        first.reset();
        QVERIFY(second.take());
        auto passed = passing();
        QVERIFY(isDone(passed));
        QVERIFY(passed.get());
        QCOMPARE(arrived.size(), 1);
    }

    // The start that got no answer opens the files itself. The window must not do it as well.
    void aWindowThatHangs() {
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!FileInbox::pass(registry(), m_files, 300ms)); // no events meanwhile
        QVERIFY(timer.elapsed() < 5000);
        QTest::qWait(200);
        QCOMPARE(arrived.size(), 0);
    }

    void aWindowThatCloses() {
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        const auto record = registry().find(proto::ProjectPath::ofTheWindow()).value();
        QVERIFY(record);
        QLocalSocket other;
        other.connectToServer(registry().address(*record).value());
        QTRY_VERIFY(other.bytesAvailable() > 0); // welcomed, and has said nothing yet
        inbox.stop();
        QTRY_COMPARE(other.state(), QLocalSocket::UnconnectedState);
        QVERIFY(!FileInbox::pass(registry(), m_files, 1s));
        QCOMPARE(arrived.size(), 0);
        FileInbox next(registry());
        QVERIFY(next.take());
    }

    void nonsenseIsLeftAlone() {
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        const auto record = registry().find(proto::ProjectPath::ofTheWindow()).value();
        QVERIFY(record);
        QLocalSocket other;
        other.connectToServer(registry().address(*record).value());
        QVERIFY(other.waitForConnected(5000));
        other.write(QByteArray(100, '\xff'));
        QTRY_COMPARE(other.state(), QLocalSocket::UnconnectedState);
        QCOMPARE(arrived.size(), 0);
        auto passed = passing();
        QVERIFY(isDone(passed));
        QVERIFY(passed.get());
    }

    void theFolderIsRemoved() {
#ifndef Q_OS_UNIX
        QSKIP("Files in use cannot be removed here.");
#endif
        FileInbox inbox(registry());
        QVERIFY(inbox.take());
        QVERIFY(QDir(folder()).removeRecursively());
        QVERIFY(inbox.take());
        auto passed = passing();
        QVERIFY(isDone(passed));
        QVERIFY(passed.get());
    }

    void fromTheDesktop() {
        FileInbox inbox(registry());
        QSignalSpy arrived(&inbox, &FileInbox::arrived);
        QFileOpenEvent event(m_files.at(1));
        QCoreApplication::sendEvent(QCoreApplication::instance(), &event);
        QCOMPARE(arrived.size(), 1);
        QCOMPARE(arrived.at(0).at(0).toStringList(), QStringList{m_files.at(1)});
    }

    // Of programs started at the same moment one stays, and the others end well. The files do not
    // exist, so that no hosts are needed.
    void startedTogether() {
#ifndef Q_OS_LINUX
        QSKIP("Only here the program can be given a registry of its own.");
#endif
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char* name : {"XDG_RUNTIME_DIR", "XDG_CONFIG_HOME", "XDG_STATE_HOME"})
            environment.insert(QString::fromLatin1(name), m_dir->path());
        environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        std::vector<std::unique_ptr<QProcess>> programs;
        for (int i = 0; i < 4; ++i) {
            programs.push_back(std::make_unique<QProcess>());
            programs.back()->setProcessEnvironment(environment);
            programs.back()->start(QStringLiteral(HOBEL_WINDOW),
                                   {m_dir->filePath(QStringLiteral("none%1.hbl").arg(i))});
        }
        const auto running = [&] {
            return std::count_if(programs.begin(), programs.end(), [](const auto& program) {
                return program->state() != QProcess::NotRunning;
            });
        };
        const bool isOne = QTest::qWaitFor([&] { return running() == 1; }, 60000);
        QTest::qWait(500);
        const auto left = running();
        for (const auto& program : programs) {
            if (program->state() == QProcess::NotRunning) {
                QCOMPARE(program->exitStatus(), QProcess::NormalExit);
                QCOMPARE(program->exitCode(), 0);
            }
            program->kill();
            program->waitForFinished();
        }
        QVERIFY(isOne);
        QCOMPARE(left, 1);
    }
};

HOBEL_WIDGET_TEST_MAIN(FileInboxTest)
#include "tst_file_inbox.moc"
