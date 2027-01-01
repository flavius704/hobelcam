// SPDX-License-Identifier: EUPL-1.2
// docs/protocol.md, "After a crash": hosts are killed at random
// moments, and after each kill the project has to be one that fits everything the clients
// were told. Written from the specification without reading the journal's code.
//
// HOBEL_KILLING_PROJECTS, _POINTS and _DAMAGES change how much each part does, and
// HOBEL_KILLING_SEED with what. The moments of the kills depend on the machine, so a seed
// repeats the commands but not exactly the kills. HOBEL_KILLING_TALK shows every step.
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "io/zip.h"
#include "proto/host_finder.h"
#include "support/peer.h"
#include "support/project_model.h"
#include "support/test_main.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTime>

#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <utility>

#ifdef Q_OS_UNIX
#include <csignal>
#endif

using namespace hobel;
using namespace hobel::proto;
using namespace hobel::test;

namespace {

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;

// Ends one test function from any depth. Caught there.
struct Broken {
    QString why;
};
[[noreturn]] void fail(const QString& why) {
    throw Broken{why};
}
void need(bool holds, const QString& why) {
    if (!holds)
        fail(why);
}

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        fail(str("cannot read %1").arg(path));
    return f.readAll();
}
void write(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        fail(str("cannot write %1").arg(path));
}
QString text(const QJsonObject& o) {
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

// The project in an .hbl file as another program would find it. Nothing if it is not whole.
std::optional<doc::Project> readFile(const QByteArray& bytes) {
    const io::Unzipped unzipped = io::readZip(bytes, io::hblLimits());
    if (unzipped.error)
        return std::nullopt;
    io::HblRead read = io::readHbl(unzipped.entries, {});
    if (read.error || !read.notes.empty() || !doc::problems(read.project).isEmpty())
        return std::nullopt;
    return std::move(read.project);
}

// What is under $XDG_STATE_HOME, which is all of the test's own.
QStringList recoveryFiles() {
    QStringList all;
    QDirIterator i(qEnvironmentVariable("XDG_STATE_HOME"), QDir::Files | QDir::Hidden,
                   QDirIterator::Subdirectories);
    while (i.hasNext())
        all << i.next();
    return all;
}
// A new journal is made beside the old one and then renamed. A host that dies
// before that leaves a part of it, which nobody will ever offer to recover.
bool isHalfMade(const QString& file) {
    return file.endsWith(str(".journal.new"));
}
QStringList journals() {
    QStringList all = recoveryFiles();
    all.removeIf(isHalfMade);
    return all;
}
bool hasJournal(const ProjectPath& path) {
    return std::ranges::any_of(journals(), [&](const QString& file) {
        return QFileInfo(file).fileName().startsWith(path.key()) && QFileInfo(file).size() > 0;
    });
}

// ---- What may be true

struct Disk {
    StatePtr state; // null if another program wrote it
    Highest highest{};
    QByteArray bytes; // once they were seen
};
using DiskPtr = std::shared_ptr<Disk>;

struct Step {
    QString command;
    QString author;
    friend bool operator==(const Step&, const Step&) = default;
};

// Everything about a project that a client can find out. As long as replies are missing there
// are several that fit.
struct World {
    explicit World(ProjectPath p) : path(std::move(p)) {}

    std::vector<StatePtr> states; // of the history, one more than steps
    std::vector<Step> steps;
    std::size_t cursor = 0;
    std::int64_t revision = 0;
    std::optional<std::int64_t> saved;
    ProjectPath path;
    std::map<QString, DiskPtr> files;
    bool isOurs = true; // the file at `path` is as this project left it
    Highest highest{};
    std::set<std::size_t> done; // calls without a reply that took place all the same

    const StatePtr& now() const { return states[cursor]; }
    bool isUnsaved() const { return revision > saved.value_or(0); }
};

enum class Outcome { Refused, Same, Done };

// Runs `a` in this world.
Outcome run(World& w, const Action& a, const QString& author, std::vector<SlotPtr>* made) {
    using Kind = Action::Kind;
    const auto commit = [&](StatePtr state) {
        w.states.resize(w.cursor + 1);
        w.steps.resize(w.cursor);
        w.states.push_back(std::move(state));
        w.steps.push_back({str(a.name), author});
        ++w.cursor;
        ++w.revision;
    };
    if (a.isRefused)
        return Outcome::Refused;
    switch (a.kind) {
    case Kind::Edit: {
        Draft draft{w.highest, {}, {}};
        StatePtr next = a.effect(w.now(), draft);
        if (!next)
            return Outcome::Refused;
        if (a.isDry || next == w.now())
            return Outcome::Same;
        *made = draft.made;
        commit(std::move(next));
        return Outcome::Done;
    }
    case Kind::Undo:
        if (w.cursor == 0)
            return Outcome::Refused;
        --w.cursor;
        ++w.revision;
        return Outcome::Done;
    case Kind::Redo:
        if (w.cursor == w.steps.size())
            return Outcome::Refused;
        ++w.cursor;
        ++w.revision;
        return Outcome::Done;
    case Kind::Save:
        if (w.path.isUntitled() || (!w.isOurs && !a.overwrites))
            return Outcome::Refused;
        break;
    case Kind::SaveAs:
        if (w.files.contains(a.to->file()) && !a.overwrites)
            return Outcome::Refused;
        w.path = *a.to;
        break;
    }
    w.files[w.path.file()] = std::make_shared<Disk>(Disk{w.now(), w.highest, {}});
    w.saved = w.revision;
    w.isOurs = true;
    return Outcome::Same;
}

// ---- What the clients did and were told

struct Call {
    Action action;
    QString author;
    std::set<std::size_t> after; // calls that had been answered when this one was sent
    std::optional<QJsonObject> reply;
};

bool tellsOfAChange(const QJsonObject& reply) {
    return reply.contains(str("counts")) ||
           std::ranges::any_of(std::array{"created", "changed", "deleted"}, [&](const char* list) {
               return !reply.value(str(list)).toArray().isEmpty();
           });
}

// Whether `told` is the path as the host was given it.
bool isAsGiven(const QJsonValue& told, const ProjectPath& path) {
#ifdef Q_OS_MACOS // where QProcess takes the letters of arguments apart
    return told.toString().normalized(QString::NormalizationForm_C) ==
           path.toPass().normalized(QString::NormalizationForm_C);
#else
    return told == path.toPass();
#endif
}

// Whether `reply` is right for what happened in `w`, which then also learns the new ids.
bool isTold(World& w, const Call& call, Outcome outcome, const std::vector<SlotPtr>& made) {
    const QJsonObject& reply = *call.reply;
    if (outcome == Outcome::Refused)
        return !codeOf(reply).isEmpty() && codeOf(reply) != u"no_reply" &&
               codeOf(reply) != u"internal_error" &&
               reply.value(str("revision")) == qint64(w.revision);
    if (doneAt(reply) != w.revision)
        return false;
    const QByteArray name = call.action.name; // project.close can save, too
    if ((name == "project.save" || name == "project.save-as") &&
        !isAsGiven(reply.value(str("value"))[str("path")], w.path))
        return false;
    // The order of the sheets belongs to the project itself, which has no id to list.
    if (call.action.kind == Action::Kind::Edit && !call.action.isDry && name != "sheet.reorder" &&
        tellsOfAChange(reply) != (outcome == Outcome::Done))
        return false;
    if (outcome == Outcome::Same || made.empty())
        return true;
    const QStringList ids = textsOf(reply.value(str("created")));
    const qint64 count = reply.contains(str("counts"))
                             ? reply.value(str("counts"))[str("created")].toInteger()
                             : ids.size();
    if (count != qint64(made.size()))
        return false;
    Highest top = w.highest;
    for (const QString& id : ids) {
        const auto kind = std::size_t(doc::kindOf(id));
        const auto number = doc::idNumber(id);
        if (!number || *number <= w.highest[kind])
            return false;
        top[kind] = std::max(top[kind], *number);
    }
    w.highest = top;
    if (count == ids.size())
        for (const SlotPtr& slot : made)
            slot->atMost = top[std::size_t(slot->kind)];
    return true;
}

// How far one gets if nothing fits, for the message.
struct Stuck {
    std::set<std::size_t> left;
    std::int64_t revision = 0;
};

// All worlds that `w` can have become. The host runs one command after the other in an order
// that fits the replies, and any number of those without a reply may be missing.
void become(const World& w, const std::vector<Call>& calls, std::set<std::size_t> left,
            std::vector<World>& all, Stuck& stuck) {
    if (left.size() < stuck.left.size() || stuck.left.empty())
        stuck = {left, w.revision};
    const auto mayBeNext = [&](std::size_t i) {
        return std::ranges::none_of(calls[i].after, [&](std::size_t before) {
            return left.contains(before) && calls[before].reply;
        });
    };
    if (all.size() > 200)
        fail(str("too many possibilities, which is a fault of this test"));
    const bool isOver =
        std::ranges::none_of(left, [&](std::size_t i) { return calls[i].reply.has_value(); });
    // Every reply tells the revision, so what fits now can run now: first what does not
    // advance the revision, because it would not fit afterwards.
    for (const bool advances : {false, true})
        for (const std::size_t i : left) {
            if (!calls[i].reply || !mayBeNext(i))
                continue;
            World next = w;
            std::vector<SlotPtr> made;
            const Outcome outcome = run(next, calls[i].action, calls[i].author, &made);
            if ((outcome == Outcome::Done) != advances || !isTold(next, calls[i], outcome, made))
                continue;
            std::set<std::size_t> rest = left;
            rest.erase(i);
            become(next, calls, rest, all, stuck);
            // Of two equal commands sent at once only one makes a step, and both replies tell the
            // same revision. Without a list of what changed, either can be the one, or a third
            // whose reply never came.
            if (!advances || tellsOfAChange(*calls[i].reply) ||
                calls[i].action.kind != Action::Kind::Edit)
                return;
        }
    if (isOver)
        all.push_back(w);
    for (const std::size_t i : left) {
        if (calls[i].reply)
            continue;
        World next = w;
        std::vector<SlotPtr> made;
        const Action::Kind kind = calls[i].action.kind;
        const Outcome outcome = run(next, calls[i].action, calls[i].author, &made);
        const bool isSave = kind == Action::Kind::Save || kind == Action::Kind::SaveAs;
        if (outcome == Outcome::Refused || (outcome == Outcome::Same && !isSave))
            continue;
        next.done.insert(i);
        std::set<std::size_t> rest = left;
        rest.erase(i);
        become(next, calls, rest, all, stuck);
    }
}

int numberFrom(const char* variable, int otherwise) {
    const int n = qEnvironmentVariableIntValue(variable);
    return n > 0 ? n : otherwise;
}

#ifdef __SANITIZE_ADDRESS__
constexpr int kProjects = 2;
constexpr int kDamages = 12;
constexpr int kPlaces = 12;
constexpr int kPoints = 4;
#else
constexpr int kProjects = 4;
constexpr int kDamages = 24;
constexpr int kPlaces = 30;
constexpr int kPoints = 8;
#endif

QString dyingHost() {
#ifdef HOBEL_DYING_HOST
    return str(HOBEL_DYING_HOST);
#else
    return {};
#endif
}
// Hosts of the dying kind that start while this lives die at that call.
struct HostDeath {
    HostDeath(int call, bool isHalf, const QString& log = {}) {
        qputenv("HOBEL_DIE_AT", QByteArray::number(call));
        if (isHalf)
            qputenv("HOBEL_DIE_HALF", "1");
        if (!log.isEmpty())
            qputenv("HOBEL_DIE_LOG", log.toUtf8());
    }
    ~HostDeath() {
        for (const char* name : {"HOBEL_DIE_AT", "HOBEL_DIE_HALF", "HOBEL_DIE_LOG"})
            qunsetenv(name);
    }
    HostDeath(const HostDeath&) = delete;
    HostDeath& operator=(const HostDeath&) = delete;
};

// The name the host tells is the one it was started with.
bool isShown(const QJsonObject& told, const ProjectPath& path) {
    return isAsGiven(told.value(str("shown")), path);
}

} // namespace

class KillingRecoveryTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<Random> m_random;
    QStringList m_log;
    QTemporaryDir m_logs;
    std::map<QString, int> m_count;
    std::map<QString, double> m_usual; // microseconds, by command
    int m_files = 0;
    QString m_program = str(HOBEL_SLOW_HOST);
    bool m_diesInRecovery = false; // at one of its writes, not at a random moment
    bool m_mayDie = false;         // the host by itself, at one of its writes
    const bool m_isLong = qEnvironmentVariableIsSet("HOBEL_KILLING_TALK");

    // The project that is worked on.
    std::unique_ptr<Peer> m_gui;
    bool m_isWatching = false; // m_gui has asked for the view
    std::unique_ptr<Peer> m_guests[2];
    std::optional<World> m_world;
    std::vector<Call> m_calls; // since m_world was known for certain
    QString m_name;            // of the project
    std::set<QString> m_interrupted;
    QString m_told;            // by the last recovery, as interrupted
    bool m_isToldAgain = true; // until another command is answered, see toldTwice()

    QString file(const QString& name) const { return m_dir->path() + u'/' + name; }
    QString file(const char* name) const { return file(str(name)); }
    void note(const QString& what) {
        m_log << QTime::currentTime().toString(str("ss.zzz ")) + what;
        if (qEnvironmentVariableIsSet("HOBEL_KILLING_TALK"))
            qInfo("%ls", qUtf16Printable(m_log.last().left(3000)));
    }
    void count(const char* what) { ++m_count[str(what)]; }

    // ---- Hosts

    static std::unique_ptr<Peer> connectTo(const ProjectPath& path, Role role, Mode mode,
                                           const QString& program) {
        FindTimes times = test::patientTimes();
        times.retry = std::chrono::milliseconds(5);
        HostFinder finder(proto::Registry::open().value(), path, role, mode, program, times);
        std::unique_ptr<Peer> peer;
        QString problem;
        connect(&finder, &HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        connect(&finder, &HostFinder::failed, &finder,
                [&](const doc::Error& error) { problem = error.code + u' ' + error.message; });
        finder.start();
        (void)QTest::qWaitFor([&] { return peer || !problem.isEmpty(); }, test::kPatience);
        need(peer != nullptr, str("no host: %1").arg(problem));
        return peer;
    }
    std::unique_ptr<Peer> start(const ProjectPath& path, Mode mode) {
        m_isWatching = false;
        auto peer = connectTo(path, Role::Gui, mode, m_program);
        need(peer->hello.isOwner && !peer->hello.isReady && peer->process,
             str("a new host already has a project"));
        // Every client is told after hello, also before anything is loaded.
        const auto told = peer->next("session.file");
        need(told && told->value(str("path")) == path.shared() && isShown(*told, path) &&
                 told->value(str("saved_revision")).isNull(),
             str("wrong session.file after hello: %1").arg(told ? text(*told) : str("none")));
        return peer;
    }
    void kill(Peer& owner) {
        owner.process->kill();
        need(owner.process->waitForFinished(20000), str("the host does not die"));
    }
    void waitMicroseconds(double us) {
        if (us > 0)
            QThread::usleep(static_cast<unsigned long>(us));
    }
    // No host may end by itself in a bad way: a crash of its own is never right.
    static void needGoodEnd(Peer& owner) {
        // The host leaves it to the client to hang up, and otherwise waits two seconds.
        look(owner);
        owner.socket().disconnectFromServer();
        need(QTest::qWaitFor([&] { return !owner.isConnected(); }, 20000),
             str("the host does not close"));
        need(owner.process->state() == QProcess::NotRunning ||
                 owner.process->waitForFinished(20000),
             str("the host does not end"));
        need(owner.process->exitStatus() == QProcess::NormalExit,
             str("the host crashed: %1")
                 .arg(QString::fromUtf8(owner.process->readAllStandardError())));
    }

    Peer& client(const QString& author) {
        return author == u"gui" ? *m_gui : *m_guests[author == u"mcp" ? 0 : 1];
    }
    void joinGuests() {
        const Role roles[] = {Role::Mcp, Role::Cli};
        for (std::size_t i = 0; i < 2; ++i)
            if (!m_guests[i])
                m_guests[i] = connectTo(m_world->path, roles[i], Mode::Open, {});
    }

    // Qt warns if one reads from a connection that is closed.
    static void look(Peer& peer) {
        if (peer.socket().isOpen())
            peer.pump();
    }
    // Peer looks every few milliseconds, which is longer than most commands take.
    template <typename Condition> static void soon(Peer& peer, Condition condition) {
        while (!condition() && peer.socket().waitForReadyRead(20000))
            look(peer);
    }

    // ---- Work

    bool see() {
        if (!std::exchange(m_isWatching, true))
            (void)m_gui->send("view.subscribe");
        const auto isThere = [&] {
            return m_gui->view.view() && m_gui->view.view()->revision == m_world->revision;
        };
        soon(*m_gui, isThere);
        if (m_mayDie && !isThere())
            return false;
        need(isThere(), str("the window does not get revision %1").arg(m_world->revision));
        Match match;
        const bool isSame = match.view(*m_world->now(), *m_gui->view.view());
        need(isSame, str("another view than expected: ") + match.problem());
        match.commit(m_world->highest);
        return true;
    }

    std::size_t send(const Action& action, const QString& author) {
        Call call{action, author, {}, {}};
        for (std::size_t i = 0; i < m_calls.size(); ++i)
            if (m_calls[i].reply)
                call.after.insert(i);
        m_calls.push_back(call);
        note(str("%1 %2 %3 %4")
                 .arg(author, str(action.name), text(action.args).left(m_isLong ? 9000 : 160),
                      text(action.controls)));
        (void)client(author).sendCommand(action.name, action.args, action.controls);
        return m_calls.size() - 1;
    }
    void answer(std::size_t call, const Response& response) {
        m_calls[call].reply = Peer::content(response);
        const Action::Kind kind = m_calls[call].action.kind;
        // A save does not take the place of the command that the journal names.
        if (kind != Action::Kind::Save && kind != Action::Kind::SaveAs)
            m_isToldAgain = false;
        note(str("  -> %1").arg(text(*m_calls[call].reply).left(200)));
    }
    std::vector<World> possible() const {
        std::vector<World> all;
        std::set<std::size_t> left;
        for (std::size_t i = 0; i < m_calls.size(); ++i)
            left.insert(i);
        Stuck stuck;
        World now = *m_world;
        now.done.clear(); // those were numbers of earlier calls
        become(now, m_calls, left, all, stuck);
        QStringList open;
        for (const std::size_t i : stuck.left)
            open << text(m_calls[i].action.args).left(600) + u' ' + str(m_calls[i].action.name) +
                        u' ' +
                        (m_calls[i].reply ? text(*m_calls[i].reply) : str("without a reply"));
        need(!all.empty(),
             str("the replies do not fit together. At revision %1 with these left: %2")
                 .arg(stuck.revision)
                 .arg(open.join(u'\n')));
        return all;
    }

    // One command from start to end, with everything checked.
    // False if the host died, and then m_calls has it.
    bool doOne(const Action& action, const QString& author = str("gui")) {
        QElapsedTimer timer;
        timer.start();
        const std::size_t call = send(action, author);
        Peer& peer = client(author);
        soon(peer, [&] { return peer.replies.contains(peer.lastId()); });
        if (m_mayDie && !peer.replies.contains(peer.lastId()))
            return false;
        answer(call, peer.reply(peer.lastId()));
        double& usual = m_usual[str(action.name)];
        usual = usual > 0 ? usual * 0.7 + double(timer.nsecsElapsed()) / 1000 * 0.3
                          : double(timer.nsecsElapsed()) / 1000;
        m_world = possible().front();
        const bool isRefused = !codeOf(*m_calls[call].reply).isEmpty();
        m_calls.clear();
        if (!see())
            return false;
        if (!isRefused &&
            (action.kind == Action::Kind::Save || action.kind == Action::Kind::SaveAs))
            needFiles("after saving");
        count(isRefused ? "refused" : "commands");
        return true;
    }

    Action next() {
        Actions actions(*m_random);
        const int kind = m_random->from(1, 100);
        if (kind <= 9)
            return Actions::undo();
        if (kind <= 14)
            return Actions::redo();
        if (kind <= 20)
            return saving();
        Action a = actions.edit(*m_world->now());
        if (m_random->chance(5) && m_calls.empty()) {
            const bool fits = m_random->chance(50);
            a.controls.insert(str("if_revision"), qint64(m_world->revision + (fits ? 0 : 1)));
            a.isRefused = !fits;
        }
        return a;
    }
    Action saving() {
        const bool mustMove = m_world->path.isUntitled() && m_random->chance(90);
        if (!mustMove && !m_random->chance(35)) {
            Action a = Actions::save(!m_world->isOurs && m_random->chance(60));
            if (m_random->chance(8)) {
                a.args.insert(str("path"), file("elsewhere.hbl"));
                a.isRefused = true;
            }
            return a;
        }
        // Mostly a new one, sometimes one of this project's older files.
        std::vector<QString> old;
        for (const auto& [path, disk] : m_world->files)
            if (path != m_world->path.file())
                old.push_back(path);
        if (!old.empty() && m_random->chance(30)) {
            const QString path = m_random->of(old);
            return Actions::saveAs(path, ProjectPath::of(path, ProjectPath::For::Existing).value(),
                                   m_random->chance(70));
        }
        const QString path = file(QStringLiteral("Tür %1.hbl").arg(++m_files));
        return Actions::saveAs(path, ProjectPath::of(path, ProjectPath::For::New).value(), false);
    }
    QString anyone() {
        if (!m_guests[0] || m_random->chance(60))
            return str("gui");
        return m_random->chance(50) ? str("mcp") : str("cli");
    }
    void work(int commands) {
        for (int i = 0; i < commands; ++i)
            (void)doOne(next(), anyone());
    }

    // Several clients at once, none of which waits for the others.
    void rush(double microseconds) {
        joinGuests();
        const QString authors[] = {str("gui"), str("mcp"), str("cli")};
        std::optional<std::size_t> open[3];
        QElapsedTimer timer;
        timer.start();
        bool hasMoved = false;
        while (double(timer.nsecsElapsed()) / 1000 < microseconds) {
            for (std::size_t c = 0; c < 3; ++c) {
                Peer& peer = client(authors[c]);
                look(peer);
                if (open[c] && peer.replies.contains(peer.lastId())) {
                    answer(*open[c], peer.replies.at(peer.lastId()));
                    open[c].reset();
                }
                if (open[c] || m_calls.size() >= 14)
                    continue;
                Action a = next();
                // The path of the next one would depend on whether the one before worked.
                if (a.kind == Action::Kind::SaveAs && std::exchange(hasMoved, true))
                    a = Actions::undo();
                open[c] = send(a, authors[c]);
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        }
    }
    // What was sent before the end still arrives, and counts.
    void drain() {
        for (const char* author : {"gui", "mcp", "cli"}) {
            if (author != QByteArray("gui") && !m_guests[author[0] == 'm' ? 0 : 1])
                continue;
            Peer& peer = client(str(author));
            need(peer.isClosed(), str("a connection outlives its host"));
            look(peer);
            // Only the last call of a client can be without a reply here.
            for (std::size_t i = m_calls.size(); i-- > 0;)
                if (m_calls[i].author == str(author)) {
                    if (!m_calls[i].reply && peer.replies.contains(peer.lastId()))
                        answer(i, peer.replies.at(peer.lastId()));
                    break;
                }
        }
    }

    // ---- The end of a host

    void die() {
        const int plan = m_random->from(1, 100);
        if (plan <= 15) {
            note(str("kill: idle"));
            count("killed idle");
            waitMicroseconds(m_random->chance(50) ? 0 : m_random->real(0, 3000));
            kill(*m_gui);
        } else if (plan <= 55) {
            const int kind = m_random->from(1, 100);
            const Action a = kind <= 45   ? saving()
                             : kind <= 60 ? Actions(*m_random).large(*m_world->now())
                                          : next();
            (void)send(a, str("gui"));
            const double usual = std::max(m_usual[str(a.name)], 200.0);
            waitMicroseconds(m_random->real(0, usual * 1.3));
            kill(*m_gui);
            note(str("kill: in one command"));
            count("killed in one command");
        } else if (plan <= 88) {
            rush(m_random->real(300, 40000));
            kill(*m_gui);
            note(str("kill: in a rush"));
            count("killed in a rush");
        } else {
            // The shell dies, not the host.
            if (m_random->chance(70))
                (void)send(next(), str("gui"));
            note(str("the window is gone"));
            count("window died");
            look(*m_gui);
            m_gui->socket().abort();
            need(m_gui->process->waitForFinished(20000), str("the host goes on alone"));
            need(m_gui->process->exitStatus() == QProcess::NormalExit,
                 str("the host crashed when its owner left"));
        }
        drain();
    }

    // ---- Afterwards

    QString m_problem;
    // Whether the files are what they are in this world.
    bool fits(World& w) {
        for (const auto& [path, disk] : w.files) {
            if (!QFile::exists(path)) {
                m_problem = path + str(" is not there");
                return false;
            }
            const QByteArray bytes = bytesOf(path);
            if (!disk->bytes.isEmpty()) {
                if (bytes == disk->bytes)
                    continue;
                m_problem = path + str(" changed");
                return false;
            }
            const auto project = readFile(bytes);
            if (!project) { // right only if another possibility knows exactly these bytes
                m_problem = path + str(" is not a whole project");
                return false;
            }
            Match match;
            if (!match.project(*disk->state, *project) || project->name != m_name) {
                m_problem = path + u' ' + match.problem();
                return false;
            }
            const doc::NextIds& n = project->next;
            if (n.sheet <= disk->highest[0] || n.layer <= disk->highest[1] ||
                n.object <= disk->highest[2]) {
                // After an undo this can also be an older file with the same content.
                m_problem = path + str(" would give ids again");
                return false;
            }
            match.commit(w.highest);
            disk->bytes = bytes;
        }
        for (const QString& name : QDir(m_dir->path()).entryList({str("*.hbl")}, QDir::Files))
            if (!w.files.contains(file(name))) {
                m_problem = name + str(" should not be there");
                return false;
            }
        return true;
    }

    void needFiles(const char* when) {
        const bool isRight = fits(*m_world);
        need(isRight, str("%1: %2").arg(str(when), m_problem));
    }

    // Only while no save is open, since recovery may take this for a save that did not happen.
    void changeFile(std::vector<World>& worlds) {
        const QString path = worlds.front().path.file();
        for (const World& w : worlds)
            if (w.path.isUntitled() || !w.isUnsaved() || w.path.file() != path ||
                !w.files.contains(path))
                return;
        for (const Call& c : m_calls)
            if (!c.reply &&
                (c.action.kind == Action::Kind::Save || c.action.kind == Action::Kind::SaveAs))
                return;
        const int kind = m_random->from(0, 2);
        note(str("another program changes the file, %1").arg(kind));
        if (kind == 0) { // only touches it
            write(path, bytesOf(path));
            count("file touched");
            return;
        }
        count("file changed by others");
        const QByteArray other = bytesOf(path) + "x";
        need(QFile::remove(path), str("cannot remove"));
        if (kind == 1)
            write(path, other);
        for (World& w : worlds) {
            w.isOurs = false;
            if (kind == 1)
                w.files[path] = std::make_shared<Disk>(Disk{nullptr, {}, other});
            else
                w.files.erase(path);
        }
    }

    // Kills hosts that have not recovered yet, or have just done it.
    void dieAgain(const ProjectPath& path) {
        if (m_diesInRecovery) {
            const HostDeath death(m_random->from(1, 16), m_random->chance(50));
            count("killed at a write in recovery");
            note(str("kill: at a write in recovery"));
            m_mayDie = true;
            m_program = dyingHost();
            try {
                const QJsonObject result = askToRecover(path);
                note(m_gui->isConnected() ? str("  not yet") : str("  dead"));
                if (m_gui->isConnected())
                    kill(*m_gui);
            } catch (const Broken& broken) { // it died before it had a socket
                note(broken.why);
            }
            m_gui.reset();
            m_mayDie = false;
            m_program = str(HOBEL_SLOW_HOST);
            return;
        }
        if (m_random->chance(40)) {
            count("killed at the start");
            note(str("kill: at the start"));
            QProcess host;
            host.start(str(HOBEL_SLOW_HOST),
                       {str("host"), str("--path"), path.toPass(), str("--mode"), str("recover"),
                        str("--starter"), randomId()});
            need(host.waitForStarted(), str("cannot start a host"));
            waitMicroseconds(m_random->real(0, 120000));
            host.kill();
            need(host.waitForFinished(20000), str("the host does not die"));
            return;
        }
        count("killed in recovery");
        auto gui = start(path, Mode::Recover);
        (void)gui->sendCommand("project.recover");
        const double usual = std::max(m_usual[str("project.recover")], 1000.0);
        waitMicroseconds(m_random->real(0, usual * 1.5));
        kill(*gui);
        note(str("kill: in recovery"));
        need(gui->isClosed(), str("a connection outlives its host"));
        look(*gui);
        if (gui->replies.contains(gui->lastId())) {
            const QString code = codeOf(Peer::content(gui->replies.at(gui->lastId())));
            need(code.isEmpty() || code == u"not_found", str("recovery refused with ") + code);
        }
    }

    QJsonObject fileNote() {
        const auto told = m_gui->next("session.file");
        need(told.has_value(), str("the host does not name its file"));
        return *told;
    }
    // Empty if the note is right.
    static QString wrongIn(const QJsonObject& told, const World& w) {
        const QJsonValue saved = told.value(str("saved_revision"));
        if (told.value(str("path")) == w.path.shared() && isShown(told, w.path) &&
            (w.saved ? saved == QJsonValue(qint64(*w.saved)) : saved.isNull()))
            return {};
        return str("wrong session.file: %1, expected %2 saved at %3")
            .arg(text(told), w.path.toPass())
            .arg(w.saved.value_or(-1));
    }
    void needFileNote(const World& w) {
        const QString wrong = wrongIn(fileNote(), w);
        need(wrong.isEmpty(), wrong);
    }

    // The project as its file has it.
    static World opened(const World& w) {
        World fresh(w.path);
        const Disk& disk = *w.files.at(w.path.file());
        fresh.states = {disk.state};
        fresh.highest = disk.highest;
        fresh.saved = 0;
        fresh.files = w.files;
        return fresh;
    }

    // Finds out which world became true, and goes on in it. m_gui then has the project.
    void comeBack() {
        m_gui.reset();
        for (auto& guest : m_guests)
            guest.reset();
        std::vector<World> worlds = possible();
        const std::size_t before = worlds.size();
        std::erase_if(worlds, [&](World& w) { return !fits(w); });
        need(!worlds.empty(),
             str("the files fit none of %1 possibilities: %2").arg(before).arg(m_problem));
        for (const World& w : worlds)
            for (const std::size_t i : w.done)
                if (m_calls[i].action.kind == Action::Kind::Save ||
                    m_calls[i].action.kind == Action::Kind::SaveAs)
                    count("a save without its reply reached the disk, possibilities");
        for (const Call& call : m_calls)
            if (!call.reply)
                m_interrupted.insert(str(call.action.name));
        const int journal = int(journals().size());
        need(journal <= 1, str("several journals: ") + journals().join(u' '));

        // Before a save-as is confirmed the project is recovered under its old name.
        const ProjectPath after = worlds.front().path;
        for (const World& w : worlds)
            need(w.path == after, str("the files do not tell which path counts"));
        ProjectPath path = after;
        if (!(after == m_world->path) && !hasJournal(after)) {
            path = m_world->path;
            count("save-as reached the disk but was not confirmed");
            if (m_random->chance(50)) {
                note(str("opens the new path first"));
                auto gui = start(after, Mode::Open);
                const QJsonObject result = gui->command("project.open");
                need(doneAt(result) == 0, str("the new path does not open: ") + text(result));
                (void)gui->call("view.subscribe");
                need(gui->sees(0), str("no view"));
                Match match;
                const bool isWhole =
                    match.view(*worlds.front().files.at(after.file())->state, *gui->view.view());
                need(isWhole, str("the new path is not complete: ") + match.problem());
                need(codeOf(gui->command("project.close")).isEmpty(), str("does not close"));
                needGoodEnd(*gui);
            }
        }
        if (m_random->chance(20))
            changeFile(worlds);
        while (m_random->chance(m_diesInRecovery ? 50 : 25))
            dieAgain(path);
        // Recovery moved it, if one got that far.
        if (hasJournal(after))
            path = after;

        std::vector<World> clean = worlds;
        std::erase_if(clean, [](const World& w) { return w.isUnsaved(); });
        std::vector<World> dirty = worlds;
        std::erase_if(dirty, [](const World& w) { return !w.isUnsaved(); });

        if (m_random->chance(70) && open(path, after, clean, dirty))
            return;
        recover(path, clean, dirty);
    }

    // False if there is something to recover, and rightly so.
    bool open(const ProjectPath& path, const ProjectPath& after, const std::vector<World>& clean,
              const std::vector<World>& dirty) {
        const bool isThere = !path.isUntitled() && QFile::exists(path.file());
        m_gui = start(path, isThere ? Mode::Open : Mode::New);
        const QJsonObject result = m_gui->command(isThere ? "project.open" : "project.new");
        note(str("open -> %1").arg(text(result)));
        if (codeOf(result) == u"recovery_required") {
            need(!dirty.empty() || !(path == after),
                 str("recovery is required but nothing is unsaved"));
            count("open refused");
            needGoodEnd(*m_gui);
            m_gui.reset();
            return false;
        }
        need(doneAt(result) == 0, str("cannot open: ") + text(result));
        need(!clean.empty(), str("unsaved changes were lost without a word"));
        // Without a change there is nothing to recover after a save-as that was not confirmed.
        need(path == after || clean.front().revision == 0,
             str("the old path of an unconfirmed save-as opens"));
        count("opened, nothing was unsaved");
        m_calls.clear();
        m_interrupted.clear();
        World w = clean.front();
        w.path = path;
        if (isThere) {
            m_world = opened(w);
            needFileNote(*m_world);
            (void)see();
        } else {
            startAnew(path, result, w.files);
        }
        return true;
    }

    QJsonObject askToRecover(const ProjectPath& path) {
        QElapsedTimer timer;
        m_gui = start(path, Mode::Recover);
        timer.start();
        (void)m_gui->sendCommand("project.recover");
        soon(*m_gui, [&] { return m_gui->replies.contains(m_gui->lastId()); });
        if (!m_gui->replies.contains(m_gui->lastId()))
            return obj({{"code", "no_reply"}});
        const QJsonObject result = Peer::content(m_gui->replies.at(m_gui->lastId()));
        m_usual[str("project.recover")] = double(timer.nsecsElapsed()) / 1000;
        note(str("recover -> %1").arg(text(result)));
        return result;
    }
    void recover(const ProjectPath& path, const std::vector<World>& clean,
                 const std::vector<World>& dirty) {
        std::vector<World> worlds = dirty;
        worlds.insert(worlds.end(), clean.begin(), clean.end());
        const QJsonObject result = askToRecover(path);
        if (codeOf(result) == u"not_found") {
            need(!clean.empty(), str("the journal is gone: nothing to recover"));
            count("nothing to recover");
            needGoodEnd(*m_gui);
            m_gui.reset();
            need(open(path, path, clean, {}), str("neither recovers nor opens"));
            return;
        }
        const World found = worlds[recovered(result, worlds)];
        for (std::size_t i = 0; i < m_calls.size(); ++i)
            if (!m_calls[i].reply)
                count(found.done.contains(i) ? "without a reply, but there"
                                             : "without a reply, and not there");
        m_world = found;
        m_calls.clear();
        m_interrupted.clear();
        (void)see();
        need(m_gui->command("project.info").value(str("value"))[str("name")] == m_name,
             str("another name"));
    }
    // Which of `worlds` the host has after `result`.
    std::size_t recovered(const QJsonObject& result, std::vector<World>& worlds) {
        need(codeOf(result).isEmpty(), str("does not recover: ") + text(result));
        count("recovered");
        const std::int64_t revision = doneAt(result);
        const QJsonObject history =
            m_gui->command("project.history").value(str("value")).toObject();
        std::vector<Step> steps;
        for (const QJsonValue& v : history.value(str("steps")).toArray())
            steps.push_back({v[str("command")].toString(), v[str("author")].toString()});
        (void)m_gui->call("view.subscribe");
        m_isWatching = true;
        need(m_gui->sees(revision), str("no view after recovery"));
        const QJsonObject told = fileNote();
        QStringList problems;
        std::optional<std::size_t> found;
        for (std::size_t i = 0; i < worlds.size() && !found; ++i) {
            World& w = worlds[i];
            const auto differs = [&]() -> QString {
                if (w.revision != revision)
                    return str("revision %1 instead of %2").arg(revision).arg(w.revision);
                if (w.steps != steps || history.value(str("cursor")) != qint64(w.cursor))
                    return str("history of %1 at %2 instead of %3 at %4")
                        .arg(steps.size())
                        .arg(history.value(str("cursor")).toInteger())
                        .arg(w.steps.size())
                        .arg(w.cursor);
                Match match;
                if (!match.view(*w.now(), *m_gui->view.view()))
                    return match.problem();
                const QString wrong = wrongIn(told, w);
                if (wrong.isEmpty())
                    match.commit(w.highest);
                return wrong;
            }();
            if (differs.isEmpty())
                found = i;
            problems << differs;
        }
        need(found.has_value(), str("recovered to none of %1 possibilities: %2")
                                    .arg(worlds.size())
                                    .arg(problems.join(str("; "))));
        const QJsonValue interrupted = result.value(str("value"))[str("interrupted")];
        if (!interrupted.isUndefined()) {
            count("told what was interrupted");
            // See toldTwice().
            const bool isOld = m_isToldAgain && interrupted.toString() == m_told;
            if (!m_interrupted.contains(interrupted.toString())) {
                need(isOld, str("%1 was not running").arg(interrupted.toString()));
                count("told again what an earlier crash interrupted");
            }
        }
        m_told = interrupted.toString();
        m_isToldAgain = true;
        return *found;
    }

    // Through the whole history and back to where it was.
    void walk() {
        count("walked through the history");
        const std::size_t cursor = m_world->cursor;
        while (m_world->cursor > 0)
            (void)doOne(Actions::undo());
        (void)doOne(Actions::undo()); // refused
        while (m_world->cursor < m_world->steps.size())
            (void)doOne(Actions::redo());
        (void)doOne(Actions::redo());
        while (m_world->cursor > cursor)
            (void)doOne(Actions::undo());
    }

    // Parameters, matrices and groups, which the view does not show.
    void lookInside() {
        count("looked inside");
        int left = 150;
        for (const ModelSheet& sheet : m_world->now()->sheets)
            for (const ModelLayer& layer : sheet.layers)
                for (const NodePtr& node : layer.objects)
                    if (left > 0)
                        look(*node, layer, left);
    }
    void look(const Node& node, const ModelLayer& layer, int& left) {
        --left;
        const QJsonValue o = m_gui->command("query.get", obj({{"object", node.slot->id}}))
                                 .value(str("value"))[str("object")];
        need(o[str("layer")] == layer.slot->id, str("%1 is on another layer").arg(node.slot->id));
        Match match;
        if (node.leaf) {
            const QJsonObject shape = o[str("shape")].toObject();
            QJsonObject expected = shapeOf(node.leaf->live);
            const QJsonArray m = shape.value(str("matrix")).toArray();
            if (!expected.isEmpty()) {
                need(m.size() == 6 && match.matrix(node.leaf, {m[0].toDouble(), m[1].toDouble(),
                                                               m[2].toDouble(), m[3].toDouble(),
                                                               m[4].toDouble(), m[5].toDouble()}),
                     str("matrix of ") + node.slot->id);
                expected.insert(str("matrix"), m);
            }
            need(shape == expected,
                 str("%1 is %2 instead of %3").arg(node.slot->id, text(shape), text(expected)));
        } else {
            const QStringList ids =
                textsOf(m_gui->command("query.children", obj({{"object", node.slot->id}}))
                            .value(str("value"))[str("ids")]);
            need(ids.size() == qsizetype(node.children.size()),
                 str("children of ") + node.slot->id);
            for (std::size_t i = 0; i < node.children.size(); ++i)
                need(match.id(node.children[i]->slot, ids[qsizetype(i)]),
                     str("other children of ") + node.slot->id);
        }
        match.commit(m_world->highest);
        for (const NodePtr& child : node.children)
            look(*child, layer, left);
    }
    static QJsonObject shapeOf(const doc::Live& live) {
        if (const auto* r = std::get_if<doc::RectangleShape>(&live))
            return obj({{"x", r->x},
                        {"y", r->y},
                        {"width", r->width},
                        {"height", r->height},
                        {"radius", r->radius}});
        if (const auto* e = std::get_if<doc::EllipseShape>(&live))
            return obj({{"cx", e->cx}, {"cy", e->cy}, {"rx", e->rx}, {"ry", e->ry}});
        if (const auto* p = std::get_if<doc::PolygonShape>(&live))
            return obj({{"cx", p->cx},
                        {"cy", p->cy},
                        {"radius", p->radius},
                        {"vertices", p->vertices},
                        {"angle", p->angle}});
        if (const auto* s = std::get_if<doc::StarShape>(&live))
            return obj({{"cx", s->cx},
                        {"cy", s->cy},
                        {"outer", s->outer},
                        {"inner", s->inner},
                        {"tips", s->tips},
                        {"angle", s->angle}});
        return {};
    }

    void startAnew(const ProjectPath& path, const QJsonObject& made,
                   std::map<QString, DiskPtr> files = {}) {
        need(doneAt(made) == 0, str("no new project: ") + text(made));
        m_world = untouched(path, std::move(files));
        needFileNote(*m_world);
        (void)see();
        m_name = m_gui->command("project.info").value(str("value"))[str("name")].toString();
    }
    static World untouched(const ProjectPath& path, std::map<QString, DiskPtr> files = {}) {
        World w(path);
        State first;
        ModelSheet sheet;
        sheet.slot = std::make_shared<Slot>(Slot{doc::IdKind::Sheet, {}});
        sheet.name = str("Sheet 1");
        sheet.layers.push_back(
            {std::make_shared<Slot>(Slot{doc::IdKind::Layer, {}}), str("Layer 1")});
        sheet.active = sheet.layers[0].slot;
        first.sheets.push_back(sheet);
        w.states = {share(first)};
        w.files = std::move(files);
        return w;
    }

    // Ends as a person would, after which there is nothing to recover.
    void finish() {
        for (auto& guest : m_guests)
            guest.reset();
        QJsonObject args;
        const bool canSave = !m_world->path.isUntitled() && m_world->isOurs;
        const bool saves = canSave && m_random->chance(50);
        if (saves)
            args = obj({{"save", true}});
        else if (m_world->isUnsaved())
            args = obj({{"discard", true}});
        if (m_world->isUnsaved())
            need(codeOf(m_gui->command("project.close")) == u"unsaved_changes" ||
                     codeOf(m_gui->command("project.close")) == u"clients_attached",
                 str("closes in spite of unsaved changes"));
        QJsonObject result;
        // The host first has to notice that the others left.
        need(QTest::qWaitFor([&] {
                 result = m_gui->command("project.close", args);
                 return codeOf(result) != u"clients_attached";
             }),
             str("the guests do not leave"));
        note(str("close %1 -> %2").arg(text(args), text(result)));
        need(codeOf(result).isEmpty(), str("does not close: ") + text(result));
        needGoodEnd(*m_gui);
        m_gui.reset();
        if (saves) {
            std::vector<SlotPtr> made;
            (void)run(*m_world, Actions::save(), {}, &made);
        }
        needFiles("after the normal end");
        need(journals().isEmpty(), str("a normal end leaves ") + journals().join(u' '));
        // The specification says nothing about these.
        if (!recoveryFiles().isEmpty())
            count("a half made journal stayed after a normal end");

        const ProjectPath path = m_world->path;
        m_gui = start(path, Mode::Recover);
        need(codeOf(m_gui->command("project.recover")) == u"not_found",
             str("something to recover after a normal end"));
        needGoodEnd(*m_gui);
        m_gui.reset();
        if (!path.isUntitled() && m_world->isOurs && m_world->files.contains(path.file())) {
            m_gui = start(path, Mode::Open);
            need(doneAt(m_gui->command("project.open")) == 0,
                 str("does not open after a normal end"));
            m_world = opened(*m_world);
            (void)see();
            need(codeOf(m_gui->command("project.close")).isEmpty(), str("does not close"));
            needGoodEnd(*m_gui);
            m_gui.reset();
        }
        // Counted only: the specification does not say who removes them.
        for (const QString& name :
             QDir(m_dir->path()).entryList(QDir::Files | QDir::Hidden | QDir::System))
            if (!m_world->files.contains(file(name)))
                count("files that a killed save left");
    }

    void freshFolder() {
        m_gui.reset();
        for (auto& guest : m_guests)
            guest.reset();
        m_dir = std::make_unique<QTemporaryDir>();
        need(m_dir->isValid() && QDir(m_dir->path()).mkdir(str("run")) &&
                 QFile::setPermissions(file("run"), kAll),
             str("no folder"));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        for (const QString& old : recoveryFiles())
            (void)QFile::remove(old);
        m_log.clear();
        m_calls.clear();
        m_interrupted.clear();
        m_told.clear();
        m_files = 0;
    }

    void oneProject() {
        const ProjectPath path =
            m_random->chance(25) ? ProjectPath::untitled()
                                 : ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value();
        m_gui = start(path, Mode::New);
        startAnew(path, m_gui->command("project.new"));
        const int kills = m_random->from(3, 7);
        for (int i = 0; i < kills; ++i) {
            if (m_random->chance(25))
                joinGuests();
            work(m_random->from(0, 14));
            die();
            comeBack();
            if (m_random->chance(30))
                walk();
            if (m_random->chance(30))
                lookInside();
        }
        finish();
    }

    // ---- Every write

    // The same each time up to the write where the host dies. Returns whether it did.
    bool workUntilDeath(int script, int call, bool isHalf, const QString& log) {
        const ProjectPath path = ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value();
        const HostDeath death(call, isHalf, log);
        m_mayDie = true;
        m_program = dyingHost();
        m_name = str("job");
        m_world = untouched(path);
        const auto isAlive = [&] {
            Random random(7);
            Actions actions(random);
            const auto edit = [&] { return doOne(actions.edit(*m_world->now())); };
            const auto edits = [&](int n) {
                for (int i = 0; i < n; ++i)
                    if (!edit())
                        return false;
                return true;
            };
            const auto saveAs = [&](const char* name, bool overwrites) {
                const auto use = overwrites ? ProjectPath::For::Existing : ProjectPath::For::New;
                return doOne(Actions::saveAs(file(name), ProjectPath::of(file(name), use).value(),
                                             overwrites));
            };
            try {
                m_gui = start(path, Mode::New);
            } catch (const Broken&) {
                return false; // before there was a socket
            }
            const QJsonObject made = m_gui->command("project.new");
            if (codeOf(made) == u"no_reply")
                return false;
            need(doneAt(made) == 0, str("no new project"));
            if (!see())
                return false;
            if (script == 0) {
                if (!edits(6) || !doOne(Actions::save()) || !edits(3) || !doOne(Actions::undo()) ||
                    !saveAs("other.hbl", false) || !edits(2) || !doOne(Actions::save()) ||
                    !saveAs("job.hbl", true) || !edits(2))
                    return false;
            } else if (!edits(4) || !doOne(actions.large(*m_world->now())) ||
                       !saveAs("other.hbl", false) || !doOne(Actions::undo())) {
                return false;
            }
            Action close = Actions::save();
            close.name = "project.close";
            close.args = obj({{"save", true}});
            const std::size_t closed = send(close, str("gui"));
            soon(*m_gui, [&] { return m_gui->replies.contains(m_gui->lastId()); });
            if (!m_gui->replies.contains(m_gui->lastId()))
                return false;
            answer(closed, m_gui->replies.at(m_gui->lastId()));
            m_gui->socket().disconnectFromServer();
            need(m_gui->process->state() == QProcess::NotRunning ||
                     m_gui->process->waitForFinished(20000),
                 str("the host does not end"));
            return m_gui->process->exitStatus() == QProcess::NormalExit;
        }();
        if (m_gui && !isAlive) {
            need(m_gui->process->state() == QProcess::NotRunning ||
                     m_gui->process->waitForFinished(20000),
                 str("the host neither answers nor dies"));
            need(m_gui->process->exitStatus() == QProcess::CrashExit,
                 str("the host left by itself"));
            look(*m_gui);
            if (!m_calls.empty() && !m_calls.back().reply &&
                m_gui->replies.contains(m_gui->lastId()))
                answer(m_calls.size() - 1, m_gui->replies.at(m_gui->lastId()));
        }
        m_mayDie = false;
        m_program = str(HOBEL_SLOW_HOST);
        return !isAlive;
    }
    static QStringList linesOf(const QString& path) {
        return QString::fromUtf8(bytesOf(path)).split(u'\n', Qt::SkipEmptyParts);
    }

    // ---- Damage

    struct Recording {
        ProjectPath path;
        QString journal; // the name of the file
        QByteArray bytes;
        // How long the journal was after each command, and what was true then. The first is
        // what was true before those that are in the file.
        std::vector<std::pair<qsizetype, World>> marks;
        QByteArray project; // the .hbl file, if there is one
        // All that were sent. The history does not have those that were undone and then
        // lost to another edit, nor those without an effect.
        std::set<QString> names = {};

        std::size_t recordAt(qsizetype at) const { // the first mark behind it
            std::size_t i = 0;
            while (i + 1 < marks.size() && marks[i].first <= at)
                ++i;
            return i;
        }
    };
    Recording record() {
        freshFolder();
        Recording r{
            ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value(), {}, {}, {}, {}};
        m_gui = start(r.path, Mode::New);
        startAnew(r.path, m_gui->command("project.new"));
        r.marks.emplace_back(0, *m_world);
        const int edits = m_random->from(8, 16);
        const int saveAfter = m_random->chance(60) ? m_random->from(1, edits - 1) : -1;
        const auto once = [&](const Action& action) {
            const World before = *m_world;
            r.names.insert(str(action.name));
            (void)doOne(action);
            const QStringList files = journals();
            if (files.isEmpty())
                return;
            need(files.size() == 1, str("several journals"));
            r.journal = files[0];
            const QByteArray now = bytesOf(r.journal);
            if (!now.startsWith(r.bytes))
                r.marks = {{0, before}};
            r.bytes = now;
            r.marks.emplace_back(now.size(), *m_world);
        };
        for (int i = 0; i < edits; ++i) {
            const int kind = m_random->from(1, 10);
            once(kind == 1   ? Actions::undo()
                 : kind == 2 ? Actions::redo()
                             : Actions(*m_random).edit(*m_world->now()));
            if (i == saveAfter)
                once(Actions::save());
        }
        // So that something is unsaved, and that the last record is an edit.
        while (true) {
            const std::int64_t before = m_world->revision;
            once(Actions(*m_random).drawing(*m_world->now()));
            if (m_world->revision > before)
                break;
            once(Actions(*m_random).edit(*m_world->now()));
        }
        kill(*m_gui);
        m_gui.reset();
        need(bytesOf(r.journal) == r.bytes, str("the journal changed when the host died"));
        if (QFile::exists(r.path.file()))
            r.project = bytesOf(r.path.file());
        return r;
    }

    // The same without any chance: some circles.
    Recording circles(int n) {
        freshFolder();
        Recording r{
            ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value(), {}, {}, {}, {}};
        m_gui = start(r.path, Mode::New);
        startAnew(r.path, m_gui->command("project.new"));
        for (int i = 0; i < n; ++i) {
            need(doneAt(m_gui->command("draw.circle", obj({{"centre", QJsonArray{i * 10, 0}},
                                                           {"radius", 4},
                                                           {"on", "l1"}}))) == i + 1,
                 str("no circle"));
            r.journal = journals().value(0);
            r.bytes = bytesOf(r.journal);
            r.marks.emplace_back(r.bytes.size(), *m_world);
        }
        kill(*m_gui);
        m_gui.reset();
        return r;
    }

    void put(const Recording& r, const QByteArray& journal) {
        m_gui.reset();
        for (const QString& old : recoveryFiles())
            (void)QFile::remove(old);
        need(QDir().mkpath(QFileInfo(r.journal).path()), str("no folder"));
        write(r.journal, journal);
        need(QFile::setPermissions(r.journal, QFile::ReadOwner | QFile::WriteOwner),
             str("no permissions"));
        if (r.project.isEmpty())
            (void)QFile::remove(r.path.file());
        else
            write(r.path.file(), r.project);
        m_calls.clear();
        m_told.clear();
        m_isToldAgain = false;
    }

    struct Damage {
        QString what;
        QByteArray bytes;
        std::vector<std::size_t> fine; // marks that it may be recovered to
        bool mayBeRefused = true;
        bool mayBeGone = false; // nothing of an edit is left, as far as anyone can see
    };
    Damage damage(const Recording& r) {
        const std::size_t last = r.marks.size() - 1;
        const qsizetype size = r.bytes.size();
        const auto somewhere = [&](qsizetype from, qsizetype to) {
            return qsizetype(m_random->from(int(from), int(to)));
        };
        Damage d{{}, r.bytes, {last}};
        switch (m_random->from(0, 8)) {
        case 0:
        case 1:
        case 2: { // cut off, often in the last records
            const qsizetype at = m_random->chance(30)   ? somewhere(0, r.marks[1].first)
                                 : m_random->chance(50) ? somewhere(r.marks[last - 1].first, size)
                                                        : somewhere(0, size);
            d.bytes.truncate(at);
            d.what = str("cut to %1 of %2 bytes").arg(at).arg(size);
            d.fine.clear();
            // The record that is cut can be the confirmation of a save, without which the
            // rest is the same.
            std::size_t whole = 0;
            while (whole <= last && r.marks[whole].first <= at)
                ++whole;
            d.fine.push_back(whole - 1);
            if (whole <= last)
                d.fine.push_back(whole);
            d.mayBeRefused = d.mayBeGone = whole == 1; // perhaps not even the start is there
            break;
        }
        case 3:
        case 4:
        case 5: { // one byte
            const qsizetype at = m_random->chance(20) ? somewhere(0, 40)
                                 : m_random->chance(20)
                                     ? somewhere(r.marks[last - 1].first, size - 1)
                                     : somewhere(0, size - 1);
            const char change =
                char(m_random->chance(50) ? 1 << m_random->from(0, 7) : m_random->from(1, 255));
            d.bytes[at] = char(d.bytes[at] ^ change);
            const std::size_t k = r.recordAt(at);
            d.what = str("byte %1 of %2 changed, in what command %3 of %4 wrote")
                         .arg(at)
                         .arg(size)
                         .arg(k)
                         .arg(last);
            if (k == last) // looks like one that was never finished
                d.fine.push_back(last - 1);
            break;
        }
        case 6: { // a part is zero, as after a power cut
            const qsizetype at = somewhere(0, size - 1);
            const qsizetype length = std::min(qsizetype(1) << m_random->from(1, 12), size - at);
            d.bytes.replace(at, length, QByteArray(length, '\0'));
            d.what = str("%1 zeros at %2 of %3").arg(length).arg(at).arg(size);
            // After a power cut the end may never have been written. It is one only if no
            // whole record follows.
            if (at + length > r.marks[last - 1].first)
                for (std::size_t i = r.recordAt(at) - 1; i < last; ++i)
                    d.fine.push_back(i);
            d.mayBeGone = r.recordAt(at) == 1 && d.fine.size() > 1;
            break;
        }
        case 7: // more at the end
            for (int i = 0, n = m_random->from(1, 600), isZero = m_random->from(0, 1); i < n; ++i)
                d.bytes.append(isZero ? '\0' : char(m_random->from(0, 255)));
            d.what = str("%1 bytes more").arg(d.bytes.size() - size);
            break;
        default:
            d.bytes = {};
            for (int i = 0, n = m_random->chance(30) ? 0 : m_random->from(1, 5000); i < n; ++i)
                d.bytes.append(char(m_random->from(0, 255)));
            d.what = str("%1 bytes of something else").arg(d.bytes.size());
            d.fine.clear();
            d.mayBeGone = d.bytes.isEmpty();
        }
        return d;
    }

    void tryDamage(const Recording& r) {
        const Damage d = damage(r);
        note(d.what);
        put(r, d.bytes);
        // A cut can make any of them the one that was running.
        m_interrupted.insert(r.names.begin(), r.names.end());
        const bool isThere = !r.project.isEmpty();
        const bool mayBeClean = d.mayBeGone || std::ranges::any_of(d.fine, [&](std::size_t i) {
                                    return !r.marks[i].second.isUnsaved();
                                });
        const auto openIt = [&] {
            m_gui = start(r.path, isThere ? Mode::Open : Mode::New);
            const QJsonObject result = m_gui->command(isThere ? "project.open" : "project.new");
            note(str("open -> %1").arg(text(result)));
            return result;
        };
        if (m_random->chance(40)) {
            const QJsonObject result = openIt();
            if (codeOf(result).isEmpty()) {
                need(mayBeClean, d.what + str(": opens without a word"));
                count("damaged: opens, nothing is unsaved");
                return;
            }
            need(codeOf(result) == u"recovery_required" || codeOf(result) == u"damaged",
                 d.what + str(": ") + text(result));
            needGoodEnd(*m_gui);
        }
        const QJsonObject result = askToRecover(r.path);
        if (!codeOf(result).isEmpty()) {
            needGoodEnd(*m_gui);
            if (codeOf(result) == u"not_found") {
                need(mayBeClean, d.what + str(": nothing to recover"));
                count("damaged: nothing to recover");
            } else {
                need(codeOf(result) == u"damaged", d.what + str(": ") + text(result));
                need(d.mayBeRefused, d.what + str(": refused, but the whole records are good"));
                count("damaged: refused");
            }
            // The person was told, and can work again.
            const QJsonObject opened = openIt();
            need(codeOf(opened).isEmpty(),
                 d.what + str(": does not open after recovery was refused: ") + text(opened));
            return;
        }
        std::vector<World> worlds;
        for (const std::size_t i : d.fine)
            worlds.push_back(r.marks[i].second);
        need(!worlds.empty(), d.what + str(": recovered from nothing"));
        // If no edit is left in the journal, the file is all there is.
        if (d.mayBeGone && isThere)
            worlds.push_back(opened(r.marks.back().second));
        std::size_t which = 0;
        try {
            which = recovered(result, worlds);
        } catch (const Broken& broken) {
            fail(d.what + str(": ") + broken.why);
        }
        if (which == d.fine.size()) {
            count("damaged: recovered the saved file");
            return;
        }
        count(d.fine[which] == r.marks.size() - 1 ? "damaged: recovered everything"
                                                  : "damaged: recovered the commands before");
        // The rest of a torn record must not get in the way of what comes next.
        if (m_random->chance(60)) {
            m_world = worlds[which];
            m_world->files.clear();
            for (int i = m_random->from(1, 3); i > 0; --i)
                (void)doOne(Actions(*m_random).edit(*m_world->now()));
            kill(*m_gui);
            m_gui.reset();
            const QJsonObject again = askToRecover(r.path);
            need(codeOf(again).isEmpty() || !m_world->isUnsaved(),
                 d.what + str(": does not recover a second time: ") + text(again));
            if (codeOf(again).isEmpty()) {
                std::vector<World> one{*m_world};
                try {
                    (void)recovered(again, one);
                } catch (const Broken& broken) {
                    fail(d.what + str(", and later: ") + broken.why);
                }
            }
            count("damaged: worked on and killed again");
        }
    }

    template <typename Body> void guarded(Body body) {
        try {
            body();
        } catch (const Broken& broken) {
            for (const QString& line : m_log.last(std::min<qsizetype>(60, m_log.size())))
                qInfo("%ls", qUtf16Printable(line.left(400)));
            QFAIL(qPrintable(broken.why));
        }
    }

private slots:
    void initTestCase() { qputenv("HOBEL_TEST_FILES", "1"); }

    void randomMoments() {
        const int projects = numberFrom("HOBEL_KILLING_PROJECTS", kProjects);
        const int seed = numberFrom("HOBEL_KILLING_SEED", 20261223);
        qInfo("%d projects from seed %d", projects, seed);
        for (int i = 0; i < projects && !QTest::currentTestFailed(); ++i) {
            m_random = std::make_unique<Random>(std::uint64_t(seed + i));
            guarded([&] {
                freshFolder();
                oneProject();
            });
            if (QTest::currentTestFailed())
                qInfo("This was the project of HOBEL_KILLING_SEED=%d.", seed + i);
        }
    }

    // The same work again and again, and the host dies at another of its writes each time.
    // HOBEL_KILLING_POINTS is how many of them, and a large number means all.
    void everyWrite_data() {
        QTest::addColumn<int>("script");
        QTest::newRow("small steps") << 0;
        QTest::newRow("much at once") << 1;
    }
    void everyWrite() {
        if (dyingHost().isEmpty())
            QSKIP("Only on Linux.");
        QFETCH(const int, script);
        const int points = numberFrom("HOBEL_KILLING_POINTS", kPoints) / 2;
        m_random =
            std::make_unique<Random>(std::uint64_t(numberFrom("HOBEL_KILLING_SEED", 20261223)));
        const QString log = m_logs.filePath(str("calls"));
        (void)QFile::remove(log); // the row before wrote one too
        QStringList calls;
        guarded([&] {
            freshFolder();
            need(!workUntilDeath(script, 0, false, log), str("died without a reason"));
            need(journals().isEmpty(), str("a normal end leaves something"));
            calls = linesOf(log);
        });
        if (QTest::currentTestFailed())
            return;
        QVERIFY(calls.size() > 20);
        std::vector<std::pair<int, bool>> all;
        for (int i = 1; i <= calls.size(); ++i) {
            all.emplace_back(i, false);
            if (calls[i - 1].section(u' ', 1, 1).endsWith(str("write")))
                all.emplace_back(i, true);
        }
        qInfo("%lld file changing calls, %d of %d ways to die", qlonglong(calls.size()),
              std::min(points, int(all.size())), int(all.size()));
        while (int(all.size()) > points)
            all.erase(all.begin() + m_random->from(0, int(all.size()) - 1));
        m_diesInRecovery = true;
        for (const auto& [call, isHalf] : all) {
            guarded([&] {
                freshFolder();
                note(str("dies %1 %2")
                         .arg(isHalf ? str("half way in") : str("before"), calls[call - 1]));
                if (!workUntilDeath(script, call, isHalf, {})) {
                    // How often a journal is flushed depends on the time.
                    count("had fewer writes this time");
                    need(journals().isEmpty(), str("a normal end leaves something"));
                    return;
                }
                count("killed at a write");
                comeBack();
                work(3);
                finish();
            });
            if (QTest::currentTestFailed())
                return;
        }
    }

    // A crash can only cut the journal off. If something is wrong before records that are
    // whole, then what they say was acknowledged and must not disappear without a word.
    void holesInTheMiddle_data() {
        QTest::addColumn<QString>("what");
        for (const char* what : {"byte changed", "zeros", "record missing", "record twice"})
            QTest::newRow(what) << str(what);
    }
    void holesInTheMiddle() {
        QFETCH(const QString, what);
        guarded([&] {
            const Recording r = circles(4);
            const qsizetype from = r.marks[0].first; // the second circle
            const qsizetype length = r.marks[1].first - from;
            QByteArray bytes = r.bytes;
            if (what == u"byte changed")
                bytes[from + length / 2] = char(bytes[from + length / 2] ^ 1);
            else if (what == u"zeros")
                bytes.replace(from, length, QByteArray(length, '\0'));
            else if (what == u"record missing")
                bytes.remove(from, length);
            else
                bytes.insert(from, r.bytes.mid(from, length));
            put(r, bytes);
            const QJsonObject result = askToRecover(r.path);
            const QString outcome =
                codeOf(result).isEmpty() ? str("revision %1").arg(doneAt(result)) : codeOf(result);
            QCOMPARE(outcome, str("damaged"));
        });
    }

    // One bit is another, in turn at places all over the journal. A number that is only a little
    // wrong still makes a project, and nobody would notice. HOBEL_KILLING_PLACES is how many,
    // and a large number means every byte.
    void oneBit() {
        const int seed = numberFrom("HOBEL_KILLING_SEED", 20261223);
        m_random = std::make_unique<Random>(std::uint64_t(seed));
        QStringList wrong;
        guarded([&] {
            const Recording r = circles(4);
            // Damage to the last one looks like a record that was cut off.
            const qsizetype end = r.marks[2].first;
            const qsizetype places =
                std::min<qsizetype>(end, numberFrom("HOBEL_KILLING_PLACES", kPlaces));
            for (qsizetype i = 0; i < places; ++i) {
                const qsizetype from = end * i / places, to = end * (i + 1) / places;
                const qsizetype at = m_random->from(int(from), int(to) - 1);
                const int bit = m_random->from(0, 7);
                QByteArray bytes = r.bytes;
                bytes[at] = char(bytes[at] ^ (1 << bit));
                put(r, bytes);
                const QJsonObject result = askToRecover(r.path);
                if (codeOf(result) != u"damaged")
                    wrong << str("bit %1 of byte %2 of %3: %4")
                                 .arg(bit)
                                 .arg(at)
                                 .arg(end)
                                 .arg(text(result));
                if (codeOf(result) != u"no_reply") // it crashed, and the others still count
                    needGoodEnd(*m_gui);
                count("one bit changed");
            }
        });
        for (const QString& line : wrong)
            qInfo("%ls", qUtf16Printable(line));
        QCOMPARE(wrong.size(), 0);
    }

    // Acceptance test 8: the host dies between replacing the file of a save-as and confirming
    // it, and somebody works on the new path before the old one is recovered.
    void oldPathAfterSaveAs_data() {
        QTest::addColumn<bool>("isOpen");
        QTest::newRow("the new path is open") << true;
        QTest::newRow("the new path has a journal") << false;
    }
    void oldPathAfterSaveAs() {
        if (dyingHost().isEmpty())
            QSKIP("Only on Linux.");
        QFETCH(const bool, isOpen);
        guarded([&] {
            const auto pathOf = [&](const char* name, ProjectPath::For use) {
                return ProjectPath::of(file(name), use).value();
            };
            const QJsonObject circle =
                obj({{"centre", QJsonArray{0, 0}}, {"radius", 4}, {"on", "l1"}});
            const QString log = m_logs.filePath(str("save as"));
            // Returns whether the host is still there.
            const auto work = [&](int diesAt) {
                freshFolder();
                const HostDeath death(diesAt, false, log);
                m_program = dyingHost();
                m_gui = start(pathOf("job.hbl", ProjectPath::For::New), Mode::New);
                m_program = str(HOBEL_SLOW_HOST);
                need(doneAt(m_gui->command("project.new")) == 0, str("no new project"));
                need(doneAt(m_gui->command("draw.circle", circle)) == 1, str("no circle"));
                need(doneAt(m_gui->command("project.save")) == 1, str("no save"));
                need(doneAt(m_gui->command("draw.circle", circle)) == 2, str("no circle"));
                (void)m_gui->sendCommand("project.save-as", obj({{"path", file("other.hbl")}}));
                soon(*m_gui, [&] { return m_gui->replies.contains(m_gui->lastId()); });
                return m_gui->replies.contains(m_gui->lastId());
            };
            // The number of the last call that made the new file, and how many did.
            const auto replacedBy = [&] {
                const QStringList calls = linesOf(log);
                std::pair<int, int> found{0, 0};
                for (int i = 0; i < calls.size(); ++i)
                    if (calls[i].endsWith(str("/other.hbl")))
                        found = {i + 1, found.second + 1};
                return found;
            };
            // The thread that flushes the journal makes calls too, when its time comes. So the
            // number can be another one the next time, and then it dies elsewhere.
            bool isPlace = false;
            for (int attempt = 0; attempt < 10 && !isPlace; ++attempt) {
                (void)QFile::remove(log);
                need(work(0), str("died without a reason"));
                kill(*m_gui);
                const auto [replaced, times] = replacedBy();
                need(replaced > 0, str("no call makes the new file"));

                (void)QFile::remove(log);
                const bool isAlive = work(replaced + 1);
                isPlace = replacedBy() == std::pair(replaced, times);
                need(!isPlace || !isAlive, str("the host does not die"));
                if (!isPlace && m_gui->process->state() != QProcess::NotRunning)
                    kill(*m_gui);
            }
            need(isPlace, str("it never dies at the right place"));
            const ProjectPath from = pathOf("job.hbl", ProjectPath::For::Existing);
            const ProjectPath to = pathOf("other.hbl", ProjectPath::For::Existing);
            need(m_gui->process->waitForFinished(20000), str("the host does not die"));
            need(QFile::exists(to.file()) && hasJournal(from) && !hasJournal(to),
                 str("did not die between the replacement and the confirmation"));
            const QByteArray before = bytesOf(from.file());
            const QByteArray after = bytesOf(to.file());

            auto other = start(to, Mode::Open);
            need(doneAt(other->command("project.open")) == 0, str("the new path does not open"));
            need(doneAt(other->command("draw.circle", circle)) == 1, str("no circle"));
            if (!isOpen)
                kill(*other);

            // The save-as does not count, now or after another crash.
            for (int i = 0; i < 2; ++i) {
                QJsonObject result = askToRecover(from);
                // It says so once, and names the other file.
                QJsonObject value = result.value(str("value")).toObject();
                const QJsonArray notes = value.take(str("notes")).toArray();
                QCOMPARE(notes.size(), i == 0 ? 1 : 0);
                if (i == 0) {
                    const QJsonObject note = notes[0].toObject();
                    QCOMPARE(note.value(str("code")).toString(), str("save_unconfirmed"));
                    QCOMPARE(note.value(str("path")).toString(), to.file());
                }
                result.insert(str("value"), value);
                QCOMPARE(text(result), text(obj({{"changed", QJsonArray{}},
                                                 {"created", QJsonArray{}},
                                                 {"deleted", QJsonArray{}},
                                                 {"revision", 2},
                                                 {"value", QJsonObject{}}})));
                const QJsonObject told = fileNote();
                QCOMPARE(told.value(str("path")).toString(), from.shared());
                QCOMPARE(told.value(str("saved_revision")).toInt(-1), 1);
                QVERIFY(hasJournal(from) && hasJournal(to));
                kill(*m_gui);
                if (isOpen && i == 0) {
                    // Without its lock the new path is free, but the record is withdrawn.
                    QCOMPARE(doneAt(other->command("draw.circle", circle)), 2);
                    QVERIFY(codeOf(other->command("project.close", obj({{"discard", true}})))
                                .isEmpty());
                    needGoodEnd(*other);
                    QVERIFY(!hasJournal(to));
                    const QJsonObject again = askToRecover(from);
                    QCOMPARE(doneAt(again), 2);
                    QCOMPARE(fileNote().value(str("path")).toString(), from.shared());
                    kill(*m_gui);
                    break;
                }
            }
            QCOMPARE(bytesOf(from.file()), before);
            QCOMPARE(bytesOf(to.file()), after);
            QCOMPARE(doneAt(askToRecover(from)), 2);
            QCOMPARE(doneAt(m_gui->command("project.save")), 2);
            QVERIFY(codeOf(m_gui->command("project.close")).isEmpty());
            needGoodEnd(*m_gui);
            QVERIFY(!hasJournal(from));
            if (!isOpen) {
                QCOMPARE(doneAt(askToRecover(to)), 1);
                QCOMPARE(fileNote().value(str("path")).toString(), to.shared());
                QVERIFY(
                    codeOf(m_gui->command("project.close", obj({{"discard", true}}))).isEmpty());
                needGoodEnd(*m_gui);
            }
            QCOMPARE(bytesOf(to.file()), after);
            QCOMPARE(journals().size(), 0);
        });
    }

    // `interrupted` is "the command that was running when the program ended".
    void toldTwice() {
        guarded([&] {
            const Recording r = circles(2);
            put(r, r.bytes.first(r.bytes.size() - 1));
            const auto interrupted = [](const QJsonObject& result) {
                return result.value(str("value"))[str("interrupted")].toString();
            };
            QCOMPARE(interrupted(askToRecover(r.path)), str("draw.circle"));
            kill(*m_gui); // while nothing runs
            m_gui.reset();
            const QJsonObject again = askToRecover(r.path);
            QCOMPARE(doneAt(again), 1);
            QCOMPARE(interrupted(again), QString());
        });
    }

    // Who can have made the step of revision 6, by the replies: "y" lists a change, "n" lists
    // nothing, "-" never came. One letter for each client, all of which sent the same.
    void whoseStep_data() {
        QTest::addColumn<QByteArray>("name");
        QTest::addColumn<QByteArray>("told");
        QTest::addColumn<QStringList>("authors");
        const auto row = [](const char* name, const char* told, const char* authors) {
            QTest::addRow("%s %s", name, told) << QByteArray(name) << QByteArray(told)
                                               << str(authors).split(u' ', Qt::SkipEmptyParts);
        };
        row("layer.lock", "yn", "cli");
        row("layer.lock", "ny", "gui");
        row("layer.lock", "nny", "mcp");
        row("layer.lock", "yy", "");
        row("layer.lock", "nn", "");
        row("layer.lock", "n-", "gui");
        row("layer.lock", "-n", "cli");
        row("layer.lock", "y-", "cli");
        row("layer.lock", "nn-", "mcp");
        row("sheet.reorder", "nnn", "cli gui mcp");
        row("sheet.reorder", "n-", "cli gui");
    }
    void whoseStep() {
        QFETCH(const QByteArray, name);
        QFETCH(const QByteArray, told);
        QFETCH(const QStringList, authors);
        const auto from = std::make_shared<const State>();
        const auto to = std::make_shared<const State>();
        World before(ProjectPath::untitled());
        before.states = {from};
        before.revision = 5;
        const Action action{name.constData(), {}, [=](const StatePtr&, Draft&) { return to; }};
        const QString clients[] = {str("cli"), str("gui"), str("mcp")};
        std::vector<Call> calls;
        std::set<std::size_t> left;
        for (std::size_t i = 0; i < std::size_t(told.size()); ++i) {
            Call call{action, clients[i], {}, {}};
            if (told[qsizetype(i)] != '-')
                call.reply = obj({{"revision", 6},
                                  {"changed", told[qsizetype(i)] == 'y' ? QJsonArray{str("l1")}
                                                                        : QJsonArray{}}});
            calls.push_back(call);
            left.insert(i);
        }
        std::vector<World> worlds;
        Stuck stuck;
        become(before, calls, left, worlds, stuck);
        std::set<QString> found;
        for (const World& w : worlds) {
            QCOMPARE(w.revision, 6);
            QCOMPARE(w.steps.size(), std::size_t{1});
            found.insert(w.steps[0].author);
        }
        QCOMPARE(QStringList(found.begin(), found.end()), authors);
    }

    // The same with the real host: whose step it is follows from the replies, in the history of the
    // living host and after a crash. sheet.reorder is the command whose replies do not tell.
    void sameCommandOnHost() {
        guarded([&] {
            freshFolder();
            const ProjectPath path =
                ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value();
            m_gui = start(path, Mode::New);
            startAnew(path, m_gui->command("project.new"));
            joinGuests();
            need(doneAt(m_gui->command("sheet.add")) == 1, str("no second sheet"));
            const auto history = [&] {
                return m_gui->command("project.history")
                    .value(str("value"))[str("steps")]
                    .toArray();
            };
            QStringList authors{str("gui")};
            Random random(1);
            const int rounds = 40;
            int turned = 0;
            QStringList raced; // who made the step where both were free to
            bool isLocked = false;
            int place = 0; // of the first sheet
            for (int i = 0; i < rounds; ++i) {
                const bool isLock = i % 4 != 3;
                const char* const name = isLock ? "layer.lock" : "sheet.reorder";
                const QJsonObject args =
                    isLock ? obj({{"id", "l1"}, {"locked", i % 2 == 0}})
                           : obj({{"id", "s1"}, {"position", i % 8 == 3 ? 1 : 0}});
                // Whichever of the two comes first makes a step, unless it is so already.
                const bool wasLocked = isLocked;
                const int from = place;
                if (isLock)
                    isLocked = i % 2 == 0;
                else
                    place = i % 8 == 3 ? 1 : 0;
                const bool isDue = isLocked != wasLocked || place != from;
                QStringList order{str("gui"), str("cli")};
                if (random.chance(50))
                    order.swapItemsAt(0, 1);
                // On a busy machine the host may find both at once every time. So that each client
                // makes steps all the same, the second one sometimes waits for the first's answer.
                const bool isOneByOne = i % 8 == 1;
                if (isOneByOne)
                    order = {str(i % 16 == 1 ? "gui" : "cli"), str(i % 16 == 1 ? "cli" : "gui")};
#ifdef Q_OS_UNIX
                // So that it finds both at once and does not simply take the first one first. It
                // then always takes the same client first, so not every time.
                const auto pid = pid_t(m_gui->process->processId());
                if (random.chance(50) && !isOneByOne)
                    need(::kill(pid, SIGSTOP) == 0, str("cannot stop the host"));
#endif
                std::map<QString, QJsonObject> replies;
                for (const QString& author : order) {
                    Peer& peer = client(author);
                    (void)peer.sendCommand(name, args);
                    if (isOneByOne)
                        replies[author] = Peer::content(peer.reply(peer.lastId()));
                }
#ifdef Q_OS_UNIX
                need(::kill(pid, SIGCONT) == 0, str("cannot wake the host"));
#endif
                QStringList tellers;
                for (const QString& author : order) {
                    Peer& peer = client(author);
                    const QJsonObject reply =
                        isOneByOne ? replies[author] : Peer::content(peer.reply(peer.lastId()));
                    const std::int64_t at = doneAt(reply);
                    need(at == authors.size() + 1 || at == authors.size(),
                         str("unexpected reply ") + text(reply));
                    if (tellsOfAChange(reply))
                        tellers << author;
                }
                const QJsonArray steps = history();
                if (steps.size() == authors.size()) {
                    need(tellers.isEmpty(), str("told of a change that made no step"));
                    need(!isDue, str("the step of round %1 is lost").arg(i));
                    continue;
                }
                need(isDue, str("round %1 changed nothing and made a step").arg(i));
                need(steps.size() == authors.size() + 1, str("two steps of one change"));
                const QString author = steps.last()[str("author")].toString();
                need(!isOneByOne || author == order[0], str("the step is not of the first one"));
                if (isLock)
                    need(tellers == QStringList(author),
                         str("the step is of %1, told: %2").arg(author, tellers.join(u' ')));
                else
                    need(tellers.isEmpty(), str("sheet.reorder lists something"));
                turned += author != order[0];
                if (!isOneByOne)
                    raced << author;
                authors << author;
            }
            qInfo("%lld steps, %lld of them by cli, %d by the one who sent second",
                  qint64(authors.size()), qint64(authors.count(str("cli"))), turned);
            // Who wins a race is up to the host, so this is only told.
            if (!raced.contains(str("gui")) || !raced.contains(str("cli")))
                qInfo("One client won all %lld races.", qint64(raced.size()));
            need(authors.mid(1).contains(str("gui")) && authors.contains(str("cli")),
                 str("only one client made steps"));
            const QJsonArray before = history();
            kill(*m_gui);
            for (auto& guest : m_guests)
                guest.reset();
            need(doneAt(askToRecover(path)) == authors.size(), str("another revision"));
            QCOMPARE(history(), before);
        });
    }

    // The reply that tells of the change waits behind a long view when the host dies, while
    // the other client already knows that its own command changed nothing.
    void lostReplyOnHost() {
        guarded([&] {
            freshFolder();
            const ProjectPath path =
                ProjectPath::of(file("job.hbl"), ProjectPath::For::New).value();
            m_random = std::make_unique<Random>(1);
            m_gui = start(path, Mode::New);
            startAnew(path, m_gui->command("project.new"));
            joinGuests();
            for (int i = 0; i < 6; ++i)
                (void)doOne(Actions(*m_random).large(*m_world->now()));
            Action lock{"layer.lock", obj({{"id", "l1"}, {"locked", true}}),
                        [](const StatePtr& before, Draft&) -> StatePtr {
                            if (before->sheets[0].layers[0].locked)
                                return before;
                            State next = *before;
                            next.sheets[0].layers[0].locked = true;
                            return share(std::move(next));
                        }};
            m_gui->socket().setReadBufferSize(1); // so that it does not read the view
            (void)m_gui->send("view.subscribe");
            QTest::qWait(100);
            (void)send(lock, str("gui"));
            QTest::qWait(100);
            const std::size_t second = send(lock, str("cli"));
            Peer& cli = client(str("cli"));
            answer(second, cli.reply(cli.lastId()));
            need(doneAt(*m_calls[second].reply) == m_world->revision + 1 &&
                     !tellsOfAChange(*m_calls[second].reply),
                 str("the second one made the step"));
            kill(*m_gui);
            m_gui->socket().setReadBufferSize(0);
            drain();
            need(!m_calls[0].reply, str("the first reply came"));
            std::vector<World> worlds = possible();
            m_gui.reset();
            for (auto& guest : m_guests)
                guest.reset();
            recover(path, {}, worlds);
            QCOMPARE(m_world->steps.back().author, str("gui"));
            kill(*m_gui);
        });
    }

    void damagedJournal() {
        const int damages = numberFrom("HOBEL_KILLING_DAMAGES", kDamages);
        const int seed = numberFrom("HOBEL_KILLING_SEED", 20261223);
        // Each is on its own, so one that goes wrong does not keep the others from running.
        QStringList wrong;
        for (int done = 0; done < damages; done += 12) {
            m_random = std::make_unique<Random>(std::uint64_t(seed + done));
            guarded([&] {
                const Recording r = record();
                for (int i = 0; i < 12; ++i)
                    try {
                        tryDamage(r);
                    } catch (const Broken& broken) {
                        wrong << str("seed %1: %2").arg(seed + done).arg(broken.why);
                    }
            });
            if (QTest::currentTestFailed())
                return;
        }
        for (const QString& line : wrong)
            qInfo("%ls", qUtf16Printable(line));
        QCOMPARE(wrong.size(), 0);
    }

    void cleanupTestCase() {
        for (const auto& [what, n] : m_count)
            qInfo("%6d %ls", n, qUtf16Printable(what));
    }

    void cleanup() {
        m_mayDie = false;
        m_diesInRecovery = false;
        m_program = str(HOBEL_SLOW_HOST);
        m_gui.reset();
        for (auto& guest : m_guests)
            guest.reset();
    }
};

HOBEL_TEST_MAIN(KillingRecoveryTest)
#include "killing_recovery.moc"
