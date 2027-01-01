// SPDX-License-Identifier: EUPL-1.2
// The reviewer's tests of the host (M1-37), written from docs/protocol.md. The client is that of
// tst_host.cpp, with a few more ways to misbehave.
#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/registry.h"
#include "proto/view.h"
#include "support/peer.h"
#include "support/test_main.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <type_traits>
#include <vector>

using namespace hobel;
using namespace hobel::proto;
using namespace std::chrono_literals;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

// QJsonValue takes neither plain texts nor every kind of integer.
struct Json {
    template <typename T> Json(const T& v) {
        if constexpr (std::is_convertible_v<T, const char*>)
            value = str(v);
        else if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>)
            value = qint64(v);
        else
            value = v;
    }
    QJsonValue value;
};

QJsonObject obj(std::initializer_list<std::pair<const char*, Json>> values) {
    QJsonObject o;
    for (const auto& [k, v] : values)
        o.insert(QLatin1String(k), v.value);
    return o;
}

#if defined(__SANITIZE_ADDRESS__)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif

// A client that writes what it is told, also what no good client would.
class Peer {
public:
    explicit Peer(std::unique_ptr<QLocalSocket> socket) : m_socket(std::move(socket)) {}
    explicit Peer(HostConnection found)
        : hello(found.hello), record(found.host), process(std::move(found.process)),
          m_socket(std::move(found.socket)), m_reader(found.reader), m_rest(found.rest) {}
    // A host whose owner leaves has to end by itself.
    ~Peer() {
        m_socket->abort();
        if (process && process->state() != QProcess::NotRunning && !process->waitForFinished(20000))
            qFatal("The host goes on without its owner");
    }
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;

    HelloReply hello;
    HostRecord record;
    std::unique_ptr<QProcess> process;

    std::map<std::int64_t, Response> replies;
    std::optional<Response> withoutId;
    std::deque<Notification> notifications;
    // The order in which everything came: ids of replies and names of notifications.
    QStringList order;
    ViewReader view;
    std::vector<std::int64_t> revisions; // of the views, as they came
    int fullViews = 0;
    bool holdsBack = false; // does not read

    QLocalSocket& socket() { return *m_socket; }
    bool isConnected() const { return m_socket->state() == QLocalSocket::ConnectedState; }
    std::int64_t lastId() const { return m_id; }
    std::set<std::int64_t> subscriptions; // requests whose reply begins a new stream
    int restarts = 0;

    void pump() {
        if (holdsBack)
            return;
        m_rest += m_socket->readAll();
        QByteArrayView left = m_rest;
        while (!left.isEmpty())
            if (const auto frame = m_reader.read(left))
                take(*frame);
        m_rest.clear();
        if (!m_reader.problem().isEmpty())
            qFatal("%ls", qUtf16Printable(m_reader.problem()));
    }

    template <typename Condition> bool until(Condition condition, int ms = 20000) {
        return test::waitUntil(
            [&] {
                pump();
                return condition();
            },
            ms);
    }

    void raw(const QByteArray& payload) {
        m_socket->write(*frameBytes(FrameKind::Message, payload));
        m_socket->flush();
    }
    std::int64_t send(const char* method, const QJsonObject& params = {}) {
        raw(*requestPayload({++m_id, str(method), params}));
        return m_id;
    }
    std::int64_t subscribe() {
        subscriptions.insert(m_id + 1);
        return send("view.subscribe");
    }
    std::int64_t sendCommand(const char* name, const QJsonObject& args = {},
                             QJsonObject controls = {}) {
        controls.insert(str("name"), str(name));
        controls.insert(str("args"), args);
        return send("command", controls);
    }
    Response reply(std::int64_t id) {
        if (!until([&] { return replies.contains(id); }))
            return {id, rpcError(str("no_reply"), str("No reply came."))};
        return replies.at(id);
    }
    // The result, or data with the code if it was refused.
    QJsonObject call(const char* method, const QJsonObject& params = {}) {
        return content(reply(send(method, params)));
    }
    QJsonObject command(const char* name, const QJsonObject& args = {},
                        const QJsonObject& controls = {}) {
        return content(reply(sendCommand(name, args, controls)));
    }
    static QJsonObject content(const Response& response) {
        if (const auto* error = std::get_if<RpcError>(&response.outcome))
            return error->data;
        return std::get<QJsonObject>(response.outcome);
    }

