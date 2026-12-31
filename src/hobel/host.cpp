// SPDX-License-Identifier: EUPL-1.2
#include "hobel/host.h"

#include "geom/compare.h"
#include "proto/private_dir.h"

#include <QJsonArray>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

namespace hobel::host {
namespace {

using proto::Role;
using proto::rpcError;
using proto::RpcError;

constexpr std::size_t kMostConnections = 32;
constexpr qsizetype kParsedAtOnce = 64 * 1024; // a larger message would delay the pings
constexpr uint kParserStack = 8 * 1024 * 1024;
constexpr qint64 kLongestPage = 1024;
constexpr std::array kControls{u"if_revision",        u"dry_run",
                               u"unchanged_since",    u"unchanged_ids",
                               u"unchanged_contents", u"unchanged_selection"};

constexpr auto kClose = "project.close";

bool isControl(QStringView name) {
    return std::ranges::any_of(kControls, [&](const char16_t* c) { return name == c; });
}

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

RpcError invalidParams(const QString& message, const QString& field) {
    return rpcError(text("invalid_params"), message, {}, {{text("field"), field}});
}

std::optional<RpcError> unknownField(const QJsonObject& params,
                                     std::initializer_list<const char16_t*> known) {
    for (const QString& name : params.keys())
        if (std::ranges::none_of(known, [&](const char16_t* k) { return name == k; }))
            return invalidParams(text("There is no field of this name."), name.left(100));
    return std::nullopt;
}

// Nothing unless it is an integer.
std::optional<qint64> integer(const QJsonValue& value) {
    constexpr qint64 none = -1;
    const qint64 number = value.toInteger(none);
    return value.isDouble() && (number != none || geom::isExactly(value.toDouble(), double(none)))
               ? std::optional(number)
               : std::nullopt;
}

std::optional<Role> readRole(const QJsonValue& value) {
    for (const Role role : {Role::Gui, Role::Cli, Role::Mcp})
        if (value.toString() == proto::roleName(role))
            return role;
    return std::nullopt;
}

QString outcomeName(Done::Outcome outcome) {
    switch (outcome) {
    case Done::Outcome::Done:
        return text("done");
    case Done::Outcome::Failed:
        return text("failed");
    case Done::Outcome::Cancelled:
        break;
    }
    return text("cancelled");
}

RpcError closingError() {
    return rpcError(text("closing"), text("The project is being closed."));
}

RpcError unsavedChanges(QJsonObject data) {
    return rpcError(text("unsaved_changes"), text("The project has unsaved changes."),
                    text("Pass save or discard."), std::move(data));
}

QString loaderName(proto::Mode mode) {
    return text("project.") + proto::modeName(mode);
}

} // namespace

Host::Host(proto::Registration registration, const doc::Registry& commands, HostSetup setup)
    : m_registration(std::move(registration)), m_path(m_registration->path()),
      m_instance(m_registration->record().instance), m_commands(commands),
      m_setup(std::move(setup)),
      m_engine(std::make_unique<Engine>(
          commands, *m_registration, m_setup.mode, m_setup.load, m_setup.journals,
          [this](Done done) {
              QMetaObject::invokeMethod(
                  this, [this, given = std::move(done)] { finished(given); }, Qt::QueuedConnection);
          })) {
    m_parser.setMaxThreadCount(1);
    m_parser.setStackSize(kParserStack);
    m_server.setMaxPendingConnections(int(kMostConnections));
    connect(&m_server, &QLocalServer::newConnection, this, &Host::accept);
    m_starterTimer.setSingleShot(true);
    connect(&m_starterTimer, &QTimer::timeout, this, [this] {
        qWarning("Whoever started this host has not connected to it.");
        close(text("closed"), 1);
    });
    m_progressTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_progressTimer, &QTimer::timeout, this, &Host::tellProgress);
    connect(&m_registrationTimer, &QTimer::timeout, this, &Host::checkRegistration);
}

