// SPDX-License-Identifier: EUPL-1.2
#include "hobel/engine.h"

#include "doc/system_path.h"
#include "proto/frame.h"
#include "proto/private_dir.h"

#include <QDir>
#include <QFileInfo>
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

const QString kResults = QStringLiteral("results"); // of project.batch

// Takes ids off the ends of the longest lists of ids in what a command changed and what the
// steps of a batch changed, until the value is smaller by `excess` bytes. For `ids`, `ids_total`
// then says how many there are, and so on. Such a list is a convenience: which objects a change
// made or changed can be asked for in pages. Refusing the change for it would be worse.
QJsonObject withShorterLists(QJsonObject value, qint64 excess) {
    // How many bytes the ids at each place take, over all lists: quotes and a comma around each.
    std::vector<qint64> bytes;
    const auto measure = [&](const QJsonObject& of) {
        for (const QString& name : doc::shortenedLists(of.keys())) {
            const QJsonArray ids = of.value(name).toArray();
            if (std::size_t(ids.size()) > bytes.size())
                bytes.resize(std::size_t(ids.size()));
            for (qsizetype i = 0; i < ids.size(); ++i)
                bytes[std::size_t(i)] += ids[i].toString().toUtf8().size() + 3;
            // A total takes some itself.
            if (!ids.isEmpty())
                excess += 32;
        }
    };
    QJsonArray results = value.value(kResults).toArray();
    measure(value);
    for (const QJsonValue& step : std::as_const(results))
        measure(step.toObject());
    while (!bytes.empty() && excess > 0) {
        excess -= bytes.back();
        bytes.pop_back();
    }

    const auto shorten = [&](QJsonObject& of) {
        for (const QString& name : doc::shortenedLists(of.keys())) {
            const QJsonArray ids = of.value(name).toArray();
            if (std::size_t(ids.size()) <= bytes.size())
                continue;
            QJsonArray first;
            for (qsizetype i = 0; i < qsizetype(bytes.size()); ++i)
                first.append(ids[i]);
            of.insert(name, first);
            of.insert(doc::totalOf(name), qint64(ids.size()));
        }
    };
    shorten(value);
    for (qsizetype i = 0; i < results.size(); ++i) {
        QJsonObject step = results[i].toObject();
        shorten(step);
        results[i] = step;
    }
    if (value.contains(kResults))
        value.insert(kResults, results);
    return value;
}

// Where project.save-as shall write. The file may exist or not.
doc::Result<proto::ProjectPath> destination(const QString& path) {
    using proto::ProjectPath;
    // The folder a host runs in means nothing to anybody.
    if (!QDir::isAbsolutePath(path))
        return doc::Error{QStringLiteral("invalid_path"),
                          QStringLiteral("The path must be absolute."),
                          {},
                          QStringLiteral("path")};
    auto found = ProjectPath::of(path, ProjectPath::For::Existing);
    if (!found && found.error().code == u"not_found")
        found = ProjectPath::of(path, ProjectPath::For::New);
    // Another program can have made it in between. Whether it may be replaced is asked later. A
    // link that leads nowhere stays refused.
    if (!found && found.error().code == u"already_exists")
        if (auto there = ProjectPath::of(path, ProjectPath::For::Existing))
            return there;
    return found;
}

// Whether two paths in one folder are the same entry of it, which a disk that ignores case finds
// under both. A second name for a file is another entry.
bool isOneEntry(const QString& a, const QString& b) {
    const auto name = [](const QString& path) {
        return QFileInfo(path).fileName().normalized(QString::NormalizationForm_C);
    };
    if (name(a).compare(name(b), Qt::CaseInsensitive) != 0)
        return false;
    const auto one = proto::fileFacts(doc::systemPath(a));
    const auto other = proto::fileFacts(doc::systemPath(b));
    return one && other && one->names == 1 && one->isSame(*other);
}