    // The next notification of this name, which is then taken out.
    std::optional<QJsonObject> next(const char* method, int ms = 20000) {
        const auto find = [&] {
            return std::ranges::find(notifications, str(method), &Notification::method);
        };
        if (!until([&] { return find() != notifications.end(); }, ms))
            return std::nullopt;
        const QJsonObject params = find()->params;
        notifications.erase(find());
        return params;
    }
    bool has(const char* method) {
        return std::ranges::find(notifications, str(method), &Notification::method) !=
               notifications.end();
    }
    bool sees(std::int64_t revision) {
        return until([&] { return view.view() && view.view()->revision == revision; });
    }
    bool isClosed(int ms = 20000) {
        return until([&] { return !isConnected(); }, ms);
    }

private:
    void take(const Frame& frame) {
        if (frame.kind == FrameKind::View)
            return see(view.chunk(frame.payload));
        const auto message = readFromHost(frame.payload);
        if (const auto* response = std::get_if<Response>(&message)) {
            order << (response->id ? QString::number(*response->id) : str("null"));
            if (response->id && subscriptions.erase(*response->id)) {
                view.restart();
                ++restarts;
            }
            if (!response->id)
                withoutId = *response;
            else if (!replies.emplace(*response->id, *response).second)
                qFatal("Two replies to one request");
        } else if (const auto* note = std::get_if<Notification>(&message)) {
            if (note->method == u"view.begin") {
                fullViews += note->params.value(str("base")).isNull() ? 1 : 0;
                see(view.begin(note->params));
            } else if (note->method == u"view.end") {
                see(view.end(note->params));
            } else {
                order << note->method;
                notifications.push_back(*note);
            }
        } else {
            qFatal("%ls", qUtf16Printable(std::get<BadMessage>(message).problem));
        }
    }
    void see(ViewReader::Step step) {
        if (step == ViewReader::Step::Malformed || step == ViewReader::Step::Gap)
            qFatal("A view that does not fit: %ls", qUtf16Printable(view.problem()));
        if (step == ViewReader::Step::Applied)
            revisions.push_back(view.view()->revision);
    }

    std::unique_ptr<QLocalSocket> m_socket;
    FrameReader m_reader{FrameReader::End::Client};
    QByteArray m_rest;
    std::int64_t m_id = 1;
};

QString codeOf(const QJsonObject& content) {
    return content.value(str("code")).toString();
}
std::int64_t revisionOf(const QJsonObject& content) {
    return content.value(str("revision")).toInteger(-1);
}
QStringList textsOf(const QJsonValue& list) {
    QStringList all;
    for (const QJsonValue& v : list.toArray())
        all << v.toString();
    return all;
}

} // namespace

class HostReview : public QObject {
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

    // What the window is told about one command.
    struct Activity {
        int queued = 0;
        int started = 0;
        int ended = 0;
        QString command;
        QString outcome;
    };

    static void leaveAbruptly(std::unique_ptr<Peer>& peer) {
        peer->socket().abort();
        peer.reset();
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
    }