Host::~Host() {
    // Their threads call into this object until they have ended.
    if (m_running)
        m_running->cancel(Role::Cli);
    m_parser.waitForDone();
    m_engine.reset();
    m_clients.clear();
    m_server.close();
    // The lock goes last.
    m_registration.reset();
}

std::optional<doc::Error> Host::open() {
    if (auto error = beFound())
        return error;
    m_starterTimer.start(m_setup.times.starter);
    m_registrationTimer.start(m_setup.times.registration);
    return std::nullopt;
}

// ---- Connections

std::optional<doc::Error> Host::beFound() {
    if (!m_server.isListening() ||
        !m_registration->registry().hasSocket(m_registration->record())) {
        const auto address = m_registration->address();
        if (!address)
            return address.error();
        // Closing drops those that have connected and are not accepted yet. This saves the ones
        // Qt knows of. The others are still with the system and try again.
        accept();
        m_server.close();
        if (!proto::listenPrivately(m_server, address.value())) {
            const QString reason = m_server.errorString().isEmpty()
                                       ? text("Another program listens under its address.")
                                       : m_server.errorString();
            return doc::Error{
                text("listen_failed"), text("The host cannot be reached: %1").arg(reason), {}, {}};
        }
    }
    return m_registration->publish();
}

void Host::checkRegistration() {
    if (m_running || (m_state != State::Empty && m_state != State::Ready))
        return;
    if (m_server.isListening() && m_registration->isInPlace())
        return;
    auto error = m_registration->renew();
    if (!error)
        error = beFound();
    // Tried again each time: the other host of the path ends some day, or the folder comes back.
    if (error && !m_isLost)
        qWarning("Other programs cannot find this host: %s", qPrintable(error->message));
    m_isLost = error.has_value();
}

void Host::accept() {
    while (QLocalSocket* const socket = m_server.nextPendingConnection()) {
        std::unique_ptr<QLocalSocket> owned(socket);
        if (m_clients.size() >= kMostConnections ||
            !proto::isPeerThisUser(socket->socketDescriptor())) {
            owned->abort();
            continue;
        }
        const doc::ClientId number = ++m_lastClient;
        auto connection =
            std::make_unique<Connection>(number, std::move(owned), m_setup.times.connection);
        Connection* const given = connection.get();
        connect(given, &Connection::received, this,
                [this, number](const QByteArray& payload) { arrived(number, payload); });
        connect(
            given, &Connection::closed, this, [this, number] { left(number); },
            Qt::QueuedConnection); // it must not be destroyed within its own signal
        Client client;
        client.connection = std::move(connection);
        m_clients.emplace(number, std::move(client));
        given->start();
    }
}

Host::Client* Host::find(doc::ClientId number) {
    const auto it = m_clients.find(number);
    return it == m_clients.end() ? nullptr : &it->second;
}

Host::Client* Host::gui() {
    const auto it = std::ranges::find_if(m_clients, [](const auto& entry) {
        return entry.second.role == Role::Gui && entry.second.connection->isOpen();
    });
    return it == m_clients.end() ? nullptr : &it->second;
}

void Host::arrived(doc::ClientId number, const QByteArray& payload) {
    Client* const client = find(number);
    if (!client)
        return;
    const std::int64_t receipt = ++m_lastReceipt;
    if (payload.size() <= kParsedAtOnce)
        return understood(number, receipt, proto::readRequest(payload, client->lastRequest));
    // Commands of others that arrive meanwhile have to wait for it, since it was first.
    m_unread.insert(receipt);
    client->connection->setPaused(true);
    m_parser.start([this, number, receipt, payload, last = client->lastRequest] {
        QMetaObject::invokeMethod(
            this,
            [this, number, receipt, message = proto::readRequest(payload, last)] {
                m_unread.erase(receipt);
                understood(number, receipt, message);
                if (Client* const again = find(number))
                    again->connection->setPaused(false);
                startNext();
            },
            Qt::QueuedConnection);
    });
}

