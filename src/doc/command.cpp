// SPDX-License-Identifier: EUPL-1.2
#include "doc/command.h"

#include "doc/references.h"

#include "geom/number.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace hobel::doc {

namespace {

// Whole numbers up to here survive the trip through JSON's double.
constexpr double kLargestInteger = 9007199254740991.0;
constexpr qsizetype kMostUnchanged = 1024; // ids in a precondition, by the protocol

bool matches(const QString& text, const char* pattern) {
    const QRegularExpression expression(
        QRegularExpression::anchoredPattern(QString::fromLatin1(pattern)));
    return expression.match(text).hasMatch();
}

QString show(double value) {
    return QString::fromStdString(geom::formatNumber(value));
}

bool isNumeric(ValueType type) {
    return type == ValueType::Integer || type == ValueType::Number || type == ValueType::Size;
}

QString typeName(ValueType type) {
    switch (type) {
    case ValueType::Boolean:
        return QStringLiteral("true or false");
    case ValueType::Integer:
        return QStringLiteral("a whole number");
    case ValueType::Number:
        return QStringLiteral("a number");
    case ValueType::Text:
        return QStringLiteral("text");
    case ValueType::Choice:
        return QStringLiteral("one of the listed words");
    case ValueType::Point:
        return QStringLiteral("a point, two numbers [x, y]");
    case ValueType::Size:
        return QStringLiteral("a size, two numbers [width, height]");
    case ValueType::Colour:
        return QStringLiteral("a colour such as \"#ff8000\"");
    case ValueType::Id:
        return QStringLiteral("an id such as \"v12\"");
    case ValueType::Selector:
        return QStringLiteral("a selector such as \"v12 v13\" or \"layer=Holes closed\"");
    case ValueType::InputFile:
    case ValueType::OutputFile:
        return QStringLiteral("a file path");
    case ValueType::Call:
        return QStringLiteral("a command call {\"name\": \"group.action\", \"args\": {...}}");
    case ValueType::Object:
        return QStringLiteral("a JSON object");
    }
    return {};
}

QString rangeText(const Field& field) {
    QStringList parts;
    if (field.minimum)
        parts << (field.aboveMinimum ? QStringLiteral("above ") : QStringLiteral("at least ")) +
                     show(*field.minimum);
    if (field.maximum)
        parts << QStringLiteral("at most ") + show(*field.maximum);
    return parts.join(QStringLiteral(" and "));
}

bool rangeIsEmpty(const Field& field) {
    // Integers always have a largest value, also when none is declared.
    const std::optional<double> highest =
        field.type == ValueType::Integer
            ? std::optional(std::min(field.maximum.value_or(kLargestInteger), kLargestInteger))
            : field.maximum;
    if (!highest)
        return false;
    double lowest = field.minimum.value_or(*highest);
    if (field.type == ValueType::Size && !field.minimum)
        return *highest <= 0.0;
    if (field.aboveMinimum && field.type == ValueType::Integer)
        lowest += 1.0;
    else if (field.aboveMinimum)
        return lowest >= *highest;
    return lowest > *highest;
}

QString countText(const Field& field) {
    QString text = QStringLiteral("at least %1").arg(field.leastItems);
    if (field.mostItems)
        text += QStringLiteral(" and at most %1").arg(*field.mostItems);
    return text + QStringLiteral(" items");
}

QString unitText(Unit unit) {
    switch (unit) {
    case Unit::None:
        return {};
    case Unit::Millimetres:
        return QStringLiteral("mm");
    case Unit::Degrees:
        return QStringLiteral("degrees");
    }
    return {};
}

qsizetype editDistance(const QString& a, const QString& b) {
    std::vector<qsizetype> row(static_cast<std::size_t>(b.size()) + 1);
    for (std::size_t j = 0; j < row.size(); ++j)
        row[j] = static_cast<qsizetype>(j);
    for (qsizetype i = 1; i <= a.size(); ++i) {
        qsizetype diagonal = row[0];
        row[0] = i;
        for (std::size_t j = 1; j < row.size(); ++j) {
            const qsizetype change =
                diagonal + (a[i - 1] == b[static_cast<qsizetype>(j) - 1] ? 0 : 1);
            diagonal = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, change});
        }
    }
    return row.back();
}

