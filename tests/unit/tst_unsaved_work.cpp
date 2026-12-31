// SPDX-License-Identifier: EUPL-1.2
// Unsaved work goes only if the person has said so. Every moment at which the state of a project
// changes, by everything that can end it there, and each a little earlier and later. None of
// these tests ever answers "Don't Save", so all the work has to be somewhere at the end: in the
// window, in a file, or in what can be recovered.
#include "proto/registry.h"
#include "shell/main_window.h"
#include "shell/project_client.h"
#include "shell/project_tab.h"
#include "support/peer.h"
#include "support/process_control.h"
#include "support/waiting.h"
#include "support/widget_test_main.h"

#include <QAbstractButton>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#ifndef Q_OS_WIN
#include <sys/socket.h>
#include <sys/un.h>
#endif

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::obj;
using hobel::test::Process;
using hobel::test::str;

namespace {

using State = ProjectClient::State;

enum class Moment {
    Opening,
    Recovering,
    RecoveryOffered, // the file is opened, and there are changes from before a crash
    Working,
    FirstSave,
    Save,
    SaveAs,
    AskingWhere, // the dialog of a save-as is open
    AskingHow,   // the file has changed, and the question about it is open
    AskingBoth,  // and that of an export behind it
    Reopening,   // after a crash
    Closing,
    AskingToClose, // the question whether to save is open
    SavingToClose, // "Save" was the answer
    NamingToClose, // and the dialog that asks where, as the project has no file yet
    Quitting       // with a second project
};
enum class Act {
    Close,
    Cancel, // whatever shows such a button
    Quit,
    KillHost,
    CloseAndKill, // the host dies of it, or just before it could answer
    KillProgram
};
enum class Answer { Cancel, Save };

// In place of a delay. Loading takes a few milliseconds, which no delay is sure to hit. The host is
// still at it, or has the project already while the window does not know.
constexpr int kWhileLoading = -1;
constexpr int kLoadedUnheard = -2;

template <typename Condition> bool until(Condition condition, int ms = 20000) {
    return hobel::test::waitUntil(condition, ms);
}

int objectsIn(const ProjectClient& client) {
    int n = 0;
    if (client.view())
        for (const auto& sheet : client.view()->sheets)
            for (const auto& layer : sheet.layers)
                n += int(layer.drawables.size());
    return n;
}

bool isShown(const ProjectTab* tab) {
    return tab->client().state() == State::Ready && tab->client().view() != nullptr;
}

ProjectClient& clientOf(const ProjectTab* tab) {
    return const_cast<ProjectClient&>(tab->client());
}

QAbstractButton* buttonOf(const QWidget* in, const char* title) {
    for (QAbstractButton* button : in->findChildren<QAbstractButton*>())
        if (button->isVisible() && button->text().remove(u'&') == str(title))
            return button;
    return nullptr;
}

QMessageBox* questionIn(const MainWindow& window) {
    for (QMessageBox* box : window.findChildren<QMessageBox*>())
        if (box->isVisible())
            return box;
    return nullptr;
}

QFileDialog* dialogIn(const MainWindow& window) {
    for (QFileDialog* dialog : window.findChildren<QFileDialog*>())
        if (dialog->isVisible())
            return dialog;
    return nullptr;
}

std::optional<ProjectPath> pathOf(const QString& shared) {
    if (const auto untitled = ProjectPath::readUntitled(shared))
        return *untitled;
    const auto path = ProjectPath::of(shared, ProjectPath::For::Existing);
    return path ? std::optional(path.value()) : std::nullopt;
}

qint64 hostOf(const QString& shared) {
    const auto path = pathOf(shared);
    if (!path)
        return 0;
    const auto entry = proto::Registry::open().value().find(*path);
    return entry && entry.value() ? entry.value()->pid : 0;
}

// All that a host sees of a program that was killed. Destroying the window is something else:
// QProcess kills what it has started, and then the host does not get to end by itself.
#ifdef Q_OS_WIN
void endConnections() {
    // Pipes that another program serves. Those of QProcess are served by this one.
    const auto isOfAHost = [](HANDLE handle) {
        for (const DWORD standard : {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE})
            if (handle == ::GetStdHandle(standard))
                return false;
        ULONG server = 0;
        return ::GetNamedPipeServerProcessId(handle, &server) != 0 &&
               server != ::GetCurrentProcessId();
    };
    for (std::uintptr_t each = 4; each < 0x10000; each += 4) {
        const HANDLE handle = reinterpret_cast<HANDLE>(each);
        DWORD kind = 0;
        if (::GetFileType(handle) != FILE_TYPE_PIPE ||
            !::GetNamedPipeInfo(handle, &kind, nullptr, nullptr, nullptr) ||
            (kind & PIPE_SERVER_END) || !isOfAHost(handle))
            continue;
        ::CloseHandle(handle);
        // Qt closes it again later. Something harmless takes its number until then.
        std::vector<HANDLE> others;
        for (int i = 0; i < 64; ++i) {
            const HANDLE stands = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (stands == handle)
                break;
            others.push_back(stands);
        }
        for (const HANDLE other : others)
            ::CloseHandle(other);
    }
}
#else
void endConnections() {
    for (int each = 3; each < 1024; ++each) {
        sockaddr_un to{};
        socklen_t size = sizeof to;
        if (::getpeername(each, reinterpret_cast<sockaddr*>(&to), &size) == 0 &&
            to.sun_family == AF_UNIX)
            ::shutdown(each, SHUT_RDWR);
    }
}
#endif
bool killHostOf(const QString& shared) {
    return Process(hostOf(shared)).kill();
}

// Milliseconds with the window at work.
void pass(int ms) {
    QElapsedTimer timer;
    timer.start();
    do
        QCoreApplication::processEvents();
    while (timer.elapsed() < ms);
}

} // namespace

