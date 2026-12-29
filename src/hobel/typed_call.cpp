// SPDX-License-Identifier: EUPL-1.2
#include "hobel/typed_call.h"

#include "doc/system_path.h"
#include "json/json.h"

#include <QDir>
#include <QJsonArray>

#include <algorithm>
#include <utility>

namespace hobel::cli {
namespace {

using doc::Command;
using doc::Error;
using doc::Field;
using doc::Result;
using doc::ValueType;

constexpr const char* kSteps = "steps";

// Commands that can be typed in one word.
struct Short {
    const char* word;
    const char* command;
    const char* second; // the argument that a second word without an option is, or null
};
constexpr Short kShort[]{{"batch", "project.batch", nullptr},
                         {"import", "project.import", "file"},
                         {"export", "project.export", "file"},
                         {"check", "project.check", nullptr},
                         {"render", "view.render", "file"}};

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

QString spaced(QString name) {
    return name.replace(u'.', u' ');
}

QString helpHint(const Command& command) {
    return text("See hobel %1 --help.").arg(spaced(command.name));
}

QString commandList(const doc::Registry& commands, const QString& group) {
    QString list;
    for (const Command* command : commands.all())
        if (group.isEmpty() || command->name.section(u'.', 0, 0) == group)
            list +=
                text("  %1 %2\n").arg(spaced(command->name).leftJustified(26), command->summary);
    return list;
}

QString overview(const doc::Registry& commands) {
    return text("Usage: hobel <group> <action> <project.hbl> [options]\n"
                "       hobel batch <project.hbl> [options] < steps.jsonl\n"
                "       hobel import <project.hbl> <file> --sheet <id> [options]\n"
                "       hobel export <project.hbl> <file> --sheet <id> [options]\n"
                "       hobel check <project.hbl> [options]\n"
                "       hobel render <project.hbl> <file.png> --sheet <id> [options]\n"
#ifdef HOBEL_MCP
                "       hobel mcp --root <directory>\n"
#endif
                "       hobel unsaved\n"
                "       hobel <group> <action> --help\n"
                "       hobel reference\n"
                "       hobel --version\n"
                "\n"
                "A project that is open in another program is changed there and not saved.\n"
                "Otherwise the file is opened, changed and saved.\n"
                "hobel unsaved lists the projects with changes from before a crash.\n"
                "\n"
                "Commands:\n") +
           commandList(commands, {}) +
           text("\n"
                "Options of every command:\n"
                "  --json    Print the result as one line of JSON, and errors too.\n"
                "  --help    Explain the command.\n"
                "\n"
                "Exit codes:\n"
                "  0  Done.\n"
                "  1  Refused: by the document, the file or a program that has it open.\n"
                "  2  The command line is wrong. Nothing was opened.\n"
                "  3  A converter that the command needs is missing.\n"
                "  4  Internal error, or the project's process did not answer.\n");
}

bool isInformation(const QString& word) {
    return word == u"--help" || word == u"-h" || word == u"help";
}

Error badLine(const QString& problem) {
    return {text("invalid_format"),
            problem,
            text("Each line is one step: {\"name\":\"layer.rename\",\"args\":{\"id\":\"l1\","
                 "\"name\":\"Oak\"}}"),
            {}};
}

struct Steps {
    QJsonArray calls;
    std::vector<int> lines;
};

std::variant<Steps, TypedError> readSteps(const QByteArray& input) {
    Steps steps;
    int number = 0;
    for (const QByteArray& line : input.split('\n')) {
        ++number;
        const QByteArray content = line.trimmed();
        if (content.isEmpty())
            continue;
        const strictjson::ParsedJson parsed = strictjson::parseJson(content);
        if (parsed.error)
            return TypedError{badLine(text("This is not JSON: %1").arg(parsed.error->message)),
                              number};
        if (parsed.root.kind() != strictjson::JsonValue::Kind::Object)
            return TypedError{badLine(text("A step is a JSON object.")), number};
        if (strictjson::unusableNumber(parsed.root))
            return TypedError{badLine(text("A number is too large or too small.")), number};
        steps.calls.append(strictjson::toQt(parsed.root));
        steps.lines.push_back(number);
    }
    return steps;
}

bool isFile(const Field& field) {
    return field.type == ValueType::InputFile || field.type == ValueType::OutputFile;
}

// The host has another working directory. Leaves everything of a wrong type for check(). `isLost`
// if there is no way to say where a file is looked for.
QJsonObject withAbsolutePaths(const doc::Registry& commands, const Command& command,
                              QJsonObject args, bool& isLost);

QJsonValue withAbsolutePaths(const doc::Registry& commands, const Field& field,
                             const QJsonValue& value, bool& isLost) {
    if (value.isArray()) {
        QJsonArray items;
        for (const QJsonValue& item : value.toArray())
            items.append(withAbsolutePaths(commands, field, item, isLost));
        return items;
    }
    if (isFile(field)) {
        const QString path = value.toString();
        if (path.isEmpty())
            return value;
        const auto folder = doc::currentFolder();
        if (!folder && QDir::isRelativePath(path)) {
            isLost = true;
            return value;
        }
        return QDir(folder.value_or(QString())).absoluteFilePath(path);
    }
    QJsonObject call = value.toObject();
    const Command* const step = commands.find(call.value(u"name").toString());
    if (!step || !call.value(u"args").isObject())
        return value;
    call.insert(text("args"),
                withAbsolutePaths(commands, *step, call.value(u"args").toObject(), isLost));
    return call;
}

QJsonObject withAbsolutePaths(const doc::Registry& commands, const Command& command,
                              QJsonObject args, bool& isLost) {
    for (const Field& field : command.arguments)
        if ((isFile(field) || field.type == ValueType::Call) && args.contains(field.name))
            args.insert(field.name,
                        withAbsolutePaths(commands, field, args.value(field.name), isLost));
    return args;
}

class Reader {
public:
    Reader(const doc::Registry& commands, const Command& command, const char* second)
        : m_commands(commands), m_command(command), m_fields(command.allArguments()),
          m_second(second) {}