// The known names closest to a mistyped one, best first, at most three.
QStringList similar(const QString& wrong, const QStringList& known) {
    std::vector<std::pair<qsizetype, QString>> found;
    const qsizetype limit = std::max<qsizetype>(2, wrong.size() / 3);
    for (const QString& name : known) {
        const qsizetype away = editDistance(wrong.left(64), name);
        if (away <= limit)
            found.emplace_back(away, name);
    }
    std::sort(found.begin(), found.end());
    QStringList result;
    for (const auto& [away, name] : found) {
        if (result.size() < 3)
            result << name;
    }
    return result;
}

Error wrongType(const Field& field) {
    return {QStringLiteral("wrong_type"),
            QStringLiteral("Argument \"%1\" has the wrong type.").arg(field.name),
            QStringLiteral("Expected %1%2.")
                .arg(field.list ? QStringLiteral("a list, each item ") : QString(),
                     typeName(field.type)),
            field.name};
}

Error badFormat(const Field& field) {
    return {QStringLiteral("invalid_format"),
            QStringLiteral("Argument \"%1\" is not written correctly.").arg(field.name),
            QStringLiteral("Expected %1.").arg(typeName(field.type)), field.name};
}

std::optional<Error> checkNumber(const Field& field, const QJsonValue& value) {
    if (!value.isDouble() || !std::isfinite(value.toDouble()))
        return wrongType(field);
    const double number = value.toDouble();
    if (field.type == ValueType::Integer &&
        (number != std::trunc(number) || std::abs(number) > kLargestInteger))
        return wrongType(field);
    const bool low =
        field.minimum && (field.aboveMinimum ? number <= *field.minimum : number < *field.minimum);
    if (low || (field.maximum && number > *field.maximum))
        return Error{QStringLiteral("out_of_range"),
                     QStringLiteral("Argument \"%1\" is %2, outside its range.")
                         .arg(field.name, show(number)),
                     QStringLiteral("Use a value %1.").arg(rangeText(field)), field.name};
    return std::nullopt;
}

// `inStep`: in the arguments of a batch step, where an id may be a reference to an
// earlier step. Whether it is a good one is for referencesIn().
std::optional<Error> checkOne(const Field& field, const QJsonValue& value, bool inStep) {
    switch (field.type) {
    case ValueType::Boolean:
        return value.isBool() ? std::nullopt : std::optional(wrongType(field));
    case ValueType::Integer:
    case ValueType::Number:
        return checkNumber(field, value);
    case ValueType::Point:
    case ValueType::Size: {
        const QJsonArray parts = value.toArray();
        if (!value.isArray() || parts.size() != 2)
            return wrongType(field);
        Field part = field;
        if (field.type == ValueType::Size && !field.minimum)
            part = field.above(0.0);
        for (const QJsonValue& number : parts) {
            if (auto error = checkNumber(part, number))
                return error;
        }
        return std::nullopt;
    }
    case ValueType::Call: {
        const QJsonObject call = value.toObject();
        const QJsonValue args = call.value(QStringLiteral("args"));
        const bool known = call.size() == (args.isUndefined() ? 1 : 2);
        if (!known || !call.value(QStringLiteral("name")).isString() ||
            !(args.isUndefined() || args.isObject()))
            return wrongType(field);
        return std::nullopt;
    }
    case ValueType::Object:
        return value.isObject() ? std::nullopt : std::optional(wrongType(field));
    case ValueType::Text:
    case ValueType::Choice:
    case ValueType::Colour:
    case ValueType::Id:
    case ValueType::Selector:
    case ValueType::InputFile:
    case ValueType::OutputFile:
        break;
    }
    if (!value.isString())
        return wrongType(field);
    const QString text = value.toString();
    if (inStep && field.type == ValueType::Id && isReference(text))
        return std::nullopt;
    if (field.type == ValueType::Choice && !field.choices.contains(text))
        return Error{
            QStringLiteral("invalid_choice"),
            QStringLiteral("Argument \"%1\" cannot be \"%2\".").arg(field.name, text),
            QStringLiteral("Use one of: %1.").arg(field.choices.join(QStringLiteral(", "))),
            field.name};
    if ((field.type == ValueType::Colour && !matches(text, "#[0-9A-Fa-f]{6}")) ||
        (field.type == ValueType::Id && !matches(text, "[a-z]+[1-9][0-9]*")))
        return badFormat(field);
    const bool mayBeEmpty = field.type == ValueType::Text;
    if (!mayBeEmpty && text.trimmed().isEmpty())
        return badFormat(field);
    return std::nullopt;
}