void Host::understood(doc::ClientId number, std::int64_t receipt, const Message& message) {
    Client* const client = find(number);
    if (!client || !client->connection->isOpen())
        return;
    if (const auto* bad = std::get_if<proto::BadRequest>(&message)) {
        client->connection->send(proto::errorPayload(
            bad->id, bad->error, client->role ? std::optional(m_revision) : std::nullopt));
        if (bad->error.closes() || !client->role)
            client->connection->finish();
        else if (bad->id)
            client->lastRequest = *bad->id;
        return;
    }
    const proto::Request& request = std::get<proto::Request>(message);
    client->lastRequest = request.id;
    if (!client->role)
        return hello(*client, request);
    if (request.method == u"command")
        return command(*client, request, receipt);
    if (request.method == u"cancel")
        return reply(*client, request.id, cancel(*client, request.params));
    if (request.method == u"result.ids")
        return reply(*client, request.id, resultIds(*client, request.params));
    if (request.method == u"ping" || request.method == u"view.subscribe") {
        if (const auto error = unknownField(request.params, {}))
            return reply(*client, request.id, *error);
        const bool isPing = request.method == u"ping";
        if (!isPing && !m_current.project)
            return reply(*client, request.id,
                         rpcError(text("no_project"), text("No project is open yet.")));
        reply(*client, request.id, QJsonObject{{text("revision"), qint64(m_revision)}});
        if (!isPing)
            client->connection->subscribe(m_current);
        return;
    }
    if (request.method == u"hello") {
        reply(*client, request.id, rpcError(text("invalid_request"), text("Hello comes once.")));
        return client->connection->finish();
    }
    reply(*client, request.id,
          rpcError(text("method_not_found"), text("There is no method of this name.")));
}

void Host::left(doc::ClientId number) {
    const auto it = m_clients.find(number);
    if (it == m_clients.end())
        return;
    const Client client = std::move(it->second);
    m_clients.erase(it);
    if (client.job && client.job->cancel(*client.role) && client.job != m_running)
        endQueued(client.job->call().receipt);
    if (m_state == State::Closing)
        return continueClosing();
    if (number == m_owner)
        return close(text("owner_lost"), 0);
    if (client.role)
        tellClients();
}

void Host::reply(Client& client, std::int64_t request, const Outcome& outcome) {
    if (const auto* result = std::get_if<QJsonObject>(&outcome))
        client.connection->send(
            proto::resultPayload(request, *result)
                .value_or(proto::errorPayload(
                    request, rpcError(text("internal_error"), text("The reply cannot be sent.")),
                    m_revision)));
    else
        client.connection->send(
            proto::errorPayload(request, std::get<RpcError>(outcome),
                                client.role ? std::optional(m_revision) : std::nullopt));
}

void Host::notify(Client& client, const QString& method, const QJsonObject& params) {
    if (const auto payload = proto::notificationPayload(method, params))
        client.connection->send(*payload);
}

// ---- Requests

