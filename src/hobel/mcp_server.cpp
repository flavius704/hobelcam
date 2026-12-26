// SPDX-License-Identifier: EUPL-1.2
#include "hobel/mcp_server.h"

#include "proto/project_path.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <utility>

namespace hobel::mcp {
namespace {

using doc::Command;
using doc::Error;
using proto::RpcError;

// The first has every request say what it is, the second begins with "initialize".
constexpr const char* kModern = "2026-07-28";
constexpr const char* kLegacy = "2025-11-25";

constexpr std::size_t kClosedKept = 64;
constexpr int kToolsKept = 300000;     // ms that a client may keep the list, which never changes
constexpr qint64 kProgressEvery = 100; // ms
constexpr qint64 kSameProgressEvery = 1000;

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

QString metaName(const char* name) {
    return text("io.modelcontextprotocol/") + text(name);
}

QString keyOf(const QJsonValue& id) {
    return id.isString() ? u't' + id.toString() : u'n' + QString::number(id.toInteger());
}

QJsonObject serverInfo() {
    return {{text("name"), text("hobelcam")},
            {text("title"), text("HobelCAM")},
            {text("version"), QStringLiteral(HOBEL_VERSION)}};
}

QJsonObject capabilities() {
    return {{text("tools"), QJsonObject()}};
}

// What clients may keep, and for whom.
void allowKeeping(QJsonObject& result) {
    result.insert(text("ttlMs"), kToolsKept);
    result.insert(text("cacheScope"), text("public"));
}

// Models read the text, programs the object.
QJsonObject toolResult(QJsonObject value, bool isError) {
    // Of view.render. Models see a picture only if it comes as one.
    const QString image = value.take(u"image").toString();
    const QJsonObject block{
        {text("type"), text("text")},
        {text("text"), QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact))}};
    QJsonArray content{block};
    if (!image.isEmpty())
        content.append(QJsonObject{{text("type"), text("image")},
                                   {text("data"), image},
                                   {text("mimeType"), text("image/png")}});
    return {
        {text("content"), content}, {text("structuredContent"), value}, {text("isError"), isError}};
}

bool isControl(const QString& name) {
    return std::ranges::any_of(doc::controlFields(),
                               [&](const doc::Field& field) { return field.name == name; });
}

} // namespace

Server::Server(const doc::Registry& commands, Setup setup, Send send)
    : m_commands(commands), m_setup(std::move(setup)), m_send(std::move(send)), m_tools(commands) {}

// ---- Messages

void Server::take(const QByteArray& line) {
    if (m_isEnding)
        return;
    const auto read = readLine(line);
    if (const auto* bad = std::get_if<BadLine>(&read))
        m_send(errorLine(bad->id, bad->number, bad->problem));
    else if (const auto* message = std::get_if<Message>(&read))
        message->id ? request(*message) : notification(*message);
}

void Server::tooLong() {
    m_send(errorLine({}, kInvalidRequest, text("A message may have at most 8 MiB.")));
}

void Server::request(const Message& message) {
    const QJsonValue id = *message.id;
    const auto bad = [&](int number, const QString& problem, const QJsonObject& data = {}) {
        m_send(errorLine(id, number, problem, data));
    };
    const Key key = keyOf(id);
    // With the id, the client would take this for the answer to the first one.
    if (m_requests.contains(key))
        return m_send(errorLine({}, kInvalidRequest,
                                text("A request with the same id is still being worked on.")));
    if (m_requests.size() >= std::size_t(kMostRequests))
        return bad(kInvalidRequest, text("Too many requests at once."));
    if (message.method == u"initialize")
        return initialize(message);

    const QJsonObject meta = message.params.value(u"_meta").toObject();
    const QJsonValue version = meta.value(metaName("protocolVersion"));
    Request request;
    request.id = id;
    request.isModern = !version.isUndefined();
    if (request.isModern) {
        if (!version.isString())
            return bad(kInvalidParams, text("The protocol version in _meta is a text."));
        // A client that knows neither can still go on with "initialize".
        if (version.toString() != text(kModern))
            return bad(kUnsupportedVersion, text("Unsupported protocol version"),
                       {{text("supported"), QJsonArray{text(kModern), text(kLegacy)}},
                        {text("requested"), version}});
        if (!meta.value(metaName("clientCapabilities")).isObject())
            return bad(kInvalidParams,
                       text("_meta must have ") + metaName("clientCapabilities") + u'.');
    } else if (message.method == u"ping") {
        return m_send(resultLine(id, {})); // allowed even before "initialize"
    } else if (!m_isLegacy) {
        return bad(kInvalidParams, text("_meta must have ") + metaName("protocolVersion") +
                                       text(", or \"initialize\" must come first."));
    }
    const QJsonValue token = meta.value(u"progressToken");
    if (token.isString() || token.isDouble())
        request.progressToken = token;
    m_requests.emplace(key, request);

    if (message.method == u"tools/call") {
        callTool(key, message.params);
    } else if (message.method == u"tools/list") {
        if (message.params.contains(u"cursor"))
            return failRequest(key, kInvalidParams, text("The list has one page only."));
        QJsonArray tools;
        for (const Tool& tool : m_tools.all())
            tools.append(tool.description());
        QJsonObject result{{text("tools"), tools}};
        if (request.isModern)
            allowKeeping(result);
        complete(key, result);
    } else if (message.method == u"server/discover" && request.isModern) {
        complete(key, discovered());
    } else {
        failRequest(key, kMethodNotFound, text("Method not found: ") + message.method);
    }
}

