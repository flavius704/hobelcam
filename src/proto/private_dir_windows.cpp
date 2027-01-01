// SPDX-License-Identifier: EUPL-1.2
#include "proto/private_dir.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>
#include <winioctl.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>

namespace hobel::proto {
namespace {

class Handle {
public:
    explicit Handle(HANDLE handle = INVALID_HANDLE_VALUE) : m_handle(handle) {}
    Handle(Handle&& other) noexcept
        : m_handle(std::exchange(other.m_handle, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&&) = delete;
    ~Handle() {
        if (*this)
            ::CloseHandle(m_handle);
    }
    HANDLE get() const { return m_handle; }
    explicit operator bool() const {
        return m_handle != INVALID_HANDLE_VALUE && m_handle != nullptr;
    }

private:
    HANDLE m_handle;
};

struct LocalFreed {
    void operator()(void* memory) const { ::LocalFree(memory); }
};
using Descriptor = std::unique_ptr<void, LocalFreed>;

SystemError lastError() {
    switch (::GetLastError()) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return SystemError::Missing;
    case ERROR_ACCESS_DENIED:
        return SystemError::Unsafe;
    default:
        return SystemError::Failed;
    }
}

// Off comes what may stand before the disk, as in "\\?\C:\job.hbl" and "\\.\C:\job.hbl", or
// before the server, as in "\\?\UNC\server\share".
std::wstring withoutPrefix(const std::wstring& path) {
    if (!path.starts_with(L"\\\\?\\") && !path.starts_with(L"\\\\.\\"))
        return path;
    const std::wstring rest = path.substr(4);
    if (rest.size() > 2 && rest[1] == L':' && rest[2] == L'\\')
        return rest;
    if (rest.size() > 4 && (rest[0] == L'U' || rest[0] == L'u') &&
        (rest[1] == L'N' || rest[1] == L'n') && (rest[2] == L'C' || rest[2] == L'c') &&
        rest[3] == L'\\')
        return L"\\\\" + rest.substr(4);
    return path;
}

// Whether Windows takes a path for another one if it stands without the prefix: dots and blanks at
// the end of a name go.
bool isChangedWithoutPrefix(const std::wstring& path) {
    for (std::size_t i = 1; i <= path.size(); ++i)
        if ((i == path.size() || path[i] == L'\\') && (path[i - 1] == L'.' || path[i - 1] == L' '))
            return true;
    return false;
}

// What a function of Windows writes that tells the size it needs if there is too little room. That
// can grow until it is asked again.
template <typename Write> std::optional<std::wstring> textOf(Write write) {
    std::wstring text(MAX_PATH, L'\0');
    for (int attempt = 0; attempt < 5; ++attempt) {
        const DWORD size = write(text.data(), DWORD(text.size()));
        if (size == 0)
            return std::nullopt;
        const bool isWhole = size < text.size();
        text.resize(size);
        if (isWhole)
            return text;
    }
    return std::nullopt;
}

// A file that was removed or replaced while somebody still reads it refuses all access on some
// disks until it is closed. Records are read in a moment, so what is refused for longer has
// another reason.
template <typename Attempt> auto patiently(const Attempt& attempt) {
    for (int waited = 0; waited < 25; ++waited) {
        auto done = attempt();
        if (done || ::GetLastError() != ERROR_ACCESS_DENIED)
            return done;
        ::Sleep(10);
    }
    return attempt();
}

// Empty if the system does not say.
std::vector<char> userOf(HANDLE token) {
    DWORD size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<char> user(size);
    if (size == 0 || !::GetTokenInformation(token, TokenUser, user.data(), size, &size))
        return {};
    return user;
}

// The user this process runs as.
std::vector<char> thisUser() {
    HANDLE opened = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &opened))
        return {};
    const Handle token(opened);
    return userOf(token.get());
}

PSID sidOf(std::vector<char>& user) {
    return static_cast<TOKEN_USER*>(static_cast<void*>(user.data()))->User.Sid;
}

bool isWellKnown(PSID sid, WELL_KNOWN_SID_TYPE type) {
    return ::IsWellKnownSid(sid, type) != 0;
}

// Owned by this user, and nobody but the user and the system's own accounts has any right.
// Administrators can take any file, so refusing them would only break ordinary folders.
bool isMine(HANDLE file) {
    std::vector<char> user = thisUser();
    if (user.empty())
        return false;
    PSID owner = nullptr;
    PACL list = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (::GetSecurityInfo(file, SE_FILE_OBJECT,
                          OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr,
                          &list, nullptr, &raw) != ERROR_SUCCESS)
        return false;
    const Descriptor descriptor(raw);
    if (!owner || !::EqualSid(owner, sidOf(user)) || !list)
        return false; // without a list everyone has every right
    for (DWORD i = 0; i < list->AceCount; ++i) {
        void* entry = nullptr;
        if (!::GetAce(list, i, &entry))
            return false;
        const auto* header = static_cast<const ACE_HEADER*>(entry);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE)
            continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            return false;
        PSID sid = &static_cast<ACCESS_ALLOWED_ACE*>(entry)->SidStart;
        if (!::EqualSid(sid, sidOf(user)) && !isWellKnown(sid, WinLocalSystemSid) &&
            !isWellKnown(sid, WinBuiltinAdministratorsSid) &&
            !isWellKnown(sid, WinCreatorOwnerSid) && !isWellKnown(sid, WinCreatorOwnerRightsSid))
            return false;
    }
    return true;
}

