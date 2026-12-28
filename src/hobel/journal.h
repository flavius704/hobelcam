// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/session.h"
#include "io/record_file.h"
#include "proto/project_path.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// The recovery journal: every edit is written down before it is acknowledged, so that a crash
// loses none (docs/protocol.md, "Saving").
namespace hobel::host {

// The project's file as the project knows it.
struct SavedFile {
    proto::ProjectPath path;
    std::optional<QByteArray> hash;       // nothing before the first save
    std::optional<std::int64_t> revision; // that is in the file
};

// The folder with the journals of this user, which outlives a restart of the computer.
class JournalFolder {
public:
    // Only the name. It is made with the first journal.
    static JournalFolder ofUser();
    explicit JournalFolder(QString path) : m_path(std::move(path)) {}

    std::optional<doc::Error> make() const;
    QString file(const QString& key) const; // for ProjectPath::key()
    QStringList files() const;              // all journals that are there, but none set aside

private:
    QString m_path;
};

// Of one open project. Everything is called by one thread.
class Journal {
public:
    struct Found;
    struct Glance;
    // A save of which it is not known whether it took place.
    struct Unconfirmed {
        QString key; // of its path
        QString file;
        QByteArray hash;
        std::int64_t revision = 0;

        // By what is in the file now.
        bool hasTakenPlace() const;
    };

    // Nothing is written before the first edit: a project that is only read has no journal.
    Journal(JournalFolder folder, SavedFile file);

    // What a host left under this path. Nothing if there is no journal. Refused with `busy`,
    // `cannot_read`, `damaged` or, if another version of the program wrote it, `other_version`.
    // If the host ended while it wrote the journal anew, the new one takes its place if it has
    // everything. Whichever of the two does not go on is put aside, unless both are the same.
    static doc::Result<std::optional<Found>> find(const JournalFolder& folder,
                                                  const proto::ProjectPath& path,
                                                  const doc::Registry& commands);
    // The same for a file of the folder, without carrying anything out, and without keeping
    // away the host that may be using it. Nothing if it cannot be read, or if it does not say
    // whose it is.
    static std::optional<Glance> glance(const QString& file);
    // Where the project of this path was saved to, if that is the last thing its journal tells:
    // a crash just after it leaves others who still know it by the old path. It can have happened
    // several times. The newest comes first, as far as the times of the files can be trusted.
    static QStringList movedFrom(const JournalFolder& folder, const proto::ProjectPath& path);
    // Whether a project may be opened, created or saved under this path: nothing, or
    // `recovery_required`, `busy` or `cannot_read`. A journal with nothing to recover is removed.
    static std::optional<doc::Error> makeWay(const JournalFolder& folder,
                                             const proto::ProjectPath& path,
                                             const doc::Registry& commands);
    // Out of the way of the next one, but not lost. The new name, or nothing if that did not
    // work.
    static std::optional<QString> setAside(const JournalFolder& folder,
                                           const proto::ProjectPath& path);

    // A command that modifies is about to run. Only to tell which one was running at a crash.
    void begin(const QString& command, const QJsonObject& arguments);
    // It was refused or has changed nothing. Does nothing after a commit.
    void ended();
    // Before the commit, which must not follow an error. `before` is the history without it.
    std::optional<doc::Error> commit(const doc::Commit& commit, const doc::History& before);

    // Around the replacement of the file. It may go on if there is no room to announce it: then
    // the journal goes once the file is written, since everything is in there.
    void saving(SavedFile next);
    // From here on it is under the path of `next`.
    void saved();
    void notSaved();
    // After a crash: what is known now of the unconfirmed save. False if the journal cannot
    // have this path, which leaves all as it is.
    bool confirm(const proto::ProjectPath& path, const Unconfirmed& save);
    void withdraw();

    const SavedFile& file() const { return m_saved; }
    // For good, once nobody wants what is in it any more. Otherwise it stays.
    void remove();

private:
    static doc::Result<std::optional<Found>> findIn(const QString& file,
                                                    const JournalFolder& folder,
                                                    const proto::ProjectPath& path,
                                                    const doc::Registry& commands);
    static std::optional<Glance> glanceAt(const QString& file, const QString& key);
    std::optional<doc::Error> writeAnew(const doc::History& history);
    std::optional<QString> clearNewName() const;
    std::optional<QString> writeHistory(io::RecordFile& to, const doc::History& history);
    // The announced save took place. False if the file cannot have the name.
    bool moveTo(const SavedFile& next);
    QString path() const { return m_folder.file(m_saved.path.key()); }

    JournalFolder m_folder;
    SavedFile m_saved;
    std::optional<SavedFile> m_next; // between saving() and its end
    bool m_isAnnounced = false;
    std::unique_ptr<io::RecordFile> m_file;
    // Something is missing in the file, which counts from the next commit on.
    bool m_isStale = false;
    // Its number says that older programs can read it, which the next commit could make untrue.
    bool m_isOlder = false;
    // What is there under path() is ours, also if it could not be removed.
    bool m_isNameOurs = false;

    // Of the command that is running, if any. After find() that is the interrupted one, until
    // ended() says that somebody has been told.
    QByteArray m_begin;
    // To see when most of it is about steps that nobody can reach any more.
    std::vector<qint64> m_steps; // the size of each in the history
    qint64 m_waste = 0;
};

struct Journal::Found {
    std::unique_ptr<doc::Session> session;
    std::unique_ptr<Journal> journal; // goes on with the same file
    std::optional<Unconfirmed> unconfirmed;
    QString interrupted; // the command that was running, if any

    // Whether something is in here that is not in the file under the journal's path.
    bool hasUnsaved() const;
};

struct Journal::Glance {
    enum class State {
        Unsaved, // something is in here that is not in the project's file
        NothingUnsaved,
        Damaged,
        OtherVersion // of the program has written it
    };
    State state = State::Damaged;
    QString project; // ProjectPath::toPass()
    QString file;    // the one that says so: the journal, or the new one beside it, as in find()
    qint64 size = 0; // of the file, to see later whether it is still the same
    QString movedFrom;     // the key it had before its last save, if nothing has changed since
    bool isItsOwn = false; // the file is named for that project, so what it says of it is right
    std::int64_t revision = 0;
    std::int64_t savedAt = 0; // the revision that is in the project's file
};

} // namespace hobel::host
