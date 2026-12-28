// SPDX-License-Identifier: EUPL-1.2
// docs/mcp.md: the messages of both revisions, the tools, the directories, and projects in real
// hosts. An agent is played by calling the server directly, and at the end over real pipes.
#include "doc/commands.h"
#include "hobel/journal.h"
#include "hobel/mcp_server.h"
#include "hobel/mcp_tools.h"
#include "io/staged_file.h"
#include "support/peer.h"
#include "support/small_pdf.h"
#include "support/test_main.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QtEndian>

#include <csignal>
#include <functional>
#include <memory>

using namespace hobel;
using namespace hobel::mcp;
using namespace hobel::test;

namespace {

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
constexpr int kLong = 60000;

const doc::Registry& commands() {
    static const doc::Registry registry = [] {
        doc::Registry all;
        // The host does all this, never the server.
        const auto noFonts = [](const doc::TextShape&, const std::function<bool()>&)
            -> doc::Result<std::vector<geom::Contour>> { qFatal("Nothing here may draw text"); };
        const auto noCurves = [](const doc::CurveTextShape&, const std::function<bool()>&)
            -> doc::Result<std::vector<geom::Contour>> { qFatal("Nothing here may draw text"); };
        const auto noFiles = [](const doc::CommandContext&,
                                const doc::ImportRequest&) -> doc::Result<doc::ImportedDrawing> {
            qFatal("Nothing here may read a drawing");
        };
        const auto noWriting =
            [](const doc::CommandContext&, const doc::Sheet&,
               const doc::ExportRequest&) -> doc::Result<std::vector<doc::ImportNote>> {
            qFatal("Nothing here may write a drawing");
        };
        const auto noPictures = [](const doc::CommandContext&, const doc::Sheet&,
                                   const doc::PictureRequest&) -> doc::Result<doc::SheetPicture> {
            qFatal("Nothing here may draw a picture");
        };
        const auto noSaving = [](const doc::CommandContext&, const QByteArray&,
                                 const doc::FileRequest&) -> doc::Result<bool> {
            qFatal("Nothing here may write a file");
        };
        if (!doc::addProgramCommands(all,
                                     {noFonts, noCurves, noFiles, noWriting, noPictures, noSaving}))
            qFatal("The commands do not fit together");
        // Only the slow host knows them.
        for (const char* name : {"test.slow", "test.deaf"}) {
            doc::Command slow;
            slow.name = str(name);
            slow.summary = str("For the tests.");
            slow.effect = doc::Command::Effect::Modifies;
            slow.arguments = {doc::Field::integer("ms", "How long it takes.").require()};
            if (slow.name == u"test.slow")
                slow.arguments.push_back(
                    doc::Field::boolean("endless", "Does not say how much is left.").orElse(false));
            slow.run = [](doc::CommandContext&, const doc::Arguments&) -> doc::Result<QJsonObject> {
                return QJsonObject{};
            };
            if (!all.add(slow))
                qFatal("The commands for the tests do not fit in");
        }
        return all;
    }();
    return registry;
}

QJsonObject step(const char* name, const QJsonObject& args) {
    return obj({{"name", name}, {"args", args}});
}

const QJsonObject kModernMeta = obj({{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                                     {"io.modelcontextprotocol/clientCapabilities", obj({})}});

// As QTest::qWaitFor, which sleeps 10 ms between two looks. With a thousand answers one after
// the other that is most of the time.
bool arrives(const std::function<bool()>& condition) {
    QTimer limit;
    limit.setSingleShot(true);
    limit.start(kLong);
    while (!condition()) {
        if (!limit.isActive())
            return false;
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return true;
}

// What an agent's program does: writes lines, and finds the answers by their ids.
class Agent {
public:
    explicit Agent(const QStringList& roots, const char* program = HOBEL_PROGRAM,
                   cli::CallTimes times = {})
        : m_server(commands(),
                   {str(program), Roots::of(roots).value(), Registry::open().value(), times},
                   [this](const QByteArray& line) { take(line); }) {
        QObject::connect(&m_server, &Server::ended, [this] { ++ended; });
    }
    ~Agent() {
        m_server.end();
        if (!QTest::qWaitFor([&] { return ended > 0; }, kLong))
            qFatal("The server does not end");
    }
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;

    std::vector<QJsonObject> got; // everything, in its order
    int ended = 0;

    Server& server() { return m_server; }
    void raw(const QByteArray& line) { m_server.take(line); }

    void begin() {
        const int id = send("initialize", obj({{"protocolVersion", "2025-11-25"},
                                               {"capabilities", obj({})},
                                               {"clientInfo", obj({{"name", "test"}})}}));
        QVERIFY(answer(id).contains(str("result")));
        notify("notifications/initialized");
    }

    int send(const char* method, const QJsonObject& params = {}) {
        raw(QJsonDocument(
                obj({{"jsonrpc", "2.0"}, {"id", ++m_id}, {"method", method}, {"params", params}}))
                .toJson(QJsonDocument::Compact));
        return m_id;
    }
    void notify(const char* method, const QJsonObject& params = {}) {
        raw(QJsonDocument(obj({{"jsonrpc", "2.0"}, {"method", method}, {"params", params}}))
                .toJson(QJsonDocument::Compact));
    }
    void cancel(int id) { notify("notifications/cancelled", obj({{"requestId", id}})); }
    int sendTool(const char* name, const QJsonObject& arguments = {},
                 const QJsonObject& meta = {}) {
        QJsonObject params = obj({{"name", name}, {"arguments", arguments}});
        if (!meta.isEmpty())
            params.insert(str("_meta"), meta);
        return send("tools/call", params);
    }

    bool isAnswered(int id) const {
        return std::ranges::any_of(
            got, [&](const QJsonObject& m) { return m.value(str("id")) == QJsonValue(id); });
    }
    QJsonObject answer(int id) {
        if (!arrives([&] { return isAnswered(id); }))
            return {};
        return *std::ranges::find_if(
            got, [&](const QJsonObject& m) { return m.value(str("id")) == QJsonValue(id); });
    }
    // The value of a tool. That of a refusal is what "error" has, with its "code".
    QJsonObject valueOf(int id) {
        const QJsonObject result = answer(id).value(str("result")).toObject();
        const QJsonObject value = result.value(str("structuredContent")).toObject();
        // Models get the same as text.
        const QJsonObject block = result.value(str("content"))[0].toObject();
        if (block.value(str("type")) != QJsonValue(str("text")) ||
            QJsonDocument::fromJson(block.value(str("text")).toString().toUtf8()).object() != value)
            qFatal("The text is not the object");
        const QJsonValue isError = result.value(str("isError"));
        if (!isError.isBool() || isError.toBool() != value.contains(str("error")))
            qFatal("isError does not fit");
        return isError.toBool() ? value.value(str("error")).toObject() : value;
    }
    QJsonObject tool(const char* name, const QJsonObject& arguments = {}) {
        return valueOf(sendTool(name, arguments));
    }
    QJsonObject command(const char* name, const QString& project, const QJsonObject& args = {}) {
        return tool("run_command", obj({{"command", name}, {"project", project}, {"args", args}}));
    }
    QString open(const QString& path, const char* name = "project_open") {
        const QJsonObject opened = tool(name, obj({{"path", path}}));
        if (opened.contains(str("code")))
            qWarning() << opened;
        return opened.value(str("project")).toString();
    }

private:
    void take(const QByteArray& line) {
        const QJsonObject message = QJsonDocument::fromJson(line).object();
        if (!line.endsWith('\n') || line.count('\n') != 1 ||
            message.value(str("jsonrpc")) != QJsonValue(str("2.0")))
            qFatal("Not a message: %s", line.constData());
        got.push_back(message);
    }

    int m_id = 0;
    Server m_server;
};

QJsonObject every(const QString& project) {
    return obj({{"project", project}, {"objects", "all"}});
}

int errorOf(const QJsonObject& message) {
    return message.value(str("error"))[str("code")].toInt();
}

} // namespace

class McpTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    // The agent may use the directory "w".
    QString file(const char* name) const { return m_dir->path() + u'/' + QString::fromUtf8(name); }
    QStringList root() const { return {file("w")}; }
    static QString content(const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    }
    static bool write(const QString& path, const QByteArray& bytes) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }
    // A saved project with one circle, v1.
    QString makeProject(const char* name) const {
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(file(name), "project_new");
        const QJsonObject circle = obj(
            {{"project", project}, {"on", "l1"}, {"centre", QJsonArray{50, 50}}, {"radius", 5}});
        if (doneAt(agent.tool("draw_circle", circle)) != 1 ||
            agent.tool("project_save", obj({{"project", project}})).contains(str("code")) ||
            !agent.tool("project_close", obj({{"project", project}})).value(str("closed")).toBool())
            qFatal("No project was made");
        return file(name);
    }
    std::unique_ptr<Peer> window(const QString& path, const char* program = HOBEL_PROGRAM,
                                 Role role = Role::Gui) const {
        HostFinder finder(Registry::open().value(),
                          ProjectPath::of(path, ProjectPath::For::Existing).value(), role,
                          Mode::Open, str(program));
        std::unique_ptr<Peer> peer;
        connect(&finder, &HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        finder.start();
        if (!QTest::qWaitFor([&] { return peer != nullptr; }, kLong))
            return nullptr;
        if (!peer->hello.isReady && doneAt(peer->command("project.open")) != 0)
            return nullptr;
        return peer;
    }
    QStringList sockets() const {
        return QDir(file("run/hobelcam")).entryList({str("*.json")}, QDir::Files);
    }

    // The host of the stub loads at once and then does what its variable says.
    struct Stub {
        explicit Stub(const char* opening, const QString& folder) {
            qputenv("HOBEL_STUB_OPENING", opening);
            qputenv("HOBEL_STUB_REGISTRY", (folder + str("/run/hobelcam")).toUtf8());
            qputenv("HOBEL_STUB_LOG", (folder + str("/stub.log")).toUtf8());
        }
        ~Stub() {
            for (const char* name : {"HOBEL_STUB_OPENING", "HOBEL_STUB_REGISTRY", "HOBEL_STUB_LOG",
                                     "HOBEL_STUB_MOVED"})
                qunsetenv(name);
        }
        Stub(const Stub&) = delete;
        Stub& operator=(const Stub&) = delete;
    };

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        for (const char* name : {"run", "w", "wide"})
            QVERIFY(QDir(m_dir->path()).mkdir(str(name)));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1");
    }

    // ---- Lines

    void badLines_data() {
        QTest::addColumn<QByteArray>("line");
        QTest::addColumn<int>("number");
        QTest::addColumn<QJsonValue>("id");
        const QJsonValue none = QJsonValue::Undefined;
        QTest::newRow("not JSON") << QByteArray("hello") << kParseError << none;
        QTest::newRow("cut off") << QByteArray(R"({"jsonrpc":"2.0","id":1)") << kParseError << none;
        QTest::newRow("not UTF-8")
            << QByteArray("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"\xff\"}") << kParseError
            << none;
        QTest::newRow("several") << QByteArray(R"([{"jsonrpc":"2.0","id":1,"method":"ping"}])")
                                 << kInvalidRequest << none;
        QTest::newRow("no version")
            << QByteArray(R"({"id":1,"method":"ping"})") << kInvalidRequest << QJsonValue(1);
        QTest::newRow("another version")
            << QByteArray(R"({"jsonrpc":"1.0","id":"a","method":"ping"})") << kInvalidRequest
            << QJsonValue(str("a"));
        QTest::newRow("no method")
            << QByteArray(R"({"jsonrpc":"2.0","id":1})") << kInvalidRequest << QJsonValue(1);
        QTest::newRow("method of a wrong type")
            << QByteArray(R"({"jsonrpc":"2.0","id":1,"method":7})") << kInvalidRequest
            << QJsonValue(1);
        QTest::newRow("id null") << QByteArray(R"({"jsonrpc":"2.0","id":null,"method":"ping"})")
                                 << kInvalidRequest << none;
        QTest::newRow("id with a fraction")
            << QByteArray(R"({"jsonrpc":"2.0","id":1.5,"method":"ping"})") << kInvalidRequest
            << none;
        QTest::newRow("params in a list")
            << QByteArray(R"({"jsonrpc":"2.0","id":1,"method":"ping","params":[]})")
            << kInvalidParams << QJsonValue(1);
        QTest::newRow("infinite")
            << QByteArray(R"({"jsonrpc":"2.0","id":1,"method":"ping","params":{"x":1e999}})")
            << kInvalidParams << QJsonValue(1);
    }
    void badLines() {
        QFETCH(QByteArray, line);
        Agent agent(root());
        agent.raw(line);
        QCOMPARE(agent.got.size(), 1u);
        QTEST(errorOf(agent.got[0]), "number");
        QTEST(agent.got[0].value(str("id")), "id");
        QVERIFY(!agent.got[0].value(str("error"))[str("message")].toString().isEmpty());
        // And it goes on.
        agent.got.clear();
        QVERIFY(agent.answer(agent.send("ping")).contains(str("result")));
    }

