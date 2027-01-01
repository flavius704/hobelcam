// SPDX-License-Identifier: EUPL-1.2
#include "hobel/connection.h"

#include "proto/message.h"

#include <utility>

namespace hobel::host {
namespace {

// Also the most that a paused peer can make the host hold.
constexpr qint64 kReadBuffer = 1024 * 1024;
constexpr qint64 kReadAtOnce = 64 * 1024;

} // namespace

using proto::FrameKind;

Connection::Connection(doc::ClientId number, std::unique_ptr<QLocalSocket> socket,
                       const ConnectionLimits& limits, QObject* parent)
    : QObject(parent), m_number(number), m_limits(limits), m_socket(std::move(socket)) {
    m_socket->setParent(nullptr); // the server's until now
    m_socket->setReadBufferSize(kReadBuffer);
    connect(m_socket.get(), &QLocalSocket::readyRead, this, &Connection::read);
    connect(m_socket.get(), &QLocalSocket::bytesWritten, this, &Connection::sendViews);
    connect(m_socket.get(), &QLocalSocket::disconnected, this, &Connection::drop);
    for (QTimer* timer : {&m_hello, &m_partial}) {
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, &Connection::drop);
    }
    m_beforeView.setSingleShot(true);
    connect(&m_beforeView, &QTimer::timeout, this, [this] {
        m_hasWaited = true;
        sendViews();
    });
    m_hello.start(m_limits.hello);
}

void Connection::start() {
    if (m_socket->state() != QLocalSocket::ConnectedState)
        return drop();
    read();
}

void Connection::setPaused(bool paused) {
    m_isPaused = paused;
    if (paused)
        m_partial.stop();
    else
        read();
}

void Connection::read() {
    if (m_state == State::Finishing) {
        // Without room for more, its end would go unnoticed.
        m_socket->readAll();
        return;
    }
    // received() can lead back here, through setPaused().
    if (m_isReading)
        return;
    m_isReading = true;
    bool isNew = false;
    while (isOpen() && !m_isPaused) {
        if (m_rest.isEmpty()) {
            m_rest = m_socket->read(kReadAtOnce);
            if (m_rest.isEmpty())
                break;
            isNew = true;
        }
        QByteArrayView left = m_rest;
        const auto frame = m_reader.read(left);
        m_rest = left.toByteArray();
        if (!m_reader.problem().isEmpty()) {
            qWarning("Client %lld: %ls", static_cast<long long>(m_number),
                     qUtf16Printable(m_reader.problem()));
            drop();
        } else if (frame) {
            emit received(frame->payload);
        }
    }
    m_isReading = false;
    if (!isOpen() || m_isPaused || !m_reader.isPartial())
        m_partial.stop();
    else if (isNew || !m_partial.isActive())
        m_partial.start(m_limits.partial);
}

void Connection::drop() {
    if (m_state == State::Closed)
        return;
    m_state = State::Closed;
    m_hello.stop();
    m_partial.stop();
    m_isSubscribed = false;
    m_waiting.clear();
    m_view.reset();
    m_shown.reset();
    m_socket->abort();
    QMetaObject::invokeMethod(this, &Connection::closed, Qt::QueuedConnection);
}

void Connection::finish() {
    if (m_state != State::Open)
        return;
    m_state = State::Finishing;
    m_hello.stop();
    m_partial.stop();
    m_isSubscribed = false;
    m_waiting.clear();
    m_view.reset();
    QTimer::singleShot(m_limits.goodbye, this, &Connection::drop);
    // Hanging up here would lose the last messages for a peer that writes, such as a ping, before
    // it reads them.
    read();
}

void Connection::send(const QByteArray& payload) {
    if (isOpen())
        write(FrameKind::Message, payload);
}

void Connection::write(FrameKind kind, QByteArrayView payload) {
    const auto frame = proto::frameBytes(kind, payload);
    if (!frame || m_socket->write(*frame) != frame->size() ||
        m_socket->bytesToWrite() > m_limits.unsent) {
        qWarning("Client %lld does not read what it is sent.", static_cast<long long>(m_number));
        drop();
    }
}

void Connection::subscribe(proto::ProjectRevision now) {
    if (!isOpen())
        return;
    m_isSubscribed = true;
    m_shown.reset();
    m_view.reset();
    m_waiting.clear();
    m_waiting.push_back(std::move(now));
    sendViews();
}

void Connection::show(const proto::ProjectRevision& revision) {
    if (!m_isSubscribed)
        return;
    m_waiting.push_back(revision);
    if (m_waiting.size() > m_limits.waitingRevisions) {
        m_waiting.erase(m_waiting.begin(), m_waiting.end() - 1);
        m_shown.reset();
    }
    sendViews();
}

void Connection::sendViews() {
    while (isOpen() && m_isSubscribed) {
        if (!m_view) {
            // The beginning can be as large as a message, so nothing else is unsent then.
            if (m_waiting.empty() || m_socket->bytesToWrite() > 0)
                return;
            if (m_limits.beforeView.count() > 0 && !std::exchange(m_hasWaited, false)) {
                if (!m_beforeView.isActive())
                    m_beforeView.start(m_limits.beforeView);
                return;
            }
            if (!beginNextView())
                return;
        } else if (m_socket->bytesToWrite() >= m_limits.viewAhead) {
            return;
        } else if (const auto chunk = m_view->nextChunk()) {
            write(FrameKind::View, *chunk);
        } else {
            write(FrameKind::Message, m_view->end());
            m_view.reset();
        }
    }
}

// False if there is no view of it, which ends the subscription.
bool Connection::beginNextView() {
    proto::ProjectRevision next = std::move(m_waiting.front());
    m_waiting.pop_front();
    m_view = proto::ViewUpdate::between(m_shown ? &*m_shown : nullptr, next);
    if (!m_view) {
        m_isSubscribed = false;
        m_waiting.clear();
        m_shown.reset();
        const auto error = proto::notificationPayload(
            QStringLiteral("view.error"), {{QStringLiteral("code"), QStringLiteral("limit")},
                                           {QStringLiteral("revision"), qint64(next.number)}});
        write(FrameKind::Message, *error);
        return false;
    }
    m_shown = std::move(next);
    write(FrameKind::Message, m_view->begin());
    return true;
}

} // namespace hobel::host
