// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <algorithm>

namespace hobel::doc::detail {

void insertAbove(Project& project, const std::vector<ObjectPlace>& places,
                 std::vector<std::vector<ObjectPtr>> copies) {
    // The places point into the project as it was: take what is needed before it
    // changes.
    std::vector<std::pair<Id, std::size_t>> where;
    for (const ObjectPlace& place : places)
        where.emplace_back(place.group ? place.group->id : place.layer->id, place.position + 1);
    // From the top down, so that the places of the objects still to come stay right.
    for (std::size_t i = places.size(); i-- > 0;) {
        std::size_t at = where[i].second;
        for (ObjectPtr& copy : copies[i])
            insertObject(project, where[i].first, at++, std::move(copy));
    }
}

namespace {

using geom::Transform;

constexpr auto kModifies = Command::Effect::Modifies;

Error emptySelection() {
    return refusal("not_found", QStringLiteral("The selector names no objects."), {}, "objects");
}

Result<QJsonObject> copy(CommandContext& context, const Arguments& arguments) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    const Transform move = Transform::translation(
        arguments.has("by") ? arguments.pair("by") : geom::Vec2{});

    std::optional<LayerPlace> target;
    if (arguments.has("to")) {
        auto layer = layerArgument(context.project(), arguments, "to");
        if (!layer)
            return layer.error();
        if (layer.value().layer->locked)
            return refusal("locked",
                           QStringLiteral("Layer %1 is locked.").arg(layer.value().layer->id),
                           QStringLiteral("Unlock it with layer.lock."), "to");
        target = layer.value();
    } else {
        // Copies go next to their originals, so those must be on unlocked layers.
        if (const auto editable = editableObjects(context, arguments); !editable)
            return editable.error();
    }

    Totals adding;
    for (const ObjectPlace& place : places.value()) {
        const Totals more = totals(*place.object);
        adding.objects += more.objects;
        adding.segments += more.segments;
    }
    if (const auto room = roomFor(context.project(), adding, "objects"); !room)
        return room.error();

    // Ids in document order, the order the copies are reported in.
    std::vector<std::vector<ObjectPtr>> copies;
    QJsonArray ids;
    for (const ObjectPlace& place : places.value()) {
        auto made = copyWithNewIds(context, *place.object);
        if (!made)
            return made.error();
        ObjectPtr result = std::move(made).value();
        if (move != Transform{}) {
            auto moved = transformedObject(*result, move);
            if (!moved)
                return Error{moved.error().code, moved.error().message, moved.error().hint,
                             QStringLiteral("by")};
            result = std::move(moved).value();
        }
        ids.append(result->id);
        copies.push_back({std::move(result)});
    }
    if (target) {
        const Id layer = target->layer->id;
        std::size_t at = target->layer->objects.size();
        for (auto& made : copies)
            insertObject(context.project(), layer, at++, std::move(made.front()));
    } else {
        insertAbove(context.project(), places.value(), std::move(copies));
    }
    return QJsonObject{{QStringLiteral("ids"), ids}};
}

Result<QJsonObject> remove(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    for (const ObjectPlace& place : places.value())
        removeItem(context.project(), place.object->id);
    return QJsonObject{{QStringLiteral("removed"), qint64(places.value().size())}};
}

Result<QJsonObject> group(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    if (places.value().empty())
        return emptySelection();
    const ObjectPlace& top = places.value().back();
    Group made;
    for (const ObjectPlace& place : places.value()) {
        if (place.layer != top.layer)
            return refusal("other_layer",
                           QStringLiteral("Objects %1 and %2 are on different layers, and a "
                                          "group is on one layer.")
                               .arg(place.object->id, top.object->id),
                           QStringLiteral("Group each layer's objects alone, for example with "
                                          "\"layer=%1\".")
                               .arg(top.layer->id),
                           "objects");
        made.children.push_back(place.object);
    }
    int depth = 1;
    for (const ObjectPtr& child : made.children)
        depth = std::max(depth, groupDepth(*child) + 1);
    if (depth > kDeepestGroup)
        return refusal("out_of_range",
                       QStringLiteral("The group would be nested %1 deep, more than %2.")
                           .arg(depth)
                           .arg(kDeepestGroup),
                       QStringLiteral("Ungroup some of the groups in it first."), "objects");
    if (const auto room = roomFor(context.project(), {1, 0}, "objects"); !room)
        return room.error();
    const auto id = context.newId(IdKind::Object);
    if (!id)
        return id.error();
    // Where the topmost of them was, once the others below it are gone.
    const Id layer = top.layer->id;
    const std::size_t at = top.position + 1 - places.value().size();
    for (const ObjectPlace& place : places.value())
        removeItem(context.project(), place.object->id);
    insertObject(context.project(), layer, at,
                 std::make_shared<const Object>(Object{id.value(), std::move(made), {}}));
    return QJsonObject{{QStringLiteral("id"), id.value()}};
}

Result<QJsonObject> ungroup(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    for (const ObjectPlace& place : places.value()) {
        if (!std::holds_alternative<Group>(place.object->content))
            return refusal("not_a_group",
                           QStringLiteral("Object %1 is not a group.").arg(place.object->id),
                           QStringLiteral("Leave it out of the selector, for example with "
                                          "\"kind=group\"."),
                           "objects");
    }
    QJsonArray ids;
    for (const ObjectPlace& place : places.value())
        for (const ObjectPtr& child : std::get<Group>(place.object->content).children)
            ids.append(child->id);
    // As in insertAbove(): what the places point to is taken before anything changes,
    // and the groups are replaced from the top down.
    std::vector<Id> layers;
    for (const ObjectPlace& place : places.value())
        layers.push_back(place.layer->id);
    for (std::size_t i = places.value().size(); i-- > 0;) {
        const ObjectPlace& place = places.value()[i];
        std::size_t at = place.position;
        removeItem(context.project(), place.object->id);
        for (const ObjectPtr& child : std::get<Group>(place.object->content).children)
            insertObject(context.project(), layers[i], at++, child);
    }
    return QJsonObject{{QStringLiteral("ids"), ids}};
}

// The object with every live shape and text in it made an ordinary path, or itself
// when there is none. `count` grows by the number converted.
ObjectPtr plain(const ObjectPtr& object, qint64& count) {
    if (const auto* group = std::get_if<Group>(&object->content)) {
        Group changed;
        bool any = false;
        for (const ObjectPtr& child : group->children) {
            changed.children.push_back(plain(child, count));
            any = any || changed.children.back() != child;
        }
        if (!any)
            return object;
        auto copy = std::make_shared<Object>(*object);
        copy->content = std::move(changed);
        return copy;
    }
    const Path& path = std::get<Path>(object->content);
    if (std::holds_alternative<std::monostate>(path.live))
        return object;
    ++count;
    auto copy = std::make_shared<Object>(*object);
    // The contours are already in sheet coordinates; the matrix and the parameters
    // only said where they came from.
    copy->content = Path{path.contours, {}, {}, {}};
    return copy;
}

Result<QJsonObject> convertToPath(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    qint64 count = 0;
    for (const ObjectPlace& place : places.value()) {
        ObjectPtr result = plain(place.object, count);
        if (result != place.object)
            replaceObject(context.project(), std::move(result));
    }
    return QJsonObject{{QStringLiteral("converted"), count}};
}

} // namespace

