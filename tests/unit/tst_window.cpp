// SPDX-License-Identifier: EUPL-1.2
// The window and its projects, with the real host program.
#include "proto/registry.h"
#include "shell/canvas.h"
#include "shell/main_window.h"
#include "shell/working_copy.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QAbstractButton>
#include <QAction>
#include <QCloseEvent>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QSignalSpy>
#include <QTabBar>
#include <QTest>
#include <QTimer>

#include <signal.h>

#include <memory>

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::doneAt;
using hobel::test::obj;
using hobel::test::Peer;
using hobel::test::str;
using hobel::test::textsOf;

namespace {

using State = ProjectClient::State;
using End = ProjectClient::End;

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
constexpr int kLong = 20000;

template <typename Condition> bool until(Condition condition) {
    return QTest::qWaitFor(condition, kLong);
}

QJsonObject rectangle(double x = 10) {
    return obj({{"on", str("l1")}, {"corner", QJsonArray{x, 10}}, {"size", QJsonArray{50, 30}}});
}

std::size_t objectsIn(const ProjectClient& client) {
    std::size_t n = 0;
    if (client.view())
        for (const auto& sheet : client.view()->sheets)
            for (const auto& layer : sheet.layers)
                n += layer.drawables.size();
    return n;
}

} // namespace

class WindowTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    static Hosts hosts(ClientTimes times = {}) {
        return {proto::Registry::open().value(), str(HOBEL_PROGRAM), times};
    }
    static std::unique_ptr<ProjectClient> client(const ProjectPath& path, Mode mode,
                                                 ClientTimes times = {}) {
        const Hosts h = hosts(times);
        auto made = std::make_unique<ProjectClient>(h.registry, path, mode, h.program, h.times);
        made->start();
        return made;
    }
    static std::unique_ptr<ProjectClient> ready(const ProjectPath& path, Mode mode,
                                                ClientTimes times = {}) {
        auto made = client(path, mode, times);
        if (!until([&] { return made->view() || made->state() == State::Ended; }) || !made->view())
            qFatal("No project: %ls", qUtf16Printable(made->error().message));
        return made;
    }
    // Blocks until it was carried out. Gives the code if it was refused.
    static QString run(ProjectClient& client, const char* name, const QJsonObject& args = {}) {
        std::optional<QString> code;
        client.command(str(name), args, [&](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            code = error ? error->code() : QString();
        });
        return until([&] { return code.has_value(); }) ? *code : str("no reply");
    }
    static qint64 pidOf(const QString& shared) {
        const auto path = ProjectPath::readUntitled(shared);
        const auto known =
            path ? *path : ProjectPath::of(shared, ProjectPath::For::Existing).value();
        return proto::Registry::open().value().find(known).value()->pid;
    }
    static std::unique_ptr<Peer> join(const ProjectPath& path, const QString& program = {}) {
        proto::HostFinder finder(proto::Registry::open().value(), path, proto::Role::Mcp,
                                 Mode::Open, program);
        std::unique_ptr<Peer> peer;
        connect(&finder, &proto::HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        finder.start();
        (void)until([&] { return peer != nullptr; });
        return peer;
    }
    // A saved project with one rectangle.
    void makeFile(const char* name) const {
        auto made = ready(ProjectPath::untitled(), Mode::New);
        QCOMPARE(run(*made, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*made, "project.save-as", obj({{"path", file(name)}})), QString());
        made->close({}, [](const auto&) { QFAIL("refused"); });
        QVERIFY(until([&] { return made->state() == State::Ended; }));
        QVERIFY(made->end() == End::Closed);
    }

    static bool shows(const MainWindow& window, int index) {
        return until([&] { return window.project(index)->client().view() != nullptr; });
    }
    static QAction* action(const MainWindow& window, const char* title) {
        for (QAction* a : window.findChildren<QAction*>())
            if (a->text().remove(u'&') == str(title))
                return a;
        qFatal("There is no %s", title);
    }
    static QMessageBox* question(const MainWindow& window) {
        QMessageBox* found = nullptr;
        (void)until([&] {
            const auto boxes = window.findChildren<QMessageBox*>();
            for (QMessageBox* box : boxes)
                if (box->isVisible())
                    found = box;
            return found != nullptr;
        });
        return found;
    }
    static bool press(QWidget* in, const char* title) {
        if (!in)
            return false;
        const auto buttons = in->findChildren<QAbstractButton*>();
        for (QAbstractButton* button : buttons)
            if (button->text().remove(u'&') == str(title)) {
                button->click();
                return true;
            }
        return false;
    }
    static bool chooseFile(const MainWindow& window, const QString& path) {
        QFileDialog* dialog = nullptr;
        (void)until([&] {
            dialog = window.findChild<QFileDialog*>();
            return dialog && dialog->isVisible();
        });
        if (!dialog)
            return false;
        dialog->selectFile(path);
        QMetaObject::invokeMethod(dialog, "accept");
        return until([&] { return !window.findChild<QFileDialog*>(); });
    }
    static bool draw(MainWindow& window, int index, double x = 10) {
        const std::size_t before = objectsIn(window.project(index)->client());
        // As a tool will do it later.
        auto& c = const_cast<ProjectClient&>(window.project(index)->client());
        return run(c, "draw.rectangle", rectangle(x)).isEmpty() &&
               until([&] { return objectsIn(c) == before + 1; });
    }

    static bool killHost(ProjectTab* tab) {
        const auto pid = static_cast<pid_t>(pidOf(tab->client().path()));
        return ::kill(pid, SIGKILL) == 0 &&
               until([&] { return tab->client().state() == State::Ended; }) && until([&] {
                   return tab->findChild<QLabel*>(str("message"))->text() ==
                          str("This project stopped working.");
               });
    }
    static const proto::Drawable* objectIn(const proto::ViewPtr& view, const char* id) {
        for (const auto& sheet : view->sheets)
            for (const auto& layer : sheet.layers)
                for (const auto& one : layer.drawables)
                    if (one->id == str(id))
                        return one.get();
        return nullptr;
    }
    // Its lower left corner, or nothing if it is not there.
    static std::optional<geom::Vec2> placeOf(const proto::ViewPtr& view, const char* id) {
        const proto::Drawable* one = objectIn(view, id);
        if (!one)
            return std::nullopt;
        geom::Bounds bounds;
        for (const geom::Contour& contour : one->contours)
            for (const geom::Segment& segment : contour.segments())
                bounds.include(segment.bounds());
        return bounds.min;
    }
    static bool isAt(const proto::ViewPtr& view, const char* id, geom::Vec2 place) {
        const auto is = placeOf(view, id);
        return is && std::hypot(is->x - place.x, is->y - place.y) < 1e-6;
    }

    // A window with one project and, on it, a second program and a hand with a mouse.
    struct Workshop {
        MainWindow window{hosts()};
        std::unique_ptr<Peer> agent;
        QStringList messages;

        explicit Workshop(int rectangles) {
            window.resize(1200, 800);
            window.show();
            window.newProject({600, 400});
            if (!shows(window, 0))
                qFatal("No project");
            for (int i = 0; i < rectangles; ++i) // v1 from (10, 10), v2 from (110, 10), ...
                if (!draw(window, 0, 10 + 100 * i))
                    qFatal("No rectangle");
            connect(window.project(0), &ProjectTab::said, &window,
                    [this](const QString& message) { messages << message; });
            agent = join(*ProjectPath::readUntitled(project().path()));
        }
        ProjectClient& project() { return const_cast<ProjectClient&>(window.project(0)->client()); }
        Canvas& canvas() { return window.project(0)->canvas(); }
        QPoint at(geom::Vec2 point) { return canvas().camera().toCanvas(point).toPoint(); }
        void press(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) {
            QTest::mousePress(&canvas(), Qt::LeftButton, keys, at(point));
        }
        void go(geom::Vec2 point) { QTest::mouseMove(&canvas(), at(point)); }
        void release(geom::Vec2 point) {
            QTest::mouseRelease(&canvas(), Qt::LeftButton, {}, at(point));
        }
        void click(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) {
            press(point, keys);
            release(point);
        }
        void key(Qt::Key which, Qt::KeyboardModifiers keys = {}) {
            QTest::keyClick(&canvas(), which, keys);
        }
        QStringList selected() {
            const IdSet& ids = canvas().selection();
            QStringList all(ids.begin(), ids.end());
            all.sort();
            return all;
        }
        // The host's.
        QStringList known() {
            return textsOf(agent->command("selection.get").value(str("value"))[str("ids")]);
        }
        // Once everything has been answered.
        bool settles() {
            const auto done = std::make_shared<bool>(false);
            project().command(str("project.info"), {}, [done](const auto&) { *done = true; });
            return until([&] {
                       agent->pump();
                       return *done;
                   }) &&
                   until([&] {
                       agent->pump();
                       return project().view()->revision == project().seen();
                   });
        }
    };

    // What the strip above the picture says, if it is there.
    static QString noteOf(const ProjectTab* tab) {
        const auto* strip = tab->findChild<QWidget*>(str("notes"));
        return strip->isHidden() ? QString() : strip->findChild<QLabel*>()->text();
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1"); // the slow host then works as the real one
    }

    // ---- One project

    void drawsAndSaves() {
        auto c = client(ProjectPath::untitled(), Mode::New);
        QVERIFY(c->state() == State::Finding);
        QVERIFY(until([&] { return c->view() != nullptr; }));
        QVERIFY(c->state() == State::Ready && c->isUntitled() && !c->hasUnsaved());
        QCOMPARE(objectsIn(*c), std::size_t(0));

        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(c->hasUnsaved());
        QVERIFY(until([&] { return objectsIn(*c) == 1; }));
        QCOMPARE(run(*c, "project.save"), str("no_path"));
        QCOMPARE(run(*c, "project.save-as", obj({{"path", file("a.hbl")}})), QString());
        QVERIFY(until([&] { return !c->isUntitled() && !c->hasUnsaved(); }));
        QCOMPARE(QFileInfo(c->shownPath()).fileName(), str("a.hbl"));

        // Many at once, in their order, without waiting.
        QStringList codes;
        const auto note = [&](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            codes << (error ? error->code() : str("ok"));
        };
        c->command(str("draw.rectangle"), rectangle(100), note);
        c->undo(note);
        c->undo(note);
        c->redo(note);
        c->undo(note);
        c->undo(note);
        QVERIFY(until([&] { return codes.size() == 6; }));
        QCOMPARE(codes, (QStringList{str("ok"), str("ok"), str("ok"), str("ok"), str("ok"),
                                     str("no_history")}));
        QVERIFY(until([&] { return objectsIn(*c) == 0; }));

        QStringList refused;
        c->close(
            {}, [&](const auto& outcome) { refused << std::get<proto::RpcError>(outcome).code(); });
        QVERIFY(c->state() == State::Closing);
        QVERIFY(until([&] { return !refused.isEmpty(); }));
        QCOMPARE(refused, QStringList{str("unsaved_changes")});
        QVERIFY(c->state() == State::Ready);
        c->close(obj({{"discard", true}}), [&](const auto&) { refused << str("again"); });
        QVERIFY(until([&] { return c->state() == State::Ended; }));
        QVERIFY(c->end() == End::Closed && refused.size() == 1);
    }

    // What someone else did meanwhile is never undone unseen.
    void undoesOnlyWhatWasSeen() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto c = ready(path, Mode::Open);
        QCOMPARE(run(*c, "draw.rectangle", rectangle(100)), QString());
        auto agent = join(path);
        QVERIFY(agent);
        QVERIFY(until([&] { return c->others().size() == 1; }));
        QCOMPARE(c->others().front().role, str("mcp"));
        QVERIFY(until([&] { return objectsIn(*c) == 2; }));

        // Blocks, so that this program reads nothing of what the window is told.
        const std::int64_t id = agent->sendCommand("draw.rectangle", rectangle(200));
        QVERIFY(agent->socket().waitForReadyRead(kLong));
        std::optional<proto::RpcError> error;
        bool isDone = false;
        c->undo([&](const ProjectClient::Outcome& outcome) {
            isDone = true;
            if (const auto* e = std::get_if<proto::RpcError>(&outcome))
                error = *e;
        });
        c->undo([](const auto&) { QFAIL("The second one was asked for just as blindly"); });
        QVERIFY(until([&] { return isDone; }));
        QVERIFY(error && error->code() == u"revision_conflict");
        QVERIFY(std::holds_alternative<QJsonObject>(agent->reply(id).outcome));
        QVERIFY(until([&] { return objectsIn(*c) == 3; }));
        isDone = false;
        error.reset();
        c->undo([&](const ProjectClient::Outcome& outcome) {
            isDone = std::holds_alternative<QJsonObject>(outcome);
        });
        QVERIFY(until([&] { return isDone && objectsIn(*c) == 2; }));
        agent.reset();
        QVERIFY(until([&] { return c->others().empty(); }));
    }

    void silentAndStopped() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        ClientTimes times;
        times.ping = std::chrono::milliseconds(50);
        times.silent = std::chrono::milliseconds(1000);
        auto c = ready(path, Mode::Open, times);
        const auto pid = static_cast<pid_t>(pidOf(path.shared()));
        QSignalSpy silence(c.get(), &ProjectClient::silentChanged);
        QTest::qWait(1500);
        QCOMPARE(silence.count(), 0);
        QCOMPARE(::kill(pid, SIGSTOP), 0);
        QVERIFY(until([&] { return c->isSilent(); }));
        c->waitLonger();
        QVERIFY(!c->isSilent());
        QVERIFY(until([&] { return c->isSilent(); }));
        QCOMPARE(::kill(pid, SIGCONT), 0);
        QVERIFY(until([&] { return !c->isSilent(); }));
        QVERIFY(c->canStop());
        QCOMPARE(::kill(pid, SIGSTOP), 0);
        QVERIFY(until([&] { return c->isSilent(); }));
        c->stop();
        QVERIFY(until([&] { return c->state() == State::Ended; }));
        QVERIFY(c->end() == End::Stopped);
        // The file is free again.
        c = ready(path, Mode::Open);
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

