// SPDX-License-Identifier: EUPL-1.2
#include "hobel/mcp_tools.h"

#include <algorithm>
#include <array>
#include <utility>

namespace hobel::mcp {
namespace {

using doc::Command;
using doc::Field;
using doc::ValueType;

constexpr std::array kChangeLists{"created", "changed", "deleted"};

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

enum class Effect { Reads, Changes, Destroys };

struct Row {
    const char* tool;
    const char* title;
    const char* command;
    Effect effect;
    // Instead of what the registry says, where it is different for an agent.
    const char* description = nullptr;
    // Arguments that this server knows better, with spaces between them.
    const char* without = nullptr;
};

constexpr Row kRows[]{
    {"project_open", "Open a project", "project.open", Effect::Reads,
     "Open a project file (.hbl) and get a handle, which the other tools take as \"project\". "
     "If a window has the project open, you work in it there: the person sees every step and can "
     "undo it. The handle is valid until project_close, until the project is closed elsewhere, or "
     "until this server ends. \"notes\" in the result are for the person."},
    {"project_new", "Start a project", "project.new", Effect::Changes,
     "Start a project with one sheet and one layer, and get a handle, which the other tools take "
     "as \"project\". The file is written by the first project_save, and there must not be one "
     "yet. The handle is valid until project_close or until this server ends."},
    {"project_info", "Show sheets and layers", "project.info", Effect::Reads},
    {"project_save", "Save the project", "project.save", Effect::Destroys, nullptr, "path"},
    {"project_close", "Close the project", "project.close", Effect::Destroys,
     "Close the project and give up the handle. If a window or another program owns it, it stays "
     "open there and only the handle ends: \"closed\" in the result is false then. Otherwise it "
     "is refused with unsaved_changes unless save or discard is given, and with clients_attached "
     "if others are connected.",
     "path"},
    {"import_file", "Import SVG, DXF, DWG, PDF, AI, EPS, CDR or WMF", "project.import",
     Effect::Changes},
    {"export_file", "Export SVG or DXF", "project.export", Effect::Destroys},
    {"list_objects", "Describe objects", "query.list", Effect::Reads},
    {"find_objects", "Find ids of objects", "query.find", Effect::Reads},
    {"get_segments", "Read coordinates", "query.segments", Effect::Reads},
    {"measure_objects", "Count and measure", "query.measure", Effect::Reads},
    {"check_drawing", "Look for flaws", "project.check", Effect::Reads},
    {"view_sheet", "Look at a sheet", "view.render", Effect::Reads,
     "Get a picture of a sheet, or of a part of it, to see what you have done. Contours are lines "
     "in the colours of their layers, and hidden layers are left out. Turn on labels for the ids "
     "of the objects, and grid for coordinates in mm. For a closer look, show a smaller part with "
     "around, or with min and max.",
     "file overwrite"},
    {"get_bounds", "Box around objects", "query.bounds", Effect::Reads},
    {"get_selection", "What the person selected", "selection.get", Effect::Reads},
    {"add_layer", "Add a layer", "layer.add", Effect::Changes},
    {"draw_rectangle", "Draw a rectangle", "draw.rectangle", Effect::Changes},
    {"draw_circle", "Draw a circle", "draw.circle", Effect::Changes},
    {"draw_text", "Draw text", "draw.text", Effect::Changes},
    {"move_objects", "Move objects", "transform.move", Effect::Changes},
    {"delete_objects", "Delete objects", "arrange.delete", Effect::Changes},
    {"undo", "Undo the last step", "project.undo", Effect::Changes},
    {"run_batch", "Several commands as one step", "project.batch", Effect::Changes},
};

Field projectField() {
    return Field::text("project", "The handle that project_open or project_new gave.");
}

Field pathField() {
    return Field::text("path", "The project file, ending with .hbl.");
}

Command face(const QString& name, const QString& description, std::vector<Field> arguments) {
    Command command;
    command.name = name;
    command.summary = description;
    command.arguments = std::move(arguments);
    return command;
}

Tool toolFor(const Row& row, const Command& command) {
    std::vector<Field> arguments{command.scope == Command::Scope::Program
                                     ? pathField().require()
                                     : projectField().require()};
    const QStringList without = QString::fromLatin1(row.without).split(u' ');
    for (const Field& field : command.arguments) {
        if (without.contains(field.name))
            continue;
        arguments.push_back(field.name == u"limit" && field.type == ValueType::Integer
                                ? field.orElse(kShortList)
                                : field);
    }
    // The others are for clients that follow what each of many programs does. They are still
    // there with run_command.
    if (command.effect == Command::Effect::Modifies)
        for (const Field& control : doc::controlFields())
            if (control.name == u"dry_run" || control.name == u"if_revision")
                arguments.push_back(control);

    QString description = row.description ? text(row.description) : command.summary;
    if (!row.description && !command.details.isEmpty())
        description += u' ' + command.details;
    Tool tool;
    tool.name = text(row.tool);
    tool.title = text(row.title);
    tool.command = &command;
    tool.face = face(tool.name, description, std::move(arguments));
    tool.onlyReads = row.effect == Effect::Reads;
    tool.destroys = row.effect == Effect::Destroys;
    return tool;
}

QJsonArray firstOf(const QJsonArray& items) {
    QJsonArray first;
    for (qsizetype i = 0; i < std::min<qsizetype>(items.size(), kShortList); ++i)
        first.append(items.at(i));
    return first;
}

// The same for a list of ids in the result of a change or of a step, with how many there are.
void shorten(QJsonObject& result, const QString& list) {
    const QJsonArray ids = result.value(list).toArray();
    if (ids.size() <= kShortList)
        return;
    result.insert(list, firstOf(ids));
    // The host has shortened a very long one itself. A page tells by "total".
    if (const QString total = doc::totalOf(list);
        !result.contains(total) && !result.contains(u"total"))
        result.insert(total, ids.size());
}

// Those that the command of a change declares. What only reads gives pages, and they are as long as
// the agent wants them.
void shortenLists(QJsonObject& result, const Command& command) {
    if (command.effect != Command::Effect::Modifies)
        return;
    for (const Field& field : command.results)
        if (field.type == ValueType::Id && field.list)
            shorten(result, field.name);
}

} // namespace

QJsonObject Tool::description() const {
    return {{text("name"), name},
            {text("title"), title},
            {text("description"), face.summary},
            {text("inputSchema"), doc::argumentSchema(face)},
            {text("annotations"), QJsonObject{{text("readOnlyHint"), onlyReads},
                                              {text("destructiveHint"), destroys},
                                              {text("openWorldHint"), false}}}};
}

Tools::Tools(const doc::Registry& commands) {
    for (const Row& row : kRows)
        if (const Command* command = commands.find(text(row.command)))
            m_tools.push_back(toolFor(row, *command));

    Tool ids;
    ids.name = text("get_changed_ids");
    ids.title = text("Page through changed ids");
    ids.kind = Tool::Kind::ChangedIds;
    ids.onlyReads = true;
    ids.face = face(
        ids.name,
        text("Give all ids that the last change created, changed or deleted, page by page, after "
             "a result with \"truncated\". They are only kept until the next command."),
        {projectField().require(),
         Field::choice("list", "Which of the lists.",
                       {text("created"), text("changed"), text("deleted")})
             .require(),
         Field::integer("offset", "Where the page starts, counted from 0.").from(0).orElse(0),
         Field::integer("limit", "The most ids on the page.")
             .from(1)
             .upTo(1024)
             .orElse(kShortList)});
    m_tools.push_back(std::move(ids));

    Tool describe;
    describe.name = text("describe_commands");
    describe.title = text("Describe all commands");
    describe.kind = Tool::Kind::DescribeCommands;
    describe.onlyReads = true;
    describe.face = face(
        describe.name,
        text("List every command of the program with one sentence on each, or give the full "
             "description of the commands you name. There are many more than there are tools, for "
             "example for curves, layers, sheets, transforms and shapes. Use them with "
             "run_command, or as steps of run_batch."),
        {Field::text("commands", "Names of commands to describe in full, such as "
                                 "\"transform.rotate\". None for the list of all.")
             .many()});
    m_tools.push_back(std::move(describe));

    Tool run;
    run.name = text("run_command");
    run.title = text("Run any command");
    run.kind = Tool::Kind::RunCommand;
    run.destroys = true;
    run.face =
        face(run.name,
             text("Run any command by its name. describe_commands says which there are and what "
                  "arguments they take."),
             {Field::text("command", "Its name, for example \"transform.rotate\".").require(),
              projectField(),
              Field::text("path", "Instead of project, for the commands that open one: the "
                                  "project file."),
              Field::of(ValueType::Object, "args", "The arguments of the command.")});
    m_tools.push_back(std::move(run));
}

const Tool* Tools::find(const QString& name) const {
    const auto found = std::ranges::find(m_tools, name, &Tool::name);
    return found == m_tools.end() ? nullptr : &*found;
}

QString instructions(const QStringList& folders) {
    const QString advice = text(
        "HobelCAM projects (.hbl) hold sheets with layers of vector shapes for CNC cutting. All "
        "lengths are in mm. The origin is the lower left corner of a sheet, and y points up.\n"
        "Start with project_open or project_new, then project_info for the ids of sheets (s1) and "
        "layers (l1), and find_objects for those of objects (v1).\n"
        "Where a tool takes \"objects\", give a selector: ids (\"v1 v2\"), all, selected, or "
        "filters that must all hold: sheet=s1, layer=Cut, layer=\"Cut 1\", kind=circle, open, "
        "closed, width<10, height>=5, size<10, inside=0,0,100,50 (example: \"layer=Cut closed "
        "size<10\"). Everything imported is a path or a group, so kind=circle finds only circles "
        "drawn here.\n"
        "Nothing is written to a file before project_save. Every change is one undo step; "
        "run_batch makes several one.\n"
        "Lists are short. \"total\" says how many there are; offset and limit give the rest.\n"
        "Files can only be in these directories and below them. Relative paths start at the "
        "first:");
    // Not with arg(): a name can have a % in it.
    return advice + u'\n' + folders.join(u'\n');
}

doc::Result<QJsonObject> describeCommands(const doc::Registry& commands, const QJsonArray& names) {
    QJsonArray described;
    if (names.isEmpty()) {
        for (const Command* command : commands.all())
            described.append(
                QJsonObject{{text("name"), command->name}, {text("summary"), command->summary}});
        return QJsonObject{{text("commands"), described}};
    }
    for (const QJsonValue& name : names) {
        const auto found = commands.lookUp(name.toString());
        if (!found)
            return found.error();
        const Command& command = *found.value();
        QJsonArray results;
        for (const Field& field : command.allResults())
            results.append(
                QJsonObject{{text("name"), field.name}, {text("description"), field.summary}});
        QJsonObject one{{text("name"), command.name},
                        {text("summary"), command.summary},
                        {text("changes_document"), command.effect == Command::Effect::Modifies},
                        {text("in_batch"), doc::canBeStep(command)},
                        {text("needs"),
                         command.scope == Command::Scope::Program ? text("path") : text("project")},
                        {text("args"), doc::argumentSchema(command)},
                        {text("results"), results}};
        if (!command.details.isEmpty())
            one.insert(text("details"), command.details);
        described.append(one);
    }
    return QJsonObject{{text("commands"), described}};
}

QJsonObject withShortLists(const doc::Registry& commands, const Command& command,
                           QJsonObject args) {
    for (const Field& field : command.arguments) {
        if (field.name == u"limit" && field.type == ValueType::Integer && !args.contains(u"limit"))
            args.insert(field.name, kShortList);
        const QJsonValue given = args.value(field.name);
        if (field.type != ValueType::Call || !given.isArray())
            continue;
        QJsonArray steps;
        for (const QJsonValue& value : given.toArray()) {
            QJsonObject step = value.toObject();
            const Command* inner = commands.find(step.value(u"name").toString());
            const QJsonValue own = step.value(u"args");
            if (inner && (own.isUndefined() || own.isObject())) {
                step.insert(text("args"), withShortLists(commands, *inner, own.toObject()));
                steps.append(step);
            } else {
                steps.append(value);
            }
        }
        args.insert(field.name, steps);
    }
    return args;
}

QJsonObject commandResult(const doc::Registry& commands, const Command& command,
                          const QJsonObject& args, const QJsonObject& reply) {
    QJsonObject result = reply.value(u"value").toObject();
    if (command.effect != Command::Effect::Modifies)
        return result;
    result.insert(text("revision"), reply.value(u"revision"));
    const QJsonObject given = reply.value(u"counts").toObject();
    QJsonObject counts;
    bool isCut = false;
    for (const char* name : kChangeLists) {
        const QJsonArray ids = reply.value(QLatin1String(name)).toArray();
        counts.insert(text(name), given.value(QLatin1String(name)).toInteger(ids.size()));
        isCut = isCut || counts.value(QLatin1String(name)).toInteger() > kShortList;
        result.insert(text(name), firstOf(ids));
    }
    // Its own ids are among those created.
    shortenLists(result, command);
    if (command.name == u"project.batch") {
        const QJsonArray steps = args.value(u"steps").toArray();
        QJsonArray results = result.value(u"results").toArray();
        for (qsizetype i = 0; i < std::min(steps.size(), results.size()); ++i) {
            const Command* const inner = commands.find(steps[i][u"name"].toString());
            QJsonObject step = results[i].toObject();
            if (!inner || step.isEmpty())
                continue;
            shortenLists(step, *inner);
            results[i] = step;
        }
        result.insert(text("results"), results);
    }
    if (isCut) {
        result.insert(text("truncated"), true);
        result.insert(text("counts"), counts);
    }
    return result;
}

} // namespace hobel::mcp
