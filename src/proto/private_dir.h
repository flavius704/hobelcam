// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

// What the systems do differently when hosts are found: folders only the user can enter, locks
// that end with their process, and who is at the other end of a socket. The rest of the module
// is the same everywhere. Without Qt, so that the Windows part can be compiled by itself.
namespace hobel::proto {

enum class SystemError {
    Missing, // there is no such file
    Busy,    // another process holds the lock
    Unsafe,  // a link, someone else's, or open to others
    TooLarge,
    Failed // anything else, the disk being full for example
};

template <typename T> using SystemResult = std::variant<T, SystemError>;

// Held as long as it lives, and given up by the system when the process ends in any way.
class HeldLock {
public:
    virtual ~HeldLock() = default;
    // Whether this path still names the locked file. If someone has removed it, another process
    // can lock a new one of the same name.
    virtual bool isAt(const std::filesystem::path& file) const = 0;
};

// A folder that belongs to the user and that nobody else can enter. Names are single file
// names. Everything is looked up in the folder that was checked, also if another one has
// taken its path since.
class PrivateDir {
public:
    // Creates the last component if it is missing. Its parent has to exist.
    static SystemResult<std::shared_ptr<const PrivateDir>> open(const std::filesystem::path& path);

    virtual ~PrivateDir() = default;

    // Never waits. The file stays when the lock is given up: removing it would let two
    // processes lock two files of the same name.
    virtual SystemResult<std::unique_ptr<HeldLock>> lock(const std::string& name) const = 0;
    virtual SystemResult<std::string> read(const std::string& name, std::size_t most) const = 0;
    // Readers see the old content or the new. Only for the holder of a lock on the name.
    virtual std::optional<SystemError> replace(const std::string& name,
                                               std::string_view bytes) const = 0;
    // Nothing happens if it is not there.
    virtual std::optional<SystemError> remove(const std::string& name) const = 0;
    // The same for a socket. Refuses to remove anything else.
    virtual std::optional<SystemError> removeSocket(const std::string& name) const = 0;
};

// What a path names, to tell whether two paths name the same file.
struct FileFacts {
    enum class Kind { File, Folder, Link, Other };
    Kind kind = Kind::Other;
    std::uint64_t device = 0;
    std::uint64_t number = 0;
    std::uint64_t names = 0; // hard links to it

    bool isSame(const FileFacts& other) const {
        return device == other.device && number == other.number;
    }
};
// A link is not followed.
std::optional<FileFacts> fileFacts(const std::filesystem::path& path);

#ifdef _WIN32
// The path as Windows reads it: complete, without ".." and without dots that end a folder's name,
// and always beginning with the disk or the server. What it names need not be there.
std::optional<std::wstring> completePath(const std::wstring& typed);
// How the disk itself names what is there: without links and short names such as "LONGNA~1".
// Nothing if it is not there or on no disk.
std::optional<std::wstring> finalPath(const std::filesystem::path& path);

// The path with the long names of its files and folders, as far as Windows tells them. Many have a
// second, short one.
std::wstring longPath(const std::filesystem::path& path);
// Whether it is a junction, a folder that stands for another one. A disk that is mounted in a
// folder is none, though it looks the same: this may be the only way to it.
bool isJunction(const std::filesystem::path& path);
#endif

// A new folder entry with this name and no content, that is gone again before this returns.
// True if it could also be found under `other`.
std::optional<bool> isAlsoFoundAs(const std::filesystem::path& folder, const std::string& name,
                                  const std::string& other);

// How sockets are addressed. On Windows they are pipes, which are in no folder.
struct SocketRules {
    bool inFolder = true;
    std::size_t longest = 0;           // bytes in the whole path
    std::filesystem::path shortFolder; // for the socket alone, if the path would be longer
};
SocketRules socketRules();

// Whether a process listens on this socket, or may do so. On Windows this is the name of a pipe,
// which goes with its process.
bool isInUse(const std::filesystem::path& socket);

// Whether the process at the other end of a connected socket or pipe runs as this user.
// `descriptor` is QLocalSocket::socketDescriptor(), here and below.
bool isPeerThisUser(std::intptr_t descriptor);

// The number of that process. Nothing if the system does not tell.
std::optional<std::int64_t> peerNumber(std::intptr_t descriptor);

// A process of another program, held in a way that its number cannot come to mean another one.
class ForeignProcess {
public:
    // The peer. Null where the system has no such reference, as on macOS, or it has ended.
    static std::unique_ptr<ForeignProcess> peer(std::intptr_t descriptor);

    virtual ~ForeignProcess() = default;
    // At once, without a chance to clean up. False if the system refused.
    virtual bool kill() = 0;
};

} // namespace hobel::proto