#ifdef Q_OS_LINUX
    // It does not matter which program started the host.
    void stopsTheHostOfAnother() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto agent = join(path, str(HOBEL_PROGRAM));
        QVERIFY(agent && agent->process);
        QVERIFY(!agent->command("project.open").contains(str("code")));
        auto c = ready(path, Mode::Open);
        QVERIFY(c->canStop());
        QCOMPARE(::kill(static_cast<pid_t>(agent->process->processId()), SIGSTOP), 0);
        c->stop();
        QVERIFY(until([&] { return c->state() == State::Ended; }));
        QVERIFY(c->end() == End::Stopped && !c->canStop());
        QVERIFY(until([&] { return agent->process->state() == QProcess::NotRunning; }));
        QCOMPARE(agent->process->exitStatus(), QProcess::CrashExit);
        c = ready(path, Mode::Open);
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }
#endif

    void cannotBeOpened() {
        QFile f(file("bad.hbl"));
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write("no project") > 0);
        f.close();
        MainWindow window(hosts());
        window.show();
        window.openProject(file("bad.hbl"));
        QCOMPARE(window.projectCount(), 1);
        ProjectTab* tab = window.project(0);
        QVERIFY(until([&] { return tab->client().state() == State::Ended; }));
        QVERIFY(tab->client().end() == End::Failed);
        QVERIFY(!tab->client().error().message.isEmpty());
        QVERIFY(until([&] {
            return tab->findChild<QLabel*>(str("details"))
                ->text()
                .contains(tab->client().error().message);
        }));
        QVERIFY(!action(window, "Save")->isEnabled());
        // It may be another file by now.
        makeFile("good.hbl");
        QVERIFY(QFile::remove(file("bad.hbl")) && QFile::rename(file("good.hbl"), file("bad.hbl")));
        QVERIFY(press(tab, "Try Again"));
        QVERIFY(shows(window, 0));
        QVERIFY(action(window, "Save")->isEnabled());
        tab->close();
        QVERIFY(until([&] { return window.projectCount() == 0; }));

        window.openProject(file("none.hbl"));
        QCOMPARE(window.projectCount(), 0);
        QVERIFY(press(question(window), "OK"));
    }

    // ---- Several

    // The condition of M3.
    void oneHostDies() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QCOMPARE(window.projectCount(), 2);
        QVERIFY(shows(window, 0) && shows(window, 1));
        QCOMPARE(window.currentProject(), window.project(1));
        window.openProject(file("a.hbl"));
        QCOMPARE(window.projectCount(), 2);
        QCOMPARE(window.currentProject(), window.project(0));
        QVERIFY(draw(window, 0) && draw(window, 1));
        QCOMPARE(window.project(0)->title(), str("a*"));

        const auto pid = static_cast<pid_t>(pidOf(window.project(0)->client().path()));
        QCOMPARE(::kill(pid, SIGKILL), 0);
        ProjectTab* dead = window.project(0);
        QVERIFY(until([&] { return dead->client().state() == State::Ended; }));
        QVERIFY(dead->client().end() == End::Crashed);
        QVERIFY(until([&] {
            return dead->findChild<QLabel*>(str("message"))->text() ==
                   str("This project stopped working.");
        }));
        QVERIFY(!action(window, "Undo")->isEnabled());

        // The other one goes on: drawing, undo and saving.
        QVERIFY(draw(window, 1, 100));
        window.findChild<QTabWidget*>()->setCurrentIndex(1);
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(window.project(1)->client()) == 2; }));
        action(window, "Save")->trigger();
        QVERIFY(until([&] { return window.project(1)->title() == u"b"; }));

        // And the first one comes back with what was not saved.
        QVERIFY(press(dead, "Reopen"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(dead->client()), std::size_t(2));
        QCOMPARE(dead->title(), str("a*"));
        QVERIFY(noteOf(dead).contains(str("are back")));
        window.findChild<QTabWidget*>()->setCurrentIndex(0);
        action(window, "Save")->trigger();
        QVERIFY(until([&] { return dead->title() == u"a"; }));
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // Neither a file nor a word from the person: only the journal has it.
    void neverSavedAndKilled() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0));
        ProjectTab* tab = window.project(0);
        // Before the first change there is no journal, and the same empty project comes again.
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(window, 0));
        QCOMPARE(tab->client().view()->sheets.front().size, (doc::Size{600, 400}));
        QCOMPARE(noteOf(tab), QString());

        QVERIFY(draw(window, 0) && draw(window, 0, 100));
        for (int round = 0; round < 2; ++round) {
            QVERIFY(killHost(tab));
            QVERIFY(press(tab, "Reopen"));
            QVERIFY(shows(window, 0));
            QCOMPARE(objectsIn(tab->client()), std::size_t(2));
            QCOMPARE(tab->title(), str("Untitled*"));
        }
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(tab->client()) == 1; }));
        action(window, "Save")->trigger();
        QVERIFY(chooseFile(window, file("saved.hbl")));
        QVERIFY(until([&] { return tab->title() == u"saved"; }));
        // Now it is found under its file, and nothing in it is unsaved.
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(window, 0));
        QCOMPARE(tab->title(), str("saved"));
        QCOMPARE(objectsIn(tab->client()), std::size_t(1));
        QCOMPARE(noteOf(tab), QString());
    }

    void namesWhatWasRunning() {
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && draw(window, 0));
        ProjectTab* tab = window.project(0);
        auto& c = const_cast<ProjectClient&>(tab->client());
        QSignalSpy progress(&c, &ProjectClient::progress);
        c.command(str("test.slow"), obj({{"ms", 60000}}), {});
        QVERIFY(until([&] { return !progress.isEmpty(); }));
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(window, 0));
        QVERIFY(noteOf(tab).contains(str("test.slow was running")));
        QCOMPARE(objectsIn(tab->client()), std::size_t(1));
    }

    // As after a crash of the window, or of the computer.
    void opensWhatACrashLeft_data() {
        QTest::addColumn<bool>("isDamaged");
        QTest::newRow("whole") << false;
        QTest::newRow("damaged") << true;
    }
    void opensWhatACrashLeft() {
        QFETCH(bool, isDamaged);
        makeFile("a.hbl");
        {
            MainWindow window(hosts());
            window.openProject(file("a.hbl"));
            QVERIFY(shows(window, 0) && draw(window, 0));
            QVERIFY(killHost(window.project(0)));
        }
        if (isDamaged) {
            const QDir folder(qEnvironmentVariable("XDG_STATE_HOME") + str("/hobelcam/recovery"));
            const auto journals = folder.entryList({str("*.journal")}, QDir::Files, QDir::Time);
            QVERIFY(!journals.isEmpty());
            QFile journal(folder.filePath(journals.front()));
            QVERIFY(journal.open(QIODevice::ReadWrite) && journal.seek(journal.size() / 2));
            char byte = 0;
            QVERIFY(journal.peek(&byte, 1) == 1);
            byte = char(byte ^ 1);
            QVERIFY(journal.write(&byte, 1) == 1);
        }
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        ProjectTab* tab = window.project(0);
        const auto* message = tab->findChild<QLabel*>(str("message"));
        QVERIFY(until([&] { return message->text().contains(str("before a crash")); }));
        QVERIFY(press(tab, "Recover"));
        if (isDamaged) {
            QVERIFY(until([&] { return message->text().contains(str("not be recovered")); }));
            QVERIFY(press(tab, "Open the Saved File"));
        }
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(tab->client()), std::size_t(isDamaged ? 1 : 2));
        QCOMPARE(tab->title(), isDamaged ? str("a") : str("a*"));
        if (isDamaged)
            return;
        // Given up, as the page said.
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(1));
    }

    void savesAs() {
        makeFile("old.hbl");
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0));
        QCOMPARE(window.project(0)->title(), str("Untitled"));
        QCOMPARE(window.project(0)->client().view()->sheets.front().size, (doc::Size{600, 400}));
        QVERIFY(draw(window, 0));
        // Not over a file before that was agreed.
        const auto old = [&] {
            QFile f(file("old.hbl"));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const QByteArray before = old();
        action(window, "Save")->trigger();
        QVERIFY(chooseFile(window, file("old.hbl")));
        QVERIFY(press(question(window), "Cancel"));
        QTest::qWait(50);
        QCOMPARE(old(), before);
        QVERIFY(window.project(0)->client().isUntitled());
        action(window, "Save")->trigger();
        QVERIFY(chooseFile(window, file("old.hbl")));
        QVERIFY(press(question(window), "Overwrite"));
        QVERIFY(until([&] { return window.project(0)->title() == u"old"; }));
        QVERIFY(old() != before);

        // Changed by another program.
        QVERIFY(draw(window, 0));
        QFile f(file("old.hbl"));
        QVERIFY(f.open(QIODevice::Append) && f.write("x") == 1);
        f.close();
        const QByteArray theirs = old();
        action(window, "Save")->trigger();
        QVERIFY(press(question(window), "Save As..."));
        QVERIFY(chooseFile(window, file("mine.hbl")));
        QVERIFY(until([&] { return window.project(0)->title() == u"mine"; }));
        QCOMPARE(old(), theirs);
        QVERIFY(QFile::exists(file("mine.hbl")));
    }

    void leavesOneAfterTheOther() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && shows(window, 1));
        QVERIFY(draw(window, 0) && draw(window, 1));
        window.close();
        QVERIFY(window.isVisible());
        QVERIFY(press(question(window), "Cancel"));
        QTest::qWait(50);
        QCOMPARE(window.projectCount(), 2);
        QVERIFY(window.project(0)->isReady() && window.project(1)->isReady());

        window.close();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 1; }));
        QVERIFY(press(question(window), "Save"));
        QVERIFY(chooseFile(window, file("last.hbl")));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
        QVERIFY(QFile::exists(file("last.hbl")));
    }

    // Others are named before they are thrown out.
    void closesForOthersToo() {
        makeFile("a.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto agent = join(ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value());
        QVERIFY(agent);
        QVERIFY(until([&] { return window.project(0)->client().others().size() == 1; }));
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("an agent")));
        QVERIFY(press(box, "Cancel"));
        QTest::qWait(50);
        QVERIFY(agent->isConnected() && window.project(0)->isReady());
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Close"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        QVERIFY(agent->isClosed());
    }

    void showsSheets() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0));
        auto* bar = window.project(0)->findChild<QTabBar*>();
        QVERIFY(bar && !bar->isVisible());
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        QCOMPARE(run(c, "sheet.duplicate", obj({{"id", str("s1")}})), QString());
        QVERIFY(until([&] { return bar->count() == 2 && bar->isVisible(); }));
        QCOMPARE(window.project(0)->canvas().sheet(), str("s1"));
        bar->setCurrentIndex(1);
        QCOMPARE(window.project(0)->canvas().sheet(), bar->tabData(1).toString());
        // Stays there when something changes, and moves when its sheet goes.
        QVERIFY(draw(window, 0));
        QCOMPARE(bar->currentIndex(), 1);
        action(window, "Undo")->trigger();
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return bar->count() == 1; }));
        QCOMPARE(window.project(0)->canvas().sheet(), str("s1"));
    }

    // ---- Selecting and moving

    void movesWithTheMouse() {
        Workshop shop(3);
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        shop.click({110, 25}, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        QCOMPARE(shop.known(), (QStringList{str("v1"), str("v2")}));

        // Shown before the host knows of it, and then as the host has it.
        shop.press({10, 25});
        shop.go({15, 50});
        shop.go({20, 75});
        shop.release({20, 75});
        const auto by = *placeOf(shop.canvas().view(), "v1") - geom::Vec2{10, 10};
        QVERIFY(std::hypot(by.x - 10, by.y - 50) < 2);
        QVERIFY(isAt(shop.canvas().view(), "v2", geom::Vec2{110, 10} + by));
        QVERIFY(isAt(shop.project().view(), "v1", {10, 10}));
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.project().view(), "v1", geom::Vec2{10, 10} + by));
        QVERIFY(isAt(shop.project().view(), "v2", geom::Vec2{110, 10} + by));
        QVERIFY(isAt(shop.project().view(), "v3", {210, 10}));
        QCOMPARE(shop.canvas().view(), shop.project().view());

        // One step to undo, and what the arrow keys do is sent before the undo.
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 10}));
        QVERIFY(isAt(shop.canvas().view(), "v2", {110, 10}));
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        action(shop.window, "Undo")->trigger();
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 10}));
        action(shop.window, "Redo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 11}));

        action(shop.window, "Delete")->trigger();
        QVERIFY(!placeOf(shop.canvas().view(), "v1") && !placeOf(shop.canvas().view(), "v2"));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QVERIFY(until([&] { return shop.selected().isEmpty(); }));
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        QCOMPARE(shop.selected().size(), 3);
        action(shop.window, "Select None")->trigger();
        QVERIFY(shop.selected().isEmpty());
        QCOMPARE(shop.messages, QStringList{});
    }

    // The reply comes before the view with the edit. Nothing jumps back in between.
    void staysWhereItWasPut() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        WorkingCopy copy(*c);
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(until([&] { return objectsIn(*c) == 1 && copy.view() == c->view(); }));
        int changes = 0;
        QStringList places;
        connect(&copy, &WorkingCopy::changed, c.get(), [&] {
            const auto place = placeOf(copy.view(), "v1");
            places << (place ? QString::number(place->x) : str("none"));
            ++changes;
        });
        for (int i = 1; i <= 3; ++i) {
            copy.move({str("v1")}, {5, 0});
            QVERIFY(until([&] { return isAt(c->view(), "v1", {10.0 + 5 * i, 10}); }));
            places.removeDuplicates();
            QCOMPARE(places, QStringList{QString::number(10 + 5 * i)});
            places.clear();
        }
        QVERIFY(changes >= 6); // at once, and with the view
        copy.remove({str("v1")});
        QVERIFY(until([&] { return objectsIn(*c) == 0; }));
        places.removeDuplicates();
        QCOMPARE(places, QStringList{str("none")});
    }

    void showsWhatAnotherSelects() {
        Workshop shop(3);
        QVERIFY(shop.agent->command("selection.set", obj({{"select", "v2 v3"}}))
                    .contains(str("value")));
        QVERIFY(until([&] { return shop.selected() == QStringList({str("v2"), str("v3")}); }));
        // Not under the hand of the person, but after it.
        shop.press({300, 300});
        shop.go({350, 350});
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "v1"}})).contains(str("value")));
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(shop.selected().size(), 2);
        shop.key(Qt::Key_Escape);
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v1")}; }));
        // The person's own comes after it, so it counts.
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "all"}})).contains(str("value")));
        shop.click({210, 25});
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(shop.selected(), QStringList{str("v3")});
        QCOMPARE(shop.known(), QStringList{str("v3")});
        // What someone deletes is no longer selected.
        QVERIFY(doneAt(shop.agent->command("arrange.delete", obj({{"objects", "v3"}}))) > 0);
        QVERIFY(until([&] { return shop.selected().isEmpty(); }));
    }

    // Test 1 of docs/protocol.md.
    void nobodyIsInTheWay() {
        Workshop shop(3);
        QCOMPARE(doneAt(shop.agent->command(
                     "draw.circle",
                     obj({{"on", "l1"}, {"centre", QJsonArray{300, 300}}, {"radius", 20}}))) > 0,
                 true);
        QVERIFY(until([&] { return objectsIn(shop.project()) == 4; }));
        int sent = 0;
        int refused = 0;
        std::deque<std::int64_t> waiting;
        QTimer busy;
        connect(&busy, &QTimer::timeout, &shop.window, [&] {
            shop.agent->pump();
            while (!waiting.empty() && shop.agent->replies.contains(waiting.front())) {
                refused += doneAt(Peer::content(shop.agent->replies.at(waiting.front()))) < 0;
                waiting.pop_front();
            }
            if (waiting.empty()) { // a connection may have one command at a time
                waiting.push_back(shop.agent->sendCommand(
                    "transform.move", obj({{"objects", "v4"}, {"by", QJsonArray{0.125, 0}}})));
                ++sent;
            }
        });
        busy.start(0);
        geom::Vec2 at{10, 10};
        for (int i = 0; i < 25; ++i) {
            const double step = i % 2 ? -20 : 20;
            const geom::Vec2 side{at.x, at.y + 15};
            shop.click(side);
            QCOMPARE(shop.selected(), QStringList{str("v1")});
            shop.press(side);
            shop.go(side + geom::Vec2{0, step / 2});
            shop.go(side + geom::Vec2{0, step});
            shop.release(side + geom::Vec2{0, step});
            // Again, before the view of the first has come.
            at = *placeOf(shop.canvas().view(), "v1");
            QVERIFY(!isAt(shop.project().view(), "v1", at));
            shop.key(Qt::Key_Right);
            at.x += 1;
            QVERIFY(isAt(shop.canvas().view(), "v1", at));
            shop.click({110, 25});
            QCOMPARE(shop.selected(), QStringList{str("v2")});
            shop.key(Qt::Key_Up);
            shop.key(Qt::Key_Down);
            QVERIFY(until([&] { return sent > 2 * i; })); // so that they are in between
        }
        busy.stop();
        while (!waiting.empty()) {
            refused += doneAt(Peer::content(shop.agent->reply(waiting.front()))) < 0;
            waiting.pop_front();
        }
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(refused, 0);
        const auto check = [&](const proto::ViewPtr& view) {
            return isAt(view, "v1", at) && isAt(view, "v2", {110, 10}) &&
                   isAt(view, "v3", {210, 10}) && isAt(view, "v4", {280 + 0.125 * sent, 280});
        };
        QVERIFY(check(shop.project().view()) && check(shop.canvas().view()));
        QCOMPARE(shop.known(), QStringList{str("v2")});
    }

    // Test 3 of docs/protocol.md.
    void refusesWhatAnotherChanged() {
        Workshop shop(4);
        const auto other = [&](const char* name, const QJsonObject& args) {
            return doneAt(shop.agent->command(name, args)) > 0;
        };
        const auto moved = [](const char* ids) {
            return obj({{"objects", ids}, {"by", QJsonArray{0, 100}}});
        };
        // Changed after the drag began, whether or not the window has heard of it since.
        for (const bool isKnown : {false, true}) {
            const geom::Vec2 was = *placeOf(shop.project().view(), "v1");
            const geom::Vec2 side = was + geom::Vec2{0, 15};
            shop.press(side);
            shop.go(side + geom::Vec2{10, 0});
            QVERIFY(other("transform.move", moved("v1")));
            const geom::Vec2 now = was + geom::Vec2{0, 100};
            if (isKnown)
                QVERIFY(until([&] { return isAt(shop.canvas().view(), "v1", now); }));
            shop.go(side + geom::Vec2{20, 0});
            shop.release(side + geom::Vec2{20, 0});
            QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
            QCOMPARE(
                shop.messages,
                QStringList{str("Another program changed this meanwhile: v1. Nothing was moved.")});
            shop.messages.clear();
            QVERIFY(shop.settles());
            QVERIFY(isAt(shop.canvas().view(), "v1", now) &&
                    isAt(shop.project().view(), "v1", now));
            // Now that it has been seen, it works.
            shop.key(Qt::Key_Right);
            QVERIFY(shop.settles());
            QCOMPARE(shop.messages, QStringList{});
            QVERIFY(isAt(shop.project().view(), "v1", now + geom::Vec2{1, 0}));
        }

        // Also if the window itself moved it after the other did.
        shop.click({110, 25});
        shop.press({110, 25});
        shop.go({120, 25});
        QVERIFY(other("transform.move", moved("v2")));
        QCOMPARE(run(shop.project(), "transform.move", moved("v2")), QString());
        shop.go({130, 25});
        shop.release({130, 25});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.takeFirst(),
                 str("Another program changed this meanwhile: v2. Nothing was moved."));
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v2", {110, 210}));

        // Deleted, while an arrow key is held.
        shop.click({210, 25});
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        QVERIFY(other("arrange.delete", obj({{"objects", "v3"}})));
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.takeFirst(),
                 str("Another program changed this meanwhile: v3. Nothing was moved."));
        QVERIFY(shop.settles());
        QVERIFY(!placeOf(shop.canvas().view(), "v3"));

        // A group. No command changes a member of one yet, so the group itself goes.
        QVERIFY(draw(shop.window, 0, 410));
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v4 v5"}})), QString());
        QVERIFY(shop.settles());
        QVERIFY(!placeOf(shop.project().view(), "v4"));
        shop.press({310, 25});
        QCOMPARE(shop.selected().size(), 1);
        const QByteArray group = shop.selected().constFirst().toLatin1();
        QVERIFY(group != "v4" && isAt(shop.project().view(), group.constData(), {310, 10}));
        shop.go({310, 45});
        QVERIFY(other("arrange.ungroup", obj({{"objects", str(group.constData())}})));
        shop.go({310, 65});
        shop.release({310, 65});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages[0].endsWith(str("Nothing was moved.")));
        QVERIFY(shop.settles());
        QVERIFY(!placeOf(shop.canvas().view(), group.constData()));
        QVERIFY(isAt(shop.canvas().view(), "v4", {310, 10}));
    }

    // More than an edit may name.
    void movesVeryMany() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "transform.array",
                     obj({{"objects", "v1"},
                          {"kind", "grid"},
                          {"columns", 40},
                          {"rows", 40},
                          {"spacing", QJsonArray{2, 2}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1600; }));
        action(shop.window, "Select All")->trigger();
        shop.key(Qt::Key_Up);
        shop.key(Qt::Key_Up);
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 12}));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QVERIFY(isAt(shop.project().view(), "v1", {10, 12}));
        QVERIFY(isAt(shop.project().view(), "v1600", *placeOf(shop.canvas().view(), "v1600")));
        QCOMPARE(shop.known().size(), 1024); // a page

        // Someone else selects something first. Then the edit would be about other objects.
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "v1"}})).contains(str("value")));
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.takeFirst(),
                 str("Another program changed the selection meanwhile. Nothing was moved."));
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 12}));
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v1")}; }));

        // On the way back it takes more than a page to read.
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "all"}})).contains(str("value")));
        QVERIFY(until([&] { return shop.selected().size() == 1600; }));
        shop.key(Qt::Key_Delete);
        action(shop.window, "Delete")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QCOMPARE(shop.messages, QStringList{});
    }
};

HOBEL_WIDGET_TEST_MAIN(WindowTest)
#include "tst_window.moc"