std::optional<RpcError> Host::refuseHello(const QJsonObject& params) const {
    const auto major = integer(params.value(u"major"));
    if (!major)
        return invalidParams(text("major must be an integer."), text("major"));
    // Before anything else is looked at, since it may mean something else there.
    if (*major != proto::kMajor)
        return rpcError(text("version"), text("This host speaks another version of the protocol."),
                        text("Close the project in the other program, or update this one."),
                        {{text("major"), proto::kMajor}, {text("minor"), proto::kMinor}});
    if (auto error =
            unknownField(params, {u"major", u"minor", u"role", u"instance", u"path", u"starter"}))
        return error;
    if (const auto minor = integer(params.value(u"minor")); !minor || *minor < 0)
        return invalidParams(text("minor must be an integer from 0."), text("minor"));
    const auto role = readRole(params.value(u"role"));
    if (!role)
        return invalidParams(text("role must be gui, cli or mcp."), text("role"));
    for (const char* name : {"instance", "path"})
        if (!params.value(QLatin1String(name)).isString())
            return invalidParams(text("%1 must be a text.").arg(QLatin1String(name)), text(name));
    if (params.contains(u"starter") && !params.value(u"starter").isString())
        return invalidParams(text("starter must be a text."), text("starter"));

    if (params.value(u"instance").toString() != m_instance)
        return rpcError(text("stale_instance"), text("This is another host."),
                        text("Look for the host again."));
    if (params.value(u"path").toString() != m_path.shared())
        return rpcError(text("path_changed"), text("The project has another path now."),
                        text("Look for the host again."), {{text("path"), m_path.shared()}});
    if (m_state == State::Ending || m_state == State::Closing)
        return closingError();
    const auto busy = [](const char* message) {
        return rpcError(text("busy"), text(message), text("Try again later."));
    };
    if (m_owner == 0)
        return params.value(u"starter").toString() == m_setup.starter
                   ? std::nullopt
                   : std::optional(busy("The project is being opened by another program."));
    if (m_state != State::Ready)
        return busy("The project is still being loaded.");
    if (m_ownerRole == Role::Cli)
        return busy("Another command is working on the project.");
    if (*role == Role::Gui && std::ranges::any_of(m_clients, [](const auto& entry) {
            return entry.second.role == Role::Gui;
        }))
        return busy("The project is open in another window.");
    return std::nullopt;
}

void Host::hello(Client& client, const proto::Request& request) {
    if (request.method != u"hello") {
        reply(client, request.id, rpcError(text("invalid_request"), text("Hello comes first.")));
        return client.connection->finish();
    }
    const QJsonObject& params = request.params;
    if (const auto error = refuseHello(params)) {
        reply(client, request.id, *error);
        return client.connection->finish();
    }
    client.connection->greeted();
    client.role = readRole(params.value(u"role"));
    const doc::ClientId before = m_owner;
    const bool takesOver = client.role == Role::Gui && before != 0;
    if (before == 0 || takesOver)
        std::tie(m_owner, m_ownerRole) = std::pair(client.connection->number(), *client.role);
    m_starterTimer.stop();

    reply(client, request.id,
          QJsonObject{
              {text("major"), proto::kMajor},
              {text("minor"), qMin(params.value(u"minor").toInteger(), qint64(proto::kMinor))},
              {text("instance"), m_instance},
              {text("revision"), qint64(m_revision)},
              {text("state"), m_state == State::Ready ? text("ready") : text("empty")},
              {text("owner"), m_owner == client.connection->number()}});
    if (Client* const previous = takesOver ? find(before) : nullptr)
        notify(*previous, text("session.detached"), {});
    notify(client, text("session.file"), file());
    tellClients();
    if (client.role == Role::Gui) {
        m_generation = 0;
        m_engine->setWindow(++m_window);
        if (m_running)
            tellActivity(client, *m_running, true);
        for (const auto& [receipt, job] : m_queue)
            tellActivity(client, *job, false);
    }
}

void Host::command(Client& client, const proto::Request& request, std::int64_t receipt) {
    if (request.params.value(u"name") == QLatin1String(kClose) && m_commands.find(text(kClose)))
        return closeProject(client, request, receipt);
    if (m_state == State::Ending || m_state == State::Closing)
        return reply(client, request.id, closingError());
    if (client.job)
        return reply(client, request.id,
                     rpcError(text("busy"), text("The command before has not ended yet."),
                              text("Wait for its reply.")));
    client.kept.reset();
    auto read = readCommand(client, request.params);
    if (const auto* error = std::get_if<RpcError>(&read))
        return reply(client, request.id, *error);
    Job::Call call = std::get<Job::Call>(std::move(read));
    if (call.kind == Job::Kind::Load)
        m_state = State::Loading;
    call.receipt = receipt;
    call.activity = ++m_lastActivity;
    call.request = request.id;
    call.client = client.connection->number();
    call.role = *client.role;
    client.job = std::make_shared<Job>(std::move(call));
    m_queue.emplace(receipt, client.job);
    startNext();
    if (m_queue.contains(receipt) && client.role != Role::Gui)
        if (Client* const window = gui())
            tellActivity(*window, *client.job, false);
}

