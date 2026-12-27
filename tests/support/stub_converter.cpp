// SPDX-License-Identifier: EUPL-1.2
// Stands in for a converter that misbehaves in the way its first argument says. Without Qt, which
// has something to say itself when the language is "C".
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>

#include <shellapi.h>
#endif

namespace {

#ifdef _WIN32
// What main() gets there has lost the letters that the language of the system does not have.
std::vector<std::string> argumentsOf(int, char**) {
    int count = 0;
    LPWSTR* const wide = ::CommandLineToArgvW(::GetCommandLineW(), &count);
    std::vector<std::string> result;
    for (int i = 1; i < count; ++i) {
        std::string bytes(std::size_t(::WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0,
                                                            nullptr, nullptr)),
                          '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, bytes.data(), int(bytes.size()), nullptr,
                              nullptr);
        bytes.pop_back(); // the zero at the end
        result.push_back(bytes);
    }
    ::LocalFree(wide);
    return result;
}
#else
std::vector<std::string> argumentsOf(int argc, char** argv) {
    return {argv + 1, argv + argc};
}
#endif

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    ::_setmode(::_fileno(stdout), _O_BINARY); // line ends as they are written
#endif
    const std::vector<std::string> arguments = argumentsOf(argc, argv);
    const std::string what = arguments.empty() ? "" : arguments[0];
    const std::string more = arguments.size() < 2 ? "" : arguments[1];
    if (what == "arguments") {
        for (const std::string& each : arguments)
            std::printf("%s\n", each.c_str());
    } else if (what == "surroundings") {
        for (const char* name : {"TMPDIR", "TEMP", "TMP", "LC_ALL", "GS_OPTIONS", "GS_DEVICE"}) {
            const char* const value = std::getenv(name);
            std::printf("%s=%s\n", name, value ? value : "-");
        }
        std::printf("%s\n", std::filesystem::current_path().string().c_str());
    } else if (what == "fail") {
        std::fputs(more.c_str(), stderr);
        return 3;
    } else if (what == "crash") {
        std::abort();
    } else if (what == "sleep") {
        // So that the test can see whether it was ended.
        for (int i = 0; i < 600; ++i) {
            std::ofstream("alive") << i;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    } else if (what == "chatter") {
        const std::string line(1024, 'x');
        for (int i = 0; i < 64 * 1024; ++i) // at most 64 MiB, if nobody stops it
            if (std::fwrite(line.data(), 1, line.size(), stdout) == 0)
                return 1;
    } else if (what == "write") {
        const std::string block(std::size_t(1) << 16, 'x');
        std::ofstream file("big", std::ios::binary);
        for (int i = 0; i < 256; ++i) // 16 MiB
            if (!file.write(block.data(), std::streamsize(block.size())).flush())
                return 1;
    } else if (what == "allocate") {
        // Only asked for and never touched, so it costs nothing.
        void* volatile memory = std::malloc(std::strtoull(more.c_str(), nullptr, 10));
        if (!memory) {
            std::fputs("Error: no memory", stderr);
            return 1;
        }
        std::free(memory);
    }
    return 0;
}
