// SPDX-License-Identifier: EUPL-1.2
#include "hobel/journal.h"

#include "doc/system_path.h"
#include "io/disk.h"
#include "io/doc_bytes.h"
#include "io/staged_file.h"
#include "proto/private_dir.h"

#include <QCborMap>
#include <QCborValue>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QStandardPaths>

#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

namespace hobel::host {
namespace {

using doc::Commit;
using doc::Error;
using doc::History;
using doc::Result;
using io::FileRecord;
using io::RecordFile;
using proto::ProjectPath;

// To be raised with every change to the records or to io/doc_bytes.h. Older versions of the
// program then do not read them.
constexpr qint64 kFormat = 2;
// Since then a format only added to the one before. 2 brought text along a curve.
constexpr qint64 kOldestFormat = 1;

bool canRead(std::optional<std::int64_t> format) {
    return format && *format >= kOldestFormat && *format <= kFormat;
}

// The records, in this order: Start, Base, Past for each step that can be undone or redone,
// Ready, and then the others as they happen.
enum Kind : quint32 {
    kStart = 1, // kFormat, and the project's file
    kBase,      // the oldest version that can be reached
    kPast,      // a step from there on, as a commit
    kReady,     // where in the history the project is
    kBegin,     // a command
    kEnded,     // without a commit
    kCommit,
    kSaving, // a file
    kSaved,
    kNotSaved
};

constexpr qint64 kMostWaste = qint64(32) << 20;
// What says where the project is and how far. The records with more hold parts of the project.
constexpr qint64 kMostToLookAt = qint64(1) << 20;
constexpr qsizetype kMostArguments = 64 * 1024; // enough to find a bug with

// Added to the path while the journal is written anew.
constexpr QLatin1StringView kFresh(".new");

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

// To go on writing. Nothing if it cannot be opened or is not whole.
std::unique_ptr<RecordFile> openAtEnd(const QString& path) {
    auto opened = RecordFile::open(path);
    auto* file = std::get_if<0>(&opened);
    if (!file)
        return nullptr;
    FileRecord record;
    auto read = RecordFile::Read::Record;
    while (read == RecordFile::Read::Record)
        read = (*file)->read(record, 0);
    return read == RecordFile::Read::End ? std::move(*file) : nullptr;
}

Error damaged() {
    return {text("damaged"), text("The recovery data of this project is damaged."), {}, {}};
}

Error cannotWrite(const QString& why) {
    return {text("write_failed"),
            text("The change cannot be written down for a recovery: %1").arg(why),
            text("Save the project, and make sure that there is room on the disk."),
            {}};
}

// ---- Small records

// A file as the records name it.
struct Named {
    QString key;
    QString file;
    std::optional<QByteArray> hash;
    std::optional<std::int64_t> revision;
};

QByteArray bytesOf(const SavedFile& file) {
    QCborMap map{{text("format"), kFormat},
                 {text("key"), file.path.key()},
                 {text("file"), file.path.toPass()}};
    if (file.hash)
        map.insert(text("hash"), *file.hash);
    if (file.revision)
        map.insert(text("revision"), qint64(*file.revision));
    return map.toCborValue().toCbor();
}

QCborMap mapFrom(const QByteArray& bytes) {
    return QCborValue::fromCbor(bytes).toMap();
}

std::optional<std::int64_t> number(const QCborMap& map, const char* name) {
    const QCborValue value = map.value(text(name));
    return value.isInteger() && value.toInteger() >= 0 ? std::optional(value.toInteger())
                                                       : std::nullopt;
}

std::optional<Named> namedFrom(const QCborMap& map) {
    Named named{map.value(text("key")).toString(), map.value(text("file")).toString(), std::nullopt,
                number(map, "revision")};
    if (const QCborValue hash = map.value(text("hash")); hash.isByteArray())
        named.hash = hash.toByteArray();
    if (named.key.isEmpty() || named.file.isEmpty())
        return std::nullopt;
    return named;
}

// ---- The history

// The counters never go back, so all versions may have the latest ones.
doc::ProjectPtr withNext(doc::Project project, const doc::NextIds& next) {
    project.next = next;
    return std::make_shared<const doc::Project>(std::move(project));
}

// Reads a journal from its start, one record after the other.
class Reader {
public:
    explicit Reader(const doc::Registry& commands) : m_commands(commands) {}

