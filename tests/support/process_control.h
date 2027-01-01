// SPDX-License-Identifier: EUPL-1.2
#pragma once

// What a test does to another program: end it without a warning, hold it and let it go on. Also
// what it does to a folder so that nothing new can be written there.

#include <QFile>
#include <QString>
#include <QtGlobal>

#ifdef Q_OS_WIN
#include <QDir>

#include <algorithm>
#include <array>
#include <memory>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h, which they need.
#include <aclapi.h>
#include <tlhelp32.h>
// Windows gives these two names to nothing. The tests use them for their own.
#undef near
#undef far
#else
#include <cerrno>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace hobel::test {

#ifdef Q_OS_WIN

namespace detail {
struct CloseHandleOf {
    void operator()(void* handle) const { ::CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOf>;
inline Handle owned(HANDLE handle) {
    return Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

// Of a process or a thread.
inline bool hasEnded(HANDLE handle) {
    return ::WaitForSingleObject(handle, 0) == WAIT_OBJECT_0;
}

// The same for a thread that has just refused something. It does so shortly before its end is told,
// so it is given a moment.
inline bool wasEnding(HANDLE thread) {
    constexpr DWORD kMoment = 200; // ms
    return ::WaitForSingleObject(thread, kMoment) == WAIT_OBJECT_0;
}

// Calls `act` with the number of every thread of the process. False if they cannot be listed.
template <typename Act> bool eachThread(DWORD process, Act act) {
    const Handle list = owned(::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    THREADENTRY32 one{};
    one.dwSize = sizeof one;
    if (!list || !::Thread32First(list.get(), &one))
        return false;
    do {
        if (one.th32OwnerProcessID == process)
            act(one.th32ThreadID);
        one.dwSize = sizeof one;
    } while (::Thread32Next(list.get(), &one));
    return true;
}
} // namespace detail

// Holds on to the process, so that its number cannot come to mean another one.
class Process {
public:
    explicit Process(qint64 pid)
        : m_pid(static_cast<DWORD>(pid)),
          m_handle(detail::owned(pid > 0 ? ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
                                                         static_cast<DWORD>(pid))
                                         : nullptr)),
          // Read right after the attempt. One that may only not be opened still runs.
          m_isNobody(!m_handle && (pid <= 0 || ::GetLastError() == ERROR_INVALID_PARAMETER)) {}

    bool kill() const { return m_handle && ::TerminateProcess(m_handle.get(), 1) != 0; }
    bool hasEnded() const { return m_handle ? detail::hasEnded(m_handle.get()) : m_isNobody; }

    // Held twice is held once, as with signals. If it does not work, all is as before.
    bool hold() const { return inTheEnd(&Process::holdNow); }
    bool goOn() const { return inTheEnd(&Process::goOnNow); }

private:
    static constexpr DWORD kFailed = static_cast<DWORD>(-1);
    static detail::Handle openThread(DWORD thread) {
        return detail::owned(::OpenThread(THREAD_SUSPEND_RESUME | SYNCHRONIZE, FALSE, thread));
    }

    // Whether a thread that refused is no longer there. Otherwise the error is kept.
    static bool hasGone(DWORD error, DWORD& why) {
        if (error == ERROR_INVALID_PARAMETER)
            return true;
        why = error;
        return false;
    }
    static bool wasEnding(HANDLE thread, DWORD error, DWORD& why) {
        if (detail::wasEnding(thread))
            return true;
        why = error;
        return false;
    }

    // Windows refuses this now and then on a busy computer, such as for a thread that is just
    // coming or going. That says nothing about the program that is being tested.
    bool inTheEnd(bool (Process::*act)(DWORD&) const) const {
        constexpr ULONGLONG kLongest = 2000; // ms
        constexpr DWORD kBetween = 50;       // ms
        const ULONGLONG start = ::GetTickCount64();
        DWORD why = 0;
        while (!hasEnded()) {
            why = 0;
            if ((this->*act)(why))
                return true;
            if (::GetTickCount64() - start >= kLongest)
                break;
            ::Sleep(kBetween);
        }
        qWarning("Process %lu could not be held or let go: %s, error %lu", m_pid,
                 hasEnded() ? "it has ended" : "Windows refused", why);
        return false;
    }

    // `why` is the error where Windows refused, as the calls after it set their own.
    bool holdNow(DWORD& why) const {
        bool isAll = true;
        // A thread that still runs can start another one, so until there is no new one.
        std::vector<DWORD> held;
        std::vector<detail::Handle> mine; // of these the ones that were going until now
        for (bool isNew = true; isNew;) {
            isNew = false;
            const bool isListed = detail::eachThread(m_pid, [&](DWORD thread) {
                if (std::ranges::find(held, thread) != held.end())
                    return;
                auto handle = openThread(thread);
                if (!handle) {
                    isAll = isAll && hasGone(::GetLastError(), why);
                    return;
                }
                const DWORD before = ::SuspendThread(handle.get());
                if (before == kFailed) {
                    isAll = isAll && wasEnding(handle.get(), ::GetLastError(), why);
                    return;
                }
                if (before > 0)
                    ::ResumeThread(handle.get());
                else
                    mine.push_back(std::move(handle));
                held.push_back(thread);
                isNew = true;
            });
            if (!isListed)
                why = ::GetLastError();
            if (!isListed || !isAll) {
                for (const auto& thread : mine)
                    ::ResumeThread(thread.get());
                return false;
            }
        }
        return !held.empty();
    }
    bool goOnNow(DWORD& why) const {
        bool isAll = true;
        const bool isListed = detail::eachThread(m_pid, [&](DWORD thread) {
            const auto handle = openThread(thread);
            if (!handle)
                isAll = isAll && hasGone(::GetLastError(), why);
            else if (::ResumeThread(handle.get()) == kFailed)
                isAll = isAll && wasEnding(handle.get(), ::GetLastError(), why);
        });
        if (!isListed)
            why = ::GetLastError();
        return isListed && isAll;
    }

    DWORD m_pid;
    detail::Handle m_handle;
    bool m_isNobody;
};

namespace detail {

constexpr DWORD kNothingNew = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_DELETE_CHILD;

// An administrator may have the right to restore files, and whoever has it switched on makes and
// renames folders wherever they like. Programs that are started later get what is left, so it is
// given up before the test starts any.
inline bool restoreNothing() {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return false;
    for (const wchar_t* name : {SE_RESTORE_NAME, SE_BACKUP_NAME}) {
        TOKEN_PRIVILEGES one{};
        one.PrivilegeCount = 1;
        if (::LookupPrivilegeValueW(nullptr, name, &one.Privileges[0].Luid))
            ::AdjustTokenPrivileges(token, FALSE, &one, 0, nullptr, nullptr);
    }
    ::CloseHandle(token);
    return true;
}

inline const bool kRestoresNothing = restoreNothing();

inline bool isOurs(PACL entries, DWORD index, PSID everyone) {
    void* entry = nullptr;
    if (!::GetAce(entries, index, &entry))
        return false;
    auto* const denied = static_cast<ACCESS_DENIED_ACE*>(entry);
    return denied->Header.AceType == ACCESS_DENIED_ACE_TYPE && denied->Header.AceFlags == 0 &&
           denied->Mask == kNothingNew && ::EqualSid(&denied->SidStart, everyone);
}

// SetNamedSecurityInfoW would work out the rights of all that is in the folder again.
inline bool setRights(const std::wstring& folder, PACL entries,
                      SECURITY_DESCRIPTOR_CONTROL before) {
    SECURITY_DESCRIPTOR rights{};
    const auto inherited =
        static_cast<SECURITY_DESCRIPTOR_CONTROL>(SE_DACL_AUTO_INHERITED | SE_DACL_AUTO_INHERIT_REQ);
    return ::InitializeSecurityDescriptor(&rights, SECURITY_DESCRIPTOR_REVISION) &&
           ::SetSecurityDescriptorDacl(&rights, TRUE, entries, FALSE) &&
           ((before & SE_DACL_AUTO_INHERITED) == 0 ||
            ::SetSecurityDescriptorControl(&rights, inherited, inherited)) &&
           ((before & SE_DACL_PROTECTED) == 0 ||
            ::SetSecurityDescriptorControl(&rights, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) &&
           ::SetFileSecurityW(folder.c_str(), DACL_SECURITY_INFORMATION, &rights);
}

} // namespace detail

// Whether files can be made, renamed and removed in a folder. Those in it stay as they are.
inline bool letWriteInto(const QString& folder, bool isAllowed) {
    std::wstring name = QDir::toNativeSeparators(folder).toStdWString();
    PACL old = nullptr;
    PSECURITY_DESCRIPTOR all = nullptr;
    if (::GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                nullptr, &old, nullptr, &all) != ERROR_SUCCESS)
        return false;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    // By its number, as the name of everyone depends on the language of the system.
    std::array<BYTE, SECURITY_MAX_SID_SIZE> everyone{};
    DWORD size = static_cast<DWORD>(everyone.size());
    bool isDone = ::GetSecurityDescriptorControl(all, &control, &revision) &&
                  ::CreateWellKnownSid(WinWorldSid, nullptr, everyone.data(), &size);
    if (isDone && isAllowed) {
        // Only what was added here: everyone can have had rights before.
        for (DWORD i = old ? old->AceCount : 0; i-- > 0;)
            if (detail::isOurs(old, i, everyone.data()))
                isDone = ::DeleteAce(old, i) && isDone;
        isDone = isDone && detail::setRights(name, old, control);
    } else if (isDone) {
        EXPLICIT_ACCESSW entry{};
        entry.grfAccessPermissions = detail::kNothingNew;
        entry.grfAccessMode = DENY_ACCESS;
        entry.grfInheritance = NO_INHERITANCE;
        ::BuildTrusteeWithSidW(&entry.Trustee, everyone.data());
        PACL changed = nullptr;
        isDone = ::SetEntriesInAclW(1, &entry, old, &changed) == ERROR_SUCCESS &&
                 detail::setRights(name, changed, control);
        ::LocalFree(changed);
    }
    ::LocalFree(all);
    return isDone;
}

#else

class Process {
public:
    explicit Process(qint64 pid) : m_pid(static_cast<pid_t>(pid)) {}

    bool kill() const { return m_pid > 0 && ::kill(m_pid, SIGKILL) == 0; }
    bool hold() const { return m_pid > 0 && ::kill(m_pid, SIGSTOP) == 0; }
    bool goOn() const { return m_pid > 0 && ::kill(m_pid, SIGCONT) == 0; }
    // Does not take the news of it from QProcess.
    bool hasEnded() const {
        if (m_pid <= 0)
            return true;
        siginfo_t info{};
        if (::waitid(P_PID, static_cast<id_t>(m_pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0)
            // A held one can be told here as well.
            return info.si_pid == m_pid &&
                   (info.si_code == CLD_EXITED || info.si_code == CLD_KILLED ||
                    info.si_code == CLD_DUMPED);
        return ::kill(m_pid, 0) != 0 && errno == ESRCH; // another program has started it
    }

private:
    pid_t m_pid;
};

inline bool letWriteInto(const QString& folder, bool isAllowed) {
    const auto reading = QFile::ReadOwner | QFile::ExeOwner;
    return QFile::setPermissions(folder, isAllowed ? reading | QFile::WriteOwner : reading);
}

#endif

// False for a user whom no rights hold back: then a closed folder tests nothing.
inline bool canCloseFolders() {
#ifdef Q_OS_WIN
    return true;
#else
    return ::geteuid() != 0;
#endif
}

} // namespace hobel::test
