// SPDX-License-Identifier: EUPL-1.2
#include "shell/project_client.h"

#include <algorithm>
#include <utility>

namespace hobel::shell {
namespace {

constexpr qint64 kReadAtOnce = 256 * 1024;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QString loader(proto::Mode mode) {
    switch (mode) {
    case proto::Mode::Open:
        return text("project.open");
    case proto::Mode::New:
        return text("project.new");
    case proto::Mode::Recover:
        break;
    }
    return text("project.recover");
}

constexpr QStringView kSaveAs = u"project.save-as";

bool isHistory(const QString& name) {
    return name == u"project.undo" || name == u"project.redo";
}

// Whether it leaves the project and its files as they are.
bool isQuestion(const QString& name) {
    return name.startsWith(u"query.") || name.startsWith(u"selection.") ||
           name.startsWith(u"view.") || name == u"project.check" || name == u"project.info" ||
           name == u"project.history" || name == u"svg.copy";
}

// Whether a person would think of undoing it.
bool isStep(const QString& name) {
    if (name.startsWith(u"project."))
        return name == u"project.import" || name == u"project.batch";
    return !isQuestion(name);
}

} // namespace

ProjectClient::ProjectClient(proto::Registry registry, proto::ProjectPath path, proto::Mode mode,
                             QString program, ClientTimes times, QObject* parent)
    : QObject(parent), m_registry(std::move(registry)), m_start(std::move(path)), m_mode(mode),
      m_program(std::move(program)), m_times(times), m_path(m_start.shared()),
      m_shown(m_start.toPass()) {
    m_ping.setInterval(m_times.ping);
    connect(&m_ping, &QTimer::timeout, this, &ProjectClient::ping);
    m_patience.setSingleShot(true);
    connect(&m_patience, &QTimer::timeout, this, &ProjectClient::timeIsUp);
}

ProjectClient::~ProjectClient() {
    // They would call back.
    if (m_socket)
        m_socket->disconnect(this);
    if (m_process)
        m_process->disconnect(this);
}

ProjectClient::State ProjectClient::state() const {
    return m_isClosing && m_state != State::Ended ? State::Closing : m_state;
}

bool ProjectClient::isUntitled() const {
    return proto::ProjectPath::readUntitled(m_path).has_value();
}

bool ProjectClient::hasUnsaved() const {
    return m_seen > m_savedRevision.value_or(0);
}

std::vector<ProjectClient::Other> ProjectClient::others() const {
    std::vector<Other> all;
    for (const auto& [number, role] : m_clients) {
        Other other{number, role, {}};
        // The first is the one that runs, as numbers are given in that order.
        const auto activity = std::ranges::find_if(
            m_activities, [&](const auto& entry) { return entry.second.client == number; });
        if (activity != m_activities.end())
            other.command = activity->second.command;
        all.push_back(std::move(other));
    }
    return all;
}

// ---- Beginning

void ProjectClient::start(QJsonObject args) {
    m_startArgs = std::move(args);
    m_finder = std::make_unique<proto::HostFinder>(m_registry, m_start, proto::Role::Gui, m_mode,
                                                   m_program, m_times.find);
    // Later, as the finder must not be deleted while it emits.
    connect(m_finder.get(), &proto::HostFinder::found, this, &ProjectClient::connected,
            Qt::QueuedConnection);
    connect(
        m_finder.get(), &proto::HostFinder::failed, this,
        [this](const doc::Error& error) {
            m_finder.reset();
            m_error = error;
            finish(End::Failed);
        },
        Qt::QueuedConnection);
    m_finder->start();
}

void ProjectClient::connected() {
    if (!m_finder)
        return;
    proto::HostConnection found = m_finder->take();
    m_finder.reset();
    m_process = std::move(found.process);
    m_peer = std::move(found.peer);
    m_socket = std::move(found.socket);
    m_frames = std::move(found.reader);
    m_rest = std::move(found.rest);
    m_seen = found.hello.isReady ? found.hello.revision : 0;
    m_told = m_seen;
    connect(m_socket.get(), &QLocalSocket::readyRead, this, &ProjectClient::readSocket);
    connect(m_socket.get(), &QLocalSocket::disconnected, this, &ProjectClient::lost,
            Qt::QueuedConnection);

    m_ping.start();
    m_patience.start(m_times.silent);
    ping();
    if (found.hello.isReady) {
        loaded();
    } else {
        m_state = State::Loading;
        emit stateChanged();
        load();
    }
    readSocket();
    if (m_socket && m_socket->state() != QLocalSocket::ConnectedState)
        QMetaObject::invokeMethod(this, &ProjectClient::lost, Qt::QueuedConnection);
}

void ProjectClient::load() {
    const QString name = loader(m_mode);
    m_running = Waiting{name,
                        m_startArgs,
                        [this](const Outcome& outcome) {
                            if (const auto* error = std::get_if<proto::RpcError>(&outcome)) {
                                // Closing it is not a failure to open it.
                                if (m_isClosing)
                                    return;
                                m_error = {error->code(), error->message, error->hint(), {}, {},
                                           error->data};
                                finish(End::Failed);
                                return;
                            }
                            const QJsonObject value =
                                std::get<QJsonObject>(outcome).value(text("value")).toObject();
                            m_notes = value.value(text("notes")).toArray();
                            m_readOnly = value.value(text("read_only")).toString();
                            m_isRecovered = m_mode == proto::Mode::Recover;
                            m_interrupted = value.value(text("interrupted")).toString();
                            loaded();
                        },
                        {},
                        {}};
    m_runningId = send(text("command"), {{text("name"), name}, {text("args"), m_startArgs}},
                       [this](const Outcome& outcome) { finished(outcome); });
}

void ProjectClient::loaded() {
    m_state = State::Ready;
    subscribe();
    emit stateChanged();
}

void ProjectClient::subscribe() {
    send(text("view.subscribe"), {}, [this](const Outcome& outcome) {
        if (std::holds_alternative<QJsonObject>(outcome))
            m_reader.restart();
    });
}

// ---- Commands

std::int64_t ProjectClient::command(const QString& name, const QJsonObject& args, Reply reply,
                                    Controls controls) {
    return add({name, args, std::move(reply), {}, std::move(controls)});
}

std::int64_t ProjectClient::preview(const QString& name, const QJsonObject& args, Reply reply,
                                    Controls controls) {
    return add({name, args, std::move(reply), {}, std::move(controls), true});
}

void ProjectClient::cancel(std::int64_t command) {
    if (m_running && m_running->number == command) {
        if (state() == State::Ready)
            send(text("cancel"), {{text("id"), qint64(m_runningId)}}, [](const Outcome&) {});
        return;
    }
    // Also while the host is asked to close, as it may refuse.
    if (std::erase_if(m_waiting, [&](const Waiting& w) { return w.number == command; }) > 0)
        note(command, Asked::Fate::Missing);
    if (!isOccupied())
        emit unoccupied();
}

void ProjectClient::note(std::int64_t command, Asked::Fate fate) {
    const auto asked = std::ranges::find(m_asked, command, &Asked::number);
    if (asked == m_asked.end())
        return;
    asked->fate = fate;
    if (fate == Asked::Fate::Missing)
        asked->missingSince = m_lastCommand;
}

// The step that an undo or redo takes: as the person saw it when asking for it, or as the host
// has it now. Below zero for one from before all that was asked, and zero if there is none.
std::int64_t ProjectClient::stepFor(const Asked& history, By by) const {
    using Kind = Asked::Kind;
    using Fate = Asked::Fate;
    struct Steps {
        std::vector<std::int64_t> since;
        std::int64_t before = 0; // the newest of those from before
        std::int64_t take() {
            if (since.empty())
                return before == 0 ? 0 : std::exchange(before, before - 2);
            const std::int64_t last = since.back();
            since.pop_back();
            return last;
        }
    };
    Steps made{{}, -1};
    Steps undone{{}, -2};
    for (const Asked& each : m_asked) {
        if (each.number == history.number)
            break;
        // What was known to be missing by then is no part of what the person saw.
        const bool counts =
            by == By::Host ? each.fate == Fate::Done
                           : each.fate != Fate::Nothing && (each.fate != Fate::Missing ||
                                                            each.missingSince >= history.number);
        if (!counts)
            continue;
        if (each.kind == Kind::Step) {
            made.since.push_back(each.number);
            undone = {};
        } else if (each.kind == Kind::Undo) {
            if (const std::int64_t step = made.take())
                undone.since.push_back(step);
        } else if (const std::int64_t step = undone.take()) {
            made.since.push_back(step);
        }
    }
    return history.kind == Kind::Undo ? made.take() : undone.take();
}

bool ProjectClient::isMeantForAnother(std::int64_t history) const {
    const auto asked = std::ranges::find(m_asked, history, &Asked::number);
    return asked != m_asked.end() && asked->kind != Asked::Kind::Step &&
           stepFor(*asked, By::Person) != stepFor(*asked, By::Host);
}

// Behind a refused step or undo, those that directly follow it. Behind a refused saving, all that
// would take something from the state that was to be saved, whatever is in between.
bool ProjectClient::dropBehind(const Waiting& refused) {
    const bool isSaving = !isStep(refused.name) && !isHistory(refused.name);
    bool isDropping = false;
    for (auto at = m_waiting.begin(); at != m_waiting.end();) {
        const auto asked = std::ranges::find(m_asked, at->number, &Asked::number);
        const bool isMove = isHistory(at->name) && asked != m_asked.end();
        if (!isMove && !isSaving)
            break;
        // Zero stands for nothing to take. That changes nothing, and the host says so.
        const std::int64_t step = isMove && isSaving ? stepFor(*asked, By::Person) : 0;
        if (!isMove || (isSaving && (step == 0 || step > refused.number))) {
            ++at;
            continue;
        }
        note(at->number, Asked::Fate::Missing);
        at = m_waiting.erase(at);
        isDropping = true;
    }
    return isDropping;
}

ProjectClient::Seen ProjectClient::seenNow() {
    std::erase_if(m_seenThen, [](const auto& each) { return each.expired(); });
    Seen seen = std::make_shared<std::int64_t>(m_seen);
    m_seenThen.push_back(seen);
    return seen;
}

void ProjectClient::undo(Reply reply, Seen seen) {
    add({text("project.undo"), {}, std::move(reply), seen ? std::move(seen) : seenNow(), {}});
}

void ProjectClient::redo(Reply reply, Seen seen) {
    add({text("project.redo"), {}, std::move(reply), seen ? std::move(seen) : seenNow(), {}});
}

std::int64_t ProjectClient::add(Waiting waiting) {
    if (state() != State::Ready)
        return 0;
    const std::int64_t number = ++m_lastCommand;
    waiting.number = number;
    if (isHistory(waiting.name))
        m_asked.push_back(
            {number, waiting.name == u"project.undo" ? Asked::Kind::Undo : Asked::Kind::Redo});
    else if (!waiting.isPreview && isStep(waiting.name))
        m_asked.push_back({number, Asked::Kind::Step});
    m_waiting.push_back(std::move(waiting));
    sendNext();
    return number;
}

void ProjectClient::sendNext() {
    // The host takes one at a time from each client.
    if (m_running || state() != State::Ready)
        return;
    bool isDropping = false;
    for (; !m_waiting.empty() && isMeantForAnother(m_waiting.front().number); isDropping = true) {
        note(m_waiting.front().number, Asked::Fate::Missing);
        m_waiting.pop_front();
    }
    if (m_waiting.empty()) {
        // From here on the person sees what there is.
        m_asked.clear();
        if (isDropping)
            emit historyDropped();
        return;
    }
    m_running = std::move(m_waiting.front());
    m_waiting.pop_front();
    QJsonObject params = m_running->controls ? m_running->controls() : QJsonObject();
    params.insert(text("name"), m_running->name);
    params.insert(text("args"), m_running->args);
    if (m_running->seen)
        params.insert(text("if_revision"), qint64(*m_running->seen));
    if (m_running->isPreview)
        params.insert(text("dry_run"), true);
    m_runningId =
        send(text("command"), params, [this](const Outcome& outcome) { finished(outcome); });
    if (isDropping)
        emit historyDropped();
}

void ProjectClient::finished(const Outcome& outcome) {
    const Waiting done = *std::exchange(m_running, std::nullopt);
    Asked::Fate fate = Asked::Fate::Missing;
    if (const auto* result = std::get_if<QJsonObject>(&outcome)) {
        const std::int64_t revision = result->value(text("revision")).toInteger();
        bool hasIds = false;
        for (const char* list : {"created", "changed", "deleted"})
            hasIds = hasIds || !result->value(text(list)).toArray().isEmpty();
        // Moving a sheet lists nothing. But what others do is told before this if it was done
        // before, so that a revision nobody told of is of this command.
        const bool hasChanged = hasIds || (!done.isPreview && revision > m_told);
        if (!done.isPreview)
            m_told = std::max(m_told, revision);
        fate = hasChanged || isHistory(done.name) ? Asked::Fate::Done : Asked::Fate::Nothing;
        if (done.name == u"project.undo" && !done.isPreview)
            emit undone(revision);
        if (done.name == kSaveAs) {
            m_mayHaveMoved = true; // until session.file
            m_movesTo = done.args.value(text("path")).toString();
        }
        // If this was the next revision, nobody else made one in between, and nothing unseen
        // is in it. A preview makes none: its revision may be one by somebody else.
        if (hasChanged && !done.isPreview) {
            if (revision == m_seen + 1)
                see(revision);
            for (const auto& each : m_seenThen)
                if (const Seen seen = each.lock(); seen && revision == *seen + 1)
                    *seen = revision;
        }
    } else if (std::get<proto::RpcError>(outcome).code() == u"no_history") {
        fate = Asked::Fate::Nothing;
    }
    note(done.number, fate);
    const bool isDropping = fate == Asked::Fate::Missing && !done.isPreview &&
                            !isQuestion(done.name) && dropBehind(done);
    if (done.reply)
        done.reply(outcome);
    if (isDropping)
        emit historyDropped();
    sendNext();
    if (!isOccupied())
        emit unoccupied();
}

bool ProjectClient::isOccupied() const {
    const auto isWork = [](const Waiting& each) {
        return !each.isPreview && (!isQuestion(each.name) || each.name == u"svg.copy");
    };
    return (m_running && isWork(*m_running)) || std::ranges::any_of(m_waiting, isWork);
}

void ProjectClient::close(const QJsonObject& args, Reply refused,
                          std::optional<std::int64_t> ifRevision, Reply agreed) {
    if (m_state == State::Finding) {
        m_finder.reset();
        finish(End::Closed);
        return;
    }
    if (m_isClosing || m_state == State::Ended)
        return;
    m_isClosing = true;
    emit stateChanged();
    QJsonObject params{{text("name"), text("project.close")}, {text("args"), args}};
    if (ifRevision)
        params.insert(text("if_revision"), qint64(*ifRevision));
    send(text("command"), params,
         [this, refused = std::move(refused), agreed = std::move(agreed)](const Outcome& outcome) {
             // Otherwise the host says next that it is closing.
             if (!std::holds_alternative<proto::RpcError>(outcome)) {
                 m_isClosed = true;
                 if (agreed)
                     agreed(outcome);
                 return;
             }
             m_isClosing = false;
             emit stateChanged();
             refused(outcome);
             sendNext();
         });
}

// ---- Messages

std::int64_t ProjectClient::send(const QString& method, const QJsonObject& params, Reply reply) {
    const std::int64_t id = ++m_lastId;
    m_replies[id] = std::move(reply);
    const auto payload = proto::requestPayload({id, method, params});
    const auto bytes =
        payload ? proto::frameBytes(proto::FrameKind::Message, *payload) : std::nullopt;
    if (bytes) {
        m_socket->write(*bytes);
        return id;
    }
    // Only an argument that is far too long, or half a character in a name, leads here.
    QMetaObject::invokeMethod(
        this,
        [this, id] {
            if (auto found = m_replies.extract(id))
                found.mapped()(proto::rpcError(text("limit"), tr("This is too much at once.")));
        },
        Qt::QueuedConnection);
    return id;
}

void ProjectClient::readSocket() {
    while (m_socket && m_state != State::Ended) {
        if (m_rest.isEmpty())
            m_rest = m_socket->read(kReadAtOnce);
        if (m_rest.isEmpty())
            return;
        // Taken out first: what a frame leads to can end up here again.
        const QByteArray arrived = std::exchange(m_rest, {});
        QByteArrayView left = arrived;
        const auto frame = m_frames.read(left);
        m_rest = left.toByteArray();
        if (!m_frames.problem().isEmpty()) {
            qWarning("The host of %ls: %ls", qUtf16Printable(m_shown),
                     qUtf16Printable(m_frames.problem()));
            return finish(End::Crashed);
        }
        if (frame)
            take(*frame);
    }
}

void ProjectClient::take(const proto::Frame& frame) {
    if (frame.kind == proto::FrameKind::View)
        return takeView(m_reader.chunk(frame.payload));
    const auto message = proto::readFromHost(frame.payload);
    if (const auto* response = std::get_if<proto::Response>(&message)) {
        if (!response->id)
            return;
        if (auto found = m_replies.extract(*response->id); found && found.mapped())
            found.mapped()(response->outcome);
    } else if (const auto* notification = std::get_if<proto::Notification>(&message)) {
        takeNotification(*notification);
    } else {
        qWarning("The host of %ls: %ls", qUtf16Printable(m_shown),
                 qUtf16Printable(std::get<proto::BadMessage>(message).problem));
        finish(End::Crashed);
    }
}

void ProjectClient::takeNotification(const proto::Notification& notification) {
    const QString& method = notification.method;
    const QJsonObject& params = notification.params;
    if (method == u"view.begin") {
        takeView(m_reader.begin(params));
    } else if (method == u"view.end") {
        takeView(m_reader.end(params));
    } else if (method == u"progress") {
        if (m_running && params.value(text("id")).toInteger() == m_runningId)
            emit progress(params.value(text("fraction")).toDouble(-1.0),
                          params.value(text("message")).toString());
    } else if (method == u"session.file") {
        m_path = params.value(text("path")).toString();
        m_shown = params.value(text("shown")).toString();
        const QJsonValue saved = params.value(text("saved_revision"));
        m_savedRevision =
            saved.isDouble() ? std::optional<std::int64_t>(saved.toInteger()) : std::nullopt;
        m_mayHaveMoved = false;
        m_movesTo.clear();
        emit fileChanged();
    } else if (method == u"session.clients") {
        m_clients.clear();
        for (const QJsonValue& client : params.value(text("clients")).toArray())
            m_clients[client[text("client")].toInteger()] = client[text("role")].toString();
        emit othersChanged();
    } else if (method == u"activity.queued" || method == u"activity.started") {
        m_activities[params.value(text("activity")).toInteger()] = {
            params.value(text("client")).toInteger(), params.value(text("command")).toString(),
            params.value(text("dry_run")).toBool()};
        emit othersChanged();
    } else if (method == u"activity.ended") {
        const auto ended = m_activities.extract(params.value(text("activity")).toInteger());
        m_told = std::max<std::int64_t>(m_told, params.value(text("revision")).toInteger());
        if (ended && ended.mapped().command == u"project.undo" && !ended.mapped().isPreview &&
            params.value(text("outcome")).toString() == u"done")
            emit undone(params.value(text("revision")).toInteger());
        if (ended && ended.mapped().command == kSaveAs)
            m_mayHaveMoved = true; // until session.file
        emit othersChanged();
    } else if (method == u"selection.changed") {
        emit selectionAnnounced(params.value(text("generation")).toInteger(),
                                params.value(text("revision")).toInteger());
    } else if (method == u"session.closing") {
        // The last message. The host waits for this end to hang up.
        finish(End::Closed);
    }
    // Others are of a later version, or about what this window does not show yet.
}

void ProjectClient::takeView(proto::ViewReader::Step step) {
    using Step = proto::ViewReader::Step;
    if (step == Step::Gap) {
        subscribe();
    } else if (step == Step::Malformed) {
        qWarning("The host of %ls: %ls", qUtf16Printable(m_shown),
                 qUtf16Printable(m_reader.problem()));
        finish(End::Crashed);
    } else if (step == Step::Applied) {
        m_told = std::max(m_told, m_reader.view()->revision);
        see(std::max(m_seen, m_reader.view()->revision));
        emit viewChanged();
    }
}

void ProjectClient::see(std::int64_t revision) {
    const bool hadUnsaved = hasUnsaved();
    m_seen = revision;
    if (hasUnsaved() != hadUnsaved)
        emit fileChanged();
}

// ---- Signs of life

void ProjectClient::ping() {
    const std::int64_t id = m_lastId + 1;
    send(text("ping"), {}, [this, id](const Outcome&) { answered(id); });
}

void ProjectClient::answered(std::int64_t ping) {
    // An older one says nothing about now.
    if (ping < m_answered)
        return;
    m_answered = ping;
    m_patience.start(m_times.silent);
    setSilent(false);
}

void ProjectClient::timeIsUp() {
    // If it was this window that did not get to run, the answers are there already.
    if (m_socket && m_socket->waitForReadyRead(0) && m_patience.isActive())
        return;
    if (m_socket)
        setSilent(true);
}

void ProjectClient::waitLonger() {
    m_patience.start(m_times.silent);
    setSilent(false);
}

void ProjectClient::setSilent(bool isSilent) {
    if (std::exchange(m_isSilent, isSilent) != isSilent)
        emit silentChanged();
}

// ---- End

void ProjectClient::stop() {
    if (m_state == State::Ended)
        return;
    m_finder.reset();
    if (m_process)
        m_process->kill();
    else if (m_peer && !m_peer->kill())
        qWarning("The host of %ls could not be stopped.", qUtf16Printable(m_shown));
    finish(End::Stopped);
}

void ProjectClient::lost() {
    if (m_state == State::Ended)
        return;
    // Its last words, such as why it closes, can still be there.
    readSocket();
    // Dying is no answer to being asked to close: there can be changes that are in no file, and
    // a save that was to come first may not have taken place.
    finish(m_isClosed ? End::Closed : End::Crashed);
}

void ProjectClient::finish(End end) {
    if (m_state == State::Ended)
        return;
    m_state = State::Ended;
    m_end = end;
    if (m_running && m_running->name == kSaveAs) {
        m_mayHaveMoved = true;
        m_movesTo = m_running->args.value(text("path")).toString();
    }
    m_mayHaveMoved = m_mayHaveMoved || std::ranges::any_of(m_activities, [](const auto& entry) {
                         return entry.second.command == kSaveAs;
                     });
    m_ping.stop();
    m_patience.stop();
    m_replies.clear();
    m_waiting.clear();
    m_asked.clear();
    m_running.reset();
    m_clients.clear();
    m_activities.clear();
    m_isSilent = false;
    m_peer.reset(); // it is only certain while connected
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket.release()->deleteLater(); // this can be called by it
    }
    const auto tell = [this] {
        if (m_process) {
            if (const QByteArray said = m_process->readAllStandardError(); !said.isEmpty())
                qWarning("The host of %ls wrote: %s", qUtf16Printable(m_shown), said.constData());
            m_process->disconnect(this);
            m_process.release()->deleteLater();
        }
        emit stateChanged();
    };
    // Reopening has to wait until the host has let go of the file.
    if (!m_process || m_process->state() == QProcess::NotRunning) {
        QMetaObject::invokeMethod(this, tell, Qt::QueuedConnection);
        return;
    }
    connect(m_process.get(), &QProcess::finished, this, tell, Qt::QueuedConnection);
    QTimer::singleShot(m_times.exit, this, [this] {
        if (m_process)
            m_process->kill();
    });
}

} // namespace hobel::shell