    // Nothing if it fits what came before.
    std::optional<Error> take(const FileRecord& record);
    // After the last one.
    std::optional<Error> finish() const;

    std::unique_ptr<doc::Session> session;
    std::int64_t format = 0;
    Named saved;
    std::optional<Named> announced;
    QByteArray begin; // of the command that was running, if any
    std::vector<qint64> steps;
    qint64 waste = 0;

private:
    bool takeStart(const FileRecord& record);
    bool takeEvent(const FileRecord& record);

    const doc::Registry& m_commands;
    History m_history;
    bool m_hasStarted = false;
};

std::optional<Error> Reader::take(const FileRecord& record) {
    if (!m_hasStarted) {
        const QCborMap map = mapFrom(record.bytes);
        const auto named = namedFrom(map);
        if (record.kind != kStart || !named)
            return damaged();
        const auto written = number(map, "format");
        if (!canRead(written))
            return Error{text("other_version"),
                         text("Another version of this program has written the recovery data of "
                              "this project."),
                         {},
                         {}};
        saved = *named;
        format = *written;
        m_hasStarted = true;
        return std::nullopt;
    }
    if (session ? takeEvent(record) : takeStart(record))
        return std::nullopt;
    return damaged();
}

bool Reader::takeStart(const FileRecord& record) {
    if (record.kind == kBase && m_history.versions.empty()) {
        auto project = io::projectFrom(record.bytes);
        if (!project || !doc::problems(*project).isEmpty())
            return false;
        m_history.versions.push_back(std::make_shared<const doc::Project>(std::move(*project)));
        return true;
    }
    if (m_history.versions.empty())
        return false;
    if (record.kind == kPast) {
        auto commit = io::commitFrom(record.bytes);
        if (!commit || commit->kind != Commit::Kind::Step)
            return false;
        auto after = doc::apply(*m_history.versions.back(), commit->delta);
        if (!after)
            return false;
        m_history.versions.push_back(std::make_shared<const doc::Project>(std::move(*after)));
        m_history.steps.push_back(std::move(commit->step));
        steps.push_back(record.bytes.size());
        return true;
    }
    const QCborMap map = mapFrom(record.bytes);
    const auto cursor = number(map, "cursor");
    const auto revision = number(map, "revision");
    if (record.kind != kReady || !cursor || !revision ||
        std::size_t(*cursor) >= m_history.versions.size())
        return false;
    m_history.cursor = std::size_t(*cursor);
    m_history.revision = *revision;
    session = std::make_unique<doc::Session>(m_commands, std::move(m_history));
    return true;
}

bool Reader::takeEvent(const FileRecord& record) {
    switch (record.kind) {
    case kBegin:
        begin = record.bytes;
        waste += record.bytes.size();
        return true;
    case kEnded:
        begin.clear();
        return true;
    case kCommit: {
        const auto commit = io::commitFrom(record.bytes);
        const std::size_t reached = session->history().cursor;
        if (!commit || !session->replay(*commit))
            return false;
        begin.clear();
        if (commit->kind != Commit::Kind::Step) {
            waste += record.bytes.size();
            return true;
        }
        for (; steps.size() > reached; steps.pop_back())
            waste += steps.back();
        steps.push_back(record.bytes.size());
        return true;
    }
    case kSaving:
        announced = namedFrom(mapFrom(record.bytes));
        return announced && announced->hash && announced->revision;
    case kSaved:
        if (!announced)
            return false;
        saved = *std::exchange(announced, std::nullopt);
        return true;
    case kNotSaved:
        announced.reset();
        return true;
    default:
        return false;
    }
}

std::optional<Error> Reader::finish() const {
    // The steps between have been checked by fitting each other.
    if (!session || !doc::problems(session->project()).isEmpty())
        return damaged();
    return std::nullopt;
}

} // namespace

// ---- JournalFolder

JournalFolder JournalFolder::ofUser() {
    QString state = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation);
#ifdef Q_OS_WIN
    // Elsewhere Qt looks at this itself. Without it a test would work on the records of the user.
    const QString other = qEnvironmentVariable("XDG_STATE_HOME");
    if (QDir::isAbsolutePath(other))
        state = QDir::fromNativeSeparators(other);
#endif
    // Otherwise it would be a folder in the current directory.
    return JournalFolder(QDir::isAbsolutePath(state) ? state + text("/hobelcam/recovery")
                                                     : QString());
}

