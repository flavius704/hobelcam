// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/result.h"
#include "proto/frame.h"
#include "proto/registry.h"

#include <QDeadlineTimer>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QTimer>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

class QLocalServer;

// From the path of a project to a connection with its host, which is started if there is none
// (docs/protocol.md, "Finding a host").
namespace hobel::proto {

enum class Role { Gui, Cli, Mcp };
enum class Mode { Open, New, Recover };
QString roleName(Role role); // gui, cli or mcp
QString modeName(Mode mode); // open, new or recover

struct HelloReply {
    int minor = 0; // the lower of both
    std::int64_t revision = 0;
    bool isReady = false; // or empty, and this client has to load the project
    bool isOwner = false;
};

struct HostConnection {
    std::unique_ptr<QLocalSocket> socket;
    FrameReader reader{FrameReader::End::Client};
    // Came after the reply and is not read yet. Goes through `reader` before anything else.
    QByteArray rest;
    HostRecord host;
    HelloReply hello;
    // The host, if it was started here. Destroying it kills it. Its error output is collected
    // until it is read.
    std::unique_ptr<QProcess> process;
    // The host again, whoever started it, to end it if it hangs. Null where the system cannot
    // name it for certain. To be dropped once the connection has ended.
    std::unique_ptr<ForeignProcess> peer;
};

struct FindTimes {
    std::chrono::milliseconds total{10000};
    std::chrono::milliseconds retry{100};
    std::chrono::milliseconds connect{1000};
    std::chrono::milliseconds hello{5000};
};

// Tries once. It has no use after found() or failed().
class HostFinder : public QObject {
    Q_OBJECT

public:
    // `program` is the absolute path of `hobel`. Without one no host is started.
    HostFinder(Registry registry, ProjectPath path, Role role, Mode mode, QString program,
               FindTimes times = {}, QObject* parent = nullptr);
    ~HostFinder() override;

    void start();

    // Once, after found().
    HostConnection take() { return std::move(m_found); }

signals:
    void found();
    // `busy` can be tried again. Others are `already_exists`, `version`, `host_failed` with what
    // the host wrote, `host_silent`, or what Registry refuses.
    void failed(const hobel::doc::Error& error);

private:
    enum class State { Idle, Waiting, Connecting, Greeting, Done };

    void attempt();
    void greet();
    void readReply();
    void replyArrived(const QByteArray& payload);
    void timeIsUp();
    bool startCandidate(); // false if that failed for good, and this may be gone
    void candidateEnded(int code, QProcess::ExitStatus status);
    // The connection is of no use. The next attempt starts from the record again.
    void tryLater(bool mayStart);
    void fail(doc::Error error);
    void dropSocket();
    void endCandidate();
    void wait(State state, std::chrono::milliseconds time);

    Registry m_registry;
    ProjectPath m_path;
    Role m_role;
    Mode m_mode;
    QString m_program;
    FindTimes m_times;

    State m_state = State::Idle;
    QDeadlineTimer m_deadline;
    QTimer m_timer;
    HostRecord m_record;
    std::unique_ptr<QLocalSocket> m_socket;
    FrameReader m_reader{FrameReader::End::Client};
    std::unique_ptr<QProcess> m_candidate;
    QString m_starter;
    std::optional<HostRecord> m_silent; // did not answer when it was last asked
    QString m_answered;                 // the last instance that did answer or hang up
    bool m_isCutShort = false;          // the hello, by the end of the search
    bool m_hasOthers = false;           // a host was met that was not started here
    std::unique_ptr<ForeignProcess> m_peer;
    HostConnection m_found;
};

// For a host: only this user can connect. The socket is ready for clients when this returns
// true. Publish the record after that.
bool listenPrivately(QLocalServer& server, const QString& address);

} // namespace hobel::proto
