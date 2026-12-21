// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <algorithm>

namespace hobel::doc::detail {

namespace {

constexpr auto kModifies = Command::Effect::Modifies;

QStringList sheetNames(const Project& project) {
    QStringList names;
    for (const SheetPtr& sheet : project.sheets)
        names << sheet->name;
    return names;
}

std::size_t indexOf(const Project& project, const Sheet* sheet) {
    const auto at = std::find_if(project.sheets.begin(), project.sheets.end(),
                                 [sheet](const SheetPtr& s) { return s.get() == sheet; });
    return static_cast<std::size_t>(at - project.sheets.begin());
}

void insertSheet(Project& project, std::size_t position, SheetPtr sheet) {
    project.sheets.insert(project.sheets.begin() + static_cast<std::ptrdiff_t>(position),
                          std::move(sheet));
}

// Where a new sheet goes: the given position, 0 to the number of sheets, or
// `otherwise`.
Result<std::size_t> insertPosition(const Project& project, const Arguments& arguments,
                                   std::size_t otherwise) {
    if (!arguments.has("position"))
        return otherwise;
    return positionArgument(arguments, "position", project.sheets.size() + 1);
}

Result<QJsonObject> add(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto position = insertPosition(project, arguments, project.sheets.size());
    if (!position)
        return position.error();
    Sheet sheet;
    if (arguments.has("name")) {
        const auto name = nameArgument(arguments, "name");
        if (!name)
            return name.error();
        sheet.name = name.value();
    } else {
        sheet.name = freeName(QStringLiteral("Sheet"), sheetNames(project));
    }
    sheet.size = arguments.has("size") ? sizeArgument(arguments, "size") : project.defaultSize;
    const auto id = context.newId(IdKind::Sheet);
    if (!id)
        return id.error();
    sheet.id = id.value();
    auto layer = newLayer(context, QStringLiteral("Layer 1"), kDefaultLayerColour);
    if (!layer)
        return layer.error();
    sheet.activeLayer = layer.value()->id;
    sheet.layers.push_back(std::move(layer).value());
    const QJsonObject result{{QStringLiteral("id"), sheet.id},
                             {QStringLiteral("layer"), sheet.activeLayer}};
    insertSheet(project, position.value(), std::make_shared<const Sheet>(std::move(sheet)));
    return result;
}

Result<QJsonObject> duplicate(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto original = sheetArgument(project, arguments, "id");
    if (!original)
        return original.error();
    const Sheet& from = *original.value();
    const auto position = insertPosition(project, arguments, indexOf(project, &from) + 1);
    if (!position)
        return position.error();
    Sheet copy = from;
    if (arguments.has("name")) {
        const auto name = nameArgument(arguments, "name");
        if (!name)
            return name.error();
        copy.name = name.value();
    } else {
        copy.name = freeName(from.name + QStringLiteral(" copy"), sheetNames(project));
    }
    const auto id = context.newId(IdKind::Sheet);
    if (!id)
        return id.error();
    copy.id = id.value();
    QJsonArray layerIds;
    copy.layers.clear();
    for (const LayerPtr& layer : from.layers) {
        const auto layerId = context.newId(IdKind::Layer);
        if (!layerId)
            return layerId.error();
        Layer layerCopy = *layer;
        layerCopy.id = layerId.value();
        layerCopy.objects.clear();
        for (const ObjectPtr& object : layer->objects) {
            auto objectCopy = copyWithNewIds(context, *object);
            if (!objectCopy)
                return objectCopy.error();
            layerCopy.objects.push_back(std::move(objectCopy).value());
        }
        if (layer->id == from.activeLayer)
            copy.activeLayer = layerCopy.id;
        layerIds.append(layerCopy.id);
        copy.layers.push_back(std::make_shared<const Layer>(std::move(layerCopy)));
    }
    const QJsonObject result{{QStringLiteral("id"), copy.id},
                             {QStringLiteral("layers"), layerIds}};
    insertSheet(project, position.value(), std::make_shared<const Sheet>(std::move(copy)));
    return result;
}

Result<QJsonObject> remove(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto sheet = sheetArgument(project, arguments, "id");
    if (!sheet)
        return sheet.error();
    if (project.sheets.size() == 1)
        return refusal("last_sheet", QStringLiteral("A project keeps at least one sheet."),
                       QStringLiteral("Add another sheet first."), "id");
    project.sheets.erase(project.sheets.begin() +
                         static_cast<std::ptrdiff_t>(indexOf(project, sheet.value())));
    return QJsonObject{};
}

Result<QJsonObject> rename(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto sheet = sheetArgument(project, arguments, "id");
    if (!sheet)
        return sheet.error();
    const auto name = nameArgument(arguments, "name");
    if (!name)
        return name.error();
    replaceSheet(project, edited(*sheet.value(), [&name](Sheet& s) { s.name = name.value(); }));
    return QJsonObject{};
}

Result<QJsonObject> resize(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto sheet = sheetArgument(project, arguments, "id");
    if (!sheet)
        return sheet.error();
    const Size size = sizeArgument(arguments, "size");
    replaceSheet(project, edited(*sheet.value(), [size](Sheet& s) { s.size = size; }));
    return QJsonObject{};
}

Result<QJsonObject> reorder(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto sheet = sheetArgument(project, arguments, "id");
    if (!sheet)
        return sheet.error();
    const auto position = positionArgument(arguments, "position", project.sheets.size());
    if (!position)
        return position.error();
    const std::size_t from = indexOf(project, sheet.value());
    SheetPtr moving = project.sheets[from];
    project.sheets.erase(project.sheets.begin() + static_cast<std::ptrdiff_t>(from));
    insertSheet(project, position.value(), std::move(moving));
    return QJsonObject{};
}

Field sheetId(const char* summary) {
    return Field::of(ValueType::Id, "id", summary).require();
}

Field newName(const char* summary) { return Field::text("name", summary); }

} // namespace

std::vector<Command> sheetCommands() {
    std::vector<Command> all;
    Command addCommand = declare(
        "sheet.add", "Add a sheet with one empty layer.", kModifies,
        {newName("Name. If none is given, \"Sheet N\" with the smallest N not taken."),
         sizeField("size", "Width and height. If none is given, the project's size."),
         Field::integer("position", "Place in the tab order, from 0. If none is given, last.")
             .from(0)},
        {Field::of(ValueType::Id, "id", "The new sheet.").require(),
         Field::of(ValueType::Id, "layer", "Its layer, which is active.").require()},
        add);
    all.push_back(std::move(addCommand));

    Command duplicateCommand = declare(
        "sheet.duplicate", "Copy a sheet with its layers and objects.", kModifies,
        {sheetId("The sheet to copy."),
         newName("Name. If none is given, the original's name with \" copy N\"."),
         Field::integer("position",
                        "Place in the tab order, from 0. If none is given, after the original.")
             .from(0)},
        {Field::of(ValueType::Id, "id", "The copy.").require(),
         Field::of(ValueType::Id, "layers", "The copy's layers, bottom to top.")
             .many()
             .require()},
        duplicate);
    duplicateCommand.details = QStringLiteral(
        "Everything in the copy gets a new id. Its active layer is the copy of the "
        "original's.");
    all.push_back(std::move(duplicateCommand));

    all.push_back(declare("sheet.remove",
                          "Remove a sheet with everything on it. The last one stays.",
                          kModifies, {sheetId("The sheet to remove.")}, {}, remove));
    all.push_back(declare("sheet.rename", "Rename a sheet.", kModifies,
                          {sheetId("The sheet."), newName("The new name.").require()}, {},
                          rename));

    Command resizeCommand = declare(
        "sheet.resize", "Change the size of a sheet.", kModifies,
        {sheetId("The sheet."), sizeField("size", "Width and height.").require()}, {}, resize);
    resizeCommand.details =
        QStringLiteral("Objects keep their coordinates, so some may end up off the sheet.");
    all.push_back(std::move(resizeCommand));

    Command reorderCommand = declare(
        "sheet.reorder", "Move a sheet in the tab order.", kModifies,
        {sheetId("The sheet."),
         Field::integer("position", "Its new place, from 0 to the number of sheets less one.")
             .from(0)
             .require()},
        {}, reorder);
    all.push_back(std::move(reorderCommand));
    return all;
}

} // namespace hobel::doc::detail
