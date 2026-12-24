// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QString>
#include <QStringView>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// Strict JSON, for .hbl files (docs/hbl-format.md) and the protocol (docs/protocol.md). Qt's
// classes sort members, drop duplicate keys and print numbers their own way, so they can neither
// check nor keep a file. A module of its own, so that the window reads messages without linking the
// importers. Many functions are called json, so the namespace is not.
namespace hobel::strictjson {

struct ParsedJson;

// A value in a text that parseJson() accepted. It shares that text, so it is cheap to copy
// and can outlive the rest. Strings and numbers are read only when asked for: 8 MiB of JSON
// can hold four million values.
class JsonValue {
public:
    enum class Kind { Null, Boolean, Number, String, Array, Object };

    JsonValue() = default; // null

    Kind kind() const;
    // Exactly as written, without the space around it. Valid as long as a value of this
    // text lives.
    QByteArrayView text() const;
    qint64 offset() const; // of the first byte in the whole text

    // Nothing if the value is of another kind.
    std::optional<bool> boolean() const;
    std::optional<QString> string() const;
    // Nothing also for a number too large for a double, or too close to zero, such as 1e-400.
    std::optional<double> number() const;
    // Only plain decimal digits, as counts and ids are written: not 1.0 or 1e3. Nothing
    // beyond 9007199254740991 either way.
    std::optional<qint64> integer() const;

    // Empty if the value is of another kind. Members are in the order written, and no two
    // have the same name.
    std::vector<JsonValue> items() const;
    std::vector<std::pair<QString, JsonValue>> members() const;

private:
    friend ParsedJson parseJson(QByteArray text);

    // In the order written, a member's name before its value. `next` is the index after
    // everything inside this one.
    struct Node {
        std::uint32_t begin = 0, end = 0, next = 0;
    };
    struct Data {
        QByteArray text;
        std::vector<Node> nodes;
    };
    class Parser;

    JsonValue(std::shared_ptr<const Data> data, std::uint32_t node)
        : m_data(std::move(data)), m_node(node) {}

    std::shared_ptr<const Data> m_data;
    std::uint32_t m_node = 0;
};

struct JsonError {
    QString code; // invalid_json or limit
    QString message;
    qint64 offset = 0; // of the byte at fault
    // For "limit".
    std::optional<qint64> measured = std::nullopt;
    std::optional<qint64> allowed = std::nullopt;
};

struct ParsedJson {
    std::optional<JsonError> error;
    JsonValue root;
};

// Refused with invalid_json: anything RFC 8259 does not allow, a byte order mark, text that
// is not UTF-8, unpaired surrogates and duplicate names. With limit: more than 64 levels,
// 16 MiB in one string or 64 bytes in one number. The caller limits the whole text.
ParsedJson parseJson(QByteArray text);

// For messages and calls, which go on as Qt's objects.
// The first number in the value that a double cannot hold as it is meant, or nothing.
std::optional<JsonValue> unusableNumber(const JsonValue& value);
// Of an object, or empty.
QJsonObject toQt(const JsonValue& object);

// Writes compact JSON in the one spelling the format allows. The calls must follow the
// structure: name() before each value in an object, and as many ends as beginnings.
class JsonWriter {
public:
    JsonWriter& beginObject() { return open('{'); }
    JsonWriter& endObject() { return close('}'); }
    JsonWriter& beginArray() { return open('['); }
    JsonWriter& endArray() { return close(']'); }
    JsonWriter& name(QStringView name);
    JsonWriter& string(QStringView value);
    JsonWriter& number(double value);
    JsonWriter& integer(qint64 value);
    JsonWriter& boolean(bool value);
    // A value kept from a file, as JsonValue::text() gave it.
    JsonWriter& kept(QByteArrayView text);

    // Without a final LF. Nothing if a string had an unpaired surrogate or a number was not
    // finite, since the file could not be read again.
    std::optional<QByteArray> take();

private:
    JsonWriter& open(char bracket);
    JsonWriter& close(char bracket);
    void separate();
    void quote(QStringView text);

    QByteArray m_out;
    bool m_first = true; // nothing before it at this level, or a name
    bool m_valid = true;
};

// The order of unknown members and entries: that of their UTF-8 bytes. Comparing QStrings
// differs from it above U+FFFF.
bool utf8Less(QStringView a, QStringView b);

} // namespace hobel::strictjson
