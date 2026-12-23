// SPDX-License-Identifier: EUPL-1.2
#include "hobel/engine.h"

#include "proto/frame.h"

#include <QJsonArray>

#include <algorithm>
#include <exception>
#include <utility>

namespace hobel::host {
namespace {

using proto::rpcError;
using proto::RpcError;

constexpr qint64 kLargestValue = 7 * 1024 * 1024;
constexpr std::size_t kListedIds = 1024;
constexpr uint kStack = 8 * 1024 * 1024; // some systems give threads much less than this

doc::Author authorOf(proto::Role role) {
    switch (role) {
    case proto::Role::Gui:
        return doc::Author::Gui;
    case proto::Role::Cli:
        return doc::Author::Cli;
    case proto::Role::Mcp:
        break;
    }
    return doc::Author::Mcp;
}

RpcError invalidParams(const QString& message, const QString& field) {
    return rpcError(QStringLiteral("invalid_params"), message, {},
                    {{QStringLiteral("field"), field}});
}

RpcError internalError(const QString& message) {
    return rpcError(QStringLiteral("internal_error"), message);
}

// The registry knows the controls only for commands that modify.
std::optional<RpcError> checkRead(const QJsonObject& controls, std::int64_t revision) {
    for (auto it = controls.begin(); it != controls.end(); ++it) {
        const QJsonValue value = it.value();
        if (it.key() == u"if_revision") {
            const qint64 wanted = value.toInteger(-1);
            if (!value.isDouble() || wanted < 0)
                return invalidParams(QStringLiteral("if_revision must be a revision number."),
                                     it.key());
            if (wanted != revision)
                return rpcError(
                    QStringLiteral("revision_conflict"),
                    QStringLiteral("The project has changed: it is at revision %1.").arg(revision),
                    QStringLiteral("Read project.info and reconsider the call."));
        } else if (it.key() != u"dry_run") {
            return invalidParams(
                QStringLiteral("This command changes nothing, so it has no %1.").arg(it.key()),
                it.key());
        } else if (!value.isBool()) {
            return invalidParams(QStringLiteral("dry_run must be true or false."), it.key());
        } else if (value.toBool()) {
            return invalidParams(
                QStringLiteral("This command changes nothing, so there is nothing to preview."),
                it.key());
        }
    }
    return std::nullopt;
}

} // namespace

RpcError cancelledError(proto::Role by) {
    return rpcError(QStringLiteral("cancelled"), QStringLiteral("The command was cancelled."), {},
                    {{QStringLiteral("by"), proto::roleName(by)}});
}

// Turns the reply into bytes before the commit, since a reply that is too large must refuse
// the command and not follow it.
class Engine::Watch final : public doc::RunWatch {
public:
    Watch(Job& job, const Loaded& loaded) : m_job(job), m_loaded(loaded) {}

    bool isCancelled() const override { return m_job.cancelledBy().has_value(); }
    void progress(std::optional<double> fraction, const QString& message) override {
        m_job.report(fraction, message);
    }
    std::optional<doc::Error> admit(const doc::Reply& reply, const doc::Project* after) override;