std::vector<Command> arrangeCommands() {
    const char* const locked = "Refused with locked if an object is on a locked layer.";
    const auto withDetails = [](Command command, const char* details) {
        command.details = QString::fromUtf8(details);
        return command;
    };
    const Field ids =
        Field::of(ValueType::Id, "ids", "The new top-level objects, in document order.").many();

    std::vector<Command> all;
    all.push_back(withDetails(
        declare("arrange.copy", "Copy objects.", kModifies,
                {objectsField(),
                 Field::of(ValueType::Point, "by", "Move the copies this far.").mm(),
                 Field::of(ValueType::Id, "to",
                           "A layer to put the copies on top of, instead of each directly "
                           "above its original.")},
                {ids}, copy),
        "Copies get new ids at every depth. Without to, a copy goes directly above its "
        "original, which must not be on a locked layer; with to, the copies go on top of "
        "that layer in document order, and it must not be locked. Refused with "
        "out_of_range if a moved copy would end beyond 1e9 mm, or if the project would "
        "hold more than 1,000,000 objects or 4,000,000 segments."));
    all.push_back(withDetails(
        declare("arrange.delete", "Delete objects.", kModifies, {objectsField()},
                {Field::integer("removed", "How many top-level objects went.")}, remove),
        locked));
    all.push_back(withDetails(
        declare("arrange.group", "Make one group of objects.", kModifies, {objectsField()},
                {Field::of(ValueType::Id, "id", "The new group.")}, group),
        "The objects keep their order inside the group, and the group goes where the topmost "
        "of them was. Refused with other_layer if they are on different layers, with "
        "not_found if the selector names none, with locked if their layer is locked, and "
        "with out_of_range if groups would be nested more than 32 deep."));
    all.push_back(withDetails(
        declare("arrange.ungroup", "Put the objects of groups back on their layer.", kModifies,
                {objectsField()},
                {Field::of(ValueType::Id, "ids", "The objects that were in the groups.").many()},
                ungroup),
        "Each group's objects take its place, in their order. Groups inside it stay groups. "
        "Refused with not_a_group if an object is not a group, and with locked if one is on "
        "a locked layer."));
    all.push_back(withDetails(
        declare("arrange.convert-to-path", "Turn live shapes and text into ordinary paths.",
                kModifies, {objectsField()},
                {Field::integer("converted", "How many live shapes and texts, groups' included.")},
                convertToPath),
        "Each keeps the contours it has now and loses its parameters, so it can be node "
        "edited, and a text no longer needs its font. Paths stay as they are. Refused with "
        "locked if an object is on a locked layer."));
    return all;
}

} // namespace hobel::doc::detail