std::optional<Error> check(const Field& field, const QJsonValue& value, bool inStep = false) {
    if (!field.list)
        return checkOne(field, value, inStep);
    if (!value.isArray())
        return wrongType(field);
    const QJsonArray items = value.toArray();
    // A reference stands for one id or more, so with one a short list can turn out long
    // enough in the run, but a long one not short enough.
    const bool canGrow = inStep && field.type == ValueType::Id &&
                         std::any_of(items.begin(), items.end(), [](const QJsonValue& item) {
                             return isReference(item.toString());
                         });
    if ((items.size() < field.leastItems && !canGrow) ||
        (field.mostItems && items.size() > *field.mostItems))
        return Error{QStringLiteral("out_of_range"),
                     QStringLiteral("Argument \"%1\" has %2 items.")
                         .arg(field.name, QString::number(items.size())),
                     QStringLiteral("Give %1.").arg(countText(field)), field.name};
    for (const QJsonValue& item : items) {
        if (auto error = checkOne(field, item, inStep))
            return error;
    }
    return std::nullopt;
}

Result<Arguments> checkAgainst(const Command& command, const std::vector<Field>& fields,
                               const QJsonObject& given, bool inStep = false) {
    QStringList names;
    for (const Field& field : fields)
        names << field.name;
    // Unknown names first: a mistyped name also makes the real one look missing,
    // and the typo is the more useful thing to hear about.
    for (auto it = given.begin(); it != given.end(); ++it) {
        if (names.contains(it.key()))
            continue;
        const QStringList close = similar(it.key(), names);
        return Error{
            QStringLiteral("unknown_argument"),
            QStringLiteral("%1 has no argument \"%2\".").arg(command.name, it.key()),
            close.isEmpty()
                ? QStringLiteral("Arguments: %1.")
                      .arg(names.isEmpty() ? QStringLiteral("none")
                                           : names.join(QStringLiteral(", ")))
                : QStringLiteral("Did you mean %1?").arg(close.join(QStringLiteral(" or "))),
            it.key()};
    }
    QJsonObject checked;
    for (const Field& field : fields) {
        const QJsonValue value = given.value(field.name);
        if (value.isUndefined()) {
            if (field.required)
                return Error{
                    QStringLiteral("missing_argument"),
                    QStringLiteral("%1 needs the argument \"%2\".").arg(command.name, field.name),
                    QStringLiteral("%1 Expected %2%3.")
                        .arg(field.summary,
                             field.list ? QStringLiteral("a list, each item ") : QString(),
                             typeName(field.type)),
                    field.name};
            if (!field.defaultValue.isUndefined())
                checked[field.name] = field.defaultValue;
            continue;
        }
        if (auto error = check(field, value, inStep))
            return *error;
        checked[field.name] = value;
    }
    return Arguments(checked);
}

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

QString shortType(const Field& field) {
    QString text;
    switch (field.type) {
    case ValueType::Boolean:
        text = QStringLiteral("true|false");
        break;
    case ValueType::Integer:
        text = QStringLiteral("integer");
        break;
    case ValueType::Number:
        text = QStringLiteral("number");
        break;
    case ValueType::Text:
        text = QStringLiteral("text");
        break;
    case ValueType::Choice:
        text = field.choices.join(QLatin1Char('|'));
        break;
    case ValueType::Point:
        text = QStringLiteral("x,y");
        break;
    case ValueType::Size:
        text = QStringLiteral("WxH");
        break;
    case ValueType::Colour:
        text = QStringLiteral("#rrggbb");
        break;
    case ValueType::Id:
        text = QStringLiteral("id");
        break;
    case ValueType::Selector:
        text = QStringLiteral("selector");
        break;
    case ValueType::InputFile:
    case ValueType::OutputFile:
        text = QStringLiteral("file");
        break;
    case ValueType::Call:
        text = QStringLiteral("call");
        break;
    case ValueType::Object:
        text = QStringLiteral("object");
        break;
    }
    return text;
}

