// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "proto/host_finder.h"
#include "proto/message.h"

#include <QElapsedTimer>
#include <QJsonObject>

#include <chrono>
#include <cstdint>
#include <memory>
#include <variant>

namespace hobel::cli {

struct CallTimes {
    proto::FindTimes find;
    std::chrono::milliseconds ping{2000};
    std::chrono::milliseconds silent{10000};
    std::chrono::milliseconds exit{5000}; // for a host to end after its last word
};

// The connection to a host for a program that has nothing to do but wait for the answer.
// Deleting it kills a host that was started for it and has not ended.
class HostCall {
public:
    using Outcome = std::variant<QJsonObject, proto::RpcError>;

    HostCall(proto::HostConnection host, const CallTimes& times)
        : m_host(std::move(host)), m_times(times) {}

    // Finds or starts the host. Needs a QCoreApplication.
    static doc::Result<std::unique_ptr<HostCall>> connect(const proto::Registry& registry,
                                                          const proto::ProjectPath& path,
                                                          proto::Mode mode, const QString& program,
                                                          const CallTimes& times);

    const proto::HelloReply& hello() const { return m_host.hello; }

    // Waits as long as the host shows signs of life. Its own errors besides those of the host
    // are host_silent and host_lost. After them, every further call gives host_lost.
    Outcome ask(const QString& method, const QJsonObject& params);
    // The id that the next one gets.
    std::int64_t nextRequest() const { return m_lastId + 1; }
    // One command. `controls` go beside the args.
    Outcome command(const QString& name, const QJsonObject& args, QJsonObject controls = {});
    // The newest session.file. What a command has changed about it comes after the answer to it,
    // so this asks once more.
    Outcome file();

    // Disconnects. A host started here has ended then, and what it wrote is given.
    QByteArray leave();

private:
    bool send(std::int64_t id, const QString& method, const QJsonObject& params);
    Outcome lost(const QString& why);

    proto::HostConnection m_host;
    CallTimes m_times;
    std::int64_t m_lastId = 1; // that of hello
    bool m_isLost = false;
    QJsonObject m_file;
};

} // namespace hobel::cli