    // Clients that edit, cancel, are cancelled and vanish in any order. Peer itself stops the
    // test at a second reply to one request, and at a view that does not follow the last.
    void storm_data() {
        QTest::addColumn<unsigned>("seed");
        for (const unsigned seed : {1U, 2U, 3U, 4U})
            QTest::addRow("%u", seed) << seed;
    }
    void storm() {
        QFETCH(unsigned, seed);
        struct Guest {
            std::unique_ptr<Peer> peer;
            std::int64_t running = 0;
            std::map<std::int64_t, std::int64_t> cancels; // the cancel and what it was for
        };
        std::mt19937 random(seed);
        const auto chance = [&](int percent) { return int(random() % 100) < percent; };
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        (void)gui->reply(gui->subscribe());
        std::vector<Guest> guests(6);
        std::map<qint64, Activity> book;
        std::set<std::int64_t> cancelledByWindow; // requests of the window
        qint64 lastEnd = 0;
        int accepted = 0;
        int refused = 0;
        int vanished = 0;

        const auto readBook = [&] {
            gui->pump();
            while (!gui->notifications.empty()) {
                const Notification note = gui->notifications.front();
                gui->notifications.pop_front();
                if (!note.method.startsWith(u"activity."))
                    continue;
                Activity& entry = book[note.params.value(str("activity")).toInteger()];
                if (entry.ended)
                    qFatal("%ls after the end", qUtf16Printable(note.method));
                if (note.params.contains(str("command")))
                    entry.command = note.params.value(str("command")).toString();
                if (note.method == u"activity.queued") {
                    if (entry.queued++ || entry.started)
                        qFatal("queued twice or late");
                } else if (note.method == u"activity.started") {
                    if (entry.started++)
                        qFatal("started twice");
                } else if (note.method == u"activity.ended") {
                    ++entry.ended;
                    entry.outcome = note.params.value(str("outcome")).toString();
                    const qint64 revision = note.params.value(str("revision")).toInteger();
                    if (revision < lastEnd || !(entry.queued || entry.started))
                        qFatal("an end that does not fit");
                    lastEnd = revision;
                }
            }
        };
        const auto look = [&](Guest& guest) {
            guest.peer->pump();
            for (auto it = guest.cancels.begin(); it != guest.cancels.end();) {
                const auto answer = guest.peer->replies.find(it->first);
                const auto ended = guest.peer->replies.find(it->second);
                if (answer == guest.peer->replies.end() || ended == guest.peer->replies.end()) {
                    ++it;
                    continue;
                }
                const bool wasAccepted =
                    Peer::content(answer->second).value(str("accepted")).toBool();
                ++(wasAccepted ? accepted : refused);
                if (wasAccepted && codeOf(Peer::content(ended->second)) != u"cancelled")
                    qFatal("accepted, but not cancelled");
                it = guest.cancels.erase(it);
            }
            if (guest.running && guest.peer->replies.contains(guest.running))
                guest.running = 0;
        };

        const int rounds = kSanitized ? 600 : 2000;
        for (int round = 0; round < rounds; ++round) {
            Guest& guest = guests[random() % guests.size()];
            if (!guest.peer) {
                // The finder takes a while, during which the others go on.
                guest = {};
                guest.peer = join(chance(50) ? Role::Mcp : Role::Cli);
                QVERIFY(guest.peer);
            }
            look(guest);
            if (!guest.running) {
                const qint64 ms = qint64(random() % 4);
                if (chance(60))
                    guest.running = guest.peer->sendCommand("test.slow", obj({{"ms", ms}}));
                else if (chance(50))
                    guest.running = guest.peer->sendCommand("test.deaf", obj({{"ms", ms}}));
                else
                    guest.running = guest.peer->sendCommand("project.info");
            } else if (chance(40)) {
                guest.cancels.emplace(guest.peer->send("cancel", obj({{"id", guest.running}})),
                                      guest.running);
            } else if (chance(10)) {
                leaveAbruptly(guest.peer);
                guest = {};
                ++vanished;
            }
            readBook();
            if (chance(10) && !book.empty())
                (void)gui->send("cancel", obj({{"activity", book.rbegin()->first}}));
            if (chance(30))
                QTest::qWait(1);
        }
        for (Guest& guest : guests)
            if (guest.peer)
                QVERIFY(guest.peer->until([&] {
                    look(guest);
                    return guest.running == 0 && guest.cancels.empty();
                }));
        // Those of the vanished may still be running.
        QVERIFY(gui->until([&] {
            readBook();
            return std::ranges::all_of(book, [](const auto& e) { return e.second.ended == 1; });
        }));
        const std::int64_t last = revisionOf(gui->call("ping"));
        QVERIFY(last > 0);
        QCOMPARE(qint64(last), lastEnd);
        QVERIFY(gui->sees(last));
        // Nobody skipped a revision, unless the window was too slow for each of them.
        QVERIFY(std::ranges::is_sorted(gui->revisions));
        QVERIFY(std::ranges::adjacent_find(gui->revisions) == gui->revisions.end());
        // Every edit that is said to be done is one revision, and there are no others.
        const auto done = std::ranges::count_if(book, [](const auto& e) {
            return e.second.outcome == u"done" && e.second.command != u"project.info";
        });
        qInfo("%d commands, %d edits done, revision %lld, %d cancels accepted, %d refused, %d "
              "vanished",
              int(book.size()), int(done), static_cast<long long>(last), accepted, refused,
              vanished);
        QVERIFY(accepted > 0 && vanished > 0);
        QCOMPARE(qint64(done), qint64(last));
        for (Guest& guest : guests)
            guest.peer.reset();
        QVERIFY(leave(std::move(gui)));
    }

