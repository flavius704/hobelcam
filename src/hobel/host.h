// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/connection.h"
#include "hobel/engine.h"
#include "hobel/job.h"
#include "proto/message.h"
#include "proto/registry.h"

#include <QLocalServer>
#include <QObject>
#include <QThreadPool>
#include <QTimer>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <variant>
#include <vector>

// One open project and everybody who works on it (docs/protocol.md). All of this runs in the
// main thread, which never waits for a command.
namespace hobel::host {

struct HostTimes {
    std::chrono::milliseconds starter{10000};
    std::chrono::milliseconds progress{900}; // at least once per second
    std::chrono::milliseconds registration{3000}; // between two looks whether it is in place
    ConnectionLimits connection;
};

struct HostSetup {
    proto::Mode mode = proto::Mode::Open;
    QString starter; // who has to come first
    Loader load;
    JournalFolder journals;
    HostTimes times;
};

class Host : public QObject {
    Q_OBJECT
public:
    // `commands` has to outlive it.
    Host(proto::Registration registration, const doc::Registry& commands, HostSetup setup);
    ~Host() override;

    // Clients can come from here on. Otherwise what was wrong.
    std::optional<doc::Error> open();

signals:
    // Everybody has been told and has left. The project stays locked until the Host is
    // destroyed.
    void ended(int exitCode);

private:
    enum class State {
        Empty,
        Loading,
        Ready,
        Ending, // project.close was accepted, but may still be refused
        Closing
    };

    // The complete lists of the last command, for result.ids.
    struct Kept {
        std::int64_t request = 0;
        std::int64_t revision = 0;
        doc::ChangedIds changes;
    };
    struct Client {
        std::unique_ptr<Connection> connection;
        std::optional<proto::Role> role; // once it has said hello
        std::int64_t lastRequest = 0;
        std::shared_ptr<Job> job; // queued or running
        std::optional<Kept> kept;
    };
    // The project.close of State::Ending.
    struct CloseCall {
        Job::Call call;
        bool saves = false;
        bool discards = false;
        State before = State::Ready; // where a refusal leads back to
    };
    using Outcome = std::variant<QJsonObject, proto::RpcError>;
    using Message = std::variant<proto::Request, proto::BadRequest>;

    // ---- Connections
    // Listens, unless it already does where others look for it, and publishes that.
    std::optional<doc::Error> beFound();
    // Someone may have removed the folder that others find this host in.
    void checkRegistration();
    void accept();
    void arrived(doc::ClientId number, const QByteArray& payload);
    void understood(doc::ClientId number, std::int64_t receipt, const Message& message);
    void left(doc::ClientId number);
    Client* find(doc::ClientId number);
    Client* gui();
    void reply(Client& client, std::int64_t request, const Outcome& outcome);
    void notify(Client& client, const QString& method, const QJsonObject& params);

    // ---- Requests
    void hello(Client& client, const proto::Request& request);
    std::optional<proto::RpcError> refuseHello(const QJsonObject& params) const;
    void command(Client& client, const proto::Request& request, std::int64_t receipt);
    std::variant<Job::Call, proto::RpcError> readCommand(const Client& client,
                                                         const QJsonObject& params) const;
    void closeProject(Client& client, const proto::Request& request, std::int64_t receipt);
    // Why it is refused, or nothing.
    std::optional<proto::RpcError> refuseClose(const Client& client,
                                               const doc::Arguments& arguments) const;
    Outcome cancel(const Client& client, const QJsonObject& params);
    Outcome resultIds(const Client& client, const QJsonObject& params) const;

    // ---- The queue
    void startNext();
    void finished(const Done& done);
    // For a command that was cancelled before it started.
    void endQueued(std::int64_t receipt);
    // The last thing that is said about a job, after the reply.
    void tellEnd(const Job& job, Done::Outcome outcome);
    void tellProgress();
    void tellActivity(Client& gui, const Job& job, bool isRunning);

    // ---- The session
    QJsonObject clientList(doc::ClientId without) const;
    void tellClients();
    QJsonObject file() const;
    void tellFile();
    bool hasUnsaved() const;
    QJsonObject whatCloseLoses(doc::ClientId without) const;
    void cancelAll();
    void continueEnding();
    void close(const QString& reason, int exitCode);
    void continueClosing();

    // The engine's while a command runs. The host keeps what it needs of it.
    std::optional<proto::Registration> m_registration;
    proto::ProjectPath m_path;
    const QString m_instance;
    const doc::Registry& m_commands;
    HostSetup m_setup;

    State m_state = State::Empty;
    std::int64_t m_revision = 0;
    std::optional<std::int64_t> m_savedRevision;
    proto::ProjectRevision m_current;
    std::int64_t m_window = 0; // grows with each window that attaches
    std::int64_t m_generation = 0;
    QString m_reason; // for closing
    int m_exitCode = 0;
    std::optional<CloseCall> m_closeCall;
    bool m_hasSaidGoodbye = false;

    QLocalServer m_server;
    QTimer m_starterTimer;
    QTimer m_progressTimer;
    QTimer m_registrationTimer;
    bool m_isLost = false; // nobody finds this host, and that has been said

    std::map<doc::ClientId, Client> m_clients;
    doc::ClientId m_lastClient = 0;
    doc::ClientId m_owner = 0; // 0 before the starter has come
    proto::Role m_ownerRole = proto::Role::Cli;

    std::int64_t m_lastReceipt = 0;
    std::int64_t m_lastActivity = 0;
    std::set<std::int64_t> m_unread; // receipts of messages that are still being parsed
    std::map<std::int64_t, std::shared_ptr<Job>> m_queue; // by receipt
    std::shared_ptr<Job> m_running;

    QThreadPool m_parser;
    std::unique_ptr<Engine> m_engine;
};

} // namespace hobel::host
