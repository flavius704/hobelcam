// SPDX-License-Identifier: EUPL-1.2
#include "io/disk.h"

#include "doc/system_path.h"

#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QtEndian>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#ifdef Q_OS_WIN
#include <io.h>
#include <qt_windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef Q_OS_LINUX
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <sys/xattr.h>
#endif

namespace hobel::io {

namespace {

#ifdef Q_OS_LINUX
constexpr const char* kAccessList = "system.posix_acl_access";

// Who else may do what with a file, as the system keeps it: a head, then one entry after another.
class AccessList {
public:
    explicit AccessList(const std::filesystem::path& path) {
        const ssize_t size = ::getxattr(path.c_str(), kAccessList, nullptr, 0);
        if (size <= 0)
            return;
        m_bytes.resize(static_cast<std::size_t>(size));
        // If it has just grown, what stays is a list that no file takes and that allows nothing.
        const ssize_t got = ::getxattr(path.c_str(), kAccessList, m_bytes.data(), m_bytes.size());
        if (got > 0)
            m_bytes.resize(static_cast<std::size_t>(got));
    }

    bool isThere() const { return !m_bytes.empty(); }
    unsigned ofGroup() const { return may(ACL_GROUP_OBJ); }
    void closeToGroup() {
        const unsigned rest = may(ACL_GROUP_OBJ) & may(ACL_OTHER);
        const std::size_t at = placeOf(ACL_GROUP_OBJ);
        if (at < m_bytes.size())
            qToLittleEndian(static_cast<quint16>(rest), &m_bytes[at + kMay]);
    }
    bool giveTo(int file) const {
        return ::fsetxattr(file, kAccessList, m_bytes.data(), m_bytes.size(), 0) == 0;
    }

private:
    static constexpr std::size_t kMay = offsetof(posix_acl_xattr_entry, e_perm);

    // The end if there is none.
    std::size_t placeOf(unsigned whom) const {
        constexpr std::size_t kEntry = sizeof(posix_acl_xattr_entry);
        std::size_t at = sizeof(posix_acl_xattr_header);
        for (; at + kEntry <= m_bytes.size(); at += kEntry)
            if (qFromLittleEndian<quint16>(&m_bytes[at]) == whom)
                return at;
        return m_bytes.size();
    }
    unsigned may(unsigned whom) const {
        const std::size_t at = placeOf(whom);
        return at < m_bytes.size() ? qFromLittleEndian<quint16>(&m_bytes[at + kMay]) : 0U;
    }

    std::vector<unsigned char> m_bytes;
};
#endif

#ifdef Q_OS_WIN
// Until it works, or is refused for another reason than that somebody has the file open. The system
// says "access denied" for that too, so a file without rights takes as long. Asks the system
// itself, as the functions of the standard library do not always tell which error it was.
template <typename Attempt>
std::error_code whileInUse(std::chrono::milliseconds patience, const Attempt& attempt,
                           const std::function<bool()>& mayStill = {}) {
    constexpr DWORD kPause = 20; // ms
    // Not a number of tries, as the question between them can take long.
    const auto end = std::chrono::steady_clock::now() + patience;
    for (;;) {
        if (attempt() != 0)
            return {};
        const DWORD why = ::GetLastError();
        const bool isInUse = why == ERROR_ACCESS_DENIED || why == ERROR_SHARING_VIOLATION ||
                             why == ERROR_LOCK_VIOLATION;
        const std::error_code refused(static_cast<int>(why), std::system_category());
        if (!isInUse || std::chrono::steady_clock::now() >= end)
            return refused;
        ::Sleep(kPause);
        if (mayStill && !mayStill())
            return refused;
    }
}

constexpr std::chrono::milliseconds kToMove{2000};
constexpr std::chrono::milliseconds kToRemove{500};

std::error_code move(const QString& from, const QString& to, DWORD how,
                     const std::function<bool()>& mayStill = {}) {
    const std::filesystem::path old = doc::systemPath(from);
    const std::filesystem::path place = doc::systemPath(to);
    return whileInUse(
        kToMove, [&] { return ::MoveFileExW(old.c_str(), place.c_str(), how); }, mayStill);
}

// What the system knows about a file. Empty if it does not tell, and then GetLastError() says why.
// Starts at a whole number, as a list of rights has to.
std::vector<DWORD> rightsOf(const std::filesystem::path& file, SECURITY_INFORMATION which) {
    DWORD size = 0;
    (void)::GetFileSecurityW(file.c_str(), which, nullptr, 0, &size);
    if (size == 0)
        return {};
    std::vector<DWORD> rights(size / sizeof(DWORD) + 1);
    if (!::GetFileSecurityW(file.c_str(), which, rights.data(), size, &size))
        rights.clear();
    return rights;
}

// Whoever owns a file may change its rights, also if they allow nothing else.
bool allowAllToOwner(const std::filesystem::path& file) {
    std::vector<DWORD> known = rightsOf(file, OWNER_SECURITY_INFORMATION);
    PSID owner = nullptr;
    BOOL isDefault = FALSE;
    if (known.empty() || !::GetSecurityDescriptorOwner(known.data(), &owner, &isDefault) || !owner)
        return false;
    const DWORD size =
        DWORD(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE)) + ::GetLengthSid(owner); // a bit more
    std::vector<DWORD> room(size / sizeof(DWORD) + 1);
    auto* list = reinterpret_cast<ACL*>(room.data());
    SECURITY_DESCRIPTOR rights;
    return ::InitializeAcl(list, DWORD(room.size() * sizeof(DWORD)), ACL_REVISION) &&
           ::AddAccessAllowedAce(list, ACL_REVISION, FILE_ALL_ACCESS, owner) &&
           ::InitializeSecurityDescriptor(&rights, SECURITY_DESCRIPTOR_REVISION) &&
           ::SetSecurityDescriptorDacl(&rights, TRUE, list, FALSE) &&
           ::SetSecurityDescriptorControl(&rights, SE_DACL_PROTECTED, SE_DACL_PROTECTED) &&
           ::SetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, &rights);
}

