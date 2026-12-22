// SPDX-License-Identifier: EUPL-1.2
#include "proto/message.h"

#include "geom/number.h"
#include "proto/frame.h"
#include "json/json.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace hobel::proto {

namespace {

using strictjson::JsonValue;
using strictjson::JsonWriter;

constexpr int kDeepest = 64;
constexpr double kLargestInteger = 9007199254740991.0;

struct Known {
    const char* code;
    int number;
};
constexpr std::array kKnown{Known{"parse_error", -32700},       Known{"invalid_request", -32600},
                            Known{"method_not_found", -32601},  Known{"invalid_params", -32602},
                            Known{"internal_error", -32603},    Known{"version", -32000},
                            Known{"revision_conflict", -32001}, Known{"busy", -32002},
                            Known{"cancelled", -32003},         Known{"limit", -32004},
                            Known{"stale_instance", -32005},    Known{"closing", -32006},
                            Known{"items_changed", -32007},     Known{"not_allowed", -32008}};
constexpr int kRegistryFailure = -32010; // every other code

bool isInteger(const JsonValue& number) {
    const QByteArrayView text = number.text();
    return !text.contains('.') && !text.contains('e') && !text.contains('E');
}

// The first number in the value that a double cannot hold as it is meant, or null.
std::optional<JsonValue> badNumber(const JsonValue& value) {
    switch (value.kind()) {
    case JsonValue::Kind::Number:
        if (isInteger(value) ? !value.integer() : !value.number())
            return value;
        return std::nullopt;
    case JsonValue::Kind::Array:
        for (const JsonValue& item : value.items())
            if (auto bad = badNumber(item))
                return bad;
        return std::nullopt;
    case JsonValue::Kind::Object:
        for (const auto& [name, member] : value.members())
            if (auto bad = badNumber(member))
                return bad;
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

struct Envelope {
    QString problem; // the rest is empty if there is one
    std::vector<std::pair<QString, JsonValue>> members;
    bool isObject = false;

    const JsonValue* find(QStringView name) const {
        const auto it = std::ranges::find(members, name, [](const auto& m) { return m.first; });
        return it == members.end() ? nullptr : &it->second;
    }
};

Envelope readEnvelope(const QByteArray& payload) {
    Envelope envelope;
    const strictjson::ParsedJson parsed = strictjson::parseJson(payload);
    if (parsed.error) {
        envelope.problem = QStringLiteral("%1 (byte %2)")
                               .arg(parsed.error->message, QString::number(parsed.error->offset));
    } else if (const auto bad = badNumber(parsed.root)) {
        envelope.problem =
            QStringLiteral("The number at byte %1 is too large or too small.").arg(bad->offset());
    } else {
        envelope.isObject = parsed.root.kind() == JsonValue::Kind::Object;
        envelope.members = parsed.root.members();
    }
    return envelope;
}

// Of an object that passed parseJson(). Qt reads large objects much faster than they can be
// put together member by member.
QJsonObject toQt(const JsonValue& object) {
    // Qt takes U+FEFF at the start of a string for a byte order mark and drops it, unless
    // it is escaped. A mark right after a quote is always in a string, so it can be.
    QByteArray text = object.text().toByteArray();
    text.replace("\"\xEF\xBB\xBF", "\"\\ufeff");
    return QJsonDocument::fromJson(text).object();
}

// The start of a name of any length, for a message.
QString shortened(QString name) {
    constexpr qsizetype most = 100;
    if (name.size() > most)
        name.truncate(name.at(most - 1).isHighSurrogate() ? most - 1 : most);
    return name;
}

bool isVersion2(const Envelope& envelope) {
    const JsonValue* version = envelope.find(u"jsonrpc");
    return version && version->string() == u"2.0";
}

std::optional<std::int64_t> positiveInteger(const JsonValue* value) {
    const auto number = value ? value->integer() : std::nullopt;
    return number && *number > 0 ? std::optional<std::int64_t>(*number) : std::nullopt;
}

// False if it is nested too deeply. The writer notices everything else.
bool write(JsonWriter& out, const QJsonValue& value, int depth);

bool write(JsonWriter& out, const QJsonObject& object, int depth) {
    if (depth == kDeepest)
        return false;
    out.beginObject();
    for (auto it = object.begin(); it != object.end(); ++it) {
        out.name(it.key());
        if (!write(out, it.value(), depth + 1))
            return false;
    }
    out.endObject();
    return true;
}

void write(JsonWriter& out, double value) {
    if (value == std::floor(value) && std::abs(value) > kLargestInteger && std::isfinite(value)) {
        // Without a point or an exponent the other side takes it for an integer, and those
        // must be exact.
        std::string text = geom::formatNumber(value);
        if (text.find_first_of(".e") == std::string::npos)
            text += ".0";
        out.kept(QByteArrayView(text.data(), qsizetype(text.size())));
        return;
    }
    out.number(value);
}

bool write(JsonWriter& out, const QJsonValue& value, int depth) {
    switch (value.type()) {
    case QJsonValue::Bool:
        out.boolean(value.toBool());
        return true;
    case QJsonValue::Double:
        write(out, value.toDouble());
        return true;
    case QJsonValue::String:
        out.string(value.toString());
        return true;
    case QJsonValue::Array: {
        if (depth == kDeepest)
            return false;
        out.beginArray();
        const QJsonArray items = value.toArray();
        for (const QJsonValue& item : items)
            if (!write(out, item, depth + 1))
                return false;
        out.endArray();
        return true;
    }
    case QJsonValue::Object:
        return write(out, value.toObject(), depth);
    default:
        out.kept("null");
        return true;
    }
}

// The message with these members after "jsonrpc".
std::optional<QByteArray> payload(std::initializer_list<std::pair<QStringView, QJsonValue>> with) {
    JsonWriter out;
    out.beginObject().name(u"jsonrpc").string(u"2.0");
    for (const auto& [name, value] : with) {
        out.name(name);
        if (!write(out, value, 1))
            return std::nullopt;
    }
    out.endObject();
    return out.take();
}

QJsonValue idValue(std::optional<std::int64_t> id) {
    return id ? QJsonValue(qint64(*id)) : QJsonValue(QJsonValue::Null);
}

} // namespace

QString RpcError::code() const {
    return data.value(u"code").toString();
}

QString RpcError::hint() const {
    return data.value(u"hint").toString();
}

bool RpcError::closes() const {
    const QString name = code();
    return name == u"parse_error" || name == u"invalid_request";
}

RpcError rpcError(const QString& code, const QString& message, const QString& hint,
                  QJsonObject more) {
    const auto known =
        std::ranges::find_if(kKnown, [&](const Known& k) { return code == QLatin1String(k.code); });
    more.insert(u"code", code);
    if (!hint.isEmpty())
        more.insert(u"hint", hint);
    return {known == kKnown.end() ? kRegistryFailure : known->number, message, std::move(more)};
}

RpcError rpcError(const doc::Error& error) {
    QJsonObject more = error.data;
    if (!error.argument.isEmpty())
        more.insert(u"field", error.argument);
    if (error.step)
        more.insert(u"step", *error.step);
    return rpcError(error.code, error.message, error.hint, std::move(more));
}

std::variant<Request, BadRequest> readRequest(const QByteArray& payload, std::int64_t lastId) {
    const Envelope envelope = readEnvelope(payload);
    if (!envelope.problem.isEmpty())
        return BadRequest{std::nullopt, rpcError(QStringLiteral("parse_error"), envelope.problem)};

    std::optional<std::int64_t> id = positiveInteger(envelope.find(u"id"));
    const bool increases = id && *id > lastId;
    if (!increases)
        id.reset(); // a second reply to an id would be taken for the first
    const auto invalid = [&](const QString& problem) {
        return BadRequest{id, rpcError(QStringLiteral("invalid_request"), problem)};
    };
    if (!envelope.isObject)
        return invalid(QStringLiteral("A message is one JSON object with one call."));
    if (!isVersion2(envelope))
        return invalid(QStringLiteral("The member \"jsonrpc\" must be \"2.0\"."));
    if (!increases)
        return invalid(QStringLiteral("The id must be a whole number above %1.").arg(lastId));
    for (const auto& [name, value] : envelope.members)
        if (name != u"jsonrpc" && name != u"id" && name != u"method" && name != u"params")
            return invalid(QStringLiteral("A request has no member \"%1\".").arg(shortened(name)));
    const JsonValue* method = envelope.find(u"method");
    if (!method || method->kind() != JsonValue::Kind::String)
        return invalid(QStringLiteral("The member \"method\" must be a string."));

    Request request{*id, *method->string(), {}};
    if (const JsonValue* params = envelope.find(u"params")) {
        if (params->kind() != JsonValue::Kind::Object)
            return BadRequest{id, rpcError(QStringLiteral("invalid_params"),
                                           QStringLiteral("The parameters must be an object."))};
        request.params = toQt(*params);
    }
    return request;
}

std::variant<Response, Notification, BadMessage> readFromHost(const QByteArray& payload) {
    const Envelope envelope = readEnvelope(payload);
    if (!envelope.problem.isEmpty())
        return BadMessage{envelope.problem};
    if (!isVersion2(envelope))
        return BadMessage{QStringLiteral("The host sent something else than JSON-RPC 2.0.")};

    const JsonValue* id = envelope.find(u"id");
    const JsonValue* method = envelope.find(u"method");
    const JsonValue* result = envelope.find(u"result");
    const JsonValue* error = envelope.find(u"error");
    if (!id) {
        const JsonValue* params = envelope.find(u"params");
        if (!method || method->kind() != JsonValue::Kind::String || result || error ||
            (params && params->kind() != JsonValue::Kind::Object))
            return BadMessage{QStringLiteral("The host sent a malformed notification.")};
        return Notification{*method->string(), params ? toQt(*params) : QJsonObject()};
    }

    const BadMessage malformed{QStringLiteral("The host sent a malformed reply.")};
    Response response{positiveInteger(id), {}};
    if (method || !result == !error || (!response.id && id->kind() != JsonValue::Kind::Null))
        return malformed;
    if (result) {
        if (!response.id || result->kind() != JsonValue::Kind::Object)
            return malformed;
        response.outcome = toQt(*result);
        return response;
    }
    if (error->kind() != JsonValue::Kind::Object)
        return malformed;
    const QJsonObject members = toQt(*error);
    const QJsonValue number = members.value(u"code");
    const RpcError read{number.toInt(), members.value(u"message").toString(),
                        members.value(u"data").toObject()};
    if (number.toInt(1) != number.toInt(2) || !members.value(u"message").isString() ||
        read.code().isEmpty())
        return malformed;
    response.outcome = read;
    return response;
}

std::optional<QByteArray> requestPayload(const Request& request) {
    return payload(
        {{u"id", qint64(request.id)}, {u"method", request.method}, {u"params", request.params}});
}

std::optional<QByteArray> resultPayload(std::int64_t id, const QJsonObject& result) {
    return payload({{u"id", qint64(id)}, {u"result", result}});
}

std::optional<QByteArray> notificationPayload(const QString& method, const QJsonObject& params) {
    return payload({{u"method", method}, {u"params", params}});
}

QByteArray errorPayload(std::optional<std::int64_t> id, const RpcError& error,
                        std::optional<std::int64_t> revision) {
    const auto with = [&](const RpcError& sent) {
        QJsonObject data = sent.data;
        data.insert(u"revision", idValue(revision));
        return payload({{u"id", idValue(id)},
                        {u"error", QJsonObject{{QStringLiteral("code"), sent.number},
                                               {QStringLiteral("message"), sent.message},
                                               {QStringLiteral("data"), data}}}});
    };
    std::optional<QByteArray> bytes = with(error);
    if (!bytes || bytes->size() > kLargestMessage)
        bytes = with(rpcError(QStringLiteral("internal_error"),
                              QStringLiteral("The host could not describe an error.")));
    return *std::move(bytes);
}

} // namespace hobel::proto
