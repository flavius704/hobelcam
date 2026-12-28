// SPDX-License-Identifier: EUPL-1.2
#include "hobel/host_call.h"

#include <QEventLoop>

#include <algorithm>
#include <optional>
#include <utility>

namespace hobel::cli {
namespace {

using proto::RpcError;

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

QString lookFirst() {
    return text("The command may have been carried out. Look at the project before you try "
                "again.");
}

} // namespace

doc::Result<std::unique_ptr<HostCall>> HostCall::connect(const proto::Registry& registry,
                                                         const proto::ProjectPath& path,
                                                         proto::Mode mode, const QString& program,
                                                         const CallTimes& times) {
    proto::HostFinder finder(registry, path, proto::Role::Cli, mode, program, times.find);
    QEventLoop loop;
    std::optional<doc::Error> error;
    // Queued, as the finder must not be deleted while it emits.
    QObject::connect(&finder, &proto::HostFinder::found, &loop, &QEventLoop::quit,
                     Qt::QueuedConnection);
    QObject::connect(
        &finder, &proto::HostFinder::failed, &loop,
        [&](const doc::Error& why) {
            error = why;
            loop.quit();
        },
        Qt::QueuedConnection);
    finder.start();
    loop.exec();
    if (error)
        return *error;
    return std::make_unique<HostCall>(finder.take(), times);
}

HostCall::Outcome HostCall::file() {
    Outcome answered = ask(text("ping"), {});
    if (std::holds_alternative<proto::RpcError>(answered))
        return answered;
    return m_file;
}

HostCall::Outcome HostCall::command(const QString& name, const QJsonObject& args,
                                    QJsonObject controls) {
    controls.insert(text("name"), name);
    controls.insert(text("args"), args);
    return ask(text("command"), controls);
}

HostCall::Outcome HostCall::ask(const QString& method, const QJsonObject& params) {
    if (m_isLost)
        return lost(text("The project's process has ended."));
    const std::int64_t id = ++m_lastId;
    if (!send(id, method, params))
        return proto::rpcError(text("limit"), text("This is too much at once."));

    QElapsedTimer sincePing, sinceAnswer;
    sincePing.start();
    sinceAnswer.start();
    std::int64_t answered = id; // the newest ping. Most answers come before one is needed.
    while (true) {
        if (m_host.rest.isEmpty())
            m_host.rest = m_host.socket->readAll();
        QByteArrayView left = m_host.rest;
        std::optional<Outcome> outcome;
        while (!left.isEmpty() && !outcome) {
            const auto frame = m_host.reader.read(left);
            if (!m_host.reader.problem().isEmpty())
                return lost(m_host.reader.problem());
            if (!frame || frame->kind != proto::FrameKind::Message)
                continue;
            auto message = proto::readFromHost(frame->payload);
            if (const auto* bad = std::get_if<proto::BadMessage>(&message))
                return lost(bad->problem);
            if (const auto* told = std::get_if<proto::Notification>(&message);
                told && told->method == u"session.file")
                m_file = told->params;
            auto* response = std::get_if<proto::Response>(&message);
            if (!response || !response->id)
                continue; // what other clients do is of no interest here
            if (*response->id == id) {
                outcome = std::move(response->outcome);
            } else if (*response->id > answered) {
                answered = *response->id;
                sinceAnswer.start();
            }
        }
        m_host.rest = left.toByteArray();
        if (outcome)
            return std::move(*outcome);

        if (m_host.socket->state() != QLocalSocket::ConnectedState) {
            if (m_host.socket->bytesAvailable() > 0)
                continue;
            return lost(text("The project's process ended before it answered."));
        }
        if (sincePing.durationElapsed() >= m_times.ping) {
            sincePing.start();
            send(++m_lastId, text("ping"), {});
        }
        if (sinceAnswer.durationElapsed() >= m_times.silent) {
            // If it was this program that did not get to run, the answer is there already.
            if (m_host.socket->waitForReadyRead(0))
                continue;
            m_isLost = true;
            return proto::rpcError(text("host_silent"),
                                   text("The project's process does not answer."), lookFirst());
        }
        const auto wait = std::min(m_times.ping - sincePing.durationElapsed(),
                                   m_times.silent - sinceAnswer.durationElapsed());
        const auto ms = std::chrono::ceil<std::chrono::milliseconds>(wait).count();
        m_host.socket->waitForReadyRead(int(std::max<std::int64_t>(ms, 1)));
    }
}

bool HostCall::send(std::int64_t id, const QString& method, const QJsonObject& params) {
    const auto payload = proto::requestPayload({id, method, params});
    const auto bytes =
        payload ? proto::frameBytes(proto::FrameKind::Message, *payload) : std::nullopt;
    if (!bytes)
        return false;
    m_host.socket->write(*bytes);
    m_host.socket->flush();
    return true;
}

HostCall::Outcome HostCall::lost(const QString& why) {
    m_isLost = true;
    return proto::rpcError(text("host_lost"), why, lookFirst());
}

QByteArray HostCall::leave() {
    m_host.peer.reset(); // it is only certain while connected
    m_host.socket->disconnectFromServer();
    if (m_host.socket->state() != QLocalSocket::UnconnectedState)
        m_host.socket->waitForDisconnected(int(m_times.exit.count()));
    if (!m_host.process)
        return {};
    // It holds the file until then, and the next command may be for the same one.
    if (m_host.process->state() != QProcess::NotRunning &&
        !m_host.process->waitForFinished(int(m_times.exit.count()))) {
        m_host.process->kill();
        m_host.process->waitForFinished(int(m_times.exit.count()));
    }
    return m_host.process->readAllStandardError();
}

} // namespace hobel::cli
