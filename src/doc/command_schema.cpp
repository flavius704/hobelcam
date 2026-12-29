// SPDX-License-Identifier: EUPL-1.2
// By itself, so that a program without the MCP server does not get it from the library.
#include "doc/command.h"
#include "doc/command_words.h"

#include <QJsonArray>
#include <QJsonObject>

namespace hobel::doc {

namespace {

using detail::kLargestInteger;
using detail::typeName;
using detail::unitText;

QJsonObject baseSchema(const Field& field) {
    const auto type = [](const char* name) {
        return QJsonObject{{QStringLiteral("type"), QString::fromLatin1(name)}};
    };
    const auto limits = [&field](QJsonObject schema) {
        if (field.minimum)
            schema[field.aboveMinimum ? QStringLiteral("exclusiveMinimum")
                                      : QStringLiteral("minimum")] = *field.minimum;
        else if (field.type == ValueType::Size)
            schema[QStringLiteral("exclusiveMinimum")] = 0;
        if (field.maximum)
            schema[QStringLiteral("maximum")] = *field.maximum;
        return schema;
    };
    QJsonObject schema;
    switch (field.type) {
    case ValueType::Boolean:
        return type("boolean");
    case ValueType::Integer:
        // The range every integer has, see checkNumber(). A declared one is narrower.
        schema = type("integer");
        if (!field.minimum)
            schema[QStringLiteral("minimum")] = -kLargestInteger;
        schema[QStringLiteral("maximum")] = kLargestInteger;
        return limits(schema);
    case ValueType::Number:
        return limits(type("number"));
    case ValueType::Point:
    case ValueType::Size:
        schema = type("array");
        schema[QStringLiteral("items")] = limits(type("number"));
        schema[QStringLiteral("minItems")] = 2;
        schema[QStringLiteral("maxItems")] = 2;
        return schema;
    case ValueType::Choice:
        schema = type("string");
        schema[QStringLiteral("enum")] = QJsonArray::fromStringList(field.choices);
        return schema;
    case ValueType::Colour:
        schema = type("string");
        schema[QStringLiteral("pattern")] = QStringLiteral("^#[0-9A-Fa-f]{6}$");
        return schema;
    case ValueType::Id:
        schema = type("string");
        schema[QStringLiteral("pattern")] = QStringLiteral("^[a-z]+[1-9][0-9]*$");
        return schema;
    case ValueType::Call:
        schema = type("object");
        schema[QStringLiteral("properties")] = QJsonObject{
            {QStringLiteral("name"), type("string")}, {QStringLiteral("args"), type("object")}};
        schema[QStringLiteral("required")] = QJsonArray{QStringLiteral("name")};
        schema[QStringLiteral("additionalProperties")] = false;
        return schema;
    case ValueType::Object:
        return type("object");
    case ValueType::Text:
    case ValueType::Selector:
    case ValueType::InputFile:
    case ValueType::OutputFile:
        break;
    }
    return type("string");
}

QJsonObject schemaFor(const std::vector<Field>& fields, bool closed) {
    QJsonObject properties;
    QJsonArray required;
    for (const Field& field : fields) {
        QJsonObject schema = baseSchema(field);
        if (field.list) {
            schema = {{QStringLiteral("type"), QStringLiteral("array")},
                      {QStringLiteral("items"), schema}};
            if (field.leastItems > 0)
                schema[QStringLiteral("minItems")] = field.leastItems;
            if (field.mostItems)
                schema[QStringLiteral("maxItems")] = *field.mostItems;
        }
        QString description = field.summary;
        if (field.unit != Unit::None)
            description += QStringLiteral(" In %1.").arg(unitText(field.unit));
        if (field.type == ValueType::Point || field.type == ValueType::Size ||
            field.type == ValueType::Selector)
            description += QStringLiteral(" Format: %1.").arg(typeName(field.type));
        schema[QStringLiteral("description")] = description;
        if (!field.defaultValue.isUndefined())
            schema[QStringLiteral("default")] = field.defaultValue;
        properties[field.name] = schema;
        if (field.required)
            required << field.name;
    }
    QJsonObject schema{{QStringLiteral("type"), QStringLiteral("object")},
                       {QStringLiteral("properties"), properties}};
    if (!required.isEmpty())
        schema[QStringLiteral("required")] = required;
    // Results may gain fields later, so only arguments are closed.
    if (closed)
        schema[QStringLiteral("additionalProperties")] = false;
    return schema;
}

} // namespace

QJsonObject argumentSchema(const Command& command) {
    return schemaFor(command.allArguments(), true);
}

QJsonObject resultSchema(const Command& command) {
    return schemaFor(command.allResults(), false);
}

} // namespace hobel::doc
