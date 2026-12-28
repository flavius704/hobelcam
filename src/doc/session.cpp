// SPDX-License-Identifier: EUPL-1.2
#include "doc/session.h"

#include "doc/commands_common.h"
#include "doc/references.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <functional>

namespace hobel::doc {

using detail::refusal;

namespace {

QJsonArray toJson(const std::vector<Id>& ids) {
    QJsonArray array;
    for (const Id& id : ids)
        array.append(id);
    return array;
}

bool sameMembers(std::vector<Id> a, std::vector<Id> b) {
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    return a == b;
}

// How many ids an error lists, by the protocol.
constexpr std::size_t kMostListed = 1024;

Error invalidControl(const char* name, QString message, QString hint = {}) {
    Error error = refusal("invalid_params", std::move(message), std::move(hint));
    error.argument = QString::fromLatin1(name);
    return error;
}

Error itemsChanged(QString message, QString hint, std::vector<Id> ids) {
    std::sort(ids.begin(), ids.end());
    const std::size_t total = ids.size();
    ids.resize(std::min(total, kMostListed));
    Error error = refusal("items_changed", std::move(message), std::move(hint));
    error.data = {{QStringLiteral("ids"), toJson(ids)},
                  {QStringLiteral("total"), static_cast<qint64>(total)}};
    return error;
}

std::vector<Id> idsOf(const Arguments& arguments, const char* name) {
    std::vector<Id> ids;
    if (arguments.has(name))
        for (const QJsonValue& id : arguments.list(name))
            ids.push_back(id.toString());
    return ids;
}

// Those of the wanted ids that name an object or a layer in the project.
QSet<Id> presentOf(const Project& project, const QSet<Id>& wanted) {
    QSet<Id> present;
    const auto look = [&](const Id& id) {
        if (wanted.contains(id))
            present.insert(id);
    };
    const std::function<void(const std::vector<ObjectPtr>&)> walk =
        [&](const std::vector<ObjectPtr>& objects) {
            for (const ObjectPtr& object : objects) {
                if (present.size() == wanted.size())
                    return;
                look(object->id);
                if (const auto* group = std::get_if<Group>(&object->content))
                    walk(group->children);
            }
        };
    for (const SheetPtr& sheet : project.sheets)
        for (const LayerPtr& layer : sheet->layers) {
            look(layer->id);
            walk(layer->objects);
        }
    return present;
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
                               bool dryRun, const std::vector<Id>* selection,
                               std::int64_t generation, RunWatch* watch)
    : m_registry(registry), m_history(history), m_committed(history.versions[history.cursor]),
      m_project(*m_committed), m_author(author), m_dryRun(dryRun), m_selection(selection),
      m_generation(generation), m_watch(watch) {}

bool CommandContext::goesOn(std::optional<double> fraction, const QString& message) const {
    if (!m_watch)
        return true;
    // How far one step has come says little about the batch.
    if (m_depth == 0)
        m_watch->progress(fraction, message);
    return !m_watch->isCancelled();
}

Error CommandContext::cancelled() {
    return refusal("cancelled", QStringLiteral("The command was cancelled."));
}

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

Result<const Command*> CommandContext::stepCommand(const QJsonObject& call) const {
    const QString name = call.value(QStringLiteral("name")).toString();
    const auto command = m_registry.lookUp(name);
    if (!command)
        return command.error();
    if (m_depth > 0 || m_move != 0 || !canBeStep(*command.value()))
        return refusal("not_in_batch", QStringLiteral("%1 cannot be a step of a batch.").arg(name),
                       QStringLiteral("Run it on its own, before or after the batch."));
    const QJsonObject args = call.value(QStringLiteral("args")).toObject();
    for (const Field& control : controlFields())
        if (args.contains(control.name)) {
            Error error = refusal("unknown_argument",
                                  QStringLiteral("A step of a batch has no %1.").arg(control.name),
                                  QStringLiteral("Give it to the batch as a whole."));
            error.argument = control.name;
            return error;
        }
    return command.value();
}

Result<QJsonArray> CommandContext::runSteps(const QJsonArray& calls) {
    const auto tagged = [](std::size_t step, Error error) {
        if (!error.step)
            error.step = static_cast<int>(step);
        return error;
    };
    const auto count = static_cast<std::size_t>(calls.size());
    const auto argsOf = [&calls](std::size_t step) {
        return calls[static_cast<qsizetype>(step)]
            .toObject()
            .value(QStringLiteral("args"))
            .toObject();
    };
    // First everything that can be refused without running a step. It also tells which
    // results to keep: complete lists can be long, and few are referred to.
    std::vector<const Command*> commands;
    std::vector<QSet<QString>> referred(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto command = stepCommand(calls[static_cast<qsizetype>(i)].toObject());
        if (!command)
            return tagged(i, command.error());
        const auto references = referencesIn(*command.value(), argsOf(i), commands);
        if (!references)
            return tagged(i, references.error());
        for (const Reference& reference : references.value())
            referred[static_cast<std::size_t>(reference.step)].insert(reference.field);
        commands.push_back(command.value());
    }

    const auto runUpTo = [&](std::size_t end, const auto& mayRun,
                             const auto& hasRun) -> Result<QJsonArray> {
        QJsonArray results;
        std::vector<QJsonObject> kept;
        for (std::size_t i = 0; i < end; ++i) {
            if (!mayRun(i))
                return cancelled();
            const auto args = replaceReferences(*commands[i], argsOf(i), kept);
            if (!args)
                return tagged(i, args.error());
            const auto checked = checkArguments(*commands[i], args.value());
            if (!checked)
                return tagged(i, checked.error());
            m_referred = referred[i];
            m_complete = {};
            ++m_depth;
            const auto result = commands[i]->run(*this, checked.value());
            --m_depth;
            if (!result)
                return tagged(i, result.error());
            results.append(result.value());
            QJsonObject keep;
            for (const QString& field : std::as_const(referred[i])) {
                const QJsonValue value = m_complete.contains(field) ? m_complete.value(field)
                                                                    : result.value().value(field);
                if (!value.isUndefined())
                    keep.insert(field, value);
            }
            kept.push_back(std::move(keep));
            hasRun(i);
        }
        m_referred.clear();
        return results;
    };
    auto results = runUpTo(
        count,
        [&](std::size_t i) {
            return goesOn(
                double(i) / double(count),
                QStringLiteral("Step %1 of %2: %3").arg(i + 1).arg(count).arg(commands[i]->name));
        },
        [](std::size_t) {});

    // Steps in between may go past a limit, only the end counts. Counting looks at every
    // object, so it is not done after each step until the batch is known to be refused.
    // Then either the end is past a limit, or a step found no room for what it makes.
    detail::Totals were, last;
    ProjectLimit limit{};
    std::size_t end = count;
    if (results) {
        last = detail::totals(m_project);
        if (detail::withinLimits({}, last))
            return results;
        were = detail::totals(*m_committed);
        const auto within = detail::withinLimits(were, last);
        if (within)
            return results;
        limit = *within.error().limit;
    } else {
        if (!results.error().limit)
            return results;
        // A command asks for room before it changes anything.
        end = static_cast<std::size_t>(*results.error().step);
        limit = *results.error().limit;
        were = detail::totals(*m_committed);
        last = detail::totals(m_project);
        if (!detail::isPast(limit, were, last))
            return results;
    }
    const Error refused = detail::pastLimit(limit, last);
    if (end == 1)
        return tagged(0, refused);

    // An earlier step can be the one. The steps give the same again, as they start from the
    // same project and ids.
    m_project = *m_committed;
    std::size_t blamed = 0;
    bool wasPast = false;
    detail::Totals now = were;
    const auto again = runUpTo(
        end,
        [&](std::size_t) {
            return goesOn(std::nullopt, QStringLiteral("Looking for the step that made too much"));
        },
        [&](std::size_t i) {
            now = detail::totals(m_project);
            const bool isPast = detail::isPast(limit, were, now);
            if (isPast && !wasPast)
                blamed = i;
            wasPast = isPast;
        });
    if (!again)
        return again;
    // Unless a file they read has changed meanwhile. Better no step than the wrong one.
    return now == last ? tagged(blamed, refused) : refused;
}

void CommandContext::completeList(const char* field, const std::function<QJsonArray()>& ids) {
    const QString name = QString::fromLatin1(field);
    if (m_referred.contains(name))
        m_complete.insert(name, ids());
}

Result<std::int64_t> CommandContext::select(std::vector<Id> ids) {
    if (m_depth > 0)
        return refusal("not_in_batch",
                       QStringLiteral("A step of a batch cannot change the selection."),
                       QStringLiteral("Run it on its own, before or after the batch."));
    if (!m_selection)
        return refusal("no_gui", QStringLiteral("There is no window, so nothing can be selected."));
    std::sort(ids.begin(), ids.end());
    const bool same = sameMembers(*m_selection, ids);
    m_selected = std::move(ids);
    return same ? m_generation : m_generation + 1;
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
    if (!can) {
        const QString hint =
            m_history.versions.size() > 1
                ? (direction < 0 ? QStringLiteral("All steps are undone already.")
                                 : QStringLiteral("Only what was undone last can be redone."))
                : QStringLiteral("Steps are kept while the project is open. If each command opens "
                                 "it by itself, keep it open in the window, put the commands into "
                                 "one hobel batch, or try them with dry_run first.");
        return refusal("no_history",
                       direction < 0 ? QStringLiteral("There is nothing to undo.")
                                     : QStringLiteral("There is nothing to redo."),
                       hint);
    }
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
    m_firstRevision = revision;
}

Session::Session(const Registry& registry, History history)
    : m_registry(registry), m_history(std::move(history)), m_firstRevision(m_history.revision) {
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

std::optional<Error> Session::checkControls(const Arguments& arguments) const {
    const std::vector<Id> ids = idsOf(arguments, "unchanged_ids");
    const std::vector<Id> contents = idsOf(arguments, "unchanged_contents");
    const bool any = !ids.empty() || !contents.empty() || arguments.has("unchanged_selection");
    if (!arguments.has("unchanged_since")) {
        if (any)
            return invalidControl("unchanged_since",
                                  QStringLiteral("The unchanged_ arguments need unchanged_since, "
                                                 "the revision to compare with."));
        return std::nullopt;
    }
    if (!any)
        return invalidControl("unchanged_since",
                              QStringLiteral("unchanged_since needs unchanged_ids, "
                                             "unchanged_contents or unchanged_selection."),
                              QStringLiteral("Use if_revision for the whole document."));
    const std::int64_t since = arguments.integer("unchanged_since");
    if (since < m_firstRevision || since > m_history.revision)
        return invalidControl("unchanged_since",
                              QStringLiteral("unchanged_since is %1, but only revisions %2 to %3 "
                                             "can be compared with.")
                                  .arg(since)
                                  .arg(m_firstRevision)
                                  .arg(m_history.revision));
    const auto check = [](const char* name, const std::vector<Id>& list,
                          bool objects) -> std::optional<Error> {
        QSet<Id> seen;
        for (const Id& id : list) {
            const IdKind kind = kindOf(id);
            if (kind != IdKind::Layer && !(objects && kind == IdKind::Object))
                return invalidControl(name, QStringLiteral("%1 is not the id of %2.")
                                                .arg(id, objects ? QStringLiteral("an object or a "
                                                                                  "layer")
                                                                 : QStringLiteral("a layer")));
            if (seen.contains(id))
                return invalidControl(name, QStringLiteral("%1 is listed twice.").arg(id));
            seen.insert(id);
        }
        return std::nullopt;
    };
    if (auto error = check("unchanged_ids", ids, true))
        return error;
    return check("unchanged_contents", contents, false);
}

std::optional<Error> Session::checkUnchanged(const Arguments& arguments, ClientId client) const {
    if (!arguments.has("unchanged_since"))
        return std::nullopt;
    const std::int64_t since = arguments.integer("unchanged_since");
    std::vector<Id> failed;
    if (arguments.has("unchanged_selection")) {
        if (!m_selection)
            return refusal("no_gui",
                           QStringLiteral("There is no window, so there is no selection."));
        if (arguments.integer("unchanged_selection") != m_generation)
            return itemsChanged(QStringLiteral("The selection has changed: it is at generation %1.")
                                    .arg(m_generation),
                                QStringLiteral("Read the selection again and reconsider the edit."),
                                {});
        for (const Id& id : *m_selection)
            if (m_changes.changedByOthers(id, since, client))
                failed.push_back(id);
    }
    const std::vector<Id> ids = idsOf(arguments, "unchanged_ids");
    const std::vector<Id> contents = idsOf(arguments, "unchanged_contents");
    QSet<Id> wanted(ids.begin(), ids.end());
    wanted.unite(QSet<Id>(contents.begin(), contents.end()));
    const QSet<Id> present = presentOf(project(), wanted);
    for (const Id& id : ids)
        if (!present.contains(id) || m_changes.changedByOthers(id, since, client))
            failed.push_back(id);
    for (const Id& id : contents)
        if (!present.contains(id) || m_changes.contentsChangedByOthers(id, since, client))
            failed.push_back(id);
    if (failed.empty())
        return std::nullopt;
    // An item can be named in more than one of the arguments.
    std::sort(failed.begin(), failed.end());
    failed.erase(std::unique(failed.begin(), failed.end()), failed.end());
    const QString hint = QStringLiteral("Read the listed items again and reconsider the edit.");
    const Id& first = failed.front();
    QString message;
    if (failed.size() > 1)
        message = QStringLiteral("%1 items changed after revision %2 or are gone.")
                      .arg(failed.size())
                      .arg(since);
    else if (wanted.contains(first) && !present.contains(first))
        message = QStringLiteral("There is no %1 in the project.").arg(first);
    else
        message = QStringLiteral("%1 changed after revision %2.").arg(first).arg(since);
    return itemsChanged(std::move(message), hint, std::move(failed));
}

void Session::setSelection(std::optional<std::vector<Id>> selection) {
    // A GUI that attaches starts with nothing selected at generation 0.
    static const std::vector<Id> nothing;
    if (!m_selection)
        m_generation = 0;
    if (selection && !sameMembers(m_selection ? *m_selection : nothing, *selection))
        ++m_generation;
    m_selection = std::move(selection);
}

void Session::dropVanished(const Delta& delta) {
    if (!m_selection || m_selection->empty())
        return;
    // Only these can have been deleted or put into a group.
    QSet<Id> suspects;
    for (const Id& id : delta.deleted)
        suspects.insert(id);
    for (const ObjectPtr& object : delta.objects)
        suspects.insert(object->id);
    if (std::none_of(m_selection->begin(), m_selection->end(),
                     [&](const Id& id) { return suspects.contains(id); }))
        return;
    for (const SheetPtr& sheet : project().sheets)
        for (const LayerPtr& layer : sheet->layers)
            for (const ObjectPtr& object : layer->objects)
                suspects.remove(object->id);
    if (std::erase_if(*m_selection, [&](const Id& id) { return suspects.contains(id); }) > 0)
        ++m_generation;
}

Result<Reply> Session::run(const QString& name, const QJsonObject& given, Author author,
                           ClientId client, RunWatch* watch) {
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
    if (modifies)
        if (auto error = checkControls(arguments))
            return std::move(*error);
    if (modifies && arguments.has("if_revision") &&
        arguments.integer("if_revision") != m_history.revision)
        return refusal("revision_conflict",
                       QStringLiteral("The project has changed: it is at revision %1.")
                           .arg(m_history.revision),
                       QStringLiteral("Read project.info and reconsider the edit."));
    if (modifies)
        if (auto error = checkUnchanged(arguments, client))
            return std::move(*error);
    const bool dryRun = modifies && arguments.has("dry_run") && arguments.boolean("dry_run");

    // The host may set the selection from a callback while a command runs. This copy
    // keeps the one the command started with alive and unchanged until it ends.
    const std::optional<std::vector<Id>> selection = m_selection;
    CommandContext context(m_registry, m_history, author, dryRun, selection ? &*selection : nullptr,
                           m_generation, watch);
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
        if (watch)
            if (auto error = watch->admit(reply, nullptr))
                return std::move(*error);
        // Unless the GUI left while the command ran.
        if (context.m_selected && m_selection)
            setSelection(std::move(context.m_selected));
        return reply;
    }

    if (context.m_selected)
        return refusal("internal_error",
                       QStringLiteral("%1 changed both the project and the selection.").arg(name));
    const Delta delta = difference(before, after);
    reply.changes = changedIds(delta);
    const bool moves = context.m_move != 0;
    const std::size_t cursor = context.m_move < 0 ? m_history.cursor - 1
                               : moves            ? m_history.cursor + 1
                                                  : m_history.cursor;
    // Anything else the command changed would be lost without a word.
    if (const Project& target = *m_history.versions[cursor];
        moves && (after.sheets != target.sheets || !sameOwnData(after, target) ||
                  after.next != project().next))
        return refusal(
            "internal_error",
            QStringLiteral("%1 changed the project besides undoing or redoing.").arg(name));

    // Here, so that no command can forget it.
    if (!moves && !delta.objects.empty())
        if (const detail::Totals all = detail::totals(after); !detail::withinLimits({}, all))
            if (const auto within = detail::withinLimits(detail::totals(before), all); !within)
                return within.error();

    const bool commits = !dryRun && (moves || !delta.empty());
    if (commits)
        ++reply.revision;
    if (watch)
        if (auto error = watch->admit(reply, moves || !delta.empty() ? &after : nullptr))
            return std::move(*error);
    if (!commits)
        return reply;

    // All that could run out of memory comes first. Once the commit is recorded it must follow.
    Commit commit{moves ? (context.m_move < 0 ? Commit::Kind::Undo : Commit::Kind::Redo)
                        : Commit::Kind::Step,
                  moves ? StepInfo() : StepInfo{name, author}, moves ? Delta() : delta,
                  reply.revision, after.next};
    ProjectPtr version = moves ? withNext(m_history.versions[cursor], after.next)
                               : std::make_shared<const Project>(std::move(after));
    makeRoom();
    if (watch)
        if (auto error = watch->record(commit))
            return std::move(*error);
    if (moves)
        moveTo(cursor, std::move(version));
    else
        commitStep(std::move(version), commit.step);
    m_lastCommit = std::move(commit);
    m_changes.record(m_history.revision, client, before, project(), delta);
    dropVanished(delta);
    return reply;
}

Result<bool> Session::replay(const Commit& commit) {
    const auto done = replayOne(commit);
    if (done) {
        m_firstRevision = m_history.revision;
        m_changes.clear();
    }
    return done;
}

Result<bool> Session::replayOne(const Commit& commit) {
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
        makeRoom();
        commitStep(std::make_shared<const Project>(std::move(*after)), commit.step);
        return true;
    }
    case Commit::Kind::Undo:
        if (!canUndo())
            return refusal("journal_mismatch", QStringLiteral("The journal undoes too much."));
        if (commit.next != now)
            return doesNotFit();
        moveTo(m_history.cursor - 1, withNext(m_history.versions[m_history.cursor - 1], now));
        return true;
    case Commit::Kind::Redo:
        if (!canRedo())
            return refusal("journal_mismatch", QStringLiteral("The journal redoes too much."));
        if (commit.next != now)
            return doesNotFit();
        moveTo(m_history.cursor + 1, withNext(m_history.versions[m_history.cursor + 1], now));
        return true;
    }
    return false;
}

void Session::makeRoom() {
    // Not just for one more: each step would copy both lists, and leave a gap in the memory that
    // the next, longer ones do not fit in.
    const auto roomFor = [](auto& list, std::size_t count) {
        if (list.capacity() < count)
            list.reserve(std::max(count, 2 * list.capacity()));
    };
    roomFor(m_history.versions, m_history.cursor + 2);
    roomFor(m_history.steps, m_history.cursor + 1);
}

void Session::commitStep(ProjectPtr project, const StepInfo& step) {
    StepInfo kept = step;
    // A new step drops what could have been redone.
    m_history.versions.resize(m_history.cursor + 1);
    m_history.steps.resize(m_history.cursor);
    m_history.versions.push_back(std::move(project));
    m_history.steps.push_back(std::move(kept));
    ++m_history.cursor;
    ++m_history.revision;
}

void Session::moveTo(std::size_t cursor, ProjectPtr project) {
    m_history.cursor = cursor;
    m_history.versions[cursor] = std::move(project);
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