void Server::notification(const Message& message) {
    // Others need nothing from this side, and there is no answer to a wrong one.
    if (message.method != u"notifications/cancelled")
        return;
    const QJsonValue id = message.params.value(u"requestId");
    const auto found = m_requests.find(keyOf(id));
    if ((!id.isString() && !id.isDouble()) || found == m_requests.end())
        return;
    const Request request = found->second;
    m_requests.erase(found);
    const auto handle = m_projects.find(request.project);
    if (handle == m_projects.end())
        return;
    if (request.call != 0)
        handle->second.project->cancel(request.call);
    else // the agent has no handle to close it with
        handle->second.project->leave(
            proto::rpcError(text("cancelled"), text("Opening was cancelled.")));
}

void Server::initialize(const Message& message) {
    if (!message.params.value(u"protocolVersion").isString())
        return m_send(errorLine(message.id, kInvalidParams, text("protocolVersion is missing.")));
    m_isLegacy = true;
    // Whatever version was asked for. The client hangs up if it cannot do with this one.
    m_send(
        resultLine(*message.id, {{text("protocolVersion"), text(kLegacy)},
                                 {text("capabilities"), capabilities()},
                                 {text("serverInfo"), serverInfo()},
                                 {text("instructions"), instructions(m_setup.roots.folders())}}));
}

QJsonObject Server::discovered() const {
    // Only versions to put into _meta.
    QJsonObject result{{text("supportedVersions"), QJsonArray{text(kModern)}},
                       {text("capabilities"), capabilities()},
                       {text("instructions"), instructions(m_setup.roots.folders())}};
    allowKeeping(result);
    return result;
}

// ---- Tools

void Server::callTool(const Key& key, const QJsonObject& params) {
    const QJsonValue name = params.value(u"name");
    const QJsonValue arguments = params.value(u"arguments");
    if (!name.isString())
        return failRequest(key, kInvalidParams, text("The name of the tool is missing."));
    if (!arguments.isUndefined() && !arguments.isObject())
        return failRequest(key, kInvalidParams, text("\"arguments\" is an object."));
    const Tool* tool = m_tools.find(name.toString());
    if (!tool)
        return failRequest(key, kInvalidParams, text("Unknown tool: ") + name.toString());

    QJsonObject given = arguments.toObject();
    const auto checked = doc::checkArguments(tool->face, given);
    if (!checked) {
        Error error = checked.error();
        if (tool->command && tool->command->effect == Command::Effect::Modifies &&
            error.code == u"unknown_argument" && isControl(error.argument))
            error.hint = text("run_command with \"%1\" takes it.").arg(tool->command->name);
        return refuse(key, error);
    }
    const QJsonObject whole = checked.value().json();
    switch (tool->kind) {
    case Tool::Kind::DescribeCommands: {
        const auto described = describeCommands(m_commands, whole.value(u"commands").toArray());
        return described ? succeed(key, described.value()) : refuse(key, described.error());
    }
    case Tool::Kind::RunCommand:
        return runCommand(key, whole);
    case Tool::Kind::ChangedIds: {
        QJsonObject page = whole;
        const QString handle = page.take(u"project").toString();
        if (Project* project = projectOf(key, handle)) {
            const auto call = project->changedIds(page, [this, key](const Project::Outcome& got) {
                if (const auto* error = std::get_if<RpcError>(&got))
                    refuse(key, *error);
                else
                    succeed(key, std::get<QJsonObject>(got));
            });
            if (const auto request = m_requests.find(key); request != m_requests.end())
                request->second.call = call;
        }
        return;
    }
    case Tool::Kind::Command:
        const bool opens = tool->command->scope == Command::Scope::Program;
        const QString target = given.take(opens ? u"path" : u"project").toString();
        return run(key, *tool->command, target, given);
    }
}