    void silentLines() {
        Agent agent(root());
        agent.raw(R"({"jsonrpc":"2.0","id":1,"result":{}})");
        agent.raw(R"({"jsonrpc":"2.0","id":1,"error":{"code":1,"message":"x"}})");
        agent.raw(R"({"jsonrpc":"2.0","method":"notifications/unknown"})");
        agent.raw(R"({"jsonrpc":"2.0","method":"tools/list"})");
        agent.raw(R"({"jsonrpc":"2.0","method":"notifications/cancelled"})");
        agent.cancel(99);
        QVERIFY(agent.got.empty());
    }

    void splitting() {
        QList<QByteArray> lines;
        int tooLong = 0;
        const auto take = [&](const std::optional<QByteArray>& line) {
            line ? lines.append(*line) : void(++tooLong);
        };
        LineSplitter splitter;
        const QByteArray all = "{\"a\":1}\r\n\n \r\n{\"b\":\n{}\nrest";
        for (const char c : all)
            splitter.feed(QByteArrayView(&c, 1), take);
        QCOMPARE(lines, (QList<QByteArray>{"{\"a\":1}\r", "{\"b\":", "{}"}));
        lines.clear();
        splitter.feed("\nx\ny\n", take);
        QCOMPARE(lines, (QList<QByteArray>{"rest", "x", "y"}));
        QCOMPARE(tooLong, 0);

        // Exactly as long as allowed, and one more.
        lines.clear();
        const QByteArray largest(kLargestLine, 'x');
        splitter.feed(largest + '\n', take);
        QCOMPARE(lines.size(), 1);
        QCOMPARE(lines[0].size(), kLargestLine);
        lines.clear();
        splitter.feed(largest, take);
        splitter.feed("x", take);
        splitter.feed("still the same", take);
        QCOMPARE(tooLong, 0);
        splitter.feed("\nnext\n", take);
        QCOMPARE(tooLong, 1);
        QCOMPARE(lines, QList<QByteArray>{"next"});
        Agent agent(root());
        agent.server().tooLong();
        QCOMPARE(errorOf(agent.got.at(0)), kInvalidRequest);
    }

    // ---- The two revisions

    void legacy() {
        Agent agent(root());
        // Before the beginning only this.
        QCOMPARE(agent.answer(agent.send("ping")).value(str("result")), QJsonValue(obj({})));
        QCOMPARE(errorOf(agent.answer(agent.send("tools/list"))), kInvalidParams);
        QCOMPARE(errorOf(agent.answer(agent.send("initialize"))), kInvalidParams);
        // The version is that of this side, whatever was asked for.
        const QJsonObject begun =
            agent.answer(agent.send("initialize", obj({{"protocolVersion", "2024-11-05"}})))
                .value(str("result"))
                .toObject();
        QCOMPARE(begun.value(str("protocolVersion")), QJsonValue(str("2025-11-25")));
        QCOMPARE(begun.value(str("capabilities")), QJsonValue(obj({{"tools", obj({})}})));
        QCOMPARE(begun.value(str("serverInfo"))[str("name")], QJsonValue(str("hobelcam")));
        const QString advice = begun.value(str("instructions")).toString();
        QVERIFY(advice.contains(str("project_open")));
        QVERIFY(advice.endsWith(u'\n' + QFileInfo(file("w")).canonicalFilePath()));
        agent.notify("notifications/initialized");
        const QJsonObject listed =
            agent.answer(agent.send("tools/list")).value(str("result")).toObject();
        QCOMPARE(listed.keys(), QStringList{str("tools")});
        QCOMPARE(errorOf(agent.answer(agent.send("tools/list", obj({{"cursor", "x"}})))),
                 kInvalidParams);
        QCOMPARE(errorOf(agent.answer(agent.send("server/discover"))), kMethodNotFound);
        QCOMPARE(errorOf(agent.answer(agent.send("resources/list"))), kMethodNotFound);
        const QJsonObject called = agent.answer(agent.sendTool("describe_commands"));
        QVERIFY(!called.value(str("result")).toObject().contains(str("resultType")));
        QCOMPARE(errorOf(agent.answer(agent.sendTool("no_such_tool"))), kInvalidParams);
        QCOMPARE(errorOf(agent.answer(agent.send("tools/call"))), kInvalidParams);
        QCOMPARE(errorOf(agent.answer(agent.send(
                     "tools/call", obj({{"name", "undo"}, {"arguments", QJsonArray()}})))),
                 kInvalidParams);
    }

    void modern() {
        Agent agent(root());
        const auto ask = [&](const char* method, QJsonObject params = {}) {
            params.insert(str("_meta"), kModernMeta);
            return agent.answer(agent.send(method, params));
        };
        const QJsonObject found = ask("server/discover").value(str("result")).toObject();
        QCOMPARE(found.value(str("supportedVersions")), QJsonValue(QJsonArray{str("2026-07-28")}));
        QVERIFY(found.value(str("capabilities")).toObject().contains(str("tools")));
        QVERIFY(found.value(str("instructions"))
                    .toString()
                    .endsWith(u'\n' + QFileInfo(file("w")).canonicalFilePath()));
        const QJsonObject listed = ask("tools/list").value(str("result")).toObject();
        for (const QJsonObject& result : {found, listed}) {
            QVERIFY(result.value(str("ttlMs")).toInt() > 0);
            QCOMPARE(result.value(str("cacheScope")), QJsonValue(str("public")));
            QCOMPARE(result.value(str("resultType")), QJsonValue(str("complete")));
            QCOMPARE(
                result.value(str("_meta"))[str("io.modelcontextprotocol/serverInfo")][str("name")],
                QJsonValue(str("hobelcam")));
        }
        QCOMPARE(ask("tools/list").value(str("result")), QJsonValue(listed));
        const QJsonObject called =
            ask("tools/call", obj({{"name", "describe_commands"}})).value(str("result")).toObject();
        QCOMPARE(called.value(str("resultType")), QJsonValue(str("complete")));
        QCOMPARE(called.value(str("isError")), QJsonValue(false));
        // Refusals, too, are complete results.
        const QJsonObject refused =
            ask("tools/call", obj({{"name", "project_info"}})).value(str("result")).toObject();
        QCOMPARE(refused.value(str("resultType")), QJsonValue(str("complete")));
        QCOMPARE(refused.value(str("isError")), QJsonValue(true));
        QCOMPARE(errorOf(ask("resources/list")), kMethodNotFound);
        // Each request stands for itself.
        QCOMPARE(errorOf(agent.answer(agent.send("tools/list"))), kInvalidParams);

        const auto withMeta = [&](const QJsonObject& meta) {
            return agent.answer(agent.send("tools/list", obj({{"_meta", meta}})));
        };
        QCOMPARE(
            errorOf(withMeta(obj({{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}}))),
            kInvalidParams);
        QCOMPARE(errorOf(withMeta(obj({{"io.modelcontextprotocol/protocolVersion", 7}}))),
                 kInvalidParams);
        const QJsonValue unknown =
            withMeta(obj({{"io.modelcontextprotocol/protocolVersion", "2030-01-01"},
                          {"io.modelcontextprotocol/clientCapabilities", obj({})}}))
                .value(str("error"));
        QCOMPARE(unknown[str("code")].toInt(), kUnsupportedVersion);
        QCOMPARE(unknown[str("data")][str("requested")], QJsonValue(str("2030-01-01")));
        QCOMPARE(unknown[str("data")][str("supported")],
                 QJsonValue(QJsonArray{str("2026-07-28"), str("2025-11-25")}));
    }

    // ---- Tools

    void tools() {
        const Tools tools(commands());
        QSet<QString> names;
        qsizetype size = 0;
        for (const Tool& tool : tools.all()) {
            const QJsonObject described = tool.description();
            const QByteArray name = tool.name.toUtf8();
            QVERIFY2(QRegularExpression(str("^[a-z_]{4,30}$")).match(tool.name).hasMatch(), name);
            QVERIFY2(!names.contains(tool.name), name);
            names.insert(tool.name);
            QVERIFY2(described.value(str("description")).toString().size() > 10, name);
            const QJsonObject schema = described.value(str("inputSchema")).toObject();
            QCOMPARE(schema.value(str("type")), QJsonValue(str("object")));
            QCOMPARE(schema.value(str("additionalProperties")), QJsonValue(false));
            QCOMPARE(tools.find(tool.name), &tool);
            if (!tool.command)
                continue;
            // Everything that the command takes, except what is left out on purpose.
            const QJsonObject taken = schema.value(str("properties")).toObject();
            const bool opens = tool.command->scope == doc::Command::Scope::Program;
            QVERIFY2(textsOf(schema.value(str("required")))
                         .contains(opens ? str("path") : str("project")),
                     name);
            for (const doc::Field& field : tool.command->arguments)
                QVERIFY2(taken.contains(field.name) ||
                             (field.name == u"path" &&
                              (tool.name == u"project_save" || tool.name == u"project_close")) ||
                             (tool.name == u"view_sheet" &&
                              (field.name == u"file" || field.name == u"overwrite")),
                         qPrintable(tool.name + u' ' + field.name));
            // The page that an agent gets if it does not say.
            if (taken.contains(str("limit")))
                QCOMPARE(taken[str("limit")][str("default")], QJsonValue(kShortList));
            // A tool that says it only reads must do so.
            QVERIFY2(!tool.onlyReads || tool.command->effect == doc::Command::Effect::Reads, name);
            size += QJsonDocument(described).toJson(QJsonDocument::Compact).size();
        }
        QCOMPARE(names.size(), 26);
        // An agent has this in its memory all the time.
        QVERIFY2(size < 32000, QByteArray::number(size));
        // Every tool that the texts name.
        const QString advice = instructions({str("/a%1"), str("/b")});
        QVERIFY(advice.endsWith(str("\n/a%1\n/b")));
        for (const char* name :
             {"project_open", "project_new", "project_info", "run_batch", "project_save"})
            QVERIFY(advice.contains(str(name)) && names.contains(str(name)));
    }

    void describe() {
        Agent agent(root());
        agent.begin();
        const QJsonArray all = agent.tool("describe_commands").value(str("commands")).toArray();
        QStringList names;
        for (const QJsonValue& one : all)
            names << one[str("name")].toString();
        QStringList expected;
        for (const doc::Command* command : commands().all())
            expected << command->name;
        QCOMPARE(names, expected);
        const QJsonArray full =
            agent
                .tool("describe_commands",
                      obj({{"commands", QJsonArray{str("transform.rotate"), str("project.open")}}}))
                .value(str("commands"))
                .toArray();
        QCOMPARE(full.size(), 2);
        QCOMPARE(full[0][str("args")],
                 QJsonValue(doc::argumentSchema(*commands().find(str("transform.rotate")))));
        QCOMPARE(full[0][str("needs")], QJsonValue(str("project")));
        QCOMPARE(full[0][str("in_batch")], QJsonValue(true));
        QCOMPARE(full[1][str("needs")], QJsonValue(str("path")));
        QCOMPARE(full[1][str("in_batch")], QJsonValue(false));
        QCOMPARE(codeOf(agent.tool("describe_commands",
                                   obj({{"commands", QJsonArray{str("transform.rotat")}}}))),
                 str("unknown_command"));
    }

