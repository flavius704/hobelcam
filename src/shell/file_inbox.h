// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "proto/registry.h"

#include <QBasicTimer>
#include <QLocalServer>
#include <QObject>
#include <QStringList>

#include <chrono>
#include <optional>

class QLocalSocket;

namespace hobel::shell {

// The files that the program was started with.
struct StartFiles {
    QStringList files; // with their whole paths: the window that opens them can have another folder
    QStringList refused; // as they are shown. Their real names are bytes that are no text.
};
// `arguments` without the name of the program and without options.
StartFiles startFiles(const QStringList& arguments, const char* const* asBytes);

// Where the files arrive that are opened while this window is there already: from a later start of
// the program, and from the desktop. Only one window of the user gets those of later starts.
//
// Both sides are the same program, so docs/protocol.md does not speak of what they say. They find
// each other as a client finds a host, under a path that no project can have. The window says that
// it is there, and only then is it given the files, so that a window that hangs does not open them
// long after another one did. It says that it took them, so that none are lost if it is just
// closing.
class FileInbox : public QObject {
    Q_OBJECT
public:
    explicit FileInbox(proto::Registry registry, QObject* parent = nullptr);
    ~FileInbox() override;

    // Whether this is now the window that gets the files. If not, it tries again now and then, as
    // the other one can go.
    bool take();
    // Before the window goes. What it has not taken yet is opened by those who sent it.
    void stop();

    // For a later start: gives the files to the window that gets them. False if there is none or
    // it does not answer in time, and then it will not open them either.
    static bool pass(const proto::Registry& registry, const QStringList& files,
                     std::chrono::milliseconds time);

    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    // With what lets the window come to the front on some desktops, or nothing.
    void arrived(const QStringList& files, const QString& token);

protected:
    void timerEvent(QTimerEvent* event) override;

private:
    void welcome();

    proto::Registry m_registry;
    std::optional<proto::Registration> m_place;
    QLocalServer m_server; // goes before the place, which removes its socket
    QBasicTimer m_timer;
};

} // namespace hobel::shell