// Rights for this user alone, inherited by what is put inside, nothing taken from above.
Descriptor onlyThisUser() {
    std::vector<char> user = thisUser();
    LPWSTR name = nullptr;
    if (user.empty() || !::ConvertSidToStringSidW(sidOf(user), &name))
        return nullptr;
    const std::unique_ptr<void, LocalFreed> freed(name);
    const std::wstring sid(name);
    const std::wstring text = L"O:" + sid + L"D:P(A;OICI;FA;;;" + sid + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(), SDDL_REVISION_1,
                                                                &descriptor, nullptr))
        return nullptr;
    return Descriptor(descriptor);
}

bool isPlainFile(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION facts;
    return ::GetFileInformationByHandle(file, &facts) &&
           !(facts.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
           facts.nNumberOfLinks <= 1;
}

class WindowsLock : public HeldLock {
public:
    explicit WindowsLock(Handle file) : m_file(std::move(file)) {}

    bool isAt(const std::filesystem::path& file) const override {
        BY_HANDLE_FILE_INFORMATION mine;
        const auto there = fileFacts(file);
        return there && ::GetFileInformationByHandle(m_file.get(), &mine) &&
               there->device == mine.dwVolumeSerialNumber &&
               there->number == (std::uint64_t(mine.nFileIndexHigh) << 32 | mine.nFileIndexLow);
    }

private:
    Handle m_file; // closing it gives the lock up
};

class WindowsDir : public PrivateDir {
public:
    WindowsDir(Handle folder, std::filesystem::path path)
        : m_folder(std::move(folder)), m_path(std::move(path)) {}

    SystemResult<std::unique_ptr<HeldLock>> lock(const std::string& name) const override {
        Handle file = openFile(name, GENERIC_READ | GENERIC_WRITE, OPEN_ALWAYS);
        if (!file)
            return lastError();
        if (!isPlainFile(file.get()) || !isMine(file.get()))
            return SystemError::Unsafe;
        OVERLAPPED first{};
        if (!::LockFileEx(file.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                          &first)) {
            const DWORD error = ::GetLastError();
            return error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING ? SystemError::Busy
                                                                              : SystemError::Failed;
        }
        return std::make_unique<WindowsLock>(std::move(file));
    }

    SystemResult<std::string> read(const std::string& name, std::size_t most) const override {
        const Handle file = openFile(name, GENERIC_READ, OPEN_EXISTING);
        if (!file)
            return lastError();
        if (!isPlainFile(file.get()) || !isMine(file.get()))
            return SystemError::Unsafe;
        std::string bytes(most + 1, '\0');
        std::size_t size = 0;
        while (size < bytes.size()) {
            DWORD count = 0;
            if (!::ReadFile(file.get(), &bytes[size], DWORD(bytes.size() - size), &count, nullptr))
                return SystemError::Failed;
            if (count == 0)
                break;
            size += count;
        }
        if (size > most)
            return SystemError::TooLarge;
        bytes.resize(size);
        return bytes;
    }

    std::optional<SystemError> replace(const std::string& name,
                                       std::string_view bytes) const override {
        const std::string draft = name + ".new";
        if (remove(draft))
            return SystemError::Failed;
        bool written = true;
        {
            const Handle file = openFile(draft, GENERIC_WRITE, CREATE_NEW);
            if (!file)
                return lastError();
            while (written && !bytes.empty()) {
                DWORD count = 0;
                written =
                    ::WriteFile(file.get(), bytes.data(), DWORD(bytes.size()), &count, nullptr) &&
                    count > 0;
                bytes.remove_prefix(count);
            }
        }
        if (written && patiently([&] {
                return ::MoveFileExW((m_path / draft).c_str(), (m_path / name).c_str(),
                                     MOVEFILE_REPLACE_EXISTING) != 0;
            }))
            return std::nullopt;
        remove(draft);
        return SystemError::Failed;
    }

    std::optional<SystemError> remove(const std::string& name) const override {
        if (patiently([&] { return ::DeleteFileW((m_path / name).c_str()) != 0; }) ||
            lastError() == SystemError::Missing)
            return std::nullopt;
        return SystemError::Failed;
    }

    // A pipe goes with its process.
    std::optional<SystemError> removeSocket(const std::string&) const override {
        return std::nullopt;
    }

private:
    Handle openFile(const std::string& name, DWORD access, DWORD creation) const {
        SECURITY_ATTRIBUTES rights{sizeof rights, nullptr, FALSE};
        const Descriptor descriptor = onlyThisUser();
        rights.lpSecurityDescriptor = descriptor.get();
        if (!descriptor)
            return Handle();
        return patiently([&] {
            return Handle(::CreateFileW((m_path / name).c_str(), access | READ_CONTROL,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        &rights, creation, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        });
    }

    // Open without letting others delete it, so that no other folder can take its path.
    Handle m_folder;
    std::filesystem::path m_path;
};

} // namespace

SystemResult<std::shared_ptr<const PrivateDir>>
PrivateDir::open(const std::filesystem::path& path) {
    const Descriptor descriptor = onlyThisUser();
    if (!descriptor)
        return SystemError::Failed;
    SECURITY_ATTRIBUTES rights{sizeof rights, descriptor.get(), FALSE};
    if (!::CreateDirectoryW(path.c_str(), &rights) && ::GetLastError() != ERROR_ALREADY_EXISTS)
        return lastError();
    Handle folder(::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                nullptr));
    BY_HANDLE_FILE_INFORMATION facts;
    if (!folder || !::GetFileInformationByHandle(folder.get(), &facts))
        return lastError();
    if (!(facts.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (facts.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !isMine(folder.get()))
        return SystemError::Unsafe;
    return std::make_shared<const WindowsDir>(std::move(folder), path);
}

std::optional<FileFacts> fileFacts(const std::filesystem::path& path) {
    BY_HANDLE_FILE_INFORMATION facts;
    // A file that was replaced after it was opened here has no name left. The path is that of
    // another one then.
    for (int attempt = 0;; ++attempt) {
        const Handle file(::CreateFileW(
            path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!file || !::GetFileInformationByHandle(file.get(), &facts))
            return std::nullopt;
        if (facts.nNumberOfLinks > 0)
            break;
        if (attempt == 20)
            return std::nullopt;
    }
    using Kind = FileFacts::Kind;
    const Kind kind = facts.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? Kind::Link
                      : facts.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY   ? Kind::Folder
                                                                            : Kind::File;
    return FileFacts{kind, facts.dwVolumeSerialNumber,
                     std::uint64_t(facts.nFileIndexHigh) << 32 | facts.nFileIndexLow,
                     facts.nNumberOfLinks};
}

std::optional<std::wstring> completePath(const std::wstring& typed) {
    if (typed.starts_with(L"\\\\?\\")) // is taken as it is written
        return withoutPrefix(typed);
    const auto whole = textOf([&](wchar_t* text, DWORD size) {
        return ::GetFullPathNameW(typed.c_str(), size, text, nullptr);
    });
    return whole ? std::optional(withoutPrefix(*whole)) : std::nullopt;
}

namespace {

// Not every server and not Wine tells the long names with the path of a file. This needs leave to
// list the folders on the way, so it cannot stand alone. Without the prefix Windows would take the
// dot off a folder "sub." and so tell another one. Wine gives a path with the prefix back as it is,
// and Windows takes only short ones without it.
std::wstring withLongNames(const std::wstring& opened) {
    const auto longOf = [](const std::wstring& asked) {
        return textOf([&](wchar_t* text, DWORD size) {
            return ::GetLongPathNameW(asked.c_str(), text, size);
        });
    };
    const std::wstring plain = withoutPrefix(opened);
    auto longer = longOf(opened);
    if ((!longer || *longer == opened) && plain.size() < MAX_PATH && !isChangedWithoutPrefix(plain))
        longer = longOf(plain);
    return longer ? withoutPrefix(*longer) : plain;
}

} // namespace

std::wstring longPath(const std::filesystem::path& path) {
    return withLongNames(path.native());
}

std::optional<std::wstring> finalPath(const std::filesystem::path& path) {
    const Handle there(::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!there)
        return std::nullopt;
    const auto opened = textOf([&](wchar_t* text, DWORD size) {
        return ::GetFinalPathNameByHandleW(there.get(), text, size,
                                           FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    });
    // Somebody who saves puts another file in its place. What was opened here has no name then, and
    // Windows may tell a place among the deleted files of the disk.
    BY_HANDLE_FILE_INFORMATION facts;
    if (!opened || (::GetFileInformationByHandle(there.get(), &facts) && facts.nNumberOfLinks == 0))
        return std::nullopt;
    const std::wstring name = withLongNames(*opened);
    // A disk without a letter has another kind of name.
    const bool isOnADisk =
        name.starts_with(L"\\\\") ? !name.starts_with(L"\\\\?") : name.find(L":\\") == 1;
    return isOnADisk ? std::optional(name) : std::nullopt;
}

bool isJunction(const std::filesystem::path& path) {
    const Handle folder(::CreateFileW(
        path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    FILE_ATTRIBUTE_TAG_INFO what{};
    if (!folder ||
        !::GetFileInformationByHandleEx(folder.get(), FileAttributeTagInfo, &what, sizeof what)) {
        // The list of the folder above tells it without opening this one.
        WIN32_FIND_DATAW entry{};
        const HANDLE list = ::FindFirstFileW(path.c_str(), &entry);
        if (list == INVALID_HANDLE_VALUE)
            return false;
        ::FindClose(list);
        what = {entry.dwFileAttributes, entry.dwReserved0};
    }
    if (!(what.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        what.ReparseTag != IO_REPARSE_TAG_MOUNT_POINT)
        return false;
    if (!folder)
        return true;
    // As Windows describes it: a head, the place and size of two names in bytes, and the names. The
    // first is where it leads.
    struct Head {
        DWORD tag;
        WORD size;
        WORD unused;
        WORD nameAt;
        WORD nameSize;
        WORD shownAt;
        WORD shownSize;
    };
    std::vector<char> data(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD size = 0;
    Head head{};
    if (!::DeviceIoControl(folder.get(), FSCTL_GET_REPARSE_POINT, nullptr, 0, data.data(),
                           DWORD(data.size()), &size, nullptr) ||
        size < sizeof head)
        return true;
    std::memcpy(&head, data.data(), sizeof head);
    const std::size_t begin = sizeof head + head.nameAt;
    if (begin + head.nameSize > size)
        return true;
    std::wstring target(head.nameSize / sizeof(wchar_t), L'\0');
    std::memcpy(target.data(), data.data() + begin, target.size() * sizeof(wchar_t));
    // The top of a disk, and not a folder on it.
    const bool isDisk =
        target.starts_with(L"\\??\\Volume{") &&
        (target.find(L'\\', 4) == std::wstring::npos || target.find(L'\\', 4) + 1 == target.size());
    return !isDisk;
}

std::optional<bool> isAlsoFoundAs(const std::filesystem::path& folder, const std::string& name,
                                  const std::string& other) {
    const Handle file(::CreateFileW((folder / name).c_str(), GENERIC_WRITE | DELETE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (!file)
        return std::nullopt;
    return ::GetFileAttributesW((folder / other).c_str()) != INVALID_FILE_ATTRIBUTES;
}

SocketRules socketRules() {
    return {false, 0, {}};
}

bool isInUse(const std::filesystem::path& socket) {
    const std::wstring pipe = L"\\\\.\\pipe\\" + socket.wstring();
    return ::WaitNamedPipeW(pipe.c_str(), 1) || ::GetLastError() != ERROR_FILE_NOT_FOUND;
}

namespace {

class WindowsProcess : public ForeignProcess {
public:
    explicit WindowsProcess(Handle process) : m_process(std::move(process)) {}

    bool kill() override {
        return ::WaitForSingleObject(m_process.get(), 0) == WAIT_TIMEOUT &&
               ::TerminateProcess(m_process.get(), 1) != 0;
    }

private:
    Handle m_process;
};

bool runsAsThisUser(HANDLE process) {
    HANDLE opened = nullptr;
    if (!::OpenProcessToken(process, TOKEN_QUERY, &opened))
        return false;
    const Handle token(opened);
    std::vector<char> theirs = userOf(token.get());
    std::vector<char> mine = thisUser();
    return !theirs.empty() && !mine.empty() && ::EqualSid(sidOf(theirs), sidOf(mine));
}

} // namespace

std::optional<std::int64_t> peerNumber(std::intptr_t descriptor) {
    ULONG number = 0;
    if (!::GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(descriptor), &number))
        return std::nullopt;
    return std::int64_t(number);
}

std::unique_ptr<ForeignProcess> ForeignProcess::peer(std::intptr_t descriptor) {
    const auto number = peerNumber(descriptor);
    if (!number)
        return nullptr;
    Handle process(
        ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE,
                      DWORD(*number)));
    if (!process || !runsAsThisUser(process.get()))
        return nullptr;
    return std::make_unique<WindowsProcess>(std::move(process));
}

bool isPeerThisUser(std::intptr_t descriptor) {
    // The same number that Qt keeps the pipe's handle in.
    const HANDLE pipe = reinterpret_cast<HANDLE>(descriptor);
    std::vector<char> user = thisUser();
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (user.empty() || ::GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                                          &owner, nullptr, nullptr, nullptr, &raw) != ERROR_SUCCESS)
        return false;
    const Descriptor descriptorOfPipe(raw);
    return owner && ::EqualSid(owner, sidOf(user));
}

} // namespace hobel::proto