std::variant<Job::Call, RpcError> Host::readCommand(const Client& client,
                                                    const QJsonObject& params) const {
    Job::Call call;
    for (auto it = params.begin(); it != params.end(); ++it) {
        if (isControl(it.key()))
            call.controls.insert(it.key(), it.value());
        else if (it.key() != u"name" && it.key() != u"args")
            return invalidParams(text("There is no field of this name."), it.key().left(100));
    }
    if (!params.value(u"name").isString())
        return invalidParams(text("name must be the name of a command."), text("name"));
    if (!params.value(u"args").isObject())
        return invalidParams(text("args must be an object."), text("args"));
    call.name = params.value(u"name").toString();
    call.args = params.value(u"args").toObject();
    for (const char16_t* control : kControls)
        if (call.args.contains(QStringView(control)))
            return invalidParams(text("%1 belongs beside args, not into it.").arg(control),
                                 QString(control));

    const auto found = m_commands.lookUp(call.name);
    if (!found)
        return rpcError(found.error());
    if (found.value()->scope == doc::Command::Scope::Program) {
        if (m_state != State::Empty || client.connection->number() != m_owner ||
            call.name != loaderName(m_setup.mode))
            return rpcError(text("not_allowed"),
                            text("%1 is not possible in this session.").arg(call.name));
        call.kind = Job::Kind::Load;
    } else if (call.name == QLatin1String(kClose)) {
        call.kind = Job::Kind::Close; // also possible without a project
    } else if (m_state != State::Ready) {
        return rpcError(text("no_project"), text("No project is open yet."),
                        text("Call %1 first.").arg(loaderName(m_setup.mode)));
    } else if (call.name == u"project.save" || call.name == u"project.save-as") {
        call.kind = Job::Kind::Save;
    }
    return call;
}

void Host::closeProject(Client& client, const proto::Request& request, std::int64_t receipt) {
    client.kept.reset();
    if (m_state == State::Ending || m_state == State::Closing)
        return reply(client, request.id, closingError());
    auto read = readCommand(client, request.params);
    if (const auto* error = std::get_if<RpcError>(&read))
        return reply(client, request.id, *error);
    Job::Call call = std::get<Job::Call>(std::move(read));
    if (const auto error = checkRead(call.controls, m_revision))
        return reply(client, request.id, *error);
    const auto arguments = m_commands.check(*m_commands.find(call.name), call.args);
    if (!arguments)
        return reply(client, request.id, rpcError(arguments.error()));
    if (const auto error = refuseClose(client, arguments.value()))
        return reply(client, request.id, *error);

    call.controls = {}; // looked at above, and a cancelled command may still commit
    call.receipt = receipt;
    call.activity = ++m_lastActivity;
    call.request = request.id;
    call.client = client.connection->number();
    call.role = *client.role;
    m_closeCall = {std::move(call), arguments.value().boolean("save"),
                   arguments.value().boolean("discard"), m_state};
    m_state = State::Ending;
    cancelAll();
    continueEnding();
}

std::optional<RpcError> Host::refuseClose(const Client& client,
                                          const doc::Arguments& arguments) const {
    const doc::ClientId caller = client.connection->number();
    if (caller != m_owner)
        return rpcError(text("not_allowed"), text("Only the owner of the session can close it."),
                        text("Disconnect instead."));
    const bool saves = arguments.boolean("save");
    const bool discards = arguments.boolean("discard");
    if (saves && discards)
        return invalidParams(text("Give either save or discard."), text("discard"));
    const QJsonArray given = arguments.list("disconnect");
    if (std::ranges::any_of(m_clients, [&](const auto& entry) {
            return entry.second.role && entry.first != caller &&
                   !given.contains(qint64(entry.first));
        }))
        return rpcError(text("clients_attached"), text("Others are working on the project."),
                        text("Name them in disconnect if they may be disconnected."),
                        whatCloseLoses(caller));
    if (hasUnsaved() && !saves && !discards)
        return unsavedChanges(whatCloseLoses(caller));
    return std::nullopt;
}