// Whether somebody gave or refused something for this file, and not for its folder.
bool isAnyOwn(PSECURITY_DESCRIPTOR rights) {
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    BOOL isThere = FALSE;
    BOOL isDefault = FALSE;
    PACL list = nullptr;
    if (!::GetSecurityDescriptorControl(rights, &control, &revision) ||
        !::GetSecurityDescriptorDacl(rights, &isThere, &list, &isDefault) || !isThere || !list)
        return false;
    if (control & SE_DACL_PROTECTED)
        return true;
    for (DWORD i = 0; i < list->AceCount; ++i) {
        void* entry = nullptr;
        if (::GetAce(list, i, &entry) &&
            !(static_cast<const ACE_HEADER*>(entry)->AceFlags & INHERITED_ACE))
            return true;
    }
    return false;
}
#endif

} // namespace

bool syncToDisk(int descriptor) {
#if defined(Q_OS_WIN)
    return _commit(descriptor) == 0;
#else
#if defined(Q_OS_MACOS)
    // fsync() leaves the bytes in the cache of the drive there.
    if (fcntl(descriptor, F_FULLFSYNC) == 0)
        return true;
#endif
    return fsync(descriptor) == 0 || errno == EINVAL || errno == ENOTSUP;
#endif
}

void syncFolder(const QString& folder) {
#ifdef Q_OS_WIN
    Q_UNUSED(folder); // folders cannot be flushed there
#else
    const int descriptor =
        open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0)
        return;
    (void)syncToDisk(descriptor);
    ::close(descriptor);
#endif
}

qsizetype longestName(const QString& folder) {
    constexpr qsizetype kUsual = 255;
#ifdef Q_OS_WIN
    Q_UNUSED(folder); // all the usual ones there are alike
    return kUsual;
#else
    const long most = pathconf(QFile::encodeName(folder).constData(), _PC_NAME_MAX);
    return most > 0 ? qsizetype(most) : kUsual;
#endif
}

qsizetype nameLength(const QString& name) {
#ifdef Q_OS_WIN
    // Not in UTF-16 units, as a disk there may be a folder of a system that counts bytes.
    return name.toUtf8().size();
#else
    return QFile::encodeName(name).size();
#endif
}

std::optional<QString> replaceFile(const QString& from, const QString& to,
                                   [[maybe_unused]] const std::function<bool()>& mayStill) {
    std::error_code failed;
#ifdef Q_OS_WIN
    failed = move(from, to, MOVEFILE_REPLACE_EXISTING, mayStill);
#else
    std::filesystem::rename(doc::systemPath(from), doc::systemPath(to), failed);
#endif
    if (failed)
        return QString::fromLocal8Bit(failed.message());
    return std::nullopt;
}

