// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks of what the window does with unsaved work: closing while a project comes back,
// a host that dies at any write of a save, undo and redo across a save and a crash, and files
// that cannot be written.
#include "proto/registry.h"
#include "shell/main_window.h"
#include "shell/project_client.h"
#include "shell/project_tab.h"
#include "support/links.h"
#include "support/peer.h"
#include "support/process_control.h"
#include "support/widget_test_main.h"

#include <QAbstractButton>
#include <QAction>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::canCloseFolders;
using hobel::test::canMakeLinks;
using hobel::test::letWriteInto;
using hobel::test::makeLink;
using hobel::test::obj;
using hobel::test::Process;
using hobel::test::str;

namespace {

using State = ProjectClient::State;

template <typename Condition> bool until(Condition condition, int ms = 20000) {
    return QTest::qWaitFor(condition, ms);
}

QJsonObject rectangle(double x) {
    return obj({{"on", str("l1")}, {"corner", QJsonArray{x, 10}}, {"size", QJsonArray{50, 30}}});
}

int objectsIn(const ProjectClient& client) {
    int n = 0;
    if (client.view())
        for (const auto& sheet : client.view()->sheets)
            for (const auto& layer : sheet.layers)
                n += int(layer.drawables.size());
    return n;
}

} // namespace

class WindowSavingReview : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    static Hosts hosts(const char* program = HOBEL_PROGRAM) {
        return {
            proto::Registry::open().value(), str(program), {.find = hobel::test::patientTimes()}};
    }
    static ProjectClient& clientOf(const ProjectTab* tab) {
        return const_cast<ProjectClient&>(tab->client());
    }
    static bool isShown(const ProjectTab* tab) {
        return tab->client().state() == State::Ready && tab->client().view() != nullptr;
    }
    static bool shows(const ProjectTab* tab) {
        return until([&] { return isShown(tab); });
    }
    // The code if it was refused, "gone" if the host died.
    static QString run(ProjectClient& client, const char* name, const QJsonObject& args) {
        std::optional<QString> code;
        client.command(str(name), args, [&code](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            code = error ? error->code() : QString();
        });
        (void)until([&] { return code.has_value() || client.state() == State::Ended; });
        return code.value_or(str("gone"));
    }
    static bool draw(const ProjectTab* tab, double x) {
        const int before = objectsIn(tab->client());
        return run(clientOf(tab), "draw.rectangle", rectangle(x)).isEmpty() &&
               until([&] { return objectsIn(tab->client()) == before + 1; });
    }
    static QAction* action(const MainWindow& window, const char* title) {
        for (QAction* a : window.findChildren<QAction*>())
            if (a->text().section(u'\t', 0, 0).remove(u'&') == str(title))
                return a;
        qFatal("There is no %s", title);
    }
    static bool press(QWidget* in, const char* title) {
        for (QAbstractButton* button : in->findChildren<QAbstractButton*>())
            if (button->text().remove(u'&') == str(title)) {
                button->click();
                return true;
            }
        return false;
    }
    static QMessageBox* questionNow(const MainWindow& window) {
        for (QMessageBox* box : window.findChildren<QMessageBox*>())
            if (box->isVisible())
                return box;
        return nullptr;
    }
    static QMessageBox* question(const MainWindow& window) {
        (void)until([&] { return questionNow(window) != nullptr; });
        return questionNow(window);
    }
    static bool chooseFile(const MainWindow& window, const QString& path) {
        QFileDialog* dialog = nullptr;
        (void)until([&] {
            dialog = window.findChild<QFileDialog*>();
            return dialog && dialog->isVisible();
        });
        if (!dialog)
            return false;
        if (QWidget* name = dialog->focusWidget())
            name->clearFocus();
        dialog->selectFile(path);
        QMetaObject::invokeMethod(dialog, "accept");
        return until([&] { return !window.findChild<QFileDialog*>(); });
    }
    static bool killHost(const ProjectTab* tab) {
        const QString shared = tab->client().path();
        const auto untitled = ProjectPath::readUntitled(shared);
        const auto path =
            untitled ? *untitled : ProjectPath::of(shared, ProjectPath::For::Existing).value();
        const Process host(proto::Registry::open().value().find(path).value()->pid);
        return host.kill() &&
               until([&] { return messageOf(tab) == u"This project stopped working."; });
    }
    // Shows the project, or says why not. That a host has ended is known before the tab has heard
    // of it, and the tab may then start another one by itself.
    static bool hasSettled(const ProjectTab* tab) {
        if (isShown(tab))
            return true;
        if (tab->client().state() != State::Ended)
            return false;
        const auto buttons = tab->findChildren<QAbstractButton*>();
        return std::ranges::any_of(buttons, [](const QAbstractButton* button) {
            return button->isVisible() && button->text().remove(u'&') == u"Close";
        });
    }
    static QString messageOf(const ProjectTab* tab) {
        return tab->findChild<QLabel*>(str("message"))->text();
    }
    static QByteArray contentOf(const QString& path) {
        QFile f(path);
        return f.open(QFile::ReadOnly) ? f.readAll() : QByteArray();
    }
    // What is in the project, opened anew by a client without a window. -1 if it does not open,
    // with the reason in `why`.
    static int objectsAt(const QString& path, Mode mode, QString* why = nullptr) {
        const auto known = ProjectPath::of(path, ProjectPath::For::Existing);
        if (!known)
            return -1;
        ProjectClient client(proto::Registry::open().value(), known.value(), mode,
                             str(HOBEL_PROGRAM),
                             shell::ClientTimes{.find = hobel::test::patientTimes()});
        client.start();
        (void)until([&] { return client.view() || client.state() == State::Ended; });
        if (!client.view()) {
            if (why)
                *why = client.error().code;
            return -1;
        }
        const int found = objectsIn(client);
        (void)killProject(known.value());
        (void)until([&] { return client.state() == State::Ended; });
        return found;
    }
    static bool killProject(const ProjectPath& path) {
        const auto entry = proto::Registry::open().value().find(path);
        return entry && entry.value() && Process(entry.value()->pid).kill();
    }
    static std::pair<int, QString> hobel(const QStringList& args) {
        QProcess process;
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.setStandardInputFile(QProcess::nullDevice());
        process.start(str(HOBEL_PROGRAM), args);
        (void)process.waitForFinished(60000);
        return {process.exitCode(), QString::fromUtf8(process.readAll())};
    }
    // A saved file with one rectangle.
    void makeFile(const char* name) const {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window.project(0)) && draw(window.project(0), 10));
        QCOMPARE(run(clientOf(window.project(0)), "project.save-as", obj({{"path", file(name)}})),
                 QString());
        window.project(0)->close();
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

