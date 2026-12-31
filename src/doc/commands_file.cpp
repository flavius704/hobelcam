// SPDX-License-Identifier: EUPL-1.2
// The commands that open, save and close a project. Only declared here: the host runs them
// itself (docs/protocol.md, "Saving"), since a document knows nothing of files and clients.
#include "doc/commands.h"
#include "doc/commands_common.h"

namespace hobel::doc {

using namespace detail;

namespace {

constexpr Size kNewSheet{2500.0, 1250.0};

Command declareForHost(const char* name, const char* summary, Command::Scope scope,
                       std::vector<Field> arguments, std::vector<Field> results,
                       const char* details) {
    Command command =
        declare(name, summary, Command::Effect::Reads, std::move(arguments), std::move(results),
                [](CommandContext&, const Arguments&) -> Result<QJsonObject> {
                    return refusal("not_allowed", QStringLiteral("Only a host can do this."));
                });
    command.details = QString::fromUtf8(details);
    command.scope = scope;
    command.allowedInBatch = false;
    return command;
}

Field overwrite() {
    return Field::boolean("overwrite", "Replace a file that another program changed or made. "
                                       "Only if the person asked for it.")
        .orElse(false);
}

Field savedTo() {
    return Field::text("path", "The file that was written.").require();
}

Field aboutSaving() {
    return Field::of(ValueType::Object, "notes",
                     "What the person should know about the saved file: code and message. With "
                     "rights_not_kept the system did not let it keep all the access rights of the "
                     "file that it replaced. Absent if there is nothing.")
        .many();
}

} // namespace

Project newProject(QString name, Size size) {
    Layer layer;
    layer.id = QStringLiteral("l1");
    layer.name = QStringLiteral("Layer 1");
    layer.colour = kDefaultLayerColour;
    Sheet sheet;
    sheet.id = QStringLiteral("s1");
    sheet.name = QStringLiteral("Sheet 1");
    sheet.size = size;
    sheet.activeLayer = layer.id;
    sheet.layers.push_back(std::make_shared<const Layer>(std::move(layer)));

    Project project;
    project.name = std::move(name);
    project.defaultSize = size;
    project.next = {2, 2, 1};
    project.sheets.push_back(std::make_shared<const Sheet>(std::move(sheet)));
    return project;
}

Size newProjectSize(const Arguments& arguments) {
    return sizeArgument(arguments, "size");
}

std::vector<Command> detail::fileCommands() {
    constexpr auto kProgram = Command::Scope::Program;
    constexpr auto kProject = Command::Scope::Project;
    Field notes =
        Field::of(ValueType::Object, "notes",
                  "What the person should know about the file: code, message, entry, the first "
                  "objects it is about, their total, and whether it was repaired.")
            .many()
            .require();
    std::vector<Command> all;
    all.push_back(declareForHost(
        "project.open", "Open the project file.", kProgram, {},
        {notes, Field::text("read_only",
                            "Why this project cannot be saved or changed. Absent if it can.")},
        ""));
    all.push_back(declareForHost(
        "project.new", "Start a project with one sheet and one layer.", kProgram,
        {sizeField("size", "Width and height of the sheet, and of sheets added later.")
             .orElse(sizeJson(kNewSheet))},
        {}, "The file is written by the first project.save."));
    all.push_back(declareForHost(
        "project.recover", "Open a project with the changes that a crash left unsaved.", kProgram,
        {},
        {Field::text("interrupted",
                     "The command that was running when the program ended. It changed nothing."),
         Field::of(ValueType::Object, "notes",
                   "What the person should know: code and message. With save_unconfirmed the "
                   "program ended during a project.save-as to path, and the project stays where "
                   "it was.")
             .many()},
        "With its undo history. The file is not touched before project.save, which the "
        "command line does at once. Needed if "
        "project.open is refused with recovery_required. To give the changes up, close the "
        "project with discard. Refused with not_found if there is nothing to recover, where "
        "data.moved_to names the file if a project.save-as had just moved it there and "
        "data.also_moved_to lists older ones of which the same is true, and with "
        "damaged if what is there cannot be read. After that project.open works again."));
    all.push_back(declareForHost(
        "project.save", "Save the project to its file.", kProject,
        {overwrite(), Field::of(ValueType::OutputFile, "path",
                                "The path the project is believed to have. It is never renamed: "
                                "with another path nothing is saved.")},
        {savedTo(), aboutSaving()},
        "Refused with file_changed if another program changed or removed the file since it was "
        "opened or saved, with already_exists if the first save finds a file there, with "
        "path_changed if the project has another path, and with no_path if it has none yet: "
        "then use project.save-as."));
    all.push_back(declareForHost(
        "project.save-as", "Save the project to another file and go on with that one.", kProject,
        {Field::of(ValueType::OutputFile, "path", "The new file, as an absolute path.").require(),
         overwrite()},
        {savedTo(), aboutSaving()},
        "The old file stays as it was last saved. Refused with already_exists if there is a "
        "file, and with busy if another program has that project open."));
    all.push_back(declareForHost(
        "project.close", "Close the project for everybody.", kProject,
        {Field::boolean("save", "Save first.").orElse(false),
         Field::boolean("discard", "Lose unsaved changes.").orElse(false),
         Field::integer("disconnect", "Numbers of other clients that may be disconnected.")
             .from(1)
             .many()
             .orElse(QJsonArray()),
         Field::of(ValueType::OutputFile, "path",
                   "With save: the path the project is believed to have, as for project.save.")},
        {aboutSaving()},
        "Only for the client that owns the session. Refused with clients_attached or "
        "unsaved_changes unless the arguments allow for them. Both list the other clients and "
        "what they are doing. Commands that are running or waiting are cancelled."));
    return all;
}

} // namespace hobel::doc
