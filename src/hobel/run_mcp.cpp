// SPDX-License-Identifier: EUPL-1.2
#include "hobel/run_mcp.h"

#include "hobel/mcp_server.h"

#include <QCoreApplication>

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <semaphore>
#include <thread>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace hobel::mcp {
namespace {

constexpr int kUsage = 2; // as for the other commands of `hobel`
constexpr int kInternal = 4;
constexpr std::size_t kReadAtOnce = 64 * 1024;
constexpr int kMostPieces = 64; // read ahead of the server

constexpr const char* kHelp =
    "Usage: hobel mcp --root <directory> [--root <directory> ...]\n"
    "\n"
    "Serves an agent such as Claude Code over the Model Context Protocol, on stdin and stdout.\n"
    "It can only use files in the directories given with --root.\n"
    "Relative paths start at the first one.\n";

void say(std::FILE* stream, const QByteArray& words) {
    std::fwrite(words.constData(), 1, std::size_t(words.size()), stream);
    std::fflush(stream);
}

// Gives what there is instead of waiting for a full piece, as QFile and fread do.
std::ptrdiff_t readSome(std::array<char, kReadAtOnce>& piece) {
#ifdef Q_OS_WIN
    return ::_read(0, piece.data(), unsigned(piece.size()));
#else
    std::ptrdiff_t got = 0;
    do {
        got = ::read(0, piece.data(), piece.size());
    } while (got < 0 && errno == EINTR);
    return got;
#endif
}

struct Input {
    std::counting_semaphore<kMostPieces> room{kMostPieces};
    std::atomic<bool> hasEnded = false;
};

} // namespace

int runServer(const QStringList& arguments, const doc::Registry& commands, const QString& program) {
    QStringList folders;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString& argument = arguments[i];
        if (argument == u"--help") {
            say(stdout, kHelp);
            return 0;
        }
        if (argument.startsWith(u"--root=")) {
            folders << argument.sliced(7);
        } else if (argument == u"--root" && i + 1 < arguments.size()) {
            folders << arguments[++i];
        } else {
            say(stderr, "Error: hobel mcp cannot use \"" + argument.toUtf8() + "\".\n\n" + kHelp);
            return kUsage;
        }
    }
    const auto roots = Roots::of(folders);
    if (!roots) {
        const doc::Error& error = roots.error();
        say(stderr, "Error: " + error.message.toUtf8() + '\n' +
                        (error.hint.isEmpty() ? QByteArray() : error.hint.toUtf8() + '\n'));
        return kUsage;
    }
    const auto hosts = proto::Registry::open();
    if (!hosts) {
        say(stderr, "Error: " + hosts.error().message.toUtf8() + '\n');
        return kInternal;
    }
#ifdef Q_OS_WIN
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
#else
    // A client that has gone is noticed when writing fails.
    std::signal(SIGPIPE, SIG_IGN);
#endif

    bool isBroken = false;
    Server* running = nullptr;
    Server server(commands, {program, roots.value(), hosts.value(), {}},
                  [&](const QByteArray& line) {
                      const auto size = std::size_t(line.size());
                      if (isBroken || (std::fwrite(line.constData(), 1, size, stdout) == size &&
                                       std::fflush(stdout) == 0))
                          return;
                      isBroken = true;
                      // Later, as the server is in the middle of something.
                      QMetaObject::invokeMethod(running, &Server::end, Qt::QueuedConnection);
                  });
    running = &server;
    QObject::connect(&server, &Server::ended, qApp, [] { QCoreApplication::exit(0); });

    // Qt cannot wait for a pipe and the terminal alike on every system, so a thread does.
    LineSplitter lines;
    const auto input = std::make_shared<Input>();
    std::thread reader([input, &server, &lines] {
        std::array<char, kReadAtOnce> piece;
        while (true) {
            const std::ptrdiff_t got = readSome(piece);
            if (got <= 0)
                break;
            input->room.acquire();
            QMetaObject::invokeMethod(
                &server,
                [input, &server, &lines, bytes = QByteArray(piece.data(), got)] {
                    input->room.release();
                    lines.feed(bytes, [&server](const std::optional<QByteArray>& line) {
                        line ? server.take(*line) : server.tooLong();
                    });
                },
                Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(&server, &Server::end, Qt::QueuedConnection);
        input->hasEnded = true;
    });
    const int exit = QCoreApplication::exec();
    if (!input->hasEnded) {
        // Nothing wakes a thread that waits for input, and it must not outlive the server.
        std::fflush(stderr);
        std::_Exit(exit);
    }
    reader.join();
    return exit;
}

} // namespace hobel::mcp
