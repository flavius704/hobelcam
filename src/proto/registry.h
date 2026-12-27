// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/result.h"
#include "proto/private_dir.h"
#include "proto/project_path.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>

// Which host has which project (docs/protocol.md, "Finding a host"): a folder of the user with
// a lock and a record for each project that is or was open.
namespace hobel::proto {

inline constexpr int kMajor = 1;
inline constexpr int kMinor = 0;

struct HostRecord {
    QString path; // ProjectPath::shared()
    QString instance;
    std::int64_t pid = 0; // for people and logs. Nothing is decided by it
    int major = kMajor;

    QString socket() const { return QStringLiteral("hc-") + instance; }

    friend bool operator==(const HostRecord&, const HostRecord&) = default;
};

QByteArray recordBytes(const HostRecord& record);
// Nothing if it is damaged or speaks of another path.
std::optional<HostRecord> readRecord(const QByteArray& bytes, const QString& path);

class Registry {
public:
    // The folder all programs of this user share. Refused with `unsafe_runtime_dir` or
    // `runtime_dir_failed`.
    static doc::Result<Registry> open();
    // Another folder, for tests. Its parent has to exist.
    static doc::Result<Registry> open(const QString& folder, const SocketRules& rules);

    // The same folder as it is now. Someone may have removed it, as `unsafe_runtime_dir` says,
    // and then hosts use the new one.
    doc::Result<Registry> reopened() const { return open(m_path, m_rules); }

    // Nothing if no host is registered, or not in a way that can be read.
    doc::Result<std::optional<HostRecord>> find(const ProjectPath& path) const;

    // What to listen on or connect to. Refused with `socket_path_too_long` or
    // `unsafe_runtime_dir`.
    doc::Result<QString> address(const HostRecord& record) const;
    // Before connecting. A link could lead out of the folder that nobody else can enter.
    std::optional<doc::Error> checkSocket(const QString& address) const;
    // Whether there is one, no matter who listens. Always true for pipes, which are in no folder.
    bool hasSocket(const HostRecord& record) const;

private:
    friend class PathLock;
    friend class Registration;
    struct Sockets {
        std::shared_ptr<const PrivateDir> folder;
        QString path;
    };

    Registry(std::shared_ptr<const PrivateDir> folder, QString path, SocketRules rules)
        : m_folder(std::move(folder)), m_path(std::move(path)), m_rules(std::move(rules)) {}
    doc::Result<Sockets> sockets() const;

    std::shared_ptr<const PrivateDir> m_folder;
    QString m_path;
    SocketRules m_rules;
};

// The right to be the only host of a path, held until it is destroyed.
class PathLock {
public:
    // Refused with `busy` if another process or object holds it. What a host left behind that
    // ended without cleaning up is removed. Make `path` again afterwards and compare: the file
    // may have been moved, linked or created while nobody held the lock.
    static doc::Result<PathLock> take(const Registry& registry, const ProjectPath& path);

    const ProjectPath& path() const { return m_path; }
    // False once the lock's file or the whole folder was removed. Then it keeps nobody away.
    bool isInPlace() const;

private:
    friend class Registration;
    // Only while the lock is in place, or it could be the record of another host.
    void removeRecord() const;
    PathLock(Registry registry, ProjectPath path, std::unique_ptr<HeldLock> lock)
        : m_registry(std::move(registry)), m_path(std::move(path)), m_lock(std::move(lock)) {}

    Registry m_registry;
    ProjectPath m_path;
    std::unique_ptr<HeldLock> m_lock;
};

// A running host as others find it. Its end removes the record and the socket, and gives up the
// lock last.
class Registration {
public:
    // With a fresh instance, not published yet.
    explicit Registration(PathLock lock);
    ~Registration();
    Registration(Registration&&) noexcept = default;
    Registration& operator=(Registration&&) = delete;

    const ProjectPath& path() const { return m_lock->path(); }
    const HostRecord& record() const { return m_record; }
    const Registry& registry() const { return m_lock->m_registry; }
    // Listen here before publish(), or a client could come too early.
    doc::Result<QString> address() const { return m_lock->m_registry.address(m_record); }

    // Nothing if it worked. Otherwise what was wrong, and nobody can find the host.
    std::optional<doc::Error> publish();
    // Save-as, around the replacement of the file, so that a save that is refused changes
    // nothing here either and one that worked cannot be refused any more. In between the host
    // is found under both paths and holds both locks. If starting fails all stays as it was.
    std::optional<doc::Error> startMove(PathLock lock);
    void finishMove(); // found under the new path only, as the same instance
    void cancelMove(); // found under the old path only

    // Whether other programs find the host. Someone may have removed the folder or what is in it,
    // as is done with old files and at the end of a login.
    bool isInPlace() const;
    // Takes the lock again if it is no longer in place. Refused with `busy` if another host has
    // the path by now, and then nothing changes. After it listen at address() if there is no
    // socket, and publish().
    std::optional<doc::Error> renew();

private:
    // Also if only the lock was removed by somebody.
    void removeOwnRecord(const PathLock& lock) const;

    std::optional<PathLock> m_lock;
    std::optional<PathLock> m_next; // between startMove() and its end
    HostRecord m_record;
    bool m_isPublished = false;
};

} // namespace hobel::proto
