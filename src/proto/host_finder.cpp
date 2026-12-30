// SPDX-License-Identifier: EUPL-1.2
#include "proto/host_finder.h"

#include "proto/message.h"
#include "proto/private_dir.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLocalServer>

#include <algorithm>
#include <utility>

namespace hobel::proto {
namespace {

constexpr qsizetype kLongestStory = 4000;

QString translated(const char* text) {
    return QCoreApplication::translate("Protocol", text);
}

doc::Error busy() {
    return {QStringLiteral("busy"),
            translated("Another program is using the project."),
            translated("Try again."),
            {}};
}

// The same code, since the project may be free in a moment, but there is no other program to look
// for.
doc::Error tooSlow() {
    return {QStringLiteral("busy"),
            translated("The project takes too long to start."),
            translated("Try again."),
            {}};
}

// One that this program has started itself is ended with the search, so there is none to stop.
doc::Error silent(std::int64_t process, bool isStartedHere) {
    if (isStartedHere)
        return {QStringLiteral("host_silent"),
                translated("The project was started, but does not answer."),
                translated("Try again."),
                {}};
    return {QStringLiteral("host_silent"),
            translated("The project is open, but its host does not answer."),
            translated("Wait, or stop the process \"hobel\" with the number %1.").arg(process),
            {}};
}

doc::Error alreadyOpen(const ProjectPath& path) {
    return {QStringLiteral("already_exists"),
            translated("\"%1\" exists or is being created by another program.").arg(path.toPass()),
            {},
            QStringLiteral("path")};
}

doc::Error otherVersion(const QString& detail) {
    return {QStringLiteral("version"),
            translated("The project is open in another version of HobelCAM.") + detail,
            translated("Close it there first."),
            {}};
}

doc::Error hostFailed(const QString& story) {
    return {QStringLiteral("host_failed"),
            story.isEmpty() ? translated("The project host could not be started.")
                            : translated("The project host ended: %1").arg(story),
            {},
            {}};
}

struct Greeted {
    QString instance;
    int major = 0;
    HelloReply reply;
};

// Nothing if it is no answer to a hello. Members this version does not know are ignored.
std::optional<Greeted> readHello(const QJsonObject& result) {
    const auto number = [&](QStringView name) -> std::optional<std::int64_t> {
        const QJsonValue value = result.value(name);
        const std::int64_t whole = value.toInteger(-1);
        return value.isDouble() && whole >= 0 ? std::optional(whole) : std::nullopt;
    };
    const auto major = number(u"major");
    const auto minor = number(u"minor");
    const auto revision = number(u"revision");
    const QString state = result.value(u"state").toString();
    if (!major || !minor || *major > 1000000 || *minor > 1000000 || !revision ||
        !result.value(u"owner").isBool() || !result.value(u"instance").isString() ||
        (state != u"ready" && state != u"empty"))
        return std::nullopt;
    return Greeted{result.value(u"instance").toString(), int(*major),
                   HelloReply{std::min(int(*minor), kMinor), *revision, state == u"ready",
                              result.value(u"owner").toBool()}};
}

} // namespace

QString roleName(Role role) {
    switch (role) {
    case Role::Gui:
        return QStringLiteral("gui");
    case Role::Cli:
        return QStringLiteral("cli");
    case Role::Mcp:
        break;
    }
    return QStringLiteral("mcp");
}

QString modeName(Mode mode) {
    switch (mode) {
    case Mode::Open:
        return QStringLiteral("open");
    case Mode::New:
        return QStringLiteral("new");
    case Mode::Recover:
        break;
    }
    return QStringLiteral("recover");
}

HostFinder::HostFinder(Registry registry, ProjectPath path, Role role, Mode mode, QString program,
                       FindTimes times, QObject* parent)
    : QObject(parent), m_registry(std::move(registry)), m_path(std::move(path)), m_role(role),
      m_mode(mode), m_program(std::move(program)), m_times(times) {
    m_timer.setSingleShot(true);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &HostFinder::timeIsUp);
}

HostFinder::~HostFinder() {
    // Their signals must not reach an object that is half gone.
    if (m_socket)
        m_socket->disconnect(this);
    endCandidate();
}

void HostFinder::start() {
    if (m_state != State::Idle)
        return;
    m_deadline.setRemainingTime(m_times.total);
    // Not from here: the caller may connect to the signals after this.
    wait(State::Waiting, std::chrono::milliseconds(0));
}

void HostFinder::wait(State state, std::chrono::milliseconds time) {
    m_state = state;
    const auto left = std::chrono::milliseconds(m_deadline.remainingTime());
    m_timer.start(std::min(time, left));
}

void HostFinder::timeIsUp() {
    switch (m_state) {
    case State::Waiting:
        attempt();
        break;
    case State::Connecting:
        tryLater(true);
        break;
    case State::Greeting:
        // It has the lock and hangs, so starting another one would not help. If it has answered
        // or hung up before, and only the end of the search leaves it no time, it does not hang.
        if (!m_isCutShort || m_answered != m_record.instance)
            m_silent = m_record;
        tryLater(false);
        break;
    case State::Idle:
    case State::Done:
        break;
    }
}