    bool wantsHelp() const { return m_wantsHelp; }

    std::optional<Error> read(const QStringList& words) {
        bool noOptions = false;
        for (qsizetype i = 0; i < words.size(); ++i) {
            const QString& word = words[i];
            if (noOptions || !word.startsWith(u'-') || word == u"-") {
                if (!m_project.isEmpty() && m_second) {
                    if (const auto error = store(field(std::exchange(m_second, nullptr)), word))
                        return error;
                    continue;
                }
                if (!m_project.isEmpty())
                    return wrong("unexpected_argument",
                                 text("\"%1\" is one argument too many.").arg(word),
                                 text("Put a text with spaces in quotes."));
                if (word.isEmpty())
                    return wrong("missing_argument", text("The path of the project is empty."));
                m_project = word;
            } else if (word == u"--") {
                noOptions = true;
            } else if (word == u"--json") {
                // asksForJson() has seen it.
            } else if (isInformation(word)) {
                m_wantsHelp = true;
                return std::nullopt;
            } else if (const auto error = readOption(words, i)) {
                return error;
            }
        }
        return std::nullopt;
    }

    std::variant<TypedCall, TypedError> finish(const Input* input) {
        if (m_project.isEmpty())
            return TypedError{wrong("missing_argument", text("Which project?")), {}};
        TypedCall call;
        call.command = &m_command;
        call.project = m_project;
        if (input) {
            if (m_given.contains(QLatin1String(kSteps)))
                return TypedError{wrong("unexpected_argument",
                                        text("hobel batch reads the steps from its input.")),
                                  {}};
            const auto bytes = (*input)();
            if (!bytes)
                return TypedError{bytes.error(), {}};
            auto steps = readSteps(bytes.value());
            if (auto* error = std::get_if<TypedError>(&steps))
                return std::move(*error);
            m_given.insert(text(kSteps), std::get<Steps>(steps).calls);
            call.lines = std::get<Steps>(steps).lines;
        }
        bool isLost = false;
        m_given = withAbsolutePaths(m_commands, m_command, m_given, isLost);
        if (isLost)
            return TypedError{
                Error{text("invalid_path"),
                      text("The current folder is gone, or its name is not UTF-8."),
                      text("Give the whole path of the file, or the folder another name."),
                      {}},
                {}};
        if (const auto checked = m_commands.check(m_command, m_given); !checked) {
            Error error = checked.error();
            if (error.hint.isEmpty())
                error.hint = helpHint(m_command);
            std::optional<int> line;
            if (error.step && std::size_t(*error.step) < call.lines.size())
                line = call.lines[std::size_t(*error.step)];
            return TypedError{std::move(error), line};
        }
        for (const Field& control : doc::controlFields())
            if (m_command.effect == Command::Effect::Modifies && m_given.contains(control.name))
                call.controls.insert(control.name, m_given.take(control.name));
        call.args = m_given;
        return call;
    }

private:
    Error wrong(const char* code, const QString& message, const QString& hint = {},
                const QString& argument = {}) const {
        return {text(code), message, hint.isEmpty() ? helpHint(m_command) : hint, argument};
    }

    const Field& field(const char* name) const {
        return *std::ranges::find_if(
            m_fields, [&](const Field& each) { return each.name == QLatin1String(name); });
    }

