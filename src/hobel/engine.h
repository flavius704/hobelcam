// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/session.h"
#include "hobel/job.h"
#include "hobel/journal.h"
#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/project_path.h"
#include "proto/registry.h"
#include "proto/view.h"

#include <QByteArray>
#include <QObject>
#include <QThread>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

// Runs the commands in a thread of their own, so that the host can answer pings meanwhile.
namespace hobel::host {

// What the host was started for.
struct Source {
    proto::Mode mode = proto::Mode::Open;
    proto::ProjectPath path;
    std::optional<QByteArray> hash = {}; // to recover: of the file as the project knows it
};

struct SaveTo {
    QString file;
    bool isOther = false;      // not the project's own file
    bool mayOverwrite = false; // also what another program has written
};
// Writes the project, and calls `commit` when nothing is left but to replace the file. If that
// refuses, or anything before or after it, the old file is as it was and the reason is given.
// `hash` is that of the new file, `notes` what the person should know about it: code and message.
using CommitSave =
    std::function<std::optional<doc::Error>(const QByteArray& hash, const QJsonArray& notes)>;
using Saver = std::function<std::optional<doc::Error>(
    const SaveTo& to, const doc::Project& project, doc::RunWatch& watch, const CommitSave& commit)>;

// What opening, creating or recovering a project gives.
struct Loaded {
    std::unique_ptr<doc::Session> session; // to recover: none, it comes from the journal
    QJsonObject value;                     // the result of the command
    // Of the file. Nothing for a project that has never been saved.
    std::optional<std::int64_t> savedRevision;
    std::optional<QByteArray> hash;
    // Why the format could not hold this project, or nothing. Asked before every change, so
    // that nobody works on what cannot be saved. May be empty.
    std::function<std::optional<doc::Error>(const doc::Project&)> check;
    Saver save; // may be empty if the registry has no command that saves
};
// Called in the thread of the engine, with arguments that passed the registry.
using Loader =
    std::function<doc::Result<Loaded>(const Source&, const doc::Arguments&, doc::RunWatch&)>;

// Why these controls are wrong for a command that only reads, or nothing. The registry knows
// them only for commands that modify.
std::optional<proto::RpcError> checkRead(const QJsonObject& controls, std::int64_t revision);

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
    // Of the file. Only set after loading and saving.
    std::optional<proto::ProjectPath> path;
    std::optional<std::int64_t> savedRevision;

    // The selection now, and to which window it belongs.
    std::int64_t window = 0;
    std::int64_t generation = 0;
    std::int64_t selected = 0;
};

class Engine {
public:
    // `deliver` is called in the thread of the engine. From run() until it has been called for
    // that job nobody else may use the registration, which follows the project's path.
    Engine(const doc::Registry& commands, proto::Registration& registration, proto::Mode mode,
           Loader load, JournalFolder journals, std::function<void(Done)> deliver);
    // Waits for the command that is running. If there are unsaved changes the journal stays.
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // One after the other, in this order.
    void run(std::shared_ptr<Job> job);
    // Another window has attached, with a number that no window had before, or none is left: 0.
    void setWindow(std::int64_t window);
    // Nobody wants the unsaved changes, so the end takes the journal with it.
    void discard() { m_isDiscarded = true; }

private:
    class Watch;

    // All that follow are only touched in the thread, which starts with nothing to do.
    void execute(std::shared_ptr<Job> job);
    std::optional<proto::RpcError> attempt(const Job& job, Watch& watch);
    std::optional<proto::RpcError> loadProject(const Job& job, const doc::Command& command,
                                               Watch& watch);
    std::optional<proto::RpcError> saveProject(const Job& job, const doc::Command& command,
                                               Watch& watch);
    // Opens, creates or recovers it.
    doc::Result<Loaded> load(const doc::Arguments& arguments, Watch& watch);
    doc::Result<Loaded> recover(const doc::Arguments& arguments, Watch& watch,
                                std::unique_ptr<Journal>& journal);
    // Returns a note if that was under another name and the project stays under this one.
    std::optional<QJsonObject> settle(Journal::Found& found);
    void clearSelection();

    const doc::Registry& m_commands;
    proto::Registration& m_registration;
    proto::Mode m_mode;
    Loader m_load;
    std::function<void(Done)> m_deliver;
    const JournalFolder m_journals;
    Loaded m_loaded;
    std::unique_ptr<Journal> m_journal; // of m_loaded
    std::int64_t m_window = 0;

    std::atomic<bool> m_isDiscarded = false;

    QThread m_thread;
    std::unique_ptr<QObject> m_inThread;
};

} // namespace hobel::host
