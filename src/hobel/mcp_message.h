// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <functional>
#include <optional>
#include <variant>

// The messages of the Model Context Protocol over stdio: JSON-RPC 2.0, one message on each line.
// What the methods mean is not known here.
namespace hobel::mcp {

inline constexpr int kParseError = -32700;
inline constexpr int kInvalidRequest = -32600;
inline constexpr int kMethodNotFound = -32601;
inline constexpr int kInvalidParams = -32602;
inline constexpr int kUnsupportedVersion = -32022;

inline constexpr qsizetype kLargestLine = 8 * 1024 * 1024;

struct Message {
    std::optional<QJsonValue> id; // a text or an integer. A notification has none
    QString method;
    QJsonObject params;
};

struct BadLine {
    std::optional<QJsonValue> id; // if it could be read
    int number = 0;
    QString problem;
};

// An answer, although nothing was asked. There is no sense in answering that.
struct StrayAnswer {};

std::variant<Message, BadLine, StrayAnswer> readLine(const QByteArray& line);

// Puts lines together from the pieces in which they arrive. A line that is too long is given
// as nothing, once.
class LineSplitter {
public:
    void feed(QByteArrayView bytes, const std::function<void(std::optional<QByteArray>)>& take);

private:
    QByteArray m_line;
    bool m_isTooLong = false;
};

// Each with its end of line.
QByteArray resultLine(const QJsonValue& id, const QJsonObject& result);
QByteArray errorLine(const std::optional<QJsonValue>& id, int number, const QString& message,
                     const QJsonObject& data = {});
QByteArray notificationLine(const QString& method, const QJsonObject& params);

} // namespace hobel::mcp
