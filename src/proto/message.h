// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/result.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <optional>
#include <variant>

// The messages in frames of kind 1: the profile of JSON-RPC 2.0 in docs/protocol.md,
// "Stream and handshake" and "Calls after hello". What the methods mean is not known here.
namespace hobel::proto {

// Why a request failed. Programs act on code(), never on the text.
struct RpcError {
    int number = 0; // the "code" of JSON-RPC
    QString message;
    QJsonObject data; // with "code", and "revision" once it was sent

    QString code() const;
    QString hint() const;
    // The peer cannot be trusted to speak the protocol: reply, then close.
    bool closes() const;

    friend bool operator==(const RpcError&, const RpcError&) = default;
};

// `code` is the stable name, which decides the number. `more` are other members of data,
// such as "measured" and "allowed".
RpcError rpcError(const QString& code, const QString& message, const QString& hint = {},
                  QJsonObject more = {});
// A refusal of a command or of the registry.
RpcError rpcError(const doc::Error& error);

struct Request {
    std::int64_t id = 0;
    QString method;
    QJsonObject params;
};

struct BadRequest {
    std::optional<std::int64_t> id; // nothing if it could not be read or had been used
    RpcError error;
};

// Reads what a client sent. `lastId` is the id of the request before on the connection, or
// 0, since ids must increase.
std::variant<Request, BadRequest> readRequest(const QByteArray& payload, std::int64_t lastId);

struct Response {
    std::optional<std::int64_t> id; // nothing if the host could not read the request
    std::variant<QJsonObject, RpcError> outcome;
};

struct Notification {
    QString method;
    QJsonObject params;
};

struct BadMessage {
    QString problem; // for the log. The connection has to be closed
};

// Reads what the host sent. Members of the message that this version does not know are
// ignored: a later minor version can add them.
std::variant<Response, Notification, BadMessage> readFromHost(const QByteArray& payload);

// The payloads to send. Nothing if the content cannot be sent: a number that is not finite,
// half a surrogate pair, or more than 64 levels. The caller compares the size with
// kLargestMessage, since only it knows what to say about too much.
std::optional<QByteArray> requestPayload(const Request& request);
std::optional<QByteArray> resultPayload(std::int64_t id, const QJsonObject& result);
std::optional<QByteArray> notificationPayload(const QString& method, const QJsonObject& params);
// `revision` is the current one, or nothing before a client is attached. Always gives a
// message that can be sent, if need be internal_error instead.
QByteArray errorPayload(std::optional<std::int64_t> id, const RpcError& error,
                        std::optional<std::int64_t> revision);

} // namespace hobel::proto
