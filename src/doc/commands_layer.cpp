// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <QSet>

#include <algorithm>

namespace hobel::doc::detail {

namespace {

constexpr auto kModifies = Command::Effect::Modifies;

std::size_t indexOf(const Sheet& sheet, const Layer* layer) {
    const auto at = std::find_if(sheet.layers.begin(), sheet.layers.end(),
                                 [layer](const LayerPtr& l) { return l.get() == layer; });
    return static_cast<std::size_t>(at - sheet.layers.begin());
}

Error lockedLayer(const Layer& layer, const char* argument) {
    return refusal("locked",
                   QStringLiteral("The layer %1 is locked, so its objects stay as they are.")
                       .arg(layer.id),
                   QStringLiteral("Unlock it with layer.lock first."), argument);
}

Result<QJsonObject> add(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto sheet = sheetArgument(project, arguments, "sheet");
    if (!sheet)
        return sheet.error();
    const Sheet& on = *sheet.value();
    std::size_t position = on.layers.size();
    if (arguments.has("position")) {
        const auto given = positionArgument(arguments, "position", on.layers.size() + 1);
        if (!given)
            return given.error();
        position = given.value();
    }
    QString name;
    if (arguments.has("name")) {
        const auto given = nameArgument(arguments, "name");
        if (!given)
            return given.error();
        name = given.value();
    } else {
        QStringList taken;
        for (const LayerPtr& layer : on.layers)
            taken << layer->name;
        name = freeName(QStringLiteral("Layer"), taken);
    }
    const Colour colour = arguments.has("colour") ? colourFrom(arguments.text("colour"))
                                                  : kDefaultLayerColour;
    auto layer = newLayer(context, std::move(name), colour);
    if (!layer)
        return layer.error();
    const QJsonObject result{{QStringLiteral("id"), layer.value()->id}};
    replaceSheet(project, edited(on, [&](Sheet& s) {
                     s.layers.insert(s.layers.begin() + static_cast<std::ptrdiff_t>(position),
                                     std::move(layer).value());
                 }));
    return result;
}

Result<QJsonObject> remove(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto place = layerArgument(project, arguments, "id");
    if (!place)
        return place.error();
    const Sheet& sheet = *place.value().sheet;
    const Layer& layer = *place.value().layer;
    if (sheet.layers.size() == 1)
        return refusal("last_layer", QStringLiteral("A sheet keeps at least one layer."),
                       QStringLiteral("Add another layer first, or remove the sheet."), "id");
    if (!layer.objects.empty()) {
        if (!arguments.boolean("with_objects"))
            return refusal("not_empty",
                           QStringLiteral("The layer %1 has %2 objects.")
                               .arg(layer.id)
                               .arg(layer.objects.size()),
                           QStringLiteral("Pass with_objects true to remove them too, or move "
                                          "them with layer.merge."),
                           "id");
        if (layer.locked)
            return lockedLayer(layer, "id");
    }
    const std::size_t at = indexOf(sheet, &layer);
    replaceSheet(project, edited(sheet, [at](Sheet& s) {
                     // The layer below, or above if it was the bottom one, takes over.
                     if (s.activeLayer == s.layers[at]->id)
                         s.activeLayer = s.layers[at > 0 ? at - 1 : 1]->id;
                     s.layers.erase(s.layers.begin() + static_cast<std::ptrdiff_t>(at));
                 }));
    return QJsonObject{};
}

// For the commands that change one property of a layer.
template <typename Edit>
Result<QJsonObject> editLayer(CommandContext& context, const Arguments& arguments, Edit edit) {
    Project& project = context.project();
    const auto place = layerArgument(project, arguments, "id");
    if (!place)
        return place.error();
    replaceLayer(project, edited(*place.value().layer, edit));
    return QJsonObject{};
}

Result<QJsonObject> rename(CommandContext& context, const Arguments& arguments) {
    const auto name = nameArgument(arguments, "name");
    if (!name)
        return name.error();
    return editLayer(context, arguments, [&name](Layer& l) { l.name = name.value(); });
}

Result<QJsonObject> colour(CommandContext& context, const Arguments& arguments) {
    const Colour value = colourFrom(arguments.text("colour"));
    return editLayer(context, arguments, [value](Layer& l) { l.colour = value; });
}

Result<QJsonObject> show(CommandContext& context, const Arguments& arguments) {
    const bool visible = arguments.boolean("visible");
    return editLayer(context, arguments, [visible](Layer& l) { l.visible = visible; });
}

Result<QJsonObject> lock(CommandContext& context, const Arguments& arguments) {
    const bool locked = arguments.boolean("locked");
    return editLayer(context, arguments, [locked](Layer& l) { l.locked = locked; });
}

Result<QJsonObject> reorder(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto place = layerArgument(project, arguments, "id");
    if (!place)
        return place.error();
    const Sheet& sheet = *place.value().sheet;
    const auto position = positionArgument(arguments, "position", sheet.layers.size());
    if (!position)
        return position.error();
    const std::size_t from = indexOf(sheet, place.value().layer);
    replaceSheet(project, edited(sheet, [from, to = position.value()](Sheet& s) {
                     LayerPtr moving = s.layers[from];
                     s.layers.erase(s.layers.begin() + static_cast<std::ptrdiff_t>(from));
                     s.layers.insert(s.layers.begin() + static_cast<std::ptrdiff_t>(to),
                                     std::move(moving));
                 }));
    return QJsonObject{};
}

Result<QJsonObject> setActive(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto place = layerArgument(project, arguments, "id");
    if (!place)
        return place.error();
    const Id id = place.value().layer->id;
    replaceSheet(project, edited(*place.value().sheet, [&id](Sheet& s) { s.activeLayer = id; }));
    return QJsonObject{};
}

Result<QJsonObject> merge(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto from = layerArgument(project, arguments, "id");
    if (!from)
        return from.error();
    const auto into = layerArgument(project, arguments, "into");
    if (!into)
        return into.error();
    const Layer& source = *from.value().layer;
    const Layer& target = *into.value().layer;
    if (&source == &target)
        return refusal("same_layer", QStringLiteral("A layer cannot be merged into itself."),
                       {}, "into");
    if (from.value().sheet != into.value().sheet)
        return refusal("other_sheet",
                       QStringLiteral("The layers %1 and %2 are on different sheets.")
                           .arg(source.id, target.id),
                       {}, "into");
    if (!source.objects.empty()) {
        if (source.locked)
            return lockedLayer(source, "id");
        if (target.locked)
            return lockedLayer(target, "into");
    }
    const Sheet& sheet = *from.value().sheet;
    const std::size_t at = indexOf(sheet, &source);
    const std::size_t to = indexOf(sheet, &target);
    replaceSheet(project, edited(sheet, [&](Sheet& s) {
                     s.layers[to] = edited(target, [&source](Layer& l) {
                         l.objects.insert(l.objects.end(), source.objects.begin(),
                                          source.objects.end());
                     });
                     if (s.activeLayer == source.id)
                         s.activeLayer = target.id;
                     s.layers.erase(s.layers.begin() + static_cast<std::ptrdiff_t>(at));
                 }));
    return QJsonObject{};
}

Result<QJsonObject> moveObjects(CommandContext& context, const Arguments& arguments) {
    Project& project = context.project();
    const auto into = layerArgument(project, arguments, "to");
    if (!into)
        return into.error();
    const Sheet& sheet = *into.value().sheet;
    const Layer& target = *into.value().layer;
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();

    std::vector<ObjectPtr> moving;
    QSet<const Layer*> sources;
    for (const ObjectPlace& place : places.value()) {
        if (place.sheet != &sheet)
            return refusal("other_sheet",
                           QStringLiteral("The object %1 is on sheet %2, and the layer %3 on "
                                          "sheet %4.")
                               .arg(place.object->id, place.sheet->id, target.id, sheet.id),
                           QStringLiteral("To put it on another sheet, use arrange.copy with to, "
                                          "then arrange.delete."),
                           "objects");
        if (place.layer == &target)
            continue;
        moving.push_back(place.object);
        sources.insert(place.layer);
    }
    const QJsonObject result{{QStringLiteral("moved"), qint64(moving.size())}};
    if (moving.empty())
        return result;
    if (target.locked)
        return lockedLayer(target, "to");

    QSet<const Object*> leaving;
    leaving.reserve(qsizetype(moving.size()));
    for (const ObjectPtr& object : moving)
        leaving.insert(object.get());
    replaceSheet(project, edited(sheet, [&](Sheet& s) {
                     for (LayerPtr& layer : s.layers) {
                         if (sources.contains(layer.get()))
                             layer = edited(*layer, [&leaving](Layer& l) {
                                 std::erase_if(l.objects, [&leaving](const ObjectPtr& object) {
                                     return leaving.contains(object.get());
                                 });
                             });
                         else if (layer.get() == &target)
                             layer = edited(target, [&moving](Layer& l) {
                                 l.objects.insert(l.objects.end(), moving.begin(), moving.end());
                             });
                     }
                 }));
    return result;
}

Field layerId(const char* summary) { return Field::of(ValueType::Id, "id", summary).require(); }

} // namespace

std::vector<Command> layerCommands() {
    std::vector<Command> all;
    Command addCommand = declare(
        "layer.add", "Add an empty layer to a sheet.", kModifies,
        {Field::of(ValueType::Id, "sheet", "The sheet.").require(),
         Field::text("name", "Name. If none is given, \"Layer N\" with the smallest N not "
                             "taken on the sheet."),
         Field::of(ValueType::Colour, "colour", "Colour. If none is given, black."),
         Field::integer("position", "Place from the bottom, from 0. If none is given, on top.")
             .from(0)},
        {Field::of(ValueType::Id, "id", "The new layer.").require()}, add);
    addCommand.details = QStringLiteral("The active layer stays as it is.");
    all.push_back(std::move(addCommand));

    Command removeCommand = declare(
        "layer.remove", "Remove a layer. The last one on a sheet stays.", kModifies,
        {layerId("The layer to remove."),
         Field::boolean("with_objects", "Remove the objects on it too.").orElse(false)},
        {}, remove);
    removeCommand.details = QStringLiteral(
        "A layer with objects is refused with not_empty unless with_objects is true, and "
        "then with locked if it is locked. If it was active, the layer below it becomes "
        "active, or the one above if it was at the bottom.");
    all.push_back(std::move(removeCommand));

    all.push_back(declare("layer.rename", "Rename a layer.", kModifies,
                          {layerId("The layer."), Field::text("name", "The new name.").require()},
                          {}, rename));
    all.push_back(declare(
        "layer.colour", "Change the colour of a layer.", kModifies,
        {layerId("The layer."), Field::of(ValueType::Colour, "colour", "The colour.").require()},
        {}, colour));
    all.push_back(declare(
        "layer.show", "Show or hide a layer.", kModifies,
        {layerId("The layer."), Field::boolean("visible", "Show it.").orElse(true)}, {}, show));

    Command lockCommand = declare(
        "layer.lock", "Lock or unlock a layer.", kModifies,
        {layerId("The layer."), Field::boolean("locked", "Lock it.").orElse(true)}, {}, lock);
    lockCommand.details = QStringLiteral(
        "The objects of a locked layer cannot be changed or moved. Its own properties, "
        "such as its name, still can.");
    all.push_back(std::move(lockCommand));

    all.push_back(declare(
        "layer.reorder", "Move a layer up or down on its sheet.", kModifies,
        {layerId("The layer."),
         Field::integer("position",
                        "Its new place from the bottom, from 0 to the number of layers less "
                        "one.")
             .from(0)
             .require()},
        {}, reorder));
    all.push_back(declare("layer.set-active",
                          "Make a layer the one that new objects on its sheet go on.", kModifies,
                          {layerId("The layer.")}, {}, setActive));

    Command mergeCommand = declare(
        "layer.merge", "Move the objects of a layer onto another and remove it.", kModifies,
        {layerId("The layer to empty and remove."),
         Field::of(ValueType::Id, "into", "The layer on the same sheet that gets the objects.")
             .require()},
        {}, merge);
    mergeCommand.details = QStringLiteral(
        "The objects keep their ids and order and go on top of those already there. If "
        "the removed layer was active, `into` becomes active. Refused with locked when "
        "objects would leave or join a locked layer.");
    all.push_back(std::move(mergeCommand));

    Command moveCommand = declare(
        "layer.move-objects", "Move objects onto another layer of their sheet.", kModifies,
        {objectsField(),
         Field::of(ValueType::Id, "to", "The layer on the same sheet that gets the objects.")
             .require()},
        {Field::integer("moved", "How many top-level objects changed their layer.").require()},
        moveObjects);
    moveCommand.details = QStringLiteral(
        "The objects keep their ids and go on top of those already there, in document order. "
        "One that is on the layer already stays where it is. Refused with other_sheet if an "
        "object is on another sheet, and with locked if an object is on a locked layer or "
        "would join one.");
    all.push_back(std::move(moveCommand));
    return all;
}

} // namespace hobel::doc::detail