    // Whatever another client can do, an agent can, with the same outcome.
    void everyCommand() {
        const QString theirs = makeProject("w/theirs.hbl");
        const QString ours = makeProject("w/ours.hbl");
        QVERIFY(write(file("w/a.svg"), "<svg xmlns='http://www.w3.org/2000/svg' width='10mm' "
                                       "height='10mm'><path d='M1 1h5'/></svg>"));
        const auto peer = window(theirs, HOBEL_PROGRAM, Role::Mcp);
        QVERIFY(peer);
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(ours);
        QVERIFY(!project.isEmpty());

        const std::map<QString, QJsonObject> fitting{
            {str("draw.text"), obj({{"on", "l1"},
                                    {"text", "I"},
                                    {"family", "No such font"},
                                    {"em", 10},
                                    {"at", QJsonArray{0, 0}}})},
            {str("project.import"), obj({{"sheet", "s1"}, {"file", file("w/a.svg")}})},
            {str("project.batch"),
             obj({{"steps",
                   QJsonArray{step("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}))}}})},
            {str("layer.add"), obj({{"sheet", "s1"}, {"name", "New"}})},
            {str("path.trim"), obj({{"object", "v1"}, {"at", QJsonArray{0, 0}}, {"radius", 1}})},
            {str("path.extend"), obj({{"object", "v1"}, {"at", QJsonArray{0, 0}}, {"radius", 1}})},
            {str("shape.curvetext"), obj({{"object", "v1"}, {"em", 7}})},
            {str("shape.ellipse"), obj({{"object", "v1"}, {"rx", 7}})},
            {str("shape.polygon"), obj({{"object", "v1"}, {"radius", 7}})},
            {str("shape.rectangle"), obj({{"object", "v1"}, {"width", 7}})},
            {str("shape.star"), obj({{"object", "v1"}, {"outer", 7}})},
            {str("shape.text"), obj({{"object", "v1"}, {"em", 7}})},
            {str("transform.move"), obj({{"objects", "v1"}, {"by", QJsonArray{1, 2}}})}};
        int done = 0;
        for (const doc::Command* command : commands().all()) {
            const QString& name = command->name;
            if (command->scope == doc::Command::Scope::Program || name == u"project.close" ||
                name.startsWith(u"test."))
                continue; // see below
            const auto known = fitting.find(name);
            QJsonObject args;
            if (known != fitting.end()) {
                args = known->second;
            } else {
                for (const doc::Field& field : command->arguments)
                    if (field.required)
                        args.insert(field.name, fits(field));
            }
            const QByteArray typed = name.toLatin1();
            QJsonObject direct = args;
            if (name == u"project.save")
                direct.insert(str("path"), theirs);
            if (name == u"project.save-as") {
                direct.insert(str("path"), file("w/theirs2.hbl"));
                args.insert(str("path"), file("w/ours2.hbl"));
            }
            if (name == u"project.export") {
                direct.insert(str("file"), file("w/theirs.svg"));
                args.insert(str("file"), file("w/ours.svg"));
            }
            const QJsonObject expected = peer->command(typed.constData(), direct);
            const QJsonObject got = agent.command(typed.constData(), project, args);
            QVERIFY2(codeOf(got) == codeOf(expected),
                     typed + ": " + QJsonDocument(got).toJson() + QJsonDocument(expected).toJson());
            // Not refused for what they look like, which would say nothing.
            for (const char* code : {"unknown_command", "unknown_argument", "missing_argument",
                                     "wrong_type", "invalid_format", "invalid_choice"})
                QVERIFY2(codeOf(got) != str(code), typed + ": " + QJsonDocument(got).toJson());
            if (codeOf(got).isEmpty())
                ++done;
            if (command->effect == doc::Command::Effect::Modifies && codeOf(got).isEmpty())
                QVERIFY2(revisionOf(got) == revisionOf(expected), typed);
        }
        QVERIFY2(done > 20, QByteArray::number(done));
        QCOMPARE(QFileInfo(file("w/ours2.hbl")).exists(), true);
        const QJsonObject theirInfo = peer->command("project.info").value(str("value")).toObject();
        QCOMPARE(agent.tool("project_info", obj({{"project", project}})).value(str("sheets")),
                 theirInfo.value(str("sheets")));

        // Those that begin and end.
        QVERIFY(agent.command("project.close", project, obj({{"discard", true}}))
                    .value(str("closed"))
                    .toBool());
        const QJsonObject opened =
            agent.tool("run_command", obj({{"command", "project.open"}, {"path", ours}}));
        QCOMPARE(
            codeOf(agent.tool("run_command", obj({{"command", "project.new"}, {"path", ours}}))),
            str("already_exists"));
        QVERIFY(!opened.value(str("project")).toString().isEmpty());
        QCOMPARE(codeOf(agent.tool("run_command", obj({{"command", "project.open"}}))),
                 str("missing_argument"));
        QCOMPARE(codeOf(agent.tool("run_command", obj({{"command", "project.info"}}))),
                 str("missing_argument"));
        QCOMPARE(codeOf(agent.tool("run_command", obj({{"command", "project.info"},
                                                       {"project", opened.value(str("project"))},
                                                       {"path", ours}}))),
                 str("unknown_argument"));
        QCOMPARE(codeOf(agent.command("project.inf", str("x"))), str("unknown_command"));
        // A wrong type, which only the command knows.
        QCOMPARE(codeOf(agent.command("layer.rename", opened.value(str("project")).toString(),
                                      obj({{"id", "l1"}, {"name", 7}}))),
                 str("wrong_type"));
    }

    void picture() {
        const QString path = makeProject("w/a.hbl");
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(path);
        const QJsonObject asked =
            obj({{"project", project}, {"sheet", "s1"}, {"pixels", 200}, {"labels", true}});
        const int id = agent.sendTool("view_sheet", asked);
        const QJsonObject value = agent.valueOf(id);
        QVERIFY2(codeOf(value).isEmpty(), QJsonDocument(value).toJson());
        QCOMPARE(value.value(str("width")), QJsonValue(200));
        // The picture comes as one, and its letters nowhere else.
        QVERIFY(!value.contains(str("image")));
        const QJsonArray content = agent.answer(id)[str("result")][str("content")].toArray();
        QCOMPARE(content.size(), 2);
        QCOMPARE(content[1][str("type")], QJsonValue(str("image")));
        QCOMPARE(content[1][str("mimeType")], QJsonValue(str("image/png")));
        const auto widthOf = [](const QByteArray& png) {
            return png.startsWith("\x89PNG\r\n") ? qFromBigEndian<quint32>(png.constData() + 16)
                                                 : 0;
        };
        const QByteArray png =
            QByteArray::fromBase64(content[1][str("data")].toString().toLatin1());
        QCOMPARE(widthOf(png), 200u);
        // A refusal has none.
        const int refused =
            agent.sendTool("view_sheet", obj({{"project", project}, {"sheet", "s9"}}));
        QCOMPARE(codeOf(agent.valueOf(refused)), str("not_found"));
        QCOMPARE(agent.answer(refused)[str("result")][str("content")].toArray().size(), 1);

        // The command itself can also write a file, where the agent may.
        QCOMPARE(codeOf(agent.command("view.render", project,
                                      obj({{"sheet", "s1"}, {"file", file("wide/a.png")}}))),
                 str("outside_roots"));
        QVERIFY(!QFileInfo::exists(file("wide/a.png")));
        const QJsonObject written = agent.command(
            "view.render", project, obj({{"sheet", "s1"}, {"pixels", 100}, {"file", "a.png"}}));
        QVERIFY2(codeOf(written).isEmpty(), QJsonDocument(written).toJson());
        QFile made(file("w/a.png"));
        QVERIFY(made.open(QIODevice::ReadOnly));
        QCOMPARE(widthOf(made.readAll()), 100u);
    }

    // ---- Directories

    void directories() {
        QVERIFY(QDir(file("w")).mkdir(str("sub")));
        QVERIFY(QFile::link(file("wide"), file("w/out")));
        QVERIFY(QFile::link(file("w/sub"), file("w/in")));
        QVERIFY(QFile::link(file("wide/none"), file("w/dangling")));
        QVERIFY(QFile::link(file("w"), file("alias")));
        QVERIFY(write(file("wide/there"), "x"));
        QVERIFY(QFile::link(file("wide/there"), file("w/there")));
        const QString real = QFileInfo(file("w")).canonicalFilePath();
        const Roots roots = Roots::of({file("alias"), file("w/sub")}).value();
        QCOMPARE(roots.folders(), (QStringList{real, real + str("/sub")}));
        const auto inside = [&](const QString& path) {
            const auto got = roots.inside(path);
            return got ? got.value() : got.error().code;
        };
        QCOMPARE(inside(str("a.hbl")), real + str("/a.hbl"));
        QCOMPARE(inside(str("./sub/../a.hbl")), real + str("/a.hbl"));
        QCOMPARE(inside(file("w/new/deep/a.hbl")), real + str("/new/deep/a.hbl"));
        QCOMPARE(inside(file("alias/a.hbl")), real + str("/a.hbl"));
        QCOMPARE(inside(str("in/a.hbl")), real + str("/sub/a.hbl"));
        QCOMPARE(inside(file("w/\u0160onas \U0001fab5.hbl")),
                 real + QString::fromUtf8("/\u0160onas \U0001fab5.hbl"));
        for (const QString& outside :
             {str("../a.hbl"), file("a.hbl"), file("wide/a.hbl"), str("out/a.hbl"),
              str("out/new/a.hbl"), str("there"), str("dangling"), str("dangling/a.hbl"),
              str("sub/../../a.hbl"), str("/etc/passwd"), str("/"), file("w2")})
            QCOMPARE(inside(outside), str("outside_roots"));
        QCOMPARE(inside({}), str("invalid_path"));
        QCOMPARE(inside(str("a") + QChar(u'\0') + str("b")), str("invalid_path"));

        QCOMPARE(Roots::of({}).error().code, str("missing_argument"));
        QCOMPARE(Roots::of({file("none")}).error().code, str("not_found"));
        QCOMPARE(Roots::of({file("w"), QString()}).error().code, str("not_found"));
        QCOMPARE(Roots::of({file("wide/there")}).error().code, str("not_found"));
        QCOMPARE(Roots::of({str("/")}).value().inside(str("etc/x")).value().endsWith(str("/x")),
                 true);
    }

    void pagesOfPdf() {
        makeProject("w/job.hbl");
        QVERIFY(write(file("w/a.pdf"), test::smallPdf({"1 1 m 2 2 l S", "3 3 m 5 6 l S"})));
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(str("job.hbl"));
        const auto import = [&](QJsonObject arguments) {
            arguments.insert(str("project"), project);
            arguments.insert(str("sheet"), str("s1"));
            arguments.insert(str("file"), str("a.pdf"));
            return agent.tool("import_file", arguments);
        };
        const QJsonObject first = import({});
        QCOMPARE(first.value(str("pages")), QJsonValue(2));
        QCOMPARE(first.value(str("notes"))[0][str("code")], QJsonValue(str("other_pages")));
        const QJsonObject second = import(obj({{"page", 2}}));
        QCOMPARE(second.value(str("min")), QJsonValue(QJsonArray{3, 3}));
        QCOMPARE(codeOf(import(obj({{"page", 3}}))), str("no_such_page"));
    }

    void onlyInside() {
        const QString path = makeProject("w/job.hbl");
        const QString drawing = str("<svg xmlns='http://www.w3.org/2000/svg' width='10mm' "
                                    "height='10mm'><path d='M1 1h5'/></svg>");
        QVERIFY(write(file("wide/a.svg"), drawing.toUtf8()));
        QVERIFY(write(file("w/a.svg"), drawing.toUtf8()));
        QVERIFY(QFile::copy(path, file("wide/job.hbl")));
        Agent agent(root());
        agent.begin();
        const auto refusedFor = [&](const QJsonObject& got) {
            return codeOf(got) + u' ' + got.value(str("field")).toString();
        };
        for (const char* tool : {"project_open", "project_new"}) {
            QCOMPARE(refusedFor(agent.tool(tool, obj({{"path", file("wide/job.hbl")}}))),
                     str("outside_roots path"));
            QCOMPARE(refusedFor(agent.tool(tool, obj({{"path", "../wide/new.hbl"}}))),
                     str("outside_roots path"));
        }
        const QString project = agent.open(str("job.hbl"));
        const auto on = [&](QJsonObject arguments) {
            arguments.insert(str("project"), project);
            return arguments;
        };
        const QJsonObject in = obj({{"sheet", "s1"}, {"file", file("wide/a.svg")}});
        const QJsonObject out = obj({{"sheet", "s1"}, {"file", file("wide/b.svg")}});
        QCOMPARE(refusedFor(agent.tool("import_file", on(in))), str("outside_roots file"));
        QCOMPARE(refusedFor(agent.tool("export_file", on(out))), str("outside_roots file"));
        QCOMPARE(refusedFor(agent.command("project.export", project, out)),
                 str("outside_roots file"));
        QCOMPARE(refusedFor(agent.command("project.save-as", project,
                                          obj({{"path", file("wide/b.hbl")}}))),
                 str("outside_roots path"));
        QCOMPARE(
            refusedFor(agent.command("project.save", project, obj({{"path", file("wide/b.hbl")}}))),
            str("outside_roots path"));
        const QJsonObject move =
            step("transform.move", obj({{"objects", "v1"}, {"by", QJsonArray{1, 0}}}));
        const QJsonObject batch = agent.tool(
            "run_batch", on(obj({{"steps", QJsonArray{move, step("project.import", in)}}})));
        QCOMPARE(refusedFor(batch), str("outside_roots file"));
        QCOMPARE(batch.value(str("step")), QJsonValue(1));
        // Nothing of all this did anything.
        QCOMPARE(QDir(file("wide")).entryList(QDir::Files),
                 (QStringList{str("a.svg"), str("job.hbl")}));
        QCOMPARE(agent.tool("find_objects", every(project)).value(str("total")), QJsonValue(1));

        // Inside, relative paths too. Those of a batch are resolved like the others.
        const QJsonObject here = obj({{"sheet", "s1"}, {"file", "a.svg"}});
        QCOMPARE(doneAt(agent.tool("import_file", on(here))), 1);
        QCOMPARE(doneAt(agent.tool("run_batch",
                                   on(obj({{"steps", QJsonArray{step("project.import", here)}}})))),
                 2);
        QCOMPARE(agent.tool("export_file", on(obj({{"sheet", "s1"}, {"file", "b.svg"}})))
                     .value(str("file")),
                 QJsonValue(QFileInfo(file("w")).canonicalFilePath() + str("/b.svg")));
        QVERIFY(content(file("w/b.svg")).contains(str("<svg")));
        // The registry says no to a second one, and the agent has to ask for it.
        QCOMPARE(codeOf(agent.tool("export_file", on(obj({{"sheet", "s1"}, {"file", "b.svg"}})))),
                 str("already_exists"));
    }

    // Someone in a window moves the project to where the agent may not go.
    void savedOutside() {
        const QString path = makeProject("w/job.hbl");
        const auto gui = window(path);
        QVERIFY(gui);
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(path);
        const QJsonObject handle = obj({{"project", project}});
        QCOMPARE(codeOf(gui->command("project.save-as", obj({{"path", file("w/other.hbl")}}))),
                 QString());
        QVERIFY(agent.tool("project_save", handle)
                    .value(str("path"))
                    .toString()
                    .endsWith(str("/w/other.hbl")));
        QCOMPARE(codeOf(gui->command("project.save-as", obj({{"path", file("wide/other.hbl")}}))),
                 QString());
        QTRY_COMPARE(codeOf(agent.tool("project_info", handle)), str("unknown_project"));
        const QJsonObject refused = agent.tool(
            "draw_circle",
            obj({{"project", project}, {"on", "l1"}, {"centre", QJsonArray{1, 1}}, {"radius", 1}}));
        QVERIFY2(refused.value(str("message")).toString().contains(str("wide/other.hbl")),
                 QJsonDocument(refused).toJson());
        QCOMPARE(revisionOf(gui->command("project.info")), 0);
    }

    // The agent saves what it knows as job.hbl, and by then it is something else.
    void savedElsewhereMeanwhile() {
        const QString path = makeProject("w/job.hbl");
        const auto gui = window(path, HOBEL_SLOW_HOST);
        QVERIFY(gui);
        const auto other = window(path, HOBEL_SLOW_HOST, Role::Mcp);
        QVERIFY(other);
        Agent agent(root(), HOBEL_SLOW_HOST);
        agent.begin();
        const QJsonObject handle = obj({{"project", agent.open(path)}});
        // Both wait behind this one, in the order in which they come.
        gui->sendCommand("test.slow", obj({{"ms", 2000}}));
        QVERIFY(gui->next("progress"));
        other->sendCommand("project.save-as", obj({{"path", file("w/other.hbl")}}));
        QTest::qWait(500);
        const int saving = agent.sendTool("project_save", handle);
        QVERIFY(gui->until([&] { return agent.isAnswered(saving); }));
        QCOMPARE(codeOf(agent.valueOf(saving)), str("path_changed"));
        const int again = agent.sendTool("project_save", handle);
        QVERIFY(gui->until([&] { return agent.isAnswered(again); }));
        QVERIFY(agent.valueOf(again).value(str("path")).toString().endsWith(str("/w/other.hbl")));
    }

    // The file of a save was written, and then the host died before it could say so.
    void recoveredElsewhere_data() {
        QTest::addColumn<QString>("target");
        QTest::newRow("inside") << str("w/other.hbl");
        QTest::newRow("outside") << str("wide/other.hbl");
    }
    void recoveredElsewhere() {
        QFETCH(const QString, target);
        const auto pathOf = [](const QString& of) {
            return ProjectPath::of(of, ProjectPath::For::Existing).value();
        };
        const auto journalOf = [&](const QString& of) {
            return host::JournalFolder::ofUser().file(pathOf(of).key());
        };
        const auto bytesOf = [](const QString& of) {
            QFile f(of);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const QString from = makeProject("w/job.hbl");
        const QString to = m_dir->path() + u'/' + target;
        const auto gui = window(from);
        QVERIFY(gui);
        QCOMPARE(
            doneAt(gui->command("draw.circle",
                                obj({{"on", "l1"}, {"centre", QJsonArray{9, 9}}, {"radius", 1}}))),
            1);
        const QByteArray before = bytesOf(journalOf(from));
        QVERIFY(!before.isEmpty());
        QCOMPARE(codeOf(gui->command("project.save-as", obj({{"path", to}}))), QString());
        gui->process->kill();
        QVERIFY(gui->process->waitForFinished(kLong));
        QVERIFY(QFile::remove(journalOf(to)));
        QVERIFY(write(journalOf(from), before));
        {
            const doc::Registry none;
            const auto found =
                host::Journal::find(host::JournalFolder::ofUser(), pathOf(from), none);
            QVERIFY(found && found.value());
            found.value()->journal->saving({pathOf(to), io::contentHash(bytesOf(to)), 1});
        }

        Agent agent(root());
        agent.begin();
        const QJsonObject recovered =
            agent.tool("run_command", obj({{"command", "project.recover"}, {"path", from}}));
        if (target.startsWith(u"wide")) {
            QCOMPARE(codeOf(recovered), str("outside_roots"));
            QVERIFY2(recovered.value(str("message")).toString().contains(pathOf(to).file()),
                     "It does not say where the project is");
            // Nothing is given up. All of it had reached the file, so that is where it is.
            QVERIFY(QTest::qWaitFor([&] { return sockets().isEmpty(); }, kLong));
            Agent other({file("wide")});
            other.begin();
            const QString there = other.open(to);
            QCOMPARE(
                other.tool("list_objects", every(there)).value(str("objects")).toArray().size(), 2);
            return;
        }
        QCOMPARE(recovered.value(str("file")), QJsonValue(pathOf(to).file()));
        const QJsonObject handle = obj({{"project", recovered.value(str("project"))}});
        QVERIFY(agent.tool("project_save", handle)
                    .value(str("path"))
                    .toString()
                    .endsWith(str("/w/other.hbl")));
    }

    void hostEndsWhileOpening_data() {
        QTest::addColumn<QString>("code");
        QTest::newRow("dies-loading") << str("host_lost");
        QTest::newRow("hangs-up-loading") << str("host_lost");
        QTest::newRow("closes-loading") << str("project_closed");
        QTest::newRow("silent-loading") << str("host_silent");
        QTest::newRow("error") << str("damaged");
        QTest::newRow("dies") << str("host_lost");
        QTest::newRow("nonsense") << str("host_lost");
        QTest::newRow("closing") << str("project_closed");
        QTest::newRow("silent-loaded") << str("host_silent");
        QTest::newRow("dies-at-ping") << str("host_lost");
        QTest::newRow("closes-at-ping") << str("project_closed");
    }
    // At every step from the command that loads to the ping after its answer.
    void hostEndsWhileOpening() {
        QFETCH(const QString, code);
        const QString path = makeProject("w/job.hbl");
        const Stub stub(QTest::currentDataTag(), m_dir->path());
        cli::CallTimes times;
        times.ping = std::chrono::milliseconds(100);
        times.silent = std::chrono::milliseconds(1000);
        Agent agent(root(), HOBEL_STUB_HOST, times);
        agent.begin();
        const int opening = agent.sendTool("project_open", obj({{"path", path}}));
        QCOMPARE(codeOf(agent.valueOf(opening)), code);
        QTest::qWait(200);
        QCOMPARE(std::ranges::count_if(agent.got,
                                       [&](const QJsonObject& m) {
                                           return m.value(str("id")) == QJsonValue(opening);
                                       }),
                 1);
        // Nobody who asks again gets a handle of a host that is gone.
        QVERIFY(QTest::qWaitFor([&] { return agent.server().findChildren<QObject*>().isEmpty(); },
                                kLong));
    }

    void fileInAnyOrder_data() {
        QTest::addColumn<bool>("isInside");
        for (const char* when :
             {"moved-before", "moved-after", "moved-twice", "moved-at-ping", "moved-last"}) {
            QTest::addRow("%s inside", when) << true;
            QTest::addRow("%s outside", when) << false;
        }
    }
    // A recovery has moved the project, and the host says so at one moment or another.
    void fileInAnyOrder() {
        QFETCH(const bool, isInside);
        const QByteArray when = QByteArray(QTest::currentDataTag()).split(' ').first();
        const QString path = makeProject("w/job.hbl");
        const QString to = isInside ? makeProject("w/other.hbl") : file("wide/other.hbl");
        const Stub stub(when.constData(), m_dir->path());
        qputenv("HOBEL_STUB_MOVED", to.toUtf8());
        Agent agent(root(), HOBEL_STUB_HOST);
        agent.begin();
        const int opening = agent.sendTool("project_open", obj({{"path", path}}));
        QVERIFY(QTest::qWaitFor([&] { return agent.isAnswered(opening); }, 5000));
        const QJsonObject opened = agent.valueOf(opening);
        const QJsonObject handle = obj({{"project", opened.value(str("project"))}});
        if (when == "moved-last") {
            // Said later than any answer, it counts from then on, as after a save by another.
            QCOMPARE(opened.value(str("file")), QJsonValue(path));
            QTest::qWait(500);
            if (!isInside) {
                const QJsonObject later = agent.tool("project_info", handle);
                QCOMPARE(codeOf(later), str("unknown_project"));
                QVERIFY(later.value(str("message")).toString().contains(to));
                return;
            }
        } else if (!isInside) {
            QCOMPARE(codeOf(opened), str("outside_roots"));
            QVERIFY(opened.value(str("message")).toString().contains(to));
            return;
        } else {
            QCOMPARE(opened.value(str("file")), QJsonValue(to));
        }
        // The stub answers with the path it was asked to save.
        QCOMPARE(agent.tool("project_save", handle).value(str("path")), QJsonValue(to));
    }

    void openedWithoutFile_data() {
        QTest::addColumn<QByteArray>("opening");
        QTest::newRow("never said") << QByteArray("no-file");
        QTest::newRow("ping refused") << QByteArray("ping-refused");
    }
    // A host that never says where the file is has it where it was asked for.
    void openedWithoutFile() {
        QFETCH(const QByteArray, opening);
        const QString path = makeProject("w/job.hbl");
        const Stub stub(opening.constData(), m_dir->path());
        Agent agent(root(), HOBEL_STUB_HOST);
        agent.begin();
        const int id = agent.sendTool("project_open", obj({{"path", path}}));
        QVERIFY(QTest::qWaitFor([&] { return agent.isAnswered(id); }, 5000));
        QCOMPARE(agent.valueOf(id).value(str("file")), QJsonValue(path));
    }

    // The protocol does not say which of the two comes first.
    void fileBeforeTheAnswer() {
        const QString path = makeProject("w/job.hbl");
        const Stub stub("file-before", m_dir->path());
        cli::CallTimes times;
        times.ping = std::chrono::milliseconds(100);
        times.silent = std::chrono::milliseconds(1000);
        Agent agent(root(), HOBEL_STUB_HOST, times);
        agent.begin();
        const int opening = agent.sendTool("project_open", obj({{"path", path}}));
        QVERIFY2(QTest::qWaitFor([&] { return agent.isAnswered(opening); }, 5000),
                 "The agent waits for ever");
        QVERIFY(agent.valueOf(opening).value(str("file")).toString().endsWith(str("/w/job.hbl")));
    }

    void leftWhileOpening_data() {
        QTest::addColumn<bool>("isCancelled");
        QTest::newRow("cancelled") << true;
        QTest::newRow("server ends") << false;
    }
    void leftWhileOpening() {
        QFETCH(const bool, isCancelled);
        const QString path = makeProject("w/job.hbl");
        const Stub stub("late", m_dir->path());
        const auto log = [&] { return content(file("stub.log")); };
        {
            Agent agent(root(), HOBEL_STUB_HOST);
            agent.begin();
            const int opening = agent.sendTool("project_open", obj({{"path", path}}));
            QVERIFY(QTest::qWaitFor([&] { return log().contains(str("command")); }, kLong));
            QTest::qWait(100); // for the answer to arrive
            QVERIFY(!agent.isAnswered(opening));
            if (isCancelled)
                agent.cancel(opening);
            else
                agent.server().end();
            QVERIFY(QTest::qWaitFor([&] { return sockets().isEmpty(); }, kLong));
            QTest::qWait(600);
            QVERIFY(!agent.isAnswered(opening));
        }
        // It only hung up, and did not close anything.
        QCOMPARE(log(), str("start\ncommand\n"));
    }

    // The same with a real host that has work which was never saved, stopped at any moment.
    void recoveryIsNotGivenUp_data() { leftWhileOpening_data(); }
    void recoveryIsNotGivenUp() {
        QFETCH(const bool, isCancelled);
        const QString path = makeProject("w/job.hbl");
        const auto gui = window(path);
        QVERIFY(gui);
        QCOMPARE(
            doneAt(gui->command("draw.circle",
                                obj({{"on", "l1"}, {"centre", QJsonArray{9, 9}}, {"radius", 1}}))),
            1);
        gui->process->kill();
        QVERIFY(gui->process->waitForFinished(kLong));
        const QJsonObject recover = obj({{"command", "project.recover"}, {"path", path}});
        for (const int after : {0, 20, 40, 60, 80, 120, 200}) {
            Agent agent(root());
            agent.begin();
            const int opening = agent.sendTool("run_command", recover);
            QTest::qWait(after);
            if (isCancelled)
                agent.cancel(opening);
            else
                agent.server().end();
            // The end of this block waits until the host is gone.
        }
        Agent agent(root());
        agent.begin();
        const QJsonObject recovered = agent.tool("run_command", recover);
        QCOMPARE(agent.tool("list_objects", every(recovered.value(str("project")).toString()))
                     .value(str("objects"))
                     .toArray()
                     .size(),
                 2);
    }

    // Its handle is not known yet, but the same path can be asked for once more.
    void openedTwiceAtOnce() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root());
        agent.begin();
        const int first = agent.sendTool("project_open", obj({{"path", path}}));
        const int second = agent.sendTool("project_open", obj({{"path", path}}));
        const int third = agent.sendTool("project_open", obj({{"path", path}}));
        for (const int id : {first, second, third})
            QVERIFY2(QTest::qWaitFor([&] { return agent.isAnswered(id); }, kLong),
                     qPrintable(QString::number(id)));
        // Each starts a host, and any of them can be the one that gets the project.
        int loaded = 0;
        QSet<QString> handles;
        for (const int id : {first, second, third}) {
            const QJsonObject value = agent.valueOf(id);
            QVERIFY2(value.contains(str("project")), qPrintable(QString::number(id)));
            if (!value.value(str("already_open")).toBool())
                ++loaded;
            const QString handle = value.value(str("project")).toString();
            handles.insert(handle);
            QCOMPARE(value.value(str("file")), QJsonValue(path));
            QVERIFY(agent.tool("list_objects", every(handle)).contains(str("objects")));
        }
        QCOMPARE(loaded, 1);
        QCOMPARE(handles.size(), 3);
    }

    // ---- Handles

    void handles() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root());
        agent.begin();
        const auto unknown = [&](const QString& project) {
            const QJsonObject got = agent.tool("project_info", obj({{"project", project}}));
            return codeOf(got) == u"unknown_project" &&
                   got.value(str("field")) == QJsonValue(str("project"));
        };
        QVERIFY(unknown(str("made up")));
        QCOMPARE(codeOf(agent.tool("project_open", obj({{"path", "none.hbl"}}))), str("not_found"));
        const QString first = agent.open(path);
        // The same project twice is two handles, and the second is a guest.
        const QJsonObject again = agent.tool("project_open", obj({{"path", path}}));
        const QString second = again.value(str("project")).toString();
        QCOMPARE(again.value(str("already_open")), QJsonValue(true));
        QVERIFY(first != second);
        const QJsonObject circle =
            obj({{"project", second}, {"on", "l1"}, {"centre", QJsonArray{20, 20}}, {"radius", 2}});
        QCOMPARE(doneAt(agent.tool("draw_circle", circle)), 1);
        QCOMPARE(agent.tool("find_objects", every(first)).value(str("ids")),
                 QJsonValue(QJsonArray{str("v1"), str("v2")}));
        QCOMPARE(codeOf(agent.tool("project_close", obj({{"project", first}, {"save", true}}))),
                 str("clients_attached"));
        QCOMPARE(agent.tool("project_close", obj({{"project", second}})), obj({{"closed", false}}));
        QVERIFY(unknown(second));
        // It says why, as an agent may have forgotten that it closed this one.
        const auto messageFor = [&](const QString& project) {
            return agent.tool("project_info", obj({{"project", project}}))
                .value(str("message"))
                .toString();
        };
        QVERIFY(messageFor(second).startsWith(str("This handle is not valid any more. ")));
        QVERIFY(messageFor(str("made up")).startsWith(str("There is no project")));
        // The host can hear of this before it notices that the second has hung up.
        QTRY_COMPARE(codeOf(agent.tool("project_close", obj({{"project", first}}))),
                     str("unsaved_changes"));
        QCOMPARE(agent.tool("project_close", obj({{"project", first}, {"save", true}})),
                 obj({{"closed", true}}));
        QVERIFY(unknown(first));
        // It is free at once.
        const QString third = agent.open(path);
        QCOMPARE(agent.tool("find_objects", every(third)).value(str("total")), QJsonValue(2));
        QCOMPARE(sockets().size(), 1);
    }

    void aNewOne() {
        Agent agent(root());
        agent.begin();
        const QJsonObject made =
            agent.tool("project_new", obj({{"path", "new.hbl"}, {"size", QJsonArray{300, 200}}}));
        const QJsonObject handle = obj({{"project", made.value(str("project"))}});
        QCOMPARE(made.value(str("file")).toString(),
                 QFileInfo(file("w")).canonicalFilePath() + str("/new.hbl"));
        QVERIFY(!QFileInfo::exists(file("w/new.hbl")));
        QVERIFY(!agent.tool("project_save", handle).contains(str("code")));
        QVERIFY(QFileInfo::exists(file("w/new.hbl")));
        QVERIFY(agent.tool("project_close", handle).value(str("closed")).toBool());
        QCOMPARE(codeOf(agent.tool("project_new", obj({{"path", "new.hbl"}}))),
                 str("already_exists"));
    }

    // A program that cannot be started, so that this costs nothing.
    void mostProjects() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root(), "/no/such/program");
        agent.begin();
        std::vector<int> all;
        for (int i = 0; i <= kMostProjects; ++i)
            all.push_back(agent.sendTool("project_open", obj({{"path", path}})));
        QVERIFY(agent.isAnswered(all.back()));
        QCOMPARE(codeOf(agent.valueOf(all.back())), str("limit"));
        for (int i = 0; i < kMostProjects; ++i) {
            const QString code = codeOf(agent.valueOf(all[std::size_t(i)]));
            QVERIFY(!code.isEmpty() && code != u"limit");
        }
        // Those that failed do not count any more.
        QTRY_VERIFY(codeOf(agent.tool("project_open", obj({{"path", path}}))) != u"limit");
    }

    // ---- With a window

    void withAWindow() {
        const QString path = makeProject("w/job.hbl");
        const auto gui = window(path);
        QVERIFY(gui);
        Agent agent(root());
        agent.begin();
        const QJsonObject opened = agent.tool("project_open", obj({{"path", path}}));
        const QString project = opened.value(str("project")).toString();
        QCOMPARE(opened.value(str("already_open")), QJsonValue(true));
        // "Put a copy of these over there."
        QCOMPARE(codeOf(gui->command("selection.set", obj({{"ids", QJsonArray{str("v1")}}}))),
                 QString());
        const int asked = agent.sendTool("get_selection", obj({{"project", project}}));
        QVERIFY(gui->until([&] { return agent.isAnswered(asked); }));
        QCOMPARE(agent.valueOf(asked).value(str("ids")), QJsonValue(QJsonArray{str("v1")}));
        const int copied = agent.sendTool(
            "run_command",
            obj({{"command", "arrange.copy"},
                 {"project", project},
                 {"args", obj({{"objects", "selected"}, {"by", QJsonArray{30, 0}}})}}));
        QVERIFY(gui->until([&] { return agent.isAnswered(copied); }));
        QCOMPARE(agent.valueOf(copied).value(str("created")), QJsonValue(QJsonArray{str("v2")}));
        const auto told = gui->next("activity.ended");
        QVERIFY(told);
        // An agent cannot close it under the person's hands.
        QCOMPARE(agent.tool("project_close", obj({{"project", project}, {"save", true}})),
                 obj({{"closed", false}}));
        QVERIFY(gui->isConnected());
        QCOMPARE(doneAt(gui->command("project.info")), 1);
        const QString again = agent.open(path);
        // The window goes, and the agent hears of it.
        const QJsonObject refused = gui->command("project.close");
        QCOMPARE(codeOf(refused), str("clients_attached"));
        QCOMPARE(codeOf(gui->command("project.close", obj({{"disconnect", clientIds(refused)}}))),
                 QString());
        QTRY_COMPARE(codeOf(agent.tool("project_info", obj({{"project", again}}))),
                     str("unknown_project"));
        // It was saved.
        QCOMPARE(agent.tool("find_objects", every(agent.open(path))).value(str("total")),
                 QJsonValue(2));
    }

    // The agent opened it, and it belongs to the window that comes later.
    void aWindowTakesOver_data() {
        QTest::addColumn<bool>("ends");
        QTest::newRow("the handle is closed") << false;
        QTest::newRow("the server ends") << true;
    }
    void aWindowTakesOver() {
        QFETCH(bool, ends);
        const QString path = makeProject("w/job.hbl");
        cli::CallTimes times;
        times.exit = std::chrono::milliseconds(2000);
        Agent agent(root(), HOBEL_PROGRAM, times);
        agent.begin();
        const QJsonObject handle = obj({{"project", agent.open(path)}});
        const auto gui = window(path);
        QVERIFY(gui);
        QVERIFY(!gui->process);
        QCOMPARE(doneAt(gui->command("layer.add", obj({{"sheet", "s1"}, {"name", "New"}}))), 1);
        if (ends) {
            agent.server().end();
            QTRY_COMPARE_WITH_TIMEOUT(agent.ended, 1, kLong);
        } else {
            QCOMPARE(agent.tool("project_close", handle), obj({{"closed", false}}));
            // It goes on in the window, so there is no end to wait for.
            QElapsedTimer timer;
            timer.start();
            const QString again = agent.open(path);
            QVERIFY(!again.isEmpty());
            QVERIFY(timer.elapsed() < 1500);
            QCOMPARE(agent.tool("project_close", obj({{"project", again}})),
                     obj({{"closed", false}}));
        }
        // Longer than a host has for its own end.
        QTest::qWait(2300);
        QCOMPARE(doneAt(gui->command("project.info")), 1);
        QCOMPARE(codeOf(gui->command("project.close", obj({{"save", true}}))), QString());
        QTRY_COMPARE(sockets(), QStringList());
        if (!ends)
            QVERIFY(!agent.open(path).isEmpty());
    }

    // ---- Several at once

    void inOrder() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(path);
        std::vector<int> all;
        for (int i = 0; i < 30; ++i)
            all.push_back(agent.sendTool("draw_circle", obj({{"project", project},
                                                             {"on", "l1"},
                                                             {"centre", QJsonArray{i, 1}},
                                                             {"radius", 1}})));
        for (std::size_t i = 0; i < all.size(); ++i)
            QCOMPARE(doneAt(agent.valueOf(all[i])), std::int64_t(i + 1));
        // Another project does not wait for this one, and all have one answer.
        for (const int id : all)
            QCOMPARE(std::ranges::count_if(agent.got,
                                           [&](const QJsonObject& m) {
                                               return m.value(str("id")) == QJsonValue(id);
                                           }),
                     1);
        // Based on an old state.
        QCOMPARE(codeOf(agent.tool("undo", obj({{"project", project}, {"if_revision", 3}}))),
                 str("revision_conflict"));
        QCOMPARE(doneAt(agent.tool("undo", obj({{"project", project}, {"if_revision", 30}}))), 31);
        const QJsonObject dry = agent.tool(
            "delete_objects", obj({{"project", project}, {"objects", "all"}, {"dry_run", true}}));
        QCOMPARE(dry.value(str("deleted")).toArray().size(), 30);
        QCOMPARE(agent.tool("find_objects", every(project)).value(str("total")), QJsonValue(30));
        // The other controls are for programs, and the hint says where they are.
        const QJsonObject refused =
            agent.tool("undo", obj({{"project", project}, {"unchanged_since", 3}}));
        QCOMPARE(codeOf(refused), str("unknown_argument"));
        QVERIFY(refused.value(str("hint")).toString().contains(str("run_command")));
    }