// The path without empty parts, "." and "..". Up to the last ".." its links are followed, since
// that is not the folder the text names if a link comes before it. The rest stays as it was given.
QString tidied(const QString& path) {
    const qsizetype up = path.lastIndexOf(u"/../");
    if (up < 0)
        return QDir::cleanPath(path);
    const QString before = proto::withoutLinks(path.first(up + 3)).value_or(QString());
    return before.isEmpty() ? QString() : QDir::cleanPath(before + path.sliced(up + 3));
}

// Where the first folder of a path ends at the earliest. On Windows "//server/share/" is the root:
// the server alone would be a folder of the current drive.
qsizetype behindRoot(const QString& path) {
    if (!path.startsWith(u"//"))
        return 1;
    for (qsizetype at = 2, parts = 0; (at = path.indexOf(u'/', at)) > 0; ++at)
        if (++parts == 2)
            return at + 1;
    return path.size();
}

// Whether the text of the project's path comes up while the links of the path are followed, one
// folder after the other. What the project's own folder leads to by now does not matter then, nor
// does a link further up in the path.
bool passes(const proto::ProjectPath& project, const QString& path) {
    const QString name = tidied(path);
    if (name == project.file())
        return true;
    for (qsizetype end = name.indexOf(u'/', behindRoot(name)); end > 0;
         end = name.indexOf(u'/', end + 1)) {
        const QString folder = name.first(end);
        if (folder.endsWith(u':'))
            continue; // on Windows that is the current folder of the drive
        const QString before = proto::withoutLinks(folder).value_or(QString());
        if (!before.isEmpty() && QDir::cleanPath(before + name.sliced(end)) == project.file())
            return true;
    }
    return false;
}

// Whether the path leads to the project's own place, and not only to the same file. It is still
// that place if something else has got there: a link, or nothing.
bool isAt(const proto::ProjectPath& project, const QString& path) {
    if (project.isUntitled())
        return false;
    // A separator at the end counts for nothing, as in ProjectPath.
    QString name = QDir::fromNativeSeparators(path);
    while (name.endsWith(u'/'))
        name.chop(1);
    const QFileInfo asked(name);
    if (passes(project, name) || proto::withoutLinks(name) == project.file())
        return true;
    // If the project's folder has been moved and a link leads there, the file's new path is not the
    // project's: another host can have it open under that.
    const QFileInfo own(project.file());
    if (proto::withoutLinks(asked.path()) != own.path())
        return false;
    return asked.fileName() == own.fileName() || isOneEntry(name, project.file());
}

// The registry's folder may have been removed and made again while this host runs. Whoever looks
// for a host looks into the new one.
doc::Result<proto::PathLock> lockAsNow(const proto::Registry& registry,
                                       const proto::ProjectPath& path) {
    const auto now = registry.reopened();
    if (!now)
        return now.error();
    return proto::PathLock::take(now.value(), path);
}

// Takes a move back that has not been finished, whatever the reason.
class Move {
public:
    explicit Move(proto::Registration& registration) : m_registration(registration) {}
    ~Move() { m_registration.cancelMove(); }
    Move(const Move&) = delete;
    Move& operator=(const Move&) = delete;

private:
    proto::Registration& m_registration;
};

} // namespace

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

RpcError cancelledError(proto::Role by) {
    return rpcError(QStringLiteral("cancelled"), QStringLiteral("The command was cancelled."), {},
                    {{QStringLiteral("by"), proto::roleName(by)}});
}

// Turns the reply into bytes before the commit, since a reply that is too large must refuse
// the command and not follow it.
class Engine::Watch final : public doc::RunWatch {
public:
    Watch(Job& job, const Loaded& loaded, Journal* journal)
        : m_job(job), m_loaded(loaded), m_journal(journal) {}

    bool isCancelled() const override { return m_job.cancelledBy().has_value(); }
    void progress(std::optional<double> fraction, const QString& message) override {
        m_job.report(fraction, message);
    }
    std::optional<doc::Error> admit(const doc::Reply& reply, const doc::Project* after) override;
    std::optional<doc::Error> record(const doc::Commit& commit) override {
        return m_journal->commit(commit, m_loaded.session->history());
    }

