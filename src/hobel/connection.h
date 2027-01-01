// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/item_changes.h"
#include "proto/frame.h"
#include "proto/view.h"

#include <QByteArray>
#include <QLocalSocket>
#include <QObject>
#include <QTimer>

#include <chrono>
#include <cstddef>
#include <deque>
#include <memory>
#include <optional>

namespace hobel::host {

struct ConnectionLimits {
    std::chrono::milliseconds hello{5000};
    std::chrono::milliseconds partial{10000}; // without another byte of a frame
    std::chrono::milliseconds goodbye{2000};  // to read the rest and hang up
    std::chrono::milliseconds beforeView{0};  // only tests wait here, for pictures that come late
    qint64 unsent = 16 * 1024 * 1024;
    // The next piece of a view waits until less than this is unsent, so that replies need
    // not queue behind a whole view.
    qint64 viewAhead = 1024 * 1024;
    // With more revisions than this to send, everything is sent once instead.
    std::size_t waitingRevisions = 32;
};

// The host's end of one connection: frames, time limits and the pace of the view. What the
// messages mean is the Host's business.
class Connection : public QObject {
    Q_OBJECT
public:
    Connection(doc::ClientId number, std::unique_ptr<QLocalSocket> socket,
               const ConnectionLimits& limits, QObject* parent = nullptr);

    // Never the same for two connections of a host.
    doc::ClientId number() const { return m_number; }
    // False once it is closed or about to be. Nothing is received after that.
    bool isOpen() const { return m_state == State::Open; }

    // Reads what has arrived already. Call it once received() is connected.
    void start();
    // The peer has said hello in time.
    void greeted() { m_hello.stop(); }
    // Until then received() is not emitted, and the peer has to wait with sending.
    void setPaused(bool paused);

    // A payload of at most kLargestMessage. Does nothing if it is not open.
    void send(const QByteArray& payload);

    // Everything as it is at this revision, then whatever show() gives. Begins anew if it was
    // called before.
    void subscribe(proto::ProjectRevision now);
    void show(const proto::ProjectRevision& revision);

    // Sends the rest, then waits for the peer to hang up, but not for long.
    void finish();

signals:
    void received(const QByteArray& payload);
    // Once, and never from within a call of the functions above.
    void closed();

private:
    enum class State { Open, Finishing, Closed };

    void read();
    void drop();
    void write(proto::FrameKind kind, QByteArrayView payload);
    void sendViews();
    bool beginNextView();

    doc::ClientId m_number;
    ConnectionLimits m_limits;
    std::unique_ptr<QLocalSocket> m_socket;
    State m_state = State::Open;
    bool m_isPaused = false;
    bool m_isReading = false;
    proto::FrameReader m_reader{proto::FrameReader::End::Host};
    QByteArray m_rest; // arrived while paused
    QTimer m_hello;
    QTimer m_partial;
    QTimer m_beforeView;
    bool m_hasWaited = false; // for the next view

    bool m_isSubscribed = false;
    std::deque<proto::ProjectRevision> m_waiting;
    // What the peer has, or will have once m_view is sent. Nothing before the first one.
    std::optional<proto::ProjectRevision> m_shown;
    std::optional<proto::ViewUpdate> m_view;
};

} // namespace hobel::host