    void idsOfRequests() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root(), HOBEL_SLOW_HOST);
        agent.begin();
        const QString project = agent.open(path);
        const QByteArray slow =
            QJsonDocument(obj({{"name", "run_command"},
                               {"arguments", obj({{"command", "test.slow"},
                                                  {"project", project},
                                                  {"args", obj({{"ms", 300}})}})}}))
                .toJson(QJsonDocument::Compact);
        const auto send = [&](const QByteArray& id) {
            agent.raw(R"({"jsonrpc":"2.0","method":"tools/call","id":)" + id + R"(,"params":)" +
                      slow + '}');
        };
        agent.got.clear();
        send("700");
        send("\"700\"");
        QVERIFY(agent.got.empty());
        send("700");
        QCOMPARE(agent.got.size(), 1u);
        QCOMPARE(errorOf(agent.got[0]), kInvalidRequest);
        QVERIFY(!agent.got[0].contains(str("id")));
        QTRY_COMPARE_WITH_TIMEOUT(agent.got.size(), 3u, kLong);
        QCOMPARE(agent.got[1].value(str("id")), QJsonValue(700));
        QCOMPARE(agent.got[2].value(str("id")), QJsonValue(str("700")));
        // Once answered, an id may come again.
        send("700");
        QTRY_COMPARE_WITH_TIMEOUT(agent.got.size(), 4u, kLong);
        QVERIFY(agent.got[3].contains(str("result")));
    }

    void mostRequests() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root(), HOBEL_SLOW_HOST);
        agent.begin();
        const QString project = agent.open(path);
        std::vector<int> all{agent.sendTool(
            "run_command",
            obj({{"command", "test.slow"}, {"project", project}, {"args", obj({{"ms", 60000}})}}))};
        for (int i = 1; i <= kMostRequests; ++i)
            all.push_back(agent.sendTool("project_info", obj({{"project", project}})));
        QCOMPARE(errorOf(agent.answer(all.back())), kInvalidRequest);
        QVERIFY(!agent.isAnswered(all[all.size() - 2]));
        // The slow one is taken back, and all others are answered.
        agent.cancel(all.front());
        QVERIFY(agent.valueOf(all[all.size() - 2]).contains(str("sheets")));
        QVERIFY(!agent.isAnswered(all.front()));
    }

    // ---- Taking back

    void cancelled() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root(), HOBEL_SLOW_HOST);
        agent.begin();
        const QString project = agent.open(path);
        const auto slow = [&](int ms) {
            return agent.sendTool(
                "run_command",
                obj({{"command", "test.slow"}, {"project", project}, {"args", obj({{"ms", ms}})}}),
                obj({{"progressToken", "p"}}));
        };
        const int running = slow(60000);
        const int waiting = slow(1);
        const int last = agent.sendTool("find_objects", every(project));
        QTRY_VERIFY(std::ranges::any_of(agent.got, [](const QJsonObject& m) {
            return m.value(str("method")) == QJsonValue(str("notifications/progress"));
        }));
        agent.cancel(waiting);
        agent.cancel(running);
        const std::size_t before = agent.got.size();
        // Neither of them drew its square.
        QCOMPARE(agent.valueOf(last).value(str("total")), QJsonValue(1));
        QCOMPARE(agent.got.size(), before + 1);
        QVERIFY(!agent.isAnswered(running) && !agent.isAnswered(waiting));
        QCOMPARE(doneAt(agent.valueOf(slow(1))), 1);

        // While it is opened. The next one gets it, and not as a guest.
        const std::size_t then = agent.got.size();
        const int opening = agent.sendTool("project_new", obj({{"path", "n.hbl"}}));
        agent.cancel(opening);
        QTest::qWait(300);
        QCOMPARE(agent.got.size(), then);
        const QJsonObject opened = agent.tool("project_new", obj({{"path", "n.hbl"}}));
        QVERIFY2(!opened.value(str("project")).toString().isEmpty() &&
                     !opened.contains(str("already_open")),
                 QJsonDocument(opened).toJson());
    }

    // The host has granted it, and the answer is no longer wanted.
    void cancelledClosing() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root());
        agent.begin();
        const QJsonObject handle = obj({{"project", agent.open(path)}});
        const int closing = agent.sendTool("project_close", handle);
        const int after = agent.sendTool("project_info", handle);
        agent.cancel(closing);
        // Either it was closed or not, but the call after it has an answer.
        QVERIFY(!agent.valueOf(after).isEmpty());
        QVERIFY(!agent.isAnswered(closing));
    }

    void progress() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root(), HOBEL_SLOW_HOST);
        agent.begin();
        const QString project = agent.open(path);
        const QJsonObject slow =
            obj({{"command", "test.slow"}, {"project", project}, {"args", obj({{"ms", 2500}})}});
        agent.got.clear();
        const int silent = agent.sendTool("run_command", slow);
        QCOMPARE(doneAt(agent.valueOf(silent)), 1);
        QCOMPARE(agent.got.size(), 1u);
        for (const QJsonValue& token : {QJsonValue(str("t")), QJsonValue(12)}) {
            agent.got.clear();
            const int id = agent.sendTool("run_command", slow, obj({{"progressToken", token}}));
            QVERIFY(doneAt(agent.valueOf(id)) > 1);
            QVERIFY2(agent.got.size() > 2 && agent.got.size() < 30,
                     QByteArray::number(agent.got.size()));
            QVERIFY(agent.got.back().contains(str("result"))); // nothing after it
            double last = 0;
            for (std::size_t i = 0; i + 1 < agent.got.size(); ++i) {
                const QJsonValue params = agent.got[i].value(str("params"));
                QCOMPARE(params[str("progressToken")], token);
                QVERIFY(params[str("progress")].toDouble() > last);
                last = params[str("progress")].toDouble();
                QVERIFY(last <= 1);
                QCOMPARE(params[str("message")], QJsonValue(str("Drilling")));
            }
        }
    }

    // Nobody knows how much is left, but the number still has to grow.
    void progressWithoutEnd() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root(), HOBEL_SLOW_HOST);
        agent.begin();
        const QString project = agent.open(path);
        agent.got.clear();
        const int id = agent.sendTool("run_command",
                                      obj({{"command", "test.slow"},
                                           {"project", project},
                                           {"args", obj({{"ms", 4500}, {"endless", true}})}}),
                                      obj({{"progressToken", "t"}}));
        QVERIFY2(doneAt(agent.valueOf(id)) == 1, QJsonDocument(agent.valueOf(id)).toJson());
        QVERIFY2(agent.got.size() > 2, QByteArray::number(agent.got.size()));
        double last = 0;
        for (std::size_t i = 0; i + 1 < agent.got.size(); ++i) {
            const QJsonValue params = agent.got[i].value(str("params"));
            QVERIFY(params[str("progress")].toDouble() > last);
            last = params[str("progress")].toDouble();
            QVERIFY(last < 1);
            QVERIFY(params[str("total")].isUndefined());
        }
    }

    // ---- Long results

    void longLists() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(path);
        const auto ids = [&](const char* list, int offset, int limit = 0) {
            QJsonObject page = obj({{"project", project}, {"list", list}, {"offset", offset}});
            if (limit > 0)
                page.insert(str("limit"), limit);
            return agent.tool("get_changed_ids", page);
        };
        // Nothing was changed yet.
        QCOMPARE(codeOf(ids("created", 0)), str("nothing_changed"));
        const QJsonObject made = agent.command("transform.array", project,
                                               obj({{"objects", "v1"},
                                                    {"kind", "grid"},
                                                    {"columns", 60},
                                                    {"rows", 50},
                                                    {"spacing", QJsonArray{3, 1.5}}}));
        QCOMPARE(doneAt(made), 1);
        QCOMPARE(made.value(str("created")).toArray().size(), kShortList);
        QCOMPARE(made.value(str("truncated")), QJsonValue(true));
        QCOMPARE(made.value(str("counts"))[str("created")], QJsonValue(2999));
        QStringList all;
        while (all.size() < 2999) {
            const QJsonObject page = ids("created", int(all.size()), 1024);
            QCOMPARE(page.value(str("total")), QJsonValue(2999));
            QVERIFY(!textsOf(page.value(str("ids"))).isEmpty());
            all += textsOf(page.value(str("ids")));
        }
        QCOMPARE(QSet<QString>(all.begin(), all.end()).size(), 2999);
        QCOMPARE(textsOf(made.value(str("created"))), all.first(kShortList));
        QCOMPARE(ids("deleted", 0).value(str("total")), QJsonValue(0));

        // Short unless asked for more, also as a step.
        const QJsonObject found = agent.tool("find_objects", every(project));
        QCOMPARE(found.value(str("total")), QJsonValue(3000));
        QCOMPARE(found.value(str("ids")).toArray().size(), kShortList);
        // It must not say that nothing was created.
        QCOMPARE(codeOf(ids("created", 0)), str("result_expired"));
        QJsonObject more = every(project);
        more.insert(str("limit"), 200);
        QCOMPARE(agent.tool("list_objects", more).value(str("objects")).toArray().size(), 200);
        QCOMPARE(agent.command("query.find", project, obj({{"objects", "all"}}))
                     .value(str("ids"))
                     .toArray()
                     .size(),
                 kShortList);
        const QJsonObject look = step("query.find", obj({{"objects", "all"}}));
        const QJsonObject delay = step("query.find", obj({{"objects", "all"}, {"limit", 70}}));
        const QJsonObject both = agent.tool(
            "run_batch", obj({{"project", project}, {"steps", QJsonArray{look, delay}}}));
        QCOMPARE(both.value(str("results"))[0][str("ids")].toArray().size(), kShortList);
        QCOMPARE(both.value(str("results"))[1][str("ids")].toArray().size(), 70);
        QVERIFY(!both.contains(str("truncated")));
        QVERIFY(!both.value(str("results"))[1].toObject().contains(str("ids_total")));

        // What a step made is cut too, but the next step gets all of it.
        const QJsonObject copy = step("transform.array", obj({{"objects", "v1"},
                                                              {"kind", "grid"},
                                                              {"columns", 90},
                                                              {"rows", 1},
                                                              {"spacing", QJsonArray{3, 1.5}}}));
        const QJsonObject remove = step("arrange.delete", obj({{"objects", "$0.ids"}}));
        const QJsonObject done = agent.tool(
            "run_batch", obj({{"project", project}, {"steps", QJsonArray{copy, remove, look}}}));
        const QJsonValue copied = done.value(str("results"))[0];
        QCOMPARE(copied[str("ids")].toArray().size(), kShortList);
        QCOMPARE(copied[str("ids_total")], QJsonValue(89));
        QCOMPARE(done.value(str("results"))[2][str("total")], QJsonValue(3000));
    }

    // What the host can answer, also what takes too long to make here.
    void listsOfSteps() {
        const doc::Command& batch = *commands().find(str("project.batch"));
        const auto many = [](int count) {
            QJsonArray ids;
            for (int i = 0; i < count; ++i)
                ids.append(str("v%1").arg(i));
            return ids;
        };
        const QJsonArray steps{
            obj({{"ids", many(50)}, {"vanished", many(51)}}),
            // Cut by the host, and still too long.
            obj({{"ids", many(300)}, {"ids_total", 800000}, {"gone", many(2)}}),
            // Cut by the host to less than that.
            obj({{"ids", many(3)}, {"ids_total", 700000}}),
            obj({{"ids", many(1024)}, {"total", 5000}}),
            obj({{"objects", many(200)}, {"total", 200}}),
            obj({}),
            obj({{"id", "v1"}, {"removed", 4}}),
        };
        const QJsonObject reply = obj({{"revision", 7},
                                       {"value", obj({{"results", steps}})},
                                       {"created", many(2)},
                                       {"changed", many(0)},
                                       {"deleted", many(0)}});
        QJsonArray calls;
        for (const char* name : {"path.offset", "path.remove-doubled", "path.join", "query.find",
                                 "query.list", "path.close", "arrange.delete"})
            calls.append(step(name, {}));
        const QJsonObject args = obj({{"steps", calls}});
        const QJsonObject result = commandResult(commands(), batch, args, reply);
        const QJsonArray cut = result.value(str("results")).toArray();
        QCOMPARE(cut.size(), steps.size());
        QCOMPARE(cut[0].toObject(),
                 obj({{"ids", many(50)}, {"vanished", many(50)}, {"vanished_total", 51}}));
        QCOMPARE(cut[1].toObject(),
                 obj({{"ids", many(50)}, {"ids_total", 800000}, {"gone", many(2)}}));
        for (int same = 2; same < steps.size(); ++same)
            QCOMPARE(cut[same], steps[same]);
        QCOMPARE(result.value(str("revision")), QJsonValue(7));

        // An import has a "total" as well, but no limit. The layers of a copied sheet are cut too.
        const QJsonObject changes = commandResult(
            commands(), batch,
            obj({{"steps", QJsonArray{step("project.import", {}), step("sheet.duplicate", {})}}}),
            obj({{"value", obj({{"results", QJsonArray{obj({{"ids", many(1024)}, {"total", 5000}}),
                                                       obj({{"layers", many(60)}})}}})}}));
        QCOMPARE(changes.value(str("results"))[0].toObject(),
                 obj({{"ids", many(50)}, {"total", 5000}}));
        QCOMPARE(changes.value(str("results"))[1].toObject(),
                 obj({{"layers", many(50)}, {"layers_total", 60}}));

        // Other commands may call something else "results".
        const doc::Command& undo = *commands().find(str("project.undo"));
        QCOMPARE(commandResult(commands(), undo, {}, reply).value(str("results")),
                 QJsonValue(steps));
    }

    // Whatever a command that changes something calls its lists of ids: they are cut in a step as
    // they are alone, and what tells of it is declared.
    void listsOfAllChanges() {
        QJsonArray many;
        for (int i = 0; i < 60; ++i)
            many.append(str("v%1").arg(i));
        const doc::Command& batch = *commands().find(str("project.batch"));
        int lists = 0;
        for (const doc::Command* command : commands().all()) {
            if (command->effect != doc::Command::Effect::Modifies)
                continue;
            QJsonObject given;
            bool isPage = false;
            for (const doc::Field& field : command->results) {
                if (field.type == doc::ValueType::Id && field.list)
                    given.insert(field.name, many);
                if (field.name == u"total") {
                    given.insert(field.name, 60);
                    isPage = true;
                }
            }
            const QJsonObject alone =
                commandResult(commands(), *command, {}, obj({{"value", given}}));
            QVERIFY2(!alone.contains(str("truncated")), qPrintable(command->name));
            const std::vector<doc::Field> declared = command->allResults();
            QJsonObject own = given;
            for (const QString& list : given.keys()) {
                if (!given[list].isArray())
                    continue;
                ++lists;
                QCOMPARE(alone[list].toArray().size(), kShortList);
                own[list] = alone[list];
                const QString total = doc::totalOf(list);
                QCOMPARE(alone.contains(total), !isPage);
                if (isPage)
                    continue;
                own[total] = 60;
                QCOMPARE(alone[total], QJsonValue(60));
                QVERIFY2(std::ranges::find(declared, total, &doc::Field::name) != declared.end(),
                         qPrintable(command->name + u' ' + total));
            }
            // Between two steps that only read, to see that each goes by its own command.
            const QJsonObject page = obj({{"ids", many}, {"total", 60}});
            const QJsonObject steps = commandResult(
                commands(), batch,
                obj({{"steps", QJsonArray{step("query.find", {}),
                                          step(command->name.toLatin1().constData(), {}),
                                          step("query.find", {})}}}),
                obj({{"value", obj({{"results", QJsonArray{page, given, page}}})}}));
            QCOMPARE(steps[str("results")], QJsonValue(QJsonArray{page, own, page}));
        }
        QVERIFY(lists > 10);
    }

    void layersOfCopiedSheet() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(path);
        QJsonArray layers;
        for (int i = 0; i < 59; ++i)
            layers.append(step("layer.add", obj({{"sheet", "s1"}, {"name", str("L%1").arg(i)}})));
        QVERIFY(!agent.tool("run_batch", obj({{"project", project}, {"steps", layers}}))
                     .contains(str("code")));
        const QJsonObject args = obj({{"id", "s1"}});
        const QJsonObject both = obj(
            {{"project", project},
             {"steps",
              QJsonArray{step("sheet.duplicate", args),
                         step("layer.rename", obj({{"id", "$0.layers.59"}, {"name", "Topmost"}})),
                         step("query.find", obj({{"objects", "all"}}))}}});
        QJsonObject dry = both;
        dry.insert(str("dry_run"), true);
        for (const QJsonObject& call : {dry, both}) {
            const QJsonObject done = agent.tool("run_batch", call);
            QVERIFY2(done.contains(str("results")), QJsonDocument(done).toJson());
            const QJsonValue copied = done.value(str("results"))[0];
            QCOMPARE(copied[str("layers")].toArray().size(), kShortList);
            QCOMPARE(copied[str("layers_total")], QJsonValue(60));
            QCOMPARE(done.value(str("results"))[2][str("total")], QJsonValue(2));
            // Here the lists of all changes are too long as well.
            QCOMPARE(done.value(str("truncated")), QJsonValue(true));
            QCOMPARE(done.value(str("counts"))[str("created")], QJsonValue(62));
        }
        const QJsonObject alone = agent.command("sheet.duplicate", project, args);
        QCOMPARE(alone.value(str("layers")).toArray().size(), kShortList);
        QCOMPARE(alone.value(str("layers_total")), QJsonValue(60));
    }

    // An import has no limit that the agent could have asked for.
    void importAsAStep() {
        QByteArray svg = R"(<svg xmlns="http://www.w3.org/2000/svg" width="300mm" height="300mm")"
                         R"( viewBox="0 0 300 300">)";
        for (int i = 0; i < 200; ++i)
            svg += "<path fill='none' stroke='black' d='M" + QByteArray::number(i) + " 1 V9'/>";
        const QString path = makeProject("w/job.hbl");
        QVERIFY(write(file("w/a.svg"), svg + "</svg>"));
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(path);
        const QJsonObject args = obj({{"sheet", "s1"}, {"file", file("w/a.svg")}});
        const QJsonObject alone = agent.command("project.import", project, args);
        QCOMPARE(alone.value(str("total")), QJsonValue(200));
        QCOMPARE(alone.value(str("ids")).toArray().size(), kShortList);
        const QJsonValue inBatch =
            agent
                .tool("run_batch", obj({{"project", project},
                                        {"steps", QJsonArray{step("project.import", args)}}}))
                .value(str("results"))[0];
        QCOMPARE(inBatch[str("total")], QJsonValue(200));
        QCOMPARE(inBatch[str("ids")].toArray().size(), kShortList);
    }

    // "truncated" sends the agent to get_changed_ids, which has to have something for it then.
    void onlyAStepIsCut() {
        const QString path = makeProject("w/job.hbl");
        Agent agent(root());
        agent.begin();
        const QString project = agent.open(path);
        const QJsonObject copy = step("transform.array", obj({{"objects", "v1"},
                                                              {"kind", "grid"},
                                                              {"columns", 90},
                                                              {"rows", 1},
                                                              {"spacing", QJsonArray{3, 1.5}}}));
        const QJsonObject remove = step("arrange.delete", obj({{"objects", "$0.ids"}}));
        const QJsonObject done = agent.tool(
            "run_batch", obj({{"project", project}, {"steps", QJsonArray{copy, remove}}}));
        QCOMPARE(done.value(str("results"))[0][str("ids_total")], QJsonValue(89));
        QCOMPARE(done.value(str("results"))[1][str("removed")], QJsonValue(89));
        bool isMore = false;
        for (const char* list : {"created", "changed", "deleted"}) {
            const QJsonObject page =
                agent.tool("get_changed_ids", obj({{"project", project}, {"list", list}}));
            isMore =
                isMore || page.value(str("total")).toInt() > done.value(str(list)).toArray().size();
        }
        QCOMPARE(done.value(str("truncated")).toBool(), isMore);
    }

    // ---- Hosts that end or hang

    void hostGivesUp_data() {
        QTest::addColumn<int>("signal");
        QTest::addColumn<QString>("code");
        QTest::newRow("silent") << SIGSTOP << str("host_silent");
        QTest::newRow("gone") << SIGKILL << str("host_lost");
    }
    void hostGivesUp() {
        QFETCH(int, signal);
        const QString path = makeProject("w/job.hbl");
        const auto gui = window(path, HOBEL_SLOW_HOST);
        QVERIFY(gui);
        cli::CallTimes times;
        times.ping = std::chrono::milliseconds(100);
        times.silent = std::chrono::milliseconds(1000);
        Agent agent(root(), HOBEL_PROGRAM, times);
        agent.begin();
        const QString project = agent.open(path);
        const int running = agent.sendTool(
            "run_command",
            obj({{"command", "test.slow"}, {"project", project}, {"args", obj({{"ms", 60000}})}}));
        const int waiting = agent.sendTool("project_info", obj({{"project", project}}));
        QVERIFY(gui->next("activity.started"));
        // While it works, it is not silent.
        QTest::qWait(1500);
        QVERIFY(!agent.isAnswered(running));
        const auto pid = static_cast<pid_t>(gui->process->processId());
        QCOMPARE(::kill(pid, signal), 0);
        const QJsonObject refused = agent.valueOf(running);
        const QJsonObject other = agent.valueOf(waiting);
        ::kill(pid, SIGKILL);
        QTEST(codeOf(refused), "code");
        QTEST(codeOf(other), "code");
        QVERIFY(!refused.value(str("hint")).toString().isEmpty());
        QCOMPARE(codeOf(agent.tool("project_info", obj({{"project", project}}))),
                 str("unknown_project"));
        // And from the file again.
        QVERIFY(gui->process->waitForFinished() || gui->process->state() == QProcess::NotRunning);
        QVERIFY(!agent.open(path).isEmpty());
    }

    // One that this server has started must not stay behind, or nobody could open the file.
    void hungHostOfItsOwn() {
        const QString path = makeProject("w/job.hbl");
        cli::CallTimes times;
        times.ping = std::chrono::milliseconds(100);
        times.silent = std::chrono::milliseconds(500);
        times.exit = std::chrono::milliseconds(300);
        Agent agent(root(), HOBEL_PROGRAM, times);
        agent.begin();
        const QString project = agent.open(path);
        QCOMPARE(sockets().size(), 1);
        QFile record(file("run/hobelcam/") + sockets().front());
        QVERIFY(record.open(QIODevice::ReadOnly));
        const auto pid = static_cast<pid_t>(
            QJsonDocument::fromJson(record.readAll()).object().value(str("pid")).toInteger());
        QVERIFY(pid > 1);
        QCOMPARE(::kill(pid, SIGSTOP), 0);
        QCOMPARE(codeOf(agent.tool("project_info", obj({{"project", project}}))),
                 str("host_silent"));
        const bool isGone = QTest::qWaitFor([&] { return ::kill(pid, 0) != 0; }, 5000);
        if (!isGone)
            ::kill(pid, SIGKILL);
        QVERIFY(isGone);
        QVERIFY(!agent.open(path).isEmpty());
    }

    // While the file of a new project is not written yet, only its host knows of it.
    void newWhereOneIsOpen() {
        makeProject("w/job.hbl"); // for the directory
        const QJsonObject path = obj({{"path", "new.hbl"}});
        Agent first(root());
        first.begin();
        const QJsonObject made = first.tool("project_new", path);
        const QJsonObject handle = obj({{"project", made.value(str("project"))}});
        QVERIFY(!made.value(str("project")).toString().isEmpty());
        Agent second(root());
        second.begin();
        // Every one that failed is let go, so they never add up to the limit.
        for (int i = 0; i <= kMostProjects; ++i)
            QCOMPARE(codeOf(second.tool("project_new", path)), str("already_exists"));
        QCOMPARE(first.tool("project_info", handle).value(str("name")), QJsonValue(str("new")));
    }

    // The host is there and answers, but the file is not a project.
    void openingFails() {
        const QString path = makeProject("w/job.hbl");
        const QString bad = QFileInfo(path).path() + str("/bad.hbl");
        QFile file(bad);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("not a project") > 0);
        file.close();
        Agent agent(root());
        agent.begin();
        const QString code = codeOf(agent.tool("project_open", obj({{"path", bad}})));
        QVERIFY(!code.isEmpty());
        // Its host ends, and a try leaves nothing that counts.
        QTRY_COMPARE_WITH_TIMEOUT(sockets(), QStringList(), kLong);
        QCOMPARE(codeOf(agent.tool("project_open", obj({{"path", bad}}))), code);
        QVERIFY(!agent.open(path).isEmpty());
    }

    void endsItsHosts() {
        const QString path = makeProject("w/job.hbl");
        {
            Agent agent(root());
            agent.begin();
            const QString project = agent.open(path);
            QVERIFY(!agent.open(str("n.hbl"), "project_new").isEmpty());
            QCOMPARE(sockets().size(), 2);
            // Of all this no word any more.
            agent.sendTool("project_info", obj({{"project", project}}));
            agent.sendTool("project_new", obj({{"path", "m.hbl"}}));
            agent.got.clear();
            agent.server().end();
            agent.send("ping");
            QTRY_COMPARE_WITH_TIMEOUT(agent.ended, 1, kLong);
            QVERIFY(agent.got.empty());
            QCOMPARE(sockets(), QStringList());
        }
    }

    // ---- The program

    void program() {
        QProcess process;
        process.start(str(HOBEL_PROGRAM), {str("mcp"), str("--root"), file("w")});
        const auto write = [&](int id, const char* method, const QJsonObject& params) {
            process.write(
                QJsonDocument(
                    obj({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}))
                    .toJson(QJsonDocument::Compact) +
                '\n');
        };
        const auto read = [&] {
            const bool hasLine = QTest::qWaitFor([&] { return process.canReadLine(); }, kLong);
            return hasLine ? QJsonDocument::fromJson(process.readLine()).object() : QJsonObject();
        };
        write(1, "initialize", obj({{"protocolVersion", "2025-11-25"}}));
        QCOMPARE(read().value(str("id")), QJsonValue(1));
        const auto tool = [&](int id, const char* name, const QJsonObject& arguments) {
            write(id, "tools/call", obj({{"name", name}, {"arguments", arguments}}));
            const QJsonObject got = read();
            return got.value(str("id")) == QJsonValue(id)
                       ? got.value(str("result"))[str("structuredContent")].toObject()
                       : QJsonObject();
        };
        const QString project =
            tool(2, "project_new", obj({{"path", QString::fromUtf8("\u0160onas.hbl")}}))
                .value(str("project"))
                .toString();
        QCOMPARE(doneAt(tool(3, "draw_rectangle",
                             obj({{"project", project},
                                  {"on", "l1"},
                                  {"corner", QJsonArray{10.5, 10}},
                                  {"size", QJsonArray{20, 10}}}))),
                 1);
        QVERIFY(tool(4, "project_save", obj({{"project", project}})).contains(str("path")));
        QVERIFY(QFileInfo::exists(file("w/\u0160onas.hbl")));
        // Not a line, but the end.
        process.closeWriteChannel();
        QVERIFY(process.state() == QProcess::NotRunning || process.waitForFinished(kLong));
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(process.readAllStandardOutput(), QByteArray());
        QCOMPARE(process.readAllStandardError(), QByteArray());
        QCOMPARE(sockets(), QStringList());
    }

    // The program that started the host is gone, and the window goes on in it.
    void programAndAWindow_data() {
        QTest::addColumn<int>("signal");
        QTest::newRow("the input ends") << 0;
        QTest::newRow("killed") << SIGKILL;
        QTest::newRow("interrupted") << SIGINT; // with all that belong to its terminal
        // It learns of the window only when it is to end already, or never.
        QTest::newRow("at the same moment") << SIGSTOP;
    }
    void programAndAWindow() {
        QFETCH(int, signal);
        const QString path = makeProject("w/job.hbl");
        QProcess process;
        process.setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession);
        process.start(str(HOBEL_PROGRAM), {str("mcp"), str("--root"), file("w")});
        const auto ask = [&](const QJsonObject& request) {
            process.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
            return QTest::qWaitFor([&] { return process.canReadLine(); }, kLong)
                       ? process.readLine()
                       : QByteArray();
        };
        QVERIFY(!ask(obj({{"jsonrpc", "2.0"},
                          {"id", 1},
                          {"method", "initialize"},
                          {"params", obj({{"protocolVersion", "2025-11-25"}})}}))
                     .isEmpty());
        const QByteArray opened = ask(
            obj({{"jsonrpc", "2.0"},
                 {"id", 2},
                 {"method", "tools/call"},
                 {"params",
                  obj({{"name", "project_open"}, {"arguments", obj({{"path", "job.hbl"}})}})}}));
        QVERIFY2(opened.contains("\"isError\":false"), opened.constData());
        const auto pid = static_cast<pid_t>(process.processId());
        if (signal == SIGSTOP)
            QCOMPARE(::kill(pid, SIGSTOP), 0);
        const auto gui = window(path);
        QVERIFY(gui);
        QCOMPARE(doneAt(gui->command("layer.add", obj({{"sheet", "s1"}, {"name", "New"}}))), 1);
        if (signal == SIGSTOP || signal == 0)
            process.closeWriteChannel();
        if (signal != 0)
            QCOMPARE(::kill(signal == SIGINT ? -pid : pid, signal == SIGSTOP ? SIGCONT : signal),
                     0);
        QVERIFY(process.state() == QProcess::NotRunning || process.waitForFinished(kLong));
        QCOMPARE(process.readAllStandardError(), QByteArray());
        QTest::qWait(300);
        QCOMPARE(doneAt(gui->command("project.info")), 1);
        QCOMPARE(codeOf(gui->command("project.close", obj({{"save", true}}))), QString());
        QTRY_COMPARE(sockets(), QStringList());
    }

    // The client is gone, but its end of the input is still open somewhere.
    void noOneReads() {
        QProcess process;
        process.start(str("sh"),
                      {str("-c"), str("{ \"$0\" mcp --root \"$1\"; echo $? > \"$2\"; } | true"),
                       str(HOBEL_PROGRAM), file("w"), file("exit")});
        QVERIFY(process.waitForStarted());
        for (int i = 0; i < 100 && process.state() != QProcess::NotRunning; ++i) {
            process.write("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}\n");
            QTest::qWait(100);
        }
        QCOMPARE(process.state(), QProcess::NotRunning);
        QVERIFY(content(file("exit")).toInt() < 128); // no signal
        QVERIFY(!content(file("exit")).isEmpty());
    }

    void startedWrong_data() {
        QTest::addColumn<QStringList>("typed");
        QTest::addColumn<int>("exit");
        QTest::newRow("no directory") << QStringList() << 2;
        QTest::newRow("no value") << QStringList{str("--root")} << 2;
        QTest::newRow("no such directory") << QStringList{str("--root"), str("/no/such")} << 2;
        QTest::newRow("no such option") << QStringList{str("--rot"), str("/")} << 2;
        QTest::newRow("help") << QStringList{str("--help")} << 0;
    }
    void startedWrong() {
        QFETCH(QStringList, typed);
        QProcess process;
        process.start(str(HOBEL_PROGRAM), QStringList{str("mcp")} + typed);
        QVERIFY(process.waitForFinished(kLong));
        QTEST(process.exitCode(), "exit");
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        // Never on stdout, where a client would take it for a message.
        const bool isHelp = process.exitCode() == 0;
        QCOMPARE(process.readAllStandardOutput().isEmpty(), !isHelp);
        QCOMPARE(process.readAllStandardError().isEmpty(), isHelp);
    }