    // ---- Bytes

    void oneByteAtATime() {
        auto gui = open(Role::Gui);
        QVERIFY(gui);
        Peer peer(connectRaw(gui->record));
        QByteArray all = *frameBytes(FrameKind::Message,
                                     *requestPayload({1, str("hello"), helloOf(gui->record)}));
        all += *frameBytes(FrameKind::Message, *requestPayload({2, str("ping"), {}}));
        all += *frameBytes(
            FrameKind::Message,
            *requestPayload(
                {3, str("command"),
                 obj({{"name", "layer.rename"}, {"args", obj({{"id", "l1"}, {"name", "Oak"}})}})}));
        for (const char byte : all) {
            peer.socket().write(&byte, 1);
            peer.socket().flush();
            if (byte == '"')
                QTest::qWait(1);
        }
        QCOMPARE(revisionOf(Peer::content(peer.reply(3))), 1);
        QCOMPARE(peer.replies.size(), std::size_t(3));
    }

    void thousandsInOneWrite() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        constexpr int many = 20000;
        QByteArray all;
        for (int i = 0; i < many; ++i)
            all += *frameBytes(FrameKind::Message, *requestPayload({100 + i, str("ping"), {}}));
        mcp->socket().write(all);
        mcp->socket().flush();
        // The other one is served meanwhile.
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        qInfo("A ping beside 20000 others took %lld ms", static_cast<long long>(timer.elapsed()));
        QVERIFY(mcp->until([&] { return mcp->replies.size() >= many; }, 60000));
        QStringList numbers = mcp->order;
        numbers.removeIf([](const QString& s) { return s.contains(u'.'); });
        QCOMPARE(numbers.size(), many);
        for (int i = 0; i < many; ++i)
            QCOMPARE(numbers[i], QString::number(100 + i));
    }

    void impossibleFrames_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("empty") << QByteArray("\0\0\0\0\1", 5);
        QTest::newRow("a byte too long") << QByteArray("\x01\0\x80\0\1", 5);
        QTest::newRow("longest") << QByteArray("\xff\xff\xff\xff\1", 5);
        QTest::newRow("view from a client") << QByteArray("\1\0\0\0\2x", 6);
        QTest::newRow("kind 0") << QByteArray("\2\0\0\0\0{}", 7);
        QTest::newRow("kind 3") << QByteArray("\2\0\0\0\3{}", 7);
    }
    void impossibleFrames() {
        QFETCH(QByteArray, bytes);
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        (void)mcp->sendCommand("test.slow", obj({{"ms", 60000}}));
        QVERIFY(gui->next("activity.started"));
        mcp->socket().write(bytes);
        QVERIFY(mcp->isClosed(1500));
        QCOMPARE(gui->next("activity.ended")->value(str("outcome")), str("cancelled"));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
    }

    // "Close after parse or envelope failure."
    void envelopeFailures_data() {
        QTest::addColumn<QByteArray>("payload");
        QTest::addColumn<int>("number");
        const auto row = [](const char* name, const char* payload, int number) {
            QTest::newRow(name) << QByteArray(payload) << number;
        };
        row("no JSON", "{", -32700);
        row("array", "[]", -32600);
        row("two names", R"({"jsonrpc":"2.0","id":5,"method":"ping","method":"ping"})", -32700);
        row("old id", R"({"jsonrpc":"2.0","id":1,"method":"ping"})", -32600);
        row("half id", R"({"jsonrpc":"2.0","id":5.5,"method":"ping"})", -32600);
        row("text id", R"({"jsonrpc":"2.0","id":"5","method":"ping"})", -32600);
        row("version", R"({"jsonrpc":"1.0","id":5,"method":"ping"})", -32600);
        row("notification",
            R"({"jsonrpc":"2.0","method":"command","params":{"name":"test.slow","args":{"ms":0}}})",
            -32600);
    }
    void envelopeFailures() {
        QFETCH(QByteArray, payload);
        QFETCH(int, number);
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        const auto errorNumber = [&]() -> int {
            for (const auto& [id, reply] : mcp->replies)
                if (const auto* error = std::get_if<RpcError>(&reply.outcome))
                    return error->number;
            if (mcp->withoutId)
                if (const auto* error = std::get_if<RpcError>(&mcp->withoutId->outcome))
                    return error->number;
            return 0;
        };
        mcp->raw(payload);
        (void)mcp->until([&] { return errorNumber() != 0; }, 3000);
        QVERIFY(mcp->isClosed(4000));
        QCOMPARE(errorNumber(), number);
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
    }

    // The connection is over with the error, and nobody hears any more what the command did.
    void brokenWhileItsCommandRuns() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        const auto id = mcp->sendCommand("test.slow", obj({{"ms", 700}}));
        QVERIFY(gui->next("activity.started"));
        mcp->raw("{");
        const auto ended = gui->next("activity.ended");
        QVERIFY(ended);
        QVERIFY(mcp->isClosed(4000));
        QVERIFY(!mcp->replies.contains(id));
        QEXPECT_FAIL("", "It is cancelled only when the client hangs up, or after 2 s", Continue);
        QCOMPARE(ended->value(str("outcome")).toString(), str("cancelled"));
    }

    // ---- Large messages

    void largeAndGone() {
        auto gui = open(Role::Gui);
        auto cli = join(Role::Cli);
        QVERIFY(gui && cli);
        const QByteArray large = *frameBytes(
            FrameKind::Message,
            *requestPayload(
                {2, str("command"),
                 obj({{"name", "layer.rename"},
                      {"args", obj({{"id", "l1"}, {"name", QString(7 * 1024 * 1024, u'x')}})}})}));
        for (int round = 0; round < 6; ++round) {
            auto mcp = join(Role::Mcp);
            QVERIFY(mcp);
            // Now and then it goes in the middle of the message.
            const qsizetype size = round % 2 == 0 ? large.size() : large.size() / 2;
            mcp->socket().write(large.constData(), size);
            QVERIFY(mcp->until([&] { return mcp->socket().bytesToWrite() == 0; }));
            const auto id = cli->sendCommand("project.info");
            leaveAbruptly(mcp);
            QVERIFY(codeOf(Peer::content(cli->reply(id))).isEmpty());
        }
        const std::int64_t now = revisionOf(gui->call("ping"));
        QCOMPARE(revisionOf(cli->command("test.slow", obj({{"ms", 0}}))), now + 1);
    }

    // What follows a large message on the same connection waits for it.
    void largeAndMore() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const auto large = mcp->sendCommand(
            "layer.rename", obj({{"id", "l1"}, {"name", QString(3 * 1024 * 1024, u'x')}}));
        const auto cancel = mcp->send("cancel", obj({{"id", large}}));
        const auto ping = mcp->send("ping");
        QVERIFY(mcp->reply(ping).id);
        QVERIFY(mcp->reply(large).id);
        QVERIFY(mcp->reply(cancel).id);
        QVERIFY(mcp->order.indexOf(QString::number(cancel)) <
                mcp->order.indexOf(QString::number(ping)));
        QVERIFY(codeOf(mcp->command("project.info")).isEmpty());
    }

    void ownerGoesInALargeMessage() {
        for (int round = 0; round < 3; ++round) {
            auto gui = open(Role::Gui);
            auto mcp = join(Role::Mcp);
            QVERIFY(gui && mcp);
            (void)gui->sendCommand("layer.rename",
                                   obj({{"id", "l1"}, {"name", QString(6 * 1024 * 1024, u'x')}}));
            QVERIFY(gui->until([&] { return gui->socket().bytesToWrite() == 0; }));
            gui->socket().abort();
            QCOMPARE(mcp->next("session.closing"), obj({{"reason", "owner_lost"}}));
            QVERIFY(mcp->isClosed());
            QVERIFY(leave(std::move(gui)));
        }
    }

    // ---- The end

    void ownerGoesWhileLoading() {
        auto gui = connectAs(Role::Gui);
        QVERIFY(gui);
        (void)gui->sendCommand("project.open", obj({{"ms", 60000}}));
        QVERIFY(gui->next("progress"));
        QElapsedTimer timer;
        timer.start();
        gui->socket().abort();
        QVERIFY(leave(std::move(gui)));
        QVERIFY(timer.elapsed() < 5000);
        QVERIFY(!Registry::open().value().find(project()).value());
    }

    // Neither one who said nothing nor one who does not read keeps the host.
    void strangersDoNotKeepIt() {
        auto gui = open(Role::Gui);
        auto deaf = join(Role::Mcp);
        QVERIFY(gui && deaf);
        Peer silent(connectRaw(gui->record));
        deaf->holdsBack = true;
        deaf->socket().setReadBufferSize(1000);
        (void)deaf->sendCommand("test.big", obj({{"size", 6 * 1024 * 1024}}));
        QVERIFY(gui->next("activity.ended"));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(leave(std::move(gui)));
        QVERIFY(timer.elapsed() < 6000);
    }

    void guestGoesInADeafCommand() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        (void)mcp->sendCommand("test.deaf", obj({{"ms", 800}}));
        QVERIFY(gui->next("activity.started"));
        leaveAbruptly(mcp);
        QCOMPARE(gui->next("activity.ended")->value(str("outcome")), str("cancelled"));
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QVERIFY(!gui->next("activity.ended", 300));
        QCOMPARE(codeOf(gui->command("project.undo")), str("no_history"));
    }

    void firstOneCancels() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        const auto id = mcp->sendCommand("test.deaf", obj({{"ms", 700}}));
        const auto activity = gui->next("activity.started")->value(str("activity")).toInteger();
        QCOMPARE(gui->call("cancel", obj({{"activity", activity}})), obj({{"accepted", true}}));
        // It is still running and will be cancelled, whoever asks.
        QCOMPARE(mcp->call("cancel", obj({{"id", id}})), obj({{"accepted", true}}));
        QCOMPARE(Peer::content(mcp->reply(id)).value(str("by")), str("gui"));
        QCOMPARE(gui->call("cancel", obj({{"activity", activity}})), obj({{"accepted", false}}));
        QCOMPARE(gui->call("cancel", obj({{"activity", 999}})), obj({{"accepted", false}}));
    }

    // ---- Commands

    void revisionAtExecution() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        auto cli = join(Role::Cli);
        QVERIFY(gui && mcp && cli);
        const auto edit = mcp->sendCommand("test.slow", obj({{"ms", 300}}));
        QVERIFY(gui->next("activity.started"));
        const auto read = cli->sendCommand("project.info", {}, obj({{"if_revision", 0}}));
        QVERIFY(gui->next("activity.queued")); // nothing else decides whose message is first
        const auto other = gui->sendCommand("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}),
                                            obj({{"if_revision", 1}}));
        QCOMPARE(revisionOf(Peer::content(mcp->reply(edit))), 1);
        const Response late = cli->reply(read);
        QCOMPARE(std::get<RpcError>(late.outcome).number, -32001);
        QCOMPARE(revisionOf(Peer::content(late)), 1);
        QCOMPARE(revisionOf(Peer::content(gui->reply(other))), 2);
    }

    void previewLeavesNothing() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        (void)gui->reply(gui->subscribe());
        QVERIFY(gui->sees(0));
        const auto id = mcp->sendCommand("test.slow", obj({{"ms", 0}}), obj({{"dry_run", true}}));
        const QJsonObject preview = Peer::content(mcp->reply(id));
        QCOMPARE(revisionOf(preview), 0);
        const QStringList made = textsOf(preview.value(str("created")));
        QCOMPARE(made.size(), 1);
        QCOMPARE(gui->next("activity.started")->value(str("dry_run")), QJsonValue(true));
        const QJsonObject page = mcp->call(
            "result.ids", obj({{"request", id}, {"list", "created"}, {"offset", 0}, {"limit", 9}}));
        QCOMPARE(textsOf(page.value(str("ids"))), made);
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
        QCOMPARE(gui->revisions, std::vector<std::int64_t>{0});
        QCOMPARE(codeOf(mcp->command("project.undo")), str("no_history"));
        QCOMPARE(textsOf(mcp->command("test.slow", obj({{"ms", 0}})).value(str("created"))), made);
    }

    // "Until the next command", also if that one is refused at once or fails.
    void refusedCommandEndsThePages() {
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const auto page = [&](std::int64_t request) {
            return mcp->call(
                "result.ids",
                obj({{"request", request}, {"list", "created"}, {"offset", 0}, {"limit", 9}}));
        };
        for (const char* next : {"no.such", "project.new", "project.redo"}) {
            const auto id = mcp->sendCommand("test.slow", obj({{"ms", 0}}));
            QVERIFY(codeOf(Peer::content(mcp->reply(id))).isEmpty());
            QCOMPARE(textsOf(page(id).value(str("ids"))).size(), 1);
            QVERIFY(!codeOf(mcp->command(next)).isEmpty());
            QCOMPARE(codeOf(page(id)), str("result_expired"));
        }
    }

    void onlyTheOwnerLoads() {
        auto gui = open(Role::Gui);
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        for (Peer* peer : {gui.get(), mcp.get()})
            for (const char* name : {"project.open", "project.new", "project.recover"}) {
                const Response refused = peer->reply(peer->sendCommand(name));
                QCOMPARE(std::get<RpcError>(refused.outcome).number, -32008);
            }
        QCOMPARE(gui->call("ping"), obj({{"revision", 0}}));
    }

    void oddControls_data() {
        QTest::addColumn<QJsonObject>("controls");
        QTest::newRow("null") << obj({{"if_revision", QJsonValue()}});
        QTest::newRow("half") << obj({{"if_revision", 0.5}});
        QTest::newRow("negative") << obj({{"if_revision", -1}});
        QTest::newRow("text") << obj({{"if_revision", "0"}});
        QTest::newRow("dry run") << obj({{"dry_run", 1}});
        QTest::newRow("dry run null") << obj({{"dry_run", QJsonValue()}});
        QTest::newRow("since alone") << obj({{"unchanged_since", 0}});
        QTest::newRow("ids alone") << obj({{"unchanged_ids", QJsonArray{str("l1")}}});
        QTest::newRow("since the future")
            << obj({{"unchanged_since", 1}, {"unchanged_ids", QJsonArray{str("l1")}}});
        QTest::newRow("twice") << obj(
            {{"unchanged_since", 0}, {"unchanged_ids", QJsonArray{str("l1"), str("l1")}}});
        QTest::newRow("no list") << obj({{"unchanged_since", 0}, {"unchanged_ids", "l1"}});
        QTest::newRow("numbers in the list")
            << obj({{"unchanged_since", 0}, {"unchanged_ids", QJsonArray{1}}});
        QTest::newRow("no id") << obj(
            {{"unchanged_since", 0}, {"unchanged_ids", QJsonArray{str("oak")}}});
        QJsonArray tooMany;
        for (int i = 1; i <= 1025; ++i)
            tooMany.append(QString(u'v' + QString::number(i)));
        QTest::newRow("1025 ids") << obj({{"unchanged_since", 0}, {"unchanged_ids", tooMany}});
    }
    void oddControls() {
        QFETCH(QJsonObject, controls);
        auto mcp = open(Role::Mcp);
        QVERIFY(mcp);
        const Response refused = mcp->reply(
            mcp->sendCommand("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}), controls));
        const auto* error = std::get_if<RpcError>(&refused.outcome);
        QVERIFY(error);
        QCOMPARE(error->code(), str("invalid_params"));
        QCOMPARE(error->number, -32602);
        QCOMPARE(mcp->call("ping"), obj({{"revision", 0}}));
    }

    // ---- Window

    void windowComesWhileItRuns() {
        auto mcp = open(Role::Mcp, obj({{"rows", 1}}));
        QVERIFY(mcp);
        const auto id = mcp->sendCommand("test.slow", obj({{"ms", 1500}}));
        QTest::qWait(50);
        auto gui = join(Role::Gui);
        QVERIFY(gui && gui->next("activity.started"));
        (void)gui->reply(gui->subscribe());
        QVERIFY(gui->sees(0));
        // What it sends now has to wait for the other one.
        const auto select =
            gui->sendCommand("selection.set", obj({{"ids", QJsonArray{str("v1"), str("v2")}}}));
        QCOMPARE(revisionOf(Peer::content(mcp->reply(id))), 1);
        const QJsonObject selected = Peer::content(gui->reply(select));
        QCOMPARE(selected.value(str("value"))[str("generation")], QJsonValue(1));
        QCOMPARE(gui->next("activity.ended")->value(str("outcome")), str("done"));
        QCOMPARE(gui->next("selection.changed"),
                 obj({{"generation", 1}, {"revision", 1}, {"total", 2}}));
        QVERIFY(gui->sees(1));
        // An edit of what is selected, by another one, under the generation it was read at.
        const QJsonObject move = obj({{"objects", "selected"}, {"by", QJsonArray{1, 0}}});
        const auto under = [](int generation) {
            return obj({{"unchanged_since", 1}, {"unchanged_selection", generation}});
        };
        QCOMPARE(codeOf(mcp->command("transform.move", move, under(0))), str("items_changed"));
        QCOMPARE(revisionOf(mcp->command("transform.move", move, under(1))), 2);
        // Its own edit does not count, that of the window does.
        QCOMPARE(revisionOf(mcp->command("transform.move", move, under(1))), 3);
        QCOMPARE(revisionOf(gui->command("transform.move", move)), 4);
        const QJsonObject refused = mcp->command("transform.move", move, under(1));
        QCOMPARE(codeOf(refused), str("items_changed"));
        QCOMPARE(textsOf(refused.value(str("ids"))), (QStringList{str("v1"), str("v2")}));
    }

    void subscribesAgainAndAgain() {
        auto gui = open(Role::Gui, obj({{"rows", kSanitized ? 40 : 200}}));
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        for (int i = 1; i <= 12; ++i) {
            (void)gui->subscribe();
            if (i % 3 == 0)
                QCOMPARE(revisionOf(mcp->command(
                             "transform.move", obj({{"objects", "v1"}, {"by", QJsonArray{1, 0}}}))),
                         i / 3);
            QTest::qWait(i);
            gui->pump();
        }
        QVERIFY(gui->sees(4));
        QCOMPARE(gui->restarts, 12);
        QCOMPARE(gui->view.view()->sheets[0].layers[0].drawables.size(),
                 std::size_t(kSanitized ? 4000 : 20000));
        QCOMPARE(gui->call("ping"), obj({{"revision", 4}}));
    }

    // Views are made in the thread that also answers the pings.
    void pingsBesideALargeView() {
        const int rows = kSanitized ? 50 : 1000;
        auto gui = open(Role::Gui, obj({{"rows", rows}}));
        auto mcp = join(Role::Mcp);
        QVERIFY(gui && mcp);
        qint64 longest = 0;
        const auto ping = [&] {
            QElapsedTimer timer;
            timer.start();
            (void)mcp->call("ping");
            longest = std::max(longest, timer.elapsed());
        };
        (void)gui->subscribe();
        while (!gui->view.view()) {
            ping();
            gui->pump();
        }
        const qint64 first = std::exchange(longest, 0);
        const auto edit =
            gui->sendCommand("transform.move", obj({{"objects", "v1"}, {"by", QJsonArray{1, 0}}}));
        while (gui->view.view()->revision < 1) {
            ping();
            gui->pump();
        }
        QCOMPARE(revisionOf(Peer::content(gui->reply(edit))), 1);
        qInfo("%d objects: the slowest ping took %lld ms beside the full view and %lld ms beside "
              "an update of one object",
              100 * rows, static_cast<long long>(first), static_cast<long long>(longest));
        QVERIFY(first < 5000 && longest < 5000);
    }
};

HOBEL_TEST_MAIN(HostReview)
#include "review_host.moc"
