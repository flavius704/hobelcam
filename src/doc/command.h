// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/result.h"
#include "geom/vec2.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

#include <functional>
#include <map>
#include <optional>
#include <vector>

// The single description of every command. Argument checking, the CLI, the MCP
// tools and docs/commands.md are all made from it (HANDOFF section 3).

namespace hobel::doc {

enum class ValueType {
    Boolean,
    Integer,
    Number,
    Text,
    Choice,     // one of Field::choices
    Point,      // JSON [x, y], text "x,y"
    Size,       // JSON [width, height], text "WxH", both above zero
    Colour,     // "#rrggbb"
    Id,         // "v12": letters and a number
    Selector,   // which objects, see HANDOFF section 8
    InputFile,  // a path the command reads. MCP limits it to its root folders
    OutputFile, // a path the command writes. Same limit
    Call,       // one command call {"name", "args"}, a step of project.batch
    Object      // free-form JSON, for results only
};

enum class Unit { None, Millimetres, Degrees };

// A named value: an argument of a command or a part of its result.
struct Field {
    QString name; // lower case with underscores. The CLI turns "_" into "-"
    ValueType type = ValueType::Text;
    QString summary; // one sentence
    Unit unit = Unit::None;
    bool list = false; // a JSON array of this type
    qsizetype leastItems = 0;
    std::optional<qsizetype> mostItems;
    bool required = false;
    // Used when the argument is left out. Undefined means there is none, and
    // the command sees that the argument is absent.
    QJsonValue defaultValue = QJsonValue::Undefined;
    // For Integer and Number, and for each part of a Size.
    std::optional<double> minimum;
    std::optional<double> maximum;
    bool aboveMinimum = false; // the minimum itself is not allowed
    QStringList choices;

    // For declarations that read like a sentence:
    //   Field::number("radius", "Cutter radius.").mm().above(0).require()
    static Field boolean(const char* name, const char* summary);
    static Field integer(const char* name, const char* summary);
    static Field number(const char* name, const char* summary);
    static Field text(const char* name, const char* summary);
    static Field choice(const char* name, const char* summary, QStringList choices);
    static Field of(ValueType type, const char* name, const char* summary);

    Field mm() const;
    Field degrees() const;
    Field from(double lowest) const;
    Field above(double limit) const;
    Field upTo(double highest) const;
    Field orElse(const QJsonValue& value) const;
    Field require() const;
    Field many() const;
    Field many(qsizetype least, qsizetype most) const;
};

// Arguments that passed checkArguments(), with defaults filled in. Asking for a
// value of the wrong type is a programming error.
class Arguments {
public:
    explicit Arguments(QJsonObject checked) : m_values(std::move(checked)) {}

    bool has(const char* name) const;
    bool boolean(const char* name) const;
    qint64 integer(const char* name) const;
    double number(const char* name) const;
    QString text(const char* name) const;
    geom::Vec2 pair(const char* name) const; // Point and Size
    QJsonArray list(const char* name) const;
    const QJsonObject& json() const { return m_values; }

private:
    QJsonValue value(const char* name) const;
    QJsonObject m_values;
};

// Gives a command the document it works on. Defined with the document model.
class CommandContext;

using CommandHandler = std::function<Result<QJsonObject>(CommandContext&, const Arguments&)>;

struct Command {
    enum class Scope {
        Program, // needs no open project, for example "project.new"
        Project
    };
    enum class Effect {
        Reads,   // leaves the document alone
        Modifies // makes one undo step. Gets the arguments of controlFields()
    };

    QString name;    // "group.action", words joined with "-", for example "sheet.set-active"
    QString summary; // one sentence
    QString details; // optional, more for the reference page and agents
    std::vector<Field> arguments;
    std::vector<Field> results;
    Scope scope = Scope::Project;
    Effect effect = Effect::Reads;
    // Set to false for commands about the session or the history, such as
    // project.save and project.undo. See canBeStep() for the full rule.
    bool allowedInBatch = true;
    CommandHandler run;

    // The declared arguments and controlFields() for a command that modifies.
    std::vector<Field> allArguments() const;
    // The same for results: a modifying command always reports the revision and
    // the ids it created, changed and deleted. And the totals of shortenedLists().
    std::vector<Field> allResults() const;
};

// The arguments every modifying command has besides its own: dry_run, if_revision and the
// unchanged_ ones (docs/protocol.md, "Preconditions for edits"). They belong to a whole
// call, never to a step of a batch, and no command may declare one of its own.
const std::vector<Field>& controlFields();

// The lists of ids in the result of a modifying command that come cut short if the message would be
// too long, without those of a page, which has its `total`. totalOf() then says how many there are.
QStringList shortenedLists(const QStringList& results);
QString totalOf(const QString& list); // "ids_total"

// Whether project.batch may run this command as a step. A batch is undone as a
// whole, so its steps may not write files, use other projects or nest.
bool canBeStep(const Command& command);

// A path that a call reads or writes, for checking it against allowed folders.
struct FileUse {
    QString path;
    bool writes = false;
    std::optional<int> step; // in a batch
};

class Registry {
public:
    // Refuses a bad declaration (see declarationProblems) or a name already taken.
    Result<bool> add(Command command);
    // Null if there is none.
    const Command* find(const QString& name) const;
    // Like find(), with an "unknown_command" error that suggests similar names.
    Result<const Command*> lookUp(const QString& name) const;
    // Checks a whole call: like checkArguments(), and also the command and the
    // arguments of every step in it. The host and the clients use this one.
    Result<Arguments> check(const Command& command, const QJsonObject& given) const;
    // Every file named in a call that passed check(), those in steps included.
    std::vector<FileUse> files(const Command& command, const Arguments& checked) const;
    // Sorted by name.
    std::vector<const Command*> all() const;

private:
    std::map<QString, Command> m_commands;
};

// What is wrong with a declaration, for example a default outside its own range.
QStringList declarationProblems(const Command& command);

// Checks names, types, ranges and required arguments and fills in defaults.
// Error codes: unknown_argument, missing_argument, wrong_type, out_of_range,
// invalid_choice, invalid_format. Looks only at the form of a Call, see
// Registry::check().
Result<Arguments> checkArguments(const Command& command, const QJsonObject& given);

// Turns one value typed on the command line into JSON, always with a decimal
// point. A list takes one call for each item. Ranges are left to checkArguments().
Result<QJsonValue> valueFromText(const Field& field, const QString& text);

// JSON Schema (draft 2020-12) objects for MCP.
QJsonObject argumentSchema(const Command& command);
QJsonObject resultSchema(const Command& command);

// Text for `hobel <group> <action> --help`.
QString helpText(const Command& command);
// Markdown for docs/commands.md: one entry, and the whole page.
QString referenceEntry(const Command& command);
QString referencePage(const Registry& registry);

} // namespace hobel::doc
