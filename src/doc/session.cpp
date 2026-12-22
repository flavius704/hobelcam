// SPDX-License-Identifier: EUPL-1.2
#include "doc/session.h"

#include <QJsonArray>

namespace hobel::doc {

namespace {

Error refusal(const char* code, QString message, QString hint = {}) {
    return {QString::fromLatin1(code), std::move(message), std::move(hint), QString()};
}

QJsonArray toJson(const std::vector<Id>& ids) {
    QJsonArray array;
    for (const Id& id : ids)
        array.append(id);
    return array;
}

// Undo and redo keep the newest counters, so that an id taken by an undone step is
// never taken again.
ProjectPtr withNext(const ProjectPtr& project, const NextIds& next) {
    if (project->next == next)
        return project;
    auto copy = std::make_shared<Project>(*project);
    copy->next = next;
    return copy;
}

} // namespace

// ---- CommandContext

CommandContext::CommandContext(const Registry& registry, const History& history, Author author,
                               bool dryRun, const std::vector<Id>* selection)
    : m_registry(registry), m_history(history), m_committed(history.versions[history.cursor]),
      m_project(*m_committed), m_author(author), m_dryRun(dryRun), m_selection(selection) {}

Result<Id> CommandContext::newId(IdKind kind) {
    std::int64_t& next = kind == IdKind::Sheet   ? m_project.next.sheet
                         : kind == IdKind::Layer ? m_project.next.layer
                                                 : m_project.next.object;
    if (next >= kLastIdNumber)
        return refusal("ids_exhausted",
                       QStringLiteral("The project has used up all ids of this kind."),
                       QStringLiteral("Copy what you need into a new project."));
    const char letter = kind == IdKind::Sheet ? 's' : kind == IdKind::Layer ? 'l' : 'v';
    return QString(QLatin1Char(letter)) + QString::number(next++);
}

Result<QJsonObject> CommandContext::runStep(int step, const QString& name,
                                            const QJsonObject& args) {
    const auto tagged = [step](Error error) {
        if (!error.step)
            error.step = step;
        return error;
    };
    const auto command = m_registry.lookUp(name);
    if (!command)
        return tagged(command.error());
    if (m_depth > 0 || m_move != 0 || !canBeStep(*command.value()))
        return tagged(refusal("not_in_batch",
                              QStringLiteral("%1 cannot be a step of a batch.").arg(name),
                              QStringLiteral("Run it on its own, before or after the batch.")));
    for (const char* control : {"dry_run", "if_revision"})
        if (args.contains(QLatin1String(control))) {
            Error error = refusal("unknown_argument",
                                  QStringLiteral("A step of a batch has no %1.")
                                      .arg(QLatin1String(control)),
                                  QStringLiteral("Give it to the batch as a whole."));
            error.argument = QLatin1String(control);
            return tagged(error);
        }
    const auto checked = checkArguments(*command.value(), args);
    if (!checked)
        return tagged(checked.error());
    ++m_depth;
    auto result = command.value()->run(*this, checked.value());
    --m_depth;
    if (!result)
        return tagged(result.error());
    return result;
}

Result<bool> CommandContext::undo() { return move(-1); }
Result<bool> CommandContext::redo() { return move(1); }

Result<bool> CommandContext::move(int direction) {
    if (m_depth > 0)
        return refusal("not_in_batch", QStringLiteral("Undo and redo cannot be steps of a batch."),
                       QStringLiteral("Run them on their own, before or after the batch."));
    if (m_move != 0)
        return refusal("internal_error",
                       QStringLiteral("A command may undo or redo only once."));
    const bool can = direction < 0 ? m_history.cursor > 0
                                   : m_history.cursor + 1 < m_history.versions.size();
    if (!can)
        return refusal("no_history", direction < 0
                                         ? QStringLiteral("There is nothing to undo.")
                                         : QStringLiteral("There is nothing to redo."));
    m_move = direction;
    const NextIds next = m_project.next;
    m_project = *m_history.versions[direction < 0 ? m_history.cursor - 1 : m_history.cursor + 1];
    m_project.next = next;
    return true;
}

// ---- Session

Session::Session(const Registry& registry, Project project, std::int64_t revision)
    : m_registry(registry) {
    m_history.versions.push_back(std::make_shared<const Project>(std::move(project)));
    m_history.revision = revision;
}

Session::Session(const Registry& registry, History history)
    : m_registry(registry), m_history(std::move(history)) {
    Q_ASSERT(historyProblems(m_history).isEmpty());
}

QJsonObject Reply::merged() const {
    QJsonObject all = value;
    if (modifies) {
        all.insert(QStringLiteral("revision"), static_cast<qint64>(revision));
        all.insert(QStringLiteral("created"), toJson(changes.created));
        all.insert(QStringLiteral("changed"), toJson(changes.changed));
        all.insert(QStringLiteral("deleted"), toJson(changes.deleted));
    }
    return all;
}

Result<Reply> Session::run(const QString& name, const QJsonObject& given, Author author) {
    m_lastCommit.reset();
    const auto command = m_registry.lookUp(name);
    if (!command)
        return command.error();
    const Command& declared = *command.value();
    const auto checked = m_registry.check(declared, given);
    if (!checked)
        return checked.error();
    const Arguments& arguments = checked.value();
    const bool modifies = declared.effect == Command::Effect::Modifies;
    if (modifies && arguments.has("if_revision") &&
        arguments.integer("if_revision") != m_history.revision)
        return refusal("revision_conflict",
                       QStringLiteral("The project has changed: it is at revision %1.")
                           .arg(m_history.revision),
                       QStringLiteral("Read project.info and reconsider the edit."));
    const bool dryRun = modifies && arguments.has("dry_run") && arguments.boolean("dry_run");

    // The host may set the selection from a callback while a command runs. This copy
    // keeps the one the command started with alive and unchanged until it ends.
    const std::optional<std::vector<Id>> selection = m_selection;
    CommandContext context(m_registry, m_history, author, dryRun,
                           selection ? &*selection : nullptr);
    auto result = declared.run(context, arguments);
    if (!result)
        return result.error();
    Reply reply{std::move(result).value(), m_history.revision, modifies, {}};
    const Project& before = *context.m_committed;
    Project& after = context.m_project;

    if (!modifies) {
        // A read gets a copy too, but must leave it alone. The cheap test: what it
        // holds is still shared with the committed version.
        if (after.sheets != before.sheets || !sameOwnData(after, before) ||
            after.next != before.next)
            return refusal("internal_error",
                           QStringLiteral("%1 changed the project although it only reads.")
                               .arg(name));
        return reply;
    }

    const Delta delta = difference(before, after);
    reply.changes = changedIds(delta);
    if (context.m_move != 0) {
        const std::size_t cursor =
            context.m_move < 0 ? m_history.cursor - 1 : m_history.cursor + 1;
        // Anything else the command changed would be lost without a word.
        const Project& target = *m_history.versions[cursor];
        if (after.sheets != target.sheets || !sameOwnData(after, target) ||
            after.next != project().next)
            return refusal("internal_error",
                           QStringLiteral("%1 changed the project besides undoing or redoing.")
                               .arg(name));
        if (!dryRun) {
            moveTo(cursor, after.next);
            m_lastCommit = Commit{context.m_move < 0 ? Commit::Kind::Undo : Commit::Kind::Redo,
                                  {},
                                  {},
                                  m_history.revision,
                                  after.next};
        }
    } else if (!delta.empty() && !dryRun) {
        const StepInfo step{name, author};
        commitStep(std::move(after), step);
        m_lastCommit = Commit{Commit::Kind::Step, step, delta, m_history.revision, delta.next};
    }
    reply.revision = m_history.revision;
    return reply;
}

Result<bool> Session::replay(const Commit& commit) {
    if (commit.revision != m_history.revision + 1)
        return refusal("journal_mismatch",
                       QStringLiteral("The journal entry is for revision %1, the project is at "
                                      "revision %2.")
                           .arg(commit.revision)
                           .arg(m_history.revision));
    // The counters decide which ids are free, so a journal that sets them back
    // would let an id name two things.
    const auto doesNotFit = [] {
        return refusal("journal_mismatch",
                       QStringLiteral("A journal entry does not fit the project."));
    };
    const NextIds& now = project().next;
    switch (commit.kind) {
    case Commit::Kind::Step: {
        const NextIds& next = commit.delta.next;
        if (commit.next != next || next.sheet < now.sheet || next.layer < now.layer ||
            next.object < now.object)
            return doesNotFit();
        for (const std::int64_t n : {next.sheet, next.layer, next.object})
            if (n > kLastIdNumber)
                return doesNotFit();
        // A created id must be one the counters had not given yet. An undone
        // version may still hold one below them, and only a redo brings it back.
        const auto counter = [](const NextIds& ids, IdKind kind) {
            return kind == IdKind::Sheet   ? ids.sheet
                   : kind == IdKind::Layer ? ids.layer
                                           : ids.object;
        };
        for (const Id& id : commit.delta.created) {
            const auto number = idNumber(id);
            if (!number)
                return doesNotFit();
            const IdKind kind = kindOf(id);
            if (*number < counter(now, kind) || *number >= counter(next, kind))
                return doesNotFit();
        }
        auto after = apply(project(), commit.delta);
        if (!after)
            return doesNotFit();
        commitStep(std::move(*after), commit.step);
        return true;
    }
    case Commit::Kind::Undo:
        if (!canUndo())
            return refusal("journal_mismatch", QStringLiteral("The journal undoes too much."));
        if (commit.next != now)
            return doesNotFit();
        moveTo(m_history.cursor - 1, now);
        return true;
    case Commit::Kind::Redo:
        if (!canRedo())
            return refusal("journal_mismatch", QStringLiteral("The journal redoes too much."));
        if (commit.next != now)
            return doesNotFit();
        moveTo(m_history.cursor + 1, now);
        return true;
    }
    return false;
}

void Session::commitStep(Project project, const StepInfo& step) {
    // A new step drops what could have been redone.
    m_history.versions.resize(m_history.cursor + 1);
    m_history.steps.resize(m_history.cursor);
    m_history.versions.push_back(std::make_shared<const Project>(std::move(project)));
    m_history.steps.push_back(step);
    ++m_history.cursor;
    ++m_history.revision;
}

void Session::moveTo(std::size_t cursor, const NextIds& next) {
    m_history.cursor = cursor;
    m_history.versions[cursor] = withNext(m_history.versions[cursor], next);
    ++m_history.revision;
}

QStringList historyProblems(const History& history) {
    QStringList found;
    if (history.versions.empty())
        return {QStringLiteral("The history has no version.")};
    if (history.steps.size() + 1 != history.versions.size())
        found << QStringLiteral("The history has %1 versions but %2 steps.")
                     .arg(history.versions.size())
                     .arg(history.steps.size());
    if (history.cursor >= history.versions.size())
        found << QStringLiteral("The cursor is past the last version.");
    if (history.revision < 0)
        found << QStringLiteral("The revision is negative.");
    for (std::size_t i = 0; i < history.versions.size(); ++i) {
        if (!history.versions[i]) {
            found << QStringLiteral("Version %1 is missing.").arg(i);
            continue;
        }
        for (const QString& problem : problems(*history.versions[i]))
            found << QStringLiteral("Version %1: %2").arg(i).arg(problem);
    }
    // Every version's ids lie below its own counters, so this keeps the ids of all
    // versions that can be reached from being handed out again.
    if (found.isEmpty()) {
        const NextIds& now = history.versions[history.cursor]->next;
        for (std::size_t i = 0; i < history.versions.size(); ++i) {
            const NextIds& old = history.versions[i]->next;
            if (old.sheet > now.sheet || old.layer > now.layer || old.object > now.object)
                found << QStringLiteral("Version %1 has used ids the current counters would "
                                        "give again.")
                             .arg(i);
        }
    }
    return found;
}

} // namespace hobel::doc
