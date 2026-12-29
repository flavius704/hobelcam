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
    bool hold() const {
        if (hasEnded())
            return false;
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
                    isAll = isAll && ::GetLastError() == ERROR_INVALID_PARAMETER; // it has ended
                    return;
                }
                const DWORD before = ::SuspendThread(handle.get());
                if (before == kFailed) {
                    isAll = isAll && detail::wasEnding(handle.get());
                    return;
                }
                if (before > 0)
                    ::ResumeThread(handle.get());
                else
                    mine.push_back(std::move(handle));
                held.push_back(thread);
                isNew = true;
            });
            if (!isListed || !isAll) {
                for (const auto& thread : mine)
                    ::ResumeThread(thread.get());
                return false;
            }
        }
        return !held.empty();
    }
    bool goOn() const {
        if (hasEnded())
            return false;
        bool isAll = true;
        const bool isListed = detail::eachThread(m_pid, [&isAll](DWORD thread) {
            const auto handle = openThread(thread);
            if (!handle)
                isAll = isAll && ::GetLastError() == ERROR_INVALID_PARAMETER; // it has ended
            else if (::ResumeThread(handle.get()) == kFailed)
                isAll = isAll && detail::wasEnding(handle.get());
        });
        return isListed && isAll;
    }

private:
    static constexpr DWORD kFailed = static_cast<DWORD>(-1);
    static detail::Handle openThread(DWORD thread) {
        return detail::owned(::OpenThread(THREAD_SUSPEND_RESUME | SYNCHRONIZE, FALSE, thread));
    }

    DWORD m_pid;
    detail::Handle m_handle;
    bool m_isNobody;
};

// Whether files can be made, renamed and removed in a folder. Those in it stay as they are.
inline bool letWriteInto(const QString& folder, bool isAllowed) {
    std::wstring name = QDir::toNativeSeparators(folder).toStdWString();
    PACL old = nullptr;
    PSECURITY_DESCRIPTOR all = nullptr;
    if (::GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                nullptr, &old, nullptr, &all) != ERROR_SUCCESS)
        return false;
    // By its number, as the name of everyone depends on the language of the system.
    std::array<BYTE, SECURITY_MAX_SID_SIZE> everyone{};
    DWORD size = static_cast<DWORD>(everyone.size());
    if (!::CreateWellKnownSid(WinWorldSid, nullptr, everyone.data(), &size)) {
        ::LocalFree(all);
        return false;
    }
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_DELETE_CHILD;
    entry.grfAccessMode = isAllowed ? REVOKE_ACCESS : DENY_ACCESS;
    entry.grfInheritance = NO_INHERITANCE;
    ::BuildTrusteeWithSidW(&entry.Trustee, everyone.data());
    PACL changed = nullptr;
    const bool isDone =
        ::SetEntriesInAclW(1, &entry, old, &changed) == ERROR_SUCCESS &&
        ::SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                nullptr, changed, nullptr) == ERROR_SUCCESS;
    ::LocalFree(changed);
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
            return info.si_pid == m_pid;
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