    // Moves `i` to the last word of the option.
    std::optional<Error> readOption(const QStringList& words, qsizetype& i) {
        const QString name = words[i].section(u'=', 0, 0);
        const auto field = std::ranges::find_if(
            m_fields, [&](const Field& each) { return optionFor(each.name) == name; });
        if (field == m_fields.end())
            return wrong("unknown_argument",
                         text("hobel %1 has no option %2.").arg(spaced(m_command.name), name));
        std::optional<QString> value;
        if (words[i].contains(u'='))
            value = words[i].section(u'=', 1);
        const bool hasNext = i + 1 < words.size();
        if (field->type == ValueType::Boolean && !field->list) {
            // Alone it means yes, so the next word may be the project.
            if (!value && hasNext && (words[i + 1] == u"true" || words[i + 1] == u"false"))
                value = words[++i];
            else if (!value)
                value = text("true");
        } else if (!value) {
            if (!hasNext)
                return wrong("missing_argument", text("There is no value after %1.").arg(name), {},
                             field->name);
            value = words[++i];
        }
        return store(*field, *value);
    }

    std::optional<Error> store(const Field& field, const QString& value) {
        const bool isKnown = m_given.contains(field.name);
        if (isKnown && !field.list)
            return wrong("invalid_format", text("%1 is there twice.").arg(optionFor(field.name)),
                         {}, field.name);
        QJsonArray items = m_given.value(field.name).toArray();
        // The only way to write an empty list. An empty text can be an item.
        if (field.list && value.isEmpty() && field.type != ValueType::Text) {
            m_given.insert(field.name, items);
            return std::nullopt;
        }
        const Result<QJsonValue> read = doc::valueFromText(field, value);
        if (!read)
            return read.error();
        items.append(read.value());
        m_given.insert(field.name, field.list ? QJsonValue(items) : read.value());
        return std::nullopt;
    }

    const doc::Registry& m_commands;
    const Command& m_command;
    std::vector<Field> m_fields;
    const char* m_second; // Short::second until that word has come
    QString m_project;
    QJsonObject m_given; // under the names of the registry, controls included
    bool m_wantsHelp = false;
};

} // namespace

QString optionFor(const QString& argument) {
    return text("--") + QString(argument).replace(u'_', u'-');
}

bool asksForJson(const QStringList& words) {
    return words.contains(u"--json");
}

std::variant<TypedCall, Information, TypedError>
readTyped(const doc::Registry& commands, const QStringList& words, const Input& input) {
    const auto wrong = [](const char* code, const QString& message, const QString& hint) {
        return TypedError{{text(code), message, hint, {}}, {}};
    };
    const QString first = words.value(0);
    if (isInformation(first))
        return Information{overview(commands)};
    if (first == u"--version")
        return Information{text("HobelCAM " HOBEL_VERSION "\n")};
    if (first == u"reference")
        return Information{doc::referencePage(commands)};
    if (first.isEmpty() || first.startsWith(u'-'))
        return wrong("missing_argument", text("Which command?"), text("See hobel --help."));

    const auto* const shortForm = std::ranges::find_if(
        kShort, [&](const Short& each) { return first == QLatin1String(each.word); });
    const bool isShort = shortForm != std::end(kShort);
    QString name;
    if (isShort) {
        name = text(shortForm->command);
    } else {
        const QString list = commandList(commands, first);
        const QString action = words.value(1);
        if (action.isEmpty() || action.startsWith(u'-') || isInformation(action)) {
            if (list.isEmpty())
                return wrong("unknown_command", text("There is no command \"%1\".").arg(first),
                             text("See hobel --help."));
            if (isInformation(action))
                return Information{list};
            return wrong("missing_argument", text("Which of these?\n%1").arg(list.chopped(1)),
                         text("See hobel --help."));
        }
        name = first + u'.' + action;
    }
    const auto found = commands.lookUp(name);
    if (!found) {
        Error error = found.error();
        error.message = text("There is no command \"%1\".").arg(spaced(name));
        // Names of commands are the only thing with a point inside a word.
        if (error.hint.startsWith(u"Did you mean "))
            error.hint = spaced(error.hint);
        else
            error.hint = text("See hobel --help.");
        return TypedError{std::move(error), {}};
    }

    Reader reader(commands, *found.value(), isShort ? shortForm->second : nullptr);
    if (auto error = reader.read(words.mid(isShort ? 1 : 2)))
        return TypedError{std::move(*error), {}};
    if (reader.wantsHelp())
        return Information{doc::helpText(*found.value())};
    auto call = reader.finish(first == u"batch" ? &input : nullptr);
    if (auto* error = std::get_if<TypedError>(&call))
        return std::move(*error);
    TypedCall typed = std::get<TypedCall>(std::move(call));
    // A program can use a picture in the result. For a person it would be pages of letters.
    if (name == u"view.render" && !asksForJson(words) && !typed.args.contains(u"file"))
        return TypedError{{text("missing_argument"), text("Which file should have the picture?"),
                           text("Name one that ends with .png."), text("file")},
                          {}};
    return typed;
}

} // namespace hobel::cli
