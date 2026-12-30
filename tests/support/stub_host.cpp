// SPDX-License-Identifier: EUPL-1.2
// The least that is a project host: lock, record, socket and hello, without a project. How it
// misbehaves comes from the environment, since the arguments are those of the real one.
#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/registry.h"

#include <QCoreApplication>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <memory>
#include <utility>

using namespace hobel;
using namespace hobel::proto;

namespace {

int stop(const QString& why) {
    std::fprintf(stderr, "%s\n", why.toUtf8().constData());
    return 1;
}

QString argument(const QStringList& all, const QString& name) {
    const qsizetype at = all.indexOf(name);
    return at >= 0 ? all.value(at + 1) : QString();
}

doc::Result<ProjectPath> pathOf(const QString& text, const QString& mode) {
    if (const auto untitled = ProjectPath::readUntitled(text))
        return *untitled;
    return ProjectPath::of(text,
                           mode == u"new" ? ProjectPath::For::New : ProjectPath::For::Existing);
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    const QString mode = argument(arguments, QStringLiteral("--mode"));
    const QString starter = argument(arguments, QStringLiteral("--starter"));
    const QString text = argument(arguments, QStringLiteral("--path"));
    const QByteArray fault = qgetenv("HOBEL_STUB_FAULT");
    if (arguments.value(1) != u"host" || !isRandomId(starter))
        return stop(QStringLiteral("bad arguments"));
    if (fault == "fail")
        return stop(QStringLiteral("The disk is on fire – ąžuolas"));

    // One line for each start, so that a test can count them.
    QFile log(qEnvironmentVariable("HOBEL_STUB_LOG"));
    if (log.open(QIODevice::Append))
        log.write("start\n");
    log.close();
    // What happens around the answer to the command that loads the project.
    const QByteArray opening = qgetenv("HOBEL_STUB_OPENING");
    // Where a recovery has put the project.
    const QString movedTo = qEnvironmentVariable("HOBEL_STUB_MOVED");

    SocketRules rules = socketRules();
    if (qEnvironmentVariableIsSet("HOBEL_STUB_LONGEST")) {
        rules.longest = qEnvironmentVariable("HOBEL_STUB_LONGEST").toULongLong();
        rules.shortFolder = qEnvironmentVariable("HOBEL_STUB_SHORT").toStdString();
    }
    if (fault == "slow") // longer than any test looks for it
        QThread::sleep(60);
    const auto registry = Registry::open(qEnvironmentVariable("HOBEL_STUB_REGISTRY"), rules);
    if (!registry)
        return stop(registry.error().message);
    const auto path = pathOf(text, mode);
    if (!path)
        return stop(path.error().message);
    auto lock = PathLock::take(registry.value(), path.value());
    if (!lock)
        return lock.error().code == u"busy" ? 2 : stop(lock.error().message);
    const auto again = pathOf(text, mode);
    if (!again || !(again.value() == path.value()))
        return stop(QStringLiteral("The path changed"));

    Registration registration(std::move(lock).value());
    const auto address = registration.address();
    QLocalServer server;
    if (!address || !listenPrivately(server, address.value()))
        return stop(QStringLiteral("cannot listen"));

    bool hasStarter = false;
    bool isReady = false;
    bool isLoading = true;
    bool isAfterLoad = false; // the next ping is the first one after the load
    int clients = 0;
    QObject::connect(&server, &QLocalServer::newConnection, &app, [&] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            auto reader = std::make_shared<FrameReader>(FrameReader::End::Host);
            auto lastId = std::make_shared<std::int64_t>(0);
            auto isClient = std::make_shared<bool>(false);
            QObject::connect(socket, &QLocalSocket::disconnected, socket, [&, socket, isClient] {
                socket->deleteLater();
                if (*isClient && --clients == 0)
                    app.quit();
            });
            const auto read = [&, socket, reader, lastId, isClient] {
                const QByteArray bytes = socket->readAll();
                QByteArrayView left = bytes;
                while (!left.isEmpty()) {
                    const auto frame = reader->read(left);
                    if (!frame)
                        continue;
                    const auto message = readRequest(frame->payload, *lastId);
                    const auto* request = std::get_if<Request>(&message);
                    if (!request || fault == "silent")
                        continue;
                    *lastId = request->id;
                    const auto refuse = [&](const char* code) {
                        const auto error = errorPayload(
                            request->id,
                            rpcError(QString::fromLatin1(code), QStringLiteral("refused")),
                            std::nullopt);
                        socket->write(*frameBytes(FrameKind::Message, error));
                        socket->disconnectFromServer();
                    };
                    if (request->method == u"crash")
                        std::abort();
                    if (*isClient && !opening.isEmpty()) {
                        const auto notice = [&](const char* method) {
                            return *frameBytes(
                                FrameKind::Message,
                                *notificationPayload(
                                    QString::fromLatin1(method),
                                    {{QStringLiteral("path"), registration.path().shared()},
                                     {QStringLiteral("shown"), registration.path().toPass()}}));
                        };
                        if (request->method != u"ping" && log.open(QIODevice::Append))
                            log.write(request->method.toUtf8() + '\n');
                        log.close();
                        const bool isFirst =
                            request->method == u"command" && std::exchange(isLoading, false);
                        const auto moved = [&] {
                            return *frameBytes(
                                FrameKind::Message,
                                *notificationPayload(QStringLiteral("session.file"),
                                                     {{QStringLiteral("path"), movedTo},
                                                      {QStringLiteral("shown"), movedTo}}));
                        };
                        const auto refusal = [&](const char* code) {
                            return *frameBytes(FrameKind::Message,
                                               errorPayload(request->id,
                                                            rpcError(QString::fromLatin1(code),
                                                                     QStringLiteral("refused")),
                                                            std::nullopt));
                        };
                        const bool isSilent = (opening == "silent-loading" && !isLoading) ||
                                              (opening == "silent-loaded" && isAfterLoad);
                        if (isSilent)
                            continue;
                        if (isFirst && opening == "dies-loading")
                            std::_Exit(1);
                        if (isFirst && opening == "hangs-up-loading") {
                            socket->disconnectFromServer();
                            continue;
                        }
                        if (isFirst && opening == "closes-loading") {
                            socket->write(notice("session.closing"));
                            continue;
                        }
                        if (isFirst && opening == "error") {
                            socket->write(refusal("damaged"));
                            continue;
                        }
                        if (std::exchange(isAfterLoad, isFirst)) {
                            if (opening == "dies-at-ping")
                                std::_Exit(1);
                            if (opening == "closes-at-ping") {
                                socket->write(notice("session.closing"));
                                continue;
                            }
                            if (opening == "ping-refused") {
                                socket->write(refusal("internal"));
                                continue;
                            }
                            if (opening == "moved-at-ping")
                                socket->write(moved());
                            if (opening == "moved-last")
                                QTimer::singleShot(300, socket, [socket, bytes = moved()] {
                                    socket->write(bytes);
                                });
                        }
                        if (isFirst && (opening == "moved-before" || opening == "moved-twice"))
                            socket->write(opening == "moved-before" ? moved()
                                                                    : notice("session.file"));
                        if (isFirst && opening == "file-before")
                            socket->write(notice("session.file"));
                        const QJsonObject result{
                            {QStringLiteral("revision"), 0},
                            {QStringLiteral("value"),
                             request->method == u"command"
                                 ? QJsonObject{{QStringLiteral("path"),
                                                request->params.value(u"args")[u"path"]}}
                                 : QJsonObject()}};
                        const QByteArray answer =
                            *frameBytes(FrameKind::Message, *resultPayload(request->id, result));
                        // Slow but for the answer to the load. Messages still keep their order.
                        if (opening == "late" && !isFirst) {
                            QTimer::singleShot(500, socket,
                                               [socket, answer] { socket->write(answer); });
                            continue;
                        }
                        socket->write(answer);
                        if (!isFirst)
                            continue;
                        if (opening == "moved-after" || opening == "moved-twice")
                            socket->write(moved());
                        else if (opening == "late")
                            QTimer::singleShot(
                                500, socket,
                                [socket, bytes = notice("session.file")] { socket->write(bytes); });
                        else if (opening == "closing")
                            socket->write(notice("session.closing"));
                        else if (opening == "nonsense")
                            socket->write(*frameBytes(FrameKind::Message, "{\"no\":1}"));
                        else if (opening == "dies") {
                            socket->waitForBytesWritten();
                            std::_Exit(1);
                        }
                        continue;
                    }
                    const QJsonObject& params = request->params;
                    if (params.value(u"instance") != registration.record().instance)
                        return refuse("stale_instance");
                    if (params.value(u"path") != registration.path().shared())
                        return refuse("path_changed");
                    if (fault == "version")
                        return refuse("version");
                    const bool isStarter = params.value(u"starter") == starter;
                    if (!hasStarter && !isStarter)
                        return refuse("busy");
                    hasStarter = true;
                    *isClient = true;
                    ++clients;
                    QString instance = registration.record().instance;
                    if (fault == "impostor")
                        instance = randomId();
                    const QJsonObject result{
                        {QStringLiteral("major"), fault == "major" ? 2 : kMajor},
                        {QStringLiteral("minor"), 7},
                        {QStringLiteral("instance"), instance},
                        {QStringLiteral("revision"), isReady ? 5 : 0},
                        {QStringLiteral("state"),
                         isReady ? QStringLiteral("ready") : QStringLiteral("empty")},
                        {QStringLiteral("owner"), isStarter},
                        {QStringLiteral("later"), true}};
                    // As if the starter had loaded the project at once.
                    isReady = true;
                    QByteArray reply =
                        *frameBytes(FrameKind::Message, *resultPayload(request->id, result));
                    // Together with the reply, as it can happen on any connection.
                    if (opening != "no-file")
                        reply += *frameBytes(
                            FrameKind::Message,
                            *notificationPayload(
                                QStringLiteral("session.file"),
                                opening.isEmpty() ? QJsonObject()
                                                  : QJsonObject{{QStringLiteral("path"),
                                                                 registration.path().shared()},
                                                                {QStringLiteral("shown"),
                                                                 registration.path().toPass()}}));
                    socket->write(reply);
                }
            };
            QObject::connect(socket, &QLocalSocket::readyRead, socket, read);
            read();
        }
    });
    if (const auto error = registration.publish())
        return stop(error->message);
    // No test takes this long. Nothing stays behind if one is stopped.
    QTimer::singleShot(60000, &app, [] { QCoreApplication::exit(1); });
    return app.exec();
}
