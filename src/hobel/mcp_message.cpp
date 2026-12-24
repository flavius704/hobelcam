// SPDX-License-Identifier: EUPL-1.2
#include "hobel/mcp_message.h"

#include "json/json.h"

#include <QJsonDocument>

#include <utility>

namespace hobel::mcp {
namespace {

using strictjson::JsonValue;

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

std::optional<QJsonValue> readId(const JsonValue& value) {
    if (const auto name = value.string())
        return QJsonValue(*name);
    if (const auto number = value.integer())
        return QJsonValue(*number);
    return std::nullopt;
}

QByteArray line(QJsonObject message) {
    message.insert(text("jsonrpc"), text("2.0"));
    // Compact JSON has no line breaks, and those in texts are escaped.
    return QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
}

} // namespace

std::variant<Message, BadLine, StrayAnswer> readLine(const QByteArray& line) {
    const strictjson::ParsedJson parsed = strictjson::parseJson(line);
    if (parsed.error)
        return BadLine{{}, kParseError, text("Parse error: ") + parsed.error->message};
    if (parsed.root.kind() != JsonValue::Kind::Object)
        return BadLine{{}, kInvalidRequest, text("A message is one JSON object.")};

    std::optional<JsonValue> version, id, method, params;
    bool isAnswer = false;
    for (auto& [name, value] : parsed.root.members()) {
        if (name == u"jsonrpc")
            version = value;
        else if (name == u"id")
            id = value;
        else if (name == u"method")
            method = value;
        else if (name == u"params")
            params = value;
        else if (name == u"result" || name == u"error")
            isAnswer = true;
    }
    if (isAnswer && !method)
        return StrayAnswer{};

    Message message;
    if (id)
        message.id = readId(*id);
    const auto bad = [&](int number, const QString& problem) {
        return BadLine{message.id, number, problem};
    };
    if (id && !message.id)
        return bad(kInvalidRequest, text("\"id\" is a text or an integer."));
    if (!version || version->string() != text("2.0"))
        return bad(kInvalidRequest, text("\"jsonrpc\" must be \"2.0\"."));
    const auto name = method ? method->string() : std::nullopt;
    if (!name)
        return bad(kInvalidRequest, text("\"method\" is missing or not a text."));
    message.method = *name;
    if (params) {
        if (params->kind() != JsonValue::Kind::Object)
            return bad(kInvalidParams, text("\"params\" is an object."));
        if (strictjson::unusableNumber(*params))
            return bad(kInvalidParams, text("A number is too large or too small."));
        message.params = strictjson::toQt(*params);
    }
    return message;
}

void LineSplitter::feed(QByteArrayView bytes,
                        const std::function<void(std::optional<QByteArray>)>& take) {
    while (!bytes.isEmpty()) {
        const qsizetype end = bytes.indexOf('\n');
        const QByteArrayView piece = end < 0 ? bytes : bytes.first(end);
        if (!m_isTooLong && m_line.size() + piece.size() > kLargestLine) {
            m_isTooLong = true;
            m_line = {};
        }
        if (!m_isTooLong)
            m_line += piece;
        if (end < 0)
            return;
        bytes = bytes.sliced(end + 1);
        const QByteArray line = std::exchange(m_line, {});
        if (std::exchange(m_isTooLong, false))
            take(std::nullopt);
        else if (!line.trimmed().isEmpty())
            take(line);
    }
}

QByteArray resultLine(const QJsonValue& id, const QJsonObject& result) {
    return line({{text("id"), id}, {text("result"), result}});
}

QByteArray errorLine(const std::optional<QJsonValue>& id, int number, const QString& message,
                     const QJsonObject& data) {
    QJsonObject error{{text("code"), number}, {text("message"), message}};
    if (!data.isEmpty())
        error.insert(text("data"), data);
    QJsonObject whole{{text("error"), error}};
    if (id)
        whole.insert(text("id"), *id);
    return line(whole);
}

QByteArray notificationLine(const QString& method, const QJsonObject& params) {
    return line({{text("method"), method}, {text("params"), params}});
}

} // namespace hobel::mcp