    QByteArray payload;
    doc::ChangedIds changes;
    std::int64_t revision = 0;

private:
    Job& m_job;
    const Loaded& m_loaded;
};

std::optional<doc::Error> Engine::Watch::admit(const doc::Reply& reply, const doc::Project* after) {
    if (after && m_loaded.check)
        if (auto error = m_loaded.check(*after))
            return error;

    QJsonObject result{{QStringLiteral("revision"), qint64(reply.revision)},
                       {QStringLiteral("value"), QJsonObject()}};
    QJsonObject counts;
    bool truncated = false;
    const auto addList = [&](const QString& name, const std::vector<doc::Id>& ids) {
        QJsonArray first;
        for (std::size_t i = 0; i < std::min(ids.size(), kListedIds); ++i)
            first.append(ids[i]);
        result.insert(name, first);
        counts.insert(name, qint64(ids.size()));
        truncated = truncated || ids.size() > kListedIds;
    };
    addList(QStringLiteral("created"), reply.changes.created);
    addList(QStringLiteral("changed"), reply.changes.changed);
    addList(QStringLiteral("deleted"), reply.changes.deleted);
    if (truncated) {
        result.insert(QStringLiteral("truncated"), true);
        result.insert(QStringLiteral("counts"), counts);
    }

    const auto without = proto::resultPayload(m_job.call().request, result);
    result.insert(QStringLiteral("value"), reply.value);
    auto whole = proto::resultPayload(m_job.call().request, result);
    if (!without || !whole)
        return doc::Error{QStringLiteral("internal_error"),
                          QStringLiteral("The result of %1 cannot be sent.").arg(m_job.call().name),
                          {},
                          {}};
    // 2 for the {} that stands for the value in `without`.
    if (const qint64 size = whole->size() - without->size() + 2;
        size > kLargestValue || whole->size() > proto::kLargestMessage)
        return doc::Error{
            QStringLiteral("limit"),
            QStringLiteral("The result is too large to send."),
            QStringLiteral("Ask for fewer objects, or for a page if the command has offset and "
                           "limit."),
            {},
            std::nullopt,
            {{QStringLiteral("measured"), size}, {QStringLiteral("allowed"), kLargestValue}}};
    payload = *std::move(whole);
    changes = reply.changes;
    revision = reply.revision;
    // Last, so that it can be cancelled during all of the above.
    if (!m_job.close())
        return doc::CommandContext::cancelled();
    return std::nullopt;
}

Engine::Engine(const doc::Registry& commands, Loader load, std::function<void(Done)> deliver)
    : m_commands(commands), m_load(std::move(load)), m_deliver(std::move(deliver)),
      m_inThread(std::make_unique<QObject>()) {
    m_thread.setObjectName(QStringLiteral("commands"));
    m_thread.setStackSize(kStack);
    m_inThread->moveToThread(&m_thread);
    m_thread.start();
}

Engine::~Engine() {
    m_thread.quit();
    m_thread.wait();
}

void Engine::run(std::shared_ptr<Job> job) {
    QMetaObject::invokeMethod(
        m_inThread.get(), [this, given = std::move(job)] { execute(given); }, Qt::QueuedConnection);
}

void Engine::setWindow(std::int64_t window) {
    QMetaObject::invokeMethod(
        m_inThread.get(),
        [this, window] {
            m_window = window;
            clearSelection();
        },
        Qt::QueuedConnection);
}

void Engine::clearSelection() {
    if (m_loaded.session)
        m_loaded.session->setSelection(m_window != 0 ? std::optional(std::vector<doc::Id>())
                                                     : std::nullopt);
}

void Engine::execute(std::shared_ptr<Job> job) {
    Done done;
    done.job = job;
    Watch watch(*job, m_loaded);
    std::optional<RpcError> error;
    try {
        error = attempt(*job, watch);
    } catch (const std::exception& e) {
        // Most likely the memory. Session changes nothing before all is ready for it.
        error = internalError(QStringLiteral("%1 failed: %2")
                                  .arg(job->call().name, QString::fromLocal8Bit(e.what())));
    }
    job->close();
    const doc::Session* session = m_loaded.session.get();
    const std::int64_t revision = session ? session->revision() : 0;
    if (const auto by = job->cancelledBy()) {
        done.outcome = Done::Outcome::Cancelled;
        error = cancelledError(*by);
    } else if (!error) {
        done.outcome = Done::Outcome::Done;
        done.reply = std::move(watch.payload);
        done.changes = std::move(watch.changes);
        done.revision = watch.revision;
        done.savedRevision = m_loaded.savedRevision;
    }
    if (error)
        done.reply = proto::errorPayload(job->call().request, *error, revision);
    if (session) {
        done.current = {revision, session->version()};
        done.window = m_window;
        done.generation = session->selectionGeneration();
        done.selected = session->selection() ? qint64(session->selection()->size()) : 0;
    }
    m_deliver(std::move(done));
}

std::optional<RpcError> Engine::attempt(const Job& job, Watch& watch) {
    const Job::Call& call = job.call();
    if (watch.isCancelled())
        return std::nullopt; // execute() sees it
    const auto command = m_commands.lookUp(call.name);
    if (!command)
        return rpcError(command.error());
    if (call.loads)
        return loadProject(job, *command.value(), watch);
    if (!m_loaded.session)
        return internalError(QStringLiteral("There is no project yet."));

    QJsonObject given = call.args;
    if (command.value()->effect == doc::Command::Effect::Modifies) {
        for (auto it = call.controls.begin(); it != call.controls.end(); ++it)
            given.insert(it.key(), it.value());
    } else if (auto error = checkRead(call.controls, m_loaded.session->revision())) {
        return error;
    }
    const auto reply =
        m_loaded.session->run(call.name, given, authorOf(call.role), call.client, &watch);
    if (!reply) {
        // To the registry the controls are arguments, to the protocol they are parameters.
        doc::Error error = reply.error();
        if (call.controls.contains(error.argument) &&
            (error.code == u"wrong_type" || error.code == u"out_of_range" ||
             error.code == u"invalid_format"))
            error.code = QStringLiteral("invalid_params");
        return rpcError(error);
    }
    return std::nullopt;
}

std::optional<RpcError> Engine::loadProject(const Job& job, const doc::Command& command,
                                            Watch& watch) {
    if (auto error = checkRead(job.call().controls, 0))
        return error;
    const auto arguments = m_commands.check(command, job.call().args);
    if (!arguments)
        return rpcError(arguments.error());
    auto loaded = m_load(arguments.value(), watch);
    if (!loaded)
        return rpcError(loaded.error());
    Loaded project = std::move(loaded).value();
    if (const auto error =
            watch.admit({project.value, project.session->revision(), false, {}}, nullptr))
        return rpcError(*error);
    m_loaded = std::move(project);
    clearSelection();
    return std::nullopt;
}

} // namespace hobel::host