class UnsavedWork : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<MainWindow> m_window;
    // The least that must not get lost, by the path a project has at first.
    std::map<QString, int> m_work;
    std::set<QString> m_paths; // all that a project has had
    QStringList m_story;       // of the round, for whoever reads the log

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    // The one that is made for quitting. Not by the whole path: a client has it folded where the
    // system ignores case.
    static bool isSecond(const QString& path) { return QFileInfo(path).fileName() == u"c.hbl"; }
    static Hosts hosts() {
        return {proto::Registry::open().value(),
                str(HOBEL_PROGRAM),
                {.find = hobel::test::patientTimes()}};
    }

    static bool draw(const ProjectTab* tab, int count) {
        for (int i = 0; i < count; ++i) {
            const int before = objectsIn(tab->client());
            order(tab, "draw.rectangle", rectangle(before));
            if (!until([&] { return objectsIn(tab->client()) == before + 1; }))
                return false;
        }
        return true;
    }
    static QJsonObject rectangle(int at) {
        return obj(
            {{"on", str("l1")}, {"corner", QJsonArray{at * 20, 10}}, {"size", QJsonArray{15, 30}}});
    }
    static bool write(const QString& path, const char* bytes) {
        QFile to(path);
        return to.open(QIODevice::WriteOnly) && to.write(bytes) > 0;
    }
    static void order(const ProjectTab* tab, const char* name, const QJsonObject& args) {
        clientOf(tab).command(str(name), args, [](const auto&) {});
    }
    static bool saveAs(const ProjectTab* tab, const QString& path) {
        order(tab, "project.save-as", obj({{"path", path}}));
        // The host tells where the file is behind any links.
        return until([&] {
            const QString shown = QFileInfo(tab->client().shownPath()).canonicalFilePath();
            return !shown.isEmpty() && shown == QFileInfo(path).canonicalFilePath();
        });
    }
    static bool killed(const ProjectTab* tab) {
        return killHostOf(tab->client().path()) &&
               until([&] { return buttonOf(tab, "Reopen") != nullptr; });
    }
    // One saved object and, unless it is closed again, `more` that are not.
    ProjectTab* made(const char* name, int more) {
        m_window->newProject({600, 400});
        ProjectTab* tab = m_window->project(m_window->projectCount() - 1);
        const QPointer<ProjectTab> left = tab;
        if (!until([&] { return isShown(tab); }) || !draw(tab, 1) || !saveAs(tab, file(name)) ||
            !draw(tab, more))
            return nullptr;
        remember(tab, file(name), 1 + more);
        return tab;
    }
    void remember(const ProjectTab* tab, const QString& name, int objects) {
        m_work[name] = objects;
        m_paths.insert(name);
        m_paths.insert(tab->client().path());
    }
    bool closed(ProjectTab* tab) {
        const int before = m_window->projectCount();
        tab->close();
        return until([&] { return m_window->projectCount() == before - 1; });
    }

    // Up to the moment. What follows is under way when it returns.
    bool reach(Moment moment) {
        const QString a = file("a.hbl");
        const bool isNew = moment == Moment::FirstSave || moment == Moment::NamingToClose;
        ProjectTab* tab = nullptr;
        if (isNew) {
            m_window->newProject({600, 400});
            tab = m_window->project(0);
            if (!until([&] { return isShown(tab); }) || !draw(tab, 3))
                return false;
            remember(tab, tab->client().path(), 3);
        } else {
            tab = made("a.hbl", moment == Moment::Opening ? 0 : 2);
        }
        if (!tab)
            return false;
        switch (moment) {
        case Moment::Opening:
            if (!closed(tab))
                return false;
            m_window->openProject(a);
            return true;
        case Moment::Recovering:
        case Moment::RecoveryOffered:
            if (!killed(tab) || !closed(tab))
                return false;
            m_window->openProject(a);
            if (!until([&] { return buttonOf(m_window->project(0), "Recover") != nullptr; }))
                return false;
            if (moment == Moment::Recovering)
                buttonOf(m_window->project(0), "Recover")->click();
            return true;
        case Moment::Working:
            for (int i = 0; i < 20; ++i)
                order(tab, "draw.rectangle", rectangle(10));
            return true;
        case Moment::FirstSave:
        case Moment::SaveAs:
            m_paths.insert(file("b.hbl"));
            order(tab, "project.save-as", obj({{"path", file("b.hbl")}}));
            return true;
        case Moment::Save:
            tab->save();
            return true;
        case Moment::AskingWhere:
            tab->saveAs();
            return until([&] { return dialogIn(*m_window) != nullptr; });
        case Moment::AskingHow:
        case Moment::AskingBoth:
            if (!write(a, "of somebody else") || !write(file("a.dxf"), "is there already"))
                return false;
            if (moment == Moment::AskingBoth) {
                tab->exportSheet();
                if (!until([&] { return dialogIn(*m_window) != nullptr; }))
                    return false;
                QFileDialog* dialog = dialogIn(*m_window);
                if (QWidget* name = dialog->focusWidget())
                    name->clearFocus(); // a name with the cursor in it is left as it is
                dialog->selectFile(file("a.dxf"));
                QMetaObject::invokeMethod(dialog, "accept");
                if (!until([&] { return dialogIn(*m_window) == nullptr; }))
                    return false;
            }
            tab->save();
            return until([&] { return questionIn(*m_window) && !tab->client().isOccupied(); });
        case Moment::Reopening:
            if (!killed(tab))
                return false;
            buttonOf(tab, "Reopen")->click();
            return true;
        case Moment::Closing:
            tab->close();
            return true;
        case Moment::AskingToClose:
        case Moment::SavingToClose:
        case Moment::NamingToClose: {
            tab->close();
            if (!until([&] { return questionIn(*m_window) != nullptr; }))
                return false;
            if (moment == Moment::AskingToClose)
                return true;
            QAbstractButton* save = buttonOf(questionIn(*m_window), "Save");
            if (save)
                save->click();
            return save && (moment == Moment::SavingToClose ||
                            until([&] { return dialogIn(*m_window) != nullptr; }));
        }
        case Moment::Quitting:
            if (!made("c.hbl", 1))
                return false;
            m_window->close();
            return true;
        }
        return false;
    }

    // The host of the tab in front stands still from the moment its project is to be loaded.
    bool holdWhileLoading(QString& held) {
        const ProjectClient& client = m_window->currentProject()->client();
        const auto connection =
            connect(&client, &ProjectClient::stateChanged, this, [&client, &held] {
                if (client.state() == State::Loading && held.isEmpty() &&
                    Process(hostOf(client.path())).hold())
                    held = client.path();
            });
        const bool isHeld = until([&] { return !held.isEmpty(); });
        disconnect(connection);
        return isHeld;
    }

    // It may have ended by itself before. False if it goes on, for then nothing is tried.
    bool stopHostOf(const QString& path) {
        const Process host(hostOf(path));
        if (host.hasEnded())
            m_story << str("no host to kill");
        return host.kill() || host.hasEnded();
    }

    // Of the tab in front. False if it could not be done.
    bool act(Act what) {
        ProjectTab* tab = m_window->projectCount() ? m_window->currentProject() : nullptr;
        const QString path = tab ? tab->client().path() : QString();
        if (tab)
            m_paths.insert(path);
        switch (what) {
        case Act::Close:
            if (tab)
                tab->close();
            return true;
        case Act::Cancel:
            if (QFileDialog* dialog = dialogIn(*m_window))
                dialog->reject();
            else if (QMessageBox* box = questionIn(*m_window))
                answer(box, Answer::Cancel);
            else if (tab && buttonOf(tab, "Cancel"))
                buttonOf(tab, "Cancel")->click();
            return true;
        case Act::Quit:
            m_window->close();
            return true;
        case Act::KillHost:
            return stopHostOf(path.isEmpty() ? file("a.hbl") : path);
        case Act::CloseAndKill:
            if (tab)
                tab->close();
            return stopHostOf(path.isEmpty() ? file("a.hbl") : path);
        case Act::KillProgram:
            endConnections();
            return true;
        }
        return true;
    }
    static QString stateOf(const ProjectTab* tab) {
        const char* names[] = {"finding", "loading", "ready", "closing", "ended"};
        QString state = str(names[int(tab->client().state())]);
        if (tab->client().state() == State::Ready && !tab->client().view())
            state += str(" without a view");
        if (tab->isLeaving())
            state += str(" and leaving");
        return state;
    }
    static void answer(QMessageBox* box, Answer how) {
        QAbstractButton* save = how == Answer::Save ? buttonOf(box, "Save") : nullptr;
        if (save)
            save->click();
        else
            box->reject();
    }

    // Until nobody has anything left to do or to ask. False if that never comes.
    bool settle(Answer how) {
        QElapsedTimer quiet;
        quiet.start();
        return until(
            [&] {
                if (!m_window)
                    return true;
                bool isBusy = false;
                if (QFileDialog* dialog = dialogIn(*m_window)) {
                    dialog->reject();
                    isBusy = true;
                } else if (QMessageBox* box = questionIn(*m_window)) {
                    m_story << str("asked");
                    answer(box, how);
                    isBusy = true;
                }
                for (int i = 0; i < m_window->projectCount(); ++i) {
                    const ProjectTab* tab = m_window->project(i);
                    if (!tab->client().path().isEmpty())
                        m_paths.insert(tab->client().path());
                    const bool isAtRest =
                        isShown(tab)
                            ? !tab->isLeaving() && !tab->client().isOccupied()
                            : tab->client().state() == State::Ended && buttonOf(tab, "Close");
                    isBusy = isBusy || !isAtRest;
                }
                if (isBusy)
                    quiet.restart();
                return quiet.elapsed() > 60;
            },
            30000);
    }

    // What the person gets to see in a tab, after pressing what it offers.
    static int comesBack(const ProjectTab* tab) {
        for (int i = 0; i < 3 && !isShown(tab); ++i) {
            QAbstractButton* again = nullptr;
            for (const char* title : {"Reopen", "Recover", "Try Again"})
                again = again ? again : buttonOf(tab, title);
            if (!again)
                return -1;
            again->click();
            QElapsedTimer quiet;
            quiet.start();
            (void)until([&] {
                // The page may not tell of the end yet.
                if (!isShown(tab) &&
                    (tab->client().state() != State::Ended || !buttonOf(tab, "Close")))
                    quiet.restart();
                return quiet.elapsed() > 60; // it may start once more by itself
            });
        }
        return isShown(tab) ? objectsIn(tab->client()) : -1;
    }
    // What the page of a tab without its project says.
    static QString saysOf(const ProjectTab* tab) {
        QStringList all;
        for (const QLabel* label : tab->findChildren<QLabel*>())
            if (label->isVisible() && !label->text().isEmpty())
                all << label->text().simplified();
        return all.join(str(" / "));
    }
    // Without a window. The most of what the file has and what can be recovered. The file counts
    // if both have it: a host that is killed between the two leaves its recovery data behind.
    static int isKept(const QString& shared, QString& how) {
        int most = -1;
        const auto path = pathOf(shared);
        for (const Mode mode : {Mode::Recover, Mode::Open}) {
            if (!path || (path->isUntitled() && mode == Mode::Open))
                continue;
            ProjectClient client(proto::Registry::open().value(), *path, mode, str(HOBEL_PROGRAM),
                                 {.find = hobel::test::patientTimes()});
            client.start();
            (void)until([&] { return client.view() || client.state() == State::Ended; });
            if (client.view() && objectsIn(client) >= most) {
                most = objectsIn(client);
                how = mode == Mode::Recover ? str("recovery") : str("file");
            }
            if (client.state() != State::Ended) {
                (void)killHostOf(client.path());
                (void)until([&] { return client.state() == State::Ended; });
            }
        }
        return most;
    }

    // One round. What went wrong, or nothing.
    QString round(Moment moment, Act what, Answer how, int delay) {
        m_dir = std::make_unique<QTemporaryDir>();
        m_work.clear();
        m_paths.clear();
        m_story.clear();
        m_window = std::make_unique<MainWindow>(hosts());
        m_window->show();
        if (!reach(moment))
            return str("the moment does not come");
        QString held;
        if (delay >= 0)
            pass(delay);
        else if (!holdWhileLoading(held))
            return str("it is never seen loading");
        if (delay == kLoadedUnheard) {
            pass(5); // so that what the window asked for is on its way
            if (stateOf(m_window->currentProject()) != str("loading"))
                return str("the window has heard of it already");
            if (!Process(hostOf(std::exchange(held, {}))).goOn())
                return str("the host does not go on");
            QThread::msleep(300); // nothing that it says is read meanwhile
        }
        // Work that was on the screen may not go out of sight without a question.
        const ProjectTab* front = m_window->projectCount() ? m_window->currentProject() : nullptr;
        const bool wasSeen = front && front->client().view() != nullptr;
        m_story << (front ? stateOf(front) : str("no tab"));
        // All that was on the screen counts, also what was drawn after `m_work` was written down.
        if (wasSeen)
            for (auto& [name, objects] : m_work)
                if (isSecond(name) == isSecond(front->client().path())) {
                    objects = std::max(objects, objectsIn(front->client()));
                    m_story << str("%1 shown").arg(objects);
                }
        std::vector<Process> running;
        for (const QString& path : m_paths)
            if (const qint64 host = hostOf(path); host > 0)
                running.emplace_back(host);
        const Process stands(held.isEmpty() ? 0 : hostOf(held));
        if (!act(what))
            return str("the host cannot be killed");
        if (!held.isEmpty()) {
            if (what != Act::KillProgram)
                pass(5); // so that what was done is on its way
            if (!stands.goOn() && !stands.hasEnded())
                return str("the host does not go on");
        }
        if (what == Act::KillProgram) {
            // What a host leaves when it ends is what counts, not what it still answers until
            // then. The window does nothing any more meanwhile.
            QElapsedTimer patience;
            patience.start();
            while (!std::ranges::all_of(running, &Process::hasEnded)) {
                if (patience.elapsed() > 30000)
                    return str("a host goes on without its window");
                QThread::msleep(5);
            }
            m_window.reset();
        }
        if (!settle(how))
            return str("it never comes to rest");

        QStringList wrong;
        for (const auto& [name, objects] : m_work) {
            const ProjectTab* tab = nullptr;
            for (int i = 0; m_window && i < m_window->projectCount(); ++i) {
                const QString now = m_window->project(i)->client().path();
                const bool isOther = isSecond(name) != isSecond(now);
                tab = isOther ? tab : m_window->project(i);
            }
            if (tab) {
                m_story << str("then ") + stateOf(tab);
                const int back = comesBack(tab);
                m_story << str("%1 in the tab").arg(back);
                if (back < objects)
                    m_story << saysOf(tab);
                if (back < objects)
                    wrong << str("%1 of %2 objects come back in %3")
                                 .arg(back)
                                 .arg(objects)
                                 .arg(tab->title());
                continue;
            }
            int most = -1;
            QString where = str("nowhere");
            for (const QString& path : m_paths) {
                if (isSecond(name) != isSecond(path))
                    continue;
                QString found;
                if (const int kept = isKept(path, found); kept > most) {
                    most = kept;
                    where = found;
                }
            }
            m_story << str("closed, %1 in the ").arg(most) + where;
            if (most < objects)
                wrong << str("%1 of %2 objects are left").arg(most).arg(objects);
            else if (m_window && wasSeen && where != u"file")
                wrong << str("closed without a word, with the work only in the recovery data");
        }
        m_window.reset();
        return wrong.join(str("; "));
    }

    static void addActs(Moment moment) {
        QTest::addColumn<int>("moment");
        QTest::addColumn<int>("what");
        QTest::addColumn<int>("how");
        const std::pair<Act, const char*> acts[] = {{Act::Close, "close"},
                                                    {Act::Cancel, "cancel"},
                                                    {Act::Quit, "quit"},
                                                    {Act::KillHost, "host killed"},
                                                    {Act::CloseAndKill, "close, host killed"},
                                                    {Act::KillProgram, "program killed"}};
        for (const auto& [act, by] : acts) {
            QTest::newRow(by) << int(moment) << int(act) << int(Answer::Cancel);
            // Where a question can follow.
            if (act == Act::Close || act == Act::Quit || act == Act::CloseAndKill)
                QTest::newRow((QByteArray(by) + ", save").constData())
                    << int(moment) << int(act) << int(Answer::Save);
        }
    }
    void nothingGetsLost() {
        QFETCH(const int, moment);
        QFETCH(const int, what);
        QFETCH(const int, how);
        QStringList wrong;
        std::vector<int> delays{0, 12};
        if (const int more = qEnvironmentVariableIntValue("HOBEL_UNSAVED_DELAYS"); more > 0) {
            delays.clear();
            for (int i = 0; i < more; ++i)
                delays.push_back(i);
        }
        const auto isLoaded = {Moment::Opening, Moment::Recovering, Moment::Reopening};
        if (std::ranges::find(isLoaded, Moment(moment)) != isLoaded.end())
            delays.insert(delays.end(), {kWhileLoading, kLoadedUnheard});
        for (const int delay : delays) {
            const QString why = round(Moment(moment), Act(what), Answer(how), delay);
            qInfo("after %d ms %s", delay, qPrintable(m_story.join(str(", "))));
            if (!why.isEmpty())
                wrong << str("after %1 ms: ").arg(delay) + why;
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
    }
private slots:
    void cleanup() { m_window.reset(); }

    // Every moment at which the state of a project changes, with everything that can come between.
    void opening_data() { addActs(Moment::Opening); }
    void opening() { nothingGetsLost(); }
    void recovering_data() { addActs(Moment::Recovering); }
    void recovering() { nothingGetsLost(); }
    void recoveryOffered_data() { addActs(Moment::RecoveryOffered); }
    void recoveryOffered() { nothingGetsLost(); }
    void working_data() { addActs(Moment::Working); }
    void working() { nothingGetsLost(); }
    void savingFirst_data() { addActs(Moment::FirstSave); }
    void savingFirst() { nothingGetsLost(); }
    void saving_data() { addActs(Moment::Save); }
    void saving() { nothingGetsLost(); }
    void savingElsewhere_data() { addActs(Moment::SaveAs); }
    void savingElsewhere() { nothingGetsLost(); }
    void askingWhere_data() { addActs(Moment::AskingWhere); }
    void askingWhere() { nothingGetsLost(); }
    void askingHow_data() { addActs(Moment::AskingHow); }
    void askingHow() { nothingGetsLost(); }
    void askingBoth_data() { addActs(Moment::AskingBoth); }
    void askingBoth() { nothingGetsLost(); }
    void reopening_data() { addActs(Moment::Reopening); }
    void reopening() { nothingGetsLost(); }
    void closing_data() { addActs(Moment::Closing); }
    void closing() { nothingGetsLost(); }
    void askingToClose_data() { addActs(Moment::AskingToClose); }
    void askingToClose() { nothingGetsLost(); }
    void namingToClose_data() { addActs(Moment::NamingToClose); }
    void namingToClose() { nothingGetsLost(); }
    void savingToClose_data() { addActs(Moment::SavingToClose); }
    void savingToClose() { nothingGetsLost(); }
    void quitting_data() { addActs(Moment::Quitting); }
    void quitting() { nothingGetsLost(); }
};

HOBEL_WIDGET_TEST_MAIN(UnsavedWork)
#include "tst_unsaved_work.moc"