std::optional<Error> JournalFolder::make() const {
    if (m_path.isEmpty())
        return cannotWrite(text("there is no folder for it."));
    if (!QDir().mkpath(QFileInfo(m_path).path()))
        return cannotWrite(text("the folder \"%1\" cannot be made.").arg(m_path));
    const auto opened = proto::PrivateDir::open(doc::systemPath(m_path));
    if (const auto* error = std::get_if<proto::SystemError>(&opened))
        return cannotWrite((*error == proto::SystemError::Unsafe
                                ? text("others can enter the folder \"%1\", or it is a link.")
                                : text("the folder \"%1\" cannot be used."))
                               .arg(m_path));
    return std::nullopt;
}

QString JournalFolder::file(const QString& key) const {
    return m_path + u'/' + key + text(".journal");
}

QStringList JournalFolder::files() const {
    QStringList all;
    if (m_path.isEmpty())
        return all;
    const QDir folder(m_path);
    for (const QString& name : folder.entryList({text("*.journal")}, QDir::Files, QDir::Name))
        all << folder.filePath(name);
    // The program can have ended after it put the old one aside.
    for (const QString& name :
         folder.entryList({text("*.journal") + kFresh}, QDir::Files, QDir::Name))
        if (const QString path = folder.filePath(name).chopped(kFresh.size()); !all.contains(path))
            all << path;
    return all;
}

// ---- What a crash left

static std::optional<QString> putAside(const QString& file) {
    // Nobody keeps that many. It only has to end.
    for (int i = 1; i < 1000; ++i) {
        const QString aside = file + text(".damaged-%1").arg(i);
        // A link to nothing has the name too.
        const auto isTaken = [&] {
            return QFileInfo::exists(aside) || QFileInfo(aside).isSymLink();
        };
        // Looked at first, as each attempt can take a while.
        if (isTaken())
            continue;
        if (io::moveToFreeName(file, aside))
            return aside;
        if (!isTaken()) // then another name would not help
            break;
    }
    return std::nullopt;
}

Result<std::optional<Journal::Found>>
Journal::find(const JournalFolder& folder, const ProjectPath& path, const doc::Registry& commands) {
    const QString file = folder.file(path.key());
    const auto cannotOrder = [&](const QString& hint) {
        return Error{text("cannot_read"),
                     text("The recovery data of this project cannot be put in order."),
                     hint,
                     {}};
    };
    const auto mayNotChange = [&] {
        return cannotOrder(
            text("Make sure that files can be changed in \"%1\".").arg(QFileInfo(file).path()));
    };
    auto old = findIn(file, folder, path, commands);
    if (!QFileInfo::exists(file + kFresh) || (!old && old.error().code != u"damaged"))
        return old;
    // Its last record before the events says that it is whole.
    auto fresh = findIn(file + kFresh, folder, path, commands);
    if (!fresh || !fresh.value())
        return old;
    const auto savedAt = [](const Found& found) {
        return found.journal->file().revision.value_or(0);
    };
    std::optional<Found> whole = std::move(fresh).value();
    const Found& found = *whole;
    if (old && old.value()) {
        const Found& other = *old.value();
        if (found.session->revision() == other.session->revision() &&
            savedAt(found) >= savedAt(other) &&
            !(other.unconfirmed && other.unconfirmed->hasTakenPlace()) &&
            sameContent(found.session->project(), other.session->project()) &&
            whole->journal->m_file->sync()) {
            // It was written because the old one was in doubt: after an error of the disk that
            // one may be whole only until the computer stops. So the exchange is finished,
            // once the new one is on the disk for certain.
            old = std::optional<Found>(); // Windows replaces no file that is open
            if (!whole->journal->m_file->moveTo(file, true))
                return mayNotChange();
            return whole;
        }
        // The old one goes on from here. Left beside it, the new one would one day be taken for
        // the newer of the two, or go with it at the next save. But it may have what the old one
        // has lost, so it is kept.
        if (found.session->revision() <= other.session->revision() ||
            savedAt(found) < savedAt(other)) {
            whole.reset(); // Windows moves no file that is open
            if (!putAside(file + kFresh))
                return mayNotChange();
            return old;
        }
    } else if (!found.hasUnsaved()) {
        // Taken in place of a damaged one, it would hide that changes are missing. Without an old
        // one, the file of the project has all of it.
        if (old)
            whole->journal->m_file->remove();
        return old;
    }
    if (!old || old.value()) {
        old = std::optional<Found>(); // Windows moves no file that is open
        if (!putAside(file))
            return mayNotChange();
    }
    if (!whole->journal->m_file->moveTo(file, false))
        return cannotOrder(text("It is in \"%1\".").arg(file + kFresh));
    return whole;
}

