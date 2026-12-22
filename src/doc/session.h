// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/document.h"
#include "doc/item_changes.h"
#include "doc/result.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// Where commands change the document. A Session holds the versions that undo and redo
// move between and the revision, and runs every call: it checks the arguments,
// controlFields(), gives the command a copy to change, and commits that copy
// as one undo step only if the command succeeds and changed something (HANDOFF
// section 3, rules for commands).
namespace hobel::doc {

// Who ran a step, for the history.
enum class Author { Gui, Cli, Mcp };

struct StepInfo {
    QString command; // registry name, "project.batch" for a batch
    Author author = Author::Cli;
    friend bool operator==(const StepInfo&, const StepInfo&) = default;
};

// What the host writes to the recovery journal after a command commits, and what
// Session::replay() takes back (decision 002).
struct Commit {
    enum class Kind { Step, Undo, Redo };
    Kind kind = Kind::Step;
    StepInfo step; // for Kind::Step
    Delta delta;   // for Kind::Step. Undo and redo only move along the history
    std::int64_t revision = 0;
    NextIds next; // after the commit; for a step the same as delta.next
};

// Everything a session holds, for checkpoints. versions[0] is the oldest reachable
// version; steps[i] made versions[i + 1] from versions[i]. The cursor is the index of
// the version the person sees; those after it can be redone.
struct History {
    std::vector<ProjectPtr> versions;
    std::vector<StepInfo> steps;
    std::size_t cursor = 0;
    std::int64_t revision = 0;
};

struct Reply;

// What the host knows of a call while it runs, in another thread than the one that takes the
// clients' messages (docs/protocol.md, "cancel" and "progress").
class RunWatch {
public:
    virtual ~RunWatch() = default;

    virtual bool isCancelled() const = 0;
    // A fraction from 0 to 1, or nothing if it is not known.
    virtual void progress(std::optional<double> fraction, const QString& message) = 0;
    // Asked once for every call that has succeeded, when nothing but the commit is left to
    // do. An error refuses the call, and nothing is committed. Without one it can no longer be
    // cancelled. `reply` is what run() will return. `after` is the project it leads to, also
    // for a dry run, or null if it changes nothing.
    virtual std::optional<Error> admit(const Reply& reply, const Project* after) = 0;
    // Asked after admit() if there is something to commit. The commit follows unless this
    // gives an error, so here is the place to write it down for a recovery.
    virtual std::optional<Error> record(const Commit& commit) {
        static_cast<void>(commit);
        return std::nullopt;
    }
};

// Given to a command handler. The handler reads and changes project(); the session
// keeps or drops the result.
class CommandContext {
public:
    // As it was before this command, or before this batch.
    const Project& committed() const { return *m_committed; }
    // The copy this command changes. In a batch, the earlier steps' changes are in it.
    Project& project() { return m_project; }
    const Project& project() const { return m_project; }

    // Takes the next number for the kind from project().next. Refused with
    // "ids_exhausted" after kLastIdNumber.
    Result<Id> newId(IdKind kind);

    Author author() const { return m_author; }
    bool dryRun() const { return m_dryRun; }
    // For project.history and for naming what undo and redo move over.
    const History& history() const { return m_history; }
    // The GUI selection as the command started, for the selector `selected`. Null
    // without a GUI session. A batch sees it as it was when the batch started.
    const std::vector<Id>* selection() const { return m_selection; }
    // Its generation. Means nothing without a GUI session.
    std::int64_t selectionGeneration() const { return m_generation; }
    // For selection.set only: what is selected once this command has succeeded. Returns
    // the generation it will have. Refused with "no_gui" without a GUI session. The ids
    // are top-level objects, each once.
    Result<std::int64_t> select(std::vector<Id> ids);

    // For commands that can take longer than a moment, to call about ten times a second or
    // more often. False if the call was cancelled: then return cancelled().
    bool goesOn(std::optional<double> fraction = std::nullopt, const QString& message = {}) const;
    static Error cancelled();

    // Runs the steps of project.batch on the same copy, each {"name", "args"}, and gives
    // the result of each. References to earlier steps are replaced by the ids they stand
    // for (docs/protocol.md, "References between batch steps"). The arguments are
    // checked again, without controlFields(), which belong to the batch. A refusal
    // carries the step number; a step that may not be in a batch is refused with
    // "not_in_batch".
    Result<QJsonArray> runSteps(const QJsonArray& calls);

    // For a command whose result shows only a page of a list of ids: the complete list,
    // which is what a reference from a later step means. `ids` is called only if there
    // is one.
    void completeList(const char* field, const std::function<QJsonArray()>& ids);