    QByteArray payload;
    doc::ChangedIds changes;
    std::int64_t revision = 0;

private:
    Job& m_job;
    const Loaded& m_loaded;
    Journal* m_journal; // null until a project is loaded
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
    // 2 for the {} that stands for the value in `without`.
    const auto sizeOfValue = [&] { return whole->size() - without->size() + 2; };
    if (reply.modifies && without && whole && sizeOfValue() > kLargestValue) {
        result.insert(QStringLiteral("value"),
                      withShorterLists(reply.value, sizeOfValue() - kLargestValue));
        whole = proto::resultPayload(m_job.call().request, result);
    }
    if (!without || !whole)
        return doc::Error{QStringLiteral("internal_error"),
                          QStringLiteral("The result of %1 cannot be sent.").arg(m_job.call().name),
                          {},
                          {}};
    if (const qint64 size = sizeOfValue();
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

Engine::Engine(const doc::Registry& commands, proto::Registration& registration, proto::Mode mode,
               Loader load, JournalFolder journals, std::function<void(Done)> deliver)
    : m_commands(commands), m_registration(registration), m_mode(mode), m_load(std::move(load)),
      m_deliver(std::move(deliver)), m_journals(std::move(journals)),
      m_inThread(std::make_unique<QObject>()) {
    m_thread.setObjectName(QStringLiteral("commands"));
    m_thread.setStackSize(kStack);
    m_inThread->moveToThread(&m_thread);
    m_thread.start();
}

Engine::~Engine() {
    m_thread.quit();
    m_thread.wait();
    if (m_loaded.session &&
        (m_isDiscarded || m_loaded.session->revision() <= m_loaded.savedRevision.value_or(0)))
        m_journal->remove();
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
    Watch watch(*job, m_loaded, m_journal.get());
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
        if (job->call().kind != Job::Kind::Command) {
            done.path = m_registration.path();
            done.savedRevision = m_loaded.savedRevision;
        }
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
    if (call.kind == Job::Kind::Load)
        return loadProject(job, *command.value(), watch);
    if (!m_loaded.session)
        return internalError(QStringLiteral("There is no project yet."));
    if (call.kind != Job::Kind::Command)
        return saveProject(job, *command.value(), watch);

    QJsonObject given = call.args;
    const bool modifies = command.value()->effect == doc::Command::Effect::Modifies;
    if (modifies) {
        for (auto it = call.controls.begin(); it != call.controls.end(); ++it)
            given.insert(it.key(), it.value());
    } else if (auto error = checkRead(call.controls, m_loaded.session->revision())) {
        return error;
    }
    if (modifies)
        m_journal->begin(call.name, call.args);
    const auto reply =
        m_loaded.session->run(call.name, given, authorOf(call.role), call.client, &watch);
    if (modifies)
        m_journal->ended();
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
    std::unique_ptr<Journal> journal;
    auto loaded = m_mode == proto::Mode::Recover ? recover(arguments.value(), watch, journal)
                                                 : load(arguments.value(), watch);
    if (!loaded)
        return rpcError(loaded.error());
    Loaded project = std::move(loaded).value();
    if (const auto error =
            watch.admit({project.value, project.session->revision(), false, {}}, nullptr))
        return rpcError(*error);
    if (journal)
        journal->ended(); // it is told now, and the next crash must not name the same command
    else
        journal = std::make_unique<Journal>(
            m_journals, SavedFile{m_registration.path(), project.hash, project.savedRevision});
    m_journal = std::move(journal);
    m_loaded = std::move(project);
    clearSelection();
    return std::nullopt;
}

doc::Result<Loaded> Engine::load(const doc::Arguments& arguments, Watch& watch) {
    if (auto error = Journal::makeWay(m_journals, m_registration.path(), m_commands))
        return std::move(*error);
    return m_load({m_mode, m_registration.path()}, arguments, watch);
}

doc::Result<Loaded> Engine::recover(const doc::Arguments& arguments, Watch& watch,
                                    std::unique_ptr<Journal>& journal) {
    watch.progress(std::nullopt, QStringLiteral("Recovering the project"));
    auto read = Journal::find(m_journals, m_registration.path(), m_commands);
    if (!read) {
        doc::Error error = read.error();
        // Otherwise nobody could open the file either.
        if (error.code == u"damaged")
            if (const auto aside = Journal::setAside(m_journals, m_registration.path())) {
                error.hint = QStringLiteral("The recovery data is kept in \"%1\".").arg(*aside);
                const proto::ProjectPath& path = m_registration.path();
                if (!path.isUntitled() && QFileInfo::exists(path.file()))
                    error.hint.prepend(
                        QStringLiteral("The file can be opened as it was last saved. "));
                error.data.insert(QStringLiteral("kept"), *aside);
            }
        return error;
    }
    if (!read.value()) {
        doc::Error error{QStringLiteral("not_found"),
                         QStringLiteral("There is nothing to recover."),
                         QStringLiteral("Use project.open."),
                         {}};
        QStringList files = Journal::movedFrom(m_journals, m_registration.path());
        if (!files.isEmpty()) {
            const QString newest = files.takeFirst();
            error.hint =
                QStringLiteral("It was saved as \"%1\" just before the program ended.").arg(newest);
            error.data.insert(QStringLiteral("moved_to"), newest);
        }
        if (!files.isEmpty())
            error.data.insert(QStringLiteral("also_moved_to"), QJsonArray::fromStringList(files));
        return error;
    }
    Journal::Found found = *std::move(read).value();
    const std::optional<QJsonObject> note = settle(found);

    const SavedFile& file = found.journal->file();
    auto loaded = m_load({m_mode, file.path, file.hash}, arguments, watch);
    if (!loaded)
        return loaded;
    Loaded project = std::move(loaded).value();
    project.session = std::move(found.session);
    project.hash = file.hash;
    project.savedRevision = file.revision;
    if (!found.interrupted.isEmpty())
        project.value.insert(QStringLiteral("interrupted"), found.interrupted);
    if (note) {
        QJsonArray notes = project.value.value(u"notes").toArray();
        notes.append(*note);
        project.value.insert(QStringLiteral("notes"), notes);
    }
    journal = std::move(found.journal);
    return project;
}

// Finds out whether the last save took place, and has the journal say so.
std::optional<QJsonObject> Engine::settle(Journal::Found& found) {
    using proto::ProjectPath;
    if (!found.unconfirmed)
        return std::nullopt;
    const Journal::Unconfirmed& save = *found.unconfirmed;
    Journal& journal = *found.journal;
    const bool isHere = save.key == m_registration.path().key();
    const auto staysHere = [&](const QString& message) -> std::optional<QJsonObject> {
        journal.withdraw();
        if (isHere)
            return std::nullopt;
        return QJsonObject{{QStringLiteral("code"), QStringLiteral("save_unconfirmed")},
                           {QStringLiteral("message"), message.arg(save.file)},
                           {QStringLiteral("path"), save.file}};
    };
    if (!save.hasTakenPlace())
        return staysHere(
            QStringLiteral("The program ended while the project was being saved as \"%1\". "
                           "Nothing shows that this was finished. Look at that file too."));
    if (isHere) {
        journal.confirm(m_registration.path(), save);
        return std::nullopt;
    }

    // It has another path now, if nobody else has that.
    const QString isTaken =
        QStringLiteral("The project was saved as \"%1\" just before the program ended. It could "
                       "not go on with that file, for example because another program has it "
                       "open. So it goes on with the one that it had before.");
    const auto path = ProjectPath::of(save.file, ProjectPath::For::Existing);
    if (!path || path.value().key() != save.key)
        return staysHere(isTaken);
    auto lock = lockAsNow(m_registration.registry(), path.value());
    const Move move(m_registration);
    if (!lock || m_registration.startMove(std::move(lock).value()) ||
        !journal.confirm(path.value(), save))
        return staysHere(isTaken);
    m_registration.finishMove();
    return std::nullopt;
}

std::optional<RpcError> Engine::saveProject(const Job& job, const doc::Command& command,
                                            Watch& watch) {
    using proto::ProjectPath;
    const Job::Call& call = job.call();
    if (auto error = checkRead(call.controls, m_loaded.session->revision()))
        return error;
    const auto checked = m_commands.check(command, call.args);
    if (!checked)
        return rpcError(checked.error());
    const doc::Arguments& arguments = checked.value();
    const bool mayOverwrite = arguments.has("overwrite") && arguments.boolean("overwrite");

    const ProjectPath current = m_registration.path();
    ProjectPath target = current;
    std::optional<proto::PathLock> lock;
    if (call.name == u"project.save-as") {
        const QString asked = arguments.text("path");
        const auto given = destination(asked);
        if (!given && given.error().code == u"invalid_path")
            return rpcError(given.error());
        // Whatever is at its own path by now, a second name for the file, a link or a pipe,
        // project.save deals with it, and so does this.
        if (!isAt(current, asked)) {
            if (!given)
                return rpcError(given.error());
            target = given.value();
        }
        if (!(target == current)) {
            auto taken = lockAsNow(m_registration.registry(), target);
            if (!taken)
                return rpcError(taken.error());
            lock.emplace(std::move(taken).value());
            // Before it was locked, it could have become another name for some other file.
            const auto again = destination(arguments.text("path"));
            if (!again)
                return rpcError(again.error());
            if (!(again.value() == target))
                return rpcError(QStringLiteral("busy"),
                                QStringLiteral("The file was moved while it was being locked."),
                                QStringLiteral("Try again."));
            if (const auto error = Journal::makeWay(m_journals, target, m_commands))
                return rpcError(*error);
        }
    } else {
        if (arguments.has("path"))
            if (const QString believed = arguments.text("path");
                believed != current.shared() && believed != current.toPass())
                return rpcError(QStringLiteral("path_changed"),
                                QStringLiteral("The project has another path now."),
                                QStringLiteral("Make sure that it is meant to be written there."),
                                {{QStringLiteral("path"), current.shared()}});
        if (current.isUntitled())
            return rpcError(QStringLiteral("no_path"),
                            QStringLiteral("The project has no file yet."),
                            QStringLiteral("Use project.save-as."));
    }
    if (!m_loaded.save)
        return internalError(QStringLiteral("This project cannot be saved."));

    // project.close promises no value.
    const QJsonObject value = call.kind == Job::Kind::Close
                                  ? QJsonObject()
                                  : QJsonObject{{QStringLiteral("path"), target.toPass()}};
    const std::int64_t revision = m_loaded.session->revision();
    const bool isMoving = lock.has_value();
    const Move move(m_registration);
    if (const auto error =
            m_loaded.save({target.file(), isMoving, mayOverwrite}, m_loaded.session->project(),
                          watch, [&](const QByteArray& hash) -> std::optional<doc::Error> {
                              // Before the file is there: nobody may open it as a project of its
                              // own.
                              if (isMoving)
                                  if (auto refused = m_registration.startMove(*std::move(lock)))
                                      return refused;
                              if (auto refused = watch.admit({value, revision, false, {}}, nullptr))
                                  return refused;
                              m_journal->saving({target, hash, revision});
                              return std::nullopt;
                          })) {
        m_journal->notSaved();
        return rpcError(*error);
    }
    m_journal->saved();
    if (isMoving)
        m_registration.finishMove();
    m_loaded.savedRevision = revision;
    return std::nullopt;
}

} // namespace hobel::host
