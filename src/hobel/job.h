// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/item_changes.h"
#include "proto/host_finder.h"

#include <QJsonObject>
#include <QString>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

namespace hobel::host {

// One `command` from its arrival to its reply. The host cancels it from the thread that talks
// to the clients, while the engine runs it in another one.
class Job {
public:
    enum class Kind {
        Command, // works on the project
        Load,    // opens or makes it
        Save,    // project.save and project.save-as
        Close    // the saving that project.close asks for
    };
    struct Call {
        std::int64_t receipt = 0; // the order of arrival among all clients
        std::int64_t activity = 0;
        std::int64_t request = 0;
        doc::ClientId client = 0;
        proto::Role role = proto::Role::Cli;
        QString name;
        QJsonObject args;
        QJsonObject controls; // if_revision and the others that stand beside the arguments
        Kind kind = Kind::Command;
    };
    struct Progress {
        std::optional<double> fraction;
        QString message;
    };

    explicit Job(Call call) : m_call(std::move(call)) {}

    const Call& call() const { return m_call; }
    bool isDryRun() const { return m_call.controls.value(u"dry_run").toBool(); }

    // ---- The host's thread

    // True guarantees that the command ends as cancelled and changes nothing.
    bool cancel(proto::Role by);
    Progress progress() const;

    // ---- The engine's thread

    // Who cancelled it, or nothing.
    std::optional<proto::Role> cancelledBy() const;
    // From here it can no longer be cancelled. False if it was before.
    bool close();
    void report(std::optional<double> fraction, const QString& message);

private:
    enum class State { Open, Cancelled, Closed };

    const Call m_call;
    std::atomic<State> m_state = State::Open;
    proto::Role m_by = proto::Role::Cli; // written before m_state becomes Cancelled
    mutable std::mutex m_mutex;
    Progress m_progress;
};

} // namespace hobel::host