private:
    static QJsonArray clientIds(const QJsonObject& refused) {
        QJsonArray ids;
        for (const QJsonValue& client : refused.value(str("clients")).toArray())
            ids.append(client[str("client")]);
        return ids;
    }

    // Something of the right type that also makes some sense.
    static QJsonValue fits(const doc::Field& field) {
        using doc::ValueType;
        const QJsonValue one = [&]() -> QJsonValue {
            switch (field.type) {
            case ValueType::Boolean:
                return true;
            case ValueType::Integer:
                return 3;
            case ValueType::Number:
                return 2.5;
            case ValueType::Text:
                return str("words");
            case ValueType::Choice:
                return field.choices.last();
            case ValueType::Point:
                return QJsonArray{30, 20};
            case ValueType::Size:
                return QJsonArray{30, 20};
            case ValueType::Colour:
                return str("#102030");
            case ValueType::Id:
                return field.name.contains(u"sheet") ? str("s1") : str("l1");
            case ValueType::Selector:
                return str("v1");
            default:
                return str("w/x");
            }
        }();
        if (!field.list)
            return one;
        QJsonArray items;
        for (int i = 0; i < std::max(3, int(field.leastItems)); ++i)
            items.append(field.type == ValueType::Point ? QJsonValue(QJsonArray{10 * i, i * i})
                                                        : one);
        return items;
    }
};

HOBEL_TEST_MAIN(McpTest)
#include "tst_mcp.moc"