// Unit, range, default and whether it can be repeated, for people.
QString notes(const Field& field) {
    QStringList parts;
    if (field.required)
        parts << QStringLiteral("required");
    if (field.unit != Unit::None)
        parts << unitText(field.unit);
    if (field.minimum || field.maximum)
        parts << rangeText(field);
    if (field.list)
        parts << (field.leastItems > 0 || field.mostItems ? countText(field)
                                                          : QStringLiteral("can be repeated"));
    if (!field.defaultValue.isUndefined()) {
        const QJsonValue& value = field.defaultValue;
        QString text;
        if (value.isBool())
            text = value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        else if (value.isDouble())
            text = show(value.toDouble());
        else if (value.isArray() && value.toArray().size() == 2 &&
                 value.toArray().first().isDouble())
            text = show(value.toArray().first().toDouble()) +
                   (field.type == ValueType::Size ? QLatin1Char('x') : QLatin1Char(',')) +
                   show(value.toArray().last().toDouble());
        else
            text = value.toString();
        parts << QStringLiteral("default ") + text;
    }
    return parts.join(QStringLiteral(", "));
}

QString optionName(const Field& field) {
    return QStringLiteral("--") + QString(field.name).replace(QLatin1Char('_'), QLatin1Char('-'));
}

QString commandLine(const Command& command) {
    // Those that need no open project so far, project.open and project.new, name one too.
    return QStringLiteral("hobel %1 <project.hbl>")
        .arg(QString(command.name).replace(QLatin1Char('.'), QLatin1Char(' ')));
}

} // namespace

Field Field::of(ValueType type, const char* name, const char* summary) {
    Field field;
    field.type = type;
    field.name = QString::fromUtf8(name);
    field.summary = QString::fromUtf8(summary);
    return field;
}

Field Field::boolean(const char* name, const char* summary) {
    return of(ValueType::Boolean, name, summary);
}
Field Field::integer(const char* name, const char* summary) {
    return of(ValueType::Integer, name, summary);
}
Field Field::number(const char* name, const char* summary) {
    return of(ValueType::Number, name, summary);
}
Field Field::text(const char* name, const char* summary) {
    return of(ValueType::Text, name, summary);
}
Field Field::choice(const char* name, const char* summary, QStringList choices) {
    Field field = of(ValueType::Choice, name, summary);
    field.choices = std::move(choices);
    return field;
}

Field Field::mm() const {
    Field field = *this;
    field.unit = Unit::Millimetres;
    return field;
}
Field Field::degrees() const {
    Field field = *this;
    field.unit = Unit::Degrees;
    return field;
}
Field Field::from(double lowest) const {
    Field field = *this;
    field.minimum = lowest;
    field.aboveMinimum = false;
    return field;
}
Field Field::above(double limit) const {
    Field field = *this;
    field.minimum = limit;
    field.aboveMinimum = true;
    return field;
}
Field Field::upTo(double highest) const {
    Field field = *this;
    field.maximum = highest;
    return field;
}
Field Field::orElse(const QJsonValue& value) const {
    Field field = *this;
    field.defaultValue = value;
    return field;
}
Field Field::require() const {
    Field field = *this;
    field.required = true;
    return field;
}
Field Field::many() const {
    Field field = *this;
    field.list = true;
    return field;
}
Field Field::many(qsizetype least, qsizetype most) const {
    Field field = many();
    field.leastItems = least;
    field.mostItems = most;
    return field;
}