bool moveToFreeName(const QString& from, const QString& to) {
#ifdef Q_OS_WIN
    return !move(from, to, 0);
#else
    // Not QFile::rename: it copies where the system refuses, and whoever has the file open would go
    // on writing into the one that it deletes then.
    if (QFileInfo::exists(to) || QFileInfo(to).isSymLink())
        return false;
    return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
#endif
}

bool takeRights(const QString& from, QFileDevice& to) {
#ifdef Q_OS_WIN
    const std::filesystem::path made = doc::systemPath(to.fileName());
    const std::filesystem::path before = doc::systemPath(from);
    std::vector<DWORD> room = rightsOf(before, DACL_SECURITY_INFORMATION);
    if (room.empty())
        // Some disks know no rights. But a file that does not show them has some of its own.
        return ::GetLastError() != ERROR_ACCESS_DENIED;
    if (!isAnyOwn(room.data()))
        return true;
    const std::vector<DWORD> old = room;
    // Without this the system forgets that the others follow the folder.
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (::GetSecurityDescriptorControl(room.data(), &control, &revision) &&
        (control & SE_DACL_AUTO_INHERITED))
        (void)::SetSecurityDescriptorControl(room.data(), SE_DACL_AUTO_INHERIT_REQ,
                                             SE_DACL_AUTO_INHERIT_REQ);
    // Some servers call all rights a file's own, also those that every new file there has.
    return ::SetFileSecurityW(made.c_str(), DACL_SECURITY_INFORMATION, room.data()) ||
           rightsOf(made, DACL_SECURITY_INFORMATION) == old;
#else
    struct stat old{};
    struct stat made{};
    const std::filesystem::path name = doc::systemPath(from);
    const int file = to.handle();
    if (::stat(name.c_str(), &old) != 0)
        return true; // it is gone
    if (::fstat(file, &made) != 0)
        return false;
    // Only somebody who belongs to a group can give a file to it. Another one gets no more than
    // everybody.
    const bool isSameGroup =
        made.st_gid == old.st_gid || ::fchown(file, static_cast<uid_t>(-1), old.st_gid) == 0;
    mode_t mode = old.st_mode & (S_IRWXU | S_IRWXG | S_IRWXO);
    const mode_t whole = mode;
    bool isListKept = true;
    const auto closeToGroup = [&] { mode &= ~mode_t{S_IRWXG} | ((mode & S_IRWXO) << 3); };
#ifdef Q_OS_LINUX
    if (AccessList list(name); list.isThere()) {
        const unsigned ofGroup = list.ofGroup();
        if (!isSameGroup)
            list.closeToGroup();
        if (list.giveTo(file))
            return list.ofGroup() == ofGroup;
        isListKept = false;
        // With a list these permissions say what the most is that anybody on it may do.
        mode = (mode & ~mode_t{S_IRWXG}) | (mode & (list.ofGroup() << 3));
    }
    (void)::fremovexattr(file, kAccessList); // the folder can give one to each new file
#endif
    if (!isSameGroup)
        closeToGroup();
    (void)::fchmod(file, mode);
    // Some disks refuse that, but give the same permissions to all files.
    return isListKept && ::fstat(file, &made) == 0 &&
           (made.st_mode & (S_IRWXU | S_IRWXG | S_IRWXO)) == whole;
#endif
}

bool removeFile(const QString& path) {
#ifdef Q_OS_WIN
    const std::filesystem::path file = doc::systemPath(path);
    const std::error_code failed =
        whileInUse(kToRemove, [&] { return ::DeleteFileW(file.c_str()); });
    return !failed || failed.value() == ERROR_FILE_NOT_FOUND ||
           failed.value() == ERROR_PATH_NOT_FOUND;
#else
    return ::unlink(QFile::encodeName(path).constData()) == 0 || errno == ENOENT;
#endif
}

bool removeOwnFile(const QString& path) {
#ifdef Q_OS_WIN
    return removeFile(path) || (allowAllToOwner(doc::systemPath(path)) && removeFile(path));
#else
    return removeFile(path); // the rights of the folder decide
#endif
}

} // namespace hobel::io
