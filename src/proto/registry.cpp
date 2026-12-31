// SPDX-License-Identifier: EUPL-1.2
#include "proto/registry.h"

#include "doc/system_path.h"
#include "proto/test_folder.h"
#include "json/json.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <map>

namespace hobel::proto {
namespace {

constexpr std::size_t kLargestRecord = 64 * 1024;

QString translated(const char* text) {
    return QCoreApplication::translate("Protocol", text);
}

doc::Error unsafe(const QString& path) {
    return {QStringLiteral("unsafe_runtime_dir"),
            translated("\"%1\" or something in it is open to other users, belongs to one, or is "
                       "a link.")
                .arg(path),
            translated("Remove it while no project is open. It is created again."),
            {}};
}

doc::Error failed(const QString& path) {
    return {QStringLiteral("runtime_dir_failed"),
            translated("\"%1\" cannot be read or written.").arg(path),
            translated("Check that the disk is not full and that the folder is yours."),
            {}};
}

doc::Error errorFor(SystemError error, const QString& path) {
    return error == SystemError::Unsafe ? unsafe(path) : failed(path);
}

std::string lockName(const ProjectPath& path) {
    return path.key().toStdString() + ".lock";
}

std::string recordName(const ProjectPath& path) {
    return path.key().toStdString() + ".json";
}

} // namespace

QByteArray recordBytes(const HostRecord& record) {
    return QJsonDocument(QJsonObject{{QStringLiteral("path"), record.path},
                                     {QStringLiteral("socket"), record.socket()},
                                     {QStringLiteral("instance"), record.instance},
                                     {QStringLiteral("pid"), qint64(record.pid)},
                                     {QStringLiteral("major"), record.major}})
        .toJson(QJsonDocument::Compact);
}

std::optional<HostRecord> readRecord(const QByteArray& bytes, const QString& path) {
    const strictjson::ParsedJson parsed = strictjson::parseJson(bytes);
    if (parsed.error)
        return std::nullopt;
    std::map<QString, strictjson::JsonValue> members;
    for (const auto& [name, value] : parsed.root.members())
        members.insert({name, value});
    const auto text = [&](const char* name) {
        return members[QString::fromLatin1(name)].string().value_or(QString());
    };
    const auto pid = members[QStringLiteral("pid")].integer();
    const auto major = members[QStringLiteral("major")].integer();
    if (!pid || *pid < 1 || !major || *major < 1 || *major > 1000000)
        return std::nullopt;
    const HostRecord record{text("path"), text("instance"), *pid, int(*major)};
    if (record.path != path || !isRandomId(record.instance) || text("socket") != record.socket())
        return std::nullopt;
    return record;
}

doc::Result<Registry> Registry::open() {
    QString parent = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
#ifdef Q_OS_MACOS
    // On Windows the tests share the registry of the user, which the names there allow.
    if (const QString other = folderOfTest("XDG_RUNTIME_DIR"); !other.isEmpty())
        parent = other;
#endif
    if (parent.isEmpty()) {
        const QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        // Otherwise it would be a folder in the current directory.
        if (data.isEmpty() || !QDir::isAbsolutePath(data))
            return failed(QStringLiteral("hobelcam/run"));
        parent = data + QStringLiteral("/hobelcam");
        if (!QDir().mkpath(parent))
            return failed(parent);
        return open(parent + QStringLiteral("/run"), socketRules());
    }
    if (!QDir::isAbsolutePath(parent))
        return failed(parent);
    return open(parent + QStringLiteral("/hobelcam"), socketRules());
}

doc::Result<Registry> Registry::open(const QString& folder, const SocketRules& rules) {
    auto opened = PrivateDir::open(doc::systemPath(folder));
    if (const auto* error = std::get_if<SystemError>(&opened))
        return errorFor(*error, folder);
    return Registry(std::get<0>(std::move(opened)), folder, rules);
}

doc::Result<std::optional<HostRecord>> Registry::find(const ProjectPath& path) const {
    const auto read = m_folder->read(recordName(path), kLargestRecord);
    if (const auto* bytes = std::get_if<std::string>(&read))
        return readRecord(QByteArray::fromStdString(*bytes), path.shared());
    switch (std::get<SystemError>(read)) {
    case SystemError::Missing:
    case SystemError::TooLarge: // damaged, like any other content that is no record
        return std::optional<HostRecord>();
    default:
        return errorFor(std::get<SystemError>(read), m_path);
    }
}

doc::Result<Registry::Sockets> Registry::sockets() const {
    if (!m_rules.inFolder)
        return Sockets{};
    const std::size_t name = 1 + HostRecord{{}, randomId()}.socket().toStdString().size();
    const std::size_t size = doc::systemPath(m_path).native().size() + name;
    if (size <= m_rules.longest)
        return Sockets{m_folder, m_path};
    const QString instead = doc::shownPath(m_rules.shortFolder);
    const std::size_t shorter = m_rules.shortFolder.native().size() + name;
    if (m_rules.shortFolder.empty() || shorter > m_rules.longest)
        return doc::Error{QStringLiteral("socket_path_too_long"),
                          translated("The path of the socket has %1 bytes, and %2 are allowed.")
                              .arg(m_rules.shortFolder.empty() ? size : shorter)
                              .arg(m_rules.longest),
                          {},
                          {}};
    auto opened = PrivateDir::open(m_rules.shortFolder);
    if (const auto* error = std::get_if<SystemError>(&opened))
        return errorFor(*error, instead);
    return Sockets{std::get<0>(std::move(opened)), instead};
}

doc::Result<QString> Registry::address(const HostRecord& record) const {
    const auto found = sockets();
    if (!found)
        return found.error();
    return m_rules.inFolder ? found.value().path + u'/' + record.socket() : record.socket();
}

std::optional<doc::Error> Registry::checkSocket(const QString& address) const {
    const auto facts = m_rules.inFolder ? fileFacts(doc::systemPath(address)) : std::nullopt;
    if (facts && facts->kind != FileFacts::Kind::Other)
        return unsafe(address);
    return std::nullopt;
}

bool Registry::hasSocket(const HostRecord& record) const {
    if (!m_rules.inFolder)
        return true;
    const auto where = address(record);
    return where && fileFacts(doc::systemPath(where.value()));
}

bool PathLock::isInPlace() const {
    return m_lock->isAt(doc::systemPath(m_registry.m_path) / lockName(m_path));
}

void PathLock::removeRecord() const {
    // One that stays is removed by the next host of the path.
    if (isInPlace())
        m_registry.m_folder->remove(recordName(m_path));
}

doc::Result<PathLock> PathLock::take(const Registry& registry, const ProjectPath& path) {
    auto locked = registry.m_folder->lock(lockName(path));
    if (const auto* error = std::get_if<SystemError>(&locked)) {
        if (*error == SystemError::Busy)
            return doc::Error{QStringLiteral("busy"),
                              translated("Another process has \"%1\" open.").arg(path.toPass()),
                              translated("Try again."), QStringLiteral("path")};
        return errorFor(*error, registry.m_path);
    }
    PathLock result(registry, path, std::get<0>(std::move(locked)));

    // With the lock in hand, no host has this path any more.
    const auto old = registry.find(path);
    if (!old)
        return old.error();
    if (old.value()) {
        const auto sockets = registry.sockets();
        if (!sockets)
            return sockets.error();
        // It can also be a host that moved on to another path and could not remove this record.
        if (const auto& [folder, name] = sockets.value();
            folder && !isInUse(doc::systemPath(name + u'/' + old.value()->socket())))
            if (const auto error = folder->removeSocket(old.value()->socket().toStdString()))
                return errorFor(*error, name);
    }
    if (const auto error = registry.m_folder->remove(recordName(path)))
        return errorFor(*error, registry.m_path);
    return result;
}

Registration::Registration(PathLock lock)
    : m_lock(std::move(lock)),
      m_record{m_lock->path().shared(), randomId(), QCoreApplication::applicationPid()} {}

Registration::~Registration() {
    // Moved from.
    if (!m_lock || !m_lock->m_lock)
        return;
    cancelMove();
    const Registry& registry = m_lock->m_registry;
    if (m_isPublished)
        m_lock->removeRecord();
    if (const auto sockets = registry.sockets(); sockets && sockets.value().folder)
        sockets.value().folder->removeSocket(m_record.socket().toStdString());
}

std::optional<doc::Error> Registration::publish() {
    const Registry& registry = m_lock->m_registry;
    if (const auto error = registry.m_folder->replace(recordName(m_lock->path()),
                                                      recordBytes(m_record).toStdString()))
        return errorFor(*error, registry.m_path);
    m_isPublished = true;
    return std::nullopt;
}

std::optional<doc::Error> Registration::startMove(PathLock lock) {
    HostRecord moved = m_record;
    moved.path = lock.path().shared();
    const Registry& registry = lock.m_registry;
    if (const auto error =
            registry.m_folder->replace(recordName(lock.path()), recordBytes(moved).toStdString()))
        return errorFor(*error, registry.m_path);
    m_next.emplace(std::move(lock));
    return std::nullopt;
}

void Registration::removeOwnRecord(const PathLock& lock) const {
    lock.removeRecord();
    HostRecord own = m_record;
    own.path = lock.path().shared();
    const auto left = lock.m_registry.find(lock.path());
    if (left && left.value() == own)
        lock.m_registry.m_folder->remove(recordName(lock.path()));
}

void Registration::finishMove() {
    // An old record that stays leads here, where hello refuses its path. Nobody could open that
    // file until this host ends, so it goes even if only its lock was removed by somebody.
    if (m_isPublished)
        removeOwnRecord(*m_lock);
    m_record.path = m_next->path().shared();
    m_isPublished = true;
    m_lock.emplace(*std::move(m_next));
    m_next.reset();
}

void Registration::cancelMove() {
    if (!m_next)
        return;
    removeOwnRecord(*m_next);
    m_next.reset();
}

bool Registration::isInPlace() const {
    if (!m_isPublished || !m_lock->isInPlace() || !registry().hasSocket(m_record))
        return false;
    const auto found = registry().find(path());
    return found && found.value() == m_record;
}

std::optional<doc::Error> Registration::renew() {
    if (m_lock->isInPlace())
        return std::nullopt;
    const auto now = registry().reopened();
    if (!now)
        return now.error();
    auto lock = PathLock::take(now.value(), path());
    if (!lock)
        return lock.error();
    m_lock.emplace(std::move(lock).value());
    m_isPublished = false;
    return std::nullopt;
}

} // namespace hobel::proto