void HostFinder::attempt() {
    if (m_deadline.hasExpired()) {
        if (m_silent)
            fail(silent(m_silent->pid, m_candidate && m_candidate->processId() == m_silent->pid));
        else
            fail(m_candidate && !m_hasOthers ? tooSlow() : busy());
        return;
    }
    auto registry = m_registry.reopened();
    if (!registry)
        return fail(registry.error());
    m_registry = std::move(registry).value();
    const auto record = m_registry.find(m_path);
    if (!record)
        return fail(record.error());
    if (!record.value()) {
        m_silent.reset();
        if (startCandidate())
            wait(State::Waiting, m_times.retry);
        return;
    }
    m_record = *record.value();
    if (m_silent && m_silent->instance != m_record.instance)
        m_silent.reset();
    const auto address = m_registry.address(m_record);
    if (!address)
        return fail(address.error());
    if (const auto error = m_registry.checkSocket(address.value()))
        return fail(*error);

    m_reader = FrameReader(FrameReader::End::Client);
    m_socket = std::make_unique<QLocalSocket>();
    connect(m_socket.get(), &QLocalSocket::connected, this, &HostFinder::greet);
    connect(m_socket.get(), &QLocalSocket::readyRead, this, &HostFinder::readReply);
    const auto lose = [this, socket = m_socket.get()] {
        if (socket != m_socket.get())
            return;
        if (m_state == State::Connecting) {
            tryLater(true);
        } else if (m_state == State::Greeting) {
            // Whoever hangs up does not hang.
            m_silent.reset();
            m_answered = m_record.instance;
            tryLater(false);
        }
    };
    // Queued: the first comes from within connectToServer(). Where a host hangs up, Windows only
    // says that the connection has ended, and other systems call it an error before.
    connect(m_socket.get(), &QLocalSocket::errorOccurred, this, lose, Qt::QueuedConnection);
    connect(m_socket.get(), &QLocalSocket::disconnected, this, lose, Qt::QueuedConnection);
    wait(State::Connecting, m_times.connect);
    m_socket->connectToServer(address.value());
}

void HostFinder::greet() {
    if (m_state != State::Connecting)
        return;
    if (!m_candidate || m_candidate->processId() != m_record.pid)
        m_hasOthers = true;
    if (!isPeerThisUser(m_socket->socketDescriptor()))
        return fail({QStringLiteral("unsafe_runtime_dir"),
                     translated("The project host belongs to another user."),
                     {},
                     {}});
    // Before hello. The answer then shows that the process held here is the host and still ran,
    // so its number was not another one's in between.
    m_peer = peerNumber(m_socket->socketDescriptor()) == m_record.pid
                 ? ForeignProcess::peer(m_socket->socketDescriptor())
                 : nullptr;
    QJsonObject params{{QStringLiteral("major"), kMajor},
                       {QStringLiteral("minor"), kMinor},
                       {QStringLiteral("role"), roleName(m_role)},
                       {QStringLiteral("instance"), m_record.instance},
                       {QStringLiteral("path"), m_path.shared()}};
    if (!m_starter.isEmpty())
        params.insert(QStringLiteral("starter"), m_starter);
    const auto payload = requestPayload({1, QStringLiteral("hello"), params});
    const auto frame = payload ? frameBytes(FrameKind::Message, *payload) : std::nullopt;
    if (!frame)
        return fail(hostFailed({}));
    m_isCutShort = std::chrono::milliseconds(m_deadline.remainingTime()) < m_times.hello;
    wait(State::Greeting, m_times.hello);
    m_socket->write(*frame);
}

void HostFinder::readReply() {
    if (m_state != State::Greeting)
        return;
    const QByteArray bytes = m_socket->readAll();
    QByteArrayView left = bytes;
    while (!left.isEmpty()) {
        if (const auto frame = m_reader.read(left)) {
            m_found.rest = left.toByteArray();
            return replyArrived(frame->payload);
        }
    }
    if (!m_reader.problem().isEmpty())
        fail(hostFailed(m_reader.problem()));
}