QJsonValue Arguments::value(const char* name) const {
    return m_values.value(QLatin1StringView(name));
}
bool Arguments::has(const char* name) const {
    return !value(name).isUndefined();
}
bool Arguments::boolean(const char* name) const {
    Q_ASSERT(value(name).isBool());
    return value(name).toBool();
}
qint64 Arguments::integer(const char* name) const {
    Q_ASSERT(value(name).isDouble());
    return value(name).toInteger();
}
double Arguments::number(const char* name) const {
    Q_ASSERT(value(name).isDouble());
    return value(name).toDouble();
}
QString Arguments::text(const char* name) const {
    Q_ASSERT(value(name).isString());
    return value(name).toString();
}
geom::Vec2 Arguments::pair(const char* name) const {
    const QJsonArray parts = value(name).toArray();
    Q_ASSERT(parts.size() == 2);
    return {parts.at(0).toDouble(), parts.at(1).toDouble()};
}
QJsonArray Arguments::list(const char* name) const {
    Q_ASSERT(value(name).isArray());
    return value(name).toArray();
}

const std::vector<Field>& controlFields() {
    static const std::vector<Field> fields{
        Field::boolean("dry_run", "Report what would change without changing it.").orElse(false),
        Field::integer("if_revision",
                       "Refuse the command if the document is no longer at this revision.")
            .from(0),
        Field::integer("unchanged_since",
                       "Refuse the command if another client changed what the other unchanged_ "
                       "arguments name after this revision. Needs at least one of them.")
            .from(0),
        Field::of(ValueType::Id, "unchanged_ids", "Objects, or layers for their properties.")
            .many(1, kMostUnchanged),
        Field::of(ValueType::Id, "unchanged_contents", "Layers, for all objects on them.")
            .many(1, kMostUnchanged),
        Field::integer("unchanged_selection",
                       "A generation of the GUI selection, for all objects in it.")
            .from(0)};
    return fields;
}

std::vector<Field> Command::allArguments() const {
    std::vector<Field> all = arguments;
    if (effect == Effect::Modifies)
        all.insert(all.end(), controlFields().begin(), controlFields().end());
    return all;
}

QStringList shortenedLists(const QStringList& results) {
    QStringList lists;
    if (!results.contains(u"total"))
        for (const char* const list : {"ids", "vanished", "gone", "layers"})
            if (results.contains(QLatin1String(list)))
                lists << QLatin1String(list);
    return lists;
}

QString totalOf(const QString& list) {
    return list + QStringLiteral("_total");
}

std::vector<Field> Command::allResults() const {
    std::vector<Field> all = results;
    if (effect == Effect::Modifies) {
        QStringList names;
        for (const Field& field : results)
            names << field.name;
        for (const QString& list : shortenedLists(names))
            all.push_back(Field::integer(totalOf(list).toLatin1().constData(),
                                         "Real length of that list if it is not complete."));
        all.push_back(Field::integer("revision", "Revision of the document afterwards.").require());
        all.push_back(Field::of(ValueType::Id, "created", "Ids of new items.").many().require());
        all.push_back(
            Field::of(ValueType::Id, "changed", "Ids of changed items.").many().require());
        all.push_back(
            Field::of(ValueType::Id, "deleted", "Ids of deleted items.").many().require());
        all.push_back(Field::boolean("truncated", "True if the three lists are not complete."));
        all.push_back(Field::of(ValueType::Object, "counts",
                                "Real length of the three lists if they are not complete."));
    }
    return all;
}

