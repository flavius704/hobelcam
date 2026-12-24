// SPDX-License-Identifier: EUPL-1.2
// Makes slow_host into dying_host, which kills itself before the file changing call with the
// number HOBEL_DIE_AT, counted from 1, or half way through it if HOBEL_DIE_HALF is set.
// HOBEL_DIE_LOG names a file that gets one line for every such call. So a test reaches every
// state that a killed host can leave on the disk, also those that last microseconds.
//
// These functions stand in front of those of the C library, for Qt as well. Linux only.
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

long numberIn(const char* variable) {
    const char* text = std::getenv(variable);
    return text ? std::strtol(text, nullptr, 10) : 0;
}

void die() {
    (void)syscall(SYS_kill, getpid(), SIGKILL);
}

void log(long number, const char* call, const char* path) {
    static const int file = [] {
        const char* name = std::getenv("HOBEL_DIE_LOG");
        return name ? int(syscall(SYS_openat, AT_FDCWD, name,
                                  O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600))
                    : -1;
    }();
    if (file < 0)
        return;
    char line[4300];
    const int length = std::snprintf(line, sizeof line, "%ld %s %s\n", number, call, path);
    (void)syscall(SYS_write, file, line, std::size_t(length));
}

// Whether this is the call to die in half way. Does not return if it is the one to die before.
bool isLast(const char* call, const char* path, bool hasHalves = false) {
    static std::atomic<long> count = 0;
    static const long at = numberIn("HOBEL_DIE_AT");
    static const bool dividesIt = std::getenv("HOBEL_DIE_HALF") != nullptr;
    const long number = ++count;
    log(number, call, path);
    if (number != at)
        return false;
    if (!dividesIt || !hasHalves)
        die();
    return true;
}
bool isLast(const char* call, int file, bool hasHalves = false) {
    struct stat info{};
    if (fstat(file, &info) != 0 || !S_ISREG(info.st_mode))
        return false;
    char link[64];
    char path[4096];
    (void)std::snprintf(link, sizeof link, "/proc/self/fd/%d", file);
    const ssize_t length = readlink(link, path, sizeof path - 1);
    path[length > 0 ? length : 0] = 0;
    return isLast(call, path, hasHalves);
}

} // namespace

extern "C" {

ssize_t write(int file, const void* data, size_t size) {
    if (isLast("write", file, size > 1)) {
        (void)syscall(SYS_write, file, data, size / 2);
        die();
    }
    return syscall(SYS_write, file, data, size);
}
ssize_t pwrite(int file, const void* data, size_t size, off_t at) {
    if (isLast("pwrite", file, size > 1)) {
        (void)syscall(SYS_pwrite64, file, data, size / 2, at);
        die();
    }
    return syscall(SYS_pwrite64, file, data, size, at);
}
int ftruncate(int file, off_t size) noexcept {
    (void)isLast("ftruncate", file);
    return int(syscall(SYS_ftruncate, file, size));
}
// Under their other names, which Qt uses.
ssize_t pwrite64(int file, const void* data, size_t size, off64_t at) {
    return pwrite(file, data, size, at);
}
int ftruncate64(int file, off64_t size) noexcept {
    return ftruncate(file, size);
}
int fsync(int file) {
    (void)isLast("fsync", file);
    return int(syscall(SYS_fsync, file));
}
int fdatasync(int file) {
    (void)isLast("fdatasync", file);
    return int(syscall(SYS_fdatasync, file));
}
int rename(const char* from, const char* to) noexcept {
    (void)isLast("rename", to);
    return int(syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 0));
}
int renameat(int fromFolder, const char* from, int toFolder, const char* to) noexcept {
    (void)isLast("renameat", to);
    return int(syscall(SYS_renameat2, fromFolder, from, toFolder, to, 0));
}
int renameat2(int fromFolder, const char* from, int toFolder, const char* to,
              unsigned int flags) noexcept {
    (void)isLast("renameat2", to);
    return int(syscall(SYS_renameat2, fromFolder, from, toFolder, to, flags));
}
int link(const char* from, const char* to) noexcept {
    (void)isLast("link", to);
    return int(syscall(SYS_linkat, AT_FDCWD, from, AT_FDCWD, to, 0));
}
int linkat(int fromFolder, const char* from, int toFolder, const char* to, int flags) noexcept {
    (void)isLast("linkat", to);
    return int(syscall(SYS_linkat, fromFolder, from, toFolder, to, flags));
}
int unlink(const char* path) noexcept {
    (void)isLast("unlink", path);
    return int(syscall(SYS_unlinkat, AT_FDCWD, path, 0));
}
int unlinkat(int folder, const char* path, int flags) noexcept {
    (void)isLast("unlinkat", path);
    return int(syscall(SYS_unlinkat, folder, path, flags));
}

} // extern "C"