Result<std::optional<Journal::Found>> Journal::findIn(const QString& name,
                                                      const JournalFolder& folder,
                                                      const ProjectPath& path,
                                                      const doc::Registry& commands) {
    const auto cannotRead = [] {
        return Error{
            text("cannot_read"), text("The recovery data of this project cannot be read."), {}, {}};
    };
    auto opened = RecordFile::open(name);
    if (const auto* problem = std::get_if<RecordFile::Problem>(&opened)) {
        if (*problem == RecordFile::Problem::Missing)
            return std::optional<Found>();
        if (*problem == RecordFile::Problem::Busy)
            return Error{text("busy"),
                         text("Another program has this project open."),
                         text("Close it there first."),
                         {}};
        return cannotRead();
    }
    std::unique_ptr<RecordFile> file = std::get<0>(std::move(opened));

    Reader reader(commands);
    FileRecord record;
    RecordFile::Read read = RecordFile::Read::Record;
    while ((read = file->read(record)) == RecordFile::Read::Record)
        if (auto error = reader.take(record)) {
            if (error->code == u"other_version")
                error->hint = text("Recover it with that version. To give the changes up, delete "
                                   "\"%1\".")
                                  .arg(folder.file(path.key()));
            return std::move(*error);
        }
    if (read == RecordFile::Read::Failed)
        return cannotRead();
    if (read == RecordFile::Read::Damaged)
        return damaged();
    if (auto error = reader.finish())
        return std::move(*error);

    // It is given the new name only once the save under that name has taken place.
    const QString key = path.key();
    if (reader.saved.key != key && reader.announced && reader.announced->key == key)
        reader.saved = *std::exchange(reader.announced, std::nullopt);
    if (reader.saved.key != key)
        return damaged();

    Found found;
    found.session = std::move(reader.session);
    found.interrupted = mapFrom(reader.begin).value(text("command")).toString();
    if (reader.announced)
        found.unconfirmed = Unconfirmed{reader.announced->key, reader.announced->file,
                                        *reader.announced->hash, *reader.announced->revision};
    found.journal = std::make_unique<Journal>(
        folder, SavedFile{path, reader.saved.hash, reader.saved.revision});
    Journal& journal = *found.journal;
    journal.m_file = std::move(file);
    journal.m_isNameOurs = true;
    journal.m_steps = std::move(reader.steps);
    journal.m_waste = reader.waste;
    journal.m_begin = std::move(reader.begin);
    // What a crash left of a record must not follow the next one.
    journal.m_isStale = read == RecordFile::Read::Torn && !journal.m_file->cut();
    journal.m_isOlder = reader.format != kFormat;
    return std::optional(std::move(found));
}

bool Journal::Unconfirmed::hasTakenPlace() const {
    return io::fileHash(file) == hash;
}

// Whether the project is ahead of its file, which has this key and at least this revision.
static bool isAhead(std::int64_t project, const QString& key, std::optional<std::int64_t> file,
                    const std::optional<Journal::Unconfirmed>& unconfirmed) {
    if (unconfirmed && unconfirmed->hasTakenPlace()) {
        if (unconfirmed->key != key)
            return true; // it is about another file now
        file = unconfirmed->revision;
    }
    return project > file.value_or(0);
}

bool Journal::Found::hasUnsaved() const {
    return isAhead(session->revision(), journal->file().path.key(), journal->file().revision,
                   unconfirmed);
}