Host::Outcome Host::cancel(const Client& client, const QJsonObject& params) {
    if (const auto error = unknownField(params, {u"id", u"activity"}))
        return *error;
    const bool isOwn = params.contains(u"id");
    if (isOwn == params.contains(u"activity"))
        return rpcError(text("invalid_params"), text("Give either id or activity."));
    const QString field = isOwn ? text("id") : text("activity");
    const auto number = integer(params.value(field));
    if (!number || *number < 1)
        return invalidParams(text("%1 must be a positive integer.").arg(field), field);
    if (!isOwn && client.role != Role::Gui)
        return rpcError(text("not_allowed"),
                        text("Only the window can cancel the commands of others."));

    const auto isMeant = [&](const std::shared_ptr<Job>& job) {
        return job && (isOwn ? job->call().client == client.connection->number() &&
                                   job->call().request == *number
                             : job->call().activity == *number);
    };
    std::shared_ptr<Job> job = isMeant(m_running) ? m_running : nullptr;
    for (const auto& [receipt, waiting] : m_queue)
        if (isMeant(waiting))
            job = waiting;
    const bool accepted = job && job->cancel(*client.role);
    if (accepted && job != m_running)
        // After the reply to this.
        QMetaObject::invokeMethod(
            this, [this, receipt = job->call().receipt] { endQueued(receipt); },
            Qt::QueuedConnection);
    return QJsonObject{{text("accepted"), accepted}};
}

Host::Outcome Host::resultIds(const Client& client, const QJsonObject& params) const {
    if (const auto error = unknownField(params, {u"request", u"list", u"offset", u"limit"}))
        return *error;
    const auto request = integer(params.value(u"request"));
    if (!request || *request < 1)
        return invalidParams(text("request must be a positive integer."), text("request"));
    const QString list = params.value(u"list").toString();
    if (list != u"created" && list != u"changed" && list != u"deleted")
        return invalidParams(text("list must be created, changed or deleted."), text("list"));
    const auto limit = integer(params.value(u"limit"));
    if (!limit || *limit < 1 || *limit > kLongestPage)
        return invalidParams(text("limit must be from 1 to %1.").arg(kLongestPage), text("limit"));
    if (!client.kept || client.kept->request != *request)
        return rpcError(text("result_expired"), text("The result is no longer kept."),
                        text("Read the ids of a result before the next command."));
    const doc::ChangedIds& changes = client.kept->changes;
    const std::vector<doc::Id>& ids = list == u"created"   ? changes.created
                                      : list == u"changed" ? changes.changed
                                                           : changes.deleted;
    const auto offset = integer(params.value(u"offset"));
    if (!offset || *offset < 0 || *offset > std::ssize(ids))
        return invalidParams(text("offset must be from 0 to %1.").arg(std::ssize(ids)),
                             text("offset"));
    QJsonArray page;
    for (qint64 i = *offset; i < std::min(*offset + *limit, qint64(std::ssize(ids))); ++i)
        page.append(ids[std::size_t(i)]);
    return QJsonObject{{text("revision"), qint64(client.kept->revision)},
                       {text("total"), qint64(std::ssize(ids))},
                       {text("offset"), *offset},
                       {text("ids"), page}};
}

// ---- The queue

void Host::startNext() {
    if (m_running || m_queue.empty())
        return;
    const auto first = m_queue.begin();
    if (!m_unread.empty() && *m_unread.begin() < first->first)
        return;
    m_running = first->second;
    m_queue.erase(first);
    m_engine->run(m_running);
    m_progressTimer.start(m_setup.times.progress);
    if (m_running->call().role != Role::Gui)
        if (Client* const window = gui())
            tellActivity(*window, *m_running, true);
}