void Server::runCommand(const Key& key, const QJsonObject& given) {
    const auto found = m_commands.lookUp(given.value(u"command").toString());
    if (!found) {
        Error error = found.error();
        error.argument = text("command");
        return refuse(key, error);
    }
    const Command& command = *found.value();
    const bool opens = command.scope == Command::Scope::Program;
    const QString needed = opens ? text("path") : text("project");
    const QString other = opens ? text("project") : text("path");
    if (!given.contains(needed))
        return refuse(key, Error{text("missing_argument"),
                                 text("%1 needs \"%2\".").arg(command.name, needed),
                                 {},
                                 needed});
    if (given.contains(other))
        return refuse(key,
                      Error{text("unknown_argument"),
                            text("%1 takes no \"%2\" beside \"args\".").arg(command.name, other),
                            text("Arguments of the command go into \"args\"."), other});
    run(key, command, given.value(needed).toString(), given.value(u"args").toObject());
}

// Everything that reaches a project goes through here. `target` is a handle, or the path of the
// project for a command that opens one.
void Server::run(const Key& key, const Command& command, const QString& target, QJsonObject args) {
    const auto resolved =
        m_setup.roots.inside(m_commands, command, withShortLists(m_commands, command, args));
    if (!resolved)
        return refuse(key, resolved.error());
    args = resolved.value();
    const auto checked = m_commands.check(command, args);
    if (!checked)
        return refuse(key, checked.error());
    // The registry knows which files a call names. Should Roots have missed one, it stops here.
    for (const doc::FileUse& file : m_commands.files(command, checked.value())) {
        const auto path = m_setup.roots.inside(file.path);
        if (!path || path.value() != file.path)
            return refuse(key, path ? Error{text("outside_roots"),
                                            text("%1 was not checked.").arg(file.path),
                                            {},
                                            {}}
                                    : path.error());
    }

    Project::Call call{command.name,
                       args,
                       {},
                       replyTo(key, command, args),
                       progressOf(key),
                       command.effect == Command::Effect::Modifies};
    if (command.effect == Command::Effect::Modifies)
        for (const doc::Field& control : doc::controlFields())
            if (call.args.contains(control.name))
                call.controls.insert(control.name, call.args.take(control.name));
    if (command.scope == Command::Scope::Program)
        return open(key, command, target, std::move(call));
    if (Project* project = projectOf(key, target)) {
        const auto number = project->run(std::move(call));
        // It can have been answered already.
        if (const auto request = m_requests.find(key); request != m_requests.end())
            request->second.call = number;
    }
}

void Server::open(const Key& key, const Command& command, const QString& path,
                  Project::Call loader) {
    if (m_projects.size() >= std::size_t(kMostProjects))
        return refuse(key, Error{text("limit"),
                                 text("%1 projects are open already.").arg(kMostProjects),
                                 text("Close one with project_close."),
                                 {}});
    const auto refusedPath = [&](Error error) {
        error.argument = text("path");
        refuse(key, error);
    };
    const auto file = m_setup.roots.inside(path);
    if (!file)
        return refusedPath(file.error());
    const bool isNew = command.name == u"project.new";
    const auto found = proto::ProjectPath::of(
        file.value(), isNew ? proto::ProjectPath::For::New : proto::ProjectPath::For::Existing);
    if (!found)
        return refusedPath(found.error());
    const auto hosts = m_setup.hosts.reopened();
    if (!hosts)
        return refuse(key, hosts.error());

    const proto::Mode mode = isNew                                ? proto::Mode::New
                             : command.name == u"project.recover" ? proto::Mode::Recover
                                                                  : proto::Mode::Open;
    const QString handle = proto::randomId();
    auto* project =
        new Project(hosts.value(), found.value(), mode, m_setup.program, m_setup.times, this);
    m_projects[handle] = {project, false};
    m_requests.at(key).project = handle;
    connect(project, &Project::ended, this, [this, handle] { projectEnded(handle); });
    connect(project, &Project::moved, this, [this, project] {
        const auto inside = m_setup.roots.inside(project->file());
        if (!inside)
            project->leave(proto::rpcError(
                text("outside_roots"),
                text("Someone saved the project as %1, which is outside the directories this "
                     "server may use.")
                    .arg(project->file()),
                inside.error().hint));
    });
    loader.reply = [this, key, handle, project, &command](const Project::Outcome& outcome) {
        if (const auto* error = std::get_if<RpcError>(&outcome)) {
            refuse(key, *error);
            return project->leave(*error);
        }
        const QJsonObject reply = std::get<QJsonObject>(outcome);
        QJsonObject value = commandResult(m_commands, command, {}, reply);
        value.insert(text("project"), handle);
        value.insert(text("file"), project->file());
        m_projects.at(handle).isOpen = true;
        succeed(key, value);
    };
    project->open(std::move(loader));
}