    // For project.undo and project.redo only: the result of this command becomes the
    // version before or after along the history, with the current NextIds. Refused
    // with "no_history" when there is none, "not_in_batch" inside a step. The command
    // may change nothing else.
    Result<bool> undo();
    Result<bool> redo();

private:
    Result<const Command*> stepCommand(const QJsonObject& call) const;
    Result<bool> move(int direction);
    friend class Session;
    CommandContext(const Registry& registry, const History& history, Author author, bool dryRun,
                   const std::vector<Id>* selection, std::int64_t generation, RunWatch* watch);

    const Registry& m_registry;
    const History& m_history;
    ProjectPtr m_committed;
    Project m_project;
    Author m_author;
    bool m_dryRun;
    const std::vector<Id>* m_selection;
    std::int64_t m_generation;
    RunWatch* m_watch;                         // or null
    std::optional<std::vector<Id>> m_selected; // by select()
    int m_move = 0; // -1 undo, +1 redo
    int m_depth = 0;
    QSet<QString> m_referred; // fields of the running step that later steps refer to
    QJsonObject m_complete;   // by completeList()
};

// What a successful call gives back. The protocol sends value apart from the other
// fields; CLI and MCP show merged().
struct Reply {
    QJsonObject value;         // the command's own result, as the registry declares it
    std::int64_t revision = 0; // after the call
    bool modifies = false;     // false for reads: then changes is empty and means nothing
    ChangedIds changes;        // complete, disjoint, in ASCII order

    // For a modifying command: value with revision, created, changed and deleted
    // added, as the command reference describes. For a read: value.
    QJsonObject merged() const;
};

class Session {
public:
    // A new or loaded project, with no history.
    Session(const Registry& registry, Project project, std::int64_t revision = 0);
    // From a checkpoint. The history must be sound; see historyProblems().
    Session(const Registry& registry, History history);

    // Runs a call as the protocol describes it (docs/protocol.md, "command"). For a
    // modifying command `given` holds controlFields() with the arguments. For a read the
    // registry takes none of them: the host checks a read's if_revision against
    // revision() before calling. Reads may not change the project. `client` is the
    // connection that asks, for the unchanged_ controls; 0 is fine if there is only one.
    // Refusals: those of Registry::check, "invalid_params" for unchanged_ controls that
    // make no sense, "revision_conflict" for an old if_revision, "items_changed" with
    // ids and total in its data, those of the command, and those of `watch`, with the
    // document unchanged.
    Result<Reply> run(const QString& name, const QJsonObject& given, Author author,
                      ClientId client = 0, RunWatch* watch = nullptr);

    // The commit the last successful run() made, for the journal. Empty after a read,
    // a dry run, a no-op or a refusal.
    const std::optional<Commit>& lastCommit() const { return m_lastCommit; }

    // Recovery: applies a commit from the journal. It must be the next one: its
    // revision is revision() + 1. No command code runs. Clients come after recovery, so
    // the earliest revision they can have seen is the one it ends with.
    Result<bool> replay(const Commit& commit);

    const Project& project() const { return *m_history.versions[m_history.cursor]; }
    ProjectPtr version() const { return m_history.versions[m_history.cursor]; }
    std::int64_t revision() const { return m_history.revision; }
    const History& history() const { return m_history; }
    bool canUndo() const { return m_history.cursor > 0; }
    bool canRedo() const { return m_history.cursor + 1 < m_history.versions.size(); }

    // The GUI selection (docs/protocol.md, "GUI selection"). The host sets an empty one
    // when a GUI attaches and nothing when it leaves; in between selection.set changes it,
    // and every commit takes out what is no longer a top-level object. It is not part of
    // the document: it changes no revision and no history.
    void setSelection(std::optional<std::vector<Id>> selection);
    const std::optional<std::vector<Id>>& selection() const { return m_selection; }
    // Starts at 0 for each GUI and grows by one whenever other objects are selected.
    std::int64_t selectionGeneration() const { return m_generation; }

private:
    // Nothing, or why the unchanged_ controls refuse the command.
    std::optional<Error> checkControls(const Arguments& arguments) const;
    std::optional<Error> checkUnchanged(const Arguments& arguments, ClientId client) const;
    void dropVanished(const Delta& delta);
    Result<bool> replayOne(const Commit& commit);
    // Both cannot fail once there is room for a step.
    void makeRoom();
    void commitStep(ProjectPtr project, const StepInfo& step);
    void moveTo(std::size_t cursor, ProjectPtr project);

    const Registry& m_registry;
    History m_history;
    std::optional<Commit> m_lastCommit;
    std::optional<std::vector<Id>> m_selection;
    std::int64_t m_generation = 0;
    ItemChanges m_changes;
    std::int64_t m_firstRevision; // loaded or recovered: m_changes knows all after it
};

QStringList historyProblems(const History& history);

} // namespace hobel::doc