QStringList declarationProblems(const Command& command) {
    QStringList problems;
    if (!matches(command.name, "[a-z]+(-[a-z]+)*\\.[a-z]+(-[a-z]+)*"))
        problems << QStringLiteral("the name must look like \"group.action\"");
    if (command.summary.trimmed().isEmpty())
        problems << QStringLiteral("the summary is missing");
    if (!command.run)
        problems << QStringLiteral("the handler is missing");

    const auto checkFields = [&problems](const std::vector<Field>& fields, bool isArgument) {
        QStringList names;
        for (const Field& field : fields) {
            const auto problem = [&](const QString& text) {
                problems << QStringLiteral("\"%1\": %2").arg(field.name, text);
            };
            if (!matches(field.name, "[a-z][a-z0-9]*(_[a-z0-9]+)*"))
                problem(QStringLiteral("names are lower case with underscores"));
            // The clients use these to say which project a command is for.
            if (isArgument &&
                (field.name == QStringLiteral("project") || field.name == QStringLiteral("json") ||
                 field.name == QStringLiteral("help")))
                problem(QStringLiteral("this name is reserved"));
            if (names.contains(field.name))
                problem(QStringLiteral("declared twice, or a name every command has"));
            names << field.name;
            if (field.summary.trimmed().isEmpty())
                problem(QStringLiteral("the summary is missing"));
            if ((field.type == ValueType::Choice) == field.choices.isEmpty())
                problem(QStringLiteral("choices belong to Choice, which needs some"));
            if ((field.minimum || field.maximum) && !isNumeric(field.type))
                problem(QStringLiteral("only numbers can have a range"));
            const auto bad = [&field](const std::optional<double>& bound) {
                return bound && (!std::isfinite(*bound) || (field.type == ValueType::Integer &&
                                                            (*bound != std::trunc(*bound) ||
                                                             std::abs(*bound) > kLargestInteger)));
            };
            if (bad(field.minimum) || bad(field.maximum))
                problem(QStringLiteral("a range needs finite limits, whole ones for integers"));
            else if (rangeIsEmpty(field))
                problem(QStringLiteral("the range is empty"));
            if (field.type == ValueType::Size && field.minimum &&
                (*field.minimum < 0.0 || (*field.minimum == 0.0 && !field.aboveMinimum)))
                problem(QStringLiteral("a size must stay above zero"));
            if (field.leastItems < 0 || (field.mostItems && *field.mostItems < field.leastItems) ||
                (!field.list && (field.leastItems > 0 || field.mostItems)))
                problem(QStringLiteral("the number of items makes no sense"));
            if (field.type == ValueType::Call && (!isArgument || !field.defaultValue.isUndefined()))
                problem(QStringLiteral("Call is for arguments, without a default"));
            if (isArgument && field.type == ValueType::Object)
                problem(QStringLiteral("Object is for results only"));
            if (!field.defaultValue.isUndefined()) {
                if (field.required)
                    problem(QStringLiteral("a required argument cannot have a default"));
                else if (check(field, field.defaultValue))
                    problem(QStringLiteral("the default is not a valid value"));
            }
        }
    };
    checkFields(command.allArguments(), true);
    // Clients and hosts handle these themselves, also for commands that only read.
    // For the others they are among allArguments(), which finds the clash.
    for (const Field& field : command.arguments) {
        if (command.effect == Command::Effect::Reads &&
            std::ranges::any_of(controlFields(),
                                [&](const Field& control) { return control.name == field.name; }))
            problems << QStringLiteral("\"%1\": this name is reserved").arg(field.name);
    }
    checkFields(command.allResults(), false);
    return problems;
}

Result<bool> Registry::add(Command command) {
    const QStringList problems = declarationProblems(command);
    if (!problems.isEmpty())
        return Error{QStringLiteral("bad_declaration"),
                     QStringLiteral("Command \"%1\": %2")
                         .arg(command.name, problems.join(QStringLiteral("; "))),
                     {},
                     {}};
    if (find(command.name))
        return Error{QStringLiteral("bad_declaration"),
                     QStringLiteral("Command \"%1\" is already registered").arg(command.name),
                     {},
                     {}};
    const QString name = command.name;
    m_commands.emplace(name, std::move(command));
    return true;
}

const Command* Registry::find(const QString& name) const {
    const auto it = m_commands.find(name);
    return it == m_commands.end() ? nullptr : &it->second;
}

Result<const Command*> Registry::lookUp(const QString& name) const {
    if (const Command* command = find(name))
        return command;
    QStringList names;
    for (const auto& [known, command] : m_commands)
        names << known;
    const QStringList close = similar(name, names);
    return Error{QStringLiteral("unknown_command"),
                 QStringLiteral("There is no command \"%1\".").arg(name),
                 close.isEmpty()
                     ? QStringLiteral("List the commands to see what is available.")
                     : QStringLiteral("Did you mean %1?").arg(close.join(QStringLiteral(" or "))),
                 {}};
}

bool canBeStep(const Command& command) {
    return command.allowedInBatch && command.scope == Command::Scope::Project &&
           std::none_of(command.arguments.begin(), command.arguments.end(), [](const Field& field) {
               return field.type == ValueType::Call || field.type == ValueType::OutputFile;
           });
}

