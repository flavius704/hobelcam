// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/session.h"
#include "hobel/job.h"
#include "proto/message.h"
#include "proto/view.h"

#include <QByteArray>
#include <QObject>
#include <QThread>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

// Runs the commands in a thread of their own, so that the host can answer pings meanwhile.
namespace hobel::host {

// What opening, creating or recovering a project gives.
struct Loaded {
    std::unique_ptr<doc::Session> session;
    QJsonObject value; // the result of the command
    // Nothing for a project that has never been saved.
    std::optional<std::int64_t> savedRevision;
    // Why the format could not hold this project, or nothing. Asked before every change, so
    // that nobody works on what cannot be saved. May be empty.
    std::function<std::optional<doc::Error>(const doc::Project&)> check;
};
// Called in the thread of the engine, with arguments that passed the registry.
using Loader = std::function<doc::Result<Loaded>(const doc::Arguments&, doc::RunWatch&)>;

// The reply to a command that was cancelled.
proto::RpcError cancelledError(proto::Role by);

// How a command ended.
struct Done {
    enum class Outcome { Done, Failed, Cancelled };

    std::shared_ptr<Job> job;
    Outcome outcome = Outcome::Failed;
    QByteArray reply; // the payload for the caller
    // Of the reply, which may have only the first of them.
    doc::ChangedIds changes;
    std::int64_t revision = 0;

    // As it is now. The project is null as long as none is loaded.
    proto::ProjectRevision current;
    std::optional<std::int64_t> savedRevision; // after loading

    // The selection now, and to which window it belongs.
    std::int64_t window = 0;
    std::int64_t generation = 0;
    std::int64_t selected = 0;
};

class Engine {
public:
    // `deliver` is called in the thread of the engine.
    Engine(const doc::Registry& commands, Loader load, std::function<void(Done)> deliver);
    // Waits for the command that is running.
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // One after the other, in this order.
    void run(std::shared_ptr<Job> job);
    // Another window has attached, with a number that no window had before, or none is left: 0.
    void setWindow(std::int64_t window);

private:
    class Watch;

    // All that follow are only touched in the thread, which starts with nothing to do.
    void execute(std::shared_ptr<Job> job);
    std::optional<proto::RpcError> attempt(const Job& job, Watch& watch);
    std::optional<proto::RpcError> loadProject(const Job& job, const doc::Command& command,
                                               Watch& watch);
    void clearSelection();

    const doc::Registry& m_commands;
    Loader m_load;
    std::function<void(Done)> m_deliver;
    Loaded m_loaded;
    std::int64_t m_window = 0;

    QThread m_thread;
    std::unique_ptr<QObject> m_inThread;
};

} // namespace hobel::host
