// SPDX-License-Identifier: EUPL-1.2
#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QLocalSocket>
#include <QProcess>
#include <QTabWidget>
#include <QTimer>

#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
int host(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QLocalSocket socket;
    QObject::connect(&socket, &QLocalSocket::readyRead, [&] {
        // A different byte on every round trip catches stale replies.
        const QByteArray requests = socket.readAll();
        if (socket.write(requests) != requests.size())
            app.exit(2);
    });
    QObject::connect(&socket, &QLocalSocket::disconnected, [&] {
        std::fprintf(stderr, "owner EOF\n");
        app.quit();
    });
    if (!socket.setSocketDescriptor(STDIN_FILENO))
        return 3;
    QTimer::singleShot(25000, &app, [&] { app.exit(4); });
    return app.exec();
}

struct Tab {
    QLocalSocket socket;
    QElapsedTimer silence;
    QTimer ping, watchdog;
    QLabel status;
    int sent = 0, received = 0;
    bool hung = false;

    bool attach(QTabWidget& tabs, int fd, const char* name) {
        tabs.addTab(&status, QString::fromLatin1(name));
        QObject::connect(&socket, &QLocalSocket::readyRead, [this, name] {
            for (char reply : socket.readAll()) {
                if (++received > sent || received != reply) {
                    QCoreApplication::exit(5);
                    return;
                }
                silence.restart();
                status.setText(QStringLiteral("Reply %1").arg(received));
                std::fprintf(stderr, "%s reply %d\n", name, received);
            }
        });
        QObject::connect(&socket, &QLocalSocket::disconnected, [this, name] {
            ping.stop();
            watchdog.stop();
            status.setText(QStringLiteral("Reopen or close"));
            std::fprintf(stderr, "%s disconnected\n", name);
        });
        if (!socket.setSocketDescriptor(fd))
            return false;
        QObject::connect(&ping, &QTimer::timeout, [this] {
            const char id = static_cast<char>(++sent);
            if (socket.write(&id, 1) != 1)
                QCoreApplication::exit(6);
        });
        QObject::connect(&watchdog, &QTimer::timeout, [this, name] {
            if (!hung && silence.elapsed() >= 10000) {
                hung = true;
                status.setText(QStringLiteral("Wait or stop this project"));
                std::fprintf(stderr, "%s timeout %lld\n", name,
                             static_cast<long long>(silence.elapsed()));
            }
        });
        silence.start();
        ping.start(2000);
        watchdog.start(50);
        return true;
    }
};

int shell(int argc, char** argv) {
    QApplication app(argc, argv);
    QTabWidget tabs;
    Tab first, second;
    if (!first.attach(tabs, STDIN_FILENO, "A") || !second.attach(tabs, STDOUT_FILENO, "B"))
        return 7;
    // A reply already buffered when A died is insufficient evidence.
    QObject::connect(&first.socket, &QLocalSocket::disconnected,
                     [&second] { std::fprintf(stderr, "B sent through %d\n", second.sent); });
    tabs.show();
    return app.exec();
}

// Keep the test driver as parent of all three processes. It can then
// verify exit status after SIGKILL without polling PIDs of orphaned hosts.
struct Pair {
    int fd[2] = {-1, -1};
    bool open() {
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fd) != 0)
            return false;
        for (int end : fd)
            if (::fcntl(end, F_SETFD, FD_CLOEXEC) < 0)
                return false;
        return true;
    }
    void release() {
        for (int& end : fd) {
            if (end >= 0)
                ::close(end);
            end = -1;
        }
    }
    ~Pair() { release(); }
};

bool start(QProcess& process, int input, int output = -1) {
    process.setChildProcessModifier([input, output] {
        if (::dup2(input, STDIN_FILENO) < 0 || (output >= 0 && ::dup2(output, STDOUT_FILENO) < 0))
            ::_exit(8);
    });
    process.setReadChannel(QProcess::StandardError);
    process.start(QCoreApplication::applicationFilePath(),
                  {output < 0 ? QStringLiteral("host") : QStringLiteral("shell")});
    return process.waitForStarted(2000);
}

int experiment() {
    Pair a, b;
    QProcess first, second, window;
    if (!a.open() || !b.open() || !start(first, a.fd[0]) || !start(second, b.fd[0]) ||
        !start(window, a.fd[1], b.fd[1]))
        return 9;
    // A surviving duplicate in the driver or sibling would suppress EOF.
    a.release();
    b.release();
    QElapsedTimer elapsed;
    elapsed.start();
    bool stopped = false, killed = false, disconnected = false;
    int live = 0;
    int sentBeforeFailure = -1;
    while (elapsed.elapsed() < 20000) {
        if (!window.canReadLine() && !window.waitForReadyRead(500)) {
            if (window.state() == QProcess::NotRunning)
                break;
            continue;
        }
        while (window.canReadLine()) {
            const QByteArray line = window.readLine();
            std::fprintf(stderr, "%lld ms %s", static_cast<long long>(elapsed.elapsed()),
                         line.constData());
            if (line.startsWith("A reply ")) {
                if (stopped || first.processId() <= 0 ||
                    ::kill(static_cast<pid_t>(first.processId()), SIGSTOP) != 0)
                    return 10;
                stopped = true;
            } else if (line.startsWith("A timeout ") && stopped && !killed) {
                if (live < 3 || line.mid(10).trimmed().toInt() < 10000)
                    return 11;
                first.kill();
                if (!first.waitForFinished(2000) || first.exitStatus() != QProcess::CrashExit)
                    return 12;
                killed = true;
            } else if (line.startsWith("A disconnected") && killed) {
                disconnected = true;
            } else if (line.startsWith("B sent through ") && disconnected) {
                sentBeforeFailure = line.mid(15).trimmed().toInt();
            } else if (line.startsWith("B reply ")) {
                if (sentBeforeFailure > 0 && line.mid(8).trimmed().toInt() > sentBeforeFailure) {
                    window.kill();
                    if (!window.waitForFinished(2000) || window.exitStatus() != QProcess::CrashExit)
                        return 13;
                    if (!second.waitForFinished(2000) ||
                        second.exitStatus() != QProcess::NormalExit || second.exitCode() != 0 ||
                        !second.readAllStandardError().contains("owner EOF"))
                        return 14;
                    std::fprintf(stderr, "B saw shell EOF and exited cleanly\n");
                    return 0;
                }
                if (stopped && !killed)
                    ++live;
            } else if (line.startsWith("B timeout") || line.startsWith("B disconnected")) {
                return 15;
            }
        }
    }
    std::fprintf(stderr, "shell error %d, hosts: %s %s\n", window.exitCode(),
                 first.readAllStandardError().constData(),
                 second.readAllStandardError().constData());
    return 16;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && QByteArray(argv[1]) == "host")
        return host(argc, argv);
    if (argc == 2 && QByteArray(argv[1]) == "shell")
        return shell(argc, argv);
    QCoreApplication app(argc, argv);
    return experiment();
}