Result<Arguments> Registry::check(const Command& command, const QJsonObject& given) const {
    auto checked = checkArguments(command, given);
    if (!checked)
        return checked;
    QJsonObject values = checked.value().json();
    for (const Field& field : command.arguments) {
        if (field.type != ValueType::Call || !values.contains(field.name))
            continue;
        QJsonArray calls =
            field.list ? values[field.name].toArray() : QJsonArray{values[field.name]};
        std::vector<const Command*> earlier;
        for (qsizetype i = 0; i < calls.size(); ++i) {
            const auto fail = [i](Error error) {
                error.step = static_cast<int>(i);
                return error;
            };
            const QJsonObject call = calls[i].toObject();
            const QString name = call.value(QStringLiteral("name")).toString();
            const auto step = lookUp(name);
            if (!step)
                return fail(step.error());
            if (!canBeStep(*step.value()))
                return fail({QStringLiteral("not_in_batch"),
                             QStringLiteral("%1 cannot be a step of a batch.").arg(name),
                             QStringLiteral("Run it on its own, before or after the batch."),
                             field.name});
            // Without controlFields(), which belong to the batch as a whole.
            const auto arguments =
                checkAgainst(*step.value(), step.value()->arguments,
                             call.value(QStringLiteral("args")).toObject(), true);
            if (!arguments)
                return fail(arguments.error());
            const auto references = referencesIn(*step.value(), arguments.value().json(), earlier);
            if (!references)
                return fail(references.error());
            earlier.push_back(step.value());
            calls[i] = QJsonObject{{QStringLiteral("name"), name},
                                   {QStringLiteral("args"), arguments.value().json()}};
        }
        values[field.name] = field.list ? QJsonValue(calls) : calls[0];
    }
    return Arguments(values);
}

std::vector<FileUse> Registry::files(const Command& command, const Arguments& checked) const {
    std::vector<FileUse> found;
    for (const Field& field : command.arguments) {
        const QJsonValue value = checked.json().value(field.name);
        if (value.isUndefined())
            continue;
        const QJsonArray items = field.list ? value.toArray() : QJsonArray{value};
        for (qsizetype i = 0; i < items.size(); ++i) {
            if (field.type == ValueType::InputFile || field.type == ValueType::OutputFile) {
                found.push_back(
                    {items[i].toString(), field.type == ValueType::OutputFile, std::nullopt});
            } else if (field.type == ValueType::Call) {
                const QJsonObject call = items[i].toObject();
                const Command* step = find(call.value(QStringLiteral("name")).toString());
                Q_ASSERT(step);
                const Arguments arguments(call.value(QStringLiteral("args")).toObject());
                for (FileUse use : files(*step, arguments)) {
                    use.step = static_cast<int>(i);
                    found.push_back(std::move(use));
                }
            }
        }
    }
    return found;
}

std::vector<const Command*> Registry::all() const {
    std::vector<const Command*> result;
    for (const auto& [name, command] : m_commands)
        result.push_back(&command);
    return result;
}

Result<Arguments> checkArguments(const Command& command, const QJsonObject& given) {
    return checkAgainst(command, command.allArguments(), given);
}

Result<QJsonValue> valueFromText(const Field& field, const QString& text) {
    const auto number = [](const QString& part) { return geom::parseNumber(part.toStdString()); };
    switch (field.type) {
    case ValueType::Boolean:
        if (text == QStringLiteral("true"))
            return QJsonValue(true);
        if (text == QStringLiteral("false"))
            return QJsonValue(false);
        return badFormat(field);
    case ValueType::Integer:
    case ValueType::Number:
        if (const auto value = number(text))
            return QJsonValue(*value);
        return badFormat(field);
    case ValueType::Point:
    case ValueType::Size: {
        const QStringList parts =
            text.split(field.type == ValueType::Size ? QLatin1Char('x') : QLatin1Char(','));
        if (parts.size() == 2) {
            const auto first = number(parts[0]);
            const auto second = number(parts[1]);
            if (first && second)
                return QJsonValue(QJsonArray{*first, *second});
        }
        Error error = badFormat(field);
        error.hint = field.type == ValueType::Size
                         ? QStringLiteral("Write it as 2500x1250.")
                         : QStringLiteral("Write it as 10.5,20 with a decimal point.");
        return error;
    }
    case ValueType::Call: {
        const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
        if (document.isObject())
            return QJsonValue(document.object());
        return badFormat(field);
    }
    case ValueType::Text:
    case ValueType::Choice:
    case ValueType::Colour:
    case ValueType::Id:
    case ValueType::Selector:
    case ValueType::InputFile:
    case ValueType::OutputFile:
    case ValueType::Object:
        break;
    }
    return QJsonValue(text);
}

