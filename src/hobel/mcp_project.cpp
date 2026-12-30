// SPDX-License-Identifier: EUPL-1.2
#include "hobel/mcp_project.h"

#include <algorithm>
#include <utility>

namespace hobel::mcp {
namespace {

using proto::RpcError;

constexpr qint64 kReadAtOnce = 256 * 1024;

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

QString lookFirst() {
    return text("A command on its way may have been carried out. Open the project again and look "
                "at it before you go on.");
}

RpcError closedHere() {
    return proto::rpcError(text("project_closed"), text("The project was closed."),
                           text("Open it again with project_open."));
}

} // namespace

Project::Project(proto::Registry registry, proto::ProjectPath path, proto::Mode mode,
                 QString program, cli::CallTimes times, QObject* parent)
    : QObject(parent), m_registry(std::move(registry)), m_start(std::move(path)), m_mode(mode),
      m_program(std::move(program)), m_times(times), m_path(m_start.shared()),
      m_file(m_start.toPass()) {
    m_ping.setInterval(m_times.ping);
    connect(&m_ping, &QTimer::timeout, this, &Project::ping);
    m_patience.setSingleShot(true);
    connect(&m_patience, &QTimer::timeout, this, [this] {
        // If it was this program that did not get to run, the answers are there already.
        if (m_socket && m_socket->waitForReadyRead(0) && m_patience.isActive())
            return;
        finish(proto::rpcError(text("host_silent"), text("The project's process does not answer."),
                               lookFirst()),
               Host::MustEnd);
    });
}

Project::~Project() {
    // They would call back.
    if (m_socket)
        m_socket->disconnect(this);
    if (!m_isOwner)
        letGo();
    if (m_process)
        m_process->disconnect(this);
}

// ---- Beginning

void Project::open(Call loader) {
    m_running = Waiting{++m_lastNumber, std::move(loader)};
    m_finder = std::make_unique<proto::HostFinder>(m_registry, m_start, proto::Role::Mcp, m_mode,
                                                   m_program, m_times.find);
    // Later, as the finder must not be deleted while it emits.
    connect(m_finder.get(), &proto::HostFinder::found, this, &Project::connected,
            Qt::QueuedConnection);
    connect(
        m_finder.get(), &proto::HostFinder::failed, this,
        [this](const doc::Error& error) { finish(proto::rpcError(error)); }, Qt::QueuedConnection);
    m_finder->start();
}

void Project::connected() {
    if (!m_finder)
        return;
    proto::HostConnection found = m_finder->take();
    m_finder.reset();
    m_process = std::move(found.process);
    m_socket = std::move(found.socket);
    m_frames = std::move(found.reader);
    m_rest = std::move(found.rest);
    m_isOwner = found.hello.isOwner;
    connect(m_socket.get(), &QLocalSocket::readyRead, this, &Project::readSocket);
    connect(m_socket.get(), &QLocalSocket::disconnected, this, &Project::lost,
            Qt::QueuedConnection);
    m_ping.start();
    m_patience.start(m_times.silent);
    ping();

    if (!found.hello.isReady) {
        sendCommand(m_running->call, &Project::opened);
    } else {
        // Not for a new project: the finder refuses one that is open already.
        opened(QJsonObject{{text("revision"), qint64(found.hello.revision)},
                           {text("value"), QJsonObject{{text("already_open"), true}}}});
    }
    readSocket();
    if (m_socket && m_socket->state() != QLocalSocket::ConnectedState)
        QMetaObject::invokeMethod(this, &Project::lost, Qt::QueuedConnection);
}

// ---- Calls

std::int64_t Project::run(Call call) {
    return add(std::move(call));
}

std::int64_t Project::changedIds(const QJsonObject& page, Reply reply) {
    return add({{}, page, {}, std::move(reply), {}, false});
}

std::int64_t Project::add(Call call) {
    const std::int64_t number = ++m_lastNumber;
    if (m_over) {
        QMetaObject::invokeMethod(
            this, [reply = std::move(call.reply), why = *m_over] { reply(why); },
            Qt::QueuedConnection);
        return number;
    }
    m_waiting.push_back({number, std::move(call)});
    sendNext();
    return number;
}

void Project::sendNext() {
    if (m_running || m_waiting.empty() || m_isClosing || m_over)
        return;
    m_running = std::move(m_waiting.front());
    m_waiting.pop_front();
    Call& call = m_running->call;
    if (call.name.isEmpty()) {
        if (m_lastChange == 0) {
            const Waiting page = *std::exchange(m_running, std::nullopt);
            if (page.call.reply)
                page.call.reply(
                    proto::rpcError(text("nothing_changed"),
                                    text("Nothing was changed through this project handle yet.")));
            return sendNext();
        }
        // After a later command that only read, the host refuses this: it keeps one result.
        QJsonObject params = call.args;
        params.insert(text("request"), qint64(m_lastChange));
        m_runningId =
            send(text("result.ids"), params, [this](const Outcome& outcome) { answered(outcome); });
        return;
    }
    if (call.name == u"project.close" && !m_isOwner) {
        // A guest cannot close it, only go. It can save before.
        m_running->leavesAfter = true;
        if (!call.args.value(u"save").toBool())
            return answered(QJsonObject());
        QJsonObject args;
        if (call.args.contains(u"path"))
            args.insert(text("path"), call.args.value(u"path"));
        call.name = text("project.save");
        call.args = args;
    }
    // The host makes sure that this is still where the project is. Only known now, since a call
    // before this one can have saved it elsewhere.
    const bool saves = call.name == u"project.save" ||
                       (call.name == u"project.close" && call.args.value(u"save").toBool());
    if (saves && !call.args.contains(u"path"))
        call.args.insert(text("path"), m_path);
    sendCommand(call, &Project::answered);
}

void Project::sendCommand(const Call& call, void (Project::*reply)(const Outcome&)) {
    QJsonObject params = call.controls;
    params.insert(text("name"), call.name);
    params.insert(text("args"), call.args);
    m_runningId = send(text("command"), params,
                       [this, reply](const Outcome& outcome) { (this->*reply)(outcome); });
}

void Project::opened(const Outcome& outcome) {
    if (std::holds_alternative<proto::RpcError>(outcome))
        return answered(outcome);
    // The host tells every client where the file is after hello and again after it has loaded.
    // Messages keep their order, so what it has said by the answer to this ping is the newest.
    m_runningId = 0;
    send(text("ping"), {}, [this, outcome](const Outcome&) { answered(outcome); });
}

void Project::answered(const Outcome& outcome) {
    Waiting done = *std::exchange(m_running, std::nullopt);
    const std::int64_t id = std::exchange(m_runningId, 0);
    const bool isDone = std::holds_alternative<QJsonObject>(outcome);
    if (isDone && done.call.changes)
        m_lastChange = id;
    if (isDone && (done.leavesAfter || done.call.name == u"project.close")) {
        // The next command can be to open the same file, which has to be free by then.
        m_isClosing = true;
        m_closed = std::move(done.call.reply);
        m_closedValue = {{text("closed"), !done.leavesAfter}};
        const QJsonObject value = std::get<QJsonObject>(outcome).value(u"value").toObject();
        if (const QJsonValue notes = value.value(u"notes"); notes.isArray())
            m_closedValue.insert(text("notes"), notes);
        // An owner waits for the host to say that it closes, or to hang up.
        if (done.leavesAfter)
            finish(closedHere());
        return;
    }
    if (done.call.reply)
        done.call.reply(outcome);
    sendNext();
}

void Project::cancel(std::int64_t call) {
    const auto waiting = std::ranges::find(m_waiting, call, &Waiting::number);
    if (waiting != m_waiting.end()) {
        m_waiting.erase(waiting);
    } else if (m_running && m_running->number == call) {
        m_running->call.reply = {};
        m_running->call.progress = {};
        // It answers the call itself, too, with a refusal unless it was already done.
        if (m_runningId > 0)
            send(text("cancel"), {{text("id"), qint64(m_runningId)}}, {});
    }
}

// ---- Messages

std::int64_t Project::send(const QString& method, const QJsonObject& params, Reply reply) {
    const std::int64_t id = ++m_lastId;
    if (reply)
        m_replies[id] = std::move(reply);
    const auto payload = proto::requestPayload({id, method, params});
    const auto bytes =
        payload ? proto::frameBytes(proto::FrameKind::Message, *payload) : std::nullopt;
    if (bytes) {
        m_socket->write(*bytes);
        return id;
    }
    QMetaObject::invokeMethod(
        this,
        [this, id] {
            if (auto found = m_replies.extract(id))
                found.mapped()(proto::rpcError(text("limit"), text("This is too much at once."),
                                               text("Use several smaller calls.")));
        },
        Qt::QueuedConnection);
    return id;
}

void Project::readSocket() {
    while (m_socket) {
        if (m_rest.isEmpty())
            m_rest = m_socket->read(kReadAtOnce);
        if (m_rest.isEmpty())
            return;
        // Taken out first: what a frame leads to can end up here again.
        const QByteArray arrived = std::exchange(m_rest, {});
        QByteArrayView left = arrived;
        const auto frame = m_frames.read(left);
        m_rest = left.toByteArray();
        if (!m_frames.problem().isEmpty())
            return finish(proto::rpcError(text("host_lost"), m_frames.problem(), lookFirst()));
        if (frame && frame->kind == proto::FrameKind::Message)
            take(*frame);
    }
}

void Project::take(const proto::Frame& frame) {
    const auto message = proto::readFromHost(frame.payload);
    if (const auto* bad = std::get_if<proto::BadMessage>(&message))
        return finish(proto::rpcError(text("host_lost"), bad->problem, lookFirst()));
    if (const auto* response = std::get_if<proto::Response>(&message)) {
        if (!response->id)
            return;
        if (auto found = m_replies.extract(*response->id))
            found.mapped()(response->outcome);
        return;
    }
    const auto& [method, params] = std::get<proto::Notification>(message);
    if (method == u"progress") {
        const QJsonValue fraction = params.value(u"fraction");
        if (m_running && m_running->call.progress && params.value(u"id").toInteger() == m_runningId)
            m_running->call.progress(fraction.isDouble() ? std::optional(fraction.toDouble())
                                                         : std::nullopt,
                                     params.value(u"message").toString());
    } else if (method == u"session.file") {
        const QString path = params.value(u"path").toString();
        m_file = params.value(u"shown").toString();
        if (std::exchange(m_path, path) != path)
            emit moved(); // this can be the end
    } else if (method == u"session.detached") {
        m_isOwner = false; // a window has taken over
    } else if (method == u"session.closing") {
        // The last message. The host waits for this end to hang up.
        finish(m_isClosing ? closedHere()
                           : proto::rpcError(text("project_closed"),
                                             text("The project was closed by another program."),
                                             text("Open it again with project_open.")),
               Host::MustEnd);
    }
    // Others are about what an agent does not follow, or of a later version.
}

void Project::ping() {
    const std::int64_t id = m_lastId + 1;
    send(text("ping"), {}, [this, id](const Outcome&) {
        // An older one says nothing about now.
        if (id < m_answered)
            return;
        m_answered = id;
        m_patience.start(m_times.silent);
    });
}

// ---- End

void Project::lost() {
    if (m_over)
        return;
    // Its last words, such as why it closes, can still be there.
    readSocket();
    finish(m_isClosing ? closedHere()
                       : proto::rpcError(text("host_lost"),
                                         text("The project's process has ended."), lookFirst()),
           Host::MustEnd);
}

void Project::leave(const RpcError& why) {
    finish(why);
}

void Project::finish(const RpcError& why, Host host) {
    if (m_over)
        return;
    m_over = why;
    m_finder.reset();
    m_ping.stop();
    m_patience.stop();
    m_replies.clear();
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket.release()->deleteLater(); // this can be called by it
    }
    std::deque<Waiting> left = std::exchange(m_waiting, {});
    if (m_running)
        left.push_front(*std::exchange(m_running, std::nullopt));
    for (const Waiting& waiting : left)
        if (waiting.call.reply)
            waiting.call.reply(why);