void HostFinder::replyArrived(const QByteArray& payload) {
    const auto message = readFromHost(payload);
    m_silent.reset();
    m_answered = m_record.instance;
    const auto* response = std::get_if<Response>(&message);
    if (!response || (response->id && *response->id != 1))
        return fail(hostFailed(translated("it does not speak the protocol.")));

    if (const auto* error = std::get_if<RpcError>(&response->outcome)) {
        const QString code = error->code();
        // A host with another starter: it is making or opening the same project.
        if (code == u"busy" && m_mode == Mode::New)
            return fail(alreadyOpen(m_path));
        // The project moved, was closed or closes. What the registry says next is newer.
        if (code == u"busy" || code == u"closing" || code == u"stale_instance" ||
            code == u"path_changed")
            return tryLater(false);
        if (code == u"version")
            return fail(otherVersion({}));
        return fail(hostFailed(error->message));
    }
    const auto greeted = readHello(std::get<QJsonObject>(response->outcome));
    if (!greeted)
        return fail(hostFailed(translated("it does not speak the protocol.")));
    if (greeted->major != kMajor)
        return fail(otherVersion({}));
    if (greeted->instance != m_record.instance)
        return tryLater(false);
    if (m_mode == Mode::New && greeted->reply.isReady)
        return fail(alreadyOpen(m_path));

    m_state = State::Done;
    m_timer.stop();
    m_socket->disconnect(this);
    // One that is not the host has lost the race and opened nothing.
    const std::int64_t host = peerNumber(m_socket->socketDescriptor()).value_or(m_record.pid);
    const bool isStartedHere = m_candidate && m_candidate->processId() == host;
    m_found.socket = std::move(m_socket);
    m_found.peer = std::move(m_peer);
    m_found.reader = m_reader;
    m_found.host = m_record;
    m_found.hello = greeted->reply;
    if (m_candidate) {
        m_candidate->disconnect(this);
        if (isStartedHere)
            m_found.process = std::move(m_candidate);
        else
            endCandidate();
    }
    emit found();
}

void HostFinder::tryLater(bool mayStart) {
    dropSocket();
    if (!mayStart || startCandidate())
        wait(State::Waiting, m_times.retry);
}

void HostFinder::dropSocket() {
    m_peer.reset();
    if (!m_socket)
        return;
    m_socket->disconnect(this);
    m_socket->abort();
    // This may have been called from one of its signals.
    m_socket.release()->deleteLater();
}

bool HostFinder::startCandidate() {
    if (m_candidate || m_program.isEmpty() || m_deadline.hasExpired())
        return true;
    // A name alone would be looked up in PATH, and one with "./" in the current directory.
    if (!QDir::isAbsolutePath(m_program)) {
        fail(hostFailed(translated("the path of the program is not absolute.")));
        return false;
    }
    m_starter = randomId();
    m_candidate = std::make_unique<QProcess>();
    connect(m_candidate.get(), &QProcess::finished, this, &HostFinder::candidateEnded);
    connect(
        m_candidate.get(), &QProcess::errorOccurred, this,
        [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart && m_state != State::Done && m_candidate)
                fail(hostFailed(m_candidate->errorString()));
        },
        Qt::QueuedConnection);
    m_candidate->setStandardInputFile(QProcess::nullDevice());
    m_candidate->setStandardOutputFile(QProcess::nullDevice());
    // It lives longer than this program's interest in where it was started.
    m_candidate->setWorkingDirectory(QDir::rootPath());
#ifdef Q_OS_UNIX
    // It can outlive this program, when a window takes over the project of an agent. Neither what
    // ends this program from its terminal, nor that nobody reads its errors any more, may end it.
    m_candidate->setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession |
                                          QProcess::UnixProcessFlag::IgnoreSigPipe);
#endif
    m_candidate->start(m_program, {QStringLiteral("host"), QStringLiteral("--path"),
                                   m_path.toPass(), QStringLiteral("--mode"), modeName(m_mode),
                                   QStringLiteral("--starter"), m_starter});
    return true;
}

void HostFinder::candidateEnded(int code, QProcess::ExitStatus status) {
    if (m_state == State::Done || !m_candidate)
        return;
    const QString story =
        QString::fromUtf8(m_candidate->readAllStandardError()).trimmed().right(kLongestStory);
    m_candidate->disconnect(this);
    m_candidate.release()->deleteLater();
    // It lost the race for the lock, so another host is there or was a moment ago.
    if (status == QProcess::NormalExit && code == 2) {
        m_hasOthers = true;
        return;
    }
    // Another program may have been faster than the check before the start.
    if (m_mode == Mode::New && !m_path.isUntitled() && QFileInfo::exists(m_path.file()))
        return fail(alreadyOpen(m_path));
    fail(hostFailed(story));
}

void HostFinder::endCandidate() {
    if (!m_candidate)
        return;
    m_candidate->disconnect(this);
    m_candidate->kill();
    // QProcess complains on the error output if it goes while the program still runs.
    m_candidate->waitForFinished(1000);
    m_candidate.reset();
}

void HostFinder::fail(doc::Error error) {
    m_state = State::Done;
    m_timer.stop();
    dropSocket();
    endCandidate();
    emit failed(error);
}

bool listenPrivately(QLocalServer& server, const QString& address) {
#ifdef Q_OS_WIN
    // Qt would add itself to a pipe that somebody else has under this name. Clients on other
    // computers it refuses by itself.
    if (isInUse(address.toStdWString()))
        return false;
#endif
    server.setSocketOptions(QLocalServer::UserAccessOption);
    return server.listen(address);
}

} // namespace hobel::proto
