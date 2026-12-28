// SPDX-License-Identifier: EUPL-1.2
#include "shell/file_inbox.h"

#include "doc/system_path.h"
#include "proto/frame.h"
#include "proto/host_finder.h"
#include "proto/private_dir.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileOpenEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>

#include <memory>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace hobel::shell {

using namespace std::chrono_literals;

namespace {

constexpr auto kBetweenLooks = 5s;
const QLatin1StringView kReady("ready");
const QLatin1StringView kOpen("open");
const QLatin1StringView kTaken("taken");
const QLatin1StringView kToken("token");
const char* const kTokenVariable = "XDG_ACTIVATION_TOKEN";

QByteArray framed(const QJsonObject& object) {
    return proto::frameBytes(proto::FrameKind::Message,
                             QJsonDocument(object).toJson(QJsonDocument::Compact))
        .value_or(QByteArray());
}

// Nothing as long as a part is missing.
std::optional<QJsonObject> readObject(proto::FrameReader& reader, const QByteArray& bytes) {
    QByteArrayView left = bytes;
    while (!left.isEmpty())
        if (const auto frame = reader.read(left))
            return QJsonDocument::fromJson(frame->payload).object();
    return std::nullopt;
}

} // namespace

StartFiles startFiles(const QStringList& arguments, const char* const* asBytes) {
    const auto folder = doc::currentFolder();
    StartFiles result;
    for (const QString& argument : arguments) {
        // On Windows Qt takes the words from the system, and these need not be as many.
        const bool isText = !*asBytes || doc::isText(*asBytes++);
        if (isText && (folder || QDir::isAbsolutePath(argument)))
            result.files << QDir(folder.value_or(QString())).absoluteFilePath(argument);
        else
            result.refused << argument;
    }
    return result;
}

FileInbox::FileInbox(proto::Registry registry, QObject* parent)
    : QObject(parent), m_registry(std::move(registry)) {
    connect(&m_server, &QLocalServer::newConnection, this, &FileInbox::welcome);
    QCoreApplication::instance()->installEventFilter(this);
    m_timer.start(kBetweenLooks, Qt::VeryCoarseTimer, this);
}

FileInbox::~FileInbox() = default;

bool FileInbox::take() {
    // Someone may have removed the folder, as is done with old files.
    if (m_place && m_place->isInPlace() && m_server.isListening())
        return true;
    m_server.close();
    m_place.reset();
    const auto registry = m_registry.reopened();
    if (!registry)
        return false;
    auto lock = proto::PathLock::take(registry.value(), proto::ProjectPath::ofTheWindow());
    if (!lock)
        return false;
    m_place.emplace(std::move(lock).value());
    const auto address = m_place->address();
    if (address && proto::listenPrivately(m_server, address.value()) && !m_place->publish())
        return true;
    m_server.close();
    m_place.reset();
    return false;
}

void FileInbox::stop() {
    m_timer.stop();
    m_server.close();
    qDeleteAll(m_server.findChildren<QLocalSocket*>());
    m_place.reset();
}

void FileInbox::timerEvent(QTimerEvent* event) {
    if (event->timerId() == m_timer.timerId())
        take();
    else
        QObject::timerEvent(event);
}

bool FileInbox::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() != QEvent::FileOpen || watched != QCoreApplication::instance())
        return QObject::eventFilter(watched, event);
    if (const QString file = static_cast<QFileOpenEvent*>(event)->file(); !file.isEmpty())
        emit arrived({file}, {});
    return true;
}

void FileInbox::welcome() {
    while (QLocalSocket* const socket = m_server.nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        if (!proto::isPeerThisUser(socket->socketDescriptor())) {
            socket->abort();
            continue;
        }
        connect(socket, &QLocalSocket::readyRead, this,
                [this, socket,
                 reader = std::make_shared<proto::FrameReader>(proto::FrameReader::End::Host)] {
                    const auto told = readObject(*reader, socket->readAll());
                    if (!told && reader->problem().isEmpty())
                        return;
                    socket->disconnect(this);
                    QStringList files;
                    for (const QJsonValue& file :
                         told.value_or(QJsonObject()).value(kOpen).toArray())
                        files << file.toString();
                    if (!files.isEmpty())
                        socket->write(framed({{kTaken, true}}));
                    socket->disconnectFromServer();
                    if (!files.isEmpty())
                        emit arrived(files, told->value(kToken).toString());
                });
        socket->write(framed({{kReady, true}}));
    }
}

bool FileInbox::pass(const proto::Registry& registry, const QStringList& files,
                     std::chrono::milliseconds time) {
    const auto record = registry.find(proto::ProjectPath::ofTheWindow());
    if (!record || !record.value())
        return false;
    const auto address = registry.address(*record.value());
    if (!address || registry.checkSocket(address.value()))
        return false;
    const QByteArray message = framed({{kOpen, QJsonArray::fromStringList(files)},
                                       {kToken, qEnvironmentVariable(kTokenVariable)}});
    const QDeadlineTimer until(time);
    const auto left = [&until] { return int(until.remainingTime()); };
    QLocalSocket socket;
    socket.connectToServer(address.value());
    if (message.isEmpty() || !socket.waitForConnected(left()) ||
        !proto::isPeerThisUser(socket.socketDescriptor()))
        return false;
    proto::FrameReader reader(proto::FrameReader::End::Client);
    // It says one thing at a time and then waits, so nothing follows what is read here.
    const auto hears = [&](QLatin1StringView word) {
        while (true) {
            if (const auto said = readObject(reader, socket.readAll()))
                return said->value(word).toBool();
            if (!reader.problem().isEmpty() || !socket.waitForReadyRead(left()))
                return false;
        }
    };
    if (!hears(kReady))
        return false;
#ifdef Q_OS_WIN
    // Only the program that was just started may come to the front, or let another one do so.
    // Otherwise the window with the files would only blink in the task bar.
    if (ULONG window = 0; GetNamedPipeServerProcessId(HANDLE(socket.socketDescriptor()), &window))
        AllowSetForegroundWindow(window);
#endif
    socket.write(message);
    // If it is there but too busy to answer, it still gets to them.
    return hears(kTaken) || (until.hasExpired() && socket.state() == QLocalSocket::ConnectedState &&
                             socket.bytesToWrite() == 0);
}

} // namespace hobel::shell