    if (!m_isOwner)
        letGo();
    // Opening it again has to wait until the host has let go of the file.
    if (!m_process || m_process->state() == QProcess::NotRunning) {
        QMetaObject::invokeMethod(this, &Project::hostGone, Qt::QueuedConnection);
        return;
    }
    connect(m_process.get(), &QProcess::finished, this, &Project::hostGone, Qt::QueuedConnection);
    QTimer::singleShot(m_times.exit, this, [this, host] {
        if (!m_process)
            return;
        if (host == Host::MustEnd)
            return m_process->kill();
        // A window can have taken over just before this end hung up, and it has the changes.
        letGo();
        QMetaObject::invokeMethod(this, &Project::hostGone, Qt::QueuedConnection);
    });
}

// The project belongs to a window now, and its host must not end with this program. A QProcess
// kills what it has started, so this one stays until the host ends, or for ever.
void Project::letGo() {
    if (!m_process || m_process->state() == QProcess::NotRunning)
        return;
    QProcess* const left = m_process.release();
    left->disconnect(this);
    left->closeReadChannel(QProcess::StandardError);
    connect(left, &QProcess::finished, left, &QObject::deleteLater);
    // Never destroyed, but still pointed to, so that a leak check does not take it for a mistake.
    static QObject* const keeper = std::make_unique<QObject>().release();
    left->setParent(keeper);
}

void Project::hostGone() {
    if (m_process) {
        if (const QByteArray said = m_process->readAllStandardError(); !said.isEmpty())
            qWarning("The host of %ls wrote: %s", qUtf16Printable(m_path), said.constData());
        m_process->disconnect(this);
        m_process.release()->deleteLater();
    }
    if (const Reply closed = std::exchange(m_closed, {}))
        closed(QJsonObject{{text("value"), m_closedValue}});
    emit ended();
}

} // namespace hobel::mcp