std::optional<Journal::Glance> Journal::glance(const QString& path) {
    const QString key = QFileInfo(path).completeBaseName();
    auto old = glanceAt(path, key);
    // As in find().
    if (old && old->state != Glance::State::Damaged && old->state != Glance::State::NothingUnsaved)
        return old;
    // It may have everything, once it can be opened again.
    if (!old && (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) && !RecordFile::look(path))
        return old;
    auto fresh = glanceAt(path + kFresh, key);
    if (!fresh || !fresh->isItsOwn || fresh->state != Glance::State::Unsaved)
        return old;
    if (old && old->state == Glance::State::NothingUnsaved &&
        (fresh->revision <= old->revision || fresh->savedAt < old->savedAt))
        return old;
    return fresh;
}

std::optional<Journal::Glance> Journal::glanceAt(const QString& path, const QString& key) {
    const std::unique_ptr<RecordFile> file = RecordFile::look(path);
    FileRecord record;
    if (!file || file->read(record, kMostToLookAt) != RecordFile::Read::Record ||
        record.kind != kStart)
        return std::nullopt;
    const QCborMap start = mapFrom(record.bytes);
    auto saved = namedFrom(start);
    if (!saved)
        return std::nullopt;

    using State = Glance::State;
    Glance glance{State::Damaged, saved->file, path, QFileInfo(path).size(), {}, false, 0, 0};
    if (!canRead(number(start, "format"))) {
        glance.state = State::OtherVersion;
        return glance;
    }
    std::optional<Named> announced;
    std::optional<std::int64_t> revision;
    const auto move = [&] {
        glance.movedFrom = saved->key != announced->key ? saved->key : QString();
        saved = std::exchange(announced, std::nullopt);
    };
    RecordFile::Read read = RecordFile::Read::Record;
    while ((read = file->read(record, kMostToLookAt)) == RecordFile::Read::Record) {
        switch (record.kind) {
        case kReady:
            revision = number(mapFrom(record.bytes), "revision");
            break;
        case kCommit:
            if (revision)
                ++*revision;
            glance.movedFrom.clear();
            break;
        case kSaving:
            announced = namedFrom(mapFrom(record.bytes));
            break;
        case kSaved:
            if (announced)
                move();
            break;
        case kNotSaved:
            announced.reset();
            break;
        default:
            break;
        }
    }
    if (read == RecordFile::Read::Failed)
        return std::nullopt;

    // As in find(), which looks for the project under this name.
    if (saved->key != key && announced && announced->key == key)
        move();
    glance.project = saved->file;
    glance.isItsOwn = saved->key == key;
    if (read == RecordFile::Read::Damaged || saved->key != key || !revision)
        return glance;
    glance.revision = *revision;
    glance.savedAt = saved->revision.value_or(0);
    std::optional<Unconfirmed> unconfirmed;
    if (announced && announced->hash && announced->revision)
        unconfirmed =
            Unconfirmed{announced->key, announced->file, *announced->hash, *announced->revision};
    glance.state = isAhead(*revision, key, saved->revision, unconfirmed) ? State::Unsaved
                                                                         : State::NothingUnsaved;
    return glance;
}

QStringList Journal::movedFrom(const JournalFolder& folder, const ProjectPath& path) {
    std::vector<std::pair<QDateTime, QString>> found;
    for (const QString& file : folder.files())
        if (const auto seen = glance(file); seen && seen->isItsOwn && seen->movedFrom == path.key())
            found.emplace_back(QFileInfo(file).lastModified(), seen->project);
    std::ranges::stable_sort(found, std::greater(), &std::pair<QDateTime, QString>::first);
    QStringList projects;
    for (const auto& [when, project] : found)
        projects << project;
    return projects;
}

std::optional<Error> Journal::makeWay(const JournalFolder& folder, const ProjectPath& path,
                                      const doc::Registry& commands) {
    auto found = find(folder, path, commands);
    const bool isUnreadable =
        !found && (found.error().code == u"damaged" || found.error().code == u"other_version");
    if (!found && !isUnreadable)
        return found.error();
    if (found && !found.value())
        return std::nullopt;
    if (isUnreadable || found.value()->hasUnsaved())
        return Error{text("recovery_required"),
                     path.isUntitled()
                         ? text("A crash has left changes to this project that are not in a file.")
                         : text("A crash has left changes to \"%1\" that are not in that file.")
                               .arg(path.file()),
                     text("Recover it with project.recover, then save it, or close it with "
                          "discard."),
                     {}};
    found.value()->journal->remove();
    return std::nullopt;
}

