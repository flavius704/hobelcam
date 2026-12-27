// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/host_call.h"
#include "proto/host_finder.h"
#include "proto/message.h"

#include <QJsonObject>
#include <QObject>
#include <QTimer>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <variant>

namespace hobel::mcp {

// What a handle stands for: the connection to the host of one project (docs/protocol.md). It
// is not deleted before ended(), as that would kill a host that it started.
class Project : public QObject {
    Q_OBJECT
public:
    using Outcome = std::variant<QJsonObject, proto::RpcError>;
    using Reply = std::function<void(const Outcome&)>;
    using Progress = std::function<void(std::optional<double> fraction, const QString& message)>;

    struct Call {
        QString name;
        QJsonObject args;
        QJsonObject controls;
        Reply reply;
        Progress progress;
        bool changes = false; // whether the command is one that can change the project
    };

    // `program` is the path of `hobel`.
    Project(proto::Registry registry, proto::ProjectPath path, proto::Mode mode, QString program,
            cli::CallTimes times, QObject* parent);
    ~Project() override;

    // Starts a host and runs `loader` there, or joins the one that has the project open. The
    // answer is that of the host with the member "already_open". It comes when path() and file()
    // are right: a recovery can find that the project was saved elsewhere.
    void open(Call loader);

    // Calls run one after the other, in this order. Each gets one answer, unless it is
    // cancelled. The answer to project.close comes once the file is free again; its value says
    // whether the project is "closed" or goes on in another program. Gives a number for cancel().
    std::int64_t run(Call call);
    // A page of a list of the last call before it, see "result.ids" in docs/protocol.md.
    std::int64_t changedIds(const QJsonObject& page, Reply reply);
    // Takes a call back. Nothing more is heard of it. What it has changed already stays.
    void cancel(std::int64_t call);

    // Hangs up. Calls on their way are answered with `why`.
    void leave(const proto::RpcError& why);

    // The path all programs know the project by.
    const QString& path() const { return m_path; }
    // The same as spelled on the disk.
    const QString& file() const { return m_file; }
    // Why it cannot be used any more, or nothing.
    const std::optional<proto::RpcError>& over() const { return m_over; }

signals:
    void moved(); // the project has another path
    void ended(); // the last signal. over() says why

private:
    struct Waiting {
        std::int64_t number = 0;
        Call call; // of result.ids without a name, and with the page as the arguments
        bool leavesAfter = false;
    };

    void connected();
    void sendNext();
    void sendCommand(const Call& call, void (Project::*reply)(const Outcome&));
    std::int64_t add(Call call);
    std::int64_t send(const QString& method, const QJsonObject& params, Reply reply);
    void opened(const Outcome& outcome);
    void answered(const Outcome& outcome);
    void readSocket();
    void take(const proto::Frame& frame);
    void ping();
    void lost();
    // Whether a host that was started here has to end now, or may go on with a window.
    enum class Host { MayGoOn, MustEnd };
    void finish(const proto::RpcError& why, Host host = Host::MayGoOn);
    void letGo();
    void hostGone();

    proto::Registry m_registry;
    proto::ProjectPath m_start;
    proto::Mode m_mode;
    QString m_program;
    cli::CallTimes m_times;

    std::unique_ptr<proto::HostFinder> m_finder;
    std::unique_ptr<QProcess> m_process;
    std::unique_ptr<QLocalSocket> m_socket;
    proto::FrameReader m_frames{proto::FrameReader::End::Client};
    QByteArray m_rest;
    std::int64_t m_lastId = 1; // that of hello
    std::map<std::int64_t, Reply> m_replies;

    std::int64_t m_lastNumber = 0;
    std::deque<Waiting> m_waiting;
    std::optional<Waiting> m_running;
    std::int64_t m_runningId = 0;
    std::int64_t m_lastChange = 0; // the id of the last command that changed something

    std::optional<Outcome> m_opened; // the answer to open(), until the host says where the file is
    QString m_path;
    QString m_file;
    bool m_isOwner = false;
    bool m_isClosing = false; // as asked here, and granted
    Reply m_closed;           // answered when the host is gone
    QJsonObject m_closedValue;
    std::optional<proto::RpcError> m_over;

    QTimer m_ping;
    QTimer m_patience;
    std::int64_t m_answered = 0; // the newest ping
};

} // namespace hobel::mcp