private slots:
    void init() { m_dir = std::make_unique<QTemporaryDir>(); }

    // The person closes the project, or presses Cancel, while it still comes back, and the host was
    // faster than the window has noticed. The changes may not vanish without a question.
    void closedWhileComingBack_data() {
        QTest::addColumn<int>("late"); // ms in which the window is busy with something else
        QTest::newRow("at once") << 0;
        QTest::newRow("host was faster") << 1500;
    }
    void closedWhileComingBack() {
        QFETCH(const int, late);
        makeFile("a.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        ProjectTab* tab = window.project(0);
        QVERIFY(shows(tab) && draw(tab, 100) && draw(tab, 200));
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        bool wasLoading = false;
        QVERIFY(until([&] { return tab->client().state() != State::Finding; }));
        if (late > 0 && tab->client().state() == State::Loading) {
            // Sends the order to load. On Windows writing does so by itself, and this would take in
            // the answer as well.
#ifndef Q_OS_WIN
            QCoreApplication::processEvents(QEventLoop::ExcludeSocketNotifiers);
#endif
            wasLoading = tab->client().state() == State::Loading;
            QThread::msleep(static_cast<unsigned long>(late));
        } else {
            wasLoading = tab->client().state() == State::Loading;
        }
        tab->close();
        QVERIFY(wasLoading);
        QMessageBox* box = nullptr;
        QVERIFY(until([&] {
            box = questionNow(window);
            return box || window.projectCount() == 0;
        }));
        qInfo("%s", box ? qPrintable(box->text()) : "closed without a question");
        if (box) {
            QVERIFY(press(box, "Cancel"));
            QVERIFY(until([&] { return isShown(tab); }));
            QCOMPARE(objectsIn(tab->client()), 3);
            return;
        }
        QString why;
        const int found = objectsAt(file("a.hbl"), Mode::Recover, &why);
        QVERIFY2(found == 3, qPrintable(str("no question, and then %1 %2").arg(found).arg(why)));
    }

    // An agent changed the project and leaves just as the window opens it. What it did is not
    // saved, and pressing Cancel may not throw it away either.
    void closedWhileOpeningChangedProject() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        proto::HostFinder finder(proto::Registry::open().value(), path, proto::Role::Mcp,
                                 Mode::Open, str(HOBEL_PROGRAM));
        std::unique_ptr<test::Peer> agent;
        connect(&finder, &proto::HostFinder::found, &finder,
                [&] { agent = std::make_unique<test::Peer>(finder.take()); });
        finder.start();
        QVERIFY(until([&] { return agent != nullptr; }));
        QVERIFY(agent->command("project.open").contains(str("value")));
        // Many of them, so that the window does not get all of it at once.
        QVERIFY(agent
                    ->command("transform.array", obj({{"objects", str("all")},
                                                      {"kind", str("grid")},
                                                      {"columns", 100},
                                                      {"rows", 100},
                                                      {"spacing", QJsonArray{3, 3}}}))
                    .contains(str("value")));

        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        ProjectTab* tab = window.project(0);
        while (tab->client().state() == State::Finding) // one event at a time, to stop in between
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
        QCOMPARE(tab->client().state(), State::Ready);
        QCOMPARE(objectsIn(tab->client()), 0); // the window has not seen the changes yet
        QVERIFY(agent->next("session.detached")); // the window answers for the project now
        agent->socket().abort();
        QThread::msleep(300); // for the host to notice
        tab->close();
        QMessageBox* box = nullptr;
        QVERIFY(until([&] {
            box = questionNow(window);
            return box || window.projectCount() == 0;
        }));
        QVERIFY2(box, "closed without a question");
        QVERIFY(press(box, "Cancel"));
        QVERIFY(until([&] { return isShown(tab); }));
        QCOMPARE(objectsIn(tab->client()), 10000);
        tab->close();
        box = question(window);
        QVERIFY(box && press(box, "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // The same with nothing in the way of the window, at many moments. Only with
    // HOBEL_REVIEW_ROUNDS, as it depends on the machine what it meets.
    void closedAtAnyMomentWhileComingBack() {
        const int rounds = qEnvironmentVariableIntValue("HOBEL_REVIEW_ROUNDS");
        if (rounds <= 0)
            QSKIP("HOBEL_REVIEW_ROUNDS is not set.");
        const int shapes = std::max(1, qEnvironmentVariableIntValue("HOBEL_REVIEW_SHAPES"));
        int asked = 0;
        int kept = 0;
        int lost = 0;
        int late = 0;
        for (int round = 0; round < rounds; ++round) {
            m_dir = std::make_unique<QTemporaryDir>();
            makeFile("a.hbl");
            MainWindow window(hosts());
            window.show();
            window.openProject(file("a.hbl"));
            ProjectTab* tab = window.project(0);
            QVERIFY(shows(tab));
            for (int i = 0; i < shapes; ++i)
                QVERIFY(draw(tab, 100 + 60 * i));
            QVERIFY(killHost(tab) && press(tab, "Reopen"));
            QVERIFY(until([&] { return tab->client().state() != State::Finding; }));
            QElapsedTimer timer;
            timer.start();
            while (timer.nsecsElapsed() < qint64(round) * 100000 && // 0.1 ms more each time
                   tab->client().state() == State::Loading)
                QCoreApplication::processEvents();
            if (tab->client().state() != State::Loading) {
                ++late;
                QVERIFY(shows(tab) && killHost(tab));
                continue;
            }
            tab->close();
            QVERIFY(until([&] { return questionNow(window) || window.projectCount() == 0; }));
            if (questionNow(window)) {
                ++asked;
                QVERIFY(press(questionNow(window), "Cancel"));
                QVERIFY(shows(tab) && killHost(tab));
            } else if (objectsAt(file("a.hbl"), Mode::Recover) == 1 + shapes) {
                ++kept;
            } else {
                ++lost;
            }
        }
        qInfo("%d asked, %d kept, %d lost, %d were back before", asked, kept, lost, late);
        QCOMPARE(lost, 0);
    }

    // The host dies before or half way through each change of a file, in the first save, a save and
    // a save under another name. After Reopen the tab shows what it showed before.
    void hostDiesInASave_data() {
        QTest::addColumn<int>("kind");
        QTest::newRow("first save") << 0;
        QTest::newRow("save") << 1;
        QTest::newRow("save as") << 2;
    }
    void hostDiesInASave() {
#ifndef HOBEL_DYING_HOST
        QSKIP("Only on Linux.");
#else
        QFETCH(const int, kind);
        const auto clean = qScopeGuard([] {
            for (const char* name :
                 {"HOBEL_DIE_AT", "HOBEL_DIE_HALF", "HOBEL_DIE_LOG", "HOBEL_TEST_FILES"})
                qunsetenv(name);
        });
        qputenv("HOBEL_TEST_FILES", "1");
        QStringList wrong;
        int deaths = 0;
        // The first round dies nowhere and finds the calls of the save. How many come before and
        // in it varies a little with the time, as the journal is flushed by a timer.
        constexpr int kSpare = 4;
        int first = 0;
        int last = 0;
        for (int point = 0; point <= last; point = std::max(point + 1, first)) {
            for (const bool isHalf : {false, true}) {
                m_dir = std::make_unique<QTemporaryDir>();
                qunsetenv("HOBEL_DIE_AT");
                if (kind != 0)
                    makeFile("a.hbl");
                if (QTest::currentTestFailed())
                    return;
                MainWindow window(hosts(HOBEL_DYING_HOST));
                window.show();
                qputenv("HOBEL_DIE_AT", QByteArray::number(point));
                if (isHalf)
                    qputenv("HOBEL_DIE_HALF", "1");
                else
                    qunsetenv("HOBEL_DIE_HALF");
                const QString log = file("calls");
                const auto calls = [&log] { return int(contentOf(log).count('\n')); };
                if (point == 0)
                    qputenv("HOBEL_DIE_LOG", QFile::encodeName(log));
                else
                    qunsetenv("HOBEL_DIE_LOG");
                if (kind == 0)
                    window.newProject({600, 400});
                else
                    window.openProject(file("a.hbl"));
                ProjectTab* tab = window.project(0);
                (void)until([&] { return isShown(tab) || tab->client().state() == State::Ended; });
                const bool isDrawn = isShown(tab) && draw(tab, 100) && draw(tab, 200);
                const int shown = objectsIn(tab->client());
                qunsetenv("HOBEL_DIE_AT");
                if (point == 0)
                    first = calls() + 1 - kSpare;
                if (!isDrawn) // it died before the save
                    continue;
                const QString code =
                    kind == 1
                        ? run(clientOf(tab), "project.save", obj({{"path", file("a.hbl")}}))
                        : run(clientOf(tab), "project.save-as", obj({{"path", file("b.hbl")}}));
                if (code != u"gone") {
                    if (point == 0)
                        last = calls() + kSpare;
                    (void)killHost(tab);
                    continue;
                }
                ++deaths;
                const QString where = str("%1%2: ").arg(point).arg(str(isHalf ? " half" : ""));
                if (!until([&] { return messageOf(tab) == u"This project stopped working."; }) ||
                    !press(tab, "Reopen")) {
                    wrong << where + str("no Reopen: ") + messageOf(tab);
                    continue;
                }
                (void)until([&] { return hasSettled(tab); });
                const int back = objectsIn(tab->client());
                if (back != shown) {
                    int there = -1;
                    if (QFile::exists(file("b.hbl"))) {
                        there = objectsAt(file("b.hbl"), Mode::Open);
                        if (there < 0)
                            there = objectsAt(file("b.hbl"), Mode::Recover);
                    }
                    wrong << where + str("%1 shapes of %2 in %3, and %4 in the new file")
                                         .arg(back)
                                         .arg(shown)
                                         .arg(tab->title())
                                         .arg(there);
                }
                if (isShown(tab))
                    (void)killHost(tab);
            }
        }
        qInfo("%d deaths in the save", deaths);
        QVERIFY(deaths > 5);
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
#endif
    }

    // An undo after the save is a change of its own, and a crash forgets neither it nor the redo.
    void undoneAfterASave() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        ProjectTab* tab = window.project(0);
        QVERIFY(shows(tab) && draw(tab, 10) && draw(tab, 100));
        action(window, "Save")->trigger();
        QVERIFY(chooseFile(window, file("a.hbl")));
        QVERIFY(until([&] { return tab->title() == u"a"; }));
        const QByteArray saved = contentOf(file("a.hbl"));
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(tab->client()) == 1 && tab->title() == u"a*"; }));

        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(tab));
        QCOMPARE(objectsIn(tab->client()), 1);
        QCOMPARE(tab->title(), str("a*"));
        QCOMPARE(contentOf(file("a.hbl")), saved);
        action(window, "Redo")->trigger();
        QVERIFY(until([&] { return objectsIn(tab->client()) == 2; }));
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(tab->client()) == 1; }));
        action(window, "Save")->trigger();
        QVERIFY(until([&] { return tab->title() == u"a"; }));
        QVERIFY(killHost(tab));
        QCOMPARE(objectsAt(file("a.hbl"), Mode::Open), 1);
    }

    // Closing with "Save" while the file cannot be written: the project stays with its changes, the
    // file as it was, and nothing is left beside it.
    void closedWithASaveThatFails_data() {
        QTest::addColumn<int>("what");
        QTest::newRow("folder only for reading") << 0;
        QTest::newRow("folder is gone") << 1;
        QTest::newRow("changed by another program") << 2;
        QTest::newRow("replaced by a link") << 3;
    }
    void closedWithASaveThatFails() {
        QFETCH(const int, what);
        if (what == 0 && !canCloseFolders())
            QSKIP("Root may write everywhere.");
        QVERIFY(QDir(m_dir->path()).mkdir(str("in")));
        makeFile("in/a.hbl");
        const QString path = file("in/a.hbl");
        const QString folder = file("in");
        MainWindow window(hosts());
        window.show();
        window.openProject(path);
        ProjectTab* tab = window.project(0);
        QVERIFY(shows(tab) && draw(tab, 100));
        QByteArray before = contentOf(path);
        const auto open = qScopeGuard([&] { (void)letWriteInto(folder, true); });
        if (what == 0)
            QVERIFY(letWriteInto(folder, false));
        if (what == 1)
            QVERIFY(QDir().rename(folder, file("elsewhere")));
        if (what == 2) {
            QFile other(path);
            QVERIFY(other.open(QFile::WriteOnly) && other.write("not mine") == 8);
            before = "not mine";
        }
        if (what == 3 && !canMakeLinks())
            QSKIP("This user may not make links.");
        if (what == 3)
            QVERIFY(QFile::rename(path, file("real.hbl")) && makeLink(file("real.hbl"), path));
        window.close();
        // The next box may well stand where this one stood in memory.
        const QPointer<QMessageBox> box = question(window);
        QVERIFY(box && press(box, "Save"));
        // Another question or a message, and in the end the project is still there.
        QVERIFY(until([&] { return questionNow(window) && questionNow(window) != box; }));
        qInfo() << questionNow(window)->text() << questionNow(window)->informativeText();
        for (int i = 0; i < 3 && questionNow(window); ++i) {
            QMessageBox* next = questionNow(window);
            QVERIFY(press(next, "Cancel") || press(next, "OK") || press(next, "Close"));
            QTest::qWait(200);
        }
        QVERIFY(window.isVisible());
        QCOMPARE(window.projectCount(), 1);
        QVERIFY(isShown(tab));
        QCOMPARE(objectsIn(tab->client()), 2);
        QCOMPARE(tab->title(), str("a*"));
        if (what == 1) {
            QVERIFY(!QFileInfo::exists(folder));
            QVERIFY(QDir().rename(file("elsewhere"), folder));
        }
        QCOMPARE(contentOf(path), before);
        QCOMPARE(QDir(folder).entryList(QDir::Files | QDir::Hidden), QStringList{str("a.hbl")});
        if (what == 3) // the helper below looks for the host under the name of the file
            QVERIFY(QFile::remove(path) && QFile::rename(file("real.hbl"), path));
        // And a crash after all this still gives the changes back.
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(tab));
        QCOMPARE(objectsIn(tab->client()), 2);
    }

    // `hobel project recover` saves at once. If that fails, the changes stay where they were.
    void recoveredByCommandButNotSaved_data() {
        QTest::addColumn<bool>("state"); // which folder is only for reading
        QTest::newRow("folder of the file") << false;
        QTest::newRow("folder of the changes") << true;
    }
    void recoveredByCommandButNotSaved() {
        QFETCH(const bool, state);
        if (!canCloseFolders())
            QSKIP("Root may write everywhere.");
        QVERIFY(QDir(m_dir->path()).mkdir(str("in")));
        makeFile("in/a.hbl");
        const QString path = file("in/a.hbl");
        {
            MainWindow window(hosts());
            window.show();
            window.openProject(path);
            QVERIFY(shows(window.project(0)) && draw(window.project(0), 100));
            QVERIFY(killHost(window.project(0)));
        }
        const QByteArray before = contentOf(path);
        const QString folder =
            state ? qEnvironmentVariable("XDG_STATE_HOME") + str("/hobelcam/recovery") : file("in");
        QVERIFY2(QFileInfo(folder).isDir(), qPrintable(folder));
        const auto open = qScopeGuard([&] { (void)letWriteInto(folder, true); });
        QVERIFY(letWriteInto(folder, false));
        const auto [code, said] = hobel({str("project"), str("recover"), path});
        qInfo() << code << said;
        QVERIFY(letWriteInto(folder, true));
        if (code != 0) {
            QCOMPARE(contentOf(path), before);
            QCOMPARE(objectsAt(path, Mode::Recover), 2);
        } else {
            QCOMPARE(objectsAt(path, Mode::Open), 2);
        }
    }
};

HOBEL_WIDGET_TEST_MAIN(WindowSavingReview)
#include "review_window_saving.moc"
