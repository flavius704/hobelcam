// SPDX-License-Identifier: EUPL-1.2
// docs/protocol.md against a real host process over its real socket.
#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/registry.h"
#include "proto/view.h"
#include "support/peer.h"
#include "support/test_parts.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <memory>
#include <vector>

using namespace hobel;
using namespace hobel::proto;
using namespace hobel::test;
using namespace std::chrono_literals;

namespace {

#if defined(__SANITIZE_ADDRESS__)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif

} // namespace

class HostTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }

    ProjectPath project() const {
        QFile made(file("job.hbl"));
        if (!made.exists() && !made.open(QIODevice::WriteOnly))
            qFatal("cannot create the project");
        return ProjectPath::of(file("job.hbl"), ProjectPath::For::Existing).value();
    }

    // `code` of a refusal goes there.
    std::unique_ptr<Peer> connectAs(Role role, QString* code = nullptr,
                                    FindTimes times = test::patientTimes(),
                                    bool mayStart = true) const {
        HostFinder finder(Registry::open().value(), project(), role, Mode::Open,
                          mayStart ? str(HOBEL_SLOW_HOST) : QString(), times);
        std::unique_ptr<Peer> peer;
        QString failure;
        connect(&finder, &HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        connect(&finder, &HostFinder::failed, &finder, [&](const doc::Error& e) {
            failure = e.code;
            if (!code)
                qWarning("%ls: %ls", qUtf16Printable(e.code), qUtf16Printable(e.message));
        });
        finder.start();
        (void)QTest::qWaitFor([&] { return peer || !failure.isEmpty(); }, test::kPatience);
        if (code)
            *code = failure;
        return peer;
    }
    // Starts a host and has it make a project.
    std::unique_ptr<Peer> open(Role role, const QJsonObject& args = {}) const {
        auto peer = connectAs(role);
        if (!peer || !peer->hello.isOwner || peer->hello.isReady ||
            revisionOf(peer->command("project.open", args)) != 0)
            return nullptr;
        return peer;
    }
    std::unique_ptr<Peer> join(Role role) const { return connectAs(role, nullptr, {}, false); }

    static FindTimes shortTimes() {
        FindTimes times;
        times.total = 600ms;
        return times;
    }

    std::unique_ptr<QLocalSocket> connectRaw(const HostRecord& record) const {
        auto socket = std::make_unique<QLocalSocket>();
        socket->connectToServer(Registry::open().value().address(record).value());
        return socket->waitForConnected(5000) ? std::move(socket) : nullptr;
    }
    QJsonObject helloOf(const HostRecord& record) const {
        return obj({{"major", 1},
                    {"minor", 0},
                    {"role", "mcp"},
                    {"instance", record.instance},
                    {"path", record.path}});
    }

    // The owner's end is the end of the host.
    static bool leave(std::unique_ptr<Peer> owner) {
        const auto process = std::move(owner->process);
        owner.reset();
        return process->state() == QProcess::NotRunning ||
               QTest::qWaitFor([&] { return process->state() == QProcess::NotRunning; }, 20000);
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qunsetenv("HOBEL_TEST_LIMIT");
        qunsetenv("HOBEL_TEST_GOODBYE");
    }

    // ---- Hello and loading

    void loading() {
        auto gui = connectAs(Role::Gui);
        QVERIFY(gui && gui->process);
        QVERIFY(!gui->hello.isReady && gui->hello.isOwner);
        const ProjectPath path = project();
        const auto told = [&](const QJsonValue& saved) {
            return obj(
                {{"path", path.shared()}, {"shown", path.file()}, {"saved_revision", saved}});
        };
        QCOMPARE(gui->next("session.file"), told(QJsonValue()));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QCOMPARE(codeOf(gui->command("project.info")), str("no_project"));
        QCOMPARE(codeOf(gui->call("view.subscribe")), str("no_project"));
        QCOMPARE(codeOf(gui->command("project.new")), str("not_allowed"));
        // Nobody else can come before there is a project.
        QString code;
        QVERIFY(!connectAs(Role::Mcp, &code, shortTimes()));
        QCOMPARE(code, str("busy"));

        const auto id = gui->sendCommand("project.open", obj({{"rows", 2}, {"ms", 1500}}));
        const auto progress = gui->next("progress");
        QVERIFY(progress);
        QCOMPARE(*progress, obj({{"id", id}, {"fraction", QJsonValue()}, {"message", "Reading"}}));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QVERIFY(!gui->replies.contains(id));
        QVERIFY(!gui->has("session.file"));
        QCOMPARE(Peer::content(gui->reply(id)), obj({{"revision", 0},
                                                     {"created", QJsonArray()},
                                                     {"changed", QJsonArray()},
                                                     {"deleted", QJsonArray()},
                                                     {"value", QJsonObject()}}));
        QCOMPARE(gui->next("session.file"), told(0));
        QCOMPARE(codeOf(gui->command("project.open")), str("not_allowed"));

        auto mcp = join(Role::Mcp);
        QVERIFY(mcp && mcp->hello.isReady && !mcp->hello.isOwner);
        QCOMPARE(mcp->next("session.file"), told(0));
        QVERIFY(!mcp->has("session.clients"));
        QVERIFY(leave(std::move(gui)));
        QVERIFY(!Registry::open().value().find(project()).value());
    }

    void loadingFails() {
        auto gui = connectAs(Role::Gui);
        QVERIFY(gui);
        const QJsonObject refused = gui->command("project.open", obj({{"fail", true}}));
        QCOMPARE(codeOf(refused), str("damaged"));
        QVERIFY(gui->isClosed());
        QVERIFY(leave(std::move(gui)));
        QVERIFY(!Registry::open().value().find(project()).value());
        QVERIFY(open(Role::Gui)); // the path is free again
    }

    void loadingIsCancelled() {
        auto gui = connectAs(Role::Gui);
        QVERIFY(gui);
        const auto id = gui->sendCommand("project.open", obj({{"ms", 60000}}));
        QCOMPARE(gui->call("cancel", obj({{"id", id}})), obj({{"accepted", true}}));
        QCOMPARE(codeOf(Peer::content(gui->reply(id))), str("cancelled"));
        QVERIFY(gui->isClosed());
        QVERIFY(leave(std::move(gui)));
    }

    void helloRefused_data() {
        QTest::addColumn<QJsonObject>("change");
        QTest::addColumn<int>("number");
        QTest::addColumn<QString>("code");
        const auto row = [](const char* name, QJsonObject change, int number, const char* code) {
            QTest::newRow(name) << change << number << str(code);
        };
        row("other major", obj({{"major", 2}, {"shape", "new"}}), -32000, "version");
        row("no major", obj({{"major", QJsonValue()}}), -32602, "invalid_params");
        row("half major", obj({{"major", 1.5}}), -32602, "invalid_params");
        row("minor", obj({{"minor", -1}}), -32602, "invalid_params");
        row("role", obj({{"role", "admin"}}), -32602, "invalid_params");
        row("instance", obj({{"instance", QString(32, u'0')}}), -32005, "stale_instance");
        row("path", obj({{"path", "/elsewhere.hbl"}}), -32010, "path_changed");
        row("unknown field", obj({{"colour", "red"}}), -32602, "invalid_params");
        row("starter", obj({{"starter", 7}}), -32602, "invalid_params");
        row("second window", obj({{"role", "gui"}}), -32002, "busy");
    }
    void helloRefused() {
        QFETCH(QJsonObject, change);
        QFETCH(int, number);
        QFETCH(QString, code);
        qputenv("HOBEL_TEST_GOODBYE", "300");
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        auto socket = connectRaw(gui->record);
        QVERIFY(socket);
        Peer peer(std::move(socket));
        QJsonObject params = helloOf(gui->record);
        for (auto it = change.begin(); it != change.end(); ++it)
            params.insert(it.key(), it.value());
        const Response response = peer.reply(peer.send("hello", params));
        const auto* error = std::get_if<RpcError>(&response.outcome);
        QVERIFY(error);
        QCOMPARE(error->number, number);
        QCOMPARE(error->code(), code);
        QVERIFY(error->data.value(str("revision")).isNull());
        if (code == u"version")
            QCOMPARE(error->data.value(str("major")).toInt(), 1);
        QVERIFY(peer.isClosed(4000));
        // The others notice nothing.
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QVERIFY(!gui->next("session.clients", 0)->value(str("clients")).toArray().size());
    }

    void laterMinorVersion() {
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        Peer peer(connectRaw(gui->record));
        QJsonObject params = helloOf(gui->record);
        params.insert(str("minor"), 9);
        const QJsonObject reply = peer.call("hello", params);
        QCOMPARE(reply, obj({{"major", 1},
                             {"minor", 0},
                             {"instance", gui->record.instance},
                             {"revision", 0},
                             {"state", "ready"},
                             {"owner", false}}));
    }

    void strangers() {
        qputenv("HOBEL_TEST_LIMIT", "1500");
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        // Says nothing.
        Peer silent(connectRaw(gui->record));
        // Stops within a frame, after a good start.
        Peer partial(connectRaw(gui->record));
        QVERIFY(!codeOf(partial.call("hello", helloOf(gui->record))).size());
        partial.socket().write(QByteArray("\x09\0\0\0\1{", 6));
        // Is not a client of this protocol at all.
        Peer web(connectRaw(gui->record));
        web.socket().write("GET / HTTP/1.1\r\n\r\n");
        // Does not begin with hello.
        Peer eager(connectRaw(gui->record));
        const QJsonObject refused = eager.command("project.info");
        QCOMPARE(codeOf(refused), str("invalid_request"));
        // Is well.
        auto good = join(Role::Mcp);
        QVERIFY(good);
        QVERIFY(web.isClosed(1000));
        QVERIFY(eager.isClosed(4000));
        QVERIFY(silent.isClosed(4000));
        QVERIFY(partial.isClosed(4000));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QCOMPARE(good->call("ping"), obj({{"revision", 0}}));
    }

    void starterNeverComes() {
        qputenv("HOBEL_TEST_LIMIT", "300");
        QProcess host;
        host.start(str(HOBEL_SLOW_HOST),
                   {str("host"), str("--path"), project().toPass(), str("--mode"), str("open"),
                    str("--starter"), randomId()});
        QVERIFY(host.waitForFinished(20000));
        QCOMPARE(host.exitStatus(), QProcess::NormalExit);
        QCOMPARE(host.exitCode(), 1);
        QVERIFY(!Registry::open().value().find(project()).value());
    }

    void startsRefused_data() {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<int>("exitCode");
        const QString id = QString(32, u'a');
        QTest::newRow("none") << QStringList{} << 1;
        QTest::newRow("no starter")
            << QStringList{str("--path"), str("JOB"), str("--mode"), str("open")} << 1;
        QTest::newRow("bad starter") << QStringList{str("--path"), str("JOB"),       str("--mode"),
                                                    str("open"),   str("--starter"), str("x")}
                                     << 1;
        QTest::newRow("bad mode") << QStringList{str("--path"), str("JOB"),       str("--mode"),
                                                 str("peek"),   str("--starter"), id}
                                  << 1;
        QTest::newRow("new, but there is a file")
            << QStringList{str("--path"), str("JOB"),       str("--mode"),
                           str("new"),    str("--starter"), id}
            << 1;
        QTest::newRow("busy") << QStringList{str("--path"), str("JOB"),       str("--mode"),
                                             str("open"),   str("--starter"), id}
                              << 2;
    }
    void startsRefused() {
        QFETCH(QStringList, arguments);
        QFETCH(int, exitCode);
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        arguments.replaceInStrings(str("JOB"), project().toPass());
        QProcess host;
        host.start(str(HOBEL_SLOW_HOST), QStringList{str("host")} + arguments);
        QVERIFY(host.waitForFinished(20000));
        QCOMPARE(host.exitCode(), exitCode);
        QVERIFY(!host.readAllStandardError().trimmed().isEmpty());
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
    }

    // ---- Who is there

    void clientsComeAndGo() {
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        QCOMPARE(gui->next("session.clients"), obj({{"clients", QJsonArray()}}));
        auto mcp = join(Role::Mcp);
        QVERIFY(mcp);
        const auto one = gui->next("session.clients");
        QVERIFY(one);
        const QJsonArray first = one->value(str("clients")).toArray();
        QCOMPARE(first.size(), 1);
        QCOMPARE(first[0].toObject().value(str("role")), str("mcp"));
        const qint64 number = first[0].toObject().value(str("client")).toInteger();
        QVERIFY(number > 0);
        auto cli = join(Role::Cli);
        QVERIFY(cli);
        const auto two = gui->next("session.clients");
        QCOMPARE(two->value(str("clients")).toArray().size(), 2);
        QCOMPARE(two->value(str("clients")).toArray()[0], first[0]);
        QVERIFY(two->value(str("clients"))[1][str("client")].toInteger() > number);
        mcp.reset();
        const auto left = gui->next("session.clients");
        QCOMPARE(left->value(str("clients")).toArray(),
                 QJsonArray{two->value(str("clients")).toArray()[1]});
        // Not known to anybody but the window.
        QVERIFY(!cli->has("session.clients"));
    }

    void windowTakesOver() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        auto gui = join(Role::Gui);
        QVERIFY(gui && gui->hello.isOwner);
        QCOMPARE(mcp->next("session.detached"), QJsonObject());
        QCOMPARE(gui->next("session.clients")->value(str("clients")).toArray().size(), 1);
        // The former owner is a guest now: when it leaves, the session goes on.
        auto process = std::move(mcp->process);
        mcp.reset();
        QCOMPARE(gui->next("session.clients")->value(str("clients")).toArray().size(), 0);
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        gui.reset();
        QVERIFY(process->state() == QProcess::NotRunning || process->waitForFinished(20000));
        QCOMPARE(process->exitCode(), 0);
    }

    void commandLineIsAlone() {
        auto cli = open(Role::Cli);
        QVERIFY(cli);
        QString code;
        QVERIFY(!connectAs(Role::Mcp, &code, shortTimes()));
        QCOMPARE(code, str("busy"));
        QVERIFY(!connectAs(Role::Gui, &code, shortTimes()));
        QCOMPARE(code, str("busy"));
        QVERIFY(leave(std::move(cli)));
    }

    void ownerIsLost() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        auto cli = join(Role::Cli);
        QVERIFY(gui && mcp && cli);
        const auto running = mcp->sendCommand("test.slow", obj({{"ms", 60000}}));
        QVERIFY(gui->next("activity.started"));
        const auto waiting = cli->sendCommand("project.info");
        QVERIFY(gui->next("activity.queued"));
        auto process = std::move(gui->process);
        gui.reset();
        for (auto& [peer, id] : {std::pair(mcp.get(), running), std::pair(cli.get(), waiting)}) {
            const QJsonObject ended = Peer::content(peer->reply(id));
            QCOMPARE(codeOf(ended), str("cancelled"));
            QCOMPARE(ended.value(str("by")), str("gui"));
            QCOMPARE(peer->next("session.closing"), obj({{"reason", "owner_lost"}}));
            QVERIFY(peer->isClosed());
        }
        QVERIFY(process->state() == QProcess::NotRunning || process->waitForFinished(20000));
        QCOMPARE(process->exitCode(), 0);
        QVERIFY(!Registry::open().value().find(project()).value());
    }

    // Writing to a socket that the other end has closed loses what has arrived but is not read
    // yet. So the host leaves it to the client to hang up, for a while.
    void lastWordsAreNotLost() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        gui->socket().disconnectFromServer();
        gui->socket().flush();
        // Too busy to look at the socket, and then the ping is due first.
        QThread::msleep(700);
        const auto ping = mcp->send("ping");
        QThread::msleep(50);
        QCOMPARE(mcp->next("session.closing"), obj({{"reason", "owner_lost"}}));
        QVERIFY(!mcp->replies.contains(ping));
        QVERIFY(mcp->isClosed(4000)); // but it does not wait for ever
        QVERIFY(leave(std::move(gui)));
    }

    // What had been decided when the owner left is still done and answered.
    void ownerIsLostTooLate() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        const auto id = mcp->sendCommand("test.deaf", obj({{"ms", 1500}}));
        QVERIFY(gui->next("activity.started"));
        gui->socket().disconnectFromServer();
        const QString code = codeOf(Peer::content(mcp->reply(id)));
        // It does not ask before the end, and then it is told.
        QCOMPARE(code, str("cancelled"));
        QCOMPARE(mcp->next("session.closing"), obj({{"reason", "owner_lost"}}));
        const auto late = mcp->sendCommand("project.info");
        QVERIFY(mcp->isClosed());
        QVERIFY(!mcp->replies.contains(late));
        QVERIFY(leave(std::move(gui)));
    }

    void tooManyClients() {
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        std::vector<std::unique_ptr<Peer>> peers;
        for (int i = 0; i < 31; ++i) {
            peers.push_back(std::make_unique<Peer>(connectRaw(gui->record)));
            QVERIFY(peers.back()->call("hello", helloOf(gui->record)).contains(str("state")));
        }
        Peer another(connectRaw(gui->record));
        QVERIFY(another.isClosed(4000));
        QVERIFY(another.replies.empty());
        peers.pop_back();
        QVERIFY(QTest::qWaitFor([&] {
            Peer again(connectRaw(gui->record));
            const auto id = again.send("hello", helloOf(gui->record));
            return again.until([&] { return !again.isConnected() || !again.replies.empty(); }) &&
                   again.replies.contains(id);
        }));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
    }

    // ---- Requests

    void requestsRefused_data() {
        QTest::addColumn<QString>("method");
        QTest::addColumn<QJsonObject>("params");
        QTest::addColumn<int>("number");
        QTest::addColumn<QString>("field");
        const auto row = [](const char* name, const char* method, QJsonObject params, int number,
                            const char* field = "") {
            QTest::newRow(name) << str(method) << params << number << str(field);
        };
        const QJsonObject none;
        row("method", "destroy", none, -32601);
        row("ping", "ping", obj({{"loud", true}}), -32602, "loud");
        row("subscribe", "view.subscribe", obj({{"from", 3}}), -32602, "from");
        row("no name", "command", obj({{"args", none}}), -32602, "name");
        row("no args", "command", obj({{"name", "project.info"}}), -32602, "args");
        row("args is a list", "command", obj({{"name", "project.info"}, {"args", QJsonArray()}}),
            -32602, "args");
        row("unknown", "command", obj({{"name", "project.info"}, {"args", none}, {"why", 1}}),
            -32602, "why");
        row("unknown command", "command", obj({{"name", "project.dance"}, {"args", none}}), -32010);
        row("control inside", "command",
            obj({{"name", "layer.rename"},
                 {"args", obj({{"id", "l1"}, {"name", "Oak"}, {"dry_run", true}})}}),
            -32602, "dry_run");
        row("unchanged control inside a read", "command",
            obj({{"name", "project.info"}, {"args", obj({{"unchanged_since", 0}})}}), -32602,
            "unchanged_since");
        row("preview of a read", "command",
            obj({{"name", "project.info"}, {"args", none}, {"dry_run", true}}), -32602, "dry_run");
        row("read since", "command",
            obj({{"name", "project.info"}, {"args", none}, {"unchanged_since", 0}}), -32602,
            "unchanged_since");
        row("revision is text", "command",
            obj({{"name", "project.info"}, {"args", none}, {"if_revision", "0"}}), -32602,
            "if_revision");
        const QJsonObject rename = obj({{"id", "l1"}, {"name", "Oak"}});
        row("edit, revision is text", "command",
            obj({{"name", "layer.rename"}, {"args", rename}, {"if_revision", "0"}}), -32602,
            "if_revision");
        row("edit, dry_run is a number", "command",
            obj({{"name", "layer.rename"}, {"args", rename}, {"dry_run", 1}}), -32602, "dry_run");
        row("since a negative revision", "command",
            obj({{"name", "layer.rename"},
                 {"args", rename},
                 {"unchanged_since", -1},
                 {"unchanged_ids", QJsonArray{str("l1")}}}),
            -32602, "unchanged_since");
        row("unchanged nothing", "command",
            obj({{"name", "layer.rename"},
                 {"args", rename},
                 {"unchanged_since", 0},
                 {"unchanged_ids", QJsonArray()}}),
            -32602, "unchanged_ids");
        row("unchanged without a window", "command",
            obj({{"name", "layer.rename"},
                 {"args", rename},
                 {"unchanged_since", 0},
                 {"unchanged_selection", 0}}),
            -32010);
        row("argument is a number", "command",
            obj({{"name", "layer.rename"}, {"args", obj({{"id", "l1"}, {"name", 1}})}}), -32010,
            "name");
        row("old revision", "command",
            obj({{"name", "project.info"}, {"args", none}, {"if_revision", 7}}), -32001);
        row("cancel nothing", "cancel", none, -32602);
        row("cancel both", "cancel", obj({{"id", 1}, {"activity", 1}}), -32602);
        row("cancel text", "cancel", obj({{"id", "1"}}), -32602, "id");
        row("cancel others", "cancel", obj({{"activity", 1}}), -32008);
        row("ids of nothing", "result.ids",
            obj({{"request", 1}, {"list", "created"}, {"offset", 0}, {"limit", 1}}), -32010);
        row("ids of a list", "result.ids",
            obj({{"request", 1}, {"list", "all"}, {"offset", 0}, {"limit", 1}}), -32602, "list");
        row("ids without limit", "result.ids",
            obj({{"request", 1}, {"list", "created"}, {"offset", 0}}), -32602, "limit");
        row("too many ids", "result.ids",
            obj({{"request", 1}, {"list", "created"}, {"offset", 0}, {"limit", 1025}}), -32602,
            "limit");
    }
    void requestsRefused() {
        QFETCH(QString, method);
        QFETCH(QJsonObject, params);
        QFETCH(int, number);
        QFETCH(QString, field);
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const Response response = mcp->reply(mcp->send(method.toLatin1().constData(), params));
        const auto* error = std::get_if<RpcError>(&response.outcome);
        QVERIFY(error);
        QCOMPARE(error->number, number);
        QCOMPARE(error->data.value(str("field")).toString(), field);
        QCOMPARE(error->data.value(str("revision")), QJsonValue(0));
        QCOMPARE(mcp->call("ping"), obj({{"revision", 0}}));
    }

    void brokenMessages() {
        qputenv("HOBEL_TEST_GOODBYE", "300");
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        for (const QByteArray& payload :
             {QByteArray("{\"jsonrpc\":\"2.0\",\"id\":2,"), QByteArray("[]"),
              QByteArray("{\"jsonrpc\":\"2.0\",\"method\":\"command\"}"),
              // An id that was used before.
              QByteArray("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"ping\",\"params\":{}}")}) {
            Peer peer(connectRaw(gui->record));
            (void)peer.call("hello", helloOf(gui->record));
            peer.raw(payload);
            QVERIFY(peer.isClosed(4000));
            QVERIFY(peer.withoutId || payload.contains("ping"));
        }
        Peer twice(connectRaw(gui->record));
        (void)twice.call("hello", helloOf(gui->record));
        QCOMPARE(codeOf(twice.call("hello", helloOf(gui->record))), str("invalid_request"));
        QVERIFY(twice.isClosed(4000));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
    }

    // ---- Commands

    void editsAndOthers() {
        auto gui = open(Role::Gui, obj({{"rows", 1}}));
        QVERIFY(gui);
        QCOMPARE(gui->call("view.subscribe"), obj({{"revision", 0}}));
        QVERIFY(gui->sees(0));
        QCOMPARE(gui->view.view()->sheets[0].layers[0].drawables.size(), std::size_t(100));

        const QJsonObject rename = obj({{"id", "l1"}, {"name", "Oak"}});
        const auto expected = [](std::int64_t revision, const char* changed) {
            return obj({{"revision", revision},
                        {"created", QJsonArray()},
                        {"changed", *changed ? QJsonArray{str(changed)} : QJsonArray()},
                        {"deleted", QJsonArray()},
                        {"value", QJsonObject()}});
        };
        QCOMPARE(gui->command("layer.rename", rename, obj({{"dry_run", true}})), expected(0, "l1"));
        QCOMPARE(gui->command("layer.rename", rename), expected(1, "l1"));
        QVERIFY(gui->sees(1));
        QCOMPARE(gui->view.view()->sheets[0].layers[0].name, str("Oak"));

        // None of these makes a revision or a view.
        QCOMPARE(gui->command("layer.rename", rename), expected(1, ""));
        QCOMPARE(revisionOf(gui->command("project.info", {}, obj({{"if_revision", 1}}))), 1);
        QCOMPARE(gui->command("project.info", {}, obj({{"dry_run", false}}))
                     .value(str("value"))
                     .toObject()
                     .isEmpty(),
                 false);
        QJsonObject refused = gui->command("layer.rename", obj({{"id", "l9"}, {"name", "Oak"}}));
        QCOMPARE(codeOf(refused), str("not_found"));
        QCOMPARE(revisionOf(refused), 1);
        refused = gui->command("layer.rename", obj({{"id", "l1"}, {"name", "Elm"}}),
                               obj({{"if_revision", 0}}));
        QCOMPARE(codeOf(refused), str("revision_conflict"));
        QCOMPARE(revisionOf(refused), 1);
        QCOMPARE(codeOf(gui->command("test.throws")), str("internal_error"));
        QCOMPARE(gui->call("ping"), obj({{"revision", 1}}));

        // The next id shows that none was taken by all that.
        const QJsonObject drawn = gui->command(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{5, 5}}}));
        QCOMPARE(revisionOf(drawn), 2);
        QCOMPARE(textsOf(drawn.value(str("created"))), QStringList{str("v101")});
        QVERIFY(gui->sees(2));
        QCOMPARE(gui->revisions, (std::vector<std::int64_t>{0, 1, 2}));
        QCOMPARE(gui->fullViews, 1);
        // Once more from the start.
        QCOMPARE(gui->call("view.subscribe"), obj({{"revision", 2}}));
        QVERIFY(gui->until([&] { return gui->revisions.size() == 4; }));
        QCOMPARE(gui->fullViews, 2);
    }

    void itemsChanged() {
        auto gui = open(Role::Gui, obj({{"rows", 1}}));
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        const QJsonObject move = obj({{"objects", "v5 v6"}, {"by", QJsonArray{10, 0}}});
        const QJsonObject controls =
            obj({{"unchanged_since", 0}, {"unchanged_ids", QJsonArray{str("v5"), str("v6")}}});
        QCOMPARE(revisionOf(gui->command("transform.move", move, controls)), 1);
        QCOMPARE(revisionOf(gui->command("transform.move", move, controls)), 2); // its own
        QCOMPARE(revisionOf(mcp->command("transform.move",
                                         obj({{"objects", "v6"}, {"by", QJsonArray{1, 0}}}))),
                 3);
        const Response response = gui->reply(gui->sendCommand("transform.move", move, controls));
        const auto* error = std::get_if<RpcError>(&response.outcome);
        QVERIFY(error);
        QCOMPARE(error->number, -32007);
        QCOMPARE(textsOf(error->data.value(str("ids"))), QStringList{str("v6")});
        QCOMPARE(error->data.value(str("total")), QJsonValue(1));
        QCOMPARE(error->data.value(str("revision")), QJsonValue(3));
    }

    // Acceptance test 5.
    void undoOfWhatWasNotSeen() {
        auto gui = open(Role::Gui, obj({{"rows", 1}}));
        QVERIFY(gui);
        const auto nudge = [&](Peer& peer) {
            return revisionOf(
                peer.command("transform.move", obj({{"objects", "v1"}, {"by", QJsonArray{1, 0}}})));
        };
        const auto undo = [&](std::int64_t seen) {
            return gui->command("project.undo", {}, obj({{"if_revision", seen}}));
        };
        QCOMPARE(nudge(*gui), 1);
        QCOMPARE(nudge(*gui), 2);
        QCOMPARE(revisionOf(undo(2)), 3);
        QCOMPARE(revisionOf(undo(3)), 4);

        auto mcp = join(Role::Mcp);
        QVERIFY(mcp);
        QCOMPARE(nudge(*mcp), 5);
        QCOMPARE(codeOf(undo(4)), str("revision_conflict"));
        QCOMPARE(codeOf(undo(4)), str("revision_conflict"));
        // Selecting does not count as having seen it.
        QCOMPARE(revisionOf(gui->command("selection.set", obj({{"ids", QJsonArray{str("v2")}}}))),
                 5);
        QCOMPARE(codeOf(undo(4)), str("revision_conflict"));
        QCOMPARE(gui->call("ping"), obj({{"revision", 5}}));
        QCOMPARE(revisionOf(undo(5)), 6);
    }

    // Acceptance test 2, with a command that takes long in place of an import.
    void windowCancelsOthers() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        auto cli = join(Role::Cli);
        QVERIFY(gui && mcp && cli);
        QVERIFY(gui->next("session.clients") && gui->next("session.clients"));
        const auto clients = gui->next("session.clients");
        QVERIFY(clients);
        const QJsonValue mcpNumber = clients->value(str("clients"))[0][str("client")];
        const QJsonValue cliNumber = clients->value(str("clients"))[1][str("client")];

        const auto running = mcp->sendCommand("test.slow", obj({{"ms", 60000}}));
        const auto started = gui->next("activity.started");
        QVERIFY(started);
        const QJsonValue activity = started->value(str("activity"));
        QCOMPARE(*started, obj({{"activity", activity},
                                {"client", mcpNumber},
                                {"role", "mcp"},
                                {"command", "test.slow"},
                                {"dry_run", false}}));
        QVERIFY(!gui->has("activity.queued"));

        const auto waiting = cli->sendCommand("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}),
                                              obj({{"dry_run", true}}));
        const auto queued = gui->next("activity.queued");
        QVERIFY(queued);
        const QJsonValue second = queued->value(str("activity"));
        QCOMPARE(*queued, obj({{"activity", second},
                               {"client", cliNumber},
                               {"role", "cli"},
                               {"command", "layer.rename"},
                               {"dry_run", true}}));

        // The one that waits.
        QCOMPARE(gui->call("cancel", obj({{"activity", second}})), obj({{"accepted", true}}));
        QCOMPARE(gui->next("activity.ended"),
                 obj({{"activity", second}, {"outcome", "cancelled"}, {"revision", 0}}));
        QJsonObject ended = Peer::content(cli->reply(waiting));
        QCOMPARE(codeOf(ended), str("cancelled"));
        QCOMPARE(ended.value(str("by")), str("gui"));

        // The one that runs, once it has told how far it is.
        const auto progress = gui->next("activity.progress");
        QVERIFY(progress);
        QCOMPARE(progress->value(str("activity")), activity);
        QCOMPARE(progress->value(str("message")), str("Drilling"));
        const double fraction = progress->value(str("fraction")).toDouble();
        QVERIFY(fraction > 0 && fraction < 1);
        QCOMPARE(mcp->next("progress")->value(str("id")).toInteger(), running);
        QCOMPARE(gui->call("cancel", obj({{"activity", activity}})), obj({{"accepted", true}}));
        QCOMPARE(gui->next("activity.ended"),
                 obj({{"activity", activity}, {"outcome", "cancelled"}, {"revision", 0}}));
        ended = Peer::content(mcp->reply(running));
        QCOMPARE(codeOf(ended), str("cancelled"));
        QCOMPARE(ended.value(str("by")), str("gui"));

        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QCOMPARE(
            gui->command("query.list", obj({{"objects", "all"}})).value(str("value"))[str("total")],
            QJsonValue(0));
        for (const QJsonValue& gone : {activity, second, QJsonValue(999)})
            QCOMPARE(gui->call("cancel", obj({{"activity", gone}})), obj({{"accepted", false}}));
    }

    // Acceptance test 6 of the protocol.
    void batchWithReferences() {
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        QCOMPARE(gui->call("view.subscribe"), obj({{"revision", 0}}));
        QVERIFY(gui->sees(0));
        const auto step = [](const char* name, const QJsonObject& args) {
            return obj({{"name", name}, {"args", args}});
        };
        const QJsonObject layer = step("layer.add", obj({{"sheet", "s1"}, {"name", "Holes"}}));
        const auto circle = [&](const char* on) {
            return step("draw.circle",
                        obj({{"on", on}, {"centre", QJsonArray{20, 20}}, {"radius", 3}}));
        };
        const auto group = [&](const char* objects) {
            return step("arrange.group", obj({{"objects", objects}}));
        };
        const QJsonObject array = step("transform.array", obj({{"objects", "$1.id"},
                                                               {"kind", "grid"},
                                                               {"columns", 4},
                                                               {"rows", 1},
                                                               {"spacing", QJsonArray{10, 10}}}));
        const auto refused = [&](const QJsonArray& steps, const char* code, int at,
                                 const char* field) {
            const QJsonObject answer = gui->command("project.batch", obj({{"steps", steps}}));
            QCOMPARE(codeOf(answer), str(code));
            QCOMPARE(answer.value(str("step")).toInteger(-1), qint64(at));
            QCOMPARE(answer.value(str("field")), QJsonValue(str(field)));
            QCOMPARE(revisionOf(answer), 0);
        };
        const char* invalid = "invalid_reference";
        refused({layer, circle("$0.id.")}, invalid, 1, "on");   // malformed
        refused({layer, circle("$1.id")}, invalid, 1, "on");    // not earlier
        refused({layer, circle("$0.sheet")}, invalid, 1, "on"); // no such field
        refused({layer, circle("$0.id"), array, circle("$2.ids")}, invalid, 3, "on"); // a list
        refused({layer, circle("$0.id.0")}, invalid, 1, "on");                        // no list
        refused({layer, circle("$0.id"), array, group("$2.ids.99")}, "empty_reference", 3,
                "objects");

        const QJsonArray steps{layer, circle("$0.id"), array, group("$1.id $2.ids")};
        const QJsonObject preview =
            gui->command("project.batch", obj({{"steps", steps}}), obj({{"dry_run", true}}));
        QCOMPARE(codeOf(preview), QString());
        QCOMPARE(revisionOf(preview), 0);
        const QJsonObject done = gui->command("project.batch", obj({{"steps", steps}}));
        QCOMPARE(codeOf(done), QString());
        QCOMPARE(revisionOf(done), 1);
        // Nothing before took an id, so the preview showed those that came.
        QCOMPARE(done.value(str("value")), preview.value(str("value")));
        QCOMPARE(done.value(str("created")), preview.value(str("created")));

        QVERIFY(gui->sees(1));
        QCOMPARE(gui->revisions, (std::vector<std::int64_t>{0, 1}));
        const auto& layers = gui->view.view()->sheets[0].layers;
        QCOMPARE(layers.back().name, str("Holes"));
        // One group, and in it the circle with its three copies.
        QCOMPARE(layers.back().drawables.size(), std::size_t(1));
        QCOMPARE(layers.back().drawables.front()->contours.size(), std::size_t(4));
        QCOMPARE(revisionOf(gui->command("project.undo")), 2);
        QVERIFY(gui->sees(2));
        QCOMPARE(gui->view.view()->sheets[0].layers.size(), std::size_t(1));
    }

    void batchTellsItsSteps() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const QJsonObject slow =
            obj({{"name", "test.deaf"}, {"args", obj({{"ms", 400}})}}); // never asks
        const auto id = mcp->sendCommand(
            "project.batch", obj({{"steps", QJsonArray{slow, slow, slow, slow, slow, slow, slow,
                                                       slow, slow, slow}}}));
        const auto progress = mcp->next("progress");
        QVERIFY(progress);
        QCOMPARE(progress->value(str("id")).toInteger(), id);
        QVERIFY(progress->value(str("message")).toString().endsWith(str("of 10: test.deaf")));
        const double fraction = progress->value(str("fraction")).toDouble();
        QVERIFY(fraction > 0 && fraction < 1);
        QCOMPARE(mcp->call("cancel", obj({{"id", id}})), obj({{"accepted", true}}));
        const QJsonObject ended = Peer::content(mcp->reply(id));
        QCOMPARE(codeOf(ended), str("cancelled"));
        QCOMPARE(revisionOf(ended), 0);
        QVERIFY(!ended.contains(str("step")));
        QCOMPARE(mcp->call("ping"), obj({{"revision", 0}}));
    }

    void cancelOwn() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const auto id = mcp->sendCommand("test.slow", obj({{"ms", 60000}}));
        QVERIFY(mcp->next("progress"));
        const auto cancelling = mcp->send("cancel", obj({{"id", id}}));
        const QJsonObject ended = Peer::content(mcp->reply(id));
        QCOMPARE(codeOf(ended), str("cancelled"));
        QCOMPARE(ended.value(str("by")), str("mcp"));
        QCOMPARE(Peer::content(mcp->reply(cancelling)), obj({{"accepted", true}}));
        QVERIFY(mcp->order.indexOf(QString::number(cancelling)) <
                mcp->order.indexOf(QString::number(id)));
        // No progress comes after the end.
        mcp->notifications.clear();
        QTest::qWait(1200);
        mcp->pump();
        QVERIFY(!mcp->has("progress"));
        QCOMPARE(mcp->call("cancel", obj({{"id", id}})), obj({{"accepted", false}}));
        QCOMPARE(revisionOf(mcp->command("test.slow", obj({{"ms", 0}}))), 1);
    }

    // However the cancel falls, accepted and the outcome have to agree.
    void cancelAtAnyMoment() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        std::int64_t revision = 0;
        int cancelled = 0;
        for (int round = 0; round < 150; ++round) {
            const auto id = mcp->sendCommand("test.slow", obj({{"ms", 0}}));
            QElapsedTimer waited;
            waited.start();
            while (waited.nsecsElapsed() < round * 5000) {
            }
            const auto cancelling = mcp->send("cancel", obj({{"id", id}}));
            const bool accepted =
                Peer::content(mcp->reply(cancelling)).value(str("accepted")).toBool();
            const QJsonObject ended = Peer::content(mcp->reply(id));
            if (accepted) {
                ++cancelled;
                QCOMPARE(codeOf(ended), str("cancelled"));
                QCOMPARE(revisionOf(ended), revision);
            } else {
                QCOMPARE(revisionOf(ended), ++revision);
                QVERIFY(codeOf(ended).isEmpty());
            }
        }
        QCOMPARE(mcp->call("ping"), obj({{"revision", revision}}));
        qInfo("%d of 150 were cancelled", cancelled);
    }

    void oneCommandAtATime() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const auto first = mcp->sendCommand("test.slow", obj({{"ms", 300}}));
        const Response second = mcp->reply(mcp->sendCommand("project.info"));
        QCOMPARE(std::get<RpcError>(second.outcome).number, -32002);
        QVERIFY(!mcp->replies.contains(first));
        QCOMPARE(revisionOf(Peer::content(mcp->reply(first))), 1);
    }

    void pingWhileBusy() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        const auto id = mcp->sendCommand("test.deaf", obj({{"ms", 3000}}));
        QVERIFY(gui->next("activity.started"));
        qint64 longest = 0;
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer timer;
            timer.start();
            QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
            longest = std::max(longest, timer.elapsed());
            QTest::qWait(50);
        }
        QVERIFY(!mcp->replies.contains(id));
        qInfo("The slowest ping took %lld ms", static_cast<long long>(longest));
        QVERIFY(longest < 2000);
        QCOMPARE(revisionOf(Peer::content(mcp->reply(id))), 1);
        QCOMPARE(gui->next("activity.ended")->value(str("outcome")), str("done"));
    }

    // A window that comes later learns what goes on.
    void activityBeforeTheWindow() {
        auto mcp = open(Role::Mcp);
        auto cli = join(Role::Cli);
        QVERIFY(mcp && cli);
        const auto running = mcp->sendCommand("test.slow", obj({{"ms", 60000}}));
        QVERIFY(mcp->next("progress"));
        const auto waiting = cli->sendCommand("project.info");
        QCOMPARE(cli->call("ping"), obj({{"revision", 0}}));
        auto gui = join(Role::Gui);
        QVERIFY(gui);
        const auto started = gui->next("activity.started");
        QCOMPARE(started->value(str("command")), str("test.slow"));
        QCOMPARE(gui->next("activity.queued")->value(str("command")), str("project.info"));
        // The one who asked is gone, and still there is an end.
        mcp->socket().disconnectFromServer();
        QCOMPARE(gui->next("activity.ended"), obj({{"activity", started->value(str("activity"))},
                                                   {"outcome", "cancelled"},
                                                   {"revision", 0}}));
        QCOMPARE(gui->next("activity.started")->value(str("command")), str("project.info"));
        QCOMPARE(gui->next("activity.ended")->value(str("outcome")), str("done"));
        QCOMPARE(revisionOf(Peer::content(cli->reply(waiting))), 0);
        QVERIFY(!mcp->replies.contains(running));
    }

    // The larger message was complete first, so it runs first, although it takes longer to read.
    void orderOfArrival() {
        auto gui = open(Role::Gui, obj({{"rows", 1}}));
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        const QString all = QString(4 * 1024 * 1024, u' ') + str("v1");
        for (int round = 0; round < 5; ++round) {
            const auto large = gui->sendCommand("transform.move",
                                                obj({{"objects", all}, {"by", QJsonArray{1, 0}}}));
            QVERIFY(gui->socket().bytesToWrite() == 0 ||
                    gui->until([&] { return gui->socket().bytesToWrite() == 0; }));
#ifdef Q_OS_MACOS
            // Its sockets hold 8 KiB: the host may still be reading when everything is sent, and
            // of two messages that it finds at the same moment either can be the first.
            QTest::qWait(20);
#else
            QTest::qWait(1);
#endif
            const auto small = mcp->sendCommand(
                "layer.rename", obj({{"id", "l1"}, {"name", QString::number(round)}}));
            QCOMPARE(revisionOf(Peer::content(gui->reply(large))), 2 * round + 1);
            QCOMPARE(revisionOf(Peer::content(mcp->reply(small))), 2 * round + 2);
        }
    }

    // ---- Large results

    void resultsInPages() {
        auto mcp = open(Role::Mcp, obj({{"rows", 15}}));
        auto other = join(Role::Mcp);
        QVERIFY(mcp && other);
        const auto id =
            mcp->sendCommand("transform.move", obj({{"objects", "all"}, {"by", QJsonArray{1, 0}}}));
        const QJsonObject moved = Peer::content(mcp->reply(id));
        QCOMPARE(moved.value(str("truncated")), QJsonValue(true));
        QCOMPARE(moved.value(str("counts")),
                 QJsonValue(obj({{"created", 0}, {"changed", 1500}, {"deleted", 0}})));
        QStringList ids = textsOf(moved.value(str("changed")));
        QCOMPARE(ids.size(), 1024);
        // Neither others' edits nor pings make it go.
        QCOMPARE(revisionOf(other->command("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}))),
                 2);
        QCOMPARE(mcp->call("ping"), obj({{"revision", 2}}));
        const auto page = [&](std::int64_t request, qint64 offset, qint64 limit) {
            return mcp->call("result.ids", obj({{"request", request},
                                                {"list", "changed"},
                                                {"offset", offset},
                                                {"limit", limit}}));
        };
        const QJsonObject rest = page(id, 1024, 1024);
        QCOMPARE(revisionOf(rest), 1);
        QCOMPARE(rest.value(str("total")), QJsonValue(1500));
        QCOMPARE(rest.value(str("offset")), QJsonValue(1024));
        ids += textsOf(rest.value(str("ids")));
        QCOMPARE(ids.size(), 1500);
        QStringList sorted = ids;
        sorted.sort();
        QCOMPARE(ids, sorted);
        QCOMPARE(sorted.removeDuplicates(), 0);
        QCOMPARE(textsOf(page(id, 1500, 1).value(str("ids"))), QStringList());
        QCOMPARE(codeOf(page(id, 1501, 1)), str("invalid_params"));
        QCOMPARE(codeOf(page(id - 1, 0, 1)), str("result_expired"));
        QCOMPARE(mcp->call("ping"), obj({{"revision", 2}}));
        (void)mcp->command("project.info");
        QCOMPARE(codeOf(page(id, 0, 1)), str("result_expired"));
    }

    void tooLargeResults() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        constexpr int most = 7 * 1024 * 1024;
        // {"text":""} takes eleven bytes.
        QCOMPARE(mcp->command("test.big", obj({{"size", most - 11}}))
                     .value(str("value"))[str("text")]
                     .toString()
                     .size(),
                 most - 11);
        for (const char* name : {"test.big", "test.big-edit"}) {
            const QJsonObject refused = mcp->command(name, obj({{"size", most - 10}}));
            QCOMPARE(codeOf(refused), str("limit"));
            QCOMPARE(refused.value(str("measured")), QJsonValue(most + 1));
            QCOMPARE(refused.value(str("allowed")), QJsonValue(most));
            QCOMPARE(revisionOf(refused), 0);
        }
        QCOMPARE(revisionOf(mcp->command("test.big-edit", obj({{"size", most - 11}}))), 1);
        QCOMPARE(revisionOf(mcp->command("project.undo")), 2);
    }

    // What a change made is said as far as it fits. It is no reason to refuse the change.
    void tooManyIds() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        constexpr int most = 7 * 1024 * 1024;
        // {"ids":[],"last":true} and eleven for each id.
        constexpr int fits = (most - 22 + 1) / 11;
        const auto run = [&](const char* name, const QJsonObject& arguments) {
            return mcp->command(name, arguments).value(str("value")).toObject();
        };
        const QJsonObject all = run("test.many-ids", obj({{"count", fits}}));
        QCOMPARE(all.value(str("ids")).toArray().size(), fits);
        QVERIFY(!all.contains(str("ids_total")));
        for (const int count : {fits + 1, 1000000}) {
            const QJsonObject cut = run("test.many-ids", obj({{"count", count}}));
            const QJsonArray ids = cut.value(str("ids")).toArray();
            QCOMPARE(cut.value(str("ids_total")), QJsonValue(count));
            QCOMPARE(cut.value(str("last")), QJsonValue(true));
            QVERIFY(ids.size() < fits);
            QVERIFY(ids.size() > fits - 20);
            QCOMPARE(ids.last(), QJsonValue(str("v%1").arg(ids.size() - 1, 7, 10, u'0')));
        }

        // In a batch the longest lists give way.
        const auto step = [](int count) {
            return QJsonObject{{str("name"), str("test.many-ids")},
                               {str("args"), obj({{"count", count}})}};
        };
        const QJsonArray results =
            run("project.batch",
                obj({{"steps", QJsonArray{step(400000), step(1000), step(500000)}}}))
                .value(str("results"))
                .toArray();
        QCOMPARE(results.size(), 3);
        const auto size = [&](int i) { return results[i][str("ids")].toArray().size(); };
        QCOMPARE(size(0), size(2));
        QCOMPARE(size(1), 1000);
        QVERIFY(2 * size(0) + 1000 < fits && 2 * size(0) + 1000 > fits - 50);
        QCOMPARE(results[0][str("ids_total")], QJsonValue(400000));
        QCOMPARE(results[1][str("ids_total")], QJsonValue(QJsonValue::Undefined));
        QCOMPARE(results[2][str("ids_total")], QJsonValue(500000));
        for (const char* name : {"vanished", "gone"}) {
            const QString list = str(name);
            const QJsonObject cut = run("test.many-ids", obj({{"count", 700000}, {"list", list}}));
            QVERIFY(cut.value(list).toArray().size() > fits - 20);
            QCOMPARE(cut.value(list + str("_total")), QJsonValue(700000));
        }
        QCOMPARE(revisionOf(mcp->command("project.undo")), 7);
    }

    // Only the answer is cut. What a batch refers to, and what result.ids gives, stay whole.
    void cutIdsAreStillThere() {
        auto mcp = open(Role::Mcp, obj({{"rows", 15}}));
        QVERIFY(mcp);
        const auto step = [](const char* name, const QJsonObject& args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        // Leaves the ids some 8000 of the bytes that there are.
        const QJsonObject large = step("test.big-edit", obj({{"size", 7 * 1024 * 1024 - 8000}}));
        const QJsonObject copy = step("arrange.copy", obj({{"objects", "all"}}));
        const auto batch = [&](const QJsonArray& steps, bool isPreview = false) {
            return mcp->sendCommand("project.batch", obj({{"steps", steps}}),
                                    isPreview ? obj({{"dry_run", true}}) : QJsonObject());
        };
        const auto resultsOf = [](const QJsonObject& reply) {
            return reply.value(str("value"))[str("results")].toArray();
        };

        const QJsonObject deleted = Peer::content(
            mcp->reply(batch({large, copy, step("arrange.delete", obj({{"objects", "$1.ids"}}))})));
        QCOMPARE(revisionOf(deleted), 1);
        // The first step has added one.
        QCOMPARE(resultsOf(deleted)[1][str("ids_total")], QJsonValue(1501));
        QVERIFY(resultsOf(deleted)[1][str("ids")].toArray().size() < 1024);
        QCOMPARE(resultsOf(deleted)[2][str("removed")], QJsonValue(1501));

        for (const bool isPreview : {true, false}) {
            const auto id = batch({large, copy}, isPreview);
            const QJsonObject copied = Peer::content(mcp->reply(id));
            QCOMPARE(revisionOf(copied), isPreview ? 1 : 2);
            QCOMPARE(resultsOf(copied)[1][str("ids_total")], QJsonValue(1502));
            const QStringList some = textsOf(resultsOf(copied)[1][str("ids")]);
            QStringList all;
            for (const int offset : {0, 1024})
                all += textsOf(mcp->call("result.ids", obj({{"request", id},
                                                            {"list", "created"},
                                                            {"offset", offset},
                                                            {"limit", 1024}}))
                                   .value(str("ids")));
            QCOMPARE(all.size(), 1503); // with the new one of the first step
            QVERIFY(!some.isEmpty());
            for (const QString& each : some)
                QVERIFY(all.contains(each));
        }
        QCOMPARE(revisionOf(mcp->command("project.undo")), 3);
        QCOMPARE(revisionOf(mcp->command("project.redo")), 4);

        // What is too large without any ids is refused as before.
        const QJsonObject tooLarge = step("test.big-edit", obj({{"size", 7 * 1024 * 1024}}));
        const QJsonObject refused = Peer::content(mcp->reply(batch({tooLarge, copy})));
        QCOMPARE(codeOf(refused), str("limit"));
        QCOMPARE(revisionOf(mcp->call("ping")), 4);
    }

    // A page says with `total` how many there are, and nobody expects it to end early.
    void pagesInABatchAreNotCut() {
        auto mcp = open(Role::Mcp, obj({{"rows", 15}}));
        QVERIFY(mcp);
        const QJsonArray steps{
            QJsonObject{{str("name"), str("test.big-edit")},
                        {str("args"), obj({{"size", 7 * 1024 * 1024 - 6000}})}},
            QJsonObject{{str("name"), str("query.find")},
                        {str("args"), obj({{"objects", "all"}, {"limit", 1024}})}}};
        const QJsonObject reply = mcp->command("project.batch", obj({{"steps", steps}}));
        if (codeOf(reply) == u"limit")
            return;
        const QJsonObject found = reply.value(str("value"))[str("results")][1].toObject();
        QCOMPARE(found.value(str("total")), QJsonValue(1501));
        QCOMPARE(found.value(str("ids")).toArray().size(), 1024);
    }

    // Other lists give way to pages. If there is nothing else to cut, the pages are too much.
    void manyPagesInABatch() {
        auto mcp = open(Role::Mcp, obj({{"rows", 30}}));
        QVERIFY(mcp);
        const auto stepsWith = [](int pages) {
            QJsonArray steps{QJsonObject{{str("name"), str("test.many-ids")},
                                         {str("args"), obj({{"count", 400000}})}}};
            // Eight bytes for each of these ids.
            const QJsonObject args = obj({{"objects", "all"}, {"offset", 1500}, {"limit", 1024}});
            while (steps.size() <= pages)
                steps.append(QJsonObject{{str("name"), str("query.find")}, {str("args"), args}});
            return obj({{"steps", steps}});
        };
        const QJsonArray results = mcp->command("project.batch", stepsWith(500))
                                       .value(str("value"))[str("results")]
                                       .toArray();
        QCOMPARE(results.size(), 501);
        QCOMPARE(results[0][str("ids_total")], QJsonValue(400000));
        const auto left = results[0][str("ids")].toArray().size();
        QVERIFY(left > 280000 && left < 296000); // (7 MiB - 500 pages) / 11
        for (int i = 1; i <= 500; ++i) {
            QCOMPARE(results[i][str("ids")].toArray().size(), 1024);
            QVERIFY(!results[i].toObject().contains(str("ids_total")));
        }
        const QJsonObject refused = mcp->command("project.batch", stepsWith(1000));
        QCOMPARE(codeOf(refused), str("limit"));
        QCOMPARE(revisionOf(refused), 1);
    }

    void manyStepsWithManyIds() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        QJsonArray steps;
        for (int i = 0; i < 1024; ++i)
            steps.append(i % 2 == 0
                             ? QJsonObject{{str("name"), str("test.many-ids")},
                                           {str("args"), obj({{"count", i == 0 ? 0 : 2000}})}}
                             : QJsonObject{{str("name"), str("layer.rename")},
                                           {str("args"),
                                            obj({{"id", "l1"}, {"name", QString::number(i)}})}});
        const QJsonArray results = mcp->command("project.batch", obj({{"steps", steps}}))
                                       .value(str("value"))[str("results")]
                                       .toArray();
        QCOMPARE(results.size(), 1024);
        QCOMPARE(results[0], QJsonValue(obj({{"ids", QJsonArray()}, {"last", true}})));
        QCOMPARE(results[1], QJsonValue(QJsonObject()));
        const auto left = results[2][str("ids")].toArray().size();
        QVERIFY(left > 1200 && left < 1310); // 7 MiB / 511 / 11
        for (int i = 2; i < 1024; i += 2) {
            QCOMPARE(results[i][str("ids")].toArray().size(), left);
            QCOMPARE(results[i][str("ids_total")], QJsonValue(2000));
        }
    }

    // Nobody works on what the file format could not hold.
    void notSavable() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const QJsonObject name = obj({{"id", "l1"}, {"name", "too much"}});
        QCOMPARE(codeOf(mcp->command("layer.rename", name)), str("limit"));
        QCOMPARE(codeOf(mcp->command("layer.rename", name, obj({{"dry_run", true}}))),
                 str("limit"));
        QCOMPARE(mcp->call("ping"), obj({{"revision", 0}}));
        QCOMPARE(codeOf(mcp->command("project.undo")), str("no_history"));
    }

    // ---- Selection and view

    void selectionIsShared() {
        auto mcp = open(Role::Mcp, obj({{"rows", 1}}));
        QVERIFY(mcp);
        QCOMPARE(codeOf(mcp->command("selection.get")), str("no_gui"));
        auto gui = join(Role::Gui);
        QVERIFY(gui);
        QCOMPARE(mcp->command("selection.get").value(str("value"))[str("generation")],
                 QJsonValue(0));
        QVERIFY(
            !codeOf(gui->command("selection.set", obj({{"ids", QJsonArray{str("v1"), str("v2")}}})))
                 .size());
        QCOMPARE(gui->next("selection.changed"),
                 obj({{"generation", 1}, {"revision", 0}, {"total", 2}}));
        QCOMPARE(textsOf(mcp->command("selection.get").value(str("value"))[str("ids")]),
                 (QStringList{str("v1"), str("v2")}));
        QCOMPARE(revisionOf(mcp->command("arrange.delete", obj({{"objects", "v1"}}))), 1);
        QCOMPARE(gui->next("selection.changed"),
                 obj({{"generation", 2}, {"revision", 1}, {"total", 1}}));
        // Another edit leaves the selection as it is.
        QCOMPARE(revisionOf(mcp->command("arrange.delete", obj({{"objects", "v3"}}))), 2);
        QCOMPARE(gui->call("ping"), obj({{"revision", 2}}));
        QVERIFY(!gui->has("selection.changed"));
        QVERIFY(!mcp->has("selection.changed"));
    }

    // A window that does not read gets everything at once later, instead of each revision, and
    // the others do not wait for it.
    void slowWindow() {
        auto gui = open(Role::Gui, obj({{"rows", 15}}));
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        // Of one object, since many at once take far too long (M1-30).
        QCOMPARE(revisionOf(mcp->command("arrange.group", obj({{"objects", "all"}}))), 1);
        gui->holdsBack = true;
        // Otherwise the test's own socket would take in all of it.
        gui->socket().setReadBufferSize(1000);
        (void)gui->send("view.subscribe");
        for (int i = 2; i <= 61; ++i)
            QCOMPARE(revisionOf(mcp->command("transform.move",
                                             obj({{"objects", "all"}, {"by", QJsonArray{1, 0}}}))),
                     i);
        gui->holdsBack = false;
        gui->socket().setReadBufferSize(0);
        QVERIFY(gui->sees(61));
        QVERIFY(gui->revisions.size() < 45);
        QCOMPARE(gui->fullViews, 2);
        QCOMPARE(
            gui->view.view()->sheets[0].layers[0].drawables.front()->contours.front().start().x,
            60.0);
        QCOMPARE(gui->call("ping"), obj({{"revision", 61}}));
    }

    void neverReads() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        QVERIFY(gui->next("session.clients") && gui->next("session.clients"));
        mcp->holdsBack = true;
        mcp->socket().setReadBufferSize(1000);
        const auto big = obj({{"size", 6 * 1024 * 1024}});
        // One reply at a time cannot be asked for without reading, so the host is only told to.
        // The third is above the 16 MiB that may wait for it.
        for (int i = 0; i < 3; ++i) {
            (void)mcp->sendCommand("test.big", big);
            QVERIFY(gui->next("activity.ended"));
        }
        const auto left = gui->next("session.clients");
        QVERIFY(left);
        QCOMPARE(*left, obj({{"clients", QJsonArray()}}));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
    }

    // The aim is 50 ms for everything (docs/hbl-format.md), with the program optimized.
    void moveManySegments() {
        // 100 objects in a row with 4 segments each. Grouping them alone takes minutes with
        // sanitizers, and a time means nothing there.
        const int rows = kSanitized ? 15 : 125;
        auto gui = open(Role::Gui, obj({{"rows", rows}}));
        QVERIFY(gui);
        QCOMPARE(revisionOf(gui->command("arrange.group", obj({{"objects", "all"}}))), 1);
        (void)gui->call("view.subscribe");
        QVERIFY(gui->sees(1));
        std::vector<qint64> replies;
        std::vector<qint64> views;
        for (int i = 2; i <= 8; ++i) {
            QElapsedTimer timer;
            timer.start();
            const auto id = gui->sendCommand("transform.move",
                                             obj({{"objects", "all"}, {"by", QJsonArray{1, 0}}}));
            while (!gui->replies.contains(id) && gui->socket().waitForReadyRead(20000))
                gui->pump();
            replies.push_back(timer.elapsed());
            while (gui->view.view()->revision < i && gui->socket().waitForReadyRead(20000))
                gui->pump();
            views.push_back(timer.elapsed());
            QCOMPARE(gui->view.view()->revision, i);
        }
        std::ranges::sort(replies);
        std::ranges::sort(views);
        qInfo("%d segments in a group: reply after %lld ms, view read after %lld ms", 400 * rows,
              static_cast<long long>(replies[3]), static_cast<long long>(views[3]));
    }
};

HOBEL_PARTS_TEST_MAIN(HostTest)
#include "tst_host.moc"
