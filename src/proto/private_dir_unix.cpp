// SPDX-License-Identifier: EUPL-1.2
#include "proto/private_dir.h"

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace hobel::proto {
namespace {

class Descriptor {
public:
    explicit Descriptor(int number = -1) : m_number(number) {}
    Descriptor(Descriptor&& other) noexcept : m_number(std::exchange(other.m_number, -1)) {}
    Descriptor& operator=(Descriptor&&) = delete;
    ~Descriptor() {
        if (m_number >= 0)
            ::close(m_number);
    }
    int get() const { return m_number; }
    explicit operator bool() const { return m_number >= 0; }

private:
    int m_number;
};

SystemError lastError() {
    switch (errno) {
    case ENOENT:
        return SystemError::Missing;
    case ELOOP:   // O_NOFOLLOW on a link
    case ENOTDIR: // O_DIRECTORY on something else
    case EACCES:
    case EPERM:
    case ENXIO: // a pipe or socket where a file should be
        return SystemError::Unsafe;
    default:
        return SystemError::Failed;
    }
}

template <typename Call> auto again(Call call) {
    auto result = call();
    while (result < 0 && errno == EINTR)
        result = call();
    return result;
}

bool isMine(const struct stat& facts) {
    return facts.st_uid == ::geteuid() && (facts.st_mode & (S_IRWXG | S_IRWXO)) == 0;
}

// A second name could be in a folder that others can enter.
bool isPrivateFile(const struct stat& facts) {
    return S_ISREG(facts.st_mode) && isMine(facts) && facts.st_nlink == 1;
}

class UnixLock : public HeldLock {
public:
    explicit UnixLock(Descriptor file) : m_file(std::move(file)) {}

private:
    Descriptor m_file;
};

class UnixDir : public PrivateDir {
public:
    explicit UnixDir(Descriptor folder) : m_folder(std::move(folder)) {}

    SystemResult<std::unique_ptr<HeldLock>> lock(const std::string& name) const override {
        // O_NONBLOCK, or a pipe of that name would wait for a writer.
        Descriptor file(again([&] {
            return ::openat(m_folder.get(), name.c_str(),
                            O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
        }));
        struct stat facts;
        if (!file || ::fstat(file.get(), &facts) != 0)
            return lastError();
        if (!isPrivateFile(facts))
            return SystemError::Unsafe;
        if (again([&] { return ::flock(file.get(), LOCK_EX | LOCK_NB); }) != 0)
            return errno == EWOULDBLOCK ? SystemError::Busy : SystemError::Failed;
        return std::make_unique<UnixLock>(std::move(file));
    }

    SystemResult<std::string> read(const std::string& name, std::size_t most) const override {
        const Descriptor file(again([&] {
            return ::openat(m_folder.get(), name.c_str(),
                            O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        }));
        struct stat facts;
        if (!file || ::fstat(file.get(), &facts) != 0)
            return lastError();
        // Without a name it has just been replaced, and is still whole.
        if (facts.st_nlink != 0 && !isPrivateFile(facts))
            return SystemError::Unsafe;
        std::string bytes(most + 1, '\0');
        std::size_t size = 0;
        while (size < bytes.size()) {
            const ssize_t count =
                again([&] { return ::read(file.get(), &bytes[size], bytes.size() - size); });
            if (count < 0)
                return SystemError::Failed;
            if (count == 0)
                break;
            size += std::size_t(count);
        }
        if (size > most)
            return SystemError::TooLarge;
        bytes.resize(size);
        return bytes;
    }

    std::optional<SystemError> replace(const std::string& name,
                                       std::string_view bytes) const override {
        // Always the same name, so that a crash leaves no more than one behind.
        const std::string draft = name + ".new";
        if (::unlinkat(m_folder.get(), draft.c_str(), 0) != 0 && errno != ENOENT)
            return SystemError::Failed;
        const Descriptor file(again([&] {
            return ::openat(m_folder.get(), draft.c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        }));
        if (!file)
            return lastError();
        bool written = true;
        while (written && !bytes.empty()) {
            const ssize_t count =
                again([&] { return ::write(file.get(), bytes.data(), bytes.size()); });
            written = count > 0;
            if (written)
                bytes.remove_prefix(std::size_t(count));
        }
        if (written && ::renameat(m_folder.get(), draft.c_str(), m_folder.get(), name.c_str()) == 0)
            return std::nullopt;
        ::unlinkat(m_folder.get(), draft.c_str(), 0);
        return SystemError::Failed;
    }

    std::optional<SystemError> remove(const std::string& name) const override {
        if (::unlinkat(m_folder.get(), name.c_str(), 0) == 0 || errno == ENOENT)
            return std::nullopt;
        return SystemError::Failed;
    }

    std::optional<SystemError> removeSocket(const std::string& name) const override {
        struct stat facts;
        if (::fstatat(m_folder.get(), name.c_str(), &facts, AT_SYMLINK_NOFOLLOW) != 0)
            return errno == ENOENT ? std::nullopt : std::optional(SystemError::Failed);
        if (!S_ISSOCK(facts.st_mode) || facts.st_uid != ::geteuid())
            return SystemError::Unsafe;
        return remove(name);
    }

private:
    Descriptor m_folder;
};

} // namespace

SystemResult<std::shared_ptr<const PrivateDir>>
PrivateDir::open(const std::filesystem::path& path) {
    if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST)
        return errno == ENOENT ? SystemError::Missing : SystemError::Failed;
    Descriptor folder(again(
        [&] { return ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW); }));
    struct stat facts;
    if (!folder || ::fstat(folder.get(), &facts) != 0)
        return lastError();
    if (!isMine(facts))
        return SystemError::Unsafe;
    return std::make_shared<const UnixDir>(std::move(folder));
}

std::optional<FileFacts> fileFacts(const std::filesystem::path& path) {
    struct stat facts;
    if (::lstat(path.c_str(), &facts) != 0)
        return std::nullopt;
    using Kind = FileFacts::Kind;
    const Kind kind = S_ISREG(facts.st_mode)   ? Kind::File
                      : S_ISDIR(facts.st_mode) ? Kind::Folder
                      : S_ISLNK(facts.st_mode) ? Kind::Link
                                               : Kind::Other;
    return FileFacts{kind, std::uint64_t(facts.st_dev), std::uint64_t(facts.st_ino),
                     std::uint64_t(facts.st_nlink)};
}

std::optional<bool> isAlsoFoundAs(const std::filesystem::path& folder, const std::string& name,
                                  const std::string& other) {
    const Descriptor parent(
        again([&] { return ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); }));
    if (!parent)
        return std::nullopt;
    const Descriptor file(again([&] {
        return ::openat(parent.get(), name.c_str(),
                        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    }));
    if (!file)
        return std::nullopt;
    struct stat facts;
    const bool found = ::fstatat(parent.get(), other.c_str(), &facts, AT_SYMLINK_NOFOLLOW) == 0;
    ::unlinkat(parent.get(), name.c_str(), 0);
    return found;
}

SocketRules socketRules() {
#ifdef __linux__
    constexpr std::size_t kLongest = 106;
#else
    constexpr std::size_t kLongest = 100;
#endif
    return {true, kLongest, "/tmp/hc-" + std::to_string(::geteuid())};
}

bool isPeerThisUser(std::intptr_t descriptor) {
#ifdef __linux__
    // ucred itself is only declared with the extensions of glibc.
    struct Peer {
        pid_t process;
        uid_t user;
        gid_t group;
    } peer{};
    socklen_t size = sizeof peer;
    return ::getsockopt(int(descriptor), SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 &&
           size == sizeof peer && peer.user == ::geteuid();
#else
    uid_t user = 0;
    gid_t group = 0;
    return ::getpeereid(int(descriptor), &user, &group) == 0 && user == ::geteuid();
#endif
}

} // namespace hobel::proto
