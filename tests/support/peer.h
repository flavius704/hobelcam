// SPDX-License-Identifier: EUPL-1.2
#pragma once

// A client of a host as the tests need it, and short ways to write JSON.
#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/registry.h"
#include "proto/view.h"
#include "support/work_timer.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace hobel::test {

using namespace hobel::proto;

// How long to wait for another program, in milliseconds. Only there to end a test that hangs.
inline constexpr int kPatience = kIsSanitized ? 100'000 : 20'000;

// For tests that start a host and only want it to come. With sanitizers and a busy computer that
// has taken longer than the time after which the program gives up.
inline FindTimes patientTimes() {
    FindTimes times;
    if (kIsSanitized) {
        times.total = std::chrono::seconds(50);
        times.hello = std::chrono::seconds(25);
    }
    return times;
}

inline QString str(const char* text) {
    return QString::fromLatin1(text);
}

// QJsonValue takes neither plain texts nor every kind of integer.
struct Json {
    template <typename T> Json(const T& v) {
        if constexpr (std::is_convertible_v<T, const char*>)
            value = str(v);
        else if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>)
            value = qint64(v);
        else
            value = v;
    }
    QJsonValue value;
};

inline QJsonObject obj(std::initializer_list<std::pair<const char*, Json>> values) {
    QJsonObject o;
    for (const auto& [k, v] : values)
        o.insert(QLatin1String(k), v.value);
    return o;
}

// A client that writes what it is told, also what no good client would.
class Peer {
public:
    explicit Peer(std::unique_ptr<QLocalSocket> socket) : m_socket(std::move(socket)) {}
    explicit Peer(HostConnection found)
        : hello(found.hello), record(found.host), process(std::move(found.process)),
          m_socket(std::move(found.socket)), m_reader(found.reader), m_rest(found.rest) {}
    // A host whose owner leaves has to end by itself.
    ~Peer() {
        m_socket->abort();
        if (process && process->state() != QProcess::NotRunning &&
            !process->waitForFinished(kPatience))
            qFatal("The host goes on without its owner");
    }
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;

    HelloReply hello;
    HostRecord record;
    std::unique_ptr<QProcess> process;

    std::map<std::int64_t, Response> replies;
    std::optional<Response> withoutId;
    std::deque<Notification> notifications;
    // The order in which everything came: ids of replies and names of notifications.
    QStringList order;
    ViewReader view;
    std::vector<std::int64_t> revisions; // of the views, as they came
    int fullViews = 0;
    bool holdsBack = false; // does not read

    QLocalSocket& socket() { return *m_socket; }
    bool isConnected() const { return m_socket->state() == QLocalSocket::ConnectedState; }
    std::int64_t lastId() const { return m_id; }

    void pump() {
        if (holdsBack)
            return;
        m_rest += m_socket->readAll();
        QByteArrayView left = m_rest;
        while (!left.isEmpty())
            if (const auto frame = m_reader.read(left))
                take(*frame);
        m_rest.clear();
        if (!m_reader.problem().isEmpty())
            qFatal("%ls", qUtf16Printable(m_reader.problem()));
    }

    template <typename Condition> bool until(Condition condition, int ms = kPatience) {
        // QTest::qWaitFor() sleeps between two looks. A long message then comes in pieces of the
        // size of the system's buffer, one in ten milliseconds, and on macOS that is 8 KiB.
        QTimer look;
        look.start(10);
        const QDeadlineTimer end(ms);
        while (true) {
            pump();
            if (condition())
                return true;
            if (end.hasExpired())
                return false;
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
    }

    void raw(const QByteArray& payload) {
        m_socket->write(*frameBytes(FrameKind::Message, payload));
        m_socket->flush();
    }
    std::int64_t send(const char* method, const QJsonObject& params = {}) {
        raw(*requestPayload({++m_id, str(method), params}));
        return m_id;
    }
    std::int64_t sendCommand(const char* name, const QJsonObject& args = {},
                             QJsonObject controls = {}) {
        controls.insert(str("name"), str(name));
        controls.insert(str("args"), args);
        return send("command", controls);
    }
    Response reply(std::int64_t id) {
        if (!until([&] { return replies.contains(id); }))
            return {id, rpcError(str("no_reply"), str("No reply came."))};
        return replies.at(id);
    }
    // The result, or data with the code if it was refused.
    QJsonObject call(const char* method, const QJsonObject& params = {}) {
        return content(reply(send(method, params)));
    }
    QJsonObject command(const char* name, const QJsonObject& args = {},
                        const QJsonObject& controls = {}) {
        return content(reply(sendCommand(name, args, controls)));
    }
    static QJsonObject content(const Response& response) {
        if (const auto* error = std::get_if<RpcError>(&response.outcome))
            return error->data;
        return std::get<QJsonObject>(response.outcome);
    }

    // The next notification of this name, which is then taken out.
    std::optional<QJsonObject> next(const char* method, int ms = kPatience) {
        const auto find = [&] {
            return std::ranges::find(notifications, str(method), &Notification::method);
        };
        if (!until([&] { return find() != notifications.end(); }, ms))
            return std::nullopt;
        const QJsonObject params = find()->params;
        notifications.erase(find());
        return params;
    }
    bool has(const char* method) {
        return std::ranges::find(notifications, str(method), &Notification::method) !=
               notifications.end();
    }
    bool sees(std::int64_t revision) {
        return until([&] { return view.view() && view.view()->revision == revision; });
    }
    bool isClosed(int ms = kPatience) {
        return until([&] { return !isConnected(); }, ms);
    }

private:
    void take(const Frame& frame) {
        if (frame.kind == FrameKind::View)
            return see(view.chunk(frame.payload));
        const auto message = readFromHost(frame.payload);
        if (const auto* response = std::get_if<Response>(&message)) {
            order << (response->id ? QString::number(*response->id) : str("null"));
            if (!response->id)
                withoutId = *response;
            else if (!replies.emplace(*response->id, *response).second)
                qFatal("Two replies to one request");
        } else if (const auto* note = std::get_if<Notification>(&message)) {
            if (note->method == u"view.begin") {
                fullViews += note->params.value(str("base")).isNull() ? 1 : 0;
                see(view.begin(note->params));
            } else if (note->method == u"view.end") {
                see(view.end(note->params));
            } else {
                order << note->method;
                notifications.push_back(*note);
            }
        } else {
            qFatal("%ls", qUtf16Printable(std::get<BadMessage>(message).problem));
        }
    }
    void see(ViewReader::Step step) {
        if (step == ViewReader::Step::Malformed || step == ViewReader::Step::Gap)
            qFatal("A view that does not fit: %ls", qUtf16Printable(view.problem()));
        if (step == ViewReader::Step::Applied)
            revisions.push_back(view.view()->revision);
    }

    std::unique_ptr<QLocalSocket> m_socket;
    FrameReader m_reader{FrameReader::End::Client};
    QByteArray m_rest;
    std::int64_t m_id = 1;
};

inline QString codeOf(const QJsonObject& content) {
    return content.value(str("code")).toString();
}
inline std::int64_t revisionOf(const QJsonObject& content) {
    return content.value(str("revision")).toInteger(-1);
}
// The same, but -1 for a refusal, which carries a revision too.
inline std::int64_t doneAt(const QJsonObject& content) {
    return content.contains(str("code")) ? -1 : revisionOf(content);
}
inline QStringList textsOf(const QJsonValue& list) {
    QStringList all;
    for (const QJsonValue& v : list.toArray())
        all << v.toString();
    return all;
}

} // namespace hobel::test