void Host::finished(const Done& done) {
    m_progressTimer.stop();
    m_running.reset();
    const Job::Call& call = done.job->call();
    const bool isNew =
        done.current.project && (!m_current.project || m_current.number != done.current.number);
    if (done.current.project) {
        m_current = done.current;
        m_revision = done.current.number;
    }
    const bool isDone = done.outcome == Done::Outcome::Done;
    if (Client* const client = find(call.client)) {
        client->job.reset();
        if (isDone)
            client->kept = {call.request, done.revision, done.changes};
        client->connection->send(done.reply);
    }
    tellEnd(*done.job, done.outcome);

    if (isDone && done.path) {
        m_path = *done.path;
        m_savedRevision = done.savedRevision;
        tellFile();
    }
    if (call.kind == Job::Kind::Load) {
        if (isDone && m_closeCall)
            m_closeCall->before = State::Ready;
        else if (isDone && m_state == State::Loading)
            m_state = State::Ready;
        else if (m_state == State::Loading)
            return close(text("closed"), 1);
    }
    if (isNew)
        for (auto& [number, client] : m_clients)
            client.connection->show(m_current);
    if (Client* const window = gui();
        window && done.window == m_window && done.generation != m_generation) {
        m_generation = done.generation;
        notify(*window, text("selection.changed"),
               {{text("generation"), qint64(done.generation)},
                {text("revision"), qint64(m_revision)},
                {text("total"), qint64(done.selected)}});
    }
    if (m_state == State::Closing)
        return continueClosing();
    if (m_state == State::Ending && call.kind != Job::Kind::Close)
        return continueEnding();
    if (m_state == State::Ending) {
        if (isDone)
            return close(text("closed"), 0);
        m_state = m_closeCall->before;
        m_closeCall.reset();
    }
    startNext();
}

void Host::endQueued(std::int64_t receipt) {
    const auto it = m_queue.find(receipt);
    if (it == m_queue.end())
        return;
    const std::shared_ptr<Job> job = it->second;
    m_queue.erase(it);
    if (Client* const client = find(job->call().client)) {
        client->job.reset();
        reply(*client, job->call().request, cancelledError(*job->cancelledBy()));
    }
    tellEnd(*job, Done::Outcome::Cancelled);
    if (job->call().kind == Job::Kind::Load && m_state != State::Ending)
        return close(text("closed"), 1);
    // It may have been the first one, behind a message that is still being read.
    startNext();
}

void Host::tellEnd(const Job& job, Done::Outcome outcome) {
    if (Client* const window = gui(); window && job.call().role != Role::Gui)
        notify(*window, text("activity.ended"),
               {{text("activity"), qint64(job.call().activity)},
                {text("outcome"), outcomeName(outcome)},
                {text("revision"), qint64(m_revision)}});
}

void Host::tellProgress() {
    if (!m_running)
        return;
    const Job::Progress progress = m_running->progress();
    const QJsonValue fraction =
        progress.fraction ? QJsonValue(*progress.fraction) : QJsonValue(QJsonValue::Null);
    const Job::Call& call = m_running->call();
    if (Client* const client = find(call.client))
        notify(*client, text("progress"),
               {{text("id"), qint64(call.request)},
                {text("fraction"), fraction},
                {text("message"), progress.message}});
    if (Client* const window = gui(); window && call.role != Role::Gui)
        notify(*window, text("activity.progress"),
               {{text("activity"), qint64(call.activity)},
                {text("fraction"), fraction},
                {text("message"), progress.message}});
}

void Host::tellActivity(Client& gui, const Job& job, bool isRunning) {
    const Job::Call& call = job.call();
    notify(gui, isRunning ? text("activity.started") : text("activity.queued"),
           {{text("activity"), qint64(call.activity)},
            {text("client"), qint64(call.client)},
            {text("role"), proto::roleName(call.role)},
            {text("command"), call.name},
            {text("dry_run"), job.isDryRun()}});
}