QJsonObject argumentSchema(const Command& command) {
    return schemaFor(command.allArguments(), true);
}

QJsonObject resultSchema(const Command& command) {
    return schemaFor(command.allResults(), false);
}

QString helpText(const Command& command) {
    QString text = command.summary + QStringLiteral("\n\nUsage: ") + commandLine(command) +
                   QStringLiteral(" [options]\n");
    if (!command.details.isEmpty())
        text += QLatin1Char('\n') + command.details + QLatin1Char('\n');
    const std::vector<Field> fields = command.allArguments();
    if (fields.empty())
        return text;
    text += QStringLiteral("\nOptions:\n");
    for (const Field& field : fields) {
        text += QStringLiteral("  %1 <%2>\n      %3")
                    .arg(optionName(field), shortType(field), field.summary);
        const QString extra = notes(field);
        text += extra.isEmpty() ? QStringLiteral("\n") : QStringLiteral(" (%1)\n").arg(extra);
    }
    return text;
}

QString referenceEntry(const Command& command) {
    QString text = QStringLiteral("### %1\n\n%2\n\n```\n%3\n```\n")
                       .arg(command.name, command.summary, commandLine(command));
    if (!command.details.isEmpty())
        text += QLatin1Char('\n') + command.details + QLatin1Char('\n');
    const auto table = [](const QString& title, const std::vector<Field>& fields) {
        if (fields.empty())
            return QString();
        QString rows = QStringLiteral("\n| %1 | Type | Notes | |\n|---|---|---|---|\n").arg(title);
        for (const Field& field : fields) {
            const auto cell = [](QString content) {
                return content.replace(QLatin1Char('|'), QStringLiteral("\\|"));
            };
            rows += QStringLiteral("| `%1` | %2 | %3 | %4 |\n")
                        .arg(field.name, cell(shortType(field)), cell(notes(field)),
                             cell(field.summary));
        }
        return rows;
    };
    // The common arguments and results are explained once at the top of the page.
    return text + table(QStringLiteral("Argument"), command.arguments) +
           table(QStringLiteral("Result"), command.results) +
           (command.effect == Command::Effect::Modifies
                ? QStringLiteral("\nChanges the document. One undo step.\n")
                : QString());
}

QString referencePage(const Registry& registry) {
    QString page = QStringLiteral(
        "# Command reference\n\n"
        "Generated from the command registry. Do not edit.\n\n"
        "Names are those of the protocol and MCP. On the command line, `corner_radius` becomes "
        "`--corner-radius`.\n\n"
        "Every command that changes the document returns `revision`, `created`, `changed` and "
        "`deleted`, and also takes these arguments. In a batch they go with the whole batch. "
        "Lists of ids that are too long for one answer are cut short, and `ids_total` says how "
        "many there are, `vanished_total` and `gone_total` for those lists. `result.ids` gives "
        "all that were created, changed and deleted. An object that stayed as it was is in none of "
        "those, and the rest of `vanished` cannot be asked for.\n\n"
        "| Argument | Meaning |\n| --- | --- |\n");
    for (const Field& control : controlFields())
        page += QStringLiteral("| `%1` | %2 |\n").arg(control.name, control.summary);
    QString group;
    for (const Command* command : registry.all()) {
        const QString current = command->name.section(QLatin1Char('.'), 0, 0);
        if (current != group) {
            group = current;
            page += QStringLiteral("\n## %1\n").arg(group);
        }
        page += QLatin1Char('\n') + referenceEntry(*command);
    }
    return page;
}

} // namespace hobel::doc