Project* Server::projectOf(const Key& key, const QString& handle) {
    const auto found = m_projects.find(handle);
    if (found != m_projects.end() && found->second.isOpen && !found->second.project->over()) {
        m_requests.at(key).project = handle;
        return found->second.project;
    }
    std::optional<RpcError> why;
    if (found != m_projects.end() && found->second.isOpen)
        why = found->second.project->over();
    for (const auto& [closed, reason] : m_closed)
        if (closed == handle)
            why = reason;
    RpcError error = proto::rpcError(
        text("unknown_project"),
        why ? text("This handle is not valid any more. ") + why->message
            : text("There is no project with this handle."),
        why ? why->hint() : text("Get one from project_open. Handles end with the server."));
    error.data.insert(text("field"), text("project"));
    refuse(key, error);
    return nullptr;
}

void Server::projectEnded(const QString& handle) {
    const auto found = m_projects.find(handle);
    if (found == m_projects.end())
        return;
    if (found->second.isOpen) {
        m_closed.emplace_back(handle, *found->second.project->over());
        if (m_closed.size() > kClosedKept)
            m_closed.pop_front();
    }
    found->second.project->deleteLater();
    m_projects.erase(found);
    if (m_isEnding && m_projects.empty())
        emit ended();
}

void Server::end() {
    if (std::exchange(m_isEnding, true))
        return;
    m_requests.clear();
    // Not by going through the map, which changes when one ends.
    std::vector<Project*> projects;
    for (const auto& [handle, open] : m_projects)
        projects.push_back(open.project);
    for (Project* project : projects)
        project->leave(proto::rpcError(text("project_closed"), text("The server has ended.")));
    if (projects.empty())
        QMetaObject::invokeMethod(this, &Server::ended, Qt::QueuedConnection);
}

// ---- Answers

Project::Reply Server::replyTo(const Key& key, const Command& command, const QJsonObject& args) {
    return [this, key, &command, args](const Project::Outcome& outcome) {
        if (const auto* error = std::get_if<RpcError>(&outcome))
            refuse(key, *error);
        else
            succeed(key, commandResult(m_commands, command, args, std::get<QJsonObject>(outcome)));
    };
}

Project::Progress Server::progressOf(const Key& key) {
    if (!m_requests.at(key).progressToken)
        return {};
    return [this, key](std::optional<double> fraction, const QString& message) {
        const auto found = m_requests.find(key);
        if (found == m_requests.end())
            return;
        Request& request = found->second;
        if (request.sinceProgress.isValid()) {
            const qint64 passed = request.sinceProgress.elapsed();
            if (passed < kProgressEvery ||
                (message == request.progressMessage && !fraction && passed < kSameProgressEvery))
                return;
        }
        // It has to grow with every message, also while nobody knows how much is left.
        const bool isKnown = fraction && *fraction > request.progress;
        request.progress = isKnown ? *fraction : request.progress + (1 - request.progress) / 100;
        request.progressMessage = message;
        request.sinceProgress.start();
        QJsonObject params{{text("progressToken"), *request.progressToken},
                           {text("progress"), request.progress}};
        if (isKnown)
            params.insert(text("total"), 1);
        if (!message.isEmpty())
            params.insert(text("message"), message);
        m_send(notificationLine(text("notifications/progress"), params));
    };
}

void Server::complete(const Key& key, QJsonObject result) {
    const auto found = m_requests.extract(key);
    if (!found)
        return;
    if (found.mapped().isModern) {
        result.insert(text("resultType"), text("complete"));
        result.insert(text("_meta"), QJsonObject{{metaName("serverInfo"), serverInfo()}});
    }
    m_send(resultLine(found.mapped().id, result));
}

void Server::failRequest(const Key& key, int number, const QString& message) {
    if (const auto found = m_requests.extract(key))
        m_send(errorLine(found.mapped().id, number, message));
}

void Server::succeed(const Key& key, const QJsonObject& value) {
    complete(key, toolResult(value, false));
}

void Server::refuse(const Key& key, const RpcError& error) {
    QJsonObject whole = error.data;
    whole.insert(text("message"), error.message);
    complete(key, toolResult({{text("error"), whole}}, true));
}

} // namespace hobel::mcp
