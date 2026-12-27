// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/mcp_message.h"
#include "hobel/mcp_project.h"
#include "hobel/mcp_roots.h"
#include "hobel/mcp_tools.h"

#include <QElapsedTimer>
#include <QObject>
#include <QStringList>

#include <deque>
#include <functional>
#include <map>
#include <optional>

namespace hobel::mcp {

inline constexpr int kMostProjects = 32;
inline constexpr int kMostRequests = 1024;

// The MCP server without its streams (docs/mcp.md). Speaks both revisions of the protocol: the
// one in which each request says its version, and the one that starts with "initialize".
class Server : public QObject {
    Q_OBJECT
public:
    struct Setup {
        QString program; // the path of `hobel`, for hosts
        Roots roots;
        proto::Registry hosts;
        cli::CallTimes times;
    };
    using Send = std::function<void(const QByteArray& line)>;

    // The registry must outlive this.
    Server(const doc::Registry& commands, Setup setup, Send send);

    // One line that the client sent.
    void take(const QByteArray& line);
    // A line longer than kLargestLine was dropped.
    void tooLong();
    // The client has gone: takes back what is on its way and lets go of the projects.
    void end();

signals:
    void ended(); // after end(), once the hosts started here have ended

private:
    struct Request {
        QJsonValue id;
        bool isModern = false;
        std::optional<QJsonValue> progressToken;
        double progress = 0;
        QElapsedTimer sinceProgress;
        QString progressMessage;
        // What to take back if it is cancelled.
        QString project;
        std::int64_t call = 0; // 0 while the project is being opened
    };
    struct Handle {
        Project* project = nullptr;
        bool isOpen = false; // or the agent has not got the handle yet
    };
    using Key = QString; // of a request: the type and the value of its id

    void request(const Message& message);
    void notification(const Message& message);
    void initialize(const Message& message);
    QJsonObject discovered() const;
    void callTool(const Key& key, const QJsonObject& params);
    void runCommand(const Key& key, const QJsonObject& given);
    void run(const Key& key, const doc::Command& command, const QString& target, QJsonObject args);
    void open(const Key& key, const doc::Command& command, const QString& path,
              Project::Call loader);
    Project* projectOf(const Key& key, const QString& handle);
    void projectEnded(const QString& handle);

    Project::Reply replyTo(const Key& key, const doc::Command& command, const QJsonObject& args);
    Project::Progress progressOf(const Key& key);

    // A request gets one of these, unless it was cancelled.
    void complete(const Key& key, QJsonObject result);
    void failRequest(const Key& key, int number, const QString& message);
    void succeed(const Key& key, const QJsonObject& value);
    void refuse(const Key& key, const proto::RpcError& error);
    void refuse(const Key& key, const doc::Error& error) { refuse(key, proto::rpcError(error)); }

    const doc::Registry& m_commands;
    Setup m_setup;
    Send m_send;
    Tools m_tools;
    bool m_isLegacy = false;
    bool m_isEnding = false;
    std::map<Key, Request> m_requests;
    std::map<QString, Handle> m_projects;
    std::deque<std::pair<QString, proto::RpcError>> m_closed; // the last handles, and why
};

} // namespace hobel::mcp