std::optional<QString> Journal::setAside(const JournalFolder& folder, const ProjectPath& path) {
    const QString file = folder.file(path.key());
    const auto aside = putAside(file);
    // It may hold more. Under its old name the next save would remove it.
    if (aside)
        (void)io::moveToFreeName(file + kFresh, *aside + kFresh);
    return aside;
}

// ---- Writing

Journal::Journal(JournalFolder folder, SavedFile file)
    : m_folder(std::move(folder)), m_saved(std::move(file)) {}

void Journal::begin(const QString& command, const QJsonObject& arguments) {
    const QByteArray json = QJsonDocument(arguments).toJson(QJsonDocument::Compact);
    m_begin = QCborMap{{text("command"), command}, {text("arguments"), json.left(kMostArguments)}}
                  .toCborValue()
                  .toCbor();
    // Nothing depends on it, and commit() tells if the file takes no more.
    if (m_file && !m_isStale && !m_file->append(kBegin, m_begin))
        m_waste += m_begin.size();
}

void Journal::ended() {
    if (m_begin.isEmpty())
        return;
    m_begin.clear();
    if (m_file && !m_isStale)
        static_cast<void>(m_file->append(kEnded, {}));
}

std::optional<QString> Journal::writeHistory(RecordFile& to, const History& history) {
    if (auto why = to.append(kStart, bytesOf(m_saved)))
        return why;
    const doc::NextIds next = history.versions[history.cursor]->next;
    if (auto why = to.append(kBase, io::projectBytes(*withNext(*history.versions[0], next))))
        return why;
    std::vector<qint64> steps;
    for (std::size_t i = 0; i < history.steps.size(); ++i) {
        Commit commit;
        commit.step = history.steps[i];
        commit.delta = doc::difference(*history.versions[i], *history.versions[i + 1]);
        commit.delta.next = next;
        commit.next = next;
        const QByteArray bytes = io::commitBytes(commit);
        if (auto why = to.append(kPast, bytes))
            return why;
        steps.push_back(bytes.size());
    }
    const QCborMap ready{{text("cursor"), qint64(history.cursor)},
                         {text("revision"), qint64(history.revision)}};
    if (auto why = to.append(kReady, ready.toCborValue().toCbor()))
        return why;
    if (!m_begin.isEmpty())
        if (auto why = to.append(kBegin, m_begin))
            return why;
    m_steps = std::move(steps);
    m_waste = 0;
    return std::nullopt;
}

// Whether a crash cut it off before it was whole, so that it has nothing that the old one lacks.
static bool isUnfinished(RecordFile& file) {
    FileRecord record;
    RecordFile::Read read = RecordFile::Read::Record;
    while ((read = file.read(record, kMostToLookAt)) == RecordFile::Read::Record)
        // Another format may count its records in another way.
        if (record.kind == kReady ||
            (record.kind == kStart && !canRead(number(mapFrom(record.bytes), "format"))))
            return false;
    // Damage in its last records looks torn too, but does not make it shorter.
    return read == RecordFile::Read::End || (read == RecordFile::Read::Torn && file.endsInRecord());
}

// What lies there under the name of a new journal: left by a crash while the journal was written
// anew, or one that find() could not read. That one may have what the journal has lost, so it is
// kept. Gives why the name is still taken.
std::optional<QString> Journal::clearNewName() const {
    const QString name = path() + kFresh;
    auto left = RecordFile::open(name);
    if (const auto* problem = std::get_if<RecordFile::Problem>(&left)) {
        if (*problem == RecordFile::Problem::Missing)
            return std::nullopt;
        if (*problem == RecordFile::Problem::Busy)
            return text("another program has this project open.");
    } else if (isUnfinished(*std::get<0>(left))) {
        std::get<0>(left)->remove();
        return std::nullopt;
    }
    left = RecordFile::Problem::Missing; // Windows moves no file that is open
    if (putAside(name))
        return std::nullopt;
    return text("\"%1\" cannot be put aside.").arg(name);
}