// ---- The session

QJsonObject Host::clientList(doc::ClientId without) const {
    QJsonArray list;
    for (const auto& [number, client] : m_clients)
        if (client.role && number != without)
            list.append(QJsonObject{{text("client"), qint64(number)},
                                    {text("role"), proto::roleName(*client.role)}});
    return {{text("clients"), list}};
}

void Host::tellClients() {
    if (Client* const window = gui())
        notify(*window, text("session.clients"), clientList(window->connection->number()));
}

QJsonObject Host::file() const {
    return {{text("path"), m_path.shared()},
            {text("shown"), m_path.toPass()},
            {text("saved_revision"),
             m_savedRevision ? QJsonValue(qint64(*m_savedRevision)) : QJsonValue()}};
}

void Host::tellFile() {
    for (auto& [number, client] : m_clients)
        if (client.role)
            notify(client, text("session.file"), file());
}

bool Host::hasUnsaved() const {
    return m_revision > m_savedRevision.value_or(0);
}

QJsonObject Host::whatCloseLoses(doc::ClientId without) const {
    QJsonArray others;
    for (const auto& [number, client] : m_clients)
        if (client.role && number != without)
            others.append(
                QJsonObject{{text("client"), qint64(number)},
                            {text("role"), proto::roleName(*client.role)},
                            {text("command"),
                             client.job ? QJsonValue(client.job->call().name) : QJsonValue()}});
    return {{text("unsaved"), hasUnsaved()}, {text("clients"), others}};
}

// Goes through once the running command has ended, and does what project.close asked for.
void Host::continueEnding() {
    if (m_running)
        return;
    const CloseCall& closing = *m_closeCall;
    const Job::Call& call = closing.call;
    if (closing.saves && m_current.project) {
        m_running = std::make_shared<Job>(call);
        m_engine->run(m_running);
        m_progressTimer.start(m_setup.times.progress);
        return;
    }
    Client* const client = find(call.client);
    if (hasUnsaved() && !closing.discards) {
        // Of a command that could no longer be cancelled.
        if (client)
            reply(*client, call.request, unsavedChanges(whatCloseLoses(call.client)));
        m_state = closing.before;
        m_closeCall.reset();
        return startNext();
    }
    if (client)
        reply(*client, call.request,
              QJsonObject{{text("revision"), qint64(m_revision)},
                          {text("created"), QJsonArray()},
                          {text("changed"), QJsonArray()},
                          {text("deleted"), QJsonArray()},
                          {text("value"), QJsonObject()}});
    if (closing.discards)
        m_engine->discard();
    close(text("closed"), 0);
}

void Host::close(const QString& reason, int exitCode) {
    if (m_state == State::Closing)
        return;
    m_state = State::Closing;
    m_closeCall.reset();
    m_reason = reason;
    m_exitCode = exitCode;
    m_starterTimer.stop();
    m_registrationTimer.stop();
    m_server.close();
    cancelAll();
    continueClosing();
}

void Host::cancelAll() {
    std::vector<std::int64_t> waiting;
    for (const auto& [receipt, job] : m_queue)
        if (job->cancel(m_ownerRole))
            waiting.push_back(receipt);
    for (const std::int64_t receipt : waiting)
        endQueued(receipt);
    if (m_running)
        m_running->cancel(m_ownerRole);
}

// Goes through once the running command has ended, and again whenever a client has left.
void Host::continueClosing() {
    if (m_running)
        return;
    if (!m_hasSaidGoodbye) {
        m_hasSaidGoodbye = true;
        for (auto& [number, client] : m_clients) {
            if (client.role)
                notify(client, text("session.closing"), {{text("reason"), m_reason}});
            client.connection->finish();
        }
    }
    if (m_clients.empty())
        emit ended(m_exitCode);
}

} // namespace hobel::host
