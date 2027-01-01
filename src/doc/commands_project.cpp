// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/commands_common.h"

namespace hobel::doc {

using namespace detail;

namespace {

constexpr auto kReads = Command::Effect::Reads;
constexpr auto kModifies = Command::Effect::Modifies;

QString authorText(Author author) {
    switch (author) {
    case Author::Gui:
        return QStringLiteral("gui");
    case Author::Cli:
        return QStringLiteral("cli");
    case Author::Mcp:
        return QStringLiteral("mcp");
    }
    return {};
}

QJsonObject layerInfo(const Layer& layer) {
    return {{QStringLiteral("id"), layer.id},
            {QStringLiteral("name"), layer.name},
            {QStringLiteral("colour"), colourText(layer.colour)},
            {QStringLiteral("visible"), layer.visible},
            {QStringLiteral("locked"), layer.locked},
            {QStringLiteral("objects"), static_cast<qint64>(layer.objects.size())}};
}

QJsonObject sheetInfo(const Sheet& sheet) {
    QJsonArray layers;
    for (const LayerPtr& layer : sheet.layers)
        layers.append(layerInfo(*layer));
    return {{QStringLiteral("id"), sheet.id},
            {QStringLiteral("name"), sheet.name},
            {QStringLiteral("size"), sizeJson(sheet.size)},
            {QStringLiteral("active"), sheet.activeLayer},
            {QStringLiteral("layers"), layers}};
}

Result<QJsonObject> info(CommandContext& context, const Arguments&) {
    const Project& project = context.project();
    QJsonArray sheets;
    for (const SheetPtr& sheet : project.sheets)
        sheets.append(sheetInfo(*sheet));
    return QJsonObject{
        {QStringLiteral("name"), project.name},
        {QStringLiteral("units"),
         project.units == Units::Millimetres ? QStringLiteral("mm") : QStringLiteral("in")},
        {QStringLiteral("size"), sizeJson(project.defaultSize)},
        {QStringLiteral("sheets"), sheets}};
}

Result<QJsonObject> history(CommandContext& context, const Arguments&) {
    const History& history = context.history();
    QJsonArray steps;
    for (const StepInfo& step : history.steps)
        steps.append(QJsonObject{{QStringLiteral("command"), step.command},
                                 {QStringLiteral("author"), authorText(step.author)}});
    return QJsonObject{{QStringLiteral("steps"), steps},
                       {QStringLiteral("cursor"), static_cast<qint64>(history.cursor)}};
}

// The step that undo or redo moves over, named before the move.
Result<QJsonObject> move(CommandContext& context, bool back) {
    const History& history = context.history();
    QString step;
    if (back && history.cursor > 0)
        step = history.steps[history.cursor - 1].command;
    else if (!back && history.cursor < history.steps.size())
        step = history.steps[history.cursor].command;
    const auto moved = back ? context.undo() : context.redo();
    if (!moved)
        return moved.error();
    return QJsonObject{{QStringLiteral("step"), step}};
}

Result<QJsonObject> batch(CommandContext& context, const Arguments& arguments) {
    const auto results = context.runSteps(arguments.list("steps"));
    if (!results)
        return results.error();
    return QJsonObject{{QStringLiteral("results"), results.value()}};
}

} // namespace

std::vector<Command> detail::projectCommands() {
    std::vector<Command> all;
    all.push_back(declare(
        "project.info", "Show the project, its sheets and their layers.", kReads, {},
        {Field::text("name", "Project name.").require(),
         Field::choice("units", "Units for showing lengths. Stored lengths are always mm.",
                       {QStringLiteral("mm"), QStringLiteral("in")})
             .require(),
         Field::of(ValueType::Size, "size", "Size of new sheets.").mm().require(),
         Field::of(ValueType::Object, "sheets",
                   "In tab order: id, name, size, active layer, and layers from bottom to "
                   "top with id, name, colour, visible, locked and the number of objects.")
             .many()
             .require()},
        info));

    Command historyCommand = declare(
        "project.history", "List the steps that undo and redo move over.", kReads, {},
        {Field::of(ValueType::Object, "steps", "Oldest first: command and author.")
             .many()
             .require(),
         Field::integer("cursor", "How many steps are applied. Those after it can be redone.")
             .require()},
        history);
    historyCommand.allowedInBatch = false;
    all.push_back(std::move(historyCommand));

    for (const bool back : {true, false}) {
        Command command = declare(
            back ? "project.undo" : "project.redo",
            back ? "Undo the last step." : "Redo the step undone last.", kModifies, {},
            {Field::text("step", back ? "The command that was undone."
                                      : "The command that was redone.")
                 .require()},
            [back](CommandContext& context, const Arguments&) { return move(context, back); });
        command.details = QStringLiteral(
            "Counts as a change: the revision advances. Ids taken by an undone step are not "
            "given out again. Refused with no_history when there is nothing to move over.");
        command.allowedInBatch = false;
        all.push_back(std::move(command));
    }

    Command batchCommand = declare(
        "project.batch", "Run several commands as one change and one undo step.", kModifies,
        {Field::of(ValueType::Call, "steps", "The commands, in order.").many(1, 1024).require()},
        {Field::of(ValueType::Object, "results", "Each step's own result, in order.")
             .many()
             .require()},
        batch);
    batchCommand.details = QStringLiteral(
        "Each step sees the changes of the steps before it. If one is refused, nothing "
        "changes and the error names the step, counted from 0. Where a step takes an id, also "
        "in a selector, it can refer to an earlier step's result: $0.id is the id in field id "
        "of step 0, $0.ids all ids in its list ids, $0.ids.2 the third. dry_run, if_revision "
        "and the unchanged_ arguments belong to the batch, not to its steps.");
    all.push_back(std::move(batchCommand));
    return all;
}

namespace {

Result<bool> addAll(Registry& registry, std::vector<Command> commands) {
    for (Command& command : commands) {
        const auto added = registry.add(std::move(command));
        if (!added)
            return added.error();
    }
    return true;
}

} // namespace

Result<bool> addStructureCommands(Registry& registry) {
    for (auto* group : {projectCommands, sheetCommands, layerCommands})
        if (const auto added = addAll(registry, group()); !added)
            return added;
    return true;
}

Result<bool> addFileCommands(Registry& registry) {
    return addAll(registry, fileCommands());
}

Result<bool> addProgramCommands(Registry& registry, ProgramParts parts) {
    for (auto* add : {addStructureCommands, addFileCommands, addDrawCommands, addQueryCommands,
                      addSelectionCommands, addTransformCommands, addArrangeCommands,
                      addShapeCommands})
        if (const auto added = add(registry); !added)
            return added;
    if (const auto added = addClipboardCommands(registry, {std::move(parts.clipWriter),
                                                           std::move(parts.clipReader), parts.files,
                                                           parts.outliner, parts.curveOutliner});
        !added)
        return added;
    if (const auto added = addTextCommands(registry, std::move(parts.outliner)); !added)
        return added;
    if (const auto added = addCurveTextCommands(registry, std::move(parts.curveOutliner)); !added)
        return added;
    if (const auto added = addImportCommand(registry, std::move(parts.reader)); !added)
        return added;
    if (const auto added = addExportCommand(registry, std::move(parts.writer)); !added)
        return added;
    return addViewCommands(registry, std::move(parts.painter), std::move(parts.files));
}

Result<bool> addDrawCommands(Registry& registry) { return addAll(registry, drawCommands()); }

Result<bool> addQueryCommands(Registry& registry) {
    auto all = queryCommands();
    all.push_back(checkCommand());
    return addAll(registry, std::move(all));
}

Result<bool> addSelectionCommands(Registry& registry) {
    return addAll(registry, selectionCommands());
}

Result<bool> addTransformCommands(Registry& registry) {
    return addAll(registry, transformCommands());
}

Result<bool> addArrangeCommands(Registry& registry) {
    return addAll(registry, arrangeCommands());
}

Result<bool> addShapeCommands(Registry& registry) {
    for (auto* group :
         {booleanCommands, cornerCommands, pathCommands, nodeCommands, shapeNumberCommands})
        if (const auto added = addAll(registry, group()); !added)
            return added;
    if (const auto added = registry.add(removeDoubledCommand()); !added)
        return added;
    if (const auto added = registry.add(cutLeftoverCommand()); !added)
        return added;
    return registry.add(chopContourCommand());
}

Result<bool> addTextCommands(Registry& registry, TextOutliner outliner) {
    // An empty function would fail only when someone draws text, far from the mistake.
    if (!outliner)
        return refusal("internal_error", QStringLiteral("draw.text needs a text outliner."));
    return addAll(registry, textCommands(std::move(outliner)));
}

Result<bool> addCurveTextCommands(Registry& registry, CurveTextOutliner outliner) {
    if (!outliner)
        return refusal("internal_error", QStringLiteral("draw.curvetext needs a text outliner."));
    return addAll(registry, curveTextCommands(std::move(outliner)));
}

Result<bool> addImportCommand(Registry& registry, DrawingReader reader) {
    if (!reader)
        return refusal("internal_error", QStringLiteral("project.import needs a reader."));
    return registry.add(importCommand(std::move(reader)));
}

Result<bool> addExportCommand(Registry& registry, DrawingWriter writer) {
    if (!writer)
        return refusal("internal_error", QStringLiteral("project.export needs a writer."));
    return registry.add(exportCommand(std::move(writer)));
}

Result<bool> addClipboardCommands(Registry& registry, ClipParts parts) {
    if (!parts.write || !parts.read || !parts.files || !parts.outliner || !parts.curveOutliner)
        return refusal("internal_error", QStringLiteral("svg.copy and svg.paste need all parts."));
    return addAll(registry, clipboardCommands(parts));
}

Result<bool> addViewCommands(Registry& registry, SheetPainter painter, FileWriter files) {
    if (!painter || !files)
        return refusal("internal_error",
                       QStringLiteral("view.render needs a painter and a writer."));
    return registry.add(renderCommand(std::move(painter), std::move(files)));
}

} // namespace hobel::doc