// Another file takes the place of the one there, which is whole and on the disk before.
std::optional<Error> Journal::writeAnew(const History& history) {
    if (auto error = m_folder.make())
        return error;
    const QString isBusy = text("another program has this project open.");
    if (const auto why = clearNewName())
        return cannotWrite(*why);
    auto created = RecordFile::create(path() + kFresh);
    if (const auto* why = std::get_if<QString>(&created))
        return cannotWrite(*why);
    std::unique_ptr<RecordFile> file = std::get<0>(std::move(created));
    if (const auto why = writeHistory(*file, history)) {
        file->remove();
        return cannotWrite(*why);
    }
    if (m_isNameOurs && !file->sync()) {
        file->remove();
        return cannotWrite(text("the disk reported an error."));
    }
    // Asked of the disk while it can still answer: closing the file tells no error.
    const bool wasGood = m_file && !m_isStale && m_file->sync();
    // Windows replaces no file that is open.
    m_file.reset();
    if (!file->moveTo(path(), m_isNameOurs)) {
        file->remove();
        // The old one goes on, so that it can say that the command has ended.
        if (wasGood)
            m_file = openAtEnd(path());
        m_isStale = !m_file;
        return cannotWrite(QFileInfo::exists(path()) && !m_isNameOurs
                               ? isBusy
                               : text("its file cannot be replaced."));
    }
    m_file = std::move(file);
    m_isNameOurs = true;
    m_isStale = false;
    m_isOlder = false;
    return std::nullopt;
}

std::optional<Error> Journal::commit(const Commit& commit, const History& before) {
    const bool isUsable = m_file && m_file->isSound() && !m_isStale && !m_isOlder;
    if (!isUsable || m_waste > std::max(kMostWaste, m_file->size() - m_waste))
        if (auto error = writeAnew(before); error && !isUsable)
            return error;
    if (!m_file)
        return cannotWrite(text("its file is gone."));
    const bool isStep = commit.kind == Commit::Kind::Step;
    if (isStep)
        m_steps.reserve(before.cursor + 1);
    const QByteArray bytes = io::commitBytes(commit);
    if (const auto why = m_file->append(kCommit, bytes))
        return cannotWrite(*why);
    m_begin.clear();
    if (isStep) {
        for (; m_steps.size() > before.cursor; m_steps.pop_back())
            m_waste += m_steps.back();
        m_steps.push_back(bytes.size());
    } else {
        m_waste += bytes.size();
    }
    return std::nullopt;
}

void Journal::saving(SavedFile next) {
    m_next = std::move(next);
    // It has to be on the disk before the file is, and with it all that it is about.
    m_isAnnounced =
        m_file && !m_isStale && !m_file->append(kSaving, bytesOf(*m_next)) && m_file->sync();
}

void Journal::saved() {
    if (!m_next)
        return;
    const SavedFile next = *std::exchange(m_next, std::nullopt);
    if (m_isAnnounced && moveTo(next))
        return;
    remove();
    m_isNameOurs = m_isNameOurs && next.path == m_saved.path;
    m_saved = next;
}

void Journal::notSaved() {
    if (!m_next)
        return;
    m_next.reset();
    withdraw();
}

bool Journal::confirm(const ProjectPath& path, const Unconfirmed& save) {
    return moveTo({path, save.hash, save.revision});
}

void Journal::withdraw() {
    if (m_file && m_file->append(kNotSaved, {}))
        m_isStale = true;
}

bool Journal::moveTo(const SavedFile& next) {
    clearNewName();
    if (!(next.path == m_saved.path) && !m_file->moveTo(m_folder.file(next.path.key()), false))
        return false;
    m_saved = next;
    if (m_file->append(kSaved, {}))
        m_isStale = true;
    return true;
}

void Journal::remove() {
    clearNewName();
    if (m_file)
        m_isNameOurs = !m_file->remove();
    else if (m_isNameOurs)
        m_isNameOurs = !io::removeFile(path());
    m_file.reset();
}

} // namespace hobel::host
